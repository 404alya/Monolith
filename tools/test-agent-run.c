// tools/test-agent-run.c -> build/tools/test-agent-run: tests build/tools/agent-run on stub-agent, in seconds.
// A "session" is a bash under the name of the program (a link named opencode or codex), which runs the
// commands the test sends it, so agent-run finds it among its parents as it finds a real session. No model,
// no network, no window; everything is in <scratch folder>/test-agent-run-<random>/. Ends "test-agent-run: OK" or
// "test-agent-run: FAILED".
// Reference: docs/code/agent-run.md

#include "tool.h"

#include <signal.h>

static const char *gT;          // the scratch folder
static bool gFail = false;

NOB_PRINTF_FORMAT(2, 3) static bool Check(bool good, const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    fputs(good ? "  ok: " : "  FAILED: ", stdout);
    vprintf(fmt, arg_ptr);
    fputc('\n', stdout);
    va_end(arg_ptr);
    fflush(stdout);
    if (!good) gFail = true;
    return good;
}

NOB_PRINTF_FORMAT(1, 2) static char *Text(const char *fmt, ...)
{
    va_list arg_ptr;
    char *text = NULL;
    va_start(arg_ptr, fmt);
    int n = vasprintf(&text, fmt, arg_ptr);
    va_end(arg_ptr);
    if (n < 0) ToolDie(1, "out of memory");
    return text;
}

// A whole file (also one of /proc) as a heap string, "" when it can't be read
static char *FileText(const char *path)
{
    Nob_String_Builder sb = {0};
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    char buf[4096];
    for (ssize_t n; fd >= 0 && (n = read(fd, buf, sizeof buf)) > 0; ) nob_sb_append_buf(&sb, buf, (size_t)n);
    if (fd >= 0) close(fd);
    nob_sb_append_null(&sb);
    return sb.items;
}

static void WriteText(const char *path, const char *text)
{
    if (!nob_write_entire_file(path, text, strlen(text))) ToolDie(1, "can't write %s", path);
}

