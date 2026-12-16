// tools/agentproc.h: one session of an AI program that runs without a person: start it, read what it reports,
// resume it, stop it. Header-only like tool.h; the program that includes it includes tool.h and
// src/aiprogram.c first (and names all three in its TOOL_SHARED).
// Three things hold for every session: its output is kept in a folder of its own, each command it reports
// must have passed the guard (the proof file), and neither it nor anything it started outlives the program
// that started it, however that one ends.
// Reference: docs/code/agentproc.md

#ifndef MONOLITH_AGENTPROC_H
#define MONOLITH_AGENTPROC_H

#include <ctype.h>
#include <dirent.h>
#include <signal.h>
#include <sys/prctl.h>

#define AGENT_GRACE 2.0     // seconds between SIGTERM and SIGKILL

// Seconds of a clock that never jumps
static inline double AgentClock(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

// #region The keeper: a process of ours between this program and the one it starts

// A process group and PR_SET_PDEATHSIG only reach the program itself: a shell it put into a group of its own,
// or a server it detached, would go on editing a map without a runner. So a keeper stands in between. It is
// told when its parent dies (PR_SET_PDEATHSIG), every orphan below it becomes its child
// (PR_SET_CHILD_SUBREAPER), and it ends only when nothing below it is left.

typedef struct { pid_t pid, parent; bool ours; } AgentPid;

// Sends sig to every living descendant of this process (0: only counts them); returns how many there are
static inline size_t AgentSignalAll(int sig)
{
    struct { AgentPid *items; size_t count, capacity; } all = {0};
    DIR *proc = opendir("/proc");
    for (struct dirent *e; proc && (e = readdir(proc)); ) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char path[64], line[512];
        snprintf(path, sizeof path, "/proc/%.20s/stat", e->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, line, sizeof line - 1);
        close(fd);
        if (n <= 0) continue;
        line[n] = 0;
        // "<pid> (<name, any bytes>) <state> <parent> ..."
        const char *p = strrchr(line, ')');
        char state;
        int parent;
        if (!p || sscanf(p + 1, " %c %d", &state, &parent) != 2 || state == 'Z' || state == 'X') continue;
        AgentPid one = { .pid = (pid_t)atoi(e->d_name), .parent = parent, .ours = parent == getpid() };
        nob_da_append(&all, one);
    }
    if (proc) closedir(proc);

    // a process is ours when its parent is: again until a pass finds no more
    for (bool more = true; more; ) {
        more = false;
        for (size_t i = 0; i < all.count; i++)
            for (size_t k = 0; k < all.count && !all.items[i].ours; k++)
                if (all.items[k].ours && all.items[k].pid == all.items[i].parent) all.items[i].ours = more = true;
    }
    size_t count = 0;
    for (size_t i = 0; i < all.count; i++) {
        if (!all.items[i].ours) continue;
        count++;
        if (sig) kill(all.items[i].pid, sig);
    }
    nob_da_free(all);
    return count;
}

