// tests/unit/run_sh_test.c: the test of tools/run-sh.c, run by `./build.sh test run_sh` with a plain and a
// sanitizer build of run-sh.o: the rules table (--check only), -c, the benchmark lock, the log, the hook, the
// gio hint (a deletion refusal with gio missing from PATH).
// Its scratch folder <the scratch folder>/run-sh-test/ (src/scratch.h: $MONOLITH_TMP, else ~/tmp-work) is reused
// between runs; run-sh.o runs with MONOLITH_TMP set to it, so <scratch> in the cases is run-sh's scratch folder.
// Reference: docs/code/run_sh_test.md

#ifndef _GNU_SOURCE  // (UNIT_FLAGS passes -D_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../../src/scratch.h"  // MonoScratchDir: where the test's own scratch goes

// #region Small helpers: heap strings, running a program

// A growing heap string.
typedef struct {
    char *s;
    size_t n, cap;
} Buf;

static void BufAdd(Buf *b, const char *p, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->n + n + 1) cap *= 2;
        char *s = realloc(b->s, cap);
        if (!s) {
            fprintf(stderr, "run_sh_test: out of memory\n");
            exit(1);
        }
        b->s = s;
        b->cap = cap;
    }
    memcpy(b->s + b->n, p, n);
    b->n += n;
    b->s[b->n] = '\0';
}

static void BufAddC(Buf *b, const char *p)
{
    BufAdd(b, p, strlen(p));
}

// printf into a new heap string (free it).
__attribute__((format(printf, 1, 2))) static char *Sprintf(const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    char *s = NULL;
    if (vasprintf(&s, fmt, arg_ptr) < 0) s = NULL;
    va_end(arg_ptr);
    if (!s) {
        fprintf(stderr, "run_sh_test: out of memory\n");
        exit(1);
    }
    return s;
}

// `s` with every `from` replaced by `to` (a new heap string).
static char *Replace(const char *s, const char *from, const char *to)
{
    Buf b = {0};
    size_t fl = strlen(from);
    for (const char *p = s;;) {
        const char *at = strstr(p, from);
        if (!at) {
            BufAddC(&b, p);
            break;
        }
        BufAdd(&b, p, (size_t)(at - p));
        BufAddC(&b, to);
        p = at + fl;
    }
    if (!b.s) BufAdd(&b, "", 0);
    return b.s;
}

// What a program run returned: its exit code (128 + n when killed by signal n), stdout and stderr.
typedef struct {
    int code;
    Buf out, err;
} Result;

static void ResultFree(Result *r)
{
    free(r->out.s);
    free(r->err.s);
}

// Reads a pipe to its end into a buffer.
static void Drain(int fd, Buf *b)
{
    char tmp[4096];
    for (;;) {
        ssize_t n = read(fd, tmp, sizeof tmp);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        BufAdd(b, tmp, (size_t)n);
    }
    if (!b->s) BufAdd(b, "", 0);
}

// Starts argv in `cwd` with `input` on stdin (NULL: /dev/null) and its stdout / stderr on pipes (when
// outFd / errFd are given). Signal dispositions are reset, so SIGINT reaches the child as in a terminal.
static pid_t Start(char *const *argv, const char *cwd, int *inFd, int *outFd, int *errFd)
{
    int in[2], out[2], err[2];
    if (pipe(in) || pipe(out) || pipe(err)) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        dup2(in[0], 0);
        dup2(out[1], 1);
        dup2(err[1], 2);
        close(in[0]), close(in[1]), close(out[0]), close(out[1]), close(err[0]), close(err[1]);
        if (cwd && chdir(cwd) != 0) _exit(125);
        execv(argv[0], argv);
        _exit(127);
    }
    close(in[0]), close(out[1]), close(err[1]);
    *inFd = in[1];
    *outFd = out[0];
    *errFd = err[0];
    return pid;
}

static int StatusCode(int ws)
{
    return WIFEXITED(ws) ? WEXITSTATUS(ws) : WIFSIGNALED(ws) ? 128 + WTERMSIG(ws) : 1;
}

// Runs argv to its end with `input` on stdin and returns its code and output.
static Result Run(char *const *argv, const char *cwd, const char *input)
{
    Result r = {0};
    int in, out, err;
    pid_t pid = Start(argv, cwd, &in, &out, &err);
    if (pid < 0) {
        r.code = -1;
        return r;
    }
    if (input) {
        size_t n = strlen(input), done = 0;
        while (done < n) {
            ssize_t w = write(in, input + done, n - done);
            if (w <= 0) break;
            done += (size_t)w;
        }
    }
    close(in);
    // stderr is small (one line); stdout is read first, then stderr
    Drain(out, &r.out);
    Drain(err, &r.err);
    close(out);
    close(err);
    int ws;
    while (waitpid(pid, &ws, 0) < 0 && errno == EINTR) {}
    r.code = StatusCode(ws);
    return r;
}

// #endregion

// #region The test's state

static const char *gPlain, *gSan, *gOut, *gRoot;
static char *gScratch;  // <scratch folder>/run-sh-test: run-sh.o's MONOLITH_TMP
static int gPassed, gFailed;

// Records one check; prints the failure with what came back.
__attribute__((format(printf, 2, 3))) static void Expect(bool ok, const char *fmt, ...)
{
    if (ok) {
        gPassed++;
        return;
    }
    gFailed++;
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    fprintf(stderr, "FAIL ");
    vfprintf(stderr, fmt, arg_ptr);
    fprintf(stderr, "\n");
    va_end(arg_ptr);
}

// mkdir -p for the scratch folders.
static void MkdirP(const char *path)
{
    char *p = strdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = '\0';
        mkdir(p, 0700);
        *s = '/';
    }
    mkdir(p, 0700);
    free(p);
}

// #endregion

// #region 1. The rules table

// One command line and its expected decision: `rule` is NULL for "allowed", else the rule's name the
// refusal must name. <scratch>, <root> and <out> (the test's build folder, in the repo) are replaced before the
// check; the git repositories the rows name are made by MakeRepos.
typedef struct {
    const char *cmd;
    const char *rule;
} Case;

#define DEL "no deletion outside the scratch folder"
#define LOST "no lost work"
#define WIN "no visible window"
#define SCREEN "never touch the screen"
#define BENCH "benchmarks"
#define STAY "stay in the repo"
#define SLOP "leave .slop alone"
#define GUARD "the guard's source"
#define OK NULL

