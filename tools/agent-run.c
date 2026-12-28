// tools/agent-run.c -> build/tools/agent-run: helper agents for a session of an AI program that has no
// subagents monolith can steer (OpenCode, Codex), the way Claude Code uses its Agent tool. The session runs it
// in its shell: `start` queues a helper of the same program, `wait`, `list`, `resume` and `stop` work on it.
// One supervisor process per calling session runs the helpers (tools/agentproc.h: the keeper, the guard's
// proof, a folder per helper) and ends them all when the session's own process is gone.
// What a helper writes is data: control characters are removed before it is printed. `wait` waits about as
// long as the calling program's shell tool lets a command run (Codex: 25 seconds, OpenCode: 100).
// Reference: docs/code/agent-run.md

#define TOOL_SHARED "src/aiprogram.c", "src/aiprogram.h", "tools/agentproc.h",
#include "tool.h"
#include "../src/aiprogram.c"
#include "agentproc.h"

#define DEFAULT_PARALLEL 4      // helpers at once (MONOLITH_AI_PARALLEL)
#define WAIT_OPENCODE 100       // seconds `wait` waits by default: OpenCode's shell tool gives up after about 2 minutes,
#define WAIT_CODEX 25           // Codex's returns after at most 30 seconds (the model then has to poll)
#define KEEP_DAYS 7             // a session whose helpers all ended this long ago goes to the trash
#define WORKER_ENV "MONOLITH_AGENT_RUN_WORKER"

static const char *const TIERS[3] = { "fast", "default", "heavy" };
static const char *const TIER_ENV[3] = { "MONOLITH_MODEL_FAST", "MONOLITH_MODEL_DEFAULT", "MONOLITH_MODEL_HEAVY" };

static const AiProgram *gProgram;
static char *gBase;             // <state root>/<session key>: the calling session's helpers
static char *gRoot;             // <state root>: every session's
static long gSessionPid;        // the calling session's process and its start time (the client's: found; the
static unsigned long long gSessionStart;    // supervisor's: from the start that started it, never read back)
static char *gProgramPath;      // the program's file

// #region Small helpers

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

// A file's text as a heap string ("" when it isn't there)
static char *Read(const char *path)
{
    Nob_String_Builder sb = {0};
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) nob_read_entire_file(path, &sb);
    nob_sb_append_null(&sb);
    return sb.items;
}

static bool Exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

// Writes a whole file at once: another program never reads half of it
static bool Write(const char *path, const char *text)
{
    char *tmp = Text("%s.tmp%ld", path, (long)getpid());
    bool ok = nob_write_entire_file(tmp, text, strlen(text)) && rename(tmp, path) == 0;
    if (!ok) ToolErr("can't write %s: %s", path, strerror(errno));
    free(tmp);
    return ok;
}

static char *WorkerFile(int id, const char *name) { return Text("%s/%d/%s", gBase, id, name); }

// Text from a helper as it may go on the terminal: no control characters (the 8-bit ones a terminal obeys
// too); newlines kept or made spaces; at most `most` bytes (0: all). Heap string.
static char *Clean(const char *text, bool lines, size_t most)
{
    Nob_String_Builder sb = {0};
    for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; ) {
        size_t n = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
        bool good = n > 0;
        for (size_t i = 1; good && i < n; i++) good = (p[i] & 0xC0) == 0x80;
        if (most && sb.count + (good ? n : 1) > most) { nob_sb_append_cstr(&sb, "..."); break; }
        if (!good) { nob_da_append(&sb, '?'); p++; continue; }
        if (*p == '\n' && lines) nob_da_append(&sb, '\n');
        else if (*p < 0x20 || *p == 0x7F || (*p == 0xC2 && p[1] < 0xA0)) nob_da_append(&sb, ' ');
        else nob_sb_append_buf(&sb, (const char *)p, n);
        p += n;
    }
    while (sb.count && (sb.items[sb.count - 1] == '\n' || sb.items[sb.count - 1] == ' ')) sb.count--;
    nob_sb_append_null(&sb);
    return sb.items;
}

// The value of `key=` in a settings file's text, as a heap string ("" when it isn't there)
static char *Setting(const char *text, const char *key)
{
    size_t n = strlen(key);
    for (const char *line = text; *line; line += strcspn(line, "\n"), line += *line == '\n')
        if (strncmp(line, key, n) == 0 && line[n] == '=') return strndup(line + n + 1, strcspn(line + n + 1, "\n"));
    return strdup("");
}

static double Now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

// A number from the environment, when it is a sensible one
static double EnvNumber(const char *name, double fallback)
{
    const char *text = ToolEnv(name, "");
    char *end;
    double v = strtod(text, &end);
    return *text && !*end && v > 0 && v < 1e6 ? v : fallback;
}

// #endregion

// #region Processes

// A file of /proc as a heap string ("" when it can't be read): they say their size is 0
static char *ReadProc(const char *path)
{
    Nob_String_Builder sb = {0};
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    char buf[4096];
    for (ssize_t n; fd >= 0 && (n = read(fd, buf, sizeof buf)) > 0; ) nob_sb_append_buf(&sb, buf, (size_t)n);
    if (fd >= 0) close(fd);
    nob_sb_append_null(&sb);
    return sb.items;
}

