// The AI programs monolith can start: the table, their command lines, what their output says, their prompt
// files. Everything that differs between the programs is in this file (and, for claude, in launcher.c and
// classifier.c, whose command lines are unchanged); the formats were checked against opencode 2.5.0 and
// codex 0.177.3. Linux only, like the launcher: left out of the view-only build (nob.c).
// Reference: docs/ai-programs.md (design, setup), docs/code/aiprogram.md
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "aiprogram.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// #region The table

const AiProgram AI_PROGRAMS[] = {
    { .name = "claude", .title = "Claude Code", .command = "claude", .home = ".local/bin/claude",
      .pathEnv = "MONOLITH_CLAUDE", .tierModels = { "haiku", "sonnet", "opus" }, .runner = false },
    { .name = "opencode", .title = "OpenCode", .command = "opencode", .alt = "opencode2", .home = ".opencode/bin/opencode",
      .pathEnv = "MONOLITH_AI_PROGRAM", .runner = true, .sessionEnv = "OPENCODE_SESSION_ID" },
    { .name = "codex", .title = "Codex", .command = "codex", .home = ".local/bin/codex",
      .pathEnv = "MONOLITH_AI_PROGRAM", .startsReported = true, .runner = true, .sessionEnv = "CODEX_THREAD_ID" },
};
const int AI_PROGRAM_COUNT = (int)(sizeof(AI_PROGRAMS) / sizeof(AI_PROGRAMS[0]));

const AiProgram *AiByName(const char *name)
{
    for (int i = 0; i < AI_PROGRAM_COUNT; i++)
        if (name && strcmp(AI_PROGRAMS[i].name, name) == 0) return &AI_PROGRAMS[i];
    return NULL;
}

const AiProgram *AiCurrent(void)
{
    const char *name = getenv("MONOLITH_AI");
    return AiByName(name && *name ? name : "claude");
}

// printf into a heap string (NULL: out of memory)
static char *AiText(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *AiText(const char *fmt, ...)
{
    va_list arg_ptr;
    char *text = NULL;
    va_start(arg_ptr, fmt);
    int n = vasprintf(&text, fmt, arg_ptr);
    va_end(arg_ptr);
    return n < 0 ? NULL : text;
}

static bool AiIsProgram(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

// The last program that passed the --version check: repeated AiFind calls don't run it again
static char *aiRunsPath;
static struct timespec aiRunsTime;
static off_t aiRunsSize;

// Does the program file actually run? A broken npm shim may be executable text without a shebang, so check
// the header, then run `<path> --version` (stdin, stdout and stderr on /dev/null) for at most 5 seconds.
static bool AiRuns(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return false;
    if (aiRunsPath && strcmp(aiRunsPath, path) == 0 && aiRunsTime.tv_sec == st.st_mtim.tv_sec &&
        aiRunsTime.tv_nsec == st.st_mtim.tv_nsec && aiRunsSize == st.st_size) return true;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char head[4];
    ssize_t n = 0;
    while (n < (ssize_t)sizeof head) {
        ssize_t got = read(fd, head + n, sizeof head - (size_t)n);
        if (got > 0) n += got;
        else if (got < 0 && errno == EINTR) continue;
        else break;
    }
    close(fd);
    bool elf = n >= 4 && memcmp(head, "\x7f" "ELF", 4) == 0;
    bool script = n >= 2 && head[0] == '#' && head[1] == '!';
    if (!elf && !script) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul < 0 || dup2(nul, STDIN_FILENO) < 0 || dup2(nul, STDOUT_FILENO) < 0 || dup2(nul, STDERR_FILENO) < 0)
            _exit(127);
        if (nul > 2) close(nul);
        char *const args[] = { (char *)path, "--version", NULL };
        execv(path, args);
        _exit(127);
    }
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int status = 0;
    bool runs = false;
    for (;;) {
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) { runs = WIFEXITED(status) && WEXITSTATUS(status) == 0; break; }
        if (done < 0 && errno != EINTR) break;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long ms = (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
        if (ms >= 5000) {
            kill(pid, SIGKILL);
            while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
            break;
        }
        nanosleep(&(struct timespec){ 0, 10 * 1000 * 1000 }, NULL);
    }
    if (runs) {
        char *copy = strdup(path);
        if (copy) {
            free(aiRunsPath);
            aiRunsPath = copy;
            aiRunsTime = st.st_mtim;
            aiRunsSize = st.st_size;
        }
    }
    return runs;
}