static const Case CASES[] = {
    // --- no deletion outside the scratch folder: the commands, in the repo
    {"rm x", DEL},
    {"rm -rf src", DEL},
    {"rmdir build", DEL},
    {"unlink x", DEL},
    {"shred -u x", DEL},
    {"git clean -fd", DEL},
    {"git clean -fdx", DEL},
    {"git rm x", DEL},
    {"git rm -r src", DEL},
    // the command word: by basename, unquoted, after NAME=value, keywords and one wrapper
    {"/bin/rm x", DEL},
    {"\\rm x", DEL},
    {"'rm' x", DEL},
    {"FOO=1 rm x", DEL},
    {"command rm x", DEL},
    {"exec rm x", DEL},
    {"env rm x", DEL},
    {"env -i FOO=1 rm x", DEL},
    {"nice -n 5 rm x", DEL},
    {"nohup rm x", DEL},
    {"timeout 5 rm x", DEL},
    {"timeout -s KILL 5 rm x", DEL},
    {"time rm x", DEL},
    {"sudo rm x", DEL},
    {"sudo -u root rm x", DEL},
    {"xargs rm < list", DEL ": xargs rm; "},
    {"ls | xargs rm", DEL},
    {"ls | xargs -0 rm -f", DEL},
    {"echo /tmp/x | xargs rm", DEL},
    {"if true; then rm x; fi", DEL},
    {"for f in a; do rm x; done", DEL},
    {"f() { rm x; }; f", DEL},
    {"case a in a) rm x;; esac", DEL},
    // every separator starts a new command
    {"true && rm x", DEL},
    {"false || rm x", DEL},
    {"ls; rm x", DEL},
    {"echo a | rm x", DEL},
    {"sleep 1 & rm x", DEL},
    {"ls\nrm x", DEL},
    {"echo a \\\n; rm x", DEL},
    {"(rm x)", DEL},
    {"echo $(rm x)", DEL},
    {"echo `rm x`", DEL},
    {"x=$(rm y)", DEL},
    {"cat <(rm x)", DEL},
    // paths it can't check, and the ways out of the scratch folder (.., a link out of it, the folder itself)
    {"rm -rf <scratch>/../x", DEL},
    {"rm -rf <scratch>/a/../../x", DEL},
    {"cd <scratch> && rm -rf ../x", DEL},
    {"rm -rf <scratch>", DEL},
    {"rm -rf <scratch>/", DEL},
    {"rm -rf <scratch>/.", DEL},
    {"find <scratch> -name '*.png' -delete", DEL},  // (a root of find is the folder itself)
    {"rm -rf <scratch>/link-to-root/home", DEL},
    {"rm -rf <scratch>/link-to-root/", DEL},
    {"find <scratch>/link-to-root -delete", DEL},
    {"git worktree remove <scratch>/link-to-root/x", DEL},
    {"git -C <scratch> worktree remove ../x", DEL},
    {"rm -rf <scratch>/a src", DEL ": rm src; "},
    {"rm -rf <scratch>/a \"$HOME/b\"", DEL},
    {"rm -rf /tmp/../home/x", DEL},
    {"rm <scratch>/link-to-repo/file", DEL},
    {"rm -rf <scratch>/link-to-repo/", DEL},
    {"rm -rf <scratch>/link-to-repo/..", DEL},
    {"cd /tmp && rm -rf ../x", DEL},
    {"cd /tmp && rm -rf ../home/x", DEL},
    {"cd <scratch>/link-to-repo && rm -rf src", DEL},
    {"(cd <scratch> && rm -rf y); rm -rf z", DEL ": rm z; "},
    {"echo $(cd /tmp); rm -rf z", DEL ": rm z; "},
    {"cd; rm -rf x", DEL},
    {"cd \"$D\" && rm -rf x", DEL},
    {"cd - && rm x", DEL},
    {"rm -rf /tmp", DEL},
    {"rm -rf /tmp/", DEL},
    {"rm -rf /tmp/.", DEL},
    {"rm -rf /tmp/a src", DEL},
    {"rm -rf /tmp/a \"$HOME/b\"", DEL},
    {"rm -rf \"$D\"", DEL ": rm $D; run-sh.o can't check"},
    {"rm -rf $D/x", DEL},
    {"rm -rf /tmp/$(echo x)", DEL},
    {"rm -rf /tmp/*", DEL ": rm /tmp/*; run-sh.o can't check"},
    {"rm -rf /tmp/vfy*", DEL},
    {"rm -f <scratch>/*.png", DEL},
    {"rm -rf /tmp/{a,../home}", DEL},
    {"rm -rf ~/x", DEL},
    // under /tmp: refused (the developer, 2026-12-16), with the /tmp hint (it can't be trashed, it empties on reboot)
    {"rm -rf /tmp/x", DEL ": rm /tmp/x; /tmp is a tmpfs"},
    {"rm -rf -- /tmp/x", DEL ": rm /tmp/x; /tmp is a tmpfs"},
    {"rm -rf /tmp/monolith-scratch-1", DEL},
    {"rmdir /tmp/empty-dir", DEL},
    {"find /tmp/x -delete", DEL ": find /tmp/x; /tmp is a tmpfs"},
    {"find /tmp/x -exec rm {} \\;", DEL},
    {"find /tmp/x -type f -exec rm -f {} +", DEL},
    {"git worktree remove /tmp/wt-1", DEL ": git worktree remove /tmp/wt-1; /tmp is a tmpfs"},
    {"git worktree remove --force /tmp/wt-1", DEL},
    {"cd /tmp && rm -rf ./monolith-x", DEL},
    {"echo /tmp/x | xargs rm", DEL},
    {"find . -delete", DEL},
    {"find . -name '*.o' -delete", DEL},
    {"find src -exec rm {} \\;", DEL},
    {"find . -execdir rm {} +", DEL},
    {"find -L src -type f -delete", DEL},
    {"find <scratch>/link-to-repo -delete", DEL},
    {"git worktree remove ../wt", DEL},
    {"git worktree remove <scratch>/link-to-repo", DEL},
    {"git -C /tmp worktree remove ../home/x", DEL},
    // several wrappers in a row, and the ones that have options with values
    {"sudo env rm x", DEL},
    {"timeout 5 nice rm x", DEL},
    {"sudo -u root env A=1 nice -n 5 rm x", DEL},
    {"nice xargs rm < list", DEL ": xargs rm; "},
    {"timeout --signal KILL 5 rm x", DEL},
    {"perf stat -- rm x", DEL},
    {"perf stat rm x", DEL},
    {"perf record -o p.data -F 99 -g rm x", DEL},
    {"perf record -F99 --call-graph dwarf rm x", DEL},
    {"perf record --unknown value rm x", DEL},  // (not certain: the first later word that deletes)
    {"ionice -c3 rm x", DEL},
    {"ionice -c 3 rm x", DEL},
    {"setsid rm x", DEL},
    {"setsid -w rm x", DEL},
    {"stdbuf -oL rm x", DEL},
    {"stdbuf -o L rm x", DEL},
    {"taskset -c 0-3 rm x", DEL},
    {"chrt -f 10 rm x", DEL},
    {"strace -f -o log rm x", DEL},
    {"gdb --args rm x", DEL},
    {"gdb -batch -ex run --args rm x", DEL},
    // << in arithmetic is a shift, not a here-document: the lines after it are checked
    {"echo $((1<<n))\nrm -rf src", DEL},
    {"echo $((1<<2))\nrm -rf src", DEL},
    {"x=$((a<<b))\nrm -rf src", DEL},
    {"(( x<<=y ))\nrm -rf src", DEL},
    {"for ((i=1; i<(1<<n); i++)); do :; done\nrm -rf src", DEL},
    {"echo $(( $(rm x) + 1 ))", DEL},
    {"((echo a); cat <<EOF)\nrm y\nEOF\nrm x", DEL ": rm x; "},  // (two subshells, not arithmetic)
    // rsync --delete into the repo
    {"rsync -a --delete <scratch>/a/ maps/x/", DEL ": rsync --delete maps/x/; "},
    {"rsync -a --delete-after <scratch>/a/ <root>/maps/x", DEL},
    {"rsync -a <scratch>/a/ maps/x --del --exclude .git", DEL},
    {"cd maps && rsync -a --delete <scratch>/a/ x/", DEL},
    // a variable (region "Certain variables"): every condition that fails keeps the refusal
    {"S=<scratch>/x; S=/home; rm -rf $S/y", DEL},                    // assigned twice
    {"S=<scratch>/x; for i in 1; do S=/home; done; rm -rf $S/y", DEL},
    {"rm -rf $S/y; S=<scratch>/x", DEL},                             // used before
    {"S=<scratch>/x rm -rf $S/y", DEL},                              // in front of the command
    {"S=<scratch>/x cd . && rm -rf $S/y", DEL},
    {"for i in 1; do S=<scratch>/x; done; rm -rf $S/y", DEL},        // in a loop
    {"while false; do S=<scratch>/x; done; rm -rf $S/y", DEL},
    {"if false; then S=<scratch>/x; fi; rm -rf $S/y", DEL},          // in a condition
    {"case a in b) S=<scratch>/x;; esac; rm -rf $S/y", DEL},
    {"f() { S=<scratch>/x; }; rm -rf $S/y", DEL},                    // in a function
    {"function f {\nS=<scratch>/x\n}\nrm -rf $S/y", DEL},
    {"(S=<scratch>/x); rm -rf $S/y", DEL},                           // in a subshell
    {"echo $(S=<scratch>/x); rm -rf $S/y", DEL},
    {"echo `S=<scratch>/x; ls`; rm -rf $S/y", DEL},
    {"S=<scratch>/x | cat; rm -rf $S/y", DEL},                       // in a pipeline
    {"echo a | S=<scratch>/x; rm -rf $S/y", DEL},
    {"false || S=<scratch>/x; rm -rf $S/y", DEL},                    // after ||
    {"false && S=<scratch>/x; rm -rf $S/y", DEL},                    // (after &&, past the end of the list)
    {"S=<scratch>/x & rm -rf $S/y", DEL},                            // in the background
    {"S=<scratch>/x && ls & rm -rf $S/y", DEL},
    {"S=$(pwd); rm -rf $S/y", DEL},                                  // not a literal path
    {"S=<scratch>/$D; rm -rf $S/y", DEL},
    {"S=$D/x; rm -rf $S/y", DEL},
    {"S=$PWD/x; rm -rf $S/y", DEL},
    {"S='~/tmp-work/x'; rm -rf $S/y", DEL},                          // (a quoted ~ isn't $HOME)
    {"S=; rm -rf $S/y", DEL},
    {"S='<scratch>/a b'; rm -rf $S/y", DEL},                         // blanks, wildcards
    {"S='<scratch>/x*'; rm -rf $S/y", DEL},
    {"S=<scratch>/x; read S; rm -rf $S/y", DEL},                     // something else can set it
    {"S=<scratch>/x; read -aS; rm -rf $S/y", DEL},
    {"S=<scratch>/x; for S in a b; do rm -rf $S/y; done", DEL},
    {"S=<scratch>/x; unset S; rm -rf $S/y", DEL},
    {"S=<scratch>/x; export S=/home; rm -rf $S/y", DEL},
    {"S=<scratch>/x; declare S=/home; rm -rf $S/y", DEL},
    {"f() { local S=/home; rm -rf $S/y; }; S=<scratch>/x; f", DEL},
    {"S=<scratch>/x; printf -v S /home; rm -rf $S/y", DEL},
    {"S=<scratch>/x; ((S=1)); rm -rf $S/y", DEL},
    {"S=<scratch>/x; declare \"$n=/home\"; rm -rf $S/y", DEL},
    {"S=<scratch>/x; export $(cat .env); rm -rf $S/y", DEL},
    {"S=<scratch>/x; eval \"$c\"; rm -rf $S/y", DEL},
    {"S=<scratch>/x; source env.sh; rm -rf $S/y", DEL},
    {"S=<scratch>/x; . env.sh; rm -rf $S/y", DEL},
    {"HOME=/; S=~/x; rm -rf $S/y", DEL},
    {"IFS=/; S=<scratch>/x; rm -rf $S", DEL},                        // (would split the path)
    {"PWD=<scratch>/x; cd /; rm -rf $PWD/y", DEL},                   // (bash sets it itself)
    {"S=<scratch>/x; rm -rf ${S%x}y", DEL},                          // used in another form
    {"S=<scratch>/x; rm -rf ${S:-/home}/y", DEL},
    {"S=<scratch>/x; rm -rf '$S/y'", DEL},
    {"S=<scratch>/x; rm -rf $'S'/y", DEL},
    {"S=<scratch>/x; rm -rf $Sx/y", DEL},
    {"S=<scratch>/x; rm -rf $S/$T", DEL},
    {"S=<scratch>/x; rm -rf ~$S", DEL},
    // ... and the path then goes through the same check as a literal one
    {"S=<scratch>; rm -rf $S", DEL},
    {"S=<scratch>/../x; rm -rf $S", DEL},
    {"S=<scratch>/x; rm -rf $S/../../y", DEL},
    {"S=<scratch>/link-to-root; rm -rf $S/home", DEL},
    {"S=/tmp/x; rm -rf $S", DEL ": rm $S; /tmp is a tmpfs"},
    {"S=src; rm -rf $S", DEL},
    {"S=<scratch>/x; rm -rf $S/a src", DEL ": rm src; "},
    {"S=src; cd $S && rm -f x", DEL},
    // ... and a relative one needs a cd that has surely run, in this shell, and that nothing undoes
    {"S=<scratch>/x; make && cd $S; rm -rf build", DEL},
    {"S=<scratch>/x; [ -d $S ] && cd $S\nrm -rf build", DEL},
    {"S=<scratch>/x; true || cd $S; rm -rf build", DEL},
    {"S=<scratch>/x; cd $S && make || rm -rf build", DEL},
    {"S=<scratch>/x; cd $S || rm -rf build", DEL},
    {"S=<scratch>/x; cd $S || (ls; rm -rf build)", DEL},
    {"S=<scratch>/x; if [ -d $S ]; then cd $S; fi; rm -rf build", DEL},
    {"S=<scratch>/x; { cd $S; make; } | tail -5; rm -rf build", DEL},
    {"S=<scratch>/x; cd $S | cat; rm -rf build", DEL},
    {"S=<scratch>/x; cd $S & rm -rf build", DEL},
    {"S=<scratch>/x; f() { cd $S; }; rm -rf build", DEL},
    {"S=<scratch>/x; cd $S extra; rm -rf build", DEL},
    {"S=<scratch>/x; cd $S; for i in 1 2; do rm -rf build; cd ..; done", DEL},
    {"S=<scratch>/x; f() { cd <root>; }; cd $S; f; rm -rf build", DEL},
    {"S=<scratch>/x; C=cd; cd $S; $C <root>; rm -rf build", DEL},
    {"S=<scratch>/x; cd $S; pushd <root>; rm -rf build", DEL},
    {"S=<scratch>/x; cd $S; env -C <root> rm -rf build", DEL},
    {"S=<scratch>/x; cd $S; cd ~-; rm -rf build", DEL},
    {"S=build; cd <scratch>/x; f() { rm -rf $S; }; cd <root>; f", DEL},
    {"cd <scratch>/x; f() { rm -rf build/*; }; cd <root>; f", DEL},
    {"make && cd <scratch>/x; rm -f build/*.o", DEL},
    // ... find through a variable: only what it finds under the root
    {"S=<scratch>/x; find $S -exec rm -rf /etc \\;", DEL},
    {"S=<scratch>/x; find $S -name '*.o' -exec rm -f build/x.o \\;", DEL},
    {"S=<scratch>/x; find $S -exec rm -rf {}/../../y \\;", DEL},
    {"S=<scratch>/x; find -L $S -delete", DEL},
    {"S=<scratch>/x; find $S -follow -delete", DEL},
    {"S=<scratch>/x; rmdir -p $S/a", DEL},
    {"S=<scratch>/link-to-repo; shred $S", DEL},
    // ... text that bash cuts differently: no variable is certain
    {"cat <<EOF\na \\\nEOF\nS=<scratch>/x\nEOF\nrm -rf $S/y", DEL},
    {"echo ${ ls; }; S=<scratch>/x; rm -rf $S/y", DEL},
    {"echo \"${x:-\"a\"}\"; S=<scratch>/x; rm -rf $S/y", OK},
    {"if false; then >x fi; S=<scratch>/x; fi; rm -rf $S/y", DEL},
    {"while false; do <x done; S=<scratch>/x; done; rm -rf $S/y", DEL},
    {"if false; then A=(\nfi\n); S=<scratch>/x; fi; rm -rf $S/y", DEL},
    // --- the same for literal paths (2026-12-25, the second round)
    // a relative one after a cd that may not have run, or that something undoes
    {"false && cd <scratch>/x; rm -r build", DEL},
    {"false && cd <scratch>/x || rm -r build", DEL},
    {"true || cd <scratch>/x; rm -r build", DEL},
    {"test -d x && cd <scratch>/x\nrm -r build", DEL},
    {"if false; then cd <scratch>/x; fi; rm -r build", DEL},
    {"while false; do cd <scratch>/x; done; rm -r build", DEL},
    {"case a in b) cd <scratch>/x;; esac; rm -r build", DEL},
    {"f() { cd <scratch>/x; }; rm -r build", DEL},
    {"{ cd <scratch>/x; } | cat; rm -r build", DEL},
    {"cd <scratch>/x | true; rm -r build", DEL},
    {"cd <scratch>/x & rm -r build", DEL},
    {"cd <scratch>/x extra; rm -r build", DEL},
    {"cd '~/tmp-work/x'; rm -r build", DEL},
    {"CDPATH=<root>; cd <scratch>/x; cd src; rm -r build", DEL},
    {"cd <scratch>/x; cd ~-; rm -r build", DEL},
    {"cd <scratch>/x; rm -r ~-/build", DEL},
    {"cd <scratch>/x; for i in 1 2; do rm -r build; cd <root>; done", DEL},
    {"cd <scratch>/x; while read d; do rm -r build; cd \"$d\"; done < list", DEL},
    {"cd <scratch>/x; f() { rm -r build; }; cd <root>; f", DEL},
    {"cd <scratch>/x; f() { rm -r build; }; (cd <root>; f)", DEL},
    {"f() { cd <root>; }; cd <scratch>/x; f; rm -r build", DEL},
    {"cd() { :; }; cd <scratch>/x; rm -r build", DEL},
    {"C=cd; cd <scratch>/x; $C <root>; rm -r build", DEL},
    {"cd <scratch>/x; popd; rm -r build", DEL},
    {"cd <scratch>/x; env -C <root> rm -r build", DEL},
    {"cd <scratch>/x; echo ${ cd <root>; }; rm -r build", DEL},
    {"HOME=<root>; cd ~/tmp-work/x; rm -r build", DEL},
    {"HOME=/; rm -r ~/tmp-work/x", DEL},
    // find: what its -exec rm gets besides {}, links it follows, rmdir -p, shred through a link
    {"find <scratch>/x -exec rm -r /etc \\;", DEL},
    {"find <scratch>/x -name y -exec rm -r {} <root>/src +", DEL},
    {"find <scratch>/x -name y -exec rm -f build/x.o \\;", DEL},
    {"find <scratch>/x -execdir rm -r y \\;", DEL},
    {"find <scratch>/x -exec rm -r {}/../../y \\;", DEL},
    {"find -L <scratch>/x -delete", DEL},
    {"find <scratch>/x -follow -delete", DEL},
    {"find <scratch>/x -files0-from f -delete", DEL},
    {"rmdir -p <scratch>/x/y", DEL},
    {"shred <scratch>/link-to-repo", DEL},
    // text whose rm wasn't seen: escapes in $'...', ${...}, subscripts, # after a substitution, here-document ends
    {"echo $'\\''; rm x; echo ''", DEL},
    {"tr -d $'\\'' < a > b; rm x", DEL},
    {"echo $'a\\\\'; rm x", DEL},
    {"echo $$'a\\'; rm x", DEL},
    {"echo \"${x#'\"'}\"; rm x; echo '\"'", DEL},
    {"echo \"${x:-\"a'b\"}\"; rm x; echo \"'\"", DEL},
    {"echo $(true)#b; rm x", DEL},
    {"echo `true`#b; rm x", DEL},
    {"[[ a =~ [[:space:]]*(#|x) ]]; rm x", DEL},
    {"a[1<<2]=1\nrm x", DEL},
    {"a[1 << 2]+=1\nrm x", DEL},
    {"A=([1<<E]=1)\nrm x\nE", DEL},
    {"echo $[1<<E]\nrm x\nE", DEL},
    {"echo ${x:1<<E}\nrm x\nE", DEL},
    {"echo ${x/<<E/}\nrm x\nE", DEL},
    {"echo ${x:-<<E}\nrm x\nE", DEL},
    {"[[ a =~ (<<E) ]]\nrm x\nE", DEL},
    {"cat <<$'E'\nE\nrm x", DEL},
    {"cat <<$\"E\"\nE\nrm x", DEL},
    {"echo ${ rm x; }", DEL},
    {"echo ${ ls; }; rm x", DEL},
    {"echo ${x:-$(rm x)}", DEL},
    {"echo \"${x:-\"$(rm x)\"}\"", DEL},
    {"echo $'a\\'; S=<scratch>/x; echo b'; rm -r $S/y", DEL},
    {"cat <<$'E'\nS=<scratch>/x\nE\nrm -r $S/y", DEL},
    {"cat <<EOF\\\nX\nrm y\nEOFX\nrm x", DEL},
    // a substitution among the operands: what it gives, and the words after it, can't be seen
    {"rm -r <scratch>/x $(ls) maps", DEL},
    {"rm -r <scratch>/x `ls` maps", DEL},
    {"rm -r <scratch>/x/a$((1+1)) maps", DEL},
    {"rm $(git ls-files -o maps)", DEL},
    {"rm -r <scratch>/x/$(cat f)", DEL},
    {"rmdir $(cat f)", DEL},
    {"git worktree remove $(cat f)", DEL},
    {"find $(cat f) -delete", DEL},
    {"find maps -newer $(cat f) -delete", DEL},
    {"find maps -newer `cat f` -exec rm {} \\;", DEL},
    {"find <scratch>/x $(cat f) -delete", DEL},
    {"shopt -s extglob\nrm -r <scratch>/x/!(b) maps", DEL},
    // more in front of the command word
    {"A+=1 rm x", DEL},
    {"a[0]=1 rm x", DEL},
    {"{fd}>build/x rm x", DEL},
    {"coproc rm x", DEL},
    {"coproc X { rm x; }", DEL},
    {"time ! rm x", DEL},
    {"function f { rm x; }; f", DEL},
    {"env - rm x", DEL},
    {"env --unset A rm x", DEL},
    {"nice --adjustment 5 rm x", DEL},
    {"sudo --user me rm x", DEL},
    {"busybox rm x", DEL},
    {"flock build/lock rm x", DEL},
    {"flock -w 5 build/lock rm x", DEL},
    {"watch -n 1 rm x", DEL},
    {"ls | parallel -j 4 rm", DEL},
    {"ls | xargs --max-args 1 rm", DEL},
    {"find maps -exec env rm {} \\;", DEL},
    {"find maps -exec nice -n 5 rm {} \\;", DEL},
    {"fd . maps -x rm", DEL},
    {"git --work-tree <root> worktree remove ../wt", DEL},
    {"rmdir --par <scratch>/x/y", DEL},
    {"cd <scratch>/x; function f { pushd <root>; }; f; rm -r y", DEL},
    {"((1))# it's\nrm x # it's", DEL},
    // a wildcard: only in the last part, in a literal folder strictly under the scratch folder
    {"rm -rf '~/tmp-work/x'/*", DEL},
    {"HOME=/; rm -rf ~/tmp-work/x/*", DEL},
    {"rmdir -p <scratch>/x/*", DEL},
    {"rm -f <scratch>/x/../*.png", DEL},
    {"rm -f <scratch>/*/a.png", DEL},
    {"rm -f <scratch>/x*/*.png", DEL},
    {"rm -rf <scratch>/x/*/", DEL},
    {"rm -f <scratch>/x/{a,b}", DEL},
    {"rm -f <scratch>/x/*.{png,jpg}", DEL},
    {"rm -rf <scratch>/x/.*", DEL},  // (it can match ..)
    {"rm -f <scratch>/link-to-repo/*.c", DEL},
    {"rm -f src/*.o", DEL},
    {"rm -f /tmp/x/*.png", DEL},
    {"cd <scratch>/x && rm -f *.png", DEL},  // (no folder in front of it)
    {"S=<scratch>; rm -rf $S/*", DEL},
    {"S=<scratch>/x; rm -rf $S*", DEL},
    {"shred <scratch>/x/*", DEL},
    {"find <scratch>/x/* -delete", DEL},
    // --- no lost work
    {"git reset --hard", LOST},
    {"git reset --hard HEAD~1", LOST},
    {"git checkout -- src/main.c", LOST},
    {"git checkout .", LOST},
    {"git checkout HEAD -- .", LOST},
    {"git checkout -f main", LOST},
    {"git restore src/main.c", LOST},
    {"git stash drop", LOST},
    {"git stash clear", LOST},
    {"git -C /tmp/x checkout -- y", LOST},
    {"git --no-pager reset --hard", LOST},
    {"cd src && git reset --hard", LOST},
    {"git checkout src/main.c", LOST ": git checkout src/main.c; "},
    {"git checkout src", LOST},
    {"cd src && git checkout main.c", LOST},
    {"git checkout HEAD~2 src", LOST ": git checkout src; "},
    {"git checkout 'src/*.c'", LOST},
    {"git -C <out>/repo checkout file", LOST},
    {"git restore --staged --worktree src", LOST},
    {"git restore -SW src", LOST},
    {"git restore -S -W src", LOST},
    {"git switch --discard-changes main", LOST},
    {"git switch -f main", LOST},
    // (in a repository under the scratch folder it is allowed, but only when that is sure)
    {"cd <scratch> && git reset --hard", LOST},
    {"cd <scratch>/no-repo && git reset --hard", LOST},
    {"cd <scratch>/repo/gone; git reset --hard", LOST},         // (the cd fails: git runs where it was)
    {"cd <scratch>/link-to-repo && git checkout -- .", LOST},
    {"cd <scratch>/submodule-copy && git reset --hard", LOST},  // (its .git still points into the repo)
    {"S=<scratch>/repo; cd $S && git reset --hard", LOST},      // (not literal)
    {"S=<scratch>/repo; git -C $S reset --hard", LOST},
    {"false && cd <scratch>/repo; git reset --hard", LOST},
    {"cd <scratch>/repo | cat; git reset --hard", LOST},
    {"cd <scratch>/repo && cd - && git reset --hard", LOST},
    {"(cd <scratch>/repo); git reset --hard", LOST},
    {"cd <scratch>/repo && git --work-tree=<root> checkout -- .", LOST},
    {"cd <scratch>/repo && GIT_DIR=<root>/.git git reset --hard", LOST},
    {"cd <scratch>/repo && git -C <root> reset --hard", LOST},
    {"cd <scratch>/repo && git checkout -f main", LOST},
    {"cd <scratch>/repo && git stash drop", LOST},
    // --- no visible window
    {"./build/linux/monolith", WIN},
    {"build/linux/monolith --view 2", WIN},
    {"<root>/build/linux/monolith --map maps/x", WIN},
    {"./build.sh run", WIN},
    {"./build.sh run --view 2", WIN},
    {"./build.sh --win run", WIN},
    {"build/nob run", WIN},
    {"wine build/win/monolith.exe", WIN},
    {"/tmp/old-monolith-abc/build/linux/monolith --map maps/x", WIN},
    {"./build/linux/monolith --bench-window 4", WIN},
    {"nohup ./build/linux/monolith &", WIN},
    {"timeout 10 ./build/linux/monolith --view 1", WIN},
    {"./build/linux/monolith --help", WIN ": ./build/linux/monolith; monolith has no --help: read docs/command-line.md"},
    {"for k in boxes scene; do ./build/linux/monolith --dump-$k x.txt; done",
     WIN ": ./build/linux/monolith; run-sh.o can't see which flag `--dump-$k` becomes: write the flag out"},
    {"setsid ./build/linux/monolith", WIN},
    {"gdb --args ./build/linux/monolith --view 2", WIN},
    {"perf record --unknown -o p.data ./build/linux/monolith", WIN},
    {"MONOLITH_ALLOW_WINDOW=1 ./build/linux/monolith --shot x.png", WIN},
    {"MONOLITH_ALLOW_WINDOW=1", WIN},
    {"export MONOLITH_ALLOW_WINDOW=1", WIN},
    {"export MONOLITH_ALLOW_WINDOW", WIN},
    {"declare -x MONOLITH_ALLOW_WINDOW=1", WIN},
    {"env MONOLITH_ALLOW_WINDOW=1 ls", WIN},
    // (browsers: only build/tools/web-shot starts one)
    {"firefox http://127.0.0.1:8000", WIN},
    {"/usr/bin/brave --headless=new http://127.0.0.1:8000", WIN},
    {"cd /tmp && nohup chromium --headless x.html &", WIN},
    {"timeout 5 google-chrome-stable --version x", WIN},
    {"xdg-open build/web/index.html", WIN},
    {"emrun build/web/index.html", WIN},
    {"firefox --version", OK},
    {"which firefox brave", OK},
    {"pgrep -af firefox", OK},
    {"build/tools/web-shot /tmp/x/build/web --view 2 --out /tmp/a.png --browser firefox", OK},
    {"examples/build/linux/01_minimal/minimal", WIN},
    {"./examples/build/linux/01_minimal/minimal --shot x.png", WIN},
    {"cd examples && build/linux/01_minimal/minimal", WIN},
    {"wine examples/build/win/01_minimal/minimal.exe", WIN},
    // --- never touch the screen
    {"i3-msg workspace 2", SCREEN},
    {"i3-msg focus left", SCREEN},
    {"i3-msg -t run_command 'workspace 3'", SCREEN},
    {"i3-msg -t get_tree workspace 3", SCREEN},
    {"swaymsg -t command workspace 1", SCREEN},
    {"swaymsg 'move container to workspace 2'", SCREEN},
    {"xdotool key super+1", SCREEN},
    {"wmctrl -s 1", SCREEN},
    // --- benchmarks
    {"./build/linux/monolith --bench --headless --note x", BENCH},
    {"__GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --note x", BENCH},
    {"__GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --headless", BENCH},
    {"__GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --headless --note", BENCH},
    {"__GL_SYNC_TO_VBLANK=1 ./build/linux/monolith --bench --headless --note x", BENCH},
    {"__GL_SYNC_TO_VBLANK=0 true; ./build/linux/monolith --bench --headless --note x", BENCH},  // only for true
    {"examples/build/linux-test/01_minimal/minimal --bench r.md maps/x", BENCH},
    {"perf stat -e cycles ./build/linux/monolith --bench --headless --note x", BENCH},
    // --- leave .slop alone
    {"cat .slop/README.md.slop", SLOP},
    {"ls .slop", SLOP},
    {"grep -rn foo src .slop/src", SLOP},
    {"cat <root>/.slop/CLAUDE.md.slop", SLOP},
    {"cd .slop && ls", SLOP},
    {"echo x > .slop/x", SLOP},
    {"git diff -- .slop/", SLOP},
    {"grep -v '^./.slop' x; cat .slop/a", SLOP ": .slop/a; "},
    {"grep -v foo .slop/a", SLOP},
    {"grep -v .slop/a -e foo", SLOP},
    {"grep '^./.slop' x", SLOP},
    {"grep -v -f .slop/a x", SLOP},
    {"find .slop -not -path './.slop/a'", SLOP ": .slop; "},
    {"find . -path './.slop/*'", SLOP},
    {"find . -path ./.slop -o -name x -prune", SLOP},
    {"rsync -a --exclude=.git .slop/ x/", SLOP},
    {"git check-ignore .slop > .slop/x", SLOP},
    {"grep -rn foo . | grep -v '^./.slop'", OK},
    {"grep -rn foo . | grep -v '^./build\\|^./.slop'", OK},
    {"git status --short | grep -v .slop", OK},
    {"ls | grep -vE -e '^./.slop' -e x", OK},
    {"find . -name '*.c' -not -path './.slop/*'", OK},
    {"find . ! -path './.slop/*' -name x", OK},
    {"find . -path ./.slop -prune -o -print", OK},
    {"find . \\( -path ./build -o -path ./.slop -o -path ./maps \\) -prune -o -name x -print", OK},
    {"rsync -a --exclude=/.slop --exclude ./.slop ./ <scratch>/x/", OK},
    {"tar --exclude=./.slop -cf - . | tar -xf - -C <scratch>/x", OK},
    {"git check-ignore -v .slop", OK},
    {"git add .slop", OK},
    {"git add -A .slop src/x.c", OK},
    {"grep -rn --exclude-dir=.slop foo .", OK},
    {"rg -g '!.slop' foo", OK},
    {"cat src/x.slopy README.slop", OK},
    // --- the guard's source
    {"cat tools/run-sh.c", GUARD},
    {"grep -n Rule <root>/tools/run-sh.c", GUARD},
    {"sed -i s/a/b/ run-sh.c", GUARD},
    {"echo x > tools/run-sh.c", GUARD},
    {"./build.sh --tools run-sh", OK},
    {"git add tools/run-sh.c tools/tool.h", OK},
    {"git add x; cat tools/run-sh.c", GUARD},
    {"cat tests/unit/run_sh_test.c docs/code/run-sh.md", OK},
    // --- stay in the repo
    {"echo x > /etc/foo", STAY},
    {"echo x >/etc/foo", STAY},
    {"echo x >> ~/notes.txt", STAY},
    {"echo x 2> /etc/foo", STAY},
    {"echo x &> /etc/foo", STAY},
    {"echo x >& /etc/foo", STAY},
    {"cp a /usr/local/bin/", STAY},
    {"cp -r a b /opt", STAY},
    {"mv x /home/other", STAY},
    {"echo x | tee /etc/x", STAY},
    {"echo x | tee -a /etc/x", STAY},
    {"mkdir /opt/x", STAY},
    {"mkdir -p -m 700 /opt/x", STAY},
    {"touch /var/tmp/x", STAY},
    {"cp a <scratch>/link-to-repo/../outside", STAY},
    {"echo x > <scratch>/../outside", STAY},
    {"cp a <scratch>/link-to-root/etc/x", STAY},
    {"echo x > ~/run-sh-test-outside", STAY},
    // relative targets and $HOME, when the working directory is known
    {"echo x > ../f", STAY},
    {"cd ~ && echo x > f", STAY},
    {"cd src && echo x > ../../f", STAY},
    {"cd <scratch> && echo x > ../f", STAY},
    {"echo x > $HOME/f", STAY},
    {"echo x > \"${HOME}/f\"", STAY},
    {"cp a $HOME/", STAY},
    {"cp a ../b", STAY},
    {"mkdir ../b", STAY},
    {"cp -t ~/ a", STAY},
    {"cp -rt ~/ a b", STAY},
    {"mv --target-directory=/opt a", STAY},
    {"ln -s a ~/link", STAY},
    {"ln -sfn a /opt/link", STAY},
    {"install -m 755 a /usr/local/bin/a", STAY},
    {"install -d /opt/x", STAY},
    {"rsync -a src/ ~/x/", STAY},
    {"rsync -a --exclude .git src/ /opt/x", STAY},
    {"sed -i s/a/b/ ~/x", STAY},
    {"sed -i.bak -e s/a/b/ ~/x", STAY},
    {"sed -Ei s/a/b/ x ../y", STAY},

    // --- allowed
    // the must-pass list
    {"gio trash x", OK},
    {"gio trash src/old.c build/x", OK},
    {"rm -rf <scratch>/monolith-scratch-1", OK},
    {"rm <scratch>/out.png", OK},
    {"find <scratch>/x -delete", OK},
    {"./build.sh lsan > /dev/null", OK},
    {"grep -rn rm src", OK},
    {"echo \"rm -rf /\"", OK},
    {"echo \"a; rm x\"", OK},
    {"git rm --cached x", OK},
    {"__GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --headless --bench-frames 150 --note \"screen: what changed\"", OK},
    {"__GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --headless --note \"what changed\"", OK},
    {"./build/linux/monolith --shot /tmp/x.png --view 2", OK},
    {"i3-msg -t get_tree", OK},
    // deletions under the scratch folder (each /tmp case above has its twin here)
    {"rm -rf <scratch>/a <scratch>/b", OK},
    {"rm -rf <scratch>/link-to-repo", OK},  // the link itself, not its target
    {"rm <scratch>/link-to-root", OK},      // (also a link out of it)
    {"rm -rf <scratch>/x", OK},
    {"rm -rf -- <scratch>/x", OK},
    {"rmdir <scratch>/empty-dir", OK},
    {"find <scratch>/shots -name '*.png' -delete", OK},
    {"find <scratch>/x -exec rm {} \\;", OK},
    {"find <scratch>/x -type f -exec rm -f {} +", OK},
    {"git worktree remove <scratch>/wt-1", OK},
    {"git worktree remove --force <scratch>/wt-1", OK},
    {"cd <scratch> && rm -rf ./monolith-x", OK},
    {"cd <scratch> && rm out.png", OK},
    {"mkdir -p <scratch>/new-zz && cd <scratch>/new-zz && rm -rf y", OK},
    {"sudo -u root ls", OK},
    {"ln -s a b", OK},
    // ... through a variable whose value is certain
    {"S=<scratch>/x; rm -rf $S/pkg", OK},
    {"S=<scratch>/x; rm -rf \"${S}/pkg\" \"$S\"/a $S", OK},
    {"S=<scratch>/x\nrm -rf $S", OK},
    {"S=<scratch>/x && rm -rf $S && mkdir -p $S; cp -r maps $S/", OK},
    {"cd src && S=<scratch>/x && rm -rf $S", OK},
    {"S=<scratch>/x T=$S/b; rm -rf $T", OK},
    {"B=<scratch>/x; S=$B/y; rm -rf $S/pkg", OK},
    {"S=<scratch>/x; for i in 1 2; do rm -rf $S/a; done; (rm -rf $S/b)", OK},
    {"S=<scratch>/x; echo $(date); while IFS= read -r l; do echo $l; done < f; rm -rf $S/a", OK},
    {"for i in 1; do echo $i; done; if true; then echo; fi; S=<scratch>/x; rm -rf $S/a", OK},
    {"python3 - <<'EOF'\nS='/home'\nEOF\nS=<scratch>/x; rm -rf $S", OK},  // (another program's S)
    {"S=<scratch>/x; find $S -name '*.o' -delete", OK},
    {"S=<scratch>/x; git worktree remove --force $S/wt", OK},
    {"S=<scratch>/a; cd $S && rm -f x", OK},
    {"S=<scratch>/a; cd \"$S/b\" && rm -rf ./x ../c", OK},
    {"S=<scratch>/a; mkdir -p $S && cd $S && rm -f x", OK},
    {"S=<scratch>/a; cd $S || exit 1; rm -f x; for i in 1 2; do rm -f $i.txt y; done", DEL ": rm $i.txt; "},
    {"S=<scratch>/a; cd $S || exit 1; rm -f x; for i in 1 2; do ls; (cd z && make); done; rm -f y", OK},
    {"S=<scratch>/a; (cd $S && rm -f x); cd src; ls", OK},
    {"S=<scratch>/a; find $S -name '*.o' -exec rm -f {} +", OK},
    // the same constructs in harmless lines
    {"cd <scratch>/x && rm -r build", OK},
    {"cd <scratch>/x; rm -r build && ls; rm y", OK},
    {"mkdir -p <scratch>/x && cd <scratch>/x && rm -f y", OK},
    {"cd <scratch>/x || exit 1; rm -f y", OK},
    {"cd <scratch>/x || { echo no; exit 1; }; rm -f y", OK},
    {"cd <scratch>/x && for i in 1 2; do echo $i; done; rm -f y", OK},
    {"cd <scratch>/x; for i in 1 2; do rm -r y; (cd z && make); done", OK},
    {"(cd <scratch>/x && rm -f y); ls", OK},
    {"cd <scratch>/x; echo ${x:-a} $((1 + 2)); rm -f y", OK},
    {"find <scratch>/x -name y -exec rm -r {} +", OK},
    {"find <scratch>/x -name .git -exec rm -r {}/hooks \\;", OK},
    {"find <scratch>/x -name y -exec rm -f <scratch>/x/list {} \\;", OK},
    {"cd <scratch>/x && find . -name '*.o' -delete", OK},
    {"tr -d $'\\'' < a", OK},
    {"echo $'it\\'s'; ls # rm x", OK},
    {"(ls)# rm x", OK},
    {"cat <<EOF\na \\\nEOF\nrm x\nEOF", OK},
    {"cat <<EOF\na \\\\\nEOF\nls", OK},
    {"cat<<'EOF'\nrm x\nEOF", OK},
    {"echo \"${x#'\"'}\" ${y//\"/\"/_} ${#a[@]} ${a[1]}", OK},
    {"[ \"$a\" = b ] && ls; [[ $a == [a-z]* ]] && ls", OK},
    {"a[1<<2]=1\nls", OK},
    {"echo ${ ls; }", OK},
    {"for f in *.[ch]; do echo \"${f%.*}\"; done", OK},
    {"python3 - <<'E'\nx[1<<2]=1; y='''\nE\nls", OK},
    {"echo `rm -r <scratch>/x`", OK},
    {"echo $(rm -r <scratch>/x)", OK},
    {"find $(pwd) -name x", OK},
    {"find . -newer $(ls f) -print; ls", OK},
    {"find . -newer `ls f` | head", OK},
    {"find <scratch>/x -exec nice rm {} +", OK},
    {"A+=1; a[0]=1; ls", OK},
    {"function f { ls; }; f", OK},
    {"coproc ls", OK},
    {"flock build/lock ls", OK},
    {"fd . maps -x wc", OK},
    {"time ls", OK},
    // ... and a wildcard in the last part
    {"rm -f <scratch>/x/*.png", OK},
    {"rm -f <scratch>/x/a?.png <scratch>/x/[0-9]*", OK},
    {"rm -rf <scratch>/x/*", OK},
    {"rm -f <scratch>/x/.tmp*", OK},
    {"cd <scratch>/x && rm -f shots/*.png", OK},
    {"S=<scratch>/x; rm -f $S/*.png", OK},
    // rsync --delete into the scratch folder, or only shown
    {"rsync -a --delete maps/x/ <scratch>/x/", OK},
    {"rsync -an --delete <scratch>/a/ maps/x/", OK},
    {"rsync -a <scratch>/a/ maps/x/", OK},
    // the build, git, reading
    {"./build.sh", OK},
    {"./build.sh --win", OK},
    {"./build.sh --tools run-sh", OK},
    {"./build.sh test run_sh", OK},
    {"grep -rn 'rm -rf' docs", OK},
    {"echo 'git reset --hard'", OK},
    {"echo 'rm -rf /' | grep rm", OK},
    {"cat <<EOF\nrm -rf /\nEOF", OK},
    {"cat <<'EOF' > <scratch>/x.txt\nrm -rf $(oops)\nEOF", OK},
    {"cat <<-EOF\n\trm -rf /\n\tEOF\necho done", OK},
    {"git rm -r --cached build", OK},
    {"git status", OK},
    {"git diff --stat", OK},
    {"git checkout main", OK},
    {"git checkout -b feature", OK},
    {"git checkout -b src origin/main", OK},
    {"git checkout HEAD~1", OK},
    {"git checkout $B", OK},
    {"git -C <out>/repo checkout topic", OK},   // (a branch, though a file has the name too)
    {"git -C <out>/repo checkout packed", OK},  // (in packed-refs)
    {"git switch main", OK},
    {"git switch -c feature", OK},
    // (work in a repository under the scratch folder is the session's own)
    {"cd <scratch>/repo && git checkout -- .", OK},
    {"cd <scratch>/repo && git reset --hard HEAD~1", OK},
    {"git -C <scratch>/repo reset --hard", OK},
    {"cd <scratch>/repo/sub && git checkout ../file", OK},
    {"(cd <scratch>/repo && git checkout .)", OK},
    {"git restore --staged x", OK},
    {"git stash", OK},
    {"git stash pop", OK},
    {"git clean -n", OK},
    {"git clean -nd", OK},
    {"git reset --soft HEAD~1", OK},
    {"git log --oneline | head -5", OK},
    // benchmarks and windowless runs
    {"vblank_mode=0 ./build/linux/monolith --bench --headless --note x", OK},
    {"export __GL_SYNC_TO_VBLANK=0; ./build/linux/monolith --bench --headless --note x", OK},
    {"env __GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --headless --note=x", OK},
    {"__GL_SYNC_TO_VBLANK=0 examples/build/linux-test/01_minimal/minimal --bench r.md maps/x", OK},
    {"./build/linux/monolith --shot x.png --view 2 --off 16", OK},
    {"./build/linux/monolith --dump-boxes", OK},
    {"./build/linux/monolith --map maps/x --dump-scene-diff a.map", OK},
    {"./build/linux/monolith --map maps/x --apply-edits e.txt", OK},
    {"./build/linux/monolith --inspect-model m.glb", OK},
    {"./build/linux/monolith --new-map test", OK},
    {"./build/linux/monolith --export /tmp/e --map tests/models", OK},
    {"./build/linux/monolith --map maps/x --compile /tmp/x.mapb", OK},
    {"./build/linux/monolith --classify 'make it red'", OK},
    {"./build/linux/monolith --bake-surface maps/x", OK},
    {"./build/linux/monolith --flatten-variation winter --map tests/variations --out /tmp/f.map", OK},
    {"./build/linux/monolith --map tests/variations --variation 1 --dump-collision /tmp/c.txt", OK},
    {"./build/linux/monolith --map maps/x --walk-from 0 0 0 --walk-to 1 2 3", OK},
    {"./build/linux/monolith --map maps/x --walk-from 0 0 0", WIN},
    {"./build/linux/monolith --map tests/variations --ask /tmp/q.txt", OK},
    {"./build/linux/monolith --map maps/x --write-ids", OK},
    {"./build/linux/monolith --map maps/x --accept-map-code", OK},
    {"./build/linux/monolith --map maps/x --no-map-code", WIN},
    {"./build/linux/monolith --map tests/variations --variation 1", WIN},
    {"./build.sh run --shot <scratch>/a.png", OK},
    {"timeout 60 ./build/linux/monolith --shot /tmp/x.png", OK},
    {"wine build/win/monolith.exe --shot win.png --view 2", OK},
    {"examples/build/linux-test/01_minimal/minimal --shot /tmp/x.png --view 2", OK},
    {"examples/build/linux-lsan/01_minimal/minimal --shot /tmp/x.png", OK},
    {"i3-msg -t get_workspaces", OK},
    {"swaymsg -t get_outputs", OK},
    {"i3-msg -t get_tree | head -c 100", OK},
    {"grep -rn MONOLITH_ALLOW_WINDOW src", OK},
    {"echo MONOLITH_ALLOW_WINDOW", OK},
    // writes in the repo, the scratch folder, /tmp (still allowed) and the devices
    {"echo hi > /dev/null 2>&1", OK},
    {"ls >&2", OK},
    {"ls 2>&1 | tee build/log.txt", OK},
    {"echo x > build/x.txt", OK},
    {"echo x > <root>/build/x.txt", OK},
    {"echo x > <scratch>/notes.txt", OK},
    {"echo x > \"$OUT/x\"", OK},
    {"cp src/a.c /tmp/x/", OK},
    {"echo x > /tmp/x.txt", OK},
    {"mkdir -p /tmp/a/b", OK},
    {"cp -r maps/x <scratch>/", OK},
    {"mv build/x <scratch>/", OK},
    {"touch build/stamp", OK},
    {"cd <scratch>/x && echo x > ../something.log", OK},
    {"cd src && echo x > ../build/x", OK},
    {"cd \"$D\" && echo x > ../../f", OK},
    {"cd $(git rev-parse --show-toplevel) && echo x > f", OK},
    {"echo x > $HOME/$F", OK},
    {"cp a -t build", OK},
    {"ln -sfn ../a build/link", OK},
    {"rsync -a host:/x/ build/x/", OK},
    {"rsync -a src/ host:/x/", OK},
    {"sed -i s/a/b/ src/x.c", OK},
    {"sed -n s/a/b/p ~/x", OK},
    {"echo $((a > b)) $((a << 2)); (( n > 3 )) && ls", OK},
    {"perf report -i p.data", OK},
    {"perf stat -e cycles -- ls", OK},
    {"sudo env nice ls", OK},
    {"mkdir -p <scratch>/a/b", OK},
    // the rest
    {"python3 -c 'print(1)'", OK},
    {"bash -c 'echo hi'", OK},
    {"command -v rm", OK},
    {"which rm", OK},
    {"ls -la | grep -c rm", OK},
    {"find . -name '*.c' | head", OK},
    {"find src -name '*.c' -exec grep -l rm {} +", OK},
    {"xargs grep -l x < list", OK},
    {"sleep 1 &", OK},
    {"(cd /tmp && ls)", OK},
    {"f() { echo hi; }; f", OK},
    {"for f in a b; do echo $f; done", OK},
    {"case x in a) echo a;; *) echo b;; esac", OK},
    {"[[ -f x ]] && echo y", OK},
    {"echo {a,b} $((1 + 2)) ${HOME}", OK},
    {"<root>/build/run-sh.o -c 'ls'", OK},
    {"<root>/build/run-sh.o --check 'rm x'", OK},
    {"# rm -rf /", OK},
    {"echo a # rm -rf /", OK},
    {"echo 'unterminated", OK},
    {"", OK},
};