// What /proc says about a process: its parent and its start time (clock ticks after boot). false: it is gone.
static bool ProcInfo(pid_t pid, pid_t *parent, unsigned long long *start)
{
    char *text = ReadProc(nob_temp_sprintf("/proc/%ld/stat", (long)pid));
    const char *p = strrchr(text, ')');
    char state = 0;
    int ppid = 0;
    bool ok = p && sscanf(p + 1, " %c %d", &state, &ppid) == 2 && state != 'Z' && state != 'X';
    // field 22 is the start time: p goes to the blank before each field from field 3 on
    for (int field = 3; ok && field <= 22; field++) {
        p = strchr(p + 1, ' ');
        ok = p != NULL;
    }
    if (ok && start) *start = strtoull(p + 1, NULL, 10);
    if (ok && parent) *parent = ppid;
    free(text);
    return ok;
}

// The calling session: the program whose variable this shell has, and the nearest process above this one that
// runs that program. false: there is none (a person's shell, or a session of another program).
static bool FindSession(const AiProgram **program, pid_t *pid, unsigned long long *start)
{
    for (pid_t p = getppid(), up; p > 1 && ProcInfo(p, &up, start); p = up) {
        char *comm = ReadProc(nob_temp_sprintf("/proc/%ld/comm", (long)p));
        comm[strcspn(comm, "\n")] = 0;
        for (int i = 0; i < AI_PROGRAM_COUNT && !*program; i++) {
            const AiProgram *a = &AI_PROGRAMS[i];
            const char *id = a->sessionEnv ? getenv(a->sessionEnv) : NULL;
            if (id && *id && (strcmp(comm, a->command) == 0 || (a->alt && strcmp(comm, a->alt) == 0))) *program = a;
        }
        free(comm);
        if (*program) { *pid = p; return true; }
    }
    return false;
}

// Is pid 1 something other than an init system? Then this shell is in a PID namespace of its own, such as
// Codex's sandbox, and the session's process can't be seen from here
static bool TopIsNamespace(void)
{
    char *comm = ReadProc("/proc/1/comm");
    comm[strcspn(comm, "\n")] = 0;
    bool init = strcmp(comm, "systemd") == 0 || strcmp(comm, "init") == 0 || strcmp(comm, "openrc-init") == 0 ||
                strcmp(comm, "runit") == 0 || strcmp(comm, "s6-svscan") == 0 || strcmp(comm, "tini") == 0;
    free(comm);
    return !init;
}

// Runs this program under a helper? Its keeper and supervisor are agent-run processes above it, whatever
// the helper did to its environment
static bool UnderSupervisor(void)
{
    bool under = false;
    for (pid_t p = getppid(), up; p > 1 && !under && ProcInfo(p, &up, NULL); p = up) {
        char *comm = ReadProc(nob_temp_sprintf("/proc/%ld/comm", (long)p));
        comm[strcspn(comm, "\n")] = 0;
        under = strcmp(comm, "agent-run") == 0;
        free(comm);
    }
    return under;
}

// The session's key: its id, as a folder's name
static char *SessionKey(const AiProgram *p)
{
    char *key = strdup(getenv(p->sessionEnv));
    for (char *c = key; *c; c++)
        if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_' && *c != '.') *c = '_';
    if (key[0] == '.') key[0] = '_';
    return key;
}

// Where the state of every session's helpers is: build/agent-run/ of the main checkout (also when this
// program runs in a worktree). MONOLITH_AGENT_RUN_DIR names another folder (tests).
static char *StateRoot(void)
{
    const char *own = ToolEnv("MONOLITH_AGENT_RUN_DIR", "");
    if (*own) return ToolNormalize(own);
    Nob_Cmd git = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&git, "git", "-C", gToolRoot, "rev-parse", "--path-format=absolute", "--git-common-dir");
    int status = ToolCapture(&git, &out, (ToolIo){.err = "/dev/null"});
    nob_cmd_free(git);
    nob_sb_append_null(&out);
    char *end = strstr(out.items, "/.git\n");
    char *root = status == 0 && end ? strndup(out.items, (size_t)(end - out.items)) : strdup(gToolRoot);
    nob_sb_free(out);
    char *folder = Text("%s/build/agent-run", root);
    free(root);
    return folder;
}

// The supervisor holds a write lock on <base>/lock while it lives (fcntl: not passed on to the keepers it
// forks, so the lock ends with it)
static int gLock = -1;

