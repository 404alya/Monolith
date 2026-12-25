// tests/unit/run_sh_test.c: the test of tools/run-sh.c, run by `./build.sh test run_sh` with a plain and a
// sanitizer build of run-sh.o: the rules table (--check only), -c, the benchmark lock, the log, the hook, the
// gio hint (a deletion refusal with gio missing from PATH).
// Its scratch folder <the scratch folder>/run-sh-test/ (src/scratch.h: $MONOLITH_TMP, else ~/tmp-work) is reused
// between runs; run-sh.o runs with MONOLITH_TMP set to it, so <scratch> in the cases is run-sh's scratch folder.
// Reference: docs/code/run_sh_test.md

#ifndef _GNU_SOURCE  // (UNIT_FLAGS passes -D_GNU_SOURCE)
#define _GNU_SOURCE
#endif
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
// refusal must name. <scratch> and <root> are replaced before the check.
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
    // --- leave .slop alone
    {"cat .slop/README.md.slop", SLOP},
    {"ls .slop", SLOP},
    {"grep -rn foo src .slop/src", SLOP},
    {"cat <root>/.slop/CLAUDE.md.slop", SLOP},
    {"cd .slop && ls", SLOP},
    {"echo x > .slop/x", SLOP},
    {"git diff -- .slop/", SLOP},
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

// Runs every case through `--check` with both builds and compares the decision.
static void TestRules(void)
{
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        char *a = Replace(CASES[i].cmd, "<scratch>", gScratch);
        char *cmd = Replace(a, "<root>", gRoot);
        free(a);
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

static void TestLog(void)
{
    char *path = Sprintf("%s/state/log", gOut);
    FILE *f = fopen(path, "r");
    Expect(f != NULL, "the log %s is missing", path);
    if (f) {
        Buf b = {0};
        char tmp[4096];
        size_t n;
        while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) BufAdd(&b, tmp, n);
        fclose(f);
        Expect(b.s && strstr(b.s, "\t-c\tallowed\t") && strstr(b.s, "\t--check\trun-sh: refused: ") &&
                   strstr(b.s, "\t--hook Bash\t") && strstr(b.s, "cat <<EOF\\nrm -rf /\\nEOF"),
               "the log lacks the expected lines");
        free(b.s);
    }
    free(path);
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