static void Sleep(double s)
{
    struct timespec ts = {(time_t)s, (long)((s - (double)(time_t)s) * 1e9)};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

static double Clock(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static size_t Count(const char *text, const char *what)
{
    size_t n = 0, size = strlen(what);
    for (const char *p = text; size && (p = strstr(p, what)); p += size) n++;
    return n;
}

// Is the process still there (and no zombie)?
static bool Alive(long pid)
{
    char *stat = FileText(Text("/proc/%ld/stat", pid));
    const char *p = strrchr(stat, ')');
    bool alive = p && p[1] == ' ' && p[2] != 'Z' && p[2] != 'X';
    free(stat);
    return alive;
}

// #region A session

typedef struct {
    const char *program;        // "opencode" or "codex"
    pid_t pid;
    int fifo;
    int commands;
    char *folder;               // its commands' output
} Session;

// A session of the program, with this id
static Session StartSession(const char *program, const char *id)
{
    static int number = 0;
    Session s = { .program = program, .folder = Text("%s/session-%d", gT, ++number) };
    if (!ToolMkdirP(s.folder)) exit(1);
    char *fifo = Text("%s/commands", s.folder);
    if (mkfifo(fifo, 0600) != 0) ToolDie(1, "mkfifo %s: %s", fifo, strerror(errno));
    const char *variable = strcmp(program, "codex") == 0 ? "CODEX_THREAD_ID" : "OPENCODE_SESSION_ID";
    setenv(variable, id, 1);
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, Text("%s/bin/%s", gT, program), "-c", Text("exec 3<'%s'; while IFS= read -r line <&3; do eval \"$line\"; done", fifo));
    s.pid = ToolSpawn(&cmd, (ToolIo){ .in = "/dev/null", .out = Text("%s/shell", s.folder), .errToOut = true }, -1, -1);
    nob_cmd_free(cmd);
    unsetenv(variable);
    s.fifo = open(fifo, O_WRONLY | O_CLOEXEC);
    if (s.pid < 0 || s.fifo < 0) ToolDie(1, "can't start a session");
    return s;
}

// Runs agent-run with these arguments in the session's shell: its exit status, its output in *out
static int Run(Session *s, const char *args, char **out)
{
    int n = ++s->commands;
    char *output = Text("%s/out-%d", s->folder, n), *status = Text("%s/status-%d", s->folder, n);
    char *line = Text("cd '%s/work'; '%s/build/tools/agent-run' %s > '%s' 2>&1; echo $? > '%s.tmp'; mv '%s.tmp' '%s'\n", gT, gToolRoot,
                      args, output, status, status, status);
    if (write(s->fifo, line, strlen(line)) != (ssize_t)strlen(line)) ToolDie(1, "the session doesn't listen");
    for (double start = Clock(); access(status, R_OK) != 0; Sleep(0.05))
        if (Clock() - start > 150) ToolDie(1, "agent-run %s didn't end", args);
    char *text = FileText(status);
    int code = atoi(text);
    free(text);
    *out = FileText(output);
    free(line);
    free(output);
    free(status);
    return code;
}

static void EndSession(Session *s)
{
    kill(s->pid, SIGKILL);
    waitpid(s->pid, NULL, 0);
    close(s->fifo);
}

// A brief (or message) file
static char *Brief(const char *name, const char *text)
{
    char *path = Text("%s/%s", gT, name);
    WriteText(path, text);
    return path;
}

// Waits until the helper's state file says `state` (seconds at most)
static bool Reaches(const char *base, int id, const char *state, double seconds)
{
    char *file = Text("%s/%d/state", base, id), *want = Text("%s\n", state);
    bool there = false;
    for (double start = Clock(); !there && Clock() - start < seconds; Sleep(0.05)) {
        char *text = FileText(file);
        there = strcmp(text, want) == 0;
        free(text);
    }
    free(file);
    free(want);
    return there;
}

// The pids a [hang] helper wrote into its folder; true when all of them have gone within the time
static bool AllGone(const char *pids, double seconds, size_t *count)
{
    char *text = FileText(pids);
    *count = 0;
    bool gone = false;
    for (double start = Clock(); !gone && Clock() - start < seconds; Sleep(0.1)) {
        gone = true;
        *count = 0;
        for (char *p = text; *p; p += strcspn(p, "\n"), p += *p == '\n') {
            (*count)++;
            if (Alive(atol(p))) gone = false;
        }
    }
    free(text);
    return gone && *count > 0;
}

// Runs a helper command (git) that has to work
#define MUST(...) Must((const char *const[]){ __VA_ARGS__, NULL })
static void Must(const char *const *args)
{
    Nob_Cmd cmd = {0};
    for (const char *const *a = args; *a; a++) nob_cmd_append(&cmd, *a);
    if (ToolRun(&cmd, (ToolIo){ .out = "/dev/null", .err = "/dev/null" }) != 0) ToolDie(1, "%s %s %s failed", args[0], args[1], args[2]);
    nob_cmd_free(cmd);
}

// A worktree of the sessions' repository (<scratch>/work), for --dir
static char *Folder(const char *name)
{
    char *dir = Text("%s/wt-%s", gT, name);
    MUST("git", "-C", Text("%s/work", gT), "worktree", "add", "-q", "--detach", dir);
    return dir;
}

// #endregion

// #region The cases

static void TestBasics(const char *program, const char *id)
{
    char *state = Text("%s/state/%s", gT, id), *log = Text("%s/agent-log", gT), *out;
    bool codex = strcmp(program, "codex") == 0;
    Session s = StartSession(program, id);

    int code = Run(&s, Text("start %s", Brief("brief-a", "First task [plain]\nmore lines\n")), &out);
    out[strcspn(out, "\n")] = 0;
    Check(code == 0 && strstr(out, "helper 1 started (default tier)"), "%s: start: %s", program, out);
    code = Run(&s, "wait 1", &out);
    Check(code == 0 && strstr(out, "agent-run: helper 1: done\nStub helper brief-") && strstr(out, "done: First task [plain]") &&
          strstr(out, Text("agent-run: its files: %s/1\n", state)), "%s: wait: done, the reply, the folder", program);
    Check(!strchr(out, '\033'), "%s: wait: the reply's control characters are removed", program);
    code = Run(&s, "list", &out);
    char *want = Text("1  done     default  %s/work  0m0", gT);
    bool listed = code == 0 && strncmp(out, want, strlen(want)) == 0 && strstr(out, "s  Stub helper brief-") && Count(out, "\n") == 1 && !strchr(out, '\033');
    out[strcspn(out, "\n")] = 0;
    Check(listed, "%s: list: one line (id, state, tier, folder, age, reply): %s", program, out);
    // what helpers could have written into the bookkeeping is cleaned before it is printed
    char *settings = FileText(Text("%s/1/settings", state));
    WriteText(Text("%s/1/settings", state), Text("tier=x\033[31mred\n%s", settings));
    WriteText(Text("%s/1/state", state), "done\033[31m\n");
    Run(&s, "list", &out);
    Check(!strchr(out, '\033') && strncmp(out, "1  unknown  x [31mred", 21) == 0, "%s: list cleans a state and settings a helper wrote", program);
    WriteText(Text("%s/1/settings", state), settings);
    WriteText(Text("%s/1/state", state), "done\n");
    char *proof = FileText(Text("%s/1/1-guard.txt", state));
    Check(strncmp(proof, "allowed\t", 8) == 0, "%s: the helper's commands went through the guard (its proof file)", program);

    code = Run(&s, Text("resume 1 %s", Brief("message-a", "Second turn\n")), &out);
    Check(code == 0 && strstr(out, "helper 1 resumed"), "%s: resume", program);
    code = Run(&s, "wait 1", &out);
    char *agentLog = FileText(log);
    Check(code == 0 && strstr(out, "resumed: Second turn") && strstr(agentLog, codex ? " resume stub-brief-" : " --session stub-brief-"),
          "%s: the resumed turn goes on in the same session", program);
    code = Run(&s, "resume 1", &out);
    Check(code == 2, "%s: resume without a message file: a usage error", program);

    // the arguments of a reader, a tier, and an agent
    setenv("MONOLITH_MODEL_HEAVY", "stub/heavy", 1);
    Session t = StartSession(program, Text("%s-args", id));
    unsetenv("MONOLITH_MODEL_HEAVY");
    Run(&t, Text("start %s --read-only --tier heavy", Brief("brief-r", "Read only [plain]\n")), &out);
    code = Run(&t, "wait 1", &out);
    free(agentLog);
    agentLog = FileText(log);
    const char *reader = codex ? "exec --json -s read-only" : "--agent readonly --model stub/heavy";
    Check(code == 0 && strstr(agentLog, reader) && (!codex || strstr(agentLog, "-m stub/heavy")), "%s: --read-only --tier heavy: %s", program, reader);
    Run(&t, Text("start %s --agent time-estimator", Brief("brief-e", "Estimate the task in NO-SUCH-FILE.md\n")), &out);
    code = Run(&t, "wait 2", &out);
    free(agentLog);
    agentLog = FileText(log);
    char *line = NULL;     // (the last one: the log is shared by both programs)
    for (char *p = agentLog; (p = strstr(p, "You estimate how long a task")); p++) line = p;
    Check(code == 0 && line && strstr(line, "Estimate the task in NO-SUCH-FILE.md") && strstr(agentLog, "worker=1"),
          "%s: --agent: the agent's body, then the brief; the helper knows it is one", program);
    // its line in the log: the reader's arguments (tools: Read, Grep, Glob) and no model (model: sonnet, the default tier, unset)
    char *start = line;
    while (start > agentLog && start[-1] != '\n') start--;
    char *row = strndup(start, (size_t)(line - start));
    Check(strstr(row, codex ? "-s read-only" : "--agent readonly") && !strstr(row, "stub/heavy"), "%s: --agent time-estimator runs read-only on the default tier", program);
    free(row);
    code = Run(&t, "start --tier huge x", &out);
    Check(code == 2, "%s: a wrong tier: a usage error", program);
    code = Run(&t, Text("start %s --tier heavy --tier huge", Brief("brief-t", "x\n")), &out);
    Check(code == 2, "%s: a wrong tier after a right one: a usage error", program);
    char *nul = Text("%s/brief-nul", gT);
    if (!nob_write_entire_file(nul, "one\0two\n", 8)) exit(1);
    code = Run(&t, Text("start %s", nul), &out);
    Check(code == 2 && strstr(out, "NUL"), "%s: a brief with a NUL byte is refused", program);
    code = Run(&t, Text("start %s --dir %s/outside", Brief("brief-o", "x\n"), gT), &out);
    Check(code == 2 && strstr(out, "isn't a checkout of this repo"), "%s: --dir outside the repo's checkouts is refused", program);
    code = Run(&t, Text("start %s --agent nofront", Brief("brief-n", "x\n")), &out);
    Check(code == 1 && strstr(out, "front matter"), "%s: an agent without readable front matter is refused", program);
    Run(&t, Text("start %s --agent crlf", Brief("brief-c", "CRLF-BRIEF\n")), &out);
    code = Run(&t, "wait 3", &out);
    free(agentLog);
    agentLog = FileText(log);
    char *crlf = NULL;     // (the last one: the log is shared by both programs)
    for (char *p = agentLog; (p = strstr(p, "CRLF-AGENT-BODY")); p++) crlf = p;
    start = crlf;
    while (start && start > agentLog && start[-1] != '\n') start--;
    row = crlf ? strndup(start, (size_t)(crlf - start)) : strdup("");
    Check(code == 0 && crlf && strstr(row, codex ? "-s read-only" : "--agent readonly") && strstr(row, codex ? "-m stub/heavy" : "--model stub/heavy") &&
          !strstr(strndup(crlf, strcspn(crlf, "\n")), "tools: Read"), "%s: an agent file with CRLF: read-only, its tier, only its body before the brief", program);
    free(row);
    code = Run(&t, "wait 9", &out);
    Check(code == 2, "%s: an unknown id: a usage error", program);
    EndSession(&t);

    // Codex: a hook that isn't trusted fails the helper with the runner's words
    if (codex) {
        WriteText(Text("%s/requests/stub-untrusted", gT), "");
        Run(&s, Text("start %s", Brief("brief-u", "Untrusted [plain]\n")), &out);
        code = Run(&s, "wait 2", &out);
        Check(code == 1 && strstr(out, "helper 2: failed: Codex doesn't run monolith's guard here yet. Open `codex` in the repo once"),
              "codex: an untrusted hook: the helper fails, and says what to do");
        unlink(Text("%s/requests/stub-untrusted", gT));
        // Codex's shell tool returns after 30 seconds at most: wait's default is shorter
        char *dir = Folder("codex-wait");
        Run(&s, Text("start %s --dir %s", Brief("brief-w", "[hang]\n"), dir), &out);
        double before = Clock();
        code = Run(&s, "wait 3", &out);
        Check(code == 3 && strstr(out, "helper 3: still running after 25 seconds") && Clock() - before < 28, "codex: wait's default is 25 seconds");
        Run(&s, "stop 3", &out);
    }
    EndSession(&s);
    free(agentLog);
}

static void TestFaults(void)
{
    char *base = Text("%s/state/ses_faults", gT), *out;
    Session s = StartSession("opencode", "ses_faults");
    // 1 fails, 2 dies, 3 runs a command the guard never saw, 4 tries to start a helper, 5 is slow
    Run(&s, Text("start %s", Brief("b1", "[fail]\n")), &out);
    Run(&s, Text("start %s", Brief("b2", "[die]\n")), &out);
    Run(&s, Text("start %s", Brief("b3", "[unproved]\n")), &out);
    Run(&s, Text("start %s", Brief("b4", "[start]\n")), &out);
    int code = Run(&s, "wait 1", &out);
    Check(code == 1 && strstr(out, "helper 1: failed: OpenCode reported an error: stub: it went wrong"), "wait: failed (the program's error)");
    code = Run(&s, "wait 2", &out);
    Check(code == 1 && strstr(out, "helper 2: failed: OpenCode ended with status 137: stub: out of luck"), "a helper that dies: failed, with its last words");
    code = Run(&s, "wait 3", &out);
    Check(code == 1 && strstr(out, "helper 3: failed: stopped: a shell command didn't go through the guard (build/run-sh.o): xdotool version"),
          "a command without its line in the proof file stops the helper");
    code = Run(&s, "wait 4", &out);
    Check(code == 0 && Count(out, "agent-run start: status 1: agent-run: a helper can't start helpers of its own") == 2,
          "a helper can't start a helper, also without the variable that marks it");

    Run(&s, Text("start %s", Brief("b5", "[quiet]\n")), &out);
    code = Run(&s, "wait 5 --timeout 1", &out);
    Check(code == 3 && strstr(out, "helper 5: still running after 1 seconds"), "wait: still running after the timeout (exit 3)");
    code = Run(&s, "resume 5 /dev/null", &out);
    Check(code != 0, "resume of a running helper is refused");
    code = Run(&s, "wait 5", &out);
    Check(code == 0, "wait again: done");

    // stop: the helper and every process it started (one left its session, all ignore SIGTERM)
    char *dir = Folder("hang");
    Run(&s, Text("start %s --dir %s", Brief("b6", "[hang]\n"), dir), &out);
    Check(Reaches(base, 6, "running", 10), "a hanging helper runs");
    Sleep(1);
    double before = Clock();
    code = Run(&s, "stop 6", &out);
    size_t count;
    bool gone = AllGone(Text("%s/stub-pids", dir), 5, &count);
    Check(code == 0 && strstr(out, "helper 6: stopped") && gone && count == 3, "stop: stopped, and its %zu processes are gone (%.1f s)", count, Clock() - before);
    code = Run(&s, "wait 6", &out);
    Check(code == 1 && strstr(out, "helper 6: stopped: stopped by agent-run stop"), "wait on a stopped helper: exit 1, and why");
    EndSession(&s);
}

static void TestLimit(void)
{
    char *base = Text("%s/state/ses_limit", gT), *out;
    Session s = StartSession("opencode", "ses_limit");
    for (int i = 0; i < 5; i++) Run(&s, Text("start %s", Brief("bq", "[quiet]\n")), &out);
    bool seen = false;
    for (double start = Clock(); !seen && Clock() - start < 4; Sleep(0.1)) {
        Run(&s, "list", &out);
        seen = Count(out, " running ") == 4 && Count(out, " queued ") == 1;
    }
    Check(seen, "5 started: 4 run, 1 waits as queued");
    int code = Run(&s, "wait 5", &out);
    Check(code == 0 && Reaches(base, 1, "done", 1), "the fifth starts once one has ended, and is done");
    EndSession(&s);
}

static void TestSessionEnds(void)
{
    char *base = Text("%s/state/ses_ends", gT), *out;
    Session s = StartSession("opencode", "ses_ends");
    char *a = Folder("end-a"), *b = Folder("end-b");
    Run(&s, Text("start %s --dir %s", Brief("be1", "[hang]\n"), a), &out);
    Run(&s, Text("start %s --dir %s", Brief("be2", "[hang]\n"), b), &out);
    Check(Reaches(base, 1, "running", 10) && Reaches(base, 2, "running", 10), "two helpers run");
    Sleep(1);
    double before = Clock();
    EndSession(&s);
    size_t ca = 0, cb = 0;
    bool gone = AllGone(Text("%s/stub-pids", a), 6, &ca) && AllGone(Text("%s/stub-pids", b), 6, &cb);
    bool stopped = Reaches(base, 1, "stopped", 3) && Reaches(base, 2, "stopped", 3);
    char *why = FileText(Text("%s/1/why.txt", base));
    Check(gone && stopped && strstr(why, "the calling session ended"), "the session ends: both helpers and their %zu processes are gone (%.1f s)", ca + cb,
          Clock() - before);
    // and the supervisor with them
    Sleep(0.5);
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    int fd = open(Text("%s/lock", base), O_RDWR | O_CLOEXEC);
    Check(fd >= 0 && fcntl(fd, F_GETLK, &l) == 0 && l.l_type == F_UNLCK, "the supervisor has ended too");
    if (fd >= 0) close(fd);
}

// The supervisor is killed: its helper ends with it, and every command sees and writes `failed`. It also
// holds no descriptor of the shell that started it (7 here), nor do the keepers below it.
static void TestSupervisorKilled(void)
{
    char *base = Text("%s/state/ses_killed", gT), *marker = Text("%s/fd-marker", gT), *out;
    Session s = StartSession("opencode", "ses_killed");
    char *dir = Folder("killed");
    Run(&s, Text("start %s --dir %s 7>>'%s'", Brief("bk", "[hang]\n"), dir, marker), &out);
    Check(Reaches(base, 1, "running", 10), "a hanging helper runs");
    Sleep(1);
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    int fd = open(Text("%s/lock", base), O_RDWR | O_CLOEXEC);
    long supervisor = fd >= 0 && fcntl(fd, F_GETLK, &l) == 0 && l.l_type != F_UNLCK ? (long)l.l_pid : 0;
    if (fd >= 0) close(fd);
    // the supervisor and its children (the keepers): which of them has the marker open?
    size_t holders = 0, looked = 0;
    DIR *proc = opendir("/proc");
    for (struct dirent *e; supervisor && proc && (e = readdir(proc)); ) {
        long pid = atol(e->d_name);
        if (pid <= 0) continue;
        char *stat = FileText(Text("/proc/%ld/stat", pid));
        const char *p = strrchr(stat, ')');
        long parent = p ? atol(p + 4) : 0;
        free(stat);
        if (pid != supervisor && parent != supervisor) continue;
        looked++;
        DIR *fds = opendir(Text("/proc/%ld/fd", pid));
        for (struct dirent *f; fds && (f = readdir(fds)); ) {
            char target[4096];
            ssize_t n = readlink(Text("/proc/%ld/fd/%s", pid, f->d_name), target, sizeof target - 1);
            if (n > 0) { target[n] = 0; holders += strcmp(target, marker) == 0; }
        }
        if (fds) closedir(fds);
    }
    if (proc) closedir(proc);
    Check(supervisor && looked >= 2 && holders == 0, "the supervisor and its %zu keepers hold no descriptor of the calling shell", looked - 1);
    if (supervisor) kill((pid_t)supervisor, SIGKILL);
    size_t count;
    bool gone = AllGone(Text("%s/stub-pids", dir), 5, &count);
    int code = Run(&s, "list", &out);
    Check(gone && code == 0 && strncmp(out, "1  failed ", 10) == 0, "the supervisor is killed: its helper's %zu processes are gone, and list says failed", count);
    char *state = FileText(Text("%s/1/state", base));
    Check(strcmp(state, "failed\n") == 0, "and the state file says so");
    WriteText(Text("%s/1/state", base), "running\n");
    code = Run(&s, "wait 1", &out);
    state = FileText(Text("%s/1/state", base));
    Check(code == 1 && strstr(out, "helper 1: failed: its supervisor ended while it ran") && strcmp(state, "failed\n") == 0,
          "wait writes the failed state it prints");
    WriteText(Text("%s/1/state", base), "running\n");
    code = Run(&s, "stop 1", &out);
    Check(code == 0 && strstr(out, "helper 1: failed"), "stop sees it too");
    WriteText(Text("%s/1/state", base), "running\n");
    code = Run(&s, Text("resume 1 %s", Brief("mk", "again\n")), &out);
    Check(code == 1 && strstr(out, "no session to go on with"), "resume sees it ended (and that it has no session to go on with)");
    EndSession(&s);
}

static void TestNoSession(void)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, Text("%s/build/tools/agent-run", gToolRoot), "list");
    Nob_String_Builder out = {0};
    setenv("OPENCODE_SESSION_ID", "ses_none", 1);
    int code = ToolCapture(&cmd, &out, (ToolIo){.errToOut = true});
    unsetenv("OPENCODE_SESSION_ID");
    nob_sb_append_null(&out);
    Check(code == 1 && strstr(out.items, "belongs to no session"), "a shell that isn't a session's: refused");
    nob_cmd_free(cmd);
    nob_sb_free(out);
}