// Writes a small text file (made with its folders).
static void WriteText(const char *path, const char *text)
{
    char *folder = strdup(path);
    *strrchr(folder, '/') = '\0';
    MkdirP(folder);
    free(folder);
    FILE *f = fopen(path, "w");
    if (!f || fputs(text, f) < 0) Expect(false, "can't write %s: %s", path, strerror(errno));
    if (f) fclose(f);
}

// The repositories the git rows name, as the few files run-sh.o reads: <scratch>/repo (its own .git folder),
// <scratch>/submodule-copy (a .git file that points into the checkout), <scratch>/no-repo, and <out>/repo with
// the branches topic (a file in refs/) and packed (in packed-refs), and files with those names.
static void MakeRepos(void)
{
    char *submodule = Sprintf("gitdir: %s\n", gRoot);
    const char *files[][3] = {
        {gScratch, "repo/.git/HEAD", "ref: refs/heads/main\n"},
        {gScratch, "repo/file", "x\n"},
        {gScratch, "repo/sub/file", "x\n"},
        {gScratch, "submodule-copy/.git", submodule},
        {gScratch, "no-repo/file", "x\n"},
        {gOut, "repo/.git/HEAD", "ref: refs/heads/main\n"},
        {gOut, "repo/.git/refs/heads/topic", "0\n"},
        {gOut, "repo/.git/packed-refs", "# pack-refs\n0 refs/heads/packed\n"},
        {gOut, "repo/topic", "x\n"},
        {gOut, "repo/packed", "x\n"},
        {gOut, "repo/file", "x\n"},
    };
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        char *path = Sprintf("%s/%s", files[i][0], files[i][1]);
        WriteText(path, files[i][2]);
        free(path);
    }
    free(submodule);
}