static int LockFile(void)
{
    if (gLock < 0) gLock = open(nob_temp_sprintf("%s/lock", gBase), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    return gLock;
}

static bool Lock(bool take)
{
    struct flock l = { .l_type = take ? F_WRLCK : F_UNLCK, .l_whence = SEEK_SET };
    return LockFile() >= 0 && fcntl(gLock, F_SETLK, &l) == 0;
}

static bool SupervisorRuns(void)
{
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    return LockFile() >= 0 && fcntl(gLock, F_GETLK, &l) == 0 && l.l_type != F_UNLCK;
}

// Starts the supervisor when none runs: in a session of its own (setsid), so the end of the shell command
// that started it doesn't end it, and not a child of that command
static void EnsureSupervisor(void)
{
    if (SupervisorRuns()) return;
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (fork() != 0) _exit(0);
        int null = open("/dev/null", O_RDWR);
        int log = open(nob_temp_sprintf("%s/supervisor.log", gBase), O_WRONLY | O_CREAT | O_APPEND, 0666);
        dup2(null, STDIN_FILENO);
        dup2(log >= 0 ? log : null, STDOUT_FILENO);
        dup2(log >= 0 ? log : null, STDERR_FILENO);
        // nothing of the calling shell's: its descriptors, our lock's, the two above
        close_range(3, ~0U, 0);
        char pid[32], start[32];
        snprintf(pid, sizeof pid, "%ld", gSessionPid);
        snprintf(start, sizeof start, "%llu", gSessionStart);
        execl(gToolSelf, gToolSelf, "supervise", gBase, pid, start, gProgram->name, gProgramPath, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) ToolDie(1, "can't start the supervisor: %s", strerror(errno));
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

// #endregion

// #region The supervisor

typedef struct {
    int id;
    char *folder;
    char *dir, *model;
    AgentSession s;
    char *stopWhy;              // why it is being stopped (NULL: it isn't)
    bool stopFails;             // and that makes it failed, not stopped
} Worker;

static struct { Worker **items; size_t count, capacity; } gWorkers;
static volatile sig_atomic_t gTold;    // SIGTERM, SIGINT or SIGHUP

static void OnSignal(int sig) { gTold = sig; }

static void SetState(int id, const char *state, const char *why)
{
    if (why) {
        char *file = WorkerFile(id, "why.txt"), *text = Text("%s\n", why);
        Write(file, text);
        free(text);
        free(file);
    }
    char *file = WorkerFile(id, "state"), *text = Text("%s\n", state);
    Write(file, text);
    free(text);
    free(file);
}

// The helper's state: one of the known words, "" when it has none (a helper can write the file: anything
// else is "unknown")
static char *State(int id)
{
    static const char *const STATES[] = { "queued", "running", "done", "failed", "stopped" };
    char *file = WorkerFile(id, "state"), *text = Read(file);
    text[strcspn(text, "\n")] = 0;
    free(file);
    bool known = !*text;
    for (size_t i = 0; i < NOB_ARRAY_LEN(STATES) && !known; i++) known = strcmp(text, STATES[i]) == 0;
    if (known) return text;
    free(text);
    return strdup("unknown");
}

static Worker *Running(int id)
{
    for (size_t i = 0; i < gWorkers.count; i++) if (gWorkers.items[i]->id == id) return gWorkers.items[i];
    return NULL;
}

// A list of helper ids (a nob dynamic array)
typedef struct { int *items; size_t count, capacity; } IdList;

// The helpers' ids, ascending
static void Ids(IdList *ids)
{
    DIR *d = opendir(gBase);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        char *end;
        long id = strtol(e->d_name, &end, 10);
        if (!*end && id > 0 && id < 1000000 && isdigit((unsigned char)e->d_name[0])) nob_da_append(ids, (int)id);
    }
    if (d) closedir(d);
    for (size_t i = 1; i < ids->count; i++)
        for (size_t k = i; k > 0 && ids->items[k - 1] > ids->items[k]; k--) {
            int t = ids->items[k];
            ids->items[k] = ids->items[k - 1];
            ids->items[k - 1] = t;
        }
}

// Marks a stop request as handled, so that a later `resume` isn't stopped by it
static void StopHandled(int id)
{
    char *from = WorkerFile(id, "stop"), *to = WorkerFile(id, "stop.handled");
    rename(from, to);
    free(from);
    free(to);
}

// Starts the helper's next turn: its brief, or the message `resume` left
static void StartWorker(int id, const char *programPath)
{
    char *settings = WorkerFile(id, "settings"), *next = WorkerFile(id, "next.txt"), *brief = WorkerFile(id, "brief.txt");
    char *text = Read(settings);
    Worker *w = calloc(1, sizeof *w);
    if (!w) ToolDie(1, "out of memory");
    w->id = id;
    w->folder = Text("%s/%d", gBase, id);
    w->dir = Setting(text, "dir");
    w->model = Setting(text, "model");
    char *readOnly = Setting(text, "read-only"), *session = WorkerFile(id, "session-id");
    bool resume = Exists(next);
    char *prompt = Read(resume ? next : brief);
    w->s = (AgentSession){ .program = gProgram, .path = programPath, .folder = w->folder, .dir = w->dir, .model = w->model,
                           .readOnly = strcmp(readOnly, "yes") == 0 };
    if (resume) {
        char *sent = WorkerFile(id, "next.sent");
        rename(next, sent);
        free(sent);
        char *sid = Read(session);
        sid[strcspn(sid, "\n")] = 0;
        if (*sid) w->s.session = sid;
        else free(sid);
    }
    nob_da_append(&gWorkers, w);
    if (strcmp(gProgram->name, "codex") == 0 && !AgentCodexTrusted(programPath, w->dir, w->folder)) {
        w->stopWhy = strdup("Codex doesn't run monolith's guard here yet. Open `codex` in the repo once, trust the project, "
                            "then type /hooks and trust monolith's hooks.");
        w->stopFails = true;
    } else if (!AgentStart(&w->s, prompt)) {
        w->stopWhy = Text("%s could not be started", gProgram->title);
        w->stopFails = true;
    } else {
        SetState(id, "running", NULL);
    }
    free(prompt);
    free(readOnly);
    free(session);
    free(text);
    free(settings);
    free(next);
    free(brief);
}

static void FreeWorker(Worker *w)
{
    AgentSessionFree(&w->s);
    free(w->folder);
    free(w->dir);
    free(w->model);
    free(w->stopWhy);
    free(w);
}

// The turn has ended: its reply, its state, and why
static void FinishWorker(Worker *w)
{
    AgentSession *s = &w->s;
    if (s->session) {
        char *file = WorkerFile(w->id, "session-id");
        Write(file, s->session);
        free(file);
    }
    char *reply = WorkerFile(w->id, "reply.txt");
    Write(reply, s->report.reply ? s->report.reply : "");
    free(reply);
    char *why = NULL;
    const char *state = "done";
    if (w->stopWhy) {
        state = w->stopFails ? "failed" : "stopped";
        why = strdup(w->stopWhy);
    } else if (s->fault) {
        state = "failed";
        char *what = Clean(s->faultText, false, 200);
        why = Text("stopped: %s: %s", s->fault, what);
        free(what);
    } else if (s->report.error) {
        state = "failed";
        why = Text("%s reported an error: %s", gProgram->title, s->report.error);
    } else if (s->proc.status != 0) {
        state = "failed";
        char *err = Read(s->proc.files[1]);
        for (size_t n = strlen(err); n && isspace((unsigned char)err[n - 1]); ) err[--n] = 0;
        char *last = strrchr(err, '\n');
        why = Text("%s ended with status %d%s%s", gProgram->title, s->proc.status, *err ? ": " : "", last ? last + 1 : err);
        free(err);
    }
    SetState(w->id, state, why ? why : "");
    free(why);
    StopHandled(w->id);
}

static void StopWorker(Worker *w, const char *why, bool fails)
{
    if (w->stopWhy) return;
    w->stopWhy = strdup(why);
    w->stopFails = fails;
    AgentProcStop(&w->s.proc);
}

// The session's process, as the `start` that started this supervisor found it (kept here: a helper can
// write the file), still runs
static bool SessionAlive(void)
{
    unsigned long long now = 0;
    return gSessionPid > 1 && ProcInfo((pid_t)gSessionPid, NULL, &now) && now == gSessionStart;
}

// Ends every helper and waits until each one and everything it started is gone
static void StopAll(const char *why)
{
    for (size_t i = 0; i < gWorkers.count; i++) StopWorker(gWorkers.items[i], why, false);
    for (size_t left = gWorkers.count; left; ) {
        left = 0;
        for (size_t i = 0; i < gWorkers.count; i++) {
            Worker *w = gWorkers.items[i];
            if (!w->s.proc.keeper) continue;
            if (AgentPoll(&w->s)) FinishWorker(w);
            else left++;
        }
        if (left) nanosleep(&(struct timespec){0, 50 * 1000000L}, NULL);
    }
}

// Every session's folder whose helpers have all ended, the last more than KEEP_DAYS ago, goes to the trash
static void TrashOld(void)
{
    DIR *d = opendir(gRoot);
    time_t now = time(NULL);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        if (e->d_name[0] == '.') continue;
        char *folder = Text("%s/%s", gRoot, e->d_name);
        bool old = strcmp(folder, gBase) != 0;
        struct stat st;
        if (old && stat(folder, &st) == 0 && S_ISDIR(st.st_mode)) {
            old = now - st.st_mtime > KEEP_DAYS * 86400;
            DIR *in = opendir(folder);
            for (struct dirent *f; old && in && (f = readdir(in)); ) {
                if (f->d_name[0] == '.') continue;
                char *state = Text("%s/%s/state", folder, f->d_name), *text = Read(state);
                bool over = strncmp(text, "done", 4) == 0 || strncmp(text, "failed", 6) == 0 || strncmp(text, "stopped", 7) == 0;
                if (stat(state, &st) == 0) old = over && now - st.st_mtime > KEEP_DAYS * 86400;
                free(text);
                free(state);
            }
            if (in) closedir(in);
            if (old) fprintf(stderr, "agent-run: %s the trash: %s\n", ToolTrash(folder, true) == 0 ? "moved to" : "could not move to", folder);
        }
        free(folder);
    }
    if (d) closedir(d);
}