// The keeper's whole life, in the forked child: starts argv in dir with these streams, waits for it, ends
// everything below it and exits with its status. SIGTERM: ends it early. Never returns.
static inline void AgentKeep(char **argv, const char *dir, int in, int out, int err, pid_t parent)
{
    sigset_t watched, before;
    sigemptyset(&watched);
    sigaddset(&watched, SIGTERM);
    sigaddset(&watched, SIGCHLD);
    sigprocmask(SIG_BLOCK, &watched, &before);
    setsid();   // not the terminal's CTRL+C, and not a signal to the parent's group
    prctl(PR_SET_CHILD_SUBREAPER, 1);
    prctl(PR_SET_PDEATHSIG, SIGTERM);

    pid_t self = getpid(), main = getppid() == parent ? fork() : -1;
    if (main == 0) {
        setpgid(0, 0);
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != self) _exit(1);
        sigprocmask(SIG_SETMASK, &before, NULL);
        dup2(in, STDIN_FILENO);
        dup2(out, STDOUT_FILENO);
        dup2(err, STDERR_FILENO);
        close_range(3, ~0U, 0);     // nothing else of its caller's: only its three streams
        if (chdir(dir) == 0) execv(argv[0], argv);
        fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    if (main < 0) _exit(126);
    // the keeper holds no stream of the terminal or of the session, and no other descriptor of its caller's
    int null = open("/dev/null", O_RDWR);
    for (int fd = 0; null >= 0 && fd < 3; fd++) dup2(null, fd);
    close_range(3, ~0U, 0);

    int status = 0;
    bool ended = false, told = false;
    while (!ended && !told) {
        int sig = sigtimedwait(&watched, NULL, &(struct timespec){1, 0});
        told = sig == SIGTERM || getppid() != parent;
        int st;
        for (pid_t p; (p = waitpid(-1, &st, WNOHANG)) > 0; )
            if (p == main) { ended = true; status = ToolStatus(st); }
    }
    // With the parent gone nobody waits for a tidy end, and its successor may look at the map at any moment
    double start = AgentClock();
    bool asked = false;
    while (AgentSignalAll(0) > 0) {
        bool hard = getppid() != parent || AgentClock() - start > AGENT_GRACE;
        if (hard) AgentSignalAll(SIGKILL);
        else if (!asked) { AgentSignalAll(SIGTERM); asked = true; }
        nanosleep(&(struct timespec){0, 20 * 1000000L}, NULL);
        while (waitpid(-1, NULL, WNOHANG) > 0) {}
    }
    _exit(ended ? status : 128 + SIGTERM);
}

// #endregion

// #region One process

// Zero-initialised before the first start. It can be started again once it has ended.
typedef struct {
    pid_t keeper;       // 0: not running
    char *files[2];     // where its stdout and stderr go
    double started;     // AgentClock
    int status;         // its exit status, once it ended (as a shell reports it)
} AgentProc;

static inline void AgentProcFree(AgentProc *p)
{
    free(p->files[0]);
    free(p->files[1]);
    memset(p, 0, sizeof *p);
}

// Starts args in dir. in: a descriptor for its stdin (-1: /dev/null), still the caller's to close. Both
// outputs are files, emptied first; they may be the same one. false: nothing runs, and why is on stderr.
static inline bool AgentProcStart(AgentProc *p, AiArgs *args, const char *dir, int in, const char *out, const char *err)
{
    AgentProcFree(p);
    if (args->failed || !args->count) { ToolErr("out of memory"); return false; }
    bool same = strcmp(out, err) == 0;
    int none = in < 0 ? open("/dev/null", O_RDONLY | O_CLOEXEC) : -1;
    int o = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0666);
    int e = same ? o : open(err, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0666);
    if (o >= 0 && e >= 0 && (in >= 0 || none >= 0)) {
        fflush(NULL);
        pid_t self = getpid(), pid = fork();
        if (pid == 0) AgentKeep(args->items, dir, in >= 0 ? in : none, o, e, self);
        p->keeper = pid > 0 ? pid : 0;
    }
    if (!p->keeper) ToolErr("could not start %s: %s", args->items[0], strerror(errno));
    if (none >= 0) close(none);
    if (o >= 0) close(o);
    if (e >= 0 && !same) close(e);
    p->files[0] = strdup(out);
    p->files[1] = strdup(err);
    p->started = AgentClock();
    p->status = p->keeper ? 0 : 127;
    return p->keeper > 0;
}

// Asks it to end: everything it started gets SIGTERM, then SIGKILL. AgentProcEnded says when that is done.
static inline void AgentProcStop(AgentProc *p)
{
    if (p->keeper) kill(p->keeper, SIGTERM);
}

// Has it ended, and everything it started with it? Doesn't wait.
static inline bool AgentProcEnded(AgentProc *p)
{
    if (!p->keeper) return true;
    int status;
    pid_t got = waitpid(p->keeper, &status, WNOHANG);
    if (got == 0 || (got < 0 && errno == EINTR)) return false;
    p->status = got > 0 ? ToolStatus(status) : 1;
    p->keeper = 0;
    return true;
}