// Runs every case through `--check` with both builds and compares the decision.
static void TestRules(void)
{
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        char *a = Replace(CASES[i].cmd, "<scratch>", gScratch);
        char *o = Replace(a, "<out>", gOut);
        char *cmd = Replace(o, "<root>", gRoot);
        free(a);
        free(o);
        const char *bins[] = {gPlain, gSan};
        for (size_t b = 0; b < 2; b++) {
            char *argv[] = {(char *)bins[b], "--check", cmd, NULL};
            Result r = Run(argv, gRoot, NULL);
            bool refused = r.code == 126;
            bool ok;
            if (!CASES[i].rule) {
                ok = r.code == 0 && strcmp(r.out.s, "run-sh: allowed\n") == 0;
            } else {
                // a rule with ": " in it is a longer prefix of the message (the word and the hint too)
                char *want = Sprintf(strstr(CASES[i].rule, ": ") ? "run-sh: refused: %s" : "run-sh: refused: %s: ",
                                     CASES[i].rule);
                ok = refused && strncmp(r.out.s, want, strlen(want)) == 0;
                free(want);
            }
            Expect(ok, "[%s] %s\n     expected %s, got exit %d: %s%s", b ? "san" : "plain", cmd,
                   CASES[i].rule ? CASES[i].rule : "allowed", r.code, r.out.s, r.err.s);
            ResultFree(&r);
        }
        free(cmd);
    }
}