// The supervisor of one calling session: runs while a helper is queued or runs, and no longer than the session
static int Supervise(char **argv)
{
    gSessionPid = atol(argv[0]);
    gSessionStart = strtoull(argv[1], NULL, 10);
    if (!(gProgram = AiByName(argv[2])) || gSessionPid <= 1) ToolDie(2, "supervise: wrong arguments");
    const char *path = argv[3];
    if (!Lock(true)) return 0;      // another one runs
    signal(SIGTERM, OnSignal);
    signal(SIGINT, OnSignal);
    signal(SIGHUP, OnSignal);
    signal(SIGPIPE, SIG_IGN);
    TrashOld();
    double minutes = EnvNumber("MONOLITH_AI_TIMEOUT", 60), idle = EnvNumber("MONOLITH_AI_IDLE", 10);
    long parallel = (long)EnvNumber("MONOLITH_AI_PARALLEL", DEFAULT_PARALLEL);
    if (parallel < 1) parallel = 1;
    // what the helpers' environment holds: they may start no helpers, and are no part of the calling session
    setenv(WORKER_ENV, "1", 1);
    for (int i = 0; i < AI_PROGRAM_COUNT; i++) if (AI_PROGRAMS[i].sessionEnv) unsetenv(AI_PROGRAMS[i].sessionEnv);
    unsetenv("CODEX_SESSION_ID");
    unsetenv("CODEX_TOOL_CALL_ID");
    unsetenv("CODEX_SANDBOX_NETWORK_DISABLED");    // (set in Codex's sandbox; a command let out of it may still have it)

    // a helper that says it runs ran under a supervisor that is gone (killed with SIGKILL: its keepers ended it)
    IdList ids = {0};
    Ids(&ids);
    for (size_t i = 0; i < ids.count; i++) {
        char *state = State(ids.items[i]);
        if (strcmp(state, "running") == 0) SetState(ids.items[i], "failed", "its supervisor ended while it ran");
        free(state);
    }

    for (;; nob_temp_reset()) {
        if (gTold || !SessionAlive()) {
            const char *why = gTold ? "agent-run's supervisor was stopped" : "the calling session ended";
            StopAll(why);
            ids.count = 0;
            Ids(&ids);
            for (size_t i = 0; i < ids.count; i++) {
                char *state = State(ids.items[i]);
                if (strcmp(state, "queued") == 0) SetState(ids.items[i], "stopped", why);
                free(state);
            }
            break;
        }
        // stop requests, and what may start
        ids.count = 0;
        Ids(&ids);
        size_t queued = 0;
        for (size_t i = 0; i < ids.count; i++) {
            int id = ids.items[i];
            char *state = State(id), *stop = WorkerFile(id, "stop");
            Worker *w = Running(id);
            bool stopAsked = Exists(stop);
            if (w && stopAsked) StopWorker(w, "stopped by agent-run stop", false);
            else if (!w && strcmp(state, "queued") == 0) {
                if (stopAsked) {
                    SetState(id, "stopped", "stopped by agent-run stop before it started");
                    StopHandled(id);
                } else if ((long)gWorkers.count < parallel) StartWorker(id, path);
                else queued++;
            }
            free(stop);
            free(state);
        }
        // the running ones
        for (size_t i = 0; i < gWorkers.count; ) {
            Worker *w = gWorkers.items[i];
            bool ended = !w->s.proc.keeper || AgentPoll(&w->s);
            double now = AgentClock();
            if (!ended && now - w->s.proc.started > minutes * 60)
                StopWorker(w, nob_temp_sprintf("stopped after the time limit of %g minutes (MONOLITH_AI_TIMEOUT)", minutes), true);
            else if (!ended && now - w->s.active > idle * 60)
                StopWorker(w, nob_temp_sprintf("stopped after %g minutes without a sign of life (MONOLITH_AI_IDLE)", idle), true);
            if (!ended) { i++; continue; }
            FinishWorker(w);
            FreeWorker(w);
            gWorkers.items[i] = gWorkers.items[--gWorkers.count];
        }
        if (!gWorkers.count && !queued) {
            // Nothing left: let go of the lock, then look once more. A `start` that queued a helper after the last
            // look either finds the lock free and starts a supervisor, or found it taken: then its helper is
            // already on disk and this look finds it
            bool more = false;
            Lock(false);
            ids.count = 0;
            Ids(&ids);
            for (size_t i = 0; i < ids.count && !more; i++) {
                char *state = State(ids.items[i]);
                more = strcmp(state, "queued") == 0;
                free(state);
            }
            if (!more || !Lock(true)) break;
            continue;
        }
        nanosleep(&(struct timespec){0, 200 * 1000000L}, NULL);
    }
    nob_da_free(ids);
    for (size_t i = 0; i < gWorkers.count; i++) FreeWorker(gWorkers.items[i]);
    nob_da_free(gWorkers);
    return 0;
}