// #endregion

// #region The guard's checks

// The path of the nearest part of `path` that exists, links followed, with the rest behind it. Heap string.
static inline char *AgentRealPath(const char *dir, const char *path)
{
    char *full = ToolNormalize(path[0] == '/' ? path : nob_temp_sprintf("%s/%s", dir, path));
    char *head = strdup(full), *result = NULL;
    for (;;) {
        char *real = realpath(head, NULL);
        size_t n = strlen(head);
        if (real) {
            result = strdup(nob_temp_sprintf("%s%s", strcmp(real, "/") == 0 ? "" : real, n > 1 ? full + n : full));
            free(real);
            break;
        }
        char *slash = strrchr(head, '/');
        if (!slash) break;
        slash[slash == head ? 1 : 0] = 0;
        if (n == 1) break;
    }
    free(head);
    if (!result) return full;
    free(full);
    return result;
}

// Is path (absolute, or relative to dir) inside this folder?
static inline bool AgentInside(const char *dir, const char *path, const char *folder)
{
    char *p = AgentRealPath(dir, path), *f = AgentRealPath("/", folder);
    size_t n = strlen(f);
    bool inside = strncmp(p, f, n) == 0 && p[n] == '/';
    free(p);
    free(f);
    return inside;
}

// Takes the command's line out of the proof (the file's text, changed in place: a line counts once). The
// guard writes "allowed<TAB><command>", the command's backslashes, tabs and newlines escaped.
static inline bool AgentProved(char *proof, const char *command)
{
    Nob_String_Builder want = {0};
    nob_sb_append_cstr(&want, "allowed\t");
    for (const char *c = command; *c; c++) {
        if (*c == '\\') nob_sb_append_cstr(&want, "\\\\");
        else if (*c == '\t') nob_sb_append_cstr(&want, "\\t");
        else if (*c == '\n') nob_sb_append_cstr(&want, "\\n");
        else nob_da_append(&want, *c);
    }
    bool found = false;
    for (char *line = proof; *line && !found; ) {
        size_t n = strcspn(line, "\n");
        if (n == want.count && memcmp(line, want.items, n) == 0) { line[0] = '-'; found = true; }
        line += n + (line[n] == '\n');
    }
    nob_sb_free(want);
    return found;
}

// #endregion

// #region One session

// Zero-initialised before its first run. folder, dir and model are the caller's and stay valid.
typedef struct {
    const AiProgram *program;
    const char *path;           // the program's file (AiFind)
    const char *folder;         // holds <run>-prompt.txt, <run>-output.jsonl, <run>-errors.txt, <run>-guard.txt
    const char *dir;            // where it runs: the repo root, or a worktree of its own
    const char *model;          // "" or NULL: the program's own choice
    bool readOnly;              // a helper that may only read (AiReadOnlyArgs)
    AgentProc proc;
    AiReport report;            // what the current run has said
    char *session;              // the id to resume, kept over the runs
    char *fault;                // why this run was stopped by a check (NULL: it wasn't)
    char *faultText;            // the command or file it was stopped for: text from the session, data
    char *proofPath;
    double active;              // when it last did something (a program's "Reconnecting..." is nothing)
    long running;               // shell commands that run now: the clock of `active` goes with them
    char *notice;               // the problem it has been trying to get over since it last did something
    AiErrorKind noticeKind;
    Nob_String_Builder proof;   // what the guard wrote, the lines already used struck out
    Nob_String_Builder line;    // the line being read
    off_t read;                 // how much of the output has been read
} AgentSession;

static inline void AgentRunFree(AgentSession *s)
{
    AiReportFree(&s->report);
    free(s->fault);
    free(s->faultText);
    free(s->proofPath);
    free(s->notice);
    s->fault = s->faultText = s->proofPath = s->notice = NULL;
    s->noticeKind = AI_ERROR_NONE;
    s->running = 0;
    s->proof.count = s->line.count = 0;
    s->read = 0;
}