// name as an absolute path: itself when it holds a '/', else the first match in PATH. Heap string or NULL.
// With mustRun a candidate that exists but doesn't run is skipped, and the walk goes on.
static char *AiInPathRun(const char *name, bool mustRun)
{
    char *cwd = getcwd(NULL, 0), *found = NULL;
    if (strchr(name, '/')) {
        char *path = name[0] == '/' ? strdup(name) : AiText("%s/%s", cwd ? cwd : ".", name);
        free(cwd);
        if (path && AiIsProgram(path) && (!mustRun || AiRuns(path))) return path;
        free(path);
        return NULL;
    }
    const char *dirs = getenv("PATH");
    if (!dirs || !*dirs) dirs = "/usr/local/bin:/usr/bin:/bin";
    for (const char *d = dirs; !found; ) {
        size_t n = strcspn(d, ":");
        char *path = n && d[0] == '/' ? AiText("%.*s/%s", (int)n, d, name)
                                      : AiText("%s/%.*s/%s", cwd ? cwd : ".", n ? (int)n : 1, n ? d : ".", name);
        if (path && AiIsProgram(path) && (!mustRun || AiRuns(path))) found = path;
        else free(path);
        if (!d[n]) break;
        d += n + 1;
    }
    free(cwd);
    return found;
}

static char *AiInPath(const char *name)
{
    return AiInPathRun(name, false);
}

char *AiFind(const AiProgram *p)
{
    const char *other = getenv(p->pathEnv), *home = getenv("HOME");
    if (other && *other) return AiInPath(other);
    char *path = AiInPathRun(p->command, true);
    if (!path && p->alt) path = AiInPathRun(p->alt, true);
    if (path || !p->home || !home) return path;
    path = AiText("%s/%s", home, p->home);
    if (path && AiIsProgram(path) && AiRuns(path)) return path;
    free(path);
    return NULL;
}

char *AiNotFound(const AiProgram *p)
{
    const char *other = getenv(p->pathEnv);
    if (other && *other)
        return AiText("%s: %s names '%s', which is not an executable file", p->title, p->pathEnv, other);
    char *names = p->alt ? AiText("`%s` and `%s`", p->command, p->alt) : AiText("`%s`", p->command);
    if (!names) return NULL;
    char *tried = p->home ? AiText("%s in PATH, and ~/%s", names, p->home) : AiText("%s in PATH", names);
    free(names);
    if (!tried) return NULL;
    char *text = AiText("%s not found: tried %s (a file that doesn't run `--version` doesn't count). Install it, or set %s to its file",
                        p->title, tried, p->pathEnv);
    free(tried);
    return text;
}

// #endregion

// #region Argument lists

void AiArg(AiArgs *a, const char *text)
{
    if (a->count + 2 > a->capacity) {
        size_t capacity = a->capacity ? a->capacity * 2 : 32;
        char **items = realloc(a->items, capacity * sizeof(*items));
        if (!items) { a->failed = true; return; }
        a->items = items;
        a->capacity = capacity;
    }
    char *copy = strdup(text);
    if (!copy) { a->failed = true; return; }
    a->items[a->count++] = copy;
    a->items[a->count] = NULL;
}

void AiArgsFree(AiArgs *a)
{
    for (size_t i = 0; i < a->count; i++) free(a->items[i]);
    free(a->items);
    memset(a, 0, sizeof(*a));
}