// #endregion

// #region The commands

static void Usage(FILE *out)
{
    fprintf(out, "usage: agent-run start <brief file> [--tier fast|default|heavy] [--dir <folder>] [--read-only] [--agent <name>]\n"
                 "       agent-run list\n"
                 "       agent-run wait <id> [--timeout <seconds>]\n"
                 "       agent-run resume <id> <message file>\n"
                 "       agent-run stop <id>\n");
}

static int UsageError(const char *fmt, const char *what)
{
    ToolErr(fmt, what);
    Usage(stderr);
    return 2;
}

static char *ReadInput(const char *path, const char *what)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) ToolDie(2, "%s %s: no such file", what, path);
    char *text = Read(path);
    if (!*text) ToolDie(2, "%s %s is empty", what, path);
    if ((off_t)strlen(text) != st.st_size) ToolDie(2, "%s %s holds a NUL byte: it has to be text", what, path);
    return text;
}

// A helper's id from the command line; it has to exist
static int TakeId(const char *text)
{
    char *end;
    long id = strtol(text, &end, 10);
    char *state = *end || id < 1 || id > 999999 ? strdup("") : State((int)id);
    bool known = *state != 0;
    free(state);
    if (!known) ToolDie(2, "no helper %s in this session (agent-run list shows them)", text);
    return (int)id;
}

// The repository's own git folder (shared by all its worktrees) for a folder in it. Heap string or NULL.
static char *CommonDir(const char *dir)
{
    Nob_Cmd git = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&git, "git", "-C", dir, "rev-parse", "--path-format=absolute", "--git-common-dir");
    int status = ToolCapture(&git, &out, (ToolIo){.err = "/dev/null"});
    nob_cmd_free(git);
    nob_sb_append_null(&out);
    out.items[strcspn(out.items, "\n")] = 0;
    char *real = status == 0 && out.items[0] == '/' ? realpath(out.items, NULL) : NULL;
    nob_sb_free(out);
    return real;
}

// The top folder of the git checkout at `dir`, else dir itself. Heap string.
static char *TopFolder(const char *dir)
{
    Nob_Cmd git = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&git, "git", "-C", dir, "rev-parse", "--show-toplevel");
    int status = ToolCapture(&git, &out, (ToolIo){.err = "/dev/null"});
    nob_cmd_free(git);
    nob_sb_append_null(&out);
    out.items[strcspn(out.items, "\n")] = 0;
    char *top = strdup(status == 0 && out.items[0] == '/' ? out.items : dir);
    nob_sb_free(out);
    return top;
}