static inline void AgentSessionFree(AgentSession *s)
{
    AgentRunFree(s);
    AgentProcFree(&s->proc);
    nob_sb_free(s->proof);
    nob_sb_free(s->line);
    free(s->session);
    memset(s, 0, sizeof *s);
}

// Starts a run with this prompt: a new session, or the next turn of this one when it has an id. The prompt
// goes in through a file on stdin, never on the command line. false: nothing runs.
static inline bool AgentStart(AgentSession *s, const char *prompt)
{
    AgentRunFree(s);
    if (!ToolMkdirP(s->folder)) return false;
    // the first run number not used yet: a request that went back to the queue keeps its old runs
    int run = 1;
    struct stat st;
    while (stat(nob_temp_sprintf("%s/%d-prompt.txt", s->folder, run), &st) == 0) run++;
    const char *in = nob_temp_sprintf("%s/%d-prompt.txt", s->folder, run);
    if (!nob_write_entire_file(in, prompt, strlen(prompt))) return false;
    char *proof = AgentRealPath(gToolRoot, nob_temp_sprintf("%s/%d-guard.txt", s->folder, run));
    s->proofPath = proof;

    AiArgs args = {0};
    if (s->readOnly) AiReadOnlyArgs(s->program, &args, s->path, s->model, s->session);
    else AiRequestArgs(s->program, &args, s->path, s->model, s->session);
    AiServersOff(s->program, &args, s->path);
    // the session's environment; this program's own copy goes back to what it was
    setenv("AI_AGENT", "1", 1);
    setenv("MONOLITH_GUARD_PROOF", proof, 1);
    bool opencode = strcmp(s->program->name, "opencode") == 0;
    if (opencode) setenv("OPENCODE_DISABLE_CLAUDE_CODE", "1", 1);   // skills only from .agents/skills, not the developer's own
    // without a model's name OpenCode would pick a free hosted one by itself and send the request there
    bool noFree = opencode && !(s->model && *s->model);
    if (noFree) setenv("OPENCODE_DISABLE_FREE_MODELS", "1", 1);
    int fd = open(in, O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && AgentProcStart(&s->proc, &args, s->dir, fd, nob_temp_sprintf("%s/%d-output.jsonl", s->folder, run),
                                        nob_temp_sprintf("%s/%d-errors.txt", s->folder, run));
    if (fd >= 0) close(fd);
    unsetenv("MONOLITH_GUARD_PROOF");
    if (opencode) unsetenv("OPENCODE_DISABLE_CLAUDE_CODE");
    if (noFree) unsetenv("OPENCODE_DISABLE_FREE_MODELS");
    s->active = AgentClock();
    AiArgsFree(&args);
    return ok;
}

// Stops the run for a reason of the guard's; the first one counts
static inline void AgentFault(AgentSession *s, const char *why, const char *what)
{
    if (s->fault) return;
    s->fault = strdup(why);
    s->faultText = strdup(what);
    AgentProcStop(&s->proc);
}

// Reads what the guard has written since the last look, whole lines only. A program that doesn't say when a
// command starts: the guard does, it allows one right before it runs.
static inline void AgentReadProof(AgentSession *s)
{
    struct stat st;
    if (!s->proofPath || stat(s->proofPath, &st) != 0 || (size_t)st.st_size <= s->proof.count) return;
    Nob_String_Builder now = {0};
    nob_read_entire_file(s->proofPath, &now);
    while (now.count > s->proof.count && now.items[now.count - 1] != '\n') now.count--;
    for (size_t at = s->proof.count; at < now.count; at++) {
        if ((at == 0 || now.items[at - 1] == '\n') && now.count - at > 8 && memcmp(now.items + at, "allowed\t", 8) == 0)
            s->running += !s->program->startsReported;
    }
    if (now.count > s->proof.count) {
        nob_sb_append_buf(&s->proof, now.items + s->proof.count, now.count - s->proof.count);
        s->active = AgentClock();
    }
    nob_sb_free(now);
}

static inline bool AgentAllowed(AgentSession *s, const char *command)
{
    if (!command) return false;
    AgentReadProof(s);
    nob_sb_append_null(&s->proof);
    s->proof.count--;
    return AgentProved(s->proof.items, command);
}

// One line of output: what it reports has to have passed the guard
static inline void AgentLine(AgentSession *s, const char *line)
{
    AiReadLine(s->program, &s->report, line);
    if (s->report.session && !s->session) s->session = strdup(s->report.session);
    const AiReport *r = &s->report;
    free(s->notice);
    s->notice = r->notice ? strdup(r->notice) : NULL;
    s->noticeKind = r->noticeKind;
    if (!r->notice) s->active = AgentClock();
    if (r->command) {
        // (the guard wrote its line before the command ran)
        if (!AgentAllowed(s, r->command) && !AgentAllowed(s, r->commandWhole))
            AgentFault(s, "a shell command didn't go through the guard (build/run-sh.o)", r->command);
        s->running += s->program->startsReported;
    }
    // (a refused command never ran: the proof has no line for it)
    if (r->commandEnded || AgentAllowed(s, r->commandFailed)) s->running--;
    if (s->running < 0) s->running = 0;
    if (r->server) AgentFault(s, "the session called a tool of an MCP server, which the guard doesn't see", r->server);
    for (size_t i = 0; i < r->changeCount; i++) {
        const char *file = r->changes[i].path, *GONE = "the session deleted or moved a file with its own file tool";
        // (the folders a session may change besides the repo: the project's scratch folder and /tmp; a plain
        // delete only in the scratch folder, as run-sh allows: docs/code/run-sh.md "The scratch folder")
        char *scratch = MonoScratchDir();
        bool inScratch = scratch && AgentInside(s->dir, file, scratch);
        bool tmp = inScratch || AgentInside(s->dir, file, "/tmp");
        free(scratch);
        struct stat st;
        if (r->changes[i].deleted) {
            if (!inScratch) AgentFault(s, GONE, file);
        } else if (!tmp && !AgentInside(s->dir, file, s->dir)) {
            AgentFault(s, "the session changed a file outside the repo, the scratch folder and /tmp", file);
        } else if (r->changes[i].done && lstat(file[0] == '/' ? file : nob_temp_sprintf("%s/%s", s->dir, file), &st) != 0) {
            // Codex reports a move as a change of the old path and doesn't say where the file went
            AgentFault(s, GONE, file);
        }
    }
}

// Reads what is new in the run's output and checks it. true: the run has ended, all of it is read, and
// nothing it started is left; report, fault and proc.status then say how it went.
static inline bool AgentPoll(AgentSession *s)
{
    bool ended = AgentProcEnded(&s->proc);
    int fd = s->proc.files[0] ? open(s->proc.files[0], O_RDONLY | O_CLOEXEC) : -1;
    char buf[65536];
    for (ssize_t n; fd >= 0 && (n = pread(fd, buf, sizeof buf, s->read)) > 0; s->read += n) {
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] != '\n') { nob_da_append(&s->line, buf[i]); continue; }
            nob_sb_append_null(&s->line);
            AgentLine(s, s->line.items);
            s->line.count = 0;
        }
    }
    if (fd >= 0) close(fd);
    if (ended && s->line.count) {   // a last line without its newline
        nob_sb_append_null(&s->line);
        AgentLine(s, s->line.items);
        s->line.count = 0;
    }
    AgentReadProof(s);
    if (s->running) s->active = AgentClock();
    return ended;
}