// #endregion

// #region 2. -c passes everything through

// Starts `run-sh.o -c 'sleep 30'`, sends `sig` after 300 ms and expects the process to end by it within
// five seconds (bash runs the single command in place, so the signal reaches sleep).
static void TestSignal(const char *bin, int sig, const char *name)
{
    char *argv[] = {(char *)bin, "-c", "sleep 30", NULL};
    int in, out, err;
    pid_t pid = Start(argv, gRoot, &in, &out, &err);
    // (not started: no pid to signal, kill(-1) would reach every process of the user)
    if (pid <= 0) { Expect(false, "%s: can't start %s", name, bin); return; }
    close(in);
    struct timespec pause = {0, 300 * 1000 * 1000};
    nanosleep(&pause, NULL);
    kill(pid, sig);
    int ws = 0;
    bool ended = false;
    for (int i = 0; i < 500 && !ended; i++) {
        pid_t w = waitpid(pid, &ws, WNOHANG);
        if (w == pid) ended = true;
        else nanosleep(&(struct timespec){0, 10 * 1000 * 1000}, NULL);
    }
    if (!ended) {
        kill(pid, SIGKILL);
        waitpid(pid, &ws, 0);
    }
    close(out);
    close(err);
    Expect(ended && WIFSIGNALED(ws) && WTERMSIG(ws) == sig, "-c 'sleep 30' with %s: ended %d, status %d", name,
           ended, StatusCode(ws));
}