// An agent's definition, .claude/agents/<name>.md: its body goes before the brief, `model:` picks the tier,
// and one whose `tools:` lack Write, Edit and Bash may only read
static char *AgentDefinition(const char *name, int *tier, bool *readOnly)
{
    for (const char *c = name; *c; c++)
        if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') ToolDie(2, "--agent %s: no such agent", name);
    // (the repo the session works in: the one of its current folder, else this program's)
    char *here = getcwd(NULL, 0), *git = here ? CommonDir(here) : NULL, *top = git ? TopFolder(here) : strdup(gToolRoot);
    char *path = Text("%s/.claude/agents/%s.md", top, name), *text = Read(path);
    free(here);
    free(git);
    free(top);
    if (!*text) ToolDie(2, "--agent %s: no such agent (%s)", name, path);
    free(path);
    // (written on Windows: CRLF)
    char *w = text;
    for (const char *r = text; *r; r++) if (!(*r == '\r' && r[1] == '\n')) *w++ = *r;
    *w = 0;
    char *body = text;
    // its front matter decides the tier and whether it may write: without one it isn't run
    if (strncmp(text, "---\n", 4) != 0 || !strstr(text + 4, "\n---\n"))
        ToolDie(1, "--agent %s: its front matter (between two lines ---) can't be read", name);
    {
        char *end = strstr(text + 4, "\n---\n");
        *end = 0;
        body = end + 5;
        for (char *line = text + 4; *line; line += strcspn(line, "\n"), line += *line == '\n') {
            if (strncmp(line, "model:", 6) == 0) {
                const char *v = line + 6 + strspn(line + 6, " ");
                size_t n = strcspn(v, " \n");
                if (*tier < 0) *tier = strncmp(v, "haiku", n) == 0 && n == 5 ? 0 : strncmp(v, "opus", n) == 0 && n == 4 ? 2 : 1;
            } else if (strncmp(line, "tools:", 6) == 0) {
                char *list = strndup(line + 6, strcspn(line + 6, "\n"));
                if (!strstr(list, "Write") && !strstr(list, "Edit") && !strstr(list, "Bash")) *readOnly = true;
                free(list);
            }
        }
    }
    body += strspn(body, "\n");
    char *copy = strdup(body);
    free(text);
    return copy;
}

static int Start(int argc, char **argv)
{
    const char *briefFile = NULL, *dirArg = NULL, *agent = NULL;
    int tier = -1;
    bool readOnly = false;
    for (int i = 0; i < argc; i++) {
        const char *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(argv[i], "--read-only") == 0) readOnly = true;
        else if (strcmp(argv[i], "--tier") == 0 && value) {
            tier = -1;
            for (int t = 0; t < 3; t++) if (strcmp(value, TIERS[t]) == 0) tier = t;
            if (tier < 0) return UsageError("--tier %s: fast, default or heavy", value);
            i++;
        } else if (strcmp(argv[i], "--dir") == 0 && value) { dirArg = value; i++; }
        else if (strcmp(argv[i], "--agent") == 0 && value) { agent = value; i++; }
        else if (argv[i][0] != '-' && !briefFile) briefFile = argv[i];
        else return UsageError("start: %s isn't understood", argv[i]);
    }
    if (!briefFile) return UsageError("start: %s", "the brief file is missing");
    char *brief = ReadInput(briefFile, "the brief");
    char *prompt = brief;
    if (agent) {
        bool agentReads = false;
        char *body = AgentDefinition(agent, &tier, &agentReads);
        readOnly = readOnly || agentReads;
        prompt = Text("%s\n\n%s", body, brief);
        free(body);
        free(brief);
    }
    if (tier < 0) tier = 1;
    if (readOnly) {
        AiArgs probe = {0};
        AiReadOnlyArgs(gProgram, &probe, "x", NULL, NULL);
        bool can = !probe.failed;
        AiArgsFree(&probe);
        if (!can) ToolDie(1, "--read-only: %s can't hold a helper to reading", gProgram->title);
    }
    char *dir;
    if (dirArg) {
        dir = realpath(dirArg, NULL);
        struct stat st;
        if (!dir || stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) ToolDie(2, "--dir %s: no such folder", dirArg);
    } else {
        char *cwd = getcwd(NULL, 0);
        if (!cwd) ToolDie(1, "can't read the current folder: %s", strerror(errno));
        dir = TopFolder(cwd);
        free(cwd);
    }
    // the guard, the prompts and OpenCode's agents come from the checkout the helper runs in: one of the repo the
    // session works in (the one of its current folder, else this program's)
    char *here = getcwd(NULL, 0), *theirs = CommonDir(dir), *ours = here ? CommonDir(here) : NULL;
    free(here);
    if (!ours) ours = CommonDir(gToolRoot);
    if (!theirs || !ours || strcmp(theirs, ours) != 0)
        ToolDie(2, "%s isn't a checkout of this repo (the repo's guard and prompts would be missing there): make a worktree "
                   "with `git worktree add <folder>` and pass that folder", dirArg ? dirArg : dir);
    free(theirs);
    free(ours);
    const char *model = ToolEnv(TIER_ENV[tier], "");
    if (!*model) model = ToolEnv("MONOLITH_MODEL", "");

    // a new id: the next number, taken with mkdir so two starts at once get two
    IdList ids = {0};
    Ids(&ids);
    int id = ids.count ? ids.items[ids.count - 1] + 1 : 1;
    nob_da_free(ids);
    for (; ; id++) {
        if (mkdir(nob_temp_sprintf("%s/%d", gBase, id), 0777) == 0) break;
        if (errno != EEXIST) ToolDie(1, "can't make %s/%d: %s", gBase, id, strerror(errno));
    }
    char *file = WorkerFile(id, "brief.txt");
    bool ok = Write(file, prompt);
    free(file);
    char *settings = Text("tier=%s\nmodel=%s\ndir=%s\nread-only=%s\nagent=%s\nstarted=%.0f\n", TIERS[tier], model, dir,
                          readOnly ? "yes" : "no", agent ? agent : "", Now());
    file = WorkerFile(id, "settings");
    ok = ok && Write(file, settings);
    free(file);
    free(settings);
    if (!ok) return 1;
    SetState(id, "queued", "");
    EnsureSupervisor();
    printf("agent-run: helper %d started (%s tier%s%s%s) in %s. Wait for it: agent-run wait %d\n", id, TIERS[tier],
           *model ? ", " : "", model, readOnly ? ", read-only" : "", dir, id);
    free(dir);
    free(prompt);
    return 0;
}