// Several arguments, up to a NULL
static void AiArgList(AiArgs *a, const char *const *list)
{
    for (; *list; list++) AiArg(a, *list);
}
#define AI_ARGS(a, ...) AiArgList((a), (const char *const[]){ __VA_ARGS__, NULL })

static bool AiIs(const AiProgram *p, const char *name) { return strcmp(p->name, name) == 0; }

// What every Codex run of monolith's turns off: a terminal for commands (text typed into an open shell
// doesn't pass the guard's hook), and the account's connected apps and plugins (a request's text must not
// reach them)
static void CodexLimits(AiArgs *a)
{
    AI_ARGS(a, "--disable", "unified_exec_tty", "--disable", "apps", "--disable", "plugins");
}

// Without a person: nothing asks, no workers of its own (agents.enabled: the current models get their tools
// for that whatever the two features say), no web search, only the repo's skills
static void CodexUnattended(AiArgs *a)
{
    CodexLimits(a);
    AI_ARGS(a, "-c", "approval_policy=\"never\"", "--disable", "multi_agent", "--disable", "multi_agent_v2",
            "-c", "agents.enabled=false", "--disable", "goals", "-c", "web_search=\"disabled\"", "-c", "skills.bundled.enabled=false");
}

static void RequestArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model, const char *session, bool readOnly)
{
    bool named = model && *model;
    AiArg(a, path);
    if (AiIs(p, "opencode")) {
        // --standalone: a server of its own, with this environment and in this process group (the shared
        // background service has neither). The agent `request` is in .opencode/opencode.json.
        AI_ARGS(a, "run", "--standalone", "--format", "json", "--auto", "--agent", readOnly ? "readonly" : "request");
        if (named) AI_ARGS(a, "--model", model);
        if (session) AI_ARGS(a, "--session", session);
    } else if (AiIs(p, "codex")) {
        // No sandbox of Codex's: inside it there is no GPU (--shot) and no `gio trash`
        // (docs/ai-programs.md); the guard is the hook in .codex/hooks.json. A reader gets the sandbox: it
        // writes nothing, and the hook runs all the same
        AI_ARGS(a, "exec", "--json", "-s", readOnly ? "read-only" : "danger-full-access");
        CodexUnattended(a);
        if (named) AI_ARGS(a, "-m", model);
        if (session) AI_ARGS(a, "resume", session);
        AiArg(a, "-");
    } else a->failed = true;
}

void AiRequestArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model, const char *session)
{
    RequestArgs(p, a, path, model, session, false);
}

void AiReadOnlyArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model, const char *session)
{
    RequestArgs(p, a, path, model, session, true);
}

void AiInteractiveArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model, const char *prompt)
{
    bool named = model && *model;
    AiArg(a, path);
    if (AiIs(p, "opencode")) {
        // (the full-screen interface has no --model; `mini` is the same session in the terminal's own text)
        AI_ARGS(a, "mini", "--standalone");
        if (named) AI_ARGS(a, "--model", model);
        AI_ARGS(a, "--prompt", prompt);
    } else if (AiIs(p, "codex")) {
        // Codex's own sandbox and approval prompts stay on: nothing checks here that the developer trusts the
        // guard's hook, and Codex's "Hooks need review" screen can be skipped with Esc, after which commands run
        // without the hook
        AI_ARGS(a, "--no-daemon", "-s", "workspace-write", "-a", "on-request");
        CodexLimits(a);
        if (named) AI_ARGS(a, "-m", model);
        AiArg(a, prompt);
    } else a->failed = true;
}

void AiClassifyArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model,
                    const char *instructions, const char *schema)
{
    bool named = model && *model;
    AiArg(a, path);
    if (AiIs(p, "opencode")) {
        // (the agent `classify` in .opencode/opencode.json: no tools, the classifier's prompt; without a title
        // OpenCode asks the model for one, a second call)
        AI_ARGS(a, "run", "--standalone", "--format", "json", "--agent", "classify", "--title", "classify");
        if (named) AI_ARGS(a, "--model", model);
    } else if (AiIs(p, "codex")) {
        char *file = AiText("model_instructions_file=\"%s\"", instructions);
        AI_ARGS(a, "exec", "--json", "--ephemeral", "--skip-git-repo-check", "-s", "read-only");
        CodexUnattended(a);
        // (no root markers: the folder it runs in, a bundle's, is inside the repo, and Codex would go up to the
        // repo's root for AGENTS.md and the skills)
        AI_ARGS(a, "--disable", "shell_tool", "-c", "project_root_markers=[]", "-c", file ? file : "", "--output-schema", schema);
        if (!file) a->failed = true;
        free(file);
        if (named) AI_ARGS(a, "-m", model);
        AiArg(a, "-");
    } else a->failed = true;
}

// #endregion

// #region Codex's MCP servers

// What a program prints on stdout, as a heap string (NULL: it can't be started). It gets 10 seconds.
static char *AiOutput(char *const *args)
{
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return NULL;
    pid_t pid = fork();
    if (pid == 0) {
        int null = open("/dev/null", O_RDWR);
        dup2(null, STDIN_FILENO);
        dup2(fds[1], STDOUT_FILENO);
        dup2(null, STDERR_FILENO);
        execv(args[0], args);
        _exit(127);
    }
    close(fds[1]);
    char *text = NULL;
    size_t length = 0;
    time_t end = time(NULL) + 10;
    bool more = pid > 0;
    while (more && time(NULL) < end) {
        struct pollfd in = { .fd = fds[0], .events = POLLIN };
        if (poll(&in, 1, 500) <= 0) continue;
        char *grown = realloc(text, length + 4097);
        if (!grown) break;
        text = grown;
        ssize_t n = read(fds[0], text + length, 4096);
        if (n > 0) length += (size_t)n;
        else more = false;
        text[length] = 0;
    }
    close(fds[0]);
    if (more && pid > 0) kill(pid, SIGKILL);
    while (pid > 0 && waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    return text;
}

void AiServersOff(const AiProgram *p, AiArgs *a, const char *path)
{
    if (!AiIs(p, "codex") || a->failed || !a->count) return;
    // (the plain listing, not --json: it has asterisks where a server's keys are)
    char *const list[] = { (char *)path, "mcp", "list", NULL };
    char *text = AiOutput(list);
    // An empty table as a whole ("mcp_servers={}") is merged into the configuration and changes nothing: each
    // server has to be named. The options go to the front, where they count for `exec` and `resume` alike.
    AiArgs all = { 0 };
    AiArg(&all, a->items[0]);
    bool table = false;
    for (char *line = text, *next; line && *line; line = next) {
        next = line + strcspn(line, "\n");
        if (*next) *next++ = 0;
        size_t n = strspn(line, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
        if (!*line) table = false;
        else if (strncmp(line, "Name ", 5) == 0) table = true;
        else if (table && n && line[n] == ' ') {
            char *off = AiText("mcp_servers.%.*s.enabled=false", (int)n, line);
            if (off) AI_ARGS(&all, "-c", off);
            else all.failed = true;
            free(off);
        }
    }
    free(text);
    for (size_t i = 1; i < a->count; i++) AiArg(&all, a->items[i]);
    AiArgsFree(a);
    *a = all;
}

// #endregion

// #region A small JSON reader

static const char *AiSpace(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

// Behind the string that starts at p (a '"'), or NULL when it doesn't end
static const char *AiSkipString(const char *p)
{
    for (p++; *p && *p != '"'; p++) if (*p == '\\' && p[1]) p++;
    return *p ? p + 1 : NULL;
}

// Behind the value at p, or NULL when the text ends inside it
static const char *AiSkipValue(const char *p)
{
    p = AiSpace(p);
    if (*p == '"') return AiSkipString(p);
    if (*p != '{' && *p != '[') return p + strcspn(p, ",]} \t\r\n");
    for (int depth = 0; *p; ) {
        if (*p == '"') {
            if (!(p = AiSkipString(p))) return NULL;
            continue;
        }
        if (*p == '{' || *p == '[') depth++;
        if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
        p++;
    }
    return NULL;
}

const char *AiJsonMember(const char *object, const char *key)
{
    if (!object) return NULL;
    const char *p = AiSpace(object);
    if (*p != '{') return NULL;
    size_t n = strlen(key);
    for (p = AiSpace(p + 1); *p == '"'; p = AiSpace(p + 1)) {
        const char *name = p + 1, *end = AiSkipString(p);
        if (!end) return NULL;
        p = AiSpace(end);
        if (*p != ':') return NULL;
        const char *value = AiSpace(p + 1);
        if ((size_t)(end - 1 - name) == n && strncmp(name, key, n) == 0) return value;
        if (!(p = AiSkipValue(value))) return NULL;
        p = AiSpace(p);
        if (*p != ',') return NULL;
    }
    return NULL;
}

const char *AiJsonElement(const char **cursor)
{
    if (!*cursor) return NULL;
    const char *p = AiSpace(*cursor);
    *cursor = NULL;
    if (*p != '[' && *p != ',') return NULL;
    p = AiSpace(p + 1);
    if (!*p || *p == ']') return NULL;
    const char *end = AiSkipValue(p);
    if (end) *cursor = AiSpace(end);
    return p;
}

// Four hex digits at p, or -1
static long AiHex4(const char *p)
{
    long v = 0;
    for (int i = 0; i < 4; i++) {
        if (!isxdigit((unsigned char)p[i])) return -1;
        int c = tolower((unsigned char)p[i]);
        v = v * 16 + (isdigit(c) ? c - '0' : c - 'a' + 10);
    }
    return v;
}

char *AiJsonString(const char *value)
{
    if (!value || *(value = AiSpace(value)) != '"') return NULL;
    const char *end = AiSkipString(value);
    char *out = end ? malloc((size_t)(end - value)) : NULL, *w = out;
    if (!out) return NULL;
    for (const char *p = value + 1; p < end - 1; p++) {
        if (*p != '\\') { *w++ = *p; continue; }
        char e = *++p;
        if (e == 'n') *w++ = '\n';
        else if (e == 't') *w++ = '\t';
        else if (e == 'r') *w++ = '\r';
        else if (e == 'b') *w++ = '\b';
        else if (e == 'f') *w++ = '\f';
        else if (e == 'u') {
            // (the text is never longer than its escape: 6 bytes for at most 3, 12 for 4)
            long c = AiHex4(p + 1);
            if (c < 0) { free(out); return NULL; }
            p += 4;
            long low = c >= 0xD800 && c < 0xDC00 && p[1] == '\\' && p[2] == 'u' ? AiHex4(p + 3) : -1;
            if (low >= 0xDC00 && low < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00); p += 6; }
            if (c == 0) c = ' ';
            if (c < 0x80) *w++ = (char)c;
            else if (c < 0x800) { *w++ = (char)(0xC0 | (c >> 6)); *w++ = (char)(0x80 | (c & 0x3F)); }
            else if (c < 0x10000) { *w++ = (char)(0xE0 | (c >> 12)); *w++ = (char)(0x80 | ((c >> 6) & 0x3F)); *w++ = (char)(0x80 | (c & 0x3F)); }
            else { *w++ = (char)(0xF0 | (c >> 18)); *w++ = (char)(0x80 | ((c >> 12) & 0x3F)); *w++ = (char)(0x80 | ((c >> 6) & 0x3F)); *w++ = (char)(0x80 | (c & 0x3F)); }
        } else *w++ = e;
    }
    *w = 0;
    return out;
}

bool AiJsonIs(const char *value, const char *text)
{
    char *s = AiJsonString(value);
    bool same = s && strcmp(s, text) == 0;
    free(s);
    return same;
}

// #endregion

// #region Reading a run's output

static void AiSet(char **slot, char *text)
{
    if (!text) return;
    free(*slot);
    *slot = text;
}

// Does the text hold one of these words, in any case?
static bool AiHasWord(const char *text, const char *const *words)
{
    for (; *words; words++) if (strcasestr(text, *words)) return true;
    return false;
}

// What kind of problem a message is: the program's own word for it (OpenCode's error types) or its text
static AiErrorKind AiKind(const char *message, const char *type)
{
    static const char *const LOGIN[] = { "401 ", "403 ", "unauthorized", "api key", "not logged in", "log in", "login", NULL };
    static const char *const LIMIT[] = { "402 ", "429 ", "usage limit", "rate limit", "quota", "insufficient credit", "insufficient balance", NULL };
    static const char *const CONNECTION[] = { "connection failed", "unable to connect", "error sending request", "econnrefused",
        "econnreset", "enotfound", "enetunreach", "stream disconnected", "waiting for network", "connection refused", NULL };
    static const char *const MODEL[] = { "model unavailable", "no model is available", "model_not_found", "unknown model",
        "model is not supported", NULL };
    if (AiJsonIs(type, "provider.auth")) return AI_ERROR_LOGIN;
    if (AiJsonIs(type, "provider.quota")) return AI_ERROR_LIMIT;
    if (AiJsonIs(type, "provider.transport")) return AI_ERROR_CONNECTION;
    if (AiJsonIs(type, "provider.no-route")) return AI_ERROR_MODEL;
    if (AiHasWord(message, LIMIT)) return AI_ERROR_LIMIT;
    if (AiHasWord(message, LOGIN)) return AI_ERROR_LOGIN;
    if (AiHasWord(message, CONNECTION)) return AI_ERROR_CONNECTION;
    bool missing = strcasestr(message, "does not exist") || strcasestr(message, "not found");
    if (AiHasWord(message, MODEL) || (missing && strcasestr(message, "model"))) return AI_ERROR_MODEL;
    return AI_ERROR_OTHER;
}

// A message as a server wrote it can be a JSON object: the text in it (message is freed then)
static char *AiPlain(char *message)
{
    if (!message || *message != '{') return message;
    char *inner = AiJsonString(AiJsonMember(AiJsonMember(message, "error"), "message"));
    if (!inner) inner = AiJsonString(AiJsonMember(message, "message"));
    if (!inner) return message;
    free(message);
    return inner;
}

// The error that ended the run
static void AiSetError(AiReport *r, char *message, const char *type)
{
    if (!message) return;
    r->errorKind = AiKind(message, type);   // (of the whole message: another member of it may name the error)
    AiSet(&r->error, AiPlain(message));
}

// A problem the program tries to get over by itself
static void AiSetNotice(AiReport *r, char *message, const char *type)
{
    if (!message) return;
    r->noticeKind = AiKind(message, type);
    AiSet(&r->notice, message);
}

// The next word of a shell command line, its quotes removed ('…', "…" with \ before $ ` " \, and \x outside
// quotes), as a heap string; *line moves behind it and the blanks after it. NULL: there is none.
static char *AiWord(const char **line)
{
    const char *p = *line + strspn(*line, " ");
    char *word = *p ? malloc(strlen(p) + 1) : NULL, *w = word;
    if (!word) return NULL;
    while (*p && *p != ' ') {
        if (*p == '\'') {
            for (p++; *p && *p != '\''; p++) *w++ = *p;
            if (*p) p++;
        } else if (*p == '"') {
            for (p++; *p && *p != '"'; p++) {
                if (*p == '\\' && p[1] && strchr("$`\"\\", p[1])) p++;
                *w++ = *p;
            }
            if (*p) p++;
        } else {
            if (*p == '\\' && p[1]) p++;
            *w++ = *p++;
        }
    }
    *w = 0;
    *line = p + strspn(p, " ");
    return word;
}

static char *AiLastWord(const char *line)
{
    char *last = NULL;
    for (char *word; (word = AiWord(&line)); last = word) free(last);
    return last;
}

// Adds a changed file (a heap string, or NULL) to what this line reports
static void AiAddChange(AiReport *r, char *path, bool deleted, bool done)
{
    AiChange *changes = path ? realloc(r->changes, (r->changeCount + 1) * sizeof(*changes)) : NULL;
    if (!changes) { free(path); return; }
    r->changes = changes;
    r->changes[r->changeCount++] = (AiChange){ .path = path, .deleted = deleted, .done = done };
}

static void AiClearChanges(AiReport *r)
{
    for (size_t i = 0; i < r->changeCount; i++) free(r->changes[i].path);
    free(r->changes);
    r->changes = NULL;
    r->changeCount = 0;
}

// Codex shows the command it starts: bash -lc "<root>/build/run-sh.o -c '<command>'". Two forms of it may be in
// the guard's proof: the command inside, or the whole, when the model had put the guard there itself (the
// guard leaves such a command as it is). Without the guard around it there is only the line as it is.
static void CodexCommand(AiReport *r, char *shown)
{
    char *whole = shown ? AiLastWord(shown) : NULL;
    free(shown);
    const char *rest = whole ? whole : "", *GUARD = "/build/run-sh.o";
    char *guard = AiWord(&rest), *option = AiWord(&rest), *command = AiWord(&rest);
    size_t n = guard ? strlen(guard) : 0, g = strlen(GUARD);
    if (command && !*rest && n > g && strcmp(guard + n - g, GUARD) == 0 && strcmp(option, "-c") == 0) {
        r->command = command;
        r->commandWhole = whole;
    } else {
        free(command);
        r->command = whole;
    }
    free(guard);
    free(option);
}

static void ReadCodex(AiReport *r, const char *line)
{
    const char *type = AiJsonMember(line, "type"), *item = AiJsonMember(line, "item");
    const char *kind = AiJsonMember(item, "type");
    if (AiJsonIs(type, "thread.started")) AiSet(&r->session, AiJsonString(AiJsonMember(line, "thread_id")));
    else if (AiJsonIs(type, "turn.failed"))
        AiSetError(r, AiJsonString(AiJsonMember(AiJsonMember(line, "error"), "message")), NULL);
    else if (AiJsonIs(type, "item.started") && AiJsonIs(kind, "command_execution"))
        CodexCommand(r, AiJsonString(AiJsonMember(item, "command")));
    else if (AiJsonIs(type, "item.completed") && AiJsonIs(kind, "command_execution")) r->commandEnded = true;
    else if (AiJsonIs(type, "error")) AiSetNotice(r, AiJsonString(AiJsonMember(line, "message")), NULL);
    else if (AiJsonIs(kind, "mcp_tool_call")) {
        char *server = AiJsonString(AiJsonMember(item, "server")), *tool = AiJsonString(AiJsonMember(item, "tool"));
        r->server = AiText("%s/%s", server ? server : "?", tool ? tool : "?");
        free(server);
        free(tool);
    }
    else if (AiJsonIs(type, "item.completed") && AiJsonIs(kind, "agent_message"))
        AiSet(&r->reply, AiJsonString(AiJsonMember(item, "text")));
    else if (AiJsonIs(kind, "file_change")) {
        bool done = AiJsonIs(type, "item.completed");
        if (done && !AiJsonIs(AiJsonMember(item, "status"), "completed")) return;
        const char *list = AiJsonMember(item, "changes");
        for (const char *e; (e = AiJsonElement(&list)); )
            AiAddChange(r, AiJsonString(AiJsonMember(e, "path")), AiJsonIs(AiJsonMember(e, "kind"), "delete"), done);
    }
}

static void ReadOpencode(AiReport *r, const char *line)
{
    const char *type = AiJsonMember(line, "type"), *part = AiJsonMember(line, "part");
    if (!r->session) r->session = AiJsonString(AiJsonMember(line, "sessionID"));
    if (AiJsonIs(type, "text")) AiSet(&r->reply, AiJsonString(AiJsonMember(part, "text")));
    else if (AiJsonIs(type, "error")) {
        const char *error = AiJsonMember(line, "error");
        AiSetError(r, AiJsonString(AiJsonMember(error, "message")), AiJsonMember(error, "type"));
    } else if (AiJsonIs(type, "retry")) {
        const char *error = AiJsonMember(line, "error");
        AiSetNotice(r, AiJsonString(AiJsonMember(error, "message")), AiJsonMember(error, "type"));
    } else if (AiJsonIs(type, "tool_use")) {
        // (status "error": the guard, a permission or a wrong argument stopped the call before it ran)
        const char *state = AiJsonMember(part, "state"), *input = AiJsonMember(state, "input"), *tool = AiJsonMember(part, "tool");
        bool shell = AiJsonIs(tool, "shell") || AiJsonIs(tool, "bash");
        if (!AiJsonIs(AiJsonMember(state, "status"), "completed")) {
            if (shell) r->commandFailed = AiJsonString(AiJsonMember(input, "command"));
            return;
        }
        if (shell) {
            r->command = AiJsonString(AiJsonMember(input, "command"));
            r->commandEnded = true;
        }
        else if (AiJsonIs(tool, "edit") || AiJsonIs(tool, "write")) AiAddChange(r, AiJsonString(AiJsonMember(input, "path")), false, false);
    }
}

// Forgets what the last line reported
static void AiClearLine(AiReport *r)
{
    free(r->command);
    free(r->commandWhole);
    free(r->commandFailed);
    free(r->server);
    free(r->notice);
    r->command = r->commandWhole = r->commandFailed = r->server = r->notice = NULL;
    r->commandEnded = false;
    r->noticeKind = AI_ERROR_NONE;
    AiClearChanges(r);
}

void AiReadLine(const AiProgram *p, AiReport *r, const char *line)
{
    AiClearLine(r);
    if (AiIs(p, "codex")) ReadCodex(r, line);
    else if (AiIs(p, "opencode")) ReadOpencode(r, line);
}

void AiReportFree(AiReport *r)
{
    free(r->session);
    free(r->reply);
    free(r->error);
    AiClearLine(r);
    memset(r, 0, sizeof(*r));
}

// #endregion

// #region Prompt files

// path when the file is there, else NULL (path is freed)
static char *AiIfFile(char *path)
{
    struct stat st;
    if (path && stat(path, &st) == 0 && S_ISREG(st.st_mode)) return path;
    free(path);
    return NULL;
}

char *AiPromptFile(const AiProgram *p, const char *root)
{
    return AiIfFile(AiText("%s/prompts/%s/MODEL.md", root, p->name));
}

char *AiFamilyFile(const AiProgram *p, const char *root, const char *model)
{
    if (!model || !*model) return NULL;
    const char *slash = strrchr(model, '/'), *name = slash ? slash + 1 : model;
    char *folder = AiText("%s/prompts/%s", root, p->name), *best = NULL;
    DIR *dir = folder ? opendir(folder) : NULL;
    size_t bestLength = 0;
    for (struct dirent *e; dir && (e = readdir(dir)); ) {
        size_t n = strlen(e->d_name);
        if (n <= 3 || strcmp(e->d_name + n - 3, ".md") != 0) continue;
        if (strcmp(e->d_name, "MODEL.md") == 0 || strcmp(e->d_name, "classifier.md") == 0) continue;
        if (n - 3 <= bestLength || strncasecmp(name, e->d_name, n - 3) != 0) continue;
        bestLength = n - 3;
        AiSet(&best, AiText("%s/%s", folder, e->d_name));
    }
    if (dir) closedir(dir);
    free(folder);
    return best;
}

char *AiClassifierFile(const AiProgram *p, const char *root)
{
    char *own = AiIfFile(AiText("%s/prompts/%s/classifier.md", root, p->name));
    return own ? own : AiText("%s/tools/classifier-prompt.md", root);
}

// #endregion