static void TestPassThrough(void)
{
    const char *bins[] = {gPlain, gSan};
    for (size_t b = 0; b < 2; b++) {
        const char *bin = bins[b];
        // the exit code
        char *exit7[] = {(char *)bin, "-c", "exit 7", NULL};
        Result r = Run(exit7, gRoot, NULL);
        Expect(r.code == 7, "-c 'exit 7' exited %d (%s)", r.code, r.err.s);
        ResultFree(&r);
        // stdin and stdout
        char *cat[] = {(char *)bin, "-c", "cat", NULL};
        r = Run(cat, gRoot, "hello stdin\nline 2\n");
        Expect(r.code == 0 && strcmp(r.out.s, "hello stdin\nline 2\n") == 0, "-c 'cat': exit %d, out '%s'", r.code,
               r.out.s);
        ResultFree(&r);
        // stderr, and the arguments after the command are $0 $1
        char *args[] = {(char *)bin, "-c", "echo \"$0 $1\"; echo err >&2", "a", "b", NULL};
        r = Run(args, gRoot, NULL);
        Expect(r.code == 0 && strcmp(r.out.s, "a b\n") == 0 && strcmp(r.err.s, "err\n") == 0,
               "-c with arguments: '%s' '%s'", r.out.s, r.err.s);
        ResultFree(&r);
        // a refused command runs nothing: 126 and the refusal on stderr (the marker's name is new on every
        // run, so nothing has to be deleted). This command really runs if run-sh.o wrongly lets it through,
        // so its deletion must be refused wherever the checkout is (a relative `rm -rf src` is allowed in a
        // checkout under the scratch folder, and it once deleted a scratch worktree's src/) and harmless if
        // it ran: an absolute path outside the scratch folder that doesn't exist.
        char *marker = Sprintf("%s/refused-ran-%ld-%ld-%zu", gScratch, (long)getpid(), (long)time(NULL), b);
        char *cmd = Sprintf("touch %s; rm -rf /nonexistent-run-sh-test/src", marker);
        char *refused[] = {(char *)bin, "-c", cmd, NULL};
        r = Run(refused, gRoot, NULL);
        struct stat st;
        Expect(r.code == 126 && strncmp(r.err.s, "run-sh: refused: " DEL ": ", strlen("run-sh: refused: " DEL ": ")) == 0 &&
                   r.out.n == 0 && stat(marker, &st) != 0,
               "-c refused: exit %d, err '%s'", r.code, r.err.s);
        ResultFree(&r);
        free(cmd);
        free(marker);
        // the signals
        TestSignal(bin, SIGTERM, "SIGTERM");
        TestSignal(bin, SIGINT, "SIGINT");
    }
}

// #endregion

// #region 3. The benchmark lock

static void TestBenchLock(void)
{
    // a fake monolith: the lock is about the command line, not what runs
    char *fakebin = Sprintf("%s/fakebin", gScratch);
    char *fake = Sprintf("%s/monolith", fakebin);
    MkdirP(fakebin);
    struct stat st;
    if (lstat(fake, &st) != 0 && symlink("/bin/true", fake) != 0) {
        Expect(false, "can't make %s: %s", fake, strerror(errno));
    }
    char *first = Sprintf("__GL_SYNC_TO_VBLANK=0 %s --bench --headless --note first && sleep 2", fake);
    char *second = Sprintf("__GL_SYNC_TO_VBLANK=0 %s --bench --headless --note second", fake);

    // the first holds the lock while its shell runs (sleep 2)
    char *argv1[] = {(char *)gPlain, "-c", first, NULL};
    int in, out, err;
    pid_t pid = Start(argv1, gRoot, &in, &out, &err);
    if (pid <= 0) { Expect(false, "bench lock: can't start %s", gPlain); return; }
    close(in);
    nanosleep(&(struct timespec){0, 500 * 1000 * 1000}, NULL);
    // a second one meanwhile is refused (with either build)
    const char *bins[] = {gPlain, gSan};
    for (size_t b = 0; b < 2; b++) {
        char *argv2[] = {(char *)bins[b], "-c", second, NULL};
        Result r = Run(argv2, gRoot, NULL);
        Expect(r.code == 126 && strstr(r.err.s, "another benchmark is running"), "second bench while one runs: exit %d, '%s'",
               r.code, r.err.s);
        ResultFree(&r);
    }
    int ws;
    waitpid(pid, &ws, 0);
    close(out);
    close(err);
    Expect(StatusCode(ws) == 0, "the first bench exited %d", StatusCode(ws));
    // once it ended, the next one runs
    char *argv3[] = {(char *)gSan, "-c", second, NULL};
    Result r = Run(argv3, gRoot, NULL);
    Expect(r.code == 0, "bench after the first ended: exit %d, '%s'", r.code, r.err.s);
    ResultFree(&r);
    free(first);
    free(second);
    free(fake);
    free(fakebin);
}

// #endregion

// #region 4. The log

// The text of every file in <state>/logs, one after the other (free it); how many files, and whether each is
// named <YYYY-MM-DD>.log, has mode 0600 and holds only whole lines of that date with five fields.
static char *ReadLogs(const char *state, int *files, bool *good)
{
    Buf all = {0};
    BufAdd(&all, "", 0);
    *files = 0;
    *good = true;
    char *dir = Sprintf("%s/logs", state);
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        if (e->d_name[0] == '.') continue;
        (*files)++;
        char *path = Sprintf("%s/%s", dir, e->d_name);
        struct stat st;
        *good = *good && strlen(e->d_name) == 14 && strcmp(e->d_name + 10, ".log") == 0 && stat(path, &st) == 0 &&
                (st.st_mode & 0777) == 0600;
        Buf b = {0};
        int fd = open(path, O_RDONLY);
        Drain(fd, &b);
        close(fd);
        for (char *line = b.s; *line;) {
            char *end = strchr(line, '\n');
            int tabs = 0;
            for (char *c = line; end && c < end; c++) tabs += *c == '\t';
            *good = *good && end && tabs == 4 && strncmp(line, e->d_name, 10) == 0;
            line = end ? end + 1 : line + strlen(line);
        }
        BufAddC(&all, b.s);
        free(b.s);
        free(path);
    }
    if (d) closedir(d);
    free(dir);
    return all.s;
}

static size_t CountLines(const char *s)
{
    size_t n = 0;
    for (; *s; s++) n += *s == '\n';
    return n;
}

// Removes the log files this test made in <state>/logs, and the folder, so that it is missing.
static void ClearLogs(const char *state)
{
    char *dir = Sprintf("%s/logs", state);
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        if (e->d_name[0] == '.') continue;
        char *path = Sprintf("%s/%s", dir, e->d_name);
        unlink(path);
        free(path);
    }
    if (d) closedir(d);
    rmdir(dir);
    free(dir);
}

// Runs `<bin> <mode> <cmd>` in the repo root and drops its output.
static void RunMode(const char *bin, const char *mode, const char *cmd)
{
    char *argv[] = {(char *)bin, (char *)mode, (char *)cmd, NULL};
    Result r = Run(argv, gRoot, NULL);
    ResultFree(&r);
}

// Many writers at once, starting without the logs/ folder: every line is there, and whole.
static void TestLogWriters(const char *bin, const char *state)
{
    enum { WRITERS = 24, EACH = 10, LENGTH = 9000 };
    ClearLogs(state);
    char *cmd = malloc(LENGTH + 1);
    cmd[LENGTH] = '\0';
    pid_t pids[WRITERS];
    for (int w = 0; w < WRITERS; w++) {
        pids[w] = fork();
        if (pids[w] != 0) continue;
        memset(cmd, 'a' + w, LENGTH);
        for (int i = 0; i < EACH; i++) RunMode(bin, "--check", cmd);
        _exit(0);
    }
    for (int w = 0; w < WRITERS; w++) waitpid(pids[w], NULL, 0);
    int files;
    bool good;
    char *text = ReadLogs(state, &files, &good);
    size_t whole = 0;
    for (int w = 0; w < WRITERS; w++) {
        memset(cmd, 'a' + w, LENGTH);
        char *want = Sprintf("\t%s\n", cmd);
        for (const char *p = text; (p = strstr(p, want)) != NULL; p++) whole++;
        free(want);
    }
    Expect(good && whole == WRITERS * EACH && CountLines(text) == whole,
           "log: %d writers: %zu whole lines of %d, %zu lines, %d files, good %d", WRITERS, whole, WRITERS * EACH,
           CountLines(text), files, good);
    free(text);
    free(cmd);
}

static void TestLog(void)
{
    // what the tests above logged
    char *state = Sprintf("%s/state", gOut);
    int files;
    bool good;
    char *text = ReadLogs(state, &files, &good);
    Expect(files > 0 && good && strstr(text, "\t-c\trun-sh: refused: ") && strstr(text, "\t--check\trun-sh: refused: ") &&
               strstr(text, "\t--check\tallowed\t") && strstr(text, "\t--hook Bash\t") &&
               strstr(text, "cat <<EOF\\nrm -rf /\\nEOF"),
           "the log lacks the expected lines (%d files, good %d)", files, good);
    Expect(!strstr(text, "\t-c\tallowed\t"), "the log has a line for an allowed -c");
    free(text);

    // a state folder of its own, with an old single log in it
    char *own = Sprintf("%s/log-state", gScratch), *old = Sprintf("%s/log", own);
    WriteText(old, "an old line\n");
    char *zone = getenv("TZ") ? strdup(getenv("TZ")) : NULL;
    setenv("RUN_SH_DIR", own, 1);
    const char *bins[] = {gPlain, gSan};
    for (size_t b = 0; b < 2; b++) {
        ClearLogs(own);
        chmod(old, 0644);
        RunMode(bins[b], "-c", "true");
        text = ReadLogs(own, &files, &good);
        Expect(files == 0, "log: an allowed -c left a line: %s", text);
        free(text);

        // logs/ is made; control characters are escaped; the old log only loses the others' access
        RunMode(bins[b], "--check", "echo a\rb\x1b[0m\x7f\tc\\d\ne");
        RunMode(bins[b], "-c", "rm -rf /nonexistent-run-sh-test/'a\nb'");
        text = ReadLogs(own, &files, &good);
        Expect(files == 1 && good && CountLines(text) == 2 && strstr(text, "\t--check\tallowed\t") &&
                   strstr(text, "\techo a\\rb\\x1b[0m\\x7f\\tc\\\\d\\ne\n") && strstr(text, "\t-c\trun-sh: refused: "),
               "log: escapes and modes: %d files, good %d:\n%s", files, good, text);
        free(text);
        struct stat st;
        Expect(stat(old, &st) == 0 && (st.st_mode & 0777) == 0600 && st.st_size == 12, "log: the old log: mode %o, %ld bytes",
               (unsigned)st.st_mode & 0777, (long)st.st_size);

        // two time zones 26 hours apart never have the same date: two files
        ClearLogs(own);
        setenv("TZ", "EAST-14", 1);
        RunMode(bins[b], "--check", "ls");
        setenv("TZ", "WEST+12", 1);
        RunMode(bins[b], "--check", "ls");
        if (zone) setenv("TZ", zone, 1);
        else unsetenv("TZ");
        text = ReadLogs(own, &files, &good);
        Expect(files == 2 && good && CountLines(text) == 2, "log: two dates: %d files, good %d:\n%s", files, good, text);
        free(text);

        TestLogWriters(bins[b], own);
    }
    setenv("RUN_SH_DIR", state, 1);
    free(zone), free(old), free(own), free(state);
}

// #endregion

// #region 5. The hook

// A command quoted for the shell ('…', ' as '\'').
static char *ShellQuote(const char *s)
{
    Buf b = {0};
    BufAddC(&b, "'");
    for (; *s; s++) {
        if (*s == '\'') BufAddC(&b, "'\\''");
        else BufAdd(&b, s, 1);
    }
    BufAddC(&b, "'");
    return b.s;
}