static bool Over(const char *state)
{
    return strcmp(state, "done") == 0 || strcmp(state, "failed") == 0 || strcmp(state, "stopped") == 0;
}

// The helper's state, after setting right one that says `running` though its supervisor is gone (killed:
// its keepers ended the helper)
static char *Settled(int id)
{
    char *state = State(id);
    if (strcmp(state, "running") != 0 || SupervisorRuns()) return state;
    // (a supervisor that ended just now wrote the helper's end before it let go of the lock)
    free(state);
    state = State(id);
    if (strcmp(state, "running") != 0) return state;
    SetState(id, "failed", "its supervisor ended while it ran");
    free(state);
    return strdup("failed");
}

// Its state, why, and its reply; the folder last
static int Report(int id, const char *state)
{
    char *whyFile = WorkerFile(id, "why.txt"), *replyFile = WorkerFile(id, "reply.txt");
    char *why = Read(whyFile), *reply = Read(replyFile);
    char *cleanWhy = Clean(why, false, 600), *cleanReply = Clean(reply, true, 0);
    printf("agent-run: helper %d: %s%s%s\n", id, state, *cleanWhy && strcmp(state, "done") != 0 ? ": " : "",
           strcmp(state, "done") != 0 ? cleanWhy : "");
    if (*cleanReply) printf("%s\n", cleanReply);
    printf("agent-run: its files: %s/%d\n", gBase, id);
    free(cleanWhy);
    free(cleanReply);
    free(why);
    free(reply);
    free(whyFile);
    free(replyFile);
    return strcmp(state, "done") == 0 ? 0 : 1;
}

static int Wait(int argc, char **argv)
{
    if (argc != 1 && !(argc == 3 && strcmp(argv[1], "--timeout") == 0)) return UsageError("wait: %s", "wait <id> [--timeout <seconds>]");
    double timeout = strcmp(gProgram->name, "codex") == 0 ? WAIT_CODEX : WAIT_OPENCODE;
    if (argc == 3) {
        char *end;
        timeout = strtod(argv[2], &end);
        if (*end || timeout < 0 || timeout > 1e6) return UsageError("wait: --timeout %s: seconds", argv[2]);
    }
    int id = TakeId(argv[0]);
    double ensured = 0;
    for (double start = AgentClock(); ; ) {
        char *state = Settled(id);
        if (Over(state)) {
            int status = Report(id, state);
            free(state);
            return status;
        }
        // a queued helper needs a supervisor
        if (strcmp(state, "queued") == 0 && AgentClock() - ensured > 1 && !SupervisorRuns()) {
            EnsureSupervisor();
            ensured = AgentClock();
        }
        if (AgentClock() - start >= timeout) {
            printf("agent-run: helper %d: still %s after %g seconds; wait again (agent-run wait %d)\nagent-run: its files: %s/%d\n",
                   id, state, timeout, id, gBase, id);
            free(state);
            return 3;
        }
        free(state);
        nanosleep(&(struct timespec){0, 200 * 1000000L}, NULL);
    }
}

static int List(int argc)
{
    if (argc != 0) return UsageError("list: %s", "takes no arguments");
    IdList ids = {0};
    Ids(&ids);
    size_t shown = 0;
    for (size_t i = 0; i < ids.count; i++) {
        int id = ids.items[i];
        char *state = Settled(id);
        if (!*state) { free(state); continue; }
        char *settingsFile = WorkerFile(id, "settings"), *replyFile = WorkerFile(id, "reply.txt");
        char *settings = Read(settingsFile), *reply = Read(replyFile);
        char *tier = Setting(settings, "tier"), *dir = Setting(settings, "dir"), *started = Setting(settings, "started");
        double since = Now() - strtod(started, NULL);       // (the file's number may be anything)
        long age = since > 0 && since < 1e15 ? (long)since : 0;
        reply[strcspn(reply, "\n")] = 0;
        char *line = Clean(reply, false, 100), *cleanDir = Clean(dir, false, 0), *cleanTier = Clean(tier, false, 10);
        char ageText[32];
        if (age >= 3600) snprintf(ageText, sizeof ageText, "%ldh%02ldm", age / 3600, age / 60 % 60);
        else snprintf(ageText, sizeof ageText, "%ldm%02lds", age / 60, age % 60);
        printf("%d  %-7s  %-7s  %s  %s  %s\n", id, state, cleanTier, cleanDir, ageText, line);
        shown++;
        free(line);
        free(cleanTier);
        free(cleanDir);
        free(tier);
        free(dir);
        free(started);
        free(settings);
        free(reply);
        free(settingsFile);
        free(replyFile);
        free(state);
    }
    if (!shown) printf("agent-run: no helpers in this session\n");
    nob_da_free(ids);
    return 0;
}