// #endregion

// #region Codex and its hook

// Codex skips a hook the developer hasn't trusted, without a word, and its shell commands then run unguarded.
// So before every session it is asked for the hooks it would run here (`codex app-server`, hooks/list; no
// model is called). true: the project's own guard is among them, enabled and trusted. program: Codex's file;
// dir: where the session runs (the repo root or a worktree); folder: gets the answer, codex-hooks.jsonl.
static inline bool AgentCodexTrusted(const char *program, const char *dir, const char *folder)
{
    const char *out = nob_temp_sprintf("%s/codex-hooks.jsonl", folder), *err = nob_temp_sprintf("%s/codex-hooks.err", folder);
    // a worktree's hooks are the main checkout's
    Nob_Cmd git = {0};
    Nob_String_Builder common = {0};
    nob_cmd_append(&git, "git", "-C", gToolRoot, "rev-parse", "--path-format=absolute", "--git-common-dir");
    ToolCapture(&git, &common, (ToolIo){.err = "/dev/null"});
    nob_cmd_free(git);
    nob_sb_append_null(&common);
    char *end = strstr(common.items, "/.git\n");
    if (end) *end = 0;

    // it leaves without an answer when its stdin ends: keep the pipe open until the answer is there
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) { nob_sb_free(common); return false; }
    Nob_String_Builder ask = {0};
    nob_sb_append_cstr(&ask, "{\"id\":1,\"method\":\"initialize\",\"params\":{\"clientInfo\":{\"name\":\"monolith\",\"version\":\"1\"}}}\n"
                             "{\"method\":\"initialized\"}\n{\"id\":2,\"method\":\"hooks/list\",\"params\":{\"cwds\":[\"");
    for (const char *p = dir; *p; p++) {
        if (*p == '"' || *p == '\\') nob_da_append(&ask, '\\');
        nob_da_append(&ask, *p);
    }
    nob_sb_append_cstr(&ask, "\"]}}\n");
    AiArgs args = {0};
    AiArg(&args, program);
    AiArg(&args, "app-server");
    AgentProc proc = {0};
    bool ok = write(fds[1], ask.items, ask.count) == (ssize_t)ask.count && AgentProcStart(&proc, &args, dir, fds[0], out, err);
    bool trusted = false, answered = false;
    for (double start = AgentClock(); ok && !answered && AgentClock() - start < 20; ) {
        bool ended = AgentProcEnded(&proc);
        Nob_String_Builder sb = {0};
        struct stat st;
        if (stat(proc.files[0], &st) == 0) nob_read_entire_file(proc.files[0], &sb);
        nob_sb_append_null(&sb);
        char *text = sb.items;
        for (char *line = text, *next; (next = strchr(line, '\n')); line = next) {
            *next++ = 0;
            const char *id = AiJsonMember(line, "id"), *data = AiJsonMember(AiJsonMember(line, "result"), "data");
            if (!id || atoi(id) != 2) continue;
            answered = true;
            for (const char *folderOf; (folderOf = AiJsonElement(&data)); ) {
                const char *hooks = AiJsonMember(folderOf, "hooks");
                for (const char *h; (h = AiJsonElement(&hooks)); ) {
                    char *source = AiJsonString(AiJsonMember(h, "sourcePath")), *command = AiJsonString(AiJsonMember(h, "command"));
                    const char *enabled = AiJsonMember(h, "enabled");
                    bool ours = source && (strcmp(source, nob_temp_sprintf("%s/.codex/hooks.json", gToolRoot)) == 0 ||
                                           strcmp(source, nob_temp_sprintf("%s/.codex/hooks.json", dir)) == 0 ||
                                           strcmp(source, nob_temp_sprintf("%s/.codex/hooks.json", common.items)) == 0);
                    trusted = trusted || (ours && command && strstr(command, "run-sh.o") && strstr(command, "--hook codex") &&
                                          AiJsonIs(AiJsonMember(h, "eventName"), "preToolUse") && enabled &&
                                          strncmp(enabled, "true", 4) == 0 && AiJsonIs(AiJsonMember(h, "trustStatus"), "trusted"));
                    free(command);
                    free(source);
                }
            }
        }
        free(text);
        if (ended) break;
        nanosleep(&(struct timespec){0, 50 * 1000000L}, NULL);
    }
    close(fds[0]);
    close(fds[1]);
    AgentProcStop(&proc);
    while (!AgentProcEnded(&proc)) nanosleep(&(struct timespec){0, 20 * 1000000L}, NULL);
    AgentProcFree(&proc);
    AiArgsFree(&args);
    nob_sb_free(ask);
    nob_sb_free(common);
    return trusted;
}

// #endregion

#endif // MONOLITH_AGENTPROC_H