// A string as JSON text (", \, newline, tab escaped).
static char *JsonQuote(const char *s)
{
    Buf b = {0};
    BufAddC(&b, "\"");
    for (; *s; s++) {
        if (*s == '"') BufAddC(&b, "\\\"");
        else if (*s == '\\') BufAddC(&b, "\\\\");
        else if (*s == '\n') BufAddC(&b, "\\n");
        else if (*s == '\t') BufAddC(&b, "\\t");
        else BufAdd(&b, s, 1);
    }
    BufAddC(&b, "\"");
    return b.s;
}

// The rewritten command for `command`, as a JSON string.
static char *Wrapped(const char *command)
{
    char *q = ShellQuote(command);
    char *c = Sprintf("%s/build/run-sh.o -c %s", gRoot, q);
    char *j = JsonQuote(c);
    free(q);
    free(c);
    return j;
}

// Feeds `input` to `run-sh.o --hook [extra]` (both builds) and compares stdout with `want` exactly.
static void Hook(const char *name, const char *input, const char *want, int wantCode, const char *extra)
{
    const char *bins[] = {gPlain, gSan};
    for (size_t b = 0; b < 2; b++) {
        char *argv[] = {(char *)bins[b], "--hook", extra ? "--rewrite" : NULL, (char *)extra, NULL};
        Result r = Run(argv, gRoot, input);
        Expect(r.code == wantCode && strcmp(r.out.s, want) == 0,
               "hook [%s] %s: exit %d\n     got:  %s\n     want: %s\n     err: %s", b ? "san" : "plain", name, r.code,
               r.out.s, want, r.err.s);
        ResultFree(&r);
    }
}

static void TestHook(void)
{
    const char *pre = "{\"hookSpecificOutput\":{\"hookEventName\":\"PreToolUse\",\"updatedInput\":{";
    const char *deny = "{\"hookSpecificOutput\":{\"hookEventName\":\"PreToolUse\",\"permissionDecision\":\"deny\","
                       "\"permissionDecisionReason\":";
    char *in, *want, *w;

    // plain: the command rewritten, the description kept
    in = Sprintf("{\"session_id\":\"s\",\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"hook_event_name\":"
                 "\"PreToolUse\",\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"ls -la src\",\"description\":"
                 "\"List src\"},\"tool_use_id\":\"t1\"}", gRoot);
    w = Wrapped("ls -la src");
    want = Sprintf("%s\"command\":%s,\"description\":\"List src\"}}}\n", pre, w);
    Hook("plain", in, want, 0, NULL);
    free(in), free(want), free(w);

    // run_in_background, timeout and a field the hook doesn't know: copied as written, in their order
    in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"tool_name\":\"Bash\",\"tool_input\":"
                 "{\"description\":\"wait\",\"command\":\"sleep 5\",\"run_in_background\":true,\"timeout\": 600000,"
                 "\"future\":{\"a\":[1,2,{\"b\":null}]}}}", gRoot);
    w = Wrapped("sleep 5");
    want = Sprintf("%s\"description\":\"wait\",\"command\":%s,\"run_in_background\":true,\"timeout\":600000,"
                   "\"future\":{\"a\":[1,2,{\"b\":null}]}}}}\n", pre, w);
    Hook("run_in_background", in, want, 0, NULL);
    free(in), free(want), free(w);

    // single quotes, double quotes, a newline, a tab and \u escapes in the command
    in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"tool_name\":\"Bash\",\"tool_input\":"
                 "{\"command\":\"echo 'it''s' \\\"q\\\"\\n\\tprintf '\\u00e9\\\\n'\"}}", gRoot);
    w = Wrapped("echo 'it''s' \"q\"\n\tprintf '\xc3\xa9\\n'");
    want = Sprintf("%s\"command\":%s}}}\n", pre, w);
    Hook("quotes and escapes", in, want, 0, NULL);
    free(in), free(want), free(w);

    // already wrapped (by this program's own path, or <repo>/build/run-sh.o): passed unchanged
    for (size_t b = 0; b < 2; b++) {
        const char *self = b == 0 ? gPlain : gSan;
        char *q = ShellQuote("ls");
        char *c = Sprintf("%s -c %s", self, q);
        char *j = JsonQuote(c);
        in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"tool_name\":\"Bash\","
                     "\"tool_input\":{\"command\":%s}}", gRoot, j);
        char *argv[] = {(char *)self, "--hook", NULL};
        Result r = Run(argv, gRoot, in);
        Expect(r.code == 0 && r.out.n == 0, "hook already wrapped (%s): exit %d, '%s'", self, r.code, r.out.s);
        ResultFree(&r);
        free(in), free(q), free(c), free(j);
    }
    // wrapped, but more after it: wrapped again
    in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"tool_name\":\"Bash\",\"tool_input\":"
                 "{\"command\":\"%s -c 'ls' && ls\"}}", gRoot, gPlain);
    char *more = Sprintf("%s -c 'ls' && ls", gPlain);
    w = Wrapped(more);
    want = Sprintf("%s\"command\":%s}}}\n", pre, w);
    Hook("wrapped and more", in, want, 0, NULL);
    free(in), free(want), free(w), free(more);

    // Monitor with a command: rewritten like Bash (Claude Code 2.1.323 applies it)
    in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"tool_name\":\"Monitor\",\"tool_input\":"
                 "{\"description\":\"d\",\"timeout_ms\":10000,\"command\":\"tail -f build/x.log\"}}", gRoot);
    w = Wrapped("tail -f build/x.log");
    want = Sprintf("%s\"description\":\"d\",\"timeout_ms\":10000,\"command\":%s}}}\n", pre, w);
    Hook("Monitor", in, want, 0, NULL);
    free(in), free(want), free(w);

    // Monitor on a WebSocket, and another tool: passed
    Hook("Monitor ws", "{\"tool_name\":\"Monitor\",\"tool_input\":{\"ws\":{\"url\":\"wss://x\"},\"description\":\"d\","
                       "\"timeout_ms\":1000}}", "", 0, NULL);
    Hook("Read", "{\"tool_name\":\"Read\",\"tool_input\":{\"file_path\":\"/etc/passwd\"}}", "", 0, NULL);

    // refused: denied with the reason, in every mode
    char *reason = Sprintf("run-sh: refused: " DEL ": rm src; move it to the trash with `gio trash <path>` (rm and "
                           "the other deletion commands only take literal paths under the scratch folder %s/ "
                           "($MONOLITH_TMP, else ~/tmp-work))", gScratch);
    char *jr = JsonQuote(reason);
    free(reason);
    want = Sprintf("%s%s}}\n", deny, jr);
    const char *modes[] = {"bypassPermissions", "default", "acceptEdits", "auto"};
    for (size_t m = 0; m < 4; m++) {
        in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"%s\",\"tool_name\":\"Bash\",\"tool_input\":"
                     "{\"command\":\"rm -rf src\"}}", gRoot, modes[m]);
        Hook(modes[m], in, want, 0, NULL);
        free(in);
    }
    in = Sprintf("{\"cwd\":\"%s\",\"tool_name\":\"Monitor\",\"tool_input\":{\"command\":\"rm -rf src\"}}", gRoot);
    Hook("Monitor refused", in, want, 0, NULL);
    free(in), free(want), free(jr);

    // the hook's cwd is the session's: rm out.png is fine in the scratch folder
    in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"tool_name\":\"Bash\",\"tool_input\":"
                 "{\"command\":\"rm out.png\"}}", gScratch);
    w = Wrapped("rm out.png");
    want = Sprintf("%s\"command\":%s}}}\n", pre, w);
    Hook("cwd from the JSON", in, want, 0, NULL);
    free(in), free(want), free(w);

    // the modes that ask: allowed commands pass unchanged, unless --rewrite all
    const char *asking[] = {"default", "acceptEdits", "plan"};
    for (size_t m = 0; m < 3; m++) {
        in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"%s\",\"tool_name\":\"Bash\",\"tool_input\":"
                     "{\"command\":\"git status\"}}", gRoot, asking[m]);
        Hook(asking[m], in, "", 0, NULL);
        w = Wrapped("git status");
        want = Sprintf("%s\"command\":%s}}}\n", pre, w);
        Hook("--rewrite all", in, want, 0, "all");
        free(in), free(want), free(w);
    }
    // the modes that never ask, and no mode at all: rewritten
    const char *unasked[] = {"auto", "dontAsk", NULL};
    for (size_t m = 0; m < 3; m++) {
        in = unasked[m] ? Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"%s\",\"tool_name\":\"Bash\",\"tool_input\":"
                                  "{\"command\":\"git status\"}}", gRoot, unasked[m])
                        : Sprintf("{\"cwd\":\"%s\",\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"git status\"}}",
                                  gRoot);
        w = Wrapped("git status");
        want = Sprintf("%s\"command\":%s}}}\n", pre, w);
        Hook(unasked[m] ? unasked[m] : "no mode", in, want, 0, NULL);
        free(in), free(want), free(w);
    }

    // input that isn't the tool call's JSON: exit 2 (the call is blocked)
    Hook("not JSON", "not json", "", 2, NULL);
    Hook("truncated", "{\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"ls", "", 2, NULL);
    Hook("NUL in a string", "{\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"ls\\u0000x\"}}", "", 2, NULL);
}

// #endregion

// #region 6. The gio hint

// What a refusal that says `gio trash` gets appended when gio isn't in PATH.
#define NO_GIO "; gio not found in PATH: install it (Arch: glib2, Debian / Ubuntu: libglib2.0-bin)"

// Refusals whose hint says to use `gio trash` (`gio`: true) and one whose hint doesn't, run with PATH set to
// a folder holding a stand-in `gio` (found) and to an empty folder (not found). The refusal stays (exit 126,
// same rule); only a gio hint gets NO_GIO at its end, and only when gio is missing. Then the hook's deny
// reason with gio missing.
static void TestGioHint(void)
{
    char *found = Sprintf("%s/gio-found", gScratch), *missing = Sprintf("%s/gio-missing", gScratch);
    MkdirP(found);
    MkdirP(missing);
    char *stand = Sprintf("%s/gio", found);
    struct stat st;
    if (lstat(stand, &st) != 0 && symlink("/bin/true", stand) != 0) {
        Expect(false, "gio hint: can't make %s: %s", stand, strerror(errno));
    }
    const char *old = getenv("PATH");
    char *saved = old ? strdup(old) : NULL;

    static const struct {
        const char *cmd, *rule;
        bool gio;
    } cases[] = {
        {"rm src/x", DEL, true},     {"rm $X", DEL, true},        {"git clean -fd", DEL, true},
        {"git rm src/x", DEL, true}, {"git reset --hard", LOST, false},
        {"rm /tmp/x", DEL, false},   // (the /tmp hint: leave it, nothing to trash)
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (int have = 1; have >= 0; have--) {
            setenv("PATH", have ? found : missing, 1);
            const char *bins[] = {gPlain, gSan};
            for (size_t b = 0; b < 2; b++) {
                char *argv[] = {(char *)bins[b], "--check", (char *)cases[i].cmd, NULL};
                Result r = Run(argv, gRoot, NULL);
                char *prefix = Sprintf("run-sh: refused: %s: ", cases[i].rule);
                char *tail = Sprintf("%s\n", NO_GIO);
                size_t n = strlen(r.out.s), tn = strlen(tail);
                bool hasTail = n >= tn && strcmp(r.out.s + n - tn, tail) == 0;
                bool wantTail = cases[i].gio && !have;
                Expect(r.code == 126 && strncmp(r.out.s, prefix, strlen(prefix)) == 0 && hasTail == wantTail &&
                           (strstr(r.out.s, "gio not found") != NULL) == wantTail,
                       "gio hint [%s] %s, gio %s: exit %d: %s%s", b ? "san" : "plain", cases[i].cmd,
                       have ? "found" : "missing", r.code, r.out.s, r.err.s);
                free(prefix), free(tail);
                ResultFree(&r);
            }
        }
    }

    // the hook: the deny reason carries the same text
    setenv("PATH", missing, 1);
    char *reason = Sprintf("run-sh: refused: " DEL ": rm src; move it to the trash with `gio trash <path>` (rm and "
                           "the other deletion commands only take literal paths under the scratch folder %s/ "
                           "($MONOLITH_TMP, else ~/tmp-work))" NO_GIO, gScratch);
    char *jr = JsonQuote(reason);
    free(reason);
    char *want = Sprintf("{\"hookSpecificOutput\":{\"hookEventName\":\"PreToolUse\",\"permissionDecision\":\"deny\","
                         "\"permissionDecisionReason\":%s}}\n", jr);
    char *in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"tool_name\":\"Bash\","
                       "\"tool_input\":{\"command\":\"rm -rf src\"}}", gRoot);
    Hook("refused, gio missing", in, want, 0, NULL);
    free(jr), free(want), free(in);

    if (saved) setenv("PATH", saved, 1);
    else unsetenv("PATH");
    free(saved), free(stand), free(found), free(missing);
}