static int Resume(int argc, char **argv)
{
    if (argc != 2) return UsageError("resume: %s", "resume <id> <message file>");
    int id = TakeId(argv[0]);
    char *message = ReadInput(argv[1], "the message");
    char *state = Settled(id), *session = WorkerFile(id, "session-id");
    if (!Over(state)) ToolDie(1, "helper %d is still %s: wait for it first", id, state);
    char *sid = Read(session);
    if (!*sid) ToolDie(1, "helper %d has no session to go on with (it never got as far as starting one)", id);
    StopHandled(id);
    char *file = WorkerFile(id, "next.txt");
    if (!Write(file, message)) return 1;
    SetState(id, "queued", "");
    EnsureSupervisor();
    printf("agent-run: helper %d resumed. Wait for it: agent-run wait %d\n", id, id);
    free(file);
    free(sid);
    free(session);
    free(state);
    free(message);
    return 0;
}

static int Stop(int argc, char **argv)
{
    if (argc != 1) return UsageError("stop: %s", "stop <id>");
    int id = TakeId(argv[0]);
    char *state = Settled(id);
    if (!Over(state)) {
        char *file = WorkerFile(id, "stop");
        Write(file, "stop\n");
        free(file);
        if (strcmp(state, "queued") == 0) EnsureSupervisor();
        // its keeper gives it 2 seconds after SIGTERM
        // (a supervisor just started takes a moment to take its lock)
        for (double start = AgentClock(); !Over(state) && AgentClock() - start < 10 && (SupervisorRuns() || AgentClock() - start < 1); ) {
            nanosleep(&(struct timespec){0, 100 * 1000000L}, NULL);
            free(state);
            state = Settled(id);
        }
    }
    printf("agent-run: helper %d: %s\n", id, state);
    free(state);
    return 0;
}

// #endregion

int main(int argc, char **argv)
{
    ToolInit(argv, "agent-run", "agent-run");
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) { Usage(stderr); return 2; }
    const char *command = argv[1];
    if (strcmp(command, "--help") == 0 || strcmp(command, "help") == 0) { Usage(stdout); return 0; }
    if (strcmp(command, "supervise") == 0 && argc == 7) {
        gBase = strdup(argv[2]);
        if (!gBase || !strrchr(gBase, '/')) ToolDie(1, "supervise: %s is no helper folder", argv[2]);
        gRoot = strndup(gBase, (size_t)(strrchr(gBase, '/') - gBase));
        return Supervise(argv + 3);
    }
    bool known = false;
    static const char *const COMMANDS[] = { "start", "list", "wait", "resume", "stop" };
    for (size_t i = 0; i < NOB_ARRAY_LEN(COMMANDS); i++) known = known || strcmp(command, COMMANDS[i]) == 0;
    if (!known) return UsageError("%s: no such command", command);

    bool starts = strcmp(command, "start") == 0 || strcmp(command, "resume") == 0;
    if (starts && (*ToolEnv(WORKER_ENV, "") || UnderSupervisor())) ToolDie(1, "a helper can't start helpers of its own: do the work yourself");
    pid_t pid = 0;
    unsigned long long start = 0;
    if (!FindSession(&gProgram, &pid, &start)) {
        // Codex's sandbox: a namespace of its own (no process above the shell's) and no network
        const char *codex = getenv("CODEX_THREAD_ID");
        if (codex && *codex && (getenv("CODEX_SANDBOX_NETWORK_DISABLED") || TopIsNamespace()))
            ToolDie(1, "this shell runs in Codex's sandbox, where helpers can't be started: they need the session's process "
                       "and the network. Run every agent-run command outside the sandbox: with sandbox_permissions "
                       "\"require_escalated\" and prefix_rule [\"build/tools/agent-run\"] (the developer approves it once)");
        ToolDie(1, "this shell belongs to no session that agent-run serves: it starts helpers for an AI session that runs it in its own shell");
    }
    gSessionPid = pid;
    gSessionStart = start;
    gRoot = StateRoot();
    char *key = SessionKey(gProgram);
    gBase = Text("%s/%s", gRoot, key);
    free(key);
    if (!ToolMkdirP(gBase)) return 1;
    // the program's file: the one MONOLITH_AI_PROGRAM names (tests), else the session's own, else the one in PATH
    if (!*ToolEnv(gProgram->pathEnv, "")) {
        char buf[4096];
        ssize_t n = readlink(nob_temp_sprintf("/proc/%ld/exe", (long)pid), buf, sizeof buf - 1);
        if (n > 0) {
            buf[n] = 0;
            if (access(buf, X_OK) == 0) gProgramPath = strdup(buf);
        }
    }
    if (!gProgramPath) gProgramPath = AiFind(gProgram);
    if (!gProgramPath) {
        char *why = AiNotFound(gProgram);
        ToolDie(1, "%s", why ? why : "AI program not found");
    }
    int n = argc - 2;
    char **rest = argv + 2;
    if (strcmp(command, "start") == 0) return Start(n, rest);
    if (strcmp(command, "list") == 0) return List(n);
    if (n < 1) return UsageError("%s: the helper's id is missing", command);
    if (strcmp(command, "wait") == 0) return Wait(n, rest);
    if (strcmp(command, "resume") == 0) return Resume(n, rest);
    return Stop(n, rest);
}