// #endregion

int main(int argc, char **argv)
{
    ToolInit(argv, "test-agent-run", "test-agent-run");
    bool keep = argc == 2 && strcmp(argv[1], "--keep") == 0;
    if (argc > 1 && !keep) ToolDie(2, "usage: test-agent-run [--keep]");
    ToolProgram("agent-run");
    ToolProgram("stub-agent");
    ToolProgram("run-sh");
    char *scratch = MonoScratchTemp("test-agent-run");
    if (!scratch) {
        char *want = MonoScratchWanted();
        ToolDie(1, "can't make a folder in the scratch folder %s: %s", want ? want : "($MONOLITH_TMP, $HOME/tmp-work)", strerror(errno));
    }
    gT = scratch;
    signal(SIGPIPE, SIG_IGN);
    char *bash = NULL;
    Nob_Cmd which = {0};
    Nob_String_Builder found = {0};
    nob_cmd_append(&which, "sh", "-c", "command -v bash");
    if (ToolCapture(&which, &found, (ToolIo){0}) != 0) ToolDie(1, "bash not found");
    nob_sb_append_null(&found);
    found.items[strcspn(found.items, "\n")] = 0;
    bash = strdup(found.items);
    if (!ToolMkdirP(Text("%s/bin", gT)) || !ToolMkdirP(Text("%s/work", gT)) || !ToolMkdirP(Text("%s/requests", gT))) return 1;
    // the sessions: bash under each program's name
    if (symlink(bash, Text("%s/bin/opencode", gT)) != 0 || symlink(bash, Text("%s/bin/codex", gT)) != 0) ToolDie(1, "symlink: %s", strerror(errno));
    // the repository the sessions work in, with its agents: the real estimator, one written with CRLF, one without
    // front matter
    char *agents = Text("%s/work/.claude/agents", gT);
    if (!ToolMkdirP(agents)) return 1;
    char *estimator = FileText(Text("%s/.claude/agents/time-estimator.md", gToolRoot));
    WriteText(Text("%s/time-estimator.md", agents), estimator);
    WriteText(Text("%s/crlf.md", agents), "---\r\nname: crlf\r\ntools: Read, Grep\r\nmodel: opus\r\n---\r\n\r\nCRLF-AGENT-BODY\r\n");
    WriteText(Text("%s/nofront.md", agents), "name: nofront\ntools: Read\n\nNo front matter.\n");
    MUST("git", "-C", Text("%s/work", gT), "init", "-q");
    MUST("git", "-C", Text("%s/work", gT), "add", "-A");
    MUST("git", "-C", Text("%s/work", gT), "-c", "user.name=test", "-c", "user.email=test@localhost", "-c", "commit.gpgsign=false", "commit", "-q", "-m", "test");
    if (!ToolMkdirP(Text("%s/outside", gT))) return 1;
    // two sessions' folders that ended long ago: the one older than 7 days goes when a supervisor starts
    for (int i = 0; i < 2; i++) {
        char *folder = Text("%s/state/%s", gT, i ? "young" : "old"), *helper = Text("%s/1", folder);
        if (!ToolMkdirP(helper)) return 1;
        WriteText(Text("%s/state", helper), "done\n");
        struct timespec old[2] = { { time(NULL) - 8 * 86400, 0 }, { time(NULL) - 8 * 86400, 0 } };
        const char *paths[] = { Text("%s/state", helper), helper, folder };
        for (size_t k = 0; i == 0 && k < NOB_ARRAY_LEN(paths); k++) utimensat(AT_FDCWD, paths[k], old, 0);
    }

    static const char *const UNSET[] = { "MONOLITH_MODEL", "MONOLITH_MODEL_FAST", "MONOLITH_MODEL_DEFAULT", "MONOLITH_MODEL_HEAVY",
                                         "MONOLITH_AI_PARALLEL", "MONOLITH_AI_TIMEOUT", "MONOLITH_AI_IDLE", "MONOLITH_AGENT_RUN_WORKER",
                                         "CODEX_THREAD_ID", "OPENCODE_SESSION_ID" };
    for (size_t i = 0; i < NOB_ARRAY_LEN(UNSET); i++) unsetenv(UNSET[i]);
    setenv("MONOLITH_AI_PROGRAM", Text("%s/build/tools/stub-agent", gToolRoot), 1);
    setenv("MONOLITH_AGENT_RUN_DIR", Text("%s/state", gT), 1);
    setenv("MONOLITH_REQUESTS_DIR", Text("%s/requests", gT), 1);
    setenv("MONOLITH_STUB_AGENT_LOG", Text("%s/agent-log", gT), 1);
    setenv("MONOLITH_STUB_WORK", "0.5", 1);
    setenv("RUN_SH_DIR", Text("%s/run-sh", gT), 1);
    // gio trash (the supervisor's start trashes an old session) works here: the scratch folder is on the
    // developer's own file system. Its trash goes into this test's folder, never into the developer's.
    setenv("XDG_DATA_HOME", Text("%s/xdg-data", gT), 1);

    puts("OpenCode");
    TestBasics("opencode", "ses_basic");
    puts("Codex");
    TestBasics("codex", "thread-basic");
    puts("Faults, stop, the limit");
    TestFaults();
    TestLimit();
    puts("The session ends");
    TestSessionEnds();
    TestSupervisorKilled();
    TestNoSession();
    char *log = FileText(Text("%s/state/ses_basic/supervisor.log", gT));
    Check(strstr(log, Text("the trash: %s/state/old\n", gT)) && !strstr(log, "/state/young"),
          "a supervisor's start moves only the session that ended more than 7 days ago to the trash");
    Check(access(Text("%s/xdg-data/Trash/files/old", gT), F_OK) == 0 && access(Text("%s/state/old", gT), F_OK) != 0 &&
              access(Text("%s/state/young", gT), F_OK) == 0,
          "the old session arrived in this test's own trash (%s/xdg-data/Trash), the young one stayed", gT);

    if (keep || gFail) printf("The files are in %s\n", gT);
    else {
        // its own folder in the scratch folder: removed as a program (not through the hook), the one place
        // for a plain delete
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, "rm", "-rf", "--", gT);
        ToolRun(&cmd, (ToolIo){0});
        nob_cmd_free(cmd);
    }
    ToolSay(gFail ? "FAILED" : "OK");
    return gFail ? 1 : 0;
}