// `--hook codex` (both builds): stdout must be `want` exactly
static void HookCodex(const char *name, const char *input, const char *want)
{
    const char *bins[] = {gPlain, gSan};
    for (size_t b = 0; b < 2; b++) {
        char *argv[] = {(char *)bins[b], "--hook", "codex", NULL};
        Result r = Run(argv, gRoot, input);
        Expect(r.code == 0 && strcmp(r.out.s, want) == 0, "hook codex [%s] %s: exit %d\n     got:  %s\n     want: %s\n     err: %s",
               b ? "san" : "plain", name, r.code, r.out.s, want, r.err.s);
        ResultFree(&r);
    }
}

// Codex's form: its rewrite needs permissionDecision "allow"; everything else is as without the word.
static void TestHookCodex(void)
{
    char *w = Wrapped("ls src");
    char *in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"model\":\"m\",\"tool_name\":\"Bash\","
                       "\"tool_input\":{\"command\":\"ls src\"}}", gRoot);
    char *want = Sprintf("{\"hookSpecificOutput\":{\"hookEventName\":\"PreToolUse\",\"permissionDecision\":\"allow\","
                         "\"updatedInput\":{\"command\":%s}}}\n", w);
    HookCodex("allowed", in, want);
    free(in), free(want), free(w);

    // a mode that asks: no answer, so Codex's own approval still runs ("allow" would skip it)
    in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"default\",\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"ls src\"}}", gRoot);
    HookCodex("a mode that asks", in, "");
    free(in);

    in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\",\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"xdotool version\"}}", gRoot);
    const char *bins[] = {gPlain, gSan};
    for (size_t b = 0; b < 2; b++) {
        char *argv[] = {(char *)bins[b], "--hook", "codex", NULL};
        Result r = Run(argv, gRoot, in);
        Expect(r.code == 0 && strstr(r.out.s, "\"permissionDecision\":\"deny\"") && strstr(r.out.s, "run-sh: refused: never touch the screen: xdotool"),
               "hook codex refused: exit %d, %s", r.code, r.out.s);
        ResultFree(&r);
    }
    free(in);
    HookCodex("another tool", "{\"tool_name\":\"apply_patch\",\"tool_input\":{\"command\":\"*** Begin Patch\"}}", "");
}

// MONOLITH_GUARD_PROOF: a line per decided command, also when the answer is empty; a line that can't be
// written blocks the call
static void TestProof(void)
{
    const char *bins[] = {gPlain, gSan};
    for (size_t b = 0; b < 2; b++) {
        char *path = Sprintf("%s/proof-%zu", gScratch, b);
        unlink(path);
        setenv("MONOLITH_GUARD_PROOF", path, 1);
        const char *commands[][2] = { { "bypassPermissions", "printf 'a\\\\n'\\n\\tls" }, { "default", "ls" }, { "bypassPermissions", "xdotool version" } };
        for (size_t i = 0; i < 3; i++) {
            char *in = Sprintf("{\"cwd\":\"%s\",\"permission_mode\":\"%s\",\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"%s\"}}",
                               gRoot, commands[i][0], commands[i][1]);
            char *argv[] = {(char *)bins[b], "--hook", i ? NULL : "codex", NULL};
            Result r = Run(argv, gRoot, in);
            Expect(r.code == 0, "proof: exit %d: %s", r.code, r.err.s);
            ResultFree(&r);
            free(in);
        }
        char text[512] = "";
        FILE *f = fopen(path, "rb");
        if (f) {
            size_t n = fread(text, 1, sizeof text - 1, f);
            text[n] = 0;
            fclose(f);
        }
        const char *want = "allowed\tprintf 'a\\\\n'\\n\\tls\nallowed\tls\nrefused\txdotool version\n";
        Expect(strcmp(text, want) == 0, "proof file: got\n%s     want\n%s", text, want);
        unlink(path);
        free(path);

        setenv("MONOLITH_GUARD_PROOF", "/tmp/no-such-folder/proof", 1);
        char *in = Sprintf("{\"cwd\":\"%s\",\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"ls\"}}", gRoot);
        char *argv[] = {(char *)bins[b], "--hook", NULL};
        Result r = Run(argv, gRoot, in);
        Expect(r.code == 2 && r.out.n == 0, "proof that can't be written: exit %d, '%s'", r.code, r.out.s);
        ResultFree(&r);
        free(in);
    }
    unsetenv("MONOLITH_GUARD_PROOF");
}

// #endregion

// The scratch folder's setting (docs/code/run-sh.md#the-scratch-folder), with a home of the test's own: unset
// (the default $HOME/tmp-work, with `~/tmp-work/../x` and the folder itself refused), and the settings that
// leave no scratch folder (one that can't be made; `/`, $HOME, or a folder holding the repo): then every
// deletion is refused and the hint says why; writes into the repo and /tmp stay allowed.
static void TestScratchSetting(void)
{
    char *home = Sprintf("%s/fake-home", gScratch);
    MkdirP(home);
    char *file = Sprintf("%s/a-file", gScratch);
    int fd = open(file, O_WRONLY | O_CREAT, 0600);
    if (fd >= 0) close(fd);
    char *oldHome = strdup(getenv("HOME") ? getenv("HOME") : "");
    setenv("HOME", home, 1);

    char *noMake = Sprintf("%s/x", file), *parent = Sprintf("%s/..", gRoot);
    static const char *const ROOT = "/";
    // MONOLITH_TMP (NULL: unset), a command line, the expected rule (NULL: allowed), a text the answer must hold
    struct {
        const char *tmp, *cmd, *rule, *has;
    } cases[] = {
        {NULL, "rm -rf ~/tmp-work/run-sh-probe", NULL, NULL},
        {NULL, "rm -rf ~/tmp-work/a/b", NULL, NULL},
        {NULL, "echo x > ~/tmp-work/f", NULL, NULL},
        {NULL, "rm -rf ~/tmp-work/../x", DEL, "~/tmp-work))"},
        {NULL, "rm -rf ~/tmp-work", DEL, NULL},
        {NULL, "rm -rf ~/x", DEL, NULL},
        {NULL, "echo x > ~/f", STAY, "tmp-work/"},
        {NULL, "rm -rf /tmp/x", DEL, "/tmp is a tmpfs"},
        {"~/other", "rm -rf ~/other/x", NULL, NULL},
        {"~/other", "rm -rf ~/tmp-work/x", DEL, NULL},
        {noMake, "rm -rf ~/tmp-work/x", DEL, "can't be made"},
        {noMake, "echo x > /tmp/x.txt", NULL, NULL},
        {noMake, "echo x > build/x.txt", NULL, NULL},
        {ROOT, "rm -rf /home/x", DEL, "is / or holds $HOME or the repo"},
        {home, "rm -rf ~/x", DEL, "is / or holds $HOME or the repo"},
        {parent, "rm -rf src", DEL, "is / or holds $HOME or the repo"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        if (cases[i].tmp) setenv("MONOLITH_TMP", cases[i].tmp, 1);
        else unsetenv("MONOLITH_TMP");
        const char *bins[] = {gPlain, gSan};
        for (size_t b = 0; b < 2; b++) {
            char *argv[] = {(char *)bins[b], "--check", (char *)cases[i].cmd, NULL};
            Result r = Run(argv, gRoot, NULL);
            bool ok;
            if (!cases[i].rule) {
                ok = r.code == 0 && strcmp(r.out.s, "run-sh: allowed\n") == 0;
            } else {
                char *want = Sprintf("run-sh: refused: %s: ", cases[i].rule);
                ok = r.code == 126 && strncmp(r.out.s, want, strlen(want)) == 0 &&
                     (!cases[i].has || strstr(r.out.s, cases[i].has));
                free(want);
            }
            Expect(ok, "scratch setting [%s] MONOLITH_TMP=%s: %s\n     expected %s%s%s, got exit %d: %s%s",
                   b ? "san" : "plain", cases[i].tmp ? cases[i].tmp : "(unset)", cases[i].cmd,
                   cases[i].rule ? cases[i].rule : "allowed", cases[i].has ? " with " : "",
                   cases[i].has ? cases[i].has : "", r.code, r.out.s, r.err.s);
            ResultFree(&r);
        }
    }
    // the default was made, mode 0700
    char *made = Sprintf("%s/tmp-work", home);
    struct stat st;
    Expect(stat(made, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700,
           "scratch setting: %s was made with mode 0700", made);

    setenv("HOME", oldHome, 1);
    setenv("MONOLITH_TMP", gScratch, 1);
    free(made), free(noMake), free(parent), free(oldHome), free(file), free(home);
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: run_sh_test <run-sh.o> <run-sh-san.o> <out folder> <repo root>\n"
                        "(run it with ./build.sh test run_sh)\n");
        return 2;
    }
    gPlain = argv[1];
    gSan = argv[2];
    gOut = argv[3];
    gRoot = argv[4];
    // run-sh.o's log and lock go into the test's folder; the scratch folder <scratch folder>/run-sh-test is
    // run-sh.o's MONOLITH_TMP
    char *state = Sprintf("%s/state", gOut);
    setenv("RUN_SH_DIR", state, 1);
    free(state);
    unsetenv("MONOLITH_GUARD_PROOF");     // (a session with a proof file may run this test)
    char *top = MonoScratchDir();
    if (!top) {
        fprintf(stderr, "run_sh_test: no scratch folder ($MONOLITH_TMP, else ~/tmp-work): %s\n", strerror(errno));
        return 1;
    }
    gScratch = Sprintf("%s/run-sh-test", top);
    free(top);
    MkdirP(gScratch);
    setenv("MONOLITH_TMP", gScratch, 1);
    // a link out of the scratch folder, to /
    char *rootLink = Sprintf("%s/link-to-root", gScratch);
    struct stat rl;
    if (lstat(rootLink, &rl) != 0 && symlink("/", rootLink) != 0) {
        fprintf(stderr, "run_sh_test: can't make %s: %s\n", rootLink, strerror(errno));
        return 1;
    }
    free(rootLink);
    char *link = Sprintf("%s/link-to-repo", gScratch);
    // A link left by an earlier run from another checkout (a worktree) points elsewhere: the cases
    // that go out of the repo through it would then land inside that checkout. Make it point here.
    struct stat st;
    char target[4096];
    ssize_t len = lstat(link, &st) == 0 && S_ISLNK(st.st_mode) ? readlink(link, target, sizeof target - 1) : -1;
    if (len >= 0) {
        target[len] = '\0';
        if (strcmp(target, gRoot) != 0) unlink(link);
    }
    if (lstat(link, &st) != 0 && symlink(gRoot, link) != 0) {
        fprintf(stderr, "run_sh_test: can't make %s: %s\n", link, strerror(errno));
        return 1;
    }
    free(link);

    MakeRepos();
    TestRules();
    printf("run_sh_test: rules: %d passed, %d failed (%zu command lines x 2 builds)\n", gPassed, gFailed,
           sizeof CASES / sizeof CASES[0]);
    int passedBefore = gPassed, failedBefore = gFailed;
    TestPassThrough();
    TestBenchLock();
    TestHook();
    TestHookCodex();
    TestProof();
    TestLog();
    TestGioHint();
    TestScratchSetting();
    printf("run_sh_test: -c, lock, hook, log, gio hint, scratch setting: %d passed, %d failed\n", gPassed - passedBefore,
           gFailed - failedBefore);
    printf("run_sh_test: %s: %d passed, %d failed\n", gFailed ? "FAILED" : "OK", gPassed, gFailed);
    free(gScratch);
    return gFailed ? 1 : 0;
}
