// tools/test-coordinator.c -> build/tools/test-coordinator: end-to-end test of the request queue and the
// coordinator launch, with no Claude session and no window (stub terminal, stub coordinator, a scratch
// requests folder; monolith only with --shot, --new-map and --submit). Ends "test-coordinator: OK" or FAILED.
// Reference: docs/code/test-coordinator.md

#define TOOL_SHARED "src/shotcheck.h",
#include "tool.h"
#include "../src/shotcheck.h"

#include <dirent.h>
#include <signal.h>
#include <sys/file.h>

// #region The scratch folder and small helpers

static const char *gGame;     // build/linux/monolith (absolute)
static const char *gT;        // the scratch folder build/coordinator-test/<stamp> (absolute)
static const char *gR;        // <scratch>/requests (MONOLITH_REQUESTS_DIR)
static const char *gLog;      // <scratch>/requests/.coordinator/log, the queue log
static bool gFail = false;    // set by Bad: the test's result
static int gN = 0;            // the number of submits so far (names submit-<n>.out)

// "  ok: <text>".
NOB_PRINTF_FORMAT(1, 2) static void Ok(const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    fputs("  ok: ", stdout);
    vprintf(fmt, arg_ptr);
    fputc('\n', stdout);
    va_end(arg_ptr);
    fflush(stdout);
}

// "  FAIL: <text>", and the test fails.
NOB_PRINTF_FORMAT(1, 2) static void Bad(const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    fputs("  FAIL: ", stdout);
    vprintf(fmt, arg_ptr);
    fputc('\n', stdout);
    va_end(arg_ptr);
    fflush(stdout);
    gFail = true;
}

// A plain line of output (the script's echo).
NOB_PRINTF_FORMAT(1, 2) static void Echo(const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    vprintf(fmt, arg_ptr);
    fputc('\n', stdout);
    va_end(arg_ptr);
    fflush(stdout);
}

// The whole file as a heap string ("" when it can't be read), silently.
static char *Slurp(const char *path)
{
    Nob_String_Builder sb = {0};
    FILE *f = fopen(path, "rb");
    if (f) {
        char buf[8192];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) nob_sb_append_buf(&sb, buf, n);
        if (fclose(f) != 0) ToolErr("%s: %s", path, strerror(errno));
    }
    nob_sb_append_null(&sb);
    return sb.items;
}

// Calls fn for each line of text (without its newline; a last line without one counts, as grep reads it),
// until fn returns false.
static void EachLine(const char *text, bool (*fn)(const char *line, size_t len, void *ctx), void *ctx)
{
    for (const char *p = text; *p;) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (!fn(p, len, ctx)) return;
        if (!end) return;
        p = end + 1;
    }
}

// The context of the line searches below: what to look for and the line found (heap string or NULL).
typedef struct {
    const char *needle;
    bool (*match)(const char *line, size_t len, const char *needle);
    char *found;
    bool last;  // keep the last match (`grep ... | tail -n1`) instead of the first (`grep -m1`)
} Search;

// EachLine callback of FindLine.
static bool SearchLine(const char *line, size_t len, void *ctx)
{
    Search *s = ctx;
    if (!s->match(line, len, s->needle)) return true;
    free(s->found);
    s->found = strndup(line, len);
    return s->last;
}

// The first (or last) line of the file for which match() is true, as a heap string; NULL when none.
static char *FindLine(const char *path, bool (*match)(const char *, size_t, const char *), const char *needle,
                      bool last)
{
    char *text = Slurp(path);
    Search s = {needle, match, NULL, last};
    EachLine(text, SearchLine, &s);
    free(text);
    return s.found;
}

// match(): the line contains the needle (`grep -q 'text'` for a pattern without special characters).
static bool Contains(const char *line, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= len; i++) {
        if (memcmp(line + i, needle, n) == 0) return true;
    }
    return false;
}

// match(): the line starts with the needle (`grep '^text'`).
static bool StartsWith(const char *line, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    return len >= n && memcmp(line, needle, n) == 0;
}

// match(): the line is exactly the needle (`grep -x`).
static bool Exactly(const char *line, size_t len, const char *needle)
{
    return strlen(needle) == len && memcmp(line, needle, len) == 0;
}

// `grep -q`: whether some line of the file matches.
static bool FileHas(const char *path, bool (*match)(const char *, size_t, const char *), const char *needle)
{
    char *line = FindLine(path, match, needle, false);
    bool found = line != NULL;
    free(line);
    return found;
}

// How many lines of the file contain the text (`grep -c`).
static int CountIn(const char *path, const char *text)
{
    char *all = Slurp(path);
    int n = 0;
    for (char *line = all; *line;) {
        size_t len = strcspn(line, "\n");
        n += Contains(line, len, text);
        line += len + (line[len] == '\n');
    }
    free(all);
    return n;
}

// `head -n1 file`, without the newline; heap string ("" for a missing file).
static char *Head1(const char *path)
{
    char *text = Slurp(path);
    text[strcspn(text, "\n")] = '\0';
    return text;
}

// Opened: how many "windows" the stub terminal opened (`wc -l < opened.txt`: its newlines), 0 without the file.
static int Opened(void)
{
    char *text = Slurp(nob_temp_sprintf("%s/opened.txt", gT));
    int n = 0;
    for (char *p = text; *p; p++) n += *p == '\n';
    free(text);
    return n;
}

// StateOf <id>: the first word of the bundle's state file, or "none". Heap string.
static char *StateOf(const char *id)
{
    char *text = Slurp(nob_temp_sprintf("%s/%s/state", gR, id));
    char *p = text + strspn(text, " \t");
    size_t n = strcspn(p, " \t\n");
    char *word = n ? strndup(p, n) : strdup("none");
    free(text);
    return word;
}

// Whether the bundle's state is the given one.
static bool StateIs(const char *id, const char *state)
{
    char *s = StateOf(id);
    bool is = strcmp(s, state) == 0;
    free(s);
    return is;
}

// The second space-separated field of the last line of opened.txt (`tail -n1 | cut -d' ' -f2`): the process
// group of the newest stub terminal, i.e. of its coordinator. Heap string ("" when there is none).
static char *LastGroup(void)
{
    char *text = Slurp(nob_temp_sprintf("%s/opened.txt", gT));
    size_t len = strlen(text);
    while (len > 0 && text[len - 1] == '\n') len--;  // tail -n1: the last line, before its newline
    text[len] = '\0';
    char *line = strrchr(text, '\n');
    line = line ? line + 1 : text;
    char *space = strchr(line, ' ');
    char *field = strdup(space ? nob_temp_sprintf("%.*s", (int)strcspn(space + 1, " "), space + 1) : "");
    free(text);
    return field;
}

// `kill -TERM -- -<group>`: true when the signal was sent.
static bool KillGroup(const char *group)
{
    char *end;
    long pg = strtol(group, &end, 10);
    if (!*group || *end || pg <= 0) return false;
    return kill(-(pid_t)pg, SIGTERM) == 0;
}

// Sleeps the given seconds.
static void Sleep(double s)
{
    struct timespec ts = {(time_t)s, (long)((s - (double)(time_t)s) * 1e9)};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

// #endregion

// #region Submits and waiting

// Submit <package> <text> [extra monolith flags...]: monolith with --shot (hidden window), the package and the
// text as a submitted request, its output in submit-<n>.out. Prints "  submit <n> (<package name>): <id>
// (<the editor's first submit: line, cut to 160 bytes>)". Returns the new bundle's id (heap string), or NULL
// when the editor reported none (then the test fails).
static char *Submit(const char *map, const char *text, const char **extra, size_t extraCount)
{
    gN++;
    const char *outPath = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gGame, "--shot", nob_temp_sprintf("%s/shot.png", gT), "--shot-size", "320", "180", "--map",
                   map);
    nob_da_append_many(&cmd, extra, extraCount);
    nob_cmd_append(&cmd, "--submit", text);
    ToolRun(&cmd, (ToolIo){.out = outPath, .errToOut = true});
    nob_cmd_free(cmd);

    // the id: from "submit: ok: request queued [n]...: <id> ..." or "submit: ok: request sent (...): <id> ..."
    char *out = Slurp(outPath);
    char *id = NULL;
    for (int pass = 0; pass < 2 && !id; pass++) {
        for (char *line = out; *line && !id;) {
            char *nl = strchr(line, '\n');
            size_t len = nl ? (size_t)(nl - line) : strlen(line);
            char *l = strndup(line, len);
            const char *p = NULL;
            if (pass == 0 && strncmp(l, "submit: ok: request queued [", 28) == 0) {
                // [0-9]+ then ] then [^:]* then ": "
                const char *q = l + 28;
                const char *digits = q;
                while (*q >= '0' && *q <= '9') q++;
                if (q > digits && *q == ']') {
                    q = strchr(q, ':');
                    if (q && q[1] == ' ') p = q + 2;
                }
            } else if (pass == 1 && strncmp(l, "submit: ok: request classifying [", 33) == 0) {
                // a classified submit: "... classifying [n]: <id>" (the id ends the line)
                const char *q = strstr(l + 33, "]: ");
                if (q) {
                    id = strndup(q + 3, strcspn(q + 3, " "));
                    if (!*id) { free(id); id = NULL; }
                }
            } else if (pass == 1 && strncmp(l, "submit: ok: request sent (", 26) == 0) {
                // [^)]* then "): "
                const char *q = strchr(l + 26, ')');
                if (q && q[1] == ':' && q[2] == ' ') p = q + 3;
            }
            if (p) {
                // ([^ ]+) followed by a space
                size_t n = strcspn(p, " ");
                if (n > 0 && p[n] == ' ') id = strndup(p, n);
            }
            free(l);
            line = nl ? nl + 1 : line + len;
        }
    }

    // the first "submit:" line, cut to 160 bytes (cut -c1-160 counts bytes)
    char *first = FindLine(outPath, StartsWith, "submit:", false);
    if (first && strlen(first) > 160) first[160] = '\0';
    const char *slash = strrchr(map, '/');
    Echo("  submit %d (%s): %s (%s)", gN, slash ? slash + 1 : map, id ? id : "FAILED", first ? first : "");
    if (!id) Bad("submit %d failed (see %s)", gN, outPath);
    free(first);
    free(out);
    free((char *)outPath);
    return id;
}

// A condition WaitFor polls: called with up to 3 ids.
typedef bool (*Condition)(const char **ids, size_t count);

// AllFinal: every bundle is done, failed or cancelled.
static bool AllFinal(const char **ids, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        char *s = StateOf(ids[i] ? ids[i] : "");
        bool final = strcmp(s, "done") == 0 || strcmp(s, "failed") == 0 || strcmp(s, "cancelled") == 0;
        free(s);
        if (!final) return false;
    }
    return true;
}

// AllClaimed: every bundle is claimed.
static bool AllClaimed(const char **ids, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (!StateIs(ids[i] ? ids[i] : "", "claimed")) return false;
    }
    return true;
}

// LockFree: nobody holds the coordinator's lock (`flock -n lock true`: open it, creating it as flock(1)
// does, and try to take it without waiting; the lock goes with the descriptor).
static bool LockFree(const char **ids, size_t count)
{
    (void)ids;
    (void)count;
    int fd = open(nob_temp_sprintf("%s/.coordinator/lock", gR), O_RDONLY | O_CREAT | O_NOCTTY, 0666);
    if (fd < 0) return false;
    bool got = flock(fd, LOCK_EX | LOCK_NB) == 0;
    if (close(fd) != 0) ToolErr("lock: %s", strerror(errno));
    return got;
}

// WaitFor <seconds> <condition>: polls every 0.2 s; false when the condition still fails after the given
// whole seconds (the script's SECONDS arithmetic).
static bool WaitFor(int seconds, Condition cond, const char **ids, size_t count)
{
    time_t t0 = time(NULL);
    while (!cond(ids, count)) {
        if (time(NULL) - t0 >= seconds) return false;
        Sleep(0.2);
    }
    return true;
}

// #endregion

// #region Run intervals from the queue log

// match(): a queue-log line " claimed <id>" followed by a space or the line's end (`grep -E " claimed $id( |$)"`).
static bool ClaimedLine(const char *line, size_t len, const char *id)
{
    const char *needle = nob_temp_sprintf(" claimed %s", id);
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= len; i++) {
        if (memcmp(line + i, needle, n) == 0 && (i + n == len || line[i + n] == ' ')) return true;
    }
    return false;
}

// match(): a queue-log line ending in " done <id>", " failed <id>" or " cancelled <id>"
// (`grep -E " (done|failed|cancelled) $id$"`).
static bool EndLine(const char *line, size_t len, const char *id)
{
    const char *words[] = {" done ", " failed ", " cancelled "};
    for (size_t k = 0; k < NOB_ARRAY_LEN(words); k++) {
        const char *needle = nob_temp_sprintf("%s%s", words[k], id);
        size_t n = strlen(needle);
        if (len >= n && memcmp(line + len - n, needle, n) == 0) return true;
    }
    return false;
}

// Sec: the time of day of a log line ("YYYY-MM-DD HH:MM:SS.mmm ...") in seconds, formatted "%.3f" (the
// script's awk -F'[: ]' '{ printf "%.3f", $2 * 3600 + $3 * 60 + $4 }'). Heap string.
static char *Sec(const char *line)
{
    const char *p = strchr(line, ' ');
    double h = 0, m = 0, s = 0;
    if (p) {
        h = strtod(p + 1, NULL);
        const char *c1 = strchr(p + 1, ':');
        if (c1) {
            m = strtod(c1 + 1, NULL);
            const char *c2 = strchr(c1 + 1, ':');
            if (c2) s = strtod(c2 + 1, NULL);
        }
    }
    return strdup(nob_temp_sprintf("%.3f", h * 3600 + m * 60 + s));
}

// Interval <id>: "<claimed s> <end s>" from the queue log (the last claim and the last end of the id; seconds
// of the day, ms precision), or "? ?" when either is missing. Heap string.
static char *Interval(const char *id)
{
    char *c = FindLine(gLog, ClaimedLine, id, true);
    char *e = FindLine(gLog, EndLine, id, true);
    char *result;
    if (!c || !e) {
        result = strdup("? ?");
    } else {
        char *a = Sec(c), *b = Sec(e);
        result = strdup(nob_temp_sprintf("%s %s", a, b));
        free(a);
        free(b);
    }
    free(c);
    free(e);
    return result;
}

// Overlap <id> <id>: 0 when their run intervals overlap, 1 when they don't, 2 when one is unknown.
static int Overlap(const char *a, const char *b)
{
    char *ia = Interval(a ? a : ""), *ib = Interval(b ? b : "");
    int result;
    if (ia[0] == '?' || ib[0] == '?') {
        result = 2;
    } else {
        // the numbers as awk compared them: the formatted values read back
        char *end;
        double a0 = strtod(ia, &end), a1 = strtod(end, NULL);
        double b0 = strtod(ib, &end), b1 = strtod(end, NULL);
        result = (a0 < b1 && b0 < a1) ? 0 : 1;
    }
    free(ia);
    free(ib);
    return result;
}

// Show <ids...>: one line per bundle: id, state and run interval in columns.
static void Show(const char **ids, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        const char *id = ids[i] ? ids[i] : "";
        char *s = StateOf(id);
        char *in = Interval(id);
        Echo("    %-60s %-9s %s", id, s, in);
        free(s);
        free(in);
    }
}

// #endregion

// #region The map's history (docs/request-queue.md section 4a)

// `git -C <dir> <args...>` (NULL-terminated), stderr to /dev/null; its stdout with trailing newlines removed
// into *out (heap string; "" on failure) when out isn't NULL. Returns the exit status.
static int GitT(char **out, const char *dir, ...)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, "git", "-C", dir);
    va_list ap;
    va_start(ap, dir);
    for (const char *a = va_arg(ap, const char *); a; a = va_arg(ap, const char *)) nob_cmd_append(&cmd, a);
    va_end(ap);
    Nob_String_Builder sb = {0};
    int status = ToolCapture(&cmd, &sb, (ToolIo){.err = "/dev/null"});
    nob_cmd_free(cmd);
    while (sb.count > 0 && sb.items[sb.count - 1] == '\n') sb.count--;
    nob_sb_append_null(&sb);
    if (out) *out = status == 0 ? sb.items : (free(sb.items), strdup(""));
    else nob_sb_free(sb);
    return status;
}

// The value after `key` on the first line of <bundle>/<file> that starts with it (heap string; "" when none).
static char *BundleValue(const char *id, const char *file, const char *key)
{
    char *line = FindLine(nob_temp_sprintf("%s/%s/%s", gR, id, file), StartsWith, key, false);
    char *value = strdup(line ? line + strlen(key) : "");
    free(line);
    return value;
}

// The largest map.patch / code.patch seen (bytes), reported at the end.
static long gLargestPatch = 0;

// The size of a file, -1 when it doesn't exist; also keeps gLargestPatch.
static long PatchSize(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if ((long)st.st_size > gLargestPatch) gLargestPatch = (long)st.st_size;
    return (long)st.st_size;
}

// CheckHistory <id> <package> <state> <changed>: the finished bundle's commit and map.patch, as
// docs/request-queue.md sections 4a and 4b say. changed: one new commit in the package's linear history, with the
// message "<slug>: <line 1 of result.md>", "Request: <id>", "State: <state>"; map.patch reverts it (git apply -R
// --check on a clone at the commit) and replays it (git am on a clone at its parent gives the commit's tree).
// Not changed: no commit and map.patch = "no changes". A code.patch exactly when wantCode.
static void CheckHistory(const char *id, const char *pkg, const char *state, bool changed, bool wantCode)
{
    if (!id) return;
    const char *name = strrchr(pkg, '/') ? strrchr(pkg, '/') + 1 : pkg;
    char *base = BundleValue(id, "claim.txt", "base-map ");
    char *commit = BundleValue(id, "commit.txt", "commit ");
    const char *patch = nob_temp_sprintf("%s/%s/map.patch", gR, id);
    char *patchPath = strdup(patch);
    long size = PatchSize(patchPath);
    bool codePatch = PatchSize(nob_temp_sprintf("%s/%s/code.patch", gR, id)) >= 0;
    if (!*base) {
        Bad("%s: no base-map line in claim.txt", id);
    } else if (!changed) {
        char *text = Slurp(patchPath);
        if (strcmp(commit, "none") == 0 && strcmp(text, "no changes\n") == 0 && !codePatch) {
            Ok("%s (%s, %s): nothing changed: no commit, map.patch \"no changes\"", id, name, state);
        } else {
            Bad("%s: commit %s, map.patch %ld bytes, code.patch %s (want none, \"no changes\", none)", id, commit, size,
                codePatch ? "yes" : "no");
        }
        free(text);
    } else {
        char *full = NULL, *parent = NULL, *message = NULL, *slug = NULL;
        GitT(&full, pkg, "rev-parse", "--verify", "-q", nob_temp_sprintf("%s^{commit}", commit), NULL);
        GitT(&parent, pkg, "rev-parse", "-q", nob_temp_sprintf("%s^", commit), NULL);
        GitT(&message, pkg, "log", "-1", "--format=%B", commit, NULL);
        const char *u1 = strchr(id, '_');
        const char *u2 = u1 ? strchr(u1 + 1, '_') : NULL;
        slug = strdup(u2 ? u2 + 1 : id);
        char *line1 = Head1(nob_temp_sprintf("%s/%s/result.md", gR, id));
        const char *want = nob_temp_sprintf("%s: %.20s", slug, line1);
        bool inHistory = GitT(NULL, pkg, "merge-base", "--is-ancestor", commit, "HEAD", NULL) == 0;
        bool shape = strncmp(message, want, strlen(want)) == 0 && strstr(message, nob_temp_sprintf("\n\nRequest: %s\nState: %s", id, state));
        if (*full && *parent && inHistory && shape) {
            Ok("%s (%s): one commit %s in the history, \"%s...\", State: %s", id, name, commit, want, state);
        } else {
            Bad("%s: commit %s, parent %s (base-map %s), message \"%s\"", id, commit, parent, base, message);
        }
        // the patch: reverts on a clone at the commit, replays on a clone at its parent
        const char *clone = nob_temp_sprintf("%s/clone-%s", gT, id);
        char *clonePath = strdup(clone);
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, "git", "clone", "-q", "--no-checkout", pkg, clonePath);
        bool ok = ToolRun(&cmd, (ToolIo){.err = "/dev/null"}) == 0;
        nob_cmd_free(cmd);
        ok = ok && GitT(NULL, clonePath, "checkout", "-q", full, NULL) == 0;
        bool revert = ok && GitT(NULL, clonePath, "apply", "-R", "--check", patchPath, NULL) == 0;
        ok = ok && GitT(NULL, clonePath, "checkout", "-q", parent, NULL) == 0;
        bool am = ok && GitT(NULL, clonePath, "am", "-q", patchPath, NULL) == 0;
        char *t1 = NULL, *t2 = NULL;
        GitT(&t1, clonePath, "rev-parse", "HEAD^{tree}", NULL);
        GitT(&t2, pkg, "rev-parse", nob_temp_sprintf("%s^{tree}", commit), NULL);
        if (revert && am && *t1 && strcmp(t1, t2) == 0 && codePatch == wantCode) {
            Ok("%s: map.patch (%ld bytes) reverts (apply -R --check) and replays (am at its parent = the commit's tree)", id,
               size);
        } else {
            Bad("%s: map.patch: revert %s, am %s, trees %s / %s, code.patch %s", id, revert ? "ok" : "FAILED",
                am ? "ok" : "FAILED", t1, t2, codePatch ? "yes" : "no");
        }
        free(t1);
        free(t2);
        free(clonePath);
        free(line1);
        free(slug);
        free(message);
        free(parent);
        free(full);
    }
    free(patchPath);
    free(commit);
    free(base);
}

// CheckClean <package>: its git status is empty.
static void CheckClean(const char *pkg)
{
    char *status = NULL;
    int st = GitT(&status, pkg, "status", "--porcelain", NULL);
    if (st == 0 && !*status) Ok("%s: git status is clean", strrchr(pkg, '/') + 1);
    else Bad("%s: git status: %s", strrchr(pkg, '/') + 1, st == 0 ? status : "(not a repository)");
    free(status);
}

// The main repo's state the queue must never change: HEAD, the index's entries, the status (outside .slop/,
// the developer's editor markers). Heap string.
static char *RepoState(void)
{
    char *head = NULL, *index = NULL, *status = NULL;
    GitT(&head, gToolRoot, "rev-parse", "HEAD", NULL);
    GitT(&index, gToolRoot, "ls-files", "-s", NULL);
    GitT(&status, gToolRoot, "status", "--porcelain", "--", ".", ":(exclude).slop", NULL);
    char *state = strdup(nob_temp_sprintf("HEAD %s\nindex %zu bytes\n%s\n%s", head, strlen(index), index, status));
    free(head);
    free(index);
    free(status);
    return state;
}

// The folder <scratch>/no-<name>-bin: a symlink to every program in $PATH's folders but `name`, so a run with
// PATH=<it> finds everything except that program (see NoGioFolder). Returns its path (a temp string).
static const char *NoProgramFolder(const char *name);

// Runs request-queue with the words (NULL-terminated), its output appended to <scratch>/queue-direct.out;
// returns the exit status.
static int QueueT(const char *first, ...)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, ToolProgram("request-queue"));
    va_list ap;
    va_start(ap, first);
    for (const char *a = first; a; a = va_arg(ap, const char *)) nob_cmd_append(&cmd, a);
    va_end(ap);
    int status = ToolRun(&cmd, (ToolIo){.out = nob_temp_sprintf("%s/queue-direct.out", gT), .append = true, .errToOut = true});
    nob_cmd_free(cmd);
    return status;
}

// A hand-made queued bundle <gR>/<id> for the package (request.json with its package and prompt, state).
static void MakeBundle(const char *id, const char *pkg)
{
    const char *dir = nob_temp_sprintf("%s/%s", gR, id);
    ToolMkdirP(dir);
    FILE *f = fopen(nob_temp_sprintf("%s/request.json", dir), "wb");
    if (f) {
        fprintf(f, "{\n  \"format\": 11,\n  \"prompt\": \"test %s\",\n  \"package\": \"%s\",\n}\n", id, pkg);
        if (fclose(f) != 0) ToolErr("request.json: %s", strerror(errno));
    }
    f = fopen(nob_temp_sprintf("%s/state", dir), "wb");
    if (f) {
        fputs("queued 2026-01-01T00:00:00 game\n", f);
        if (fclose(f) != 0) ToolErr("state: %s", strerror(errno));
    }
}

// Appends a line to a file.
static void AppendLine(const char *path, const char *line)
{
    FILE *f = fopen(path, "ab");
    if (f) {
        fprintf(f, "%s\n", line);
        if (fclose(f) != 0) ToolErr("%s: %s", path, strerror(errno));
    }
}

// A finished bundle <gR>/<id> made by hand, as request-queue leaves one: request.json (slug, map.path and camera,
// on the lines the editor writes them), result.md, and state "done <time> coordinator" with its time `age`
// seconds ago (section 10).
static void MakeDoneBundle(const char *id, const char *slug, const char *map, int age)
{
    const char *dir = nob_temp_sprintf("%s/%s", gR, id);
    ToolMkdirP(dir);
    FILE *f = fopen(nob_temp_sprintf("%s/request.json", dir), "wb");
    if (f) {
        fprintf(f, "{\n  \"format\": 11,\n  \"id\": \"%s\",\n  \"slug\": \"%s\",\n  \"prompt\": \"test %s\",\n"
                   "  \"camera\": {\n    \"eye\": [1.5000, 2.0000, -3.2500],\n    \"yawDeg\": 90.0000,\n    \"pitchDeg\": -10.0000\n  },\n"
                   "  \"map\": {\n    \"path\": \"%s/%s.map\",\n    \"package\": \"%s\"\n  }\n}\n",
                id, slug, slug, map, strrchr(map, '/') ? strrchr(map, '/') + 1 : map, map);
        if (fclose(f) != 0) ToolErr("request.json: %s", strerror(errno));
    }
    AppendLine(nob_temp_sprintf("%s/result.md", dir), nob_temp_sprintf("Stub result of %s", slug));
    time_t at = time(NULL) - age;
    struct tm tm;
    localtime_r(&at, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%S", &tm);
    AppendLine(nob_temp_sprintf("%s/state", dir), nob_temp_sprintf("done %s coordinator", stamp));
}

// A hidden editor run with the HUD in its shot and no submit (`--shot <scratch>/<name>.png --shot-hud --map <map>`):
// with MONOLITH_REQUESTS_DIR set it restores the request list, and it quits like the editor does. Its output goes
// to <scratch>/<name>.out; returns that path (heap string).
static char *EditorRun(const char *name, const char *map)
{
    char *out = strdup(nob_temp_sprintf("%s/%s.out", gT, name));
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gGame, "--shot", nob_temp_sprintf("%s/%s.png", gT, name), "--shot-hud", "--shot-size", "960", "540",
                   "--map", map);
    ToolRun(&cmd, (ToolIo){.out = out, .errToOut = true});
    nob_cmd_free(cmd);
    return out;
}

// Whether a process group is gone (`kill -0 -- -<group>` fails with ESRCH).
static bool GroupGone(const char *group)
{
    char *end;
    long pg = strtol(group, &end, 10);
    if (!*group || *end || pg <= 0) return false;
    return kill(-(pid_t)pg, 0) != 0 && errno == ESRCH;
}

// LockHeld: someone holds the coordinator's lock (the opposite of LockFree).
static bool LockFree(const char **ids, size_t count);
static bool LockHeld(void)
{
    return !LockFree(NULL, 0);
}

// #endregion

// #region Organize requests (docs/request-queue.md section 5a)

// Appends `count` lines to a map-text file: `groups` group statements (the first line, then evenly spread), the
// rest boxes (valid map text, so an editor can load it).
static void AppendMapLines(const char *path, long count, long groups)
{
    FILE *f = fopen(path, "ab");
    if (!f) {
        Bad("can't write %s: %s", path, strerror(errno));
        return;
    }
    long every = groups > 0 ? count / groups : 0;
    for (long i = 0; i < count; i++) {
        if (groups > 0 && every > 0 && i % every == 0 && i / every < groups) fprintf(f, "group \"g%ld\"\n", i / every);
        else fprintf(f, "box %ld 0 0 %ld 1 1\n", i, i + 1);
    }
    if (fclose(f) != 0) ToolErr("%s: %s", path, strerror(errno));
}

// A scratch package <scratch>/<name> for the organize cases: <name>.map with `mainLines` lines in all (the
// format line, the line `cap` when it isn't NULL, an import line when there is a part, then AppendMapLines with
// `mainGroups` groups) and, when partLines > 0, parts/part.map with `partLines` lines (`partGroups` groups).
// Returns its path (heap string).
static char *CapPackage(const char *name, const char *cap, long mainLines, long mainGroups, long partLines,
                        long partGroups)
{
    char *dir = strdup(nob_temp_sprintf("%s/%s", gT, name));
    ToolMkdirP(nob_temp_sprintf("%s/parts", dir));
    const char *main = nob_temp_sprintf("%s/%s.map", dir, name);
    char *mainPath = strdup(main);
    AppendLine(mainPath, "monolith 4");
    long header = 1;
    if (cap) {
        AppendLine(mainPath, cap);
        header++;
    }
    if (partLines > 0) {
        AppendLine(mainPath, "import \"parts/part.map\"");
        header++;
        const char *part = nob_temp_sprintf("%s/parts/part.map", dir);
        char *partPath = strdup(part);
        AppendLine(partPath, "monolith 4");
        AppendMapLines(partPath, partLines - 1, partGroups);
        free(partPath);
    }
    AppendMapLines(mainPath, mainLines - header, mainGroups);
    free(mainPath);
    return dir;
}

// CapPackage without a `main-cap` line.
static char *OrganizePackage(const char *name, long mainLines, long mainGroups, long partLines, long partGroups)
{
    return CapPackage(name, NULL, mainLines, mainGroups, partLines, partGroups);
}

// `map-lines <pkg>` with its stderr: its exit status, its output in *out (heap string).
static int MapLines(const char *pkg, char **out)
{
    Nob_Cmd cmd = {0};
    Nob_String_Builder sb = {0};
    nob_cmd_append(&cmd, ToolProgram("map-lines"), pkg);
    int status = ToolCapture(&cmd, &sb, (ToolIo){.errToOut = true});
    nob_sb_append_null(&sb);
    nob_cmd_free(cmd);
    *out = sb.items;
    return status;
}

// A package of one group per file with the main-file line `cap` (NULL: none): map-lines must exit with
// `status` and its output must hold `want`.
static void CapExpect(const char *name, const char *cap, long mainLines, long partLines, int status, const char *want,
                      const char *what)
{
    char *pkg = CapPackage(name, cap, mainLines, 1, partLines, partLines > 0 ? 1 : 0);
    char *out;
    int got = MapLines(pkg, &out);
    if (got == status && strstr(out, want)) Ok("%s: exit %d", what, got);
    else Bad("%s: exit %d \"%s\" (want %d with \"%s\")", what, got, out, status, want);
    free(out);
    free(pkg);
}

// Runs request-queue with the words (NULL-terminated) and returns its stdout and stderr (heap string); the same
// text is appended to <scratch>/queue-direct.out.
static char *QueueOut(const char *first, ...)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, ToolProgram("request-queue"));
    va_list ap;
    va_start(ap, first);
    for (const char *a = first; a; a = va_arg(ap, const char *)) nob_cmd_append(&cmd, a);
    va_end(ap);
    Nob_String_Builder out = {0};
    ToolCapture(&cmd, &out, (ToolIo){.errToOut = true});
    nob_cmd_free(cmd);
    nob_sb_append_null(&out);
    AppendLine(nob_temp_sprintf("%s/queue-direct.out", gT), out.items);
    return out.items;
}

// The last line of a text that starts with `prefix` (heap string; "" when none).
static char *LastLineWith(const char *text, const char *prefix)
{
    Search s = {prefix, StartsWith, NULL, true};
    EachLine(text, SearchLine, &s);
    return s.found ? s.found : strdup("");
}

// A bundle finished by hand on the package (no claim, no coordinator): MakeBundle, then `finish <id> done` with a
// result.md, or `finish <id> failed|cancelled`.
static void FinishedBundle(const char *id, const char *pkg, const char *state)
{
    MakeBundle(id, pkg);
    if (strcmp(state, "done") == 0) AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, id), "Stub result");
    QueueT("finish", id, state, NULL);
}

// The organize bundles in the requests folder: folders whose request.json has the line `  "kind": "organize",`.
static int CountOrganize(void)
{
    int n = 0;
    DIR *d = opendir(gR);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        n += FileHas(nob_temp_sprintf("%s/%s/request.json", gR, e->d_name), Exactly, "  \"kind\": \"organize\",");
    }
    if (d && closedir(d) != 0) ToolErr("%s: %s", gR, strerror(errno));
    return n;
}

// `organize <id>` after a finished bundle: checks that its answer is exactly `want` (and, when `size` isn't NULL,
// that the output has that size line) and that the number of organize bundles is `count` afterwards.
static void OrganizeExpect(const char *id, const char *want, const char *size, int count, const char *what)
{
    char *out = QueueOut("organize", id, NULL);
    char *last = LastLineWith(out, "organize: ");
    int n = CountOrganize();
    bool sized = !size || strstr(out, size) != NULL;
    if (strcmp(last, want) == 0 && sized && n == count) Ok("%s: \"%s\"", what, last);
    else Bad("%s: \"%s\" (want \"%s\"%s), %d organize bundle(s) (want %d)", what, last, want, sized ? "" : ", a size line missing", n, count);
    free(last);
    free(out);
}

// Whether a file parses as JSON: python3's json module when python3 is in PATH (run with -I, the file as an
// argument), else only the outer braces and the organize line (no python3: a plain check, said in the output).
static bool JsonParses(const char *path, bool *strict)
{
    *strict = ToolInPath("python3");
    if (*strict) {
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, "python3", "-I", "-c", "import json,sys; json.load(open(sys.argv[1], encoding='utf-8'))", path);
        int status = ToolRun(&cmd, (ToolIo){.out = "/dev/null", .err = "/dev/null"});
        nob_cmd_free(cmd);
        return status == 0;
    }
    char *text = Slurp(path);
    size_t len = strlen(text);
    bool ok = len > 2 && text[0] == '{' && strcmp(text + len - 2, "}\n") == 0;
    free(text);
    return ok;
}

// #endregion

// #region main

// Sets an environment variable for one call (the script's `VAR=value Submit ...`), remembering the old
// value; RestoreEnv puts it back.
typedef struct {
    const char *name;
    char *old;  // heap copy, or NULL when it was unset
} SavedEnv;

// Sets name=value in this process's environment (inherited by the next command it runs) and returns the old value.
static SavedEnv SetEnvFor(const char *name, const char *value)
{
    const char *old = getenv(name);
    SavedEnv saved = {name, old ? strdup(old) : NULL};
    setenv(name, value, 1);
    return saved;
}

// Puts back the value SetEnvFor replaced (or unsets the variable when it was unset) and frees the copy.
static void RestoreEnv(SavedEnv saved)
{
    if (saved.old) setenv(saved.name, saved.old, 1);
    else unsetenv(saved.name);
    free(saved.old);
}

// The line limit of the main file raised by `main-cap` (docs/map-format.md section 2.10): map-lines.
static void MainCapCases(void)
{
    // twice the limit; parts keep the normal one
    CapExpect("cap_2900", "main-cap 2", 2900, 0, 0, "ok, no file over 1500 lines, main file 3000 (1 files)",
              "main-cap 2, 2900 lines");
    CapExpect("cap_3000", "main-cap 2", 3000, 0, 0, "ok, no file over 1500 lines, main file 3000", "main-cap 2, 3000 lines");
    CapExpect("cap_3001", "main-cap 2 # a comment", 3001, 0, 1, "over cap_3001.map lines=3001 groups=1 limit=3000\n",
              "main-cap 2, 3001 lines");
    CapExpect("cap_part", "main-cap 2", 2000, 1501, 1, "over parts/part.map lines=1501 groups=1\n",
              "main-cap 2, a part of 1501 lines");
    CapExpect("cap_part_only", "main-cap 2", 2000, 1501, 1, "1 of 2 files over 1500 lines: split them",
              "main-cap 2, the main file of 2000 lines not listed");
    CapExpect("cap_both", "main-cap 2", 3001, 1501, 1,
              "2 of 2 files over their line limits (1500 lines, main file 3000)", "main-cap 2, main file and part over");
    // decimals, multiplied exactly from their digits, rounded down
    CapExpect("cap_15a", "main-cap 1.5", 2250, 0, 0, "main file 2250", "main-cap 1.5, 2250 lines");
    CapExpect("cap_15b", "main-cap 1.5", 2251, 0, 1, "lines=2251 groups=1 limit=2250", "main-cap 1.5, 2251 lines");
    CapExpect("cap_11", "main-cap 1.1", 1650, 0, 0, "main file 1650", "main-cap 1.1, 1650 lines");
    CapExpect("cap_14", "main-cap 1.4", 2100, 0, 0, "main file 2100", "main-cap 1.4, 2100 lines");
    CapExpect("cap_floor", "main-cap 1.0009", 1502, 0, 1, "lines=1502 groups=1 limit=1501", "main-cap 1.0009, rounded down");
    CapExpect("cap_1", "main-cap 1", 1501, 0, 1, "over cap_1.map lines=1501 groups=1\n", "main-cap 1: the normal limit");
    CapExpect("cap_none", NULL, 1500, 0, 0, "ok, no file over 1500 lines (1 files)", "no main-cap line: as before");

    // on top of MONOLITH_ORGANIZE_LINES; 0 still turns the check off
    SavedEnv lines = SetEnvFor("MONOLITH_ORGANIZE_LINES", "1000");
    CapExpect("cap_env_a", "main-cap 2", 2000, 0, 0, "ok, no file over 1000 lines, main file 2000",
              "MONOLITH_ORGANIZE_LINES=1000, main-cap 2, 2000 lines");
    CapExpect("cap_env_b", "main-cap 2", 2001, 0, 1, "lines=2001 groups=1 limit=2000",
              "MONOLITH_ORGANIZE_LINES=1000, main-cap 2, 2001 lines");
    RestoreEnv(lines);
    SavedEnv off = SetEnvFor("MONOLITH_ORGANIZE_LINES", "0");
    CapExpect("cap_off", "main-cap 2", 4000, 0, 0, "off (MONOLITH_ORGANIZE_LINES=0)", "MONOLITH_ORGANIZE_LINES=0 with main-cap");
    RestoreEnv(off);

    // a line the loader refuses: the loader says so with file and line, map-lines in one line on stderr and
    // takes the normal limit
    static const char *const bad[] = {
        "main-cap 0.5", "main-cap 0", "main-cap", "main-cap 2 3", "main-cap two", "main-cap -2", "main-cap +2",
        "main-cap 1e3", "main-cap inf", "main-cap 2.", "main-cap .5", "main-cap \"2\"", "main-cap 99999999",
        "main-cap 2\nmain-cap 2",
    };
    for (size_t i = 0; i < NOB_ARRAY_LEN(bad); i++) {
        const char *name = nob_temp_sprintf("cap_bad%zu", i);
        char *pkg = CapPackage(name, bad[i], strchr(bad[i], '\n') ? 1599 : 1600, 1, 0, 0);     // (1600 lines in all)
        char *out;
        int status = MapLines(pkg, &out);
        int said = 0;
        for (const char *p = out; (p = strstr(p, ": main-cap: ")); p++) said++;
        Nob_Cmd cmd = {0};
        Nob_String_Builder load = {0};
        nob_cmd_append(&cmd, gGame, "--dump-boxes", nob_temp_sprintf("%s/%s.boxes", gT, name), "--map",
                       nob_temp_sprintf("%s/%s.map", pkg, name));
        int loaded = ToolCapture(&cmd, &load, (ToolIo){.errToOut = true});
        nob_sb_append_null(&load);
        // (the second main-cap is on line 3)
        const char *at = nob_temp_sprintf("%s.map:%d: ", name, strchr(bad[i], '\n') ? 3 : 2);
        if (status == 1 && said == 1 && strstr(out, "using the normal limit of 1500 lines") &&
            strstr(out, "lines=1600 groups=1\n") && strstr(out, "files over 1500 lines") &&
            loaded != 0 && strstr(load.items, at))
            Ok("refused \"%s\": one line on stderr and the normal limit; the load fails at line %s", bad[i],
               strchr(bad[i], '\n') ? "3" : "2");
        else Bad("refused \"%s\": map-lines exit %d \"%s\", load exit %d \"%s\"", bad[i], status, out, loaded, load.items);
        nob_cmd_free(cmd);
        nob_sb_free(load);
        free(out);
        free(pkg);
    }
}

// Runs an edit script on the package's map (--apply-edits): monolith's exit status.
static int ApplyEdits(const char *pkg, const char *name, const char *script)
{
    const char *path = nob_temp_sprintf("%s/%s.edits", gT, name);
    char *scriptPath = strdup(path);
    AppendLine(scriptPath, script);
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gGame, "--apply-edits", scriptPath, "--map", nob_temp_sprintf("%s/%s.map", pkg, name));
    int status = ToolRun(&cmd, (ToolIo){.out = nob_temp_sprintf("%s/%s.out", gT, name), .errToOut = true});
    nob_cmd_free(cmd);
    free(scriptPath);
    return status;
}

// Edit scripts and move-to-file keep the `main-cap` line where it is, also inside a group's block that moves.
static void MainCapEditCases(void)
{
    char *pkg = strdup(nob_temp_sprintf("%s/cap_edit", gT));
    ToolMkdirP(pkg);
    char *map = strdup(nob_temp_sprintf("%s/cap_edit.map", pkg));
    char *part = strdup(nob_temp_sprintf("%s/parts/g0.map", pkg));
    AppendLine(map, "monolith 4\ngroup \"g0\"\nbox 0 0 0 1 1 1\nmain-cap 2\nbox 2 0 0 3 1 1\ngroup \"g1\"\nbox 4 0 0 5 1 1");

    int moved = ApplyEdits(pkg, "cap_edit", "select group \"g1\"\nmove 0 1 0");
    bool kept = FileHas(map, Exactly, "main-cap 2");
    int split = ApplyEdits(pkg, "cap_edit", "select group \"g0\"\nmove-to-file \"parts/g0.map\" with-comments");
    if (moved == 0 && kept && split == 0 && FileHas(map, Exactly, "main-cap 2") && !FileHas(part, Contains, "main-cap") &&
        FileHas(part, Exactly, "box 2 0 0 3 1 1"))
        Ok("an edit script and move-to-file keep the main-cap line in the main file");
    else Bad("main-cap after edits: move %d (kept %d), move-to-file %d, see %s", moved, kept, split, map);

    // the line itself can't be moved: it holds no object
    int refused = ApplyEdits(pkg, "cap_edit", "select line 3\nmove-to-file \"parts/cap.map\"");
    if (refused != 0 && FileHas(map, Exactly, "main-cap 2") &&
        access(nob_temp_sprintf("%s/parts/cap.map", pkg), F_OK) != 0)
        Ok("move-to-file can't move the main-cap line into a part (exit %d)", refused);
    else Bad("move-to-file on the main-cap line: exit %d, see %s", refused, map);
    free(part);
    free(map);
    free(pkg);
}

// The folder <scratch>/no-<name>-bin: a symlink to every program in $PATH's folders but `name` (the first of a
// name wins, as in a PATH search), so a run with PATH=<it> finds everything except that program, without
// anything being removed from the system. Made on the first call; returns its path (a temp string). The test
// fails when it can't be made.
static const char *NoProgramFolder(const char *name)
{
    const char *dir = nob_temp_sprintf("%s/no-%s-bin", gT, name);
    struct stat st;
    if (stat(dir, &st) == 0) return dir;
    if (!ToolMkdirP(dir)) {
        Bad("can't make %s", dir);
        return dir;
    }
    const char *path = getenv("PATH");
    for (const char *d = path ? path : ""; *d;) {
        size_t len = strcspn(d, ":");
        char *entry = strndup(len ? d : ".", len ? len : 1);
        char *folder = entry ? realpath(entry, NULL) : NULL;  // absolute link targets, whatever the entry says
        DIR *h = folder ? opendir(folder) : NULL;
        for (struct dirent *e; h && (e = readdir(h));) {
            if (e->d_name[0] == '.' || strcmp(e->d_name, name) == 0) continue;
            size_t mark = nob_temp_save();  // thousands of names: give the temp buffer back after each
            const char *from = nob_temp_sprintf("%s/%s", folder, e->d_name);
            const char *to = nob_temp_sprintf("%s/%s", dir, e->d_name);
            if (stat(from, &st) == 0 && !S_ISDIR(st.st_mode) && access(from, X_OK) == 0 && lstat(to, &st) != 0 &&
                symlink(from, to) != 0) {
                Bad("symlink %s: %s", to, strerror(errno));
            }
            nob_temp_rewind(mark);
        }
        if (h && closedir(h) != 0) ToolErr("%s: %s", folder, strerror(errno));
        free(folder);
        free(entry);
        d += len;
        if (*d == ':') d++;
    }
    return dir;
}

// NoProgramFolder for gio.
static const char *NoGioFolder(void)
{
    return NoProgramFolder("gio");
}

// The text of a check that compares the number of terminals.
static const char *Terminals(void)
{
    return nob_temp_sprintf("%d", Opened());
}

// #region The request runner (docs/code/request-runner.md), with build/tools/stub-agent as the AI program

// A running request-runner: started by the test itself, so that it can type into its terminal
typedef struct {
    pid_t pid;
    int in;         // its stdin
    char *out;      // the file its terminal's text goes to
} Runner;

// Starts one on the current requests folder (gR), its text appended to <gR>/runner.out
static Runner StartRunner(void)
{
    Runner r = {.out = strdup(nob_temp_sprintf("%s/runner.out", gR))};
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) ToolDie(1, "pipe: %s", strerror(errno));
    const char *runner = ToolProgram("request-runner");
    fflush(stdout);
    r.pid = fork();
    if (r.pid < 0) ToolDie(1, "fork: %s", strerror(errno));   // (never a kill(-1) later)
    if (r.pid == 0) {
        int out = open(r.out, O_WRONLY | O_CREAT | O_APPEND, 0666);
        setpgid(0, 0);
        dup2(fds[0], STDIN_FILENO);
        dup2(out, STDOUT_FILENO);
        dup2(out, STDERR_FILENO);
        execl(runner, runner, gR, (char *)NULL);
        _exit(127);
    }
    close(fds[0]);
    r.in = fds[1];
    return r;
}

static void Type(const Runner *r, const char *line)
{
    const char *text = nob_temp_sprintf("%s\n", line);
    // (it may have ended already, after an earlier `stop`)
    void (*was)(int) = signal(SIGPIPE, SIG_IGN);
    if (write(r->in, text, strlen(text)) < 0 && errno != EPIPE) Bad("typing into the runner: %s", strerror(errno));
    signal(SIGPIPE, was);
}

// Ends it with `signal` (0: types `stop` and lets it end) and waits; returns its exit status
static int EndRunner(Runner *r, int signal)
{
    if (signal) kill(r->pid, signal);
    else Type(r, "stop");
    int status = 0;
    waitpid(r->pid, &status, 0);
    close(r->in);
    free(r->out);
    return ToolStatus(status);
}

// A package <scratch>/<name>, made by --new-map. Heap string.
static char *RunnerPackage(const char *name)
{
    char *dir = strdup(nob_temp_sprintf("%s/%s", gT, name));
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gGame, "--new-map", dir);
    if (ToolRun(&cmd, (ToolIo){.out = nob_temp_sprintf("%s/newmap-%s.out", gT, name), .errToOut = true}) != 0) Bad("--new-map %s", name);
    nob_cmd_free(cmd);
    return dir;
}

// A queued bundle as the editor writes one, for the stub agent: its prompt holds the markers. Its id:
// <day>_<n as 6 digits>_<slug>, so a smaller number is older. Heap string. program NULL: none named.
static char *RunnerBundle(int n, const char *slug, const char *pkg, const char *prompt, const char *program)
{
    // (a day per program: CheckHistory's clones are named after the id)
    const char *day = strcmp(ToolEnv("MONOLITH_AI", ""), "codex") == 0 ? "2026-01-02" : "2026-01-01";
    char *id = strdup(nob_temp_sprintf("%s_%06d_%s", day, n, slug));
    const char *dir = nob_temp_sprintf("%s/%s", gR, id);
    ToolMkdirP(dir);
    AppendLine(nob_temp_sprintf("%s/request.json", dir),
               nob_temp_sprintf("{\n  \"format\": 11,\n  \"id\": \"%s\",\n  \"slug\": \"%s\",\n  \"prompt\": \"%s\",\n"
                                "  \"model\": { \"tier\": \"heavy\", \"name\": \"stub/big\", \"reason\": \"test\"%s%s%s },\n"
                                "  \"map\": {\n    \"path\": \"%s/%s.map\",\n    \"package\": \"%s\"\n  }\n}",
                                id, slug, prompt, program ? ", \"program\": \"" : "", program ? program : "", program ? "\"" : "",
                                pkg, strrchr(pkg, '/') + 1, pkg));
    AppendLine(nob_temp_sprintf("%s/state", dir), "queued 2026-01-01T00:00:00 game");
    return id;
}

// Waits until the file holds the text; false after the given seconds
static bool WaitText(const char *path, const char *text, int seconds)
{
    char *file = strdup(path);
    time_t t0 = time(NULL);
    bool found;
    while (!(found = FileHas(file, Contains, text)) && time(NULL) - t0 < seconds) Sleep(0.1);
    free(file);
    return found;
}

// The bundle ended in this state and line 1 of its result.md holds `text`
static void ExpectEnd(const char *id, const char *state, const char *text, const char *what)
{
    const char *ids[] = {id};
    WaitFor(40, AllFinal, ids, 1);
    char *line = Head1(nob_temp_sprintf("%s/%s/result.md", gR, id)), *is = StateOf(id);
    if (strcmp(is, state) == 0 && strstr(line, text)) Ok("%s: %s, \"%s\"", what, state, line);
    else Bad("%s: %s, \"%s\" (want %s, \"...%s...\")", what, is, line, state, text);
    free(line);
    free(is);
}

// How many of the processes in <bundle>/stub-pids are alive (the stub agent's [hang]); -1 while it hasn't
// written all three
static int HangAlive(const char *id)
{
    char *text = Slurp(nob_temp_sprintf("%s/%s/stub-pids", gR, id));
    int lines = 0, alive = 0;
    for (char *p = text; *p; p += strcspn(p, "\n"), p += *p == '\n') {
        lines++;
        alive += kill((pid_t)atol(p), 0) == 0;
    }
    free(text);
    return lines < 3 ? -1 : alive;
}

static bool WaitHang(const char *id, int want, double seconds)
{
    for (double t = 0; t < seconds; t += 0.1, Sleep(0.1)) if (HangAlive(id) == want) return true;
    return false;
}

// A new requests folder for the next cases; gLog follows it
static void RunnerFolder(const char *program, const char *name)
{
    gR = strdup(nob_temp_sprintf("%s/requests-%s-%s", gT, program, name));
    gLog = strdup(nob_temp_sprintf("%s/.coordinator/log", gR));
    ToolMkdirP(nob_temp_sprintf("%s/.coordinator", gR));
    setenv("MONOLITH_REQUESTS_DIR", gR, 1);
}

// Types `<verb> <n>[ <text>]` for the request with this slug, once the runner has asked for its approval
static void Decide(const Runner *r, const char *slug, const char *verb, const char *text)
{
    const char *end = nob_temp_sprintf("] %s: ", slug);
    char *line = NULL;
    for (time_t t0 = time(NULL); !line && time(NULL) - t0 < 20; Sleep(0.1)) {
        char *out = Slurp(r->out);
        for (char *p = out; !line && (p = strstr(p, "Code change for [")); p++) {
            size_t n = strcspn(p, "\n");
            char *one = strndup(p + 17, n - 17);
            if (strstr(one, end)) line = one;
            else free(one);
        }
        free(out);
    }
    if (!line) Bad("the runner didn't ask for the approval of %s (see %s)", slug, r->out);
    else Type(r, nob_temp_sprintf("%s %ld%s%s", verb, atol(line), text ? " " : "", text ? text : ""));
    free(line);
}

// Section 12 for one program's output format: its first half (12), its second (12b to 12d), or both. The halves
// don't depend on each other
static void RunnerCases(const char *program, bool first, bool faults)
{
    const char *R = gR, *L = gLog;
    bool codex = strcmp(program, "codex") == 0;
    const char *agentLog = strdup(nob_temp_sprintf("%s/agent-%s.log", gT, program));
    // the desktop notes: a stand-in that writes its arguments into a file
    const char *notify = strdup(nob_temp_sprintf("%s/notify-%s", gT, program)), *notes = strdup(nob_temp_sprintf("%s/notes-%s.txt", gT, program));
    AppendLine(notify, nob_temp_sprintf("#!/bin/sh\necho \"$# $*\" >> '%s'", notes));
    chmod(notify, 0755);
    SavedEnv env[] = {
        SetEnvFor("MONOLITH_AI", program), SetEnvFor("MONOLITH_AI_PROGRAM", ToolProgram("stub-agent")),
        SetEnvFor("MONOLITH_STUB_AGENT_LOG", agentLog), SetEnvFor("MONOLITH_STUB_WORK", "1.5"),
        SetEnvFor("MONOLITH_REQUESTS_DIR", gR), SetEnvFor("MONOLITH_CODE_REPO", ""), SetEnvFor("MONOLITH_MODEL_HEAVY", "other/heavy"),
        SetEnvFor("MONOLITH_NOTIFY", notify), SetEnvFor("MONOLITH_AI_PARALLEL", "3"), SetEnvFor("MONOLITH_AI_TIMEOUT", "60"), SetEnvFor("MONOLITH_AI_IDLE", "10"), SetEnvFor("MONOLITH_MODEL", ""),
    };
    // the code repository: a scratch one with a build.sh that warns when the source says so
    const char *code = strdup(nob_temp_sprintf("%s/runner-code-%s", gT, program));
    ToolMkdirP(nob_temp_sprintf("%s/src", code));
    AppendLine(nob_temp_sprintf("%s/src/engine.c", code), "int x;");
    AppendLine(nob_temp_sprintf("%s/build.sh", code), "#!/bin/sh\nif grep -q WARN src/engine.c; then echo 'src/engine.c:1:1: warning: stub'; fi");
    chmod(nob_temp_sprintf("%s/build.sh", code), 0755);
    GitT(NULL, code, "init", "-q", NULL);
    GitT(NULL, code, "add", "-A", NULL);
    GitT(NULL, code, "commit", "-q", "-m", "code", NULL);
    setenv("MONOLITH_CODE_REPO", code, 1);
    char *A = RunnerPackage(nob_temp_sprintf("%s_a", program)), *B = RunnerPackage(nob_temp_sprintf("%s_b", program));

    struct stat st;
    Runner run;
    if (!first) goto faults;
    Echo("12 (%s). the request runner: scheduling, a question, a code request, cancel, the map history, organize", program);
    RunnerFolder(program, "main");
    char *a1 = RunnerBundle(1, "a1", A, "[edit] one", program), *a2 = RunnerBundle(2, "a2", A, "[edit] two", NULL);
    char *b1 = RunnerBundle(3, "b1", B, "[edit] three", codex ? "opencode" : "codex");
    run = StartRunner();
    const char *edits[] = {a1, a2, b1};
    if (!WaitFor(40, AllFinal, edits, 3)) Bad("not finished after 40 s (see %s)", run.out);
    Show(edits, 3);
    if (Overlap(a1, a2) == 0) Ok("same package: at the same time");
    else Bad("same package: no overlap");
    if (Overlap(a1, b1) == 0) Ok("different packages ran in parallel");
    else Bad("different packages did not run in parallel");
    ExpectEnd(a1, "done", "Stub agent:", "an edit");
    CheckHistory(a1, A, "done", true, false);
    CheckHistory(a2, A, "done", true, false);
    if (FileHas(nob_temp_sprintf("%s/%s/result.md", gR, b1), Contains, nob_temp_sprintf("ran on %s.", program)) &&
        FileHas(agentLog, Contains, "other/heavy") && FileHas(agentLog, Contains, "stub/big"))
        Ok("a bundle made for another program: this one's heavy model, said in its result");
    else Bad("a bundle made for another program (see %s)", agentLog);
    if (FileHas(agentLog, Contains, codex ? "AI_AGENT=1 OPENCODE_DISABLE_CLAUDE_CODE=- proof=yes free=on" : "AI_AGENT=1 OPENCODE_DISABLE_CLAUDE_CODE=1 proof=yes free=on") &&
        (!codex || FileHas(agentLog, Contains, "run: -c mcp_servers.stub-one.enabled=false -c mcp_servers.stub_two.enabled=false exec ")))
        Ok("the session's environment%s", codex ? ", the developer's MCP servers off" : "");
    else Bad("the session's environment (see %s)", agentLog);

    // a code request: found out by the session, approved by the developer, then alone; what is newer waits
    char *c1 = RunnerBundle(4, "c1", A, "[code] engine", NULL), *b2 = RunnerBundle(5, "b2", B, "[edit] beside it", NULL);
    const char *line = nob_temp_sprintf("%s/%s/approval", gR, c1), *approvalFile = strdup(line);
    bool asked = WaitText(run.out, "] c1: The  [31mengine has to change: the map can't do it", 20);
    if (asked && StateIs(c1, "approval") && WaitText(notes, "2 monolith A request needs your approval for a code change: c1", 5))
        Ok("a code change waits for approval: line 1 of needs-code.md in the terminal, one desktop note, state approval");
    else Bad("no approval asked (see %s, %s)", run.out, notes);
    Type(&run, "yes");
    if (WaitText(run.out, "A code change waits for your approval: type", 5) && StateIs(c1, "approval")) Ok("a bare `yes` approves nothing");
    else Bad("a bare `yes` (see %s)", run.out);
    Decide(&run, "c1", "approve", NULL);
    if (!WaitText(run.out, "c1: approved", 10) || !FileHas(approvalFile, StartsWith, "approved ")) Bad("`approve` (see %s)", run.out);
    free((char *)approvalFile);
    char *b3 = RunnerBundle(6, "b3", B, "newer than the code request", NULL);
    const char *second[] = {c1, b2, b3};
    if (!WaitFor(60, AllFinal, second, 3)) Bad("not finished after 60 s (see %s)", run.out);
    Show(second, 3);
    char *text = Slurp(run.out);
    const char *alone = strstr(text, "c1: session resumed"), *before = strstr(text, "b2: started"), *after = strstr(text, "b3: started");
    if (before && alone && after && before < alone && alone < after && strstr(alone, "(code, alone)") && Overlap(c1, b3) == 1)
        Ok("the code request went on alone, the newer one after it");
    else Bad("the order around the code request (see %s)", run.out);
    free(text);
    if (StateIs(c1, "done") && stat(nob_temp_sprintf("%s/%s/code.patch", gR, c1), &st) == 0 && FileHas(run.out, Contains, "checking its result: ./build.sh"))
        Ok("its change was built, code.patch is there");
    else Bad("the code request's build or code.patch (see %s)", run.out);
    // two approved at the same time: one after the other, neither waits for the other for ever
    char *y1 = RunnerBundle(30, "y1", A, "[code] first of two", NULL), *y2 = RunnerBundle(31, "y2", B, "[code] second of two", NULL);
    const char *both[] = {y1, y2};
    Decide(&run, "y2", "approve", NULL);
    Decide(&run, "y1", "approve", NULL);
    if (WaitFor(40, AllFinal, both, 2) && StateIs(y1, "done") && StateIs(y2, "done")) Ok("two approved code requests: both ran");
    else Bad("two approved code requests wait for each other (see %s)", run.out);
    free(y1);
    free(y2);
    if (codex) {
        AppendLine(nob_temp_sprintf("%s/src/engine.c", code), "// WARN");
        char *w1 = RunnerBundle(7, "w1", A, "[code] with a warning", NULL);
        Decide(&run, "w1", "approve", NULL);
        ExpectEnd(w1, "failed", "./build.sh gives warnings, also after one try to fix it", "a build with warnings");
        free(w1);
    }

    // denied: no code change; another package goes on while the approval waits; a session that insists, or wrote
    // no needs-code.md
    char *engine = Slurp(nob_temp_sprintf("%s/src/engine.c", code));
    char *d1 = RunnerBundle(20, "d1", A, "[code] denied", NULL), *d2 = RunnerBundle(21, "d2", B, "[code][nofile][again]", NULL);
    char *O2 = RunnerPackage(nob_temp_sprintf("%s_c", program)), *b5 = RunnerBundle(22, "b5", O2, "beside two approvals", NULL);
    ExpectEnd(b5, "done", "Stub agent:", "a newer request on another package, while approvals wait");
    if (StateIs(d1, "approval") && StateIs(d2, "approval") && WaitText(run.out, "] d2: the engine has to change", 5))
        Ok("both still wait; without a needs-code.md the reply is the reason");
    else Bad("the waiting approvals (see %s)", run.out);
    Decide(&run, "d1", "deny", "not $(now)");
    Decide(&run, "d2", "deny", NULL);
    ExpectEnd(d1, "done", "Not done: the change of src/engine.c", "a denied code change");
    ExpectEnd(d2, "failed", "which the developer did not approve", "a session that asks again after the no");
    char *same = Slurp(nob_temp_sprintf("%s/src/engine.c", code));
    if (strcmp(engine, same) == 0 && stat(nob_temp_sprintf("%s/%s/code.patch", gR, d1), &st) != 0 &&
        FileHas(nob_temp_sprintf("%s/%s/approval", gR, d1), StartsWith, "denied ") &&
        FileHas(nob_temp_sprintf("%s/%s/result.md", gR, d1), Contains, "did not approve the code change: \"not $(now)\""))
        Ok("no code changed, no code.patch, the denial is recorded and the developer's words reached the session");
    else Bad("the denied request (see %s/%s)", gR, d1);
    free(engine);
    free(same);
    free(d1);
    free(d2);
    free(b5);
    free(O2);

    // a question: cleaned for the terminal, the answer typed there, never on a command line
    char *q1 = RunnerBundle(8, "q1", A, "[ask] which", NULL), *b4 = RunnerBundle(9, "b4", B, "meanwhile", NULL);
    if (WaitText(run.out, "Question for", 20) && StateIs(q1, "question")) Ok("the question is in the terminal, state question");
    else Bad("no question (see %s)", run.out);
    char *note = WaitText(notes, "question", 5) ? FindLine(notes, Contains, "question", true) : strdup("");
    if (strcmp(note, "2 monolith A request has a question: q1") == 0) Ok("one desktop note for it: fixed text and the slug");
    else Bad("the desktop notes: \"%s\"", note);
    free(note);
    ExpectEnd(b4, "done", "Stub agent:", "another package goes on meanwhile");
    Type(&run, "left; $(reboot) please");
    ExpectEnd(q1, "done", "Stub agent:", "answered");
    bool passed = FileHas(nob_temp_sprintf("%s/%s/result.md", gR, q1), Contains, "The developer answered: \"left; $(reboot) please\"");
    char *log = Slurp(agentLog);
    bool onLine = false;
    for (char *p = log; (p = strstr(p, "run: ")); p++) {    // the arguments are what stands before " | "
        const char *reboot = strstr(p, "reboot"), *bar = strstr(p, " | ");
        onLine = onLine || (reboot && bar && reboot < bar);
    }
    free(log);
    text = Slurp(run.out);
    if (passed && !onLine && !strchr(text, '\033')) Ok("the answer reached the session through stdin; no control character on the terminal");
    else Bad("the answer: passed %d, on a command line %d, control character %d", passed, onLine, strchr(text, '\033') != NULL);
    free(text);

    // a hung program is cancelled, with everything it started
    char *x1 = RunnerBundle(10, "x1", A, "[edit][hang]", NULL);
    if (!WaitHang(x1, 3, 20)) Bad("the hung session did not start (see %s)", run.out);
    AppendLine(nob_temp_sprintf("%s/%s/cancel", gR, x1), "now");
    ExpectEnd(x1, "cancelled", "Cancelled by the developer", "a hung program, cancelled");
    if (HangAlive(x1) == 0) Ok("its three processes are gone (one had left the group and its session)");
    else Bad("%d of the cancelled session's processes live", HangAlive(x1));
    CheckHistory(x1, A, "cancelled", false, false);

    // organize: a package over the limit
    char *O = OrganizePackage(nob_temp_sprintf("%s_org", program), 1600, 2, 0, 0);
    char *o1 = RunnerBundle(11, "o1", O, "a request on a long map", NULL);
    ExpectEnd(o1, "done", "Stub agent:", "a request on a package over the line limit");
    if (WaitText(run.out, "1 file over 1500 lines (CTRL+K to cancel).", 10) && WaitText(run.out, "Stub agent: 2", 1)) {
        time_t t0 = time(NULL);
        while (!FileHas(run.out, Contains, nob_temp_sprintf("_organize-%s_org done", program)) && time(NULL) - t0 < 20) Sleep(0.2);
        bool ran = FileHas(run.out, Contains, nob_temp_sprintf("_organize-%s_org done", program));
        char *made = FindLine(run.out, Contains, "_org: started", false);
        bool ask = FileHas(agentLog, Contains, "You are an organize subagent");
        if (made && ran && ask) Ok("the organize request was made, ran with its own prompt and is done");
        else Bad("the organize request: started %d, done %d, its prompt %d (see %s)", made != NULL, ran, ask, run.out);
        free(made);
    } else Bad("no organize request (see %s)", run.out);

    // the runner is killed: its sessions end too; the next one recovers
    char *h1 = RunnerBundle(12, "h1", A, "[edit][hang] touched", NULL), *h2 = RunnerBundle(13, "h2", B, "[hang] untouched", NULL);
    if (!WaitHang(h1, 3, 20) || !WaitHang(h2, 3, 20)) Bad("the two hung sessions did not start (see %s)", run.out);
    EndRunner(&run, SIGKILL);
    bool gone = WaitHang(h1, 0, 2) && WaitHang(h2, 0, 2);
    if (gone && StateIs(h1, "claimed") && StateIs(h2, "claimed")) Ok("SIGKILL to the runner: both sessions and their children are gone, both still claimed");
    else Bad("after SIGKILL: %d and %d processes live", HangAlive(h1), HangAlive(h2));
    run = StartRunner();
    bool again = WaitHang(h1, 3, 20) && WaitHang(h2, 3, 20);
    if (again && FileHas(gLog, Contains, nob_temp_sprintf("requeued %s", h1)) && FileHas(gLog, Contains, nob_temp_sprintf("requeued %s", h2)))
        Ok("the next runner: both were requeued and run again from fresh copies");
    else Bad("%s or %s was not requeued", h1, h2);
    Type(&run, "status");
    Type(&run, "cancel 1");
    ExpectEnd(h1, "cancelled", "Cancelled by the developer", "`cancel 1` typed in the terminal");
    Type(&run, "cancel 2");
    ExpectEnd(h2, "cancelled", "Cancelled by the developer", "`cancel 2`");

    // a login error: the program's message in the result, nothing new until `resume`
    const char *out = strdup(nob_temp_sprintf("%s/stub-logged-out", gR)), *was = strdup(nob_temp_sprintf("%s/stub-was-out", gR));
    AppendLine(out, "x");
    char *l1 = RunnerBundle(14, "l1", A, "logged out", NULL);
    if (!WaitText(notes, "2 monolith Requests wait: the AI program reported a login error", 20)) Bad("no desktop note for the login error (see %s)", notes);
    ExpectEnd(l1, "failed", codex ? "Codex login error: unexpected status 401" : "OpenCode login error: stub: no API key", "a login error");
    char *l2 = RunnerBundle(15, "l2", A, "after it", NULL);
    Sleep(2.5);
    bool waited = StateIs(l2, "queued");
    if (rename(out, was) != 0) Bad("rename: %s", strerror(errno));
    Type(&run, "resume");
    ExpectEnd(l2, "done", "Stub agent:", waited ? "the next one waited for `resume`" : "the next one did NOT wait for `resume`");
    if (!waited) Bad("%s started before `resume`", l2);

    // Codex with a guard nobody has trusted: the request stays queued
    if (codex) {
        const char *not = strdup(nob_temp_sprintf("%s/stub-untrusted", gR));
        AppendLine(not, "x");
        char *u1 = RunnerBundle(16, "u1", A, "untrusted", NULL);
        bool told = WaitText(run.out, "then type /hooks", 10);
        Sleep(1.5);
        told = told && FileHas(notes, Contains, "Codex doesn't run monolith's guard yet");
        if (told && StateIs(u1, "queued")) Ok("an untrusted hook: nothing starts, the terminal says what to do");
        else Bad("an untrusted hook: told %d, queued %d", told, StateIs(u1, "queued"));
        if (rename(not, was) != 0) Bad("rename: %s", strerror(errno));
        Type(&run, "resume");
        ExpectEnd(u1, "done", "Stub agent:", "after trusting it and `resume`");
        free(u1);
        free((char *)not);
    }
    int ended = EndRunner(&run, 0);
    if (ended == 0) Ok("`stop`: the runner ended");
    else Bad("`stop`: exit %d", ended);
    CheckClean(A);

    char *all[] = {a1, a2, b1, c1, b2, b3, q1, b4, x1, o1, h1, h2, l1, l2, O};
    for (size_t i = 0; i < NOB_ARRAY_LEN(all); i++) free(all[i]);
    free((char *)out);
    free((char *)was);

faults:
    if (!faults) goto end;
    // sessions that go wrong, all at once, each on its own package
    Echo("12b (%s). faults: replies, dead programs, broken maps, the guard, the time limit", program);
    RunnerFolder(program, "faults");
    setenv("MONOLITH_AI_PARALLEL", "12", 1);
    setenv("MONOLITH_STUB_WORK", "0.5", 1);
    static const struct { const char *slug, *prompt, *state, *line1, *what; int only; } FAULTS[] = {    // only: 1 opencode, 2 codex
        {"chatty", "[edit][chatty]", "done", "Stub agent:", "a reply outside the rules, with result.md", 0},
        {"noresult", "[noresult]", "failed", "the session ended without a result.md", "a reply outside the rules, without one", 0},
        {"die", "[edit][die]", "failed", "ended with an error (status 137): stub: out of luck", "a program that dies, its last words", 0},
        {"breakfix", "[breakfix]", "done", "Stub agent:", "a map that doesn't load, fixed on the retry", 0},
        {"break", "[break]", "failed", "the map doesn't load, also after one try to fix it", "a map that doesn't load, not fixed", 0},
        {"flickerfix", "[flickerfix]", "done", "Stub agent:", "a flickering pair, fixed on the retry", 0},
        {"flicker", "[flicker]", "failed", "flickering (z-fighting) surfaces, also after one try", "a new flickering pair, not fixed", 0},
        {"unproved", "[unproved]", "failed", "didn't go through the guard", "a command without its proof line", 0},
        {"outside", "[outside]", "failed", "changed a file outside the repo", "a file changed outside the repo", 0},
        {"wrapped", "[wrapped]", "done", "Stub agent:", "a command the model wrote with the guard around it", 0},
        {"wrongmodel", "[wrongmodel]", "failed", "model not available: Model unavailable: stub/big; check MONOLITH_MODEL", "a wrong model name", 0},
        {"moved", "[moved]", "failed", "deleted or moved a file with its own file tool", "a file moved with the program's own tool", 2},
        {"mcp", "[mcp]", "failed", "called a tool of an MCP server", "a call to an MCP server", 2},
        {"delete", "[delete]", "failed", "deleted or moved a file with its own file tool", "a file deleted with the program's own tool", 2},
    };
    char *ids[NOB_ARRAY_LEN(FAULTS)] = {0};
    for (size_t i = 0; i < NOB_ARRAY_LEN(FAULTS); i++) {
        if (FAULTS[i].only == (codex ? 1 : 2)) continue;
        char *pkg = RunnerPackage(nob_temp_sprintf("%s_%s", program, FAULTS[i].slug));
        ids[i] = RunnerBundle((int)i + 1, FAULTS[i].slug, pkg, FAULTS[i].prompt, NULL);
        free(pkg);
    }
    run = StartRunner();
    for (size_t i = 0; i < NOB_ARRAY_LEN(FAULTS); i++) {
        if (!ids[i]) continue;
        ExpectEnd(ids[i], FAULTS[i].state, FAULTS[i].line1, FAULTS[i].what);
        free(ids[i]);
    }
    EndRunner(&run, 0);

    // a long quiet command outlives the idle limit; the end of a request that can't be written; `resume` after `stop`
    Echo("12c (%s). the idle limit, a queue that can't write, `stop` and `resume`, a hold", program);
    RunnerFolder(program, "quiet");
    setenv("MONOLITH_AI_IDLE", "0.03", 1);
    char *i1 = RunnerBundle(1, "i1", A, "[quiet]", NULL);
    run = StartRunner();
    WaitText(run.out, "i1: started", 10);
    const char *block = strdup(nob_temp_sprintf("%s/%s/state.tmp", gR, i1)), *moved = strdup(nob_temp_sprintf("%s/%s/state.was", gR, i1));
    ToolMkdirP(block);      // request-queue writes the state through this name
    if (WaitText(run.out, "i1: has ended (done), but the queue could not write that", 20) && StateIs(i1, "claimed"))
        Ok("a 4 s command outlived the idle limit of 1.8 s; a state that can't be written is said, the request stays open");
    else Bad("the quiet command or the state that can't be written (see %s)", run.out);
    char *i2 = RunnerBundle(2, "i2", A, "[ask] after stop", NULL);
    if (rename(block, moved) != 0) Bad("rename: %s", strerror(errno));
    Type(&run, "stop\nresume");
    ExpectEnd(i1, "done", "Stub agent:", "written on `resume`");
    int left = EndRunner(&run, 0);
    if (left == 0 && StateIs(i2, "queued")) Ok("`resume` did not take back the `stop`: the runner ended, the next request is still queued");
    else Bad("`stop`, then `resume`: exit %d (see %s/runner.out)", left, gR);
    // a hold (OpenCode: no model; Codex: no server), with a question open: `stop` ends the runner all the same
    setenv("MONOLITH_MODEL_HEAVY", "", 1);
    run = StartRunner();
    if (!WaitText(run.out, "Question for", 10)) Bad("no question (see %s)", run.out);
    char *i3 = RunnerBundle(3, "i3", B, codex ? "[offline]" : "[nomodel]", "claude");
    ExpectEnd(i3, "failed", codex ? "Codex can't reach its server: Reconnecting... waiting for network" : "OpenCode has no model: No model is available", codex ? "a server out of reach" : "no model chosen");
    if (WaitText(run.out, codex ? "Check the network, or the server's address" : "Set MONOLITH_MODEL, or a model in the program's own configuration", 5) &&
        (codex ? FileHas(run.out, Contains, "i3: Codex says: Reconnecting...") : FileHas(agentLog, Contains, "free=off"))) Ok("it holds the queue and says what to do");
    else Bad("the hold (see %s)", run.out);
    time_t held = time(NULL);
    left = EndRunner(&run, 0);
    if (left == 0 && time(NULL) - held < 5 && StateIs(i2, "question")) Ok("`stop` while on hold: the runner ended");
    else Bad("`stop` while on hold: exit %d after %ld s", left, (long)(time(NULL) - held));
    setenv("MONOLITH_AI_IDLE", "10", 1);
    setenv("MONOLITH_MODEL_HEAVY", "other/heavy", 1);
    free(i1);
    free(i2);
    free(i3);
    free((char *)block);
    free((char *)moved);

    // the time limit, and a check that can't run (no python3)
    RunnerFolder(program, "limits");
    setenv("MONOLITH_AI_TIMEOUT", "0.05", 1);
    SavedEnv path = SetEnvFor("PATH", NoProgramFolder("python3"));
    char *t1 = RunnerBundle(1, "t1", A, "[hang]", NULL), *p1 = RunnerBundle(2, "p1", B, "[edit] no python", NULL);
    run = StartRunner();
    ExpectEnd(t1, "failed", "stopped after the time limit of 0.05 minutes", "the time limit");
    ExpectEnd(p1, "done", "Stub agent:", "a check that can't run");
    if (HangAlive(t1) == 0 && FileHas(nob_temp_sprintf("%s/%s/result.md", gR, p1), Contains, "could not run, or not on everything"))
        Ok("the hung processes are gone; the check that couldn't run is in result.md");
    else Bad("after the limits: %d processes live (see %s/%s/result.md)", HangAlive(t1), gR, p1);
    EndRunner(&run, 0);
    RestoreEnv(path);

    // through the editor: its submit starts the runner in the (stub) terminal, under the same lock, follows
    // the request to its final state and closes the idle runner on exit
    Echo("12d (%s). a submit through the editor", program);
    RunnerFolder(program, "editor");
    const char *terminal = strdup(nob_temp_sprintf("%s/terminal-%s.out", gT, program));
    SavedEnv editor[] = { SetEnvFor("MONOLITH_STUB_RUN", terminal), SetEnvFor("MONOLITH_CLASSIFIER", "off"),
                          SetEnvFor("MONOLITH_CLOSE_ON_EXIT", "1"), SetEnvFor("MONOLITH_CLOSE_METHOD", "signal") };
    const char *wait[] = {"--submit-wait", "20"};
    char *e1 = Submit(A, "@heavy [edit] through the editor", wait, 2);
    const char *seen = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
    if (e1 && StateIs(e1, "done") && FileHas(seen, Contains, nob_temp_sprintf("request %s done: Stub agent:", e1))) Ok("the request ran and the editor saw it end");
    else Bad("the request through the editor (see %s and %s)", seen, terminal);
    if (FileHas(terminal, Contains, codex ? "Request runner: Codex" : "Request runner: OpenCode") && !FileHas(terminal, Contains, "sha1sum:")) Ok("the terminal shows the runner, without an error");
    else Bad("the runner's terminal (see %s)", terminal);
    if (e1 && FileHas(nob_temp_sprintf("%s/%s/request.md", gR, e1), Contains, "Model: other/heavy (heavy tier)") &&
        FileHas(nob_temp_sprintf("%s/%s/request.json", gR, e1), Contains, nob_temp_sprintf("\"program\": \"%s\"", program))) Ok("the bundle names the tier's model and the program");
    else Bad("the bundle's model (see %s/%s)", gR, e1 ? e1 : "");
    if (FileHas(seen, Contains, "on exit: coordinator closed (idle)")) Ok("the idle runner was closed on exit");
    else Bad("the runner was not closed on exit (see %s)", seen);
    for (size_t i = NOB_ARRAY_LEN(editor); i-- > 0; ) RestoreEnv(editor[i]);
    free(e1);
    free((char *)terminal);
    free((char *)seen);
    free(t1);
    free(p1);

end:
    for (size_t i = NOB_ARRAY_LEN(env); i-- > 0; ) RestoreEnv(env[i]);
    free(A);
    free(B);
    free((char *)code);
    free((char *)agentLog);
    free((char *)notify);
    free((char *)notes);
    gR = R;
    gLog = L;
}

// #endregion

// #region A code change needs the developer's approval (docs/request-queue.md section 5b)

// A scratch code repository <scratch>/<name> with src/engine.c. Heap string.
static char *CodeRepository(const char *name)
{
    char *code = strdup(nob_temp_sprintf("%s/%s", gT, name));
    ToolMkdirP(nob_temp_sprintf("%s/src", code));
    AppendLine(nob_temp_sprintf("%s/src/engine.c", code), "int x;");
    GitT(NULL, code, "init", "-q", NULL);
    GitT(NULL, code, "add", "-A", NULL);
    GitT(NULL, code, "commit", "-q", "-m", "code", NULL);
    return code;
}

// request-queue with these words exits with `status`, and the bundle is then in `state`
static void ExpectQueue(const char *what, int status, const char *id, const char *state, const char *cmd, const char *word)
{
    int got = QueueT(cmd, id, word, NULL);
    char *is = StateOf(id);
    if (got == status && strcmp(is, state) == 0) Ok("%s: exit %d, %s", what, got, is);
    else Bad("%s: exit %d, %s (want %d, %s; see queue-direct.out)", what, got, is, status, state);
    free(is);
}

// The bundle's row in the listing has approval=<word>
static void ExpectApproval(const char *id, const char *word)
{
    char *out = QueueOut("list", "--all", NULL), *row = LastLineWith(out, id);
    const char *want = nob_temp_sprintf(" approval=%s answer=", word);
    if (strstr(row, want)) Ok("list: approval=%s", word);
    else Bad("list: \"%s\" (want approval=%s)", row, word);
    free(row);
    free(out);
}

// Finishes the bundle as done after a change of the code, and looks for the note about a missing approval
static void ExpectNote(const char *id, const char *code, bool want, const char *what)
{
    AppendLine(nob_temp_sprintf("%s/src/engine.c", code), nob_temp_sprintf("// %s", id));
    AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, id), "A result");
    char *out = QueueOut("finish", id, "done", NULL);
    bool said = strstr(out, nob_temp_sprintf("%s: code changed without approval\n", id)) != NULL;
    bool written = FileHas(nob_temp_sprintf("%s/%s/commit.txt", gR, id), Exactly, "code changed without approval");
    struct stat st;
    bool patch = stat(nob_temp_sprintf("%s/%s/code.patch", gR, id), &st) == 0;
    if (said == want && written == want && patch && StateIs(id, "done")) Ok("%s: %s", what, want ? "reported, in commit.txt too, nothing taken back" : "not reported");
    else Bad("%s: said %d, in commit.txt %d (want %d), code.patch %d", what, said, written, want, patch);
    free(out);
}

// Claims a new bundle, changes `file` of its map's runtime/ (NULL: gives a group of the map an id) in its work copy, lands it, and looks for the note about a
// missing approval. approved: the developer said yes to a code change first
static void ExpectMapCode(const char *id, const char *pkg, const char *file, bool approved, bool want, const char *what)
{
    MakeBundle(id, pkg);
    QueueT("claim", id, NULL);
    if (approved) {
        AppendLine(nob_temp_sprintf("%s/%s/needs-code.md", gR, id), "The map's code has to change");
        QueueT("set", id, "approval", NULL);
        QueueT("approve", id, NULL);
    }
    char *work = BundleValue(id, "claim.txt", "work ");
    const char *landedText = id;
    if (file) {
        ToolMkdirP(nob_temp_sprintf("%s/runtime", work));
        AppendLine(nob_temp_sprintf("%s/runtime/%s", work, file), nob_temp_sprintf("// %s", id));
    } else {
        // only the map text changes: the queue writes the id header that belongs to it
        const char *name = strrchr(pkg, '/') + 1;
        AppendLine(nob_temp_sprintf("%s/%s.map", work, name), "id 9901 group \"gate of the test\"");
        AppendLine(nob_temp_sprintf("%s/%s.map", work, name), "box 90 0 90 91 1 91");
        file = nob_temp_sprintf("%s_ids.h", name);
        landedText = "#define GRP_GATE_OF_THE_TEST_";
    }
    AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, id), "A result");
    char *out = QueueOut("finish", id, "done", NULL);
    bool said = strstr(out, nob_temp_sprintf("%s: code changed without approval\n", id)) != NULL;
    bool written = FileHas(nob_temp_sprintf("%s/%s/commit.txt", gR, id), Exactly, "code changed without approval");
    bool landed = FileHas(nob_temp_sprintf("%s/runtime/%s", pkg, file), Contains, landedText);
    if (said == want && written == want && landed && StateIs(id, "done")) Ok("%s: %s", what, want ? "reported, in commit.txt too" : "not reported");
    else Bad("%s: said %d, in commit.txt %d (want %d), landed %d", what, said, written, want, landed);
    free(out);
    free(work);
}

// The bundle waits for the developer
static bool AllApproval(const char **ids, size_t count)
{
    for (size_t i = 0; i < count; i++) if (!StateIs(ids[i] ? ids[i] : "", "approval")) return false;
    return true;
}

// Submits a request whose stub subagent replies NEEDS-CODE, and waits until it is in `approval`. Heap string.
static char *SubmitNeedsCode(const char *map, const char *text)
{
    char *id = Submit(map, nob_temp_sprintf("[needs-code] %s", text), NULL, 0);
    const char *ids[] = {id};
    if (!WaitFor(30, AllApproval, ids, 1)) Bad("%s is not in approval after 30 s", id ? id : "");
    return id ? id : strdup("none");
}

static void ApprovalCases(void)
{
    const char *R = gR, *L = gLog;
    char *P = RunnerPackage("approval_a"), *Q = RunnerPackage("approval_b"), *code = CodeRepository("approval-code");
    SavedEnv env[] = {
        SetEnvFor("MONOLITH_REQUESTS_DIR", gR), SetEnvFor("MONOLITH_CODE_REPO", code), SetEnvFor("MONOLITH_STUB_WORK", "3"),
        SetEnvFor("MONOLITH_CLOSE_METHOD", "signal"), SetEnvFor("MONOLITH_CLOSE_ON_EXIT", ""),
    };
    unsetenv("MONOLITH_CLOSE_ON_EXIT");     // (the default: an idle coordinator closes)
    struct stat st;

    Echo("9b. approval of a code change, the queue alone");
    RunnerFolder("approval", "direct");
    const char *N1 = "2026-01-01_000001_denied", *N2 = "2026-01-01_000002_approved", *N3 = "2026-01-01_000003_from-start";
    const char *N4 = "2026-01-01_000004_again", *N5 = "2026-01-01_000005_unasked", *N6 = "2026-01-01_000006_touched";
    MakeBundle(N1, P);
    ExpectQueue("set approval on a queued bundle", 2, N1, "queued", "set", "approval");
    QueueT("claim", N1, NULL);
    ExpectQueue("set approval without needs-code.md", 2, N1, "claimed", "set", "approval");
    ExpectQueue("approve on a claimed bundle", 2, N1, "claimed", "approve", NULL);
    ExpectQueue("deny on a claimed bundle", 2, N1, "claimed", "deny", NULL);
    ExpectApproval(N1, "none");
    AppendLine(nob_temp_sprintf("%s/%s/needs-code.md", gR, N1), "The engine has to change");
    ExpectQueue("set approval", 0, N1, "approval", "set", "approval");
    ExpectApproval(N1, "waiting");
    ExpectQueue("set claimed doesn't go around the answer", 2, N1, "approval", "set", "claimed");
    ExpectQueue("set question neither", 2, N1, "approval", "set", "question");
    ExpectQueue("deny", 0, N1, "claimed", "deny", NULL);
    ExpectApproval(N1, "denied");
    ExpectNote(N1, code, true, "code changed after a no");
    ExpectApproval(N1, "denied");

    MakeBundle(N2, P);
    QueueT("claim", N2, NULL);
    AppendLine(nob_temp_sprintf("%s/%s/needs-code.md", gR, N2), "The engine has to change");
    QueueT("set", N2, "approval", NULL);
    ExpectQueue("approve", 0, N2, "claimed", "approve", NULL);
    ExpectQueue("approve twice", 2, N2, "claimed", "approve", NULL);
    ExpectApproval(N2, "approved");
    ExpectNote(N2, code, false, "code changed after a yes");

    MakeBundle(N3, P);
    ExpectQueue("claim with another word than code", 2, N3, "queued", "claim", "now");
    ExpectQueue("claim as a code request", 0, N3, "claimed", "claim", "code");
    ExpectNote(N3, code, false, "code changed by a request for engine work");
    MakeBundle(N5, P);
    QueueT("claim", N5, NULL);
    ExpectNote(N5, code, true, "code changed and nobody was asked");

    // code of the map itself (its runtime/ folder); the generated id header isn't code somebody wrote
    ExpectMapCode("2026-01-01_000007_mapcode", P, "map.c", false, true, "the map's own code changed and nobody was asked");
    ExpectMapCode("2026-01-01_000008_mapcode-yes", P, "map.c", true, false, "the map's own code changed after a yes");
    ExpectMapCode("2026-01-01_000009_ids", P, NULL, false, false, "a group got an id: its id header landed with it");

    // a dead coordinator: back to the queue, and the earlier yes doesn't hold for the new run
    MakeBundle(N4, P);
    QueueT("claim", N4, NULL);
    AppendLine(nob_temp_sprintf("%s/%s/needs-code.md", gR, N4), "The engine has to change");
    QueueT("set", N4, "approval", NULL);
    ExpectQueue("recover, nothing changed", 0, N4, "queued", "recover", NULL);
    QueueT("claim", N4, NULL);
    if (stat(nob_temp_sprintf("%s/%s/needs-code-earlier.md", gR, N4), &st) == 0) Ok("claimed again: the earlier needs-code.md is put aside");
    else Bad("no needs-code-earlier.md");
    AppendLine(nob_temp_sprintf("%s/%s/needs-code.md", gR, N4), "The engine has to change");
    QueueT("set", N4, "approval", NULL);
    QueueT("approve", N4, NULL);
    ExpectQueue("requeue", 0, N4, "queued", "requeue", NULL);
    QueueT("claim", N4, NULL);
    ExpectApproval(N4, "none");
    ExpectQueue("requeued after a yes: it has to ask again", 2, N4, "claimed", "approve", NULL);
    ExpectNote(N4, code, true, "code changed on the strength of an earlier run's yes");
    MakeBundle(N6, P);
    QueueT("claim", N6, NULL);
    AppendLine(nob_temp_sprintf("%s/%s/needs-code.md", gR, N6), "The engine has to change");
    QueueT("set", N6, "approval", NULL);
    char *work6 = BundleValue(N6, "claim.txt", "work ");
    AppendLine(nob_temp_sprintf("%s/approval_a.map", work6), "# touched");
    ExpectQueue("recover, its copy changed: a fresh one next time", 0, N6, "queued", "recover", NULL);
    if (stat(work6, &st) != 0 && !FileHas(nob_temp_sprintf("%s/approval_a.map", P), Contains, "# touched")) Ok("its half-done edit is gone with the copy, the map never had it");
    else Bad("the half-done edit after recover (%s)", work6);
    free(work6);

    Echo("10b. approval end to end: the editor, the stub coordinator, approve, deny, cancel, recovery");
    RunnerFolder("approval", "e2e");
    const char *coordOut = strdup(nob_temp_sprintf("%s/coordinator.out", gT));
    char *id = SubmitNeedsCode(P, "approve me");
    char *hud = EditorRun("approval-hud", P);
    if (FileHas(hud, Contains, nob_temp_sprintf("monolith: request %s restored [1]: approval", id))) Ok("a restarted editor lists it as approval");
    else Bad("the restarted editor (see %s)", hud);
    if (FileHas(hud, Contains, "monolith: on exit: 1 request still queued or running, the coordinator stays open") && LockHeld())
        Ok("the editor quit: the coordinator stays open for the answer");
    else Bad("the editor's exit while an approval waits (see %s)", hud);
    free(hud);
    char *beside = Submit(Q, "[edit] beside the approval", NULL, 0);
    ExpectEnd(beside ? beside : "none", "done", "Stub coordinator:", "a newer request on another package");
    if (StateIs(id, "approval")) Ok("the approval still waits");
    else Bad("the approval is gone");

    // approved while another one runs: it waits until it is alone, and newer ones wait for it
    char *older = Submit(Q, "runs when the yes comes", NULL, 0);
    const char *olderIds[] = {older};
    if (!WaitFor(20, AllClaimed, olderIds, 1)) Bad("not claimed");
    AppendLine(nob_temp_sprintf("%s/%s/stub-approve", gR, id), "yes");
    if (!WaitText(coordOut, nob_temp_sprintf(" approved %s", id), 10)) Bad("not approved (see %s)", coordOut);
    char *newer = Submit(Q, "newer than the yes", NULL, 0);
    const char *three[] = {id, older, newer};
    if (!WaitFor(60, AllFinal, three, 3)) Bad("not finished after 60 s");
    Show(three, 3);
    char *text = Slurp(coordOut);
    const char *end = strstr(text, nob_temp_sprintf(" end %s", older ? older : "?")), *resume = strstr(text, nob_temp_sprintf(" resume %s [code]", id));
    if (end && resume && end < resume && Overlap(id, newer) == 1) Ok("approved: went on once it was alone, the newer request after it");
    else Bad("the order around the approved request (see %s)", coordOut);
    free(text);
    if (StateIs(id, "done") && stat(nob_temp_sprintf("%s/%s/code.patch", gR, id), &st) == 0 &&
        !FileHas(nob_temp_sprintf("%s/%s/commit.txt", gR, id), Contains, "without approval"))
        Ok("it changed the code: code.patch, no note");
    else Bad("the approved request's end (see %s/%s)", gR, id);
    free(id);

    // two approved at the same time: one after the other, neither waits for the other for ever
    char *y1 = SubmitNeedsCode(P, "first of two"), *y2 = SubmitNeedsCode(Q, "second of two");
    AppendLine(nob_temp_sprintf("%s/%s/stub-approve", gR, y1), "yes");
    AppendLine(nob_temp_sprintf("%s/%s/stub-approve", gR, y2), "yes");
    const char *both[] = {y1, y2};
    bool ended = WaitFor(30, AllFinal, both, 2);
    text = Slurp(coordOut);
    end = strstr(text, nob_temp_sprintf(" end %s", y1));
    resume = strstr(text, nob_temp_sprintf(" resume %s [code]", y2));
    if (ended && end && resume && end < resume) Ok("two approved code requests: the older one ran, then the other");
    else Bad("two approved code requests (ended %d; see %s)", ended, coordOut);
    free(text);
    free(y1);
    free(y2);

    id = SubmitNeedsCode(P, "deny me");
    AppendLine(nob_temp_sprintf("%s/%s/stub-deny", gR, id), "no");
    ExpectEnd(id, "done", "Not done: the change of src/engine.c", "denied");
    if (stat(nob_temp_sprintf("%s/%s/code.patch", gR, id), &st) != 0) Ok("no code.patch");
    else Bad("a denied request has a code.patch");
    free(id);

    // CTRL+K n in the editor while it waits
    const char *cancelFlags[] = {"--submit-wait", "10", "--close-submitted"};
    id = Submit(P, "[needs-code] cancel me", cancelFlags, 3);
    ExpectEnd(id ? id : "none", "cancelled", "Cancelled by the developer while running", "CTRL+K n during the approval");
    const char *submitOut = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
    if (FileHas(submitOut, Contains, nob_temp_sprintf("request %s: claimed -> approval", id ? id : ""))) Ok("the running editor saw claimed -> approval before it");
    else Bad("the editor didn't see the approval (see %s)", submitOut);
    free((char *)submitOut);
    free(id);

    // the coordinator dies while it waits: the next start puts it back, and it asks again
    id = SubmitNeedsCode(P, "outlive the coordinator");
    char *group = LastGroup();
    if (!KillGroup(group) || !WaitFor(10, LockFree, NULL, 0)) Bad("the coordinator's group %s was not killed", group);
    bool waits = StateIs(id, "approval");
    free(Submit(Q, "starts the next coordinator", NULL, 0));
    const char *ids[] = {id};
    bool again = WaitText(gLog, nob_temp_sprintf("requeued %s", id), 10) && WaitFor(30, AllApproval, ids, 1);
    if (waits && again) Ok("killed during the approval: requeued by the next one, and it asks again");
    else Bad("after the kill: still approval %d, requeued and asked again %d (see %s)", waits, again, gLog);
    AppendLine(nob_temp_sprintf("%s/%s/stub-deny", gR, id), "no");
    ExpectEnd(id, "done", "Not done:", "then denied");
    free(id);
    free(group);
    group = LastGroup();
    KillGroup(group);
    WaitFor(10, LockFree, NULL, 0);
    free(group);
    free(beside);
    free(older);
    free(newer);
    free((char *)coordOut);
    for (size_t i = NOB_ARRAY_LEN(env); i > 0; i--) RestoreEnv(env[i - 1]);
    free(P);
    free(Q);
    free(code);
    gR = R;
    gLog = L;
}

// #endregion

// #region The chat session (docs/request-queue.md section 5c): watch, answer, chat-approve / chat-deny, cancel,
// pause and resume, with the stub coordinator and the request runner

// "  ok: <text>" or "  FAIL: <text>" by the condition.
NOB_PRINTF_FORMAT(2, 3) static void Expect(bool good, const char *fmt, ...)
{
    va_list arg_ptr;
    char *text = NULL;
    va_start(arg_ptr, fmt);
    if (vasprintf(&text, fmt, arg_ptr) < 0) text = NULL;
    va_end(arg_ptr);
    if (good) Ok("%s", text ? text : "");
    else Bad("%s", text ? text : "");
    free(text);
}

// request-queue with the words (NULL-terminated): its stdout and stderr as a heap string, its exit status in
// *status. The text is appended to <scratch>/queue-direct.out too.
static char *QueueRun(int *status, const char *first, ...)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, ToolProgram("request-queue"));
    va_list ap;
    va_start(ap, first);
    for (const char *a = first; a; a = va_arg(ap, const char *)) nob_cmd_append(&cmd, a);
    va_end(ap);
    Nob_String_Builder out = {0};
    int st = ToolCapture(&cmd, &out, (ToolIo){.errToOut = true});
    nob_cmd_free(cmd);
    nob_sb_append_null(&out);
    AppendLine(nob_temp_sprintf("%s/queue-direct.out", gT), out.items);
    if (status) *status = st;
    return out.items;
}

// request-queue in the background with the words; its output goes to the file `out`. Returns its pid.
static pid_t QueueBg(const char *out, const char *first, ...)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, ToolProgram("request-queue"));
    va_list ap;
    va_start(ap, first);
    for (const char *a = first; a; a = va_arg(ap, const char *)) nob_cmd_append(&cmd, a);
    va_end(ap);
    nob_cmd_append(&cmd, NULL);
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) ToolDie(1, "fork: %s", strerror(errno));     // (never a kill(-1) below)
    if (pid == 0) {
        int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        execv(cmd.items[0], (char *const *)cmd.items);
        _exit(127);
    }
    nob_cmd_free(cmd);
    return pid;
}

// Waits for a background run; its exit status
static int EndBg(pid_t pid)
{
    int status = 0;
    waitpid(pid, &status, 0);
    return ToolStatus(status);
}

// The stub coordinator, started by the test itself (no editor): its output appended to `out`; own process group
static pid_t StartStub(const char *out)
{
    const char *stub = ToolProgram("stub-coordinator");
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(out, O_WRONLY | O_CREAT | O_APPEND, 0666);
        setpgid(0, 0);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        execl(stub, stub, (char *)NULL);
        _exit(127);
    }
    setpgid(pid, pid);
    return pid;
}

// Ends it and its workers
static void StopStub(pid_t pid)
{
    kill(-pid, SIGTERM);
    waitpid(pid, NULL, 0);
}

// A queued bundle as the chat session's submit leaves one (`fromChat`: with the top-level line `  "from": "chat",`
// after "format") or the editor's, with this prompt (the stub's markers) on this package. `state`: the state file.
static void ChatBundle(const char *id, const char *pkg, const char *prompt, bool fromChat, const char *extraLine)
{
    const char *dir = nob_temp_sprintf("%s/%s", gR, id);
    ToolMkdirP(dir);
    AppendLine(nob_temp_sprintf("%s/request.json", dir),
               nob_temp_sprintf("{\n  \"format\": 11,\n%s%s  \"prompt\": \"%s\",\n  \"package\": \"%s\",\n}", fromChat ? "  \"from\": \"chat\",\n" : "",
                                extraLine ? extraLine : "", prompt, pkg));
    AppendLine(nob_temp_sprintf("%s/state", dir), "queued 2026-01-01T00:00:00 game");
}

// A file of bytes in the scratch folder for the chat's text files. Heap string (its path).
static char *ChatFile(const char *name, const char *bytes, size_t len)
{
    char *dir = strdup(nob_temp_sprintf("%s/chat-files", gT)), *path = strdup(nob_temp_sprintf("%s/%s", dir, name));
    ToolMkdirP(dir);
    FILE *f = fopen(path, "wb");
    if (f) {
        if (fwrite(bytes, 1, len, f) != len || fclose(f) != 0) ToolErr("%s: %s", path, strerror(errno));
    }
    free(dir);
    return path;
}

static bool Exists(const char *id, const char *name)
{
    struct stat st;
    return stat(nob_temp_sprintf("%s/%s/%s", gR, id, name), &st) == 0;
}

// Polls until the bundle has this state
static bool WaitState(const char *id, const char *state, int seconds)
{
    for (time_t t0 = time(NULL); time(NULL) - t0 < seconds; Sleep(0.1)) if (StateIs(id, state)) return true;
    return StateIs(id, state);
}

// The listing's row of the bundle contains the words
static bool RowHas(const char *id, const char *words)
{
    char *out = QueueRun(NULL, "list", "--all", NULL), *row = LastLineWith(out, id);
    bool has = strstr(row, words) != NULL;
    free(row);
    free(out);
    return has;
}

// A bundle in `question` (a question.md of its own), `approval` (a needs-code.md), or any final state
static void BundleIn(const char *id, const char *pkg, const char *state)
{
    ChatBundle(id, pkg, "test", false, NULL);
    if (strcmp(state, "queued") == 0) return;
    QueueT("claim", id, NULL);
    if (strcmp(state, "claimed") == 0) return;
    if (strcmp(state, "question") == 0) {
        AppendLine(nob_temp_sprintf("%s/%s/question.md", gR, id), "Which one?");
        QueueT("set", id, "question", NULL);
    } else if (strcmp(state, "approval") == 0) {
        AppendLine(nob_temp_sprintf("%s/%s/needs-code.md", gR, id), "The engine has to change");
        QueueT("set", id, "approval", NULL);
    } else {
        if (strcmp(state, "done") == 0) AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, id), "Stub result");
        QueueT("finish", id, state, NULL);
    }
}

static void ChatWatch(const char *A, const char *B)
{
    Echo("13.1 `watch` beside the coordinator's `wait`: neither loses an event");
    RunnerFolder("chat", "watch");
    const char *W1 = "2026-01-01_000001_w1", *W2 = "2026-01-01_000002_w2", *W3 = "2026-01-01_000003_w3", *W4 = "2026-01-01_000004_w4";
    const char *outWatch = nob_temp_sprintf("%s/bg-watch.out", gT), *outWait = nob_temp_sprintf("%s/bg-wait.out", gT);
    int status;
    ChatBundle(W1, A, "test w1", true, NULL);
    free(QueueRun(NULL, "start", NULL));
    // the first run only records the states, then blocks
    char *out = QueueRun(&status, "watch", "--timeout", "1", NULL);
    char *seenText = Slurp(nob_temp_sprintf("%s/.chat/seen", gR));
    Expect(status == 3 && strcmp(out, "change: none (timeout)\n") == 0 && strcmp(seenText, nob_temp_sprintf("%s queued\n", W1)) == 0,
           "watch, first run: records \"%s queued\" without reporting, then --timeout: exit %d \"change: none (timeout)\"", W1, status);
    free(out);
    free(seenText);

    // both running; a new bundle: each reports it, and watch leaves .coordinator/seen alone
    char *before = Slurp(nob_temp_sprintf("%s/.coordinator/seen", gR));
    pid_t pw = QueueBg(outWatch, "watch", "--timeout", "20", NULL), pq = QueueBg(outWait, "wait", "--timeout", "20", NULL);
    Sleep(1.5);
    ChatBundle(W2, B, "test w2", true, NULL);
    int sw = EndBg(pw), sq = EndBg(pq);
    char *gotW = Slurp(outWatch), *gotQ = Slurp(outWait), *after = Slurp(nob_temp_sprintf("%s/.coordinator/seen", gR));
    const char *wantW = nob_temp_sprintf("change: %s new -> queued\n--- queue\n", W2), *wantQ = nob_temp_sprintf("event: queued %s\n--- queue\n", W2);
    Expect(sw == 0 && strncmp(gotW, wantW, strlen(wantW)) == 0, "both running, a new request: watch says \"change: <id> new -> queued\", then the queue");
    Expect(sq == 0 && strncmp(gotQ, wantQ, strlen(wantQ)) == 0, "... and wait reports \"event: queued <id>\" as well");
    Expect(strcmp(after, nob_temp_sprintf("%squeued %s\n", before, W2)) == 0, ".coordinator/seen holds only wait's own line: watch never writes it");
    free(gotW);
    free(gotQ);
    free(before);
    free(after);

    // each consumes its own record: one's report takes nothing from the other, in either order
    ChatBundle(W3, A, "test w3", true, NULL);
    out = QueueRun(&status, "wait", "--timeout", "10", NULL);
    bool first = status == 0 && strstr(out, nob_temp_sprintf("event: queued %s\n", W3));
    free(out);
    out = QueueRun(&status, "watch", "--timeout", "10", NULL);
    Expect(first && status == 0 && strstr(out, nob_temp_sprintf("change: %s new -> queued\n", W3)),
           "wait reported a new request first: watch still reports it");
    free(out);
    ChatBundle(W4, B, "test w4", true, NULL);
    out = QueueRun(&status, "watch", "--timeout", "10", NULL);
    first = status == 0 && strstr(out, nob_temp_sprintf("change: %s new -> queued\n", W4));
    free(out);
    out = QueueRun(&status, "wait", "--timeout", "10", NULL);
    Expect(first && status == 0 && strstr(out, nob_temp_sprintf("event: queued %s\n", W4)), "watch reported a new request first: wait still reports it");
    free(out);

    // only state changes: a cancel file is wait's, a claim is watch's
    QueueT("cancel", W3, NULL);
    out = QueueRun(&status, "wait", "--timeout", "10", NULL);
    bool cancelSeen = status == 0 && strstr(out, nob_temp_sprintf("event: cancel %s\n", W3));
    free(out);
    out = QueueRun(&status, "watch", "--timeout", "2", NULL);
    Expect(cancelSeen && status == 3, "a cancel file is a `wait` event and no state change: watch stays silent (exit %d)", status);
    free(out);
    QueueT("claim", W3, NULL);
    out = QueueRun(&status, "watch", "--timeout", "10", NULL);
    Expect(status == 0 && strstr(out, nob_temp_sprintf("change: %s queued -> claimed\n", W3)) && strstr(out, "--- queue\n"),
           "claimed: \"change: <id> queued -> claimed\"");
    free(out);
    out = QueueRun(&status, "wait", "--timeout", "2", NULL);
    Expect(status == 3, "the claim is no event of wait (exit %d)", status);
    free(out);

    // a bundle folder without `state` isn't reported, until it has one
    const char *half = nob_temp_sprintf("%s/2026-01-01_000005_half", gR);
    ToolMkdirP(half);
    AppendLine(nob_temp_sprintf("%s/request.json", half), "{}");
    out = QueueRun(&status, "watch", "--timeout", "2", NULL);
    Expect(status == 3, "a bundle without state isn't reported (exit %d)", status);
    free(out);
    AppendLine(nob_temp_sprintf("%s/state", half), "queued 2026-01-01T00:00:00 game");
    out = QueueRun(&status, "watch", "--timeout", "10", NULL);
    Expect(status == 0 && strstr(out, "change: 2026-01-01_000005_half new -> queued\n"), "... once it has one: new -> queued");
    free(out);

    // watch writes nothing under .coordinator/ (not even the folder), and no .tmp is left in .chat
    free((char *)gR);
    gR = strdup(nob_temp_sprintf("%s/requests-chat-nocoord", gT));
    ToolMkdirP(gR);
    setenv("MONOLITH_REQUESTS_DIR", gR, 1);
    struct stat st;
    ChatBundle("2026-01-01_000001_x", A, "test", true, NULL);
    out = QueueRun(&status, "watch", "--timeout", "1", NULL);
    Expect(status == 3 && stat(nob_temp_sprintf("%s/.coordinator", gR), &st) != 0 && stat(nob_temp_sprintf("%s/.chat/seen", gR), &st) == 0 &&
               stat(nob_temp_sprintf("%s/.chat/seen.tmp", gR), &st) != 0,
           "watch makes no .coordinator folder; only .chat/seen is written");
    free(out);
}

static void ChatAnswer(const char *A, const char *B)
{
    Echo("13.2 `answer`: refused unless the bundle is in question; valid text only; the event and the renames");
    RunnerFolder("chat", "answer");
    int status;
    free(QueueRun(&status, "start", NULL));
    const char *states[] = {"queued", "claimed", "approval", "done", "failed", "cancelled"};
    char *ok = ChatFile("answer-ok.txt", "left\nright \xc3\xbc\n", 14);
    for (size_t i = 0; i < NOB_ARRAY_LEN(states); i++) {
        const char *id = nob_temp_sprintf("2026-01-01_0000%02zu_%s", i + 1, states[i]);
        BundleIn(id, A, states[i]);
        char *out = QueueRun(&status, "answer", id, ok, NULL);
        Expect(status == 2 && !Exists(id, "answer.md") && strstr(out, "not waiting for an answer"), "answer on a bundle in %s: refused (exit %d), nothing written", states[i], status);
        free(out);
    }
    const char *Q = "2026-01-01_000010_q";
    BundleIn(Q, B, "question");
    free(QueueRun(&status, "wait", "--timeout", "3", NULL));     // (the events of the bundles made so far)
    // the text: empty, blank, not UTF-8, over 64 KiB, missing: refused, and never printed
    char *big = malloc(65537);
    memset(big, 'a', 65537);
    char *empty = ChatFile("a-empty.txt", "", 0), *blank = ChatFile("a-blank.txt", " \t\n \n", 5);
    char *bad1 = ChatFile("a-bad1.txt", "SECRETTEXT\xff", 11), *bad2 = ChatFile("a-bad2.txt", "SECRETTEXT\xc0\x80", 12);
    char *bad3 = ChatFile("a-bad3.txt", "SECRETTEXT\xed\xa0\x80", 13), *huge = ChatFile("a-huge.txt", big, 65537);
    const char *refused[] = {"empty", "only blanks", "not UTF-8 (a stray byte)", "not UTF-8 (an overlong form)", "not UTF-8 (a surrogate)", "over 64 KiB", "a missing file"};
    const char *paths[] = {empty, blank, bad1, bad2, bad3, huge, "/no/such/file"};
    for (size_t i = 0; i < NOB_ARRAY_LEN(paths); i++) {
        char *out = QueueRun(&status, "answer", Q, paths[i], NULL);
        Expect(status == 2 && !Exists(Q, "answer.md") && !strstr(out, "SECRETTEXT") && !strstr(out, "aaaa"), "answer with a text that is %s: refused (exit %d), nothing written, the text not printed",
               refused[i], status);
        free(out);
    }
    char *none = QueueRun(&status, "answer", Q, NULL);
    Expect(status == 2, "answer without a file: exit %d", status);
    free(none);
    // a good one, then exactly 64 KiB, then a replacement
    char *out = QueueRun(&status, "answer", Q, ok, NULL);
    char *written = Slurp(nob_temp_sprintf("%s/%s/answer.md", gR, Q));
    Expect(status == 0 && strcmp(written, "from: chat\nleft\nright \xc3\xbc\n") == 0 && StateIs(Q, "question"), "answer: answer.md is \"from: chat\", then the text; the state is still question");
    free(written);
    free(out);
    Expect(RowHas(Q, " approval=none answer=yes decision=none work="), "list: answer=yes (after approval=)");
    char *event = QueueRun(&status, "wait", "--timeout", "5", NULL);
    Expect(status == 0 && strstr(event, nob_temp_sprintf("event: answer %s\n--- queue\n", Q)), "wait: \"event: answer <id>\"");
    free(event);
    event = QueueRun(&status, "wait", "--timeout", "2", NULL);
    Expect(status == 3, "... once (the second wait runs out: exit %d)", status);
    free(event);
    Sleep(0.1);
    char *exact = ChatFile("a-exact.txt", big, 65536);
    free(QueueRun(&status, "answer", Q, exact, NULL));
    written = Slurp(nob_temp_sprintf("%s/%s/answer.md", gR, Q));
    Expect(status == 0 && strlen(written) == 11 + 65536 + 1, "exactly 64 KiB is accepted, and a second answer replaces the first");
    free(written);
    event = QueueRun(&status, "wait", "--timeout", "5", NULL);
    Expect(status == 0 && strstr(event, nob_temp_sprintf("event: answer %s\n", Q)), "the replacement is an event of its own");
    free(event);
    // the renames: set claimed leaves it, the next question sets it aside
    QueueT("set", Q, "claimed", NULL);
    Expect(Exists(Q, "answer.md") && RowHas(Q, " answer=no "), "back in claimed: answer.md is still there, list says answer=no (only a question has an answer)");
    QueueT("set", Q, "question", NULL);
    Expect(!Exists(Q, "answer.md") && Exists(Q, "answer-earlier.md"), "the next `set question` renames it to answer-earlier.md");
    event = QueueRun(&status, "wait", "--timeout", "2", NULL);
    Expect(status == 3, "... and it is no event (exit %d)", status);
    free(event);
    // an organize bundle with no question.md has nothing to answer
    const char *O = "2026-01-01_000011_org";
    char *alone = RunnerPackage("chat_organize");       // (an organize request waits for the others on its package)
    ChatBundle(O, alone, "test", false, "  \"kind\": \"organize\",\n");
    free(alone);
    QueueT("claim", O, NULL);
    QueueT("set", O, "question", NULL);
    free(QueueRun(&status, "answer", O, ok, NULL));
    bool refusedOrg = status == 2 && !Exists(O, "answer.md");
    AppendLine(nob_temp_sprintf("%s/%s/question.md", gR, O), "May I split it?");
    free(QueueRun(&status, "answer", O, ok, NULL));
    Expect(refusedOrg && status == 0 && Exists(O, "answer.md"), "an organize bundle: refused without a question.md, answered with one");
    free(big);
    free(ok);
    free(empty);
    free(blank);
    free(bad1);
    free(bad2);
    free(bad3);
    free(huge);
    free(exact);
}

static void ChatDecision(const char *A)
{
    Echo("13.3 `chat-approve` / `chat-deny`: refused unless the bundle is in approval; decision.md, the event and the renames");
    RunnerFolder("chat", "decision");
    int status;
    free(QueueRun(&status, "start", NULL));
    const char *states[] = {"queued", "claimed", "question", "done", "failed", "cancelled"};
    char *words = ChatFile("d-words.txt", "not now \xc3\xbc\nsecond line\n", 23);
    for (size_t i = 0; i < NOB_ARRAY_LEN(states); i++) {
        const char *id = nob_temp_sprintf("2026-01-01_0000%02zu_%s", i + 1, states[i]);
        BundleIn(id, A, states[i]);
        char *yes = QueueRun(&status, "chat-approve", id, NULL);
        int s1 = status;
        char *no = QueueRun(&status, "chat-deny", id, words, NULL);
        Expect(s1 == 2 && status == 2 && !Exists(id, "decision.md") && strstr(yes, "not waiting for approval") && strstr(no, "not waiting for approval"),
               "chat-approve and chat-deny on a bundle in %s: refused (exit %d, %d), nothing written", states[i], s1, status);
        free(yes);
        free(no);
    }
    const char *D = "2026-01-01_000010_d";
    BundleIn(D, A, "approval");
    free(QueueRun(&status, "wait", "--timeout", "3", NULL));     // (the events of the bundles made so far)
    char *bad = ChatFile("d-bad.txt", "SECRETTEXT\xff", 11);
    char *out = QueueRun(&status, "chat-deny", D, bad, NULL);
    Expect(status == 2 && !Exists(D, "decision.md") && !strstr(out, "SECRETTEXT"), "chat-deny with text that is not UTF-8: refused (exit %d), not printed", status);
    free(out);
    free(QueueRun(&status, "chat-deny", D, "/no/such/file", NULL));
    Expect(status == 2 && !Exists(D, "decision.md"), "chat-deny with a missing file: refused (exit %d)", status);
    free(QueueRun(&status, "chat-approve", D, NULL));
    char *text = Slurp(nob_temp_sprintf("%s/%s/decision.md", gR, D));
    Expect(status == 0 && strcmp(text, "from: chat\napproved\n") == 0 && StateIs(D, "approval"), "chat-approve: decision.md = \"from: chat\", \"approved\"; the state is still approval");
    free(text);
    Expect(RowHas(D, " approval=waiting answer=no decision=approved work="), "list: decision=approved (after answer=)");
    out = QueueRun(&status, "wait", "--timeout", "5", NULL);
    Expect(status == 0 && strstr(out, nob_temp_sprintf("event: decision %s\n--- queue\n", D)), "wait: \"event: decision <id>\"");
    free(out);
    out = QueueRun(&status, "wait", "--timeout", "2", NULL);
    Expect(status == 3, "... once (exit %d)", status);
    free(out);
    Sleep(0.1);
    free(QueueRun(&status, "chat-deny", D, words, NULL));
    text = Slurp(nob_temp_sprintf("%s/%s/decision.md", gR, D));
    Expect(status == 0 && strcmp(text, "from: chat\ndenied\nnot now \xc3\xbc\nsecond line\n") == 0 && RowHas(D, " decision=denied work="),
           "chat-deny with words: line 2 denied, the words below it; a later one replaces the earlier; list: decision=denied");
    free(text);
    out = QueueRun(&status, "wait", "--timeout", "5", NULL);
    Expect(status == 0 && strstr(out, nob_temp_sprintf("event: decision %s\n", D)), "... the replacement is an event of its own");
    free(out);
    free(QueueRun(&status, "chat-deny", D, NULL));
    text = Slurp(nob_temp_sprintf("%s/%s/decision.md", gR, D));
    Expect(status == 0 && strcmp(text, "from: chat\ndenied\n") == 0, "chat-deny without a file: just the word");
    free(text);
    // any other line 2 is no decision
    FILE *f = fopen(nob_temp_sprintf("%s/%s/decision.md", gR, D), "wb");
    if (f) {
        fputs("from: chat\nmaybe\n", f);
        fclose(f);
    }
    out = QueueRun(&status, "wait", "--timeout", "2", NULL);
    Expect(status == 3 && RowHas(D, " decision=none work="), "a decision.md whose line 2 is neither word: decision=none, no event");
    free(out);
    // applied by the coordinator (approve): the file stays but means nothing; the next approval sets it aside
    free(QueueRun(&status, "chat-approve", D, NULL));
    QueueT("approve", D, NULL);
    Expect(StateIs(D, "claimed") && Exists(D, "decision.md") && RowHas(D, " decision=none work="), "after `approve`: claimed; decision.md stays, list says decision=none");
    AppendLine(nob_temp_sprintf("%s/%s/needs-code.md", gR, D), "Again");
    QueueT("set", D, "approval", NULL);
    Expect(StateIs(D, "approval") && !Exists(D, "decision.md") && Exists(D, "decision-earlier.md"), "`set approval` renames the old decision.md to decision-earlier.md");
    // a claim does too
    free(QueueRun(&status, "chat-approve", D, NULL));
    QueueT("requeue", D, NULL);
    QueueT("claim", D, NULL);
    Expect(StateIs(D, "claimed") && !Exists(D, "decision.md") && Exists(D, "decision-earlier.md"), "`claim` renames an old decision.md to decision-earlier.md too");
    free(words);
    free(bad);
}

static void ChatEndToEnd(const char *A, const char *B, const char *C)
{
    Echo("13.4 an answer and a decision, end to end with the stub coordinator");
    RunnerFolder("chat", "e2e");
    const char *outS = nob_temp_sprintf("%s/stub-chat-e2e.out", gT);
    SavedEnv work = SetEnvFor("MONOLITH_STUB_WORK", "1.5");
    int status;
    const char *E1 = "2026-01-01_000001_e1", *E2 = "2026-01-01_000002_e2", *E3 = "2026-01-01_000003_e3";
    ChatBundle(E1, A, "[question] which one", true, NULL);
    ChatBundle(E2, B, "[needs-code] engine change", true, NULL);
    ChatBundle(E3, C, "[needs-code] another engine change", true, NULL);
    pid_t stub = StartStub(outS);
    Expect(WaitState(E1, "question", 30) && WaitState(E2, "approval", 30) && WaitState(E3, "approval", 30), "a question and two code changes wait");
    // refused in every other state
    char *a = ChatFile("e-answer.txt", "B, please", 9), *w = ChatFile("e-words.txt", "not this one", 12);
    free(QueueRun(&status, "answer", E2, a, NULL));
    int s1 = status;
    free(QueueRun(&status, "chat-approve", E1, NULL));
    Expect(s1 == 2 && status == 2 && !Exists(E2, "answer.md") && !Exists(E1, "decision.md"), "answer on an approval bundle and chat-approve on a question bundle: refused");
    free(QueueRun(&status, "answer", E1, a, NULL));
    bool relayed = WaitState(E1, "done", 30);
    Expect(status == 0 && relayed && WaitText(outS, nob_temp_sprintf("answered %s", E1), 5), "answer: the stub coordinator sets it claimed, the worker goes on: done");
    free(QueueRun(&status, "answer", E1, a, NULL));
    Expect(status == 2, "answer on the finished bundle: refused (exit %d)", status);
    free(QueueRun(&status, "chat-deny", E3, w, NULL));
    bool denied = WaitState(E3, "done", 30);
    char *result = Head1(nob_temp_sprintf("%s/%s/result.md", gR, E3));
    Expect(status == 0 && denied && strstr(result, "Not done:") && WaitText(outS, nob_temp_sprintf("denied %s", E3), 5) &&
               FileHas(nob_temp_sprintf("%s/%s/approval", gR, E3), StartsWith, "denied "),
           "chat-deny: the coordinator denies it (approval file: denied), the worker ends \"%s\"", result);
    free(result);
    free(QueueRun(&status, "chat-approve", E2, NULL));
    bool approved = WaitState(E2, "done", 40);
    struct stat st;
    Expect(status == 0 && approved && WaitText(outS, nob_temp_sprintf("approved %s", E2), 5) && WaitText(outS, nob_temp_sprintf("resume %s [code]", E2), 5) &&
               FileHas(nob_temp_sprintf("%s/%s/approval", gR, E2), StartsWith, "approved ") && stat(nob_temp_sprintf("%s/%s/code.patch", gR, E2), &st) == 0,
           "chat-approve: approved by the coordinator, it went on alone and is done, code.patch is there");
    StopStub(stub);
    free(a);
    free(w);
    RestoreEnv(work);
}

static void ChatCancel(const char *A, const char *B)
{
    Echo("13.5 `cancel` is the editor's cancel file: queued and claimed bundles");
    RunnerFolder("chat", "cancel");
    const char *outS = nob_temp_sprintf("%s/stub-chat-cancel.out", gT);
    SavedEnv work = SetEnvFor("MONOLITH_STUB_WORK", "20");
    int status;
    const char *K1 = "2026-01-01_000001_k1", *K2 = "2026-01-01_000002_k2", *K3 = "2026-01-01_000003_k3", *K4 = "2026-01-01_000004_k4";
    const char *K5 = "2026-01-01_000005_k5";
    // (K2, marked @after, waits for K1 on map A, K4 for K3 on map B)
    ChatBundle(K1, A, "test k1", true, NULL);
    ChatBundle(K2, A, "test k2", true, "  \"afterOlder\": true,\n");
    ChatBundle(K3, B, "test k3", false, NULL);
    ChatBundle(K4, B, "test k4", false, "  \"afterOlder\": true,\n");
    ChatBundle(K5, B, "test k5", true, NULL);
    char *out = QueueRun(&status, "cancel", K5, NULL);
    char *line = Slurp(nob_temp_sprintf("%s/%s/cancel", gR, K5));
    char *stamp = strdup(line);
    Expect(status == 0 && strlen(line) == 20 && line[10] == 'T' && line[19] == '\n', "cancel: <id>/cancel is one line, the time (\"%.19s\"), as the editor's CTRL+K writes it", line);
    free(out);
    Sleep(1.1);
    out = QueueRun(&status, "cancel", K5, NULL);
    free(line);
    line = Slurp(nob_temp_sprintf("%s/%s/cancel", gR, K5));
    Expect(status == 0 && strcmp(line, stamp) == 0 && strstr(out, "already asked"), "a second cancel changes nothing (exit %d)", status);
    free(out);
    free(line);
    free(stamp);
    pid_t stub = StartStub(outS);
    const char *run[] = {K1, K3};
    Expect(WaitFor(30, AllClaimed, run, 2) && StateIs(K2, "queued") && StateIs(K4, "queued"), "two claimed, the other two (@after) queued behind them on their packages");
    free(QueueRun(&status, "cancel", K2, NULL));     // the queue tool: a queued bundle
    int s2 = status;
    AppendLine(nob_temp_sprintf("%s/%s/cancel", gR, K4), "2026-01-01T00:00:00");   // the editor's file
    free(QueueRun(&status, "cancel", K1, NULL));     // a claimed bundle
    int s1 = status;
    AppendLine(nob_temp_sprintf("%s/%s/cancel", gR, K3), "2026-01-01T00:00:00");
    const char *all[] = {K1, K2, K3, K4, K5};
    Expect(WaitFor(40, AllFinal, all, 5) && s1 == 0 && s2 == 0, "every cancelled bundle is finished");
    const char *pairs[][2] = {{K1, K3}, {K2, K4}};
    const char *what[] = {"claimed (the queue tool's cancel, the editor's file)", "queued (the queue tool's cancel, the editor's file)"};
    for (int i = 0; i < 2; i++) {
        char *r1 = Head1(nob_temp_sprintf("%s/%s/result.md", gR, pairs[i][0])), *r2 = Head1(nob_temp_sprintf("%s/%s/result.md", gR, pairs[i][1]));
        char *s1w = StateOf(pairs[i][0]), *s2w = StateOf(pairs[i][1]);
        Expect(strcmp(r1, r2) == 0 && strcmp(s1w, "cancelled") == 0 && strcmp(s2w, "cancelled") == 0, "%s: both \"%s\", the same result \"%s\"", what[i], s1w, r1);
        free(r1);
        free(r2);
        free(s1w);
        free(s2w);
    }
    Expect(WaitText(outS, nob_temp_sprintf("cancelled %s (queued)", K2), 5) && WaitText(outS, nob_temp_sprintf("cancelled %s", K1), 5), "the coordinator's own lines are the same for both kinds");
    free(QueueRun(&status, "cancel", K1, NULL));
    Expect(status == 2, "cancel on a finished bundle: refused (exit %d)", status);
    StopStub(stub);
    RestoreEnv(work);
}

// The first number of a bundle's run interval in the queue log (its claim, seconds of the day), -1 when it never ran
static double ClaimTime(const char *id)
{
    char *in = Interval(id);
    double t = in[0] == '?' ? -1 : strtod(in, NULL);
    free(in);
    return t;
}

static void ChatPause(const char *A, const char *B)
{
    Echo("13.6 `pause` and `resume`: the file, the listing, wait's events, the stub coordinator");
    RunnerFolder("chat", "pause-direct");
    int status;
    free(QueueRun(&status, "start", NULL));
    char *out = QueueRun(&status, "list", NULL);
    Expect(strncmp(out, "paused=yes", 10) != 0, "list has no paused= line while the queue isn't paused");
    free(out);
    free(QueueRun(&status, "pause", NULL));
    char *file = Slurp(nob_temp_sprintf("%s/.coordinator/pause", gR));
    out = QueueRun(&status, "list", NULL);
    const char *since = strchr(file, ' ');
    const char *wantLine = nob_temp_sprintf("paused=yes (since %.19s)\n", since ? since + 1 : "?");
    Expect(strncmp(file, "paused ", 7) == 0 && strncmp(out, wantLine, strlen(wantLine)) == 0,
           "pause: .coordinator/pause says \"paused <time>\"; list's first line is \"paused=yes (since <time>)\"");
    free(out);
    out = QueueRun(&status, "wait", "--timeout", "5", NULL);
    Expect(status == 0 && strstr(out, "event: pause\n--- queue\npaused=yes (since "), "wait: \"event: pause\", and the listing says paused");
    free(out);
    out = QueueRun(&status, "wait", "--timeout", "2", NULL);
    Expect(status == 3, "... once (exit %d)", status);
    free(out);
    free(QueueRun(&status, "pause", NULL));
    char *again = Slurp(nob_temp_sprintf("%s/.coordinator/pause", gR));
    Expect(strcmp(again, file) == 0, "a second pause changes nothing");
    free(again);
    free(file);
    free(QueueRun(&status, "resume", NULL));
    file = Slurp(nob_temp_sprintf("%s/.coordinator/pause", gR));
    out = QueueRun(&status, "wait", "--timeout", "5", NULL);
    Expect(strncmp(file, "resumed ", 8) == 0 && status == 0 && strstr(out, "event: resume\n--- queue\n") && !strstr(out, "paused=yes"), "resume: \"resumed <time>\", \"event: resume\", no paused= line any more");
    free(out);
    free(file);
    free(QueueRun(&status, "pause", NULL));
    free(QueueRun(&status, "start", NULL));
    out = QueueRun(&status, "wait", "--timeout", "2", NULL);
    Expect(status == 3, "a new coordinator's `start` knows the pause line: no event for it (exit %d)", status);
    free(out);
    free(QueueRun(&status, "resume", NULL));

    // the stub coordinator: a running request goes on, a new one waits for `resume`
    RunnerFolder("chat", "pause-stub");
    const char *outS = nob_temp_sprintf("%s/stub-chat-pause.out", gT);
    SavedEnv work = SetEnvFor("MONOLITH_STUB_WORK", "3");
    const char *P1 = "2026-01-01_000001_p1", *P2 = "2026-01-01_000002_p2", *P3 = "2026-01-01_000003_p3";
    ChatBundle(P1, A, "test p1", false, NULL);
    pid_t stub = StartStub(outS);
    Expect(WaitState(P1, "claimed", 30), "the stub coordinator claims the first request");
    free(QueueRun(&status, "pause", NULL));
    ChatBundle(P2, B, "test p2", true, NULL);
    ChatBundle(P3, A, "test p3", false, NULL);
    const char *first[] = {P1};
    bool p1 = WaitFor(30, AllFinal, first, 1);
    Sleep(4);
    Expect(p1 && StateIs(P1, "done") && StateIs(P2, "queued") && StateIs(P3, "queued"), "paused: the running request finished, two new ones (other package, same package) stay queued");
    free(QueueRun(&status, "resume", NULL));
    const char *rest[] = {P2, P3};
    Expect(WaitFor(40, AllFinal, rest, 2) && StateIs(P2, "done") && StateIs(P3, "done"), "resume: both go on and are done");
    StopStub(stub);
    RestoreEnv(work);
}

static void ChatSubmitted(const char *A, const char *B)
{
    Echo("13.7 a bundle submitted by the chat is scheduled like the editor's");
    RunnerFolder("chat", "from");
    const char *outS = nob_temp_sprintf("%s/stub-chat-from.out", gT);
    SavedEnv work = SetEnvFor("MONOLITH_STUB_WORK", "4"), room = SetEnvFor("MONOLITH_GPU_FREE", "20000");
    const char *S1 = "2026-01-01_000001_s1", *S2 = "2026-01-01_000002_s2", *S3 = "2026-01-01_000003_s3", *S4 = "2026-01-01_000004_s4";
    ChatBundle(S1, A, "test s1", true, NULL);
    ChatBundle(S2, A, "test s2", false, NULL);      // the editor's
    ChatBundle(S3, A, "test s3", true, NULL);
    ChatBundle(S4, B, "test s4", true, NULL);
    char *json = Slurp(nob_temp_sprintf("%s/%s/request.json", gR, S1));
    Expect(strstr(json, "\n  \"format\": 11,\n  \"from\": \"chat\",\n") != NULL, "the bundle has the top-level line `  \"from\": \"chat\",` right after \"format\"");
    free(json);
    pid_t stub = StartStub(outS);
    const char *all[] = {S1, S2, S3, S4};
    Expect(WaitFor(60, AllFinal, all, 4), "all four finished");
    Show(all, 4);
    Expect(Overlap(S1, S2) == 0 && Overlap(S2, S3) == 0 && Overlap(S1, S3) == 0, "same package: at the same time, chat and editor bundles alike");
    Expect(ClaimTime(S1) < ClaimTime(S2) && ClaimTime(S2) < ClaimTime(S3), "... in the order of their ids");
    Expect(Overlap(S1, S4) == 0, "another package ran in parallel with the chat's first one");
    char *out = QueueRun(NULL, "list", "--all", NULL), *row = LastLineWith(out, S1);
    Expect(strstr(row, " kind=edit ") != NULL, "list: a chat bundle is an edit request (kind=edit)");
    free(row);
    free(out);
    StopStub(stub);
    RestoreEnv(room);
    RestoreEnv(work);
}

// The request runner follows the chat's answer, decision and the pause file. A request runner with build/tools/stub-agent
// as its AI program, as section 12 has one
static void ChatRunner(void)
{
    Echo("13.8 the request runner follows the pause file, answer=yes and decision=");
    const char *program = "opencode";
    const char *agentLog = strdup(nob_temp_sprintf("%s/agent-chat.log", gT));
    SavedEnv env[] = {
        SetEnvFor("MONOLITH_AI", program), SetEnvFor("MONOLITH_AI_PROGRAM", ToolProgram("stub-agent")), SetEnvFor("MONOLITH_STUB_AGENT_LOG", agentLog),
        SetEnvFor("MONOLITH_STUB_WORK", "1.5"), SetEnvFor("MONOLITH_MODEL_HEAVY", "other/heavy"), SetEnvFor("MONOLITH_NOTIFY", ""),
        SetEnvFor("MONOLITH_AI_PARALLEL", "3"), SetEnvFor("MONOLITH_AI_TIMEOUT", "60"), SetEnvFor("MONOLITH_AI_IDLE", "10"), SetEnvFor("MONOLITH_MODEL", ""),
        SetEnvFor("MONOLITH_CODE_REPO", ""),
    };
    const char *code = strdup(nob_temp_sprintf("%s/runner-code-chat", gT));
    ToolMkdirP(nob_temp_sprintf("%s/src", code));
    AppendLine(nob_temp_sprintf("%s/src/engine.c", code), "int x;");
    AppendLine(nob_temp_sprintf("%s/build.sh", code), "#!/bin/sh\nexit 0");
    chmod(nob_temp_sprintf("%s/build.sh", code), 0755);
    GitT(NULL, code, "init", "-q", NULL);
    GitT(NULL, code, "add", "-A", NULL);
    GitT(NULL, code, "commit", "-q", "-m", "code", NULL);
    setenv("MONOLITH_CODE_REPO", code, 1);
    char *A = RunnerPackage("chat_runner_a"), *B = RunnerPackage("chat_runner_b");
    RunnerFolder("chat", "runner");
    int status;
    // paused before the runner starts: it reads the pause file
    free(QueueRun(&status, "pause", NULL));
    char *r1 = RunnerBundle(1, "r1", A, "[edit] first", NULL);
    Runner run = StartRunner();
    bool said = WaitText(run.out, "Paused (by the pause file)", 10);
    Sleep(3.5);
    Expect(said && StateIs(r1, "queued"), "the pause file, written before it started: the runner says so and starts nothing");
    free(QueueRun(&status, "resume", NULL));
    Expect(WaitText(run.out, "Resumed (by the pause file)", 10), "resume (from outside): the runner says so");
    ExpectEnd(r1, "done", "Stub agent:", "... and goes on");
    // typed pause and resume run the commands: the file is the one place the pause lives
    Type(&run, "pause");
    bool filePaused = false;
    for (time_t t0 = time(NULL); !filePaused && time(NULL) - t0 < 10; Sleep(0.1)) filePaused = FileHas(nob_temp_sprintf("%s/.coordinator/pause", gR), StartsWith, "paused ");
    char *list = QueueRun(&status, "list", NULL);
    char *r2 = RunnerBundle(2, "r2", B, "[edit] second", NULL);
    Sleep(3.5);
    Expect(filePaused && strncmp(list, "paused=yes (since ", 18) == 0 && StateIs(r2, "queued"), "typed `pause`: the file says paused, list's first line says paused=yes, nothing starts");
    free(list);
    Type(&run, "resume");
    bool fileResumed = false;
    for (time_t t0 = time(NULL); !fileResumed && time(NULL) - t0 < 10; Sleep(0.1)) fileResumed = FileHas(nob_temp_sprintf("%s/.coordinator/pause", gR), StartsWith, "resumed ");
    ExpectEnd(r2, "done", "Stub agent:", fileResumed ? "typed `resume`: the file says resumed, it goes on" : "typed `resume` did not write the file");

    // a question answered from the chat: the text reaches the session, cleaned on the terminal
    char *q1 = RunnerBundle(3, "q1", A, "[ask] which", NULL);
    Expect(WaitText(run.out, "Question for", 20) && WaitState(q1, "question", 10), "a question waits");
    char *file = ChatFile("r-answer.txt", "left; $(reboot) \x1b[31m red\n", 26);
    char *out = QueueRun(&status, "answer", q1, file, NULL);
    free(out);
    ExpectEnd(q1, "done", "Stub agent:", "answered from the chat");
    char *terminal = Slurp(run.out);
    Expect(status == 0 && strstr(terminal, "] q1: answered from the chat session") && !strchr(terminal, '\033') &&
               FileHas(nob_temp_sprintf("%s/%s/result.md", gR, q1), Contains, "The developer answered: \"left; $(reboot) "),
           "answer: \"[n] q1: answered from the chat session\", the text reached the session, no control character on the terminal");
    free(terminal);
    free(file);

    // a code change approved and one denied, from the chat
    char *c1 = RunnerBundle(4, "c1", A, "[code] approved in the chat", NULL), *c2 = RunnerBundle(5, "c2", B, "[code] denied in the chat", NULL);
    Expect(WaitState(c1, "approval", 30) && WaitState(c2, "approval", 30), "two code changes wait for approval");
    file = ChatFile("r-words.txt", "not $(now)\n", 11);
    free(QueueRun(&status, "chat-deny", c2, file, NULL));
    ExpectEnd(c2, "done", "Not done: the change of src/engine.c", "chat-deny");
    free(QueueRun(&status, "chat-approve", c1, NULL));
    ExpectEnd(c1, "done", "", "chat-approve");
    terminal = Slurp(run.out);
    Expect(strstr(terminal, "] c2: denied from the chat session") && strstr(terminal, "] c1: approved from the chat session") &&
               FileHas(nob_temp_sprintf("%s/%s/result.md", gR, c2), Contains, "did not approve the code change: \"not $(now)\"") &&
               FileHas(nob_temp_sprintf("%s/%s/approval", gR, c1), StartsWith, "approved "),
           "\"denied from the chat session\" / \"approved from the chat session\"; the developer's words reached the session");
    free(terminal);
    free(file);
    int ended = EndRunner(&run, 0);
    Expect(ended == 0, "`stop`: the runner ended (exit %d)", ended);
    free(r1);
    free(r2);
    free(q1);
    free(c1);
    free(c2);
    free(A);
    free(B);
    for (size_t i = NOB_ARRAY_LEN(env); i > 0; i--) RestoreEnv(env[i - 1]);
}

static void ChatCases(void)
{
    const char *R = gR, *L = gLog;
    char *A = RunnerPackage("chat_a"), *B = RunnerPackage("chat_b"), *C = RunnerPackage("chat_c"), *code = CodeRepository("chat-code");
    SavedEnv env[] = {
        SetEnvFor("MONOLITH_REQUESTS_DIR", gR), SetEnvFor("MONOLITH_CODE_REPO", code), SetEnvFor("MONOLITH_STUB_WORK", "3"),
        SetEnvFor("MONOLITH_CLOSE_METHOD", "signal"),
    };
    Echo("13. the chat session: watch, answer, chat-approve / chat-deny, cancel, pause and resume");
    ChatWatch(A, B);
    ChatAnswer(A, B);
    ChatDecision(A);
    ChatEndToEnd(A, B, C);
    ChatCancel(A, B);
    ChatPause(A, B);
    ChatSubmitted(A, B);
    ChatRunner();
    for (size_t i = NOB_ARRAY_LEN(env); i > 0; i--) RestoreEnv(env[i - 1]);
    free(A);
    free(B);
    free(C);
    free(code);
    gR = R;
    gLog = L;
}

// #endregion

// #region Requests on one map in parallel (docs/request-queue.md section 4b): work copies and landing

// A requests folder and a scratch folder (request-work/) of the case's own
static void ParFolder(const char *name)
{
    RunnerFolder("par", name);
    setenv("MONOLITH_TMP", nob_temp_sprintf("%s/tmp-%s", gT, name), 1);
}

// A package <scratch>/<name> with the lines `# slot 1` to `# slot 9` in its map, far enough apart that git merges
// changes of two of them, committed. Heap string.
static char *SlotPackage(const char *name)
{
    char *pkg = RunnerPackage(name);
    char *map = strdup(nob_temp_sprintf("%s/%s.map", pkg, name));
    for (int i = 1; i <= 9; i++) AppendLine(map, nob_temp_sprintf("# slot %d\n#\n#\n#", i));
    GitT(NULL, pkg, "commit", "-q", "-a", "-m", "slots", NULL);
    free(map);
    return pkg;
}

// The bundle's work copy, "" when it has none. Heap string.
static char *CopyOf(const char *id)
{
    return BundleValue(id, "claim.txt", "work ");
}

// The main map of a package or of its copy (both folders have the package's name). Temp string.
static const char *MapOf(const char *folder)
{
    return nob_temp_sprintf("%s/%s.map", folder, strrchr(folder, '/') ? strrchr(folder, '/') + 1 : folder);
}

// Puts `text` in the place of the line `# slot <n>` of the folder's map
static void Slot(const char *folder, int n, const char *text)
{
    char *path = strdup(MapOf(folder)), *all = Slurp(path), *want = strdup(nob_temp_sprintf("# slot %d\n", n)), *at = strstr(all, want);
    FILE *f = at ? fopen(path, "wb") : NULL;
    if (f) {
        fwrite(all, 1, (size_t)(at - all), f);
        fprintf(f, "%s\n%s", text, at + strlen(want));
        if (fclose(f) != 0) ToolErr("%s: %s", path, strerror(errno));
    } else {
        Bad("no slot %d in %s", n, path);
    }
    free(want);
    free(all);
    free(path);
}

// Takes git's marker lines and the base part out of a file: both sides stay (what a merge agent does)
static void KeepBothSides(const char *path)
{
    char *file = strdup(path), *all = Slurp(file);
    FILE *f = fopen(file, "wb");
    bool base = false;
    for (char *line = all; f && *line;) {
        size_t n = strcspn(line, "\n");
        n += line[n] == '\n';
        if (strncmp(line, "||||||| ", 8) == 0) base = true;
        else if (strncmp(line, "=======\n", 8) == 0) base = false;
        else if (strncmp(line, "<<<<<<< ", 8) != 0 && strncmp(line, ">>>>>>> ", 8) != 0 && !base) fwrite(line, 1, n, f);
        line += n;
    }
    if (f && fclose(f) != 0) ToolErr("%s: %s", file, strerror(errno));
    free(all);
    free(file);
}

// Does monolith load the package?
static bool Loads(const char *pkg)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gGame, "--map", pkg, "--dump-scene", "/dev/null");
    int status = ToolRun(&cmd, (ToolIo){.out = "/dev/null", .errToOut = true});
    nob_cmd_free(cmd);
    return status == 0;
}

// Runs request-queue with up to three words after the first; checks its exit status and that it says `text` (NULL:
// any). Silent when it's right.
static bool Step(int want, const char *text, const char *a, const char *b, const char *c, const char *d)
{
    int status;
    char *out = QueueRun(&status, a, b, c, d, NULL);
    bool good = status == want && (!text || strstr(out, text));
    if (!good) Bad("request-queue %s %s %s: exit %d (want %d, \"%s\"): %s", a, b ? b : "", c ? c : "", status, want, text ? text : "", out);
    free(out);
    return good;
}

static void Result(const char *id)
{
    AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, id), nob_temp_sprintf("Did %s", id));
}

// The package's HEAD, or a count over its history. Heap string.
static char *HeadOf(const char *pkg)
{
    char *head = NULL;
    GitT(&head, pkg, "rev-parse", "HEAD", NULL);
    return head;
}

// What every case ends with: a linear history of `commits` commits after "slots", a clean status, a package that
// loads, no conflict marker, and nothing left of the copies: no folder, no entry of git's.
static void ParEnd(const char *pkg, int commits, const char *what)
{
    char *merges = NULL, *count = NULL, *status = NULL, *trees = NULL;
    GitT(&merges, pkg, "rev-list", "--merges", "--count", "HEAD", NULL);
    GitT(&count, pkg, "rev-list", "--count", "HEAD", NULL);
    GitT(&status, pkg, "status", "--porcelain", NULL);
    GitT(&trees, pkg, "worktree", "list", NULL);
    int left = 0;
    DIR *d = opendir(nob_temp_sprintf("%s/request-work", ToolEnv("MONOLITH_TMP", "?")));
    for (struct dirent *e; d && (e = readdir(d));) left += e->d_name[0] != '.';
    if (d) closedir(d);
    bool loads = Loads(pkg), markers = FileHas(MapOf(pkg), StartsWith, "<<<<<<<") || FileHas(MapOf(pkg), StartsWith, ">>>>>>>");
    bool good = strcmp(merges, "0") == 0 && atoi(count) == commits + 2 && !*status && !strchr(trees, '\n') && left == 0 && loads && !markers;
    Expect(good, "%s: %s commits (want %d), %s merge commits, status \"%s\", %s, %d copies left%s%s", what, count, commits + 2, merges, status,
           loads ? "loads" : "DOESN'T LOAD", left, strchr(trees, '\n') ? ", worktree entries left" : "", markers ? ", MARKERS" : "");
    free(merges);
    free(count);
    free(status);
    free(trees);
}

// map.patch of a request with parts: `want` commits, each only this request's; they apply one after the other's parent
static void PartPatches(const char *id, const char *pkg, int want)
{
    char *patch = strdup(nob_temp_sprintf("%s/%s/map.patch", gR, id)), *text = Slurp(patch);
    int n = 0;
    for (const char *p = text; p; p = *p ? strstr(p + 1, "\nFrom ") : NULL) n += strncmp(p, p == text ? "From " : "\nFrom ", p == text ? 5 : 6) == 0;
    char *own = NULL;
    GitT(&own, pkg, "log", "--format=%h", nob_temp_sprintf("--grep=^Request: %s$", id), NULL);
    int commits = *own != 0;
    for (const char *p = own; *p; p++) commits += *p == '\n';
    Expect(n == want && commits == want, "%s: map.patch holds its own %d commits (%d in the history)", id, n, commits);
    free(own);
    free(text);
    free(patch);
}

// One `load` with these readings at the time `at`: does its line hold `want`?
static void LoadCase(const char *gpu, const char *cpu, const char *memory, const char *shots, const char *most, const char *at,
                     const char *want, const char *what)
{
    SavedEnv env[] = {
        SetEnvFor("MONOLITH_GPU_FREE", gpu), SetEnvFor("MONOLITH_CPU_LOAD", cpu), SetEnvFor("MONOLITH_MEM_AVAILABLE", memory),
        SetEnvFor("MONOLITH_SHOTS_WAITING", shots), SetEnvFor("MONOLITH_AI_PARALLEL", most), SetEnvFor("MONOLITH_LOAD_TIME", at),
    };
    if (Step(0, nob_temp_sprintf("%s\n", want), "load", NULL, NULL, NULL)) Ok("%s: %s", what, want);
    for (size_t i = NOB_ARRAY_LEN(env); i > 0; i--) RestoreEnv(env[i - 1]);
}

// A hidden shot that finds both slots taken: its output goes to <scratch>/waiting-<n>.out. Returns once it says that
// it waits (0: it never did).
static pid_t WaitingShot(const char *pkg, int n)
{
    const char *out = nob_temp_sprintf("%s/waiting-%d.out", gT, n), *png = nob_temp_sprintf("%s/waiting-%d.png", gT, n);
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) ToolDie(1, "fork: %s", strerror(errno));     // (never a kill(-1) below)
    if (pid == 0) {
        int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        execl(gGame, gGame, "--map", pkg, "--shot", png, "--shot-size", "64", "64", (char *)NULL);
        _exit(127);
    }
    if (WaitText(out, "waiting for another hidden run", 30)) return pid;
    Bad("shot %d doesn't wait (see %s)", n, out);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    return 0;
}

static void ParLoad(void)
{
    Echo("14.0 `load`: the smallest of what the GPU, the processors, the memory and the waiting shots allow");
    const struct { const char *gpu, *cpu, *memory, *shots, *most, *want, *what; } cases[] = {
        {"20000", "2/16", "16000", "0", "", "load: working=0 most=6 gpu-free=20000 gpu-total=? cpu-load=2.0 cpu-threads=16 mem-available=16000 shots-waiting=0 suggest=6 by=most", "idle"},
        {"20000", "2/16", "16000", "0", "12", "suggest=12 by=most", "idle, a ceiling of 12"},
        {"20000", "2/16", "16000", "0", "3", "suggest=3 by=most", "idle, a ceiling of 3"},
        {"20000", "19.9/16", "16000", "0", "", "suggest=6 by=most", "processors just below the limit"},
        {"20000", "20/16", "16000", "0", "", "suggest=4 by=cpu", "processors busy"},
        {"20000", "20/32", "16000", "0", "", "suggest=6 by=most", "the same load on twice the threads"},
        {"20000", "48/16", "16000", "0", "", "suggest=3 by=cpu", "processors very busy"},
        {"20000", "48/16", "16000", "0", "12", "suggest=3 by=cpu", "... a ceiling of 12"},
        {"20000", "48/16", "16000", "0", "2", "suggest=2 by=most", "... a ceiling of 2"},
        {"20000", "2/16", "5000", "0", "", "suggest=4 by=memory", "memory short"},
        {"20000", "2/16", "2000", "0", "", "suggest=3 by=memory", "memory very short"},
        {"20000", "2/16", "16000", "2", "", "suggest=6 by=most", "two shots wait"},
        {"20000", "2/16", "16000", "3", "", "suggest=4 by=shots", "three shots wait"},
        {"20000", "2/16", "16000", "5", "", "suggest=3 by=shots", "five shots wait"},
        {"20000", "20/16", "2000", "3", "", "suggest=3 by=memory", "three are busy: the smallest"},
        {"100", "48/16", "2000", "5", "", "suggest=2 by=gpu", "too little GPU memory keeps its lower limit"},
        {"20000", "?", "?", "?", "", "cpu-load=? cpu-threads=? mem-available=? shots-waiting=? suggest=6 by=most", "unknown readings don't limit"},
        {"20000", "?", "2000", "?", "", "suggest=3 by=memory", "... the known one does"},
    };
    for (size_t i = 0; i < NOB_ARRAY_LEN(cases); i++) {
        ParFolder(nob_temp_sprintf("load-%zu", i));     // (its own folder: no step from the case before)
        LoadCase(cases[i].gpu, cases[i].cpu, cases[i].memory, cases[i].shots, cases[i].most, "", cases[i].want, cases[i].what);
    }

    ParFolder("load-steps");
    const struct { const char *at, *cpu, *shots, *want, *what; } steps[] = {
        {"10000", "48/16", "0", "suggest=3 by=cpu", "busy"},
        {"10001", "2/16", "0", "suggest=3 by=cpu-held", "calm a second later: no jump"},
        {"10200", "31/16", "0", "suggest=3 by=cpu-held", "below the limit, not calm: 300 s from here"},
        {"10499", "2/16", "0", "suggest=3 by=cpu-held", "299 s"},
        {"10500", "2/16", "0", "suggest=6 by=most", "300 s: free"},
        {"10501", "48/16", "0", "suggest=3 by=cpu", "busy again: at once"},
        {"10801", "18/16", "0", "suggest=4 by=cpu-held", "300 s, calm for 3 but not for 4"},
        {"10802", "?", "0", "suggest=6 by=most", "the reading is missing: it doesn't limit"},
        {"10803", "18/16", "0", "suggest=4 by=cpu-held", "... and is remembered"},
        {"11103", "2/16", "3", "suggest=4 by=shots", "the processors are free, now shots wait"},
        {"11104", "2/16", "0", "suggest=4 by=shots-held", "none waits at this moment: no jump"},
        {"9000", "2/16", "0", "suggest=4 by=shots-held", "the clock was set back"},
        {"9300", "2/16", "0", "suggest=6 by=most", "... 300 s from there"},
    };
    for (size_t i = 0; i < NOB_ARRAY_LEN(steps); i++) LoadCase("20000", steps[i].cpu, "?", steps[i].shots, "", steps[i].at, steps[i].want, steps[i].what);
    const char *record = nob_temp_sprintf("%s/.coordinator/load", gR);
    if (truncate(record, 0) != 0) Bad("%s: %s", record, strerror(errno));
    AppendLine(record, "cpu 9 what\nshots");
    LoadCase("20000", "2/16", "?", "0", "", "", "suggest=6 by=most", "a broken record: as if there were none");

    // real processes that wait, in a lock folder of the test's own whose two slots the test holds
    ParFolder("load-waiting");
    char *P = SlotPackage("par_waiting"), *locks = strdup(nob_temp_sprintf("%s/locks", gT));
    ToolMkdirP(locks);
    SavedEnv lockFolder = SetEnvFor("MONOLITH_SHOT_LOCKS", locks), slots = SetEnvFor("MONOLITH_SHOT_SLOTS", "2");
    LoadCase("20000", "?", "?", "", "", "", "shots-waiting=0 suggest=6 by=most", "no run ever waited");
    int held[2];
    for (int k = 0; k < 2; k++) {
        held[k] = open(nob_temp_sprintf(SHOT_SLOT_FILE, locks, (unsigned)getuid(), k), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (held[k] < 0 || flock(held[k], LOCK_EX | LOCK_NB) != 0) Bad("the slot %d of the test's own lock folder: %s", k, strerror(errno));
    }
    pid_t shots[4];
    bool wait = true;
    for (int i = 0; i < 4; i++) wait = (shots[i] = WaitingShot(P, i)) > 0 && wait;
    if (wait) {
        LoadCase("20000", "?", "?", "", "", "", "shots-waiting=4 suggest=4 by=shots", "four shots wait");
        LoadCase("20000", "?", "?", "", "", "", "shots-waiting=4 suggest=4 by=shots", "counted again: they still wait");
        kill(shots[1], SIGKILL);
        waitpid(shots[1], NULL, 0);
        LoadCase("20000", "?", "?", "", "", "", "shots-waiting=3 suggest=4 by=shots", "one was killed (SIGKILL)");
        kill(shots[0], SIGKILL);
        kill(shots[3], SIGTERM);
        waitpid(shots[0], NULL, 0);
        waitpid(shots[3], NULL, 0);
        LoadCase("20000", "?", "?", "", "", "", "shots-waiting=1 suggest=4 by=shots-held", "two more ended");
        // the last one gets its turn: it stops waiting (and is ended before it draws much)
        close(held[1]);
        held[1] = -1;
        if (WaitText(nob_temp_sprintf("%s/waiting-2.out", gT), "the GPU is free after", 30))
            LoadCase("20000", "?", "?", "", "", "", "shots-waiting=0 suggest=4 by=shots-held", "the last one took its slot");
        else Bad("the last waiting shot didn't get the free slot");
        shots[0] = shots[1] = shots[3] = 0;
    }
    for (int i = 0; i < 4; i++) {
        if (shots[i] <= 0) continue;
        kill(shots[i], SIGKILL);
        waitpid(shots[i], NULL, 0);
    }
    for (int k = 0; k < 2; k++) if (held[k] >= 0) close(held[k]);
    RestoreEnv(slots);
    RestoreEnv(lockFolder);
    free(locks);
    free(P);
}

static void ParReady(void)
{
    Echo("14.1 `load`, `ready=` and what `claim` refuses");
    ParFolder("ready");
    const struct { const char *gpu, *most, *want; } loads[] = {
        {"?", "", "load: working=0 most=6 gpu-free=? gpu-total=? cpu-load=? cpu-threads=? mem-available=? shots-waiting=? suggest=3 by=gpu\n"},
        {"4700", "", "gpu-free=4700 gpu-total=? cpu-load=? cpu-threads=? mem-available=? shots-waiting=? suggest=3 by=gpu\n"},
        {"20000", "", "suggest=6 by=most\n"},
        {"100", "", "suggest=2 by=gpu\n"},
        {"20000", "1", "load: working=0 most=1 gpu-free=20000 gpu-total=? cpu-load=? cpu-threads=? mem-available=? shots-waiting=? suggest=1 by=most\n"},
    };
    for (size_t i = 0; i < NOB_ARRAY_LEN(loads); i++) {
        SavedEnv g = SetEnvFor("MONOLITH_GPU_FREE", loads[i].gpu), m = SetEnvFor("MONOLITH_AI_PARALLEL", loads[i].most);
        if (Step(0, loads[i].want, "load", NULL, NULL, NULL)) Ok("free %s MiB, MONOLITH_AI_PARALLEL \"%s\": %.*s", loads[i].gpu, loads[i].most, (int)strlen(loads[i].want) - 1, loads[i].want);
        RestoreEnv(m);
        RestoreEnv(g);
    }

    char *P = SlotPackage("par_ready"), *Q = SlotPackage("par_ready_two");
    const char *E1 = "2026-01-01_000001_e1", *E2 = "2026-01-01_000002_e2", *E3 = "2026-01-01_000003_e3", *G4 = "2026-01-01_000004_g4", *E5 = "2026-01-01_000005_e5";
    ChatBundle(E1, P, "t", false, NULL);
    ChatBundle(E2, P, "t", false, "  \"afterOlder\": true,\n");
    ChatBundle(E3, P, "t", false, NULL);
    ChatBundle(G4, P, "t", false, "  \"kind\": \"organize\",\n");
    ChatBundle(E5, P, "t", false, NULL);
    Expect(RowHas(E1, " ready=yes ") && RowHas(E2, " ready=after ") && RowHas(E3, " ready=yes ") && RowHas(G4, " ready=organize ") && RowHas(E5, " ready=organize "),
           "an edit: yes; @after: after; organize behind others, and an edit behind the organize: organize");
    if (Step(2, "ready=after", "claim", E2, NULL, NULL) && Step(2, "ready=organize", "claim", G4, NULL, NULL) && Step(2, "ready=organize", "claim", E5, NULL, NULL) &&
        StateIs(E2, "queued") && StateIs(G4, "queued") && StateIs(E5, "queued"))
        Ok("claim refuses all three (exit 2), they stay queued");
    Step(0, NULL, "pause", NULL, NULL, NULL);
    if (RowHas(E1, " ready=paused ") && Step(2, "ready=paused", "claim", E1, NULL, NULL)) Ok("paused: ready=paused, claim refuses");
    Step(0, NULL, "resume", NULL, NULL, NULL);
    SavedEnv m = SetEnvFor("MONOLITH_AI_PARALLEL", "1");
    Step(0, "work copy ", "claim", E1, NULL, NULL);
    if (RowHas(E3, " ready=full ") && Step(2, "ready=full", "claim", E3, NULL, NULL)) Ok("one works, one at most: ready=full, claim refuses");
    AppendLine(nob_temp_sprintf("%s/%s/question.md", gR, E1), "Which?");
    Step(0, NULL, "set", E1, "question", NULL);
    Expect(RowHas(E3, " ready=yes ") && RowHas(E1, " ready=- "), "... a request that waits for an answer doesn't count; its own ready=-");
    RestoreEnv(m);
    const char *ends[] = {E1, E2, E3, G4, E5};
    for (size_t i = 0; i < NOB_ARRAY_LEN(ends); i++) Step(0, NULL, "finish", ends[i], "cancelled", NULL);
    ParEnd(P, 0, "all cancelled");

    // a code request, and a package that a repository around it tracks
    ParFolder("ready-code");
    ChatBundle(E1, P, "t", false, NULL);
    ChatBundle(E2, Q, "t", false, NULL);
    Step(0, NULL, "claim", E1, "code", NULL);
    if (RowHas(E2, " ready=code ") && Step(2, "ready=code", "claim", E2, NULL, NULL)) Ok("a code request is open: ready=code on every package, claim refuses");
    Step(0, NULL, "finish", E1, "cancelled", NULL);
    Step(0, NULL, "finish", E2, "cancelled", NULL);

    ParFolder("ready-tracked");
    char *repo = strdup(nob_temp_sprintf("%s/par-around", gT)), *T = strdup(nob_temp_sprintf("%s/maps/tracked", repo));
    ToolMkdirP(nob_temp_sprintf("%s/maps", repo));
    GitT(NULL, repo, "init", "-q", NULL);
    {
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, gGame, "--new-map", T);
        ToolRun(&cmd, (ToolIo){.out = nob_temp_sprintf("%s/newmap-par-tracked.out", gT), .errToOut = true});
        nob_cmd_free(cmd);
    }
    GitT(NULL, repo, "add", "-A", NULL);
    GitT(NULL, repo, "commit", "-q", "-m", "all", NULL);
    ChatBundle(E1, T, "t", false, NULL);
    ChatBundle(E3, T, "t", false, NULL);
    Expect(RowHas(E1, " ready=yes ") && RowHas(E3, " ready=single "), "a tracked package: the older yes, the newer single");
    if (Step(0, "no work copy (", "claim", E1, NULL, NULL) && RowHas(E1, " work=none ") && Step(2, "ready=single", "claim", E3, NULL, NULL)) Ok("... no copy, one line says why; the second is refused");
    AppendLine(MapOf(T), "box 0 0 0 1 1 1");
    Result(E1);
    if (Step(0, NULL, "finish", E1, "done", NULL) && RowHas(E3, " ready=yes ") && FileHas(nob_temp_sprintf("%s/%s/map.patch", gR, E1), Contains, "+box 0 0 0 1 1 1"))
        Ok("... done in the real package as before, then the next is ready");
    Step(0, NULL, "finish", E3, "cancelled", NULL);
    free(T);
    free(repo);
    free(P);
    free(Q);
}

static void ParLand(void)
{
    Echo("14.2 landing: three requests on one package, hand edits, a commit in a copy, the same id twice, git's lock");
    ParFolder("land");
    char *P = SlotPackage("par_land");
    const char *ids[] = {"2026-01-01_000011_l1", "2026-01-01_000012_l2", "2026-01-01_000013_l3"};
    char *copies[3];
    for (int i = 0; i < 3; i++) {
        ChatBundle(ids[i], P, "t", false, NULL);
        Step(0, "work copy ", "claim", ids[i], NULL, NULL);
        copies[i] = CopyOf(ids[i]);
        Slot(copies[i], i + 1, nob_temp_sprintf("box %d 0 0 %d 1 1 # l%d", i * 4, i * 4 + 1, i + 1));
        AppendLine(nob_temp_sprintf("%s/MAP.md", copies[i]), nob_temp_sprintf("- brief l%d", i + 1));
        Result(ids[i]);
    }
    char *before = Slurp(MapOf(P));
    Expect(!strstr(before, "# l1") && !strstr(before, "# l2") && !strstr(before, "# l3"), "three copies edited: the real package has nothing of it");
    free(before);
    GitT(NULL, copies[1], "commit", "-q", "-a", "-m", "a subagent that commits", NULL);
    AppendLine(nob_temp_sprintf("%s/notes.txt", copies[1]), "after its commit");
    AppendLine(MapOf(P), "# a hand edit during the run");
    int status;
    char *changed = QueueRun(&status, "changed", ids[1], NULL);
    Expect(status == 1 && strstr(changed, "par_land.map") && strstr(changed, "notes.txt"), "`changed` lists the copy's changes, also what its subagent had committed there");
    free(changed);
    for (int i = 0; i < 3; i++) {
        Step(0, NULL, "finish", ids[i], "done", NULL);
        Expect(Loads(P), "%s landed, the package loads", ids[i]);
    }
    const char *map = strdup(MapOf(P)), *brief = strdup(nob_temp_sprintf("%s/MAP.md", P));
    Expect(CountIn(map, "# l1") == 1 && CountIn(map, "# l2") == 1 && CountIn(map, "# l3") == 1 && CountIn(map, "# a hand edit") == 1 &&
               FileHas(nob_temp_sprintf("%s/notes.txt", P), Exactly, "after its commit"), "all three changes and the hand edit are in the map, each once");
    char *b = Slurp(brief), *b1 = strstr(b, "- brief l1\n"), *b2 = strstr(b, "- brief l2\n"), *b3 = strstr(b, "- brief l3\n");
    Expect(b1 && b2 && b3 && b1 < b2 && b2 < b3 && !FileHas(gLog, Contains, "landing-conflict"), "three lines at the end of MAP.md: all there, in the order they landed, no merge agent");
    free(b);
    for (int i = 0; i < 3; i++) CheckHistory(ids[i], P, "done", true, false);
    char *hand = NULL;
    GitT(&hand, P, "log", "--format=%s", "--grep=^Hand edits before request l1", NULL);
    Expect(strstr(hand, "Hand edits before request l1") != NULL, "the hand edit is a commit of its own");
    free(hand);
    ParEnd(P, 4, "after three landings and a hand edit");

    // the same `id n` from two requests: merges cleanly, doesn't load
    const char *I1 = "2026-01-01_000014_i1", *I2 = "2026-01-01_000015_i2";
    ChatBundle(I1, P, "t", false, NULL);
    ChatBundle(I2, P, "t", false, NULL);
    Step(0, NULL, "claim", I1, NULL, NULL);
    Step(0, NULL, "claim", I2, NULL, NULL);
    char *c1 = CopyOf(I1), *c2 = CopyOf(I2);
    Slot(c1, 5, "id 70 box 20 0 0 21 1 1 # i1");
    Slot(c2, 7, "id 70 box 24 0 0 25 1 1 # i2");
    Result(I1);
    Result(I2);
    Step(0, NULL, "finish", I1, "done", NULL);
    char *head = HeadOf(P);
    if (Step(3, "load-failed: par_land.map:", "finish", I2, "done", NULL) && RowHas(I2, " landing=load-failed landing-for=finish ") && StateIs(I2, "claimed")) Ok("the same id twice: exit 3, load-failed with monolith's message");
    char *now = HeadOf(P);
    Expect(strcmp(head, now) == 0 && Loads(P) && FileHas(nob_temp_sprintf("%s/%s/landing.md", gR, I2), Contains, I1), "... the real package is unchanged and loads; landing.md names %s", I1);
    free(now);
    Step(0, "agent-model=", "merge", I2, NULL, NULL);
    Expect(RowHas(I2, " landing=merging "), "`merge`: landing=merging");
    char *text = Slurp(MapOf(c2)), *at = strstr(text, "id 70 box 24");
    if (at) at[4] = '1';     // id 71
    FILE *f = fopen(MapOf(c2), "wb");
    if (f) { fputs(text, f); fclose(f); }
    free(text);
    if (Step(0, NULL, "finish", I2, "done", NULL)) Ok("fixed in the copy: it lands");
    Expect(CountIn(map, "id 70 ") == 1 && CountIn(map, "id 71 ") == 1, "both boxes are in the map");
    ParEnd(P, 6, "after the same id twice");
    free(head);

    // git's lock in the real package: the developer's own git, or a killed one
    const char *K1 = "2026-01-01_000016_k1";
    ChatBundle(K1, P, "t", false, NULL);
    Step(0, NULL, "claim", K1, NULL, NULL);
    char *k = CopyOf(K1), *lock = strdup(nob_temp_sprintf("%s/.git/index.lock", P));
    Slot(k, 8, "box 28 0 0 29 1 1 # k1");
    Result(K1);
    head = HeadOf(P);
    AppendLine(lock, "");
    struct stat st;
    Step(1, "index.lock", "finish", K1, "done", NULL);
    now = HeadOf(P);
    Expect(strcmp(head, now) == 0 && CountIn(map, "# k1") == 0 && stat(lock, &st) == 0 && StateIs(K1, "claimed"), "index.lock in the real package: exit 1, said, the lock and the package untouched, still claimed");
    unlink(lock);
    if (Step(0, NULL, "finish", K1, "done", NULL)) Ok("... without it the same command lands");
    ParEnd(P, 7, "after git's lock");

    // a package that is a submodule (its .git is a file)
    char *super = strdup(nob_temp_sprintf("%s/par-super", gT)), *S = strdup(nob_temp_sprintf("%s/par_land", super));
    ToolMkdirP(super);
    GitT(NULL, super, "init", "-q", NULL);
    GitT(NULL, super, "-c", "protocol.file.allow=always", "submodule", "add", "-q", P, "par_land", NULL);
    const char *S1 = "2026-01-01_000017_s1", *S2 = "2026-01-01_000018_s2";
    ChatBundle(S1, S, "t", false, NULL);
    ChatBundle(S2, S, "t", false, NULL);
    Step(0, "work copy ", "claim", S1, NULL, NULL);
    Step(0, "work copy ", "claim", S2, NULL, NULL);
    char *s1 = CopyOf(S1), *s2 = CopyOf(S2);
    Slot(s1, 4, "box 32 0 0 33 1 1 # s1");
    Slot(s2, 9, "box 36 0 0 37 1 1 # s2");
    Result(S1);
    Result(S2);
    Step(0, NULL, "finish", S1, "done", NULL);
    Step(0, NULL, "finish", S2, "done", NULL);
    Expect(stat(nob_temp_sprintf("%s/.git", S), &st) == 0 && S_ISREG(st.st_mode) && CountIn(MapOf(S), "# s1") == 1 && CountIn(MapOf(S), "# s2") == 1, "a submodule package: two copies, both landed");
    ParEnd(S, 9, "the submodule");
    free(s1);
    free(s2);
    free(S);
    free(super);
    free(now);
    free(head);
    free(lock);
    free(k);
    free(c1);
    free(c2);
    free((char *)map);
    free((char *)brief);
    for (int i = 0; i < 3; i++) free(copies[i]);
    free(P);
}

static void ParParts(void)
{
    Echo("14.3 parts: landed one by one, a conflict in the second, cancelled and stopped after the first");
    ParFolder("parts");
    char *P = SlotPackage("par_parts");
    const char *A = "2026-01-01_000021_a", *B = "2026-01-01_000022_b", *C = "2026-01-01_000023_c", *D = "2026-01-01_000024_d";
    ChatBundle(A, P, "t", false, NULL);
    ChatBundle(B, P, "t", false, NULL);
    Step(0, NULL, "claim", A, NULL, NULL);
    Step(0, NULL, "claim", B, NULL, NULL);
    char *a = CopyOf(A), *b = CopyOf(B), *map = strdup(MapOf(P)), *partsMd = strdup(nob_temp_sprintf("%s/%s/parts.md", gR, A));
    if (Step(2, "parts.md", "land", A, NULL, NULL)) Ok("`land` without a new line in parts.md: refused");
    Slot(a, 1, "box 0 0 0 1 1 1 # a1");
    AppendLine(partsMd, "first of three");
    if (Step(0, "part 1 landed as ", "land", A, NULL, NULL) && CountIn(map, "# a1") == 1 && StateIs(A, "claimed") && RowHas(A, " landing=none landing-for=none parts=1 ")) Ok("part 1 is in the real map, the request is still claimed, parts=1");
    Slot(b, 2, "box 4 0 0 5 1 1 # b");
    Result(B);
    Step(0, NULL, "finish", B, "done", NULL);
    Slot(a, 2, "box 4 0 0 6 1 1 # a2");
    AppendLine(partsMd, "second of three");
    if (Step(3, "conflict", "land", A, NULL, NULL) && RowHas(A, " landing=conflict landing-for=part parts=1 ") && CountIn(map, "# a2") == 0) Ok("part 2 conflicts with what landed in between: exit 3, landing-for=part, the map has nothing of it");
    Step(0, "agent-model=", "merge", A, NULL, NULL);
    if (Step(3, "conflict", "land", A, NULL, NULL)) Ok("markers left in the file: a conflict again");
    Step(0, NULL, "merge", A, NULL, NULL);
    KeepBothSides(MapOf(a));
    if (Step(0, "part 2 landed as ", "land", A, NULL, NULL) && CountIn(map, "# a2") == 1 && CountIn(map, "# b") == 1) Ok("merged: part 2 landed, the other request's change is still there");
    Slot(a, 3, "box 8 0 0 9 1 1 # a3");
    Result(A);
    Step(0, "after 2 landed part(s)", "finish", A, "done", NULL);
    PartPatches(A, P, 3);
    Expect(FileHas(nob_temp_sprintf("%s/%s/commit.txt", gR, A), StartsWith, "part 1 ") && FileHas(nob_temp_sprintf("%s/%s/commit.txt", gR, A), StartsWith, "part 2 "), "commit.txt lists the two parts");
    ParEnd(P, 4, "three parts and another request in between");

    // cancelled after a part; and the coordinator stopped after a part
    ChatBundle(C, P, "t", false, NULL);
    ChatBundle(D, P, "t", false, NULL);
    Step(0, NULL, "claim", C, NULL, NULL);
    Step(0, NULL, "claim", D, NULL, NULL);
    char *c = CopyOf(C), *d = CopyOf(D);
    Slot(c, 4, "box 12 0 0 13 1 1 # c1");
    AppendLine(nob_temp_sprintf("%s/%s/parts.md", gR, C), "c one");
    Step(0, "part 1 landed", "land", C, NULL, NULL);
    Slot(c, 5, "box 16 0 0 17 1 1 # c2");
    Result(C);
    Step(0, NULL, "finish", C, "cancelled", "Cancelled by the developer");
    char *line = Head1(nob_temp_sprintf("%s/%s/result.md", gR, C));
    Expect(CountIn(map, "# c1") == 1 && CountIn(map, "# c2") == 0 && FileHas(nob_temp_sprintf("%s/%s/unlanded.patch", gR, C), Contains, "+box 16 0 0 17 1 1 # c2") && strncmp(line, "Not in the map: ", 16) == 0,
           "cancelled after part 1: the part stays, the rest is in unlanded.patch, result.md: \"%s\"", line);
    free(line);
    PartPatches(C, P, 1);
    Slot(d, 6, "box 20 0 0 21 1 1 # d1");
    AppendLine(nob_temp_sprintf("%s/%s/parts.md", gR, D), "d one");
    Step(0, "part 1 landed", "land", D, NULL, NULL);
    Slot(d, 7, "box 24 0 0 25 1 1 # half done");
    Step(0, "1 landed part(s) stay", "start", NULL, NULL, NULL);
    Expect(StateIs(D, "queued") && RowHas(D, " parts=1 ready=yes "), "stopped after part 1: queued again, parts=1");
    Step(0, "work copy ", "claim", D, NULL, NULL);
    Expect(CountIn(MapOf(d), "# d1") == 1 && CountIn(MapOf(d), "# half done") == 0, "... its new copy has the part, not the half-done rest");
    Slot(d, 7, "box 24 0 0 25 1 1 # d2");
    Result(D);
    Step(0, NULL, "finish", D, "done", NULL);
    Expect(CountIn(map, "# d1") == 1 && CountIn(map, "# d2") == 1, "... both parts are in the map once");
    PartPatches(D, P, 2);
    ParEnd(P, 7, "after the cancel and the restart");
    free(partsMd);
    free(map);
    free(a);
    free(b);
    free(c);
    free(d);
    free(P);
}

// request-queue ended by MONOLITH_LAND_STOP right after a step of the landing, as a kill would
static void StopAfter(const char *step, const char *verb, const char *id, const char *state)
{
    SavedEnv stop = SetEnvFor("MONOLITH_LAND_STOP", step);
    int status;
    free(QueueRun(&status, verb, id, state, NULL));
    if (status == 0) Bad("MONOLITH_LAND_STOP=%s: %s %s went on", step, verb, id);
    RestoreEnv(stop);
}

static void ParRecover(void)
{
    Echo("14.4 stopped after each step of a landing: `start` puts it right (a hand edit is in the package too)");
    char *P = SlotPackage("par_recover"), *map = strdup(MapOf(P));
    int commits = 0;
    for (int part = 0; part < 2; part++) {
        for (int step = 1; step <= 8; step++) {
            ParFolder(nob_temp_sprintf("recover-%d-%d", part, step));
            // (one package for all of them: each run fills no slot but appends to a file of its own)
            const char *id = nob_temp_sprintf("2026-01-01_0000%d%d_%s%d", 3 + part, step, part ? "p" : "f", step);
            char *me = strdup(id), *own = strdup(nob_temp_sprintf("own-%d-%d.txt", part, step));
            ChatBundle(me, P, "t", false, NULL);
            Step(0, NULL, "claim", me, NULL, NULL);
            char *copy = CopyOf(me);
            AppendLine(nob_temp_sprintf("%s/%s", copy, own), "the change");
            AppendLine(map, nob_temp_sprintf("# hand %d-%d", part, step));
            if (part) AppendLine(nob_temp_sprintf("%s/%s/parts.md", gR, me), "a part");
            else Result(me);
            StopAfter(nob_temp_sprintf("%d", step), part ? "land" : "finish", me, part ? NULL : "done");
            bool started = Step(0, NULL, "start", NULL, NULL, NULL);
            bool there = CountIn(nob_temp_sprintf("%s/%s", P, own), "the change") == 1;
            bool want = !part || step >= 7;     // (a part that didn't land runs again)
            char *line = BundleValue(me, "parts.txt", "1 "), *md = Slurp(nob_temp_sprintf("%s/%s/parts.md", gR, me));
            bool good = started && there == want && StateIs(me, part ? "queued" : "done") && CountIn(map, nob_temp_sprintf("# hand %d-%d", part, step)) == 1 &&
                        (!part || ((*line != 0) == want && (strstr(md, "a part") != NULL) == want)) && !Exists(me, "landing.txt");
            Expect(good, "%s, stopped after step %d: %s", part ? "a part" : "the end", step,
                   !part ? "done, in the map once" : want ? "the part counts as landed, queued for the rest" : "the part didn't land, queued to run again");
            char *landed = NULL, *hand = NULL;
            GitT(&landed, P, "log", "--format=%h", nob_temp_sprintf("--grep=^Request: %s$", me), NULL);
            Expect((*landed != 0) == want && !strchr(landed, '\n'), "... %s", want ? "one commit" : "no commit");
            GitT(&hand, P, "status", "--porcelain", NULL);
            if (part) Step(0, NULL, "finish", me, "cancelled", NULL);
            if (*hand) GitT(NULL, P, "commit", "-q", "-a", "-m", "hand", NULL);     // (step 1 came before the hand edits' commit)
            commits += 1 + (*landed != 0);
            free(hand);
            free(landed);
            free(line);
            free(md);
            free(copy);
            free(own);
            free(me);
        }
    }
    ParEnd(P, commits, "after sixteen stops");
    free(map);
    free(P);

    // step 7 cut in the middle: some of the new commit's files are there, HEAD is still the old one
    for (int hand = 0; hand < 2; hand++) {
        ParFolder(hand ? "half-hand" : "half");
        P = SlotPackage(hand ? "par_half_hand" : "par_half");
        const char *H = "2026-01-01_000051_h";
        ChatBundle(H, P, "t", false, NULL);
        Step(0, NULL, "claim", H, NULL, NULL);
        char *copy = CopyOf(H);
        Slot(copy, 1, "box 0 0 0 1 1 1 # h");
        AppendLine(nob_temp_sprintf("%s/new.txt", copy), "new");
        AppendLine(nob_temp_sprintf("%s/MAP.md", copy), "- brief h");
        Result(H);
        StopAfter("6", "finish", H, "done");
        Slot(P, 1, "box 0 0 0 1 1 1 # h");
        AppendLine(nob_temp_sprintf("%s/new.txt", P), "new");
        if (hand) {
            AppendLine(nob_temp_sprintf("%s/MAP.md", P), "my own line");
            char *head = HeadOf(P), *was = NULL, *is = NULL;
            GitT(&was, P, "diff", NULL);
            Step(1, "MAP.md: neither the old nor the new file", "start", NULL, NULL, NULL);
            GitT(&is, P, "diff", NULL);
            char *now = HeadOf(P);
            struct stat st;
            Expect(strcmp(head, now) == 0 && strcmp(was, is) == 0 && stat(nob_temp_sprintf("%s/new.txt", P), &st) == 0 && StateIs(H, "claimed"),
                   "cut in the middle and a hand edit in a third file: exit 1, nothing touched, still claimed");
            free(now);
            free(head);
            free(was);
            free(is);
        } else {
            Step(0, NULL, "start", NULL, NULL, NULL);
            Expect(StateIs(H, "done") && CountIn(MapOf(P), "# h") == 1 && CountIn(nob_temp_sprintf("%s/MAP.md", P), "- brief h") == 1, "cut in the middle: put back, landed again, done");
            CheckHistory(H, P, "done", true, false);
            ParEnd(P, 1, "... no hand edits' commit was made of the half");
        }
        free(copy);
        free(P);
    }

    // the scratch folder was emptied while nothing ran: finished work without its copy can't land, so it runs again
    ParFolder("lost");
    P = SlotPackage("par_lost");
    const char *L1 = "2026-01-01_000055_lost";
    ChatBundle(L1, P, "t", false, NULL);
    Step(0, NULL, "claim", L1, NULL, NULL);
    char *lost = CopyOf(L1);
    Slot(lost, 1, "box 0 0 0 1 1 1 # lost");
    Result(L1);
    GitT(NULL, P, "worktree", "remove", "--force", lost, NULL);
    Step(0, "claimed -> queued", "start", NULL, NULL, NULL);
    Step(0, "work copy ", "claim", L1, NULL, NULL);
    Expect(StateIs(L1, "claimed") && Exists(L1, "result-earlier.md") && !Exists(L1, "result.md"), "a copy that is gone: queued again; the old result.md is set aside at the claim");
    Step(0, NULL, "finish", L1, "cancelled", NULL);
    ParEnd(P, 0, "... nothing landed");
    free(lost);
    free(P);

    // stopped during a merge: the end lands again from its own change; a part starts anew
    for (int part = 0; part < 2; part++) {
        ParFolder(part ? "merging-part" : "merging");
        P = SlotPackage(part ? "par_merging_part" : "par_merging");
        const char *M1 = "2026-01-01_000061_m1", *M2 = "2026-01-01_000062_m2";
        ChatBundle(M1, P, "t", false, NULL);
        ChatBundle(M2, P, "t", false, NULL);
        Step(0, NULL, "claim", M1, NULL, NULL);
        Step(0, NULL, "claim", M2, NULL, NULL);
        char *c1 = CopyOf(M1), *c2 = CopyOf(M2);
        Slot(c1, 1, "box 0 0 0 1 1 1 # m1");
        Slot(c2, 1, "box 0 0 0 2 1 1 # m2");
        Result(M1);
        Step(0, NULL, "finish", M1, "done", NULL);
        if (part) AppendLine(nob_temp_sprintf("%s/%s/parts.md", gR, M2), "m2 one");
        else Result(M2);
        Step(3, "conflict", part ? "land" : "finish", M2, part ? NULL : "done", NULL);
        Step(0, NULL, "merge", M2, NULL, NULL);
        AppendLine(MapOf(c2), "a merge agent's half-done work");
        Step(0, NULL, "start", NULL, NULL, NULL);
        if (part) {
            Expect(StateIs(M2, "queued") && RowHas(M2, " work=none landing=none "), "a part, stopped during its merge: queued again, the copy gone");
            Step(0, NULL, "finish", M2, "cancelled", NULL);
        } else {
            Expect(StateIs(M2, "claimed") && !RowHas(M2, " landing=merging "), "the end, stopped during its merge: still claimed, to be merged again");
            Step(3, "conflict", "finish", M2, "done", NULL);
            Expect(CountIn(MapOf(c2), "half-done") == 0 && CountIn(MapOf(c2), "# m2") == 1, "... the copy is the conflict again, without the half-done merge");
            Step(0, NULL, "merge", M2, NULL, NULL);
            // its merge agent asks: only the answer lets it land
            Step(0, NULL, "set", M2, "question", NULL);
            if (Step(2, "its merge asked the developer", "finish", M2, "done", NULL) && StateIs(M2, "question") && RowHas(M2, " landing=waiting "))
                Ok("... its merge asked: finish done is refused until the answer");
            Step(0, NULL, "set", M2, "claimed", NULL);
            Step(3, "conflict", "finish", M2, "done", NULL);
            Step(0, NULL, "merge", M2, NULL, NULL);
            KeepBothSides(MapOf(c2));
            Step(0, NULL, "finish", M2, "done", NULL);
            Expect(CountIn(MapOf(P), "# m1") == 1 && CountIn(MapOf(P), "# m2") == 1, "... merged and landed");
        }
        ParEnd(P, part ? 1 : 2, "after a stop during a merge");
        free(c1);
        free(c2);
        free(P);
    }
}

// Waits until all are final; the real package has to load the whole time
static bool WaitLoading(int seconds, const char *pkg, const char **ids, size_t count)
{
    bool loads = true;
    int looks = 0;
    for (time_t t0 = time(NULL); !AllFinal(ids, count); Sleep(0.05)) {
        if (time(NULL) - t0 >= seconds) { Bad("not finished after %d s", seconds); break; }
        loads = Loads(pkg) && loads;
        looks++;
    }
    Expect(loads, "the real package loaded every time (%d looks)", looks);
    return loads;
}

// How many lines of a stub coordinator's output hold both texts
static int Lines(const char *path, const char *a, const char *b)
{
    char *all = Slurp(path);
    int n = 0;
    for (char *line = all; *line; ) {
        size_t len = strcspn(line, "\n");
        n += Contains(line, len, a) && Contains(line, len, b);
        line += len + (line[len] == '\n');
    }
    free(all);
    return n;
}

static void ParStub(void)
{
    SavedEnv work = SetEnvFor("MONOLITH_STUB_WORK", "3"), room = SetEnvFor("MONOLITH_GPU_FREE", "20000");
    Echo("14.5 the stub coordinator: conflicts, one merge at a time, a contradiction, a merge that fails, parts");
    ParFolder("stub");
    char *P = SlotPackage("par_stub"), *map = strdup(MapOf(P));
    const char *out = strdup(nob_temp_sprintf("%s/stub-par.out", gT));

    // three side by side, then two conflicts at the same time with a fourth that works on
    const char *w[] = {"2026-01-01_000071_w1", "2026-01-01_000072_w2", "2026-01-01_000073_w3", "2026-01-01_000074_w4", "2026-01-01_000075_w5"};
    ChatBundle(w[0], P, "[box:1] [brief]", false, NULL);
    ChatBundle(w[1], P, "[box:1] [brief]", false, NULL);
    ChatBundle(w[2], P, "[box:1] [brief]", false, NULL);
    ChatBundle(w[3], P, "[box:2]", false, NULL);
    ChatBundle(w[4], P, "[id:9] [box:3]", false, NULL);
    SavedEnv longer = SetEnvFor("MONOLITH_STUB_WORK", "8");     // (all five are claimed before the first ends, also on a busy machine)
    pid_t stub = StartStub(out);
    WaitLoading(120, P, w, 5);
    RestoreEnv(longer);
    Show(w, 5);
    Expect(Overlap(w[0], w[1]) == 0 && Overlap(w[1], w[2]) == 0 && Overlap(w[0], w[3]) == 0, "five requests on one package at the same time");
    bool all = true;
    for (int i = 0; i < 5; i++) all = all && StateIs(w[i], "done") && CountIn(map, nob_temp_sprintf("# %s", w[i])) == 1;
    Expect(all, "all done, every change is in the map once, also of the three on one line");
    Expect(Lines(out, "merge ", " start") == 2 && Lines(out, "merge ", ": MERGED") == 2, "two merge agents, one for each conflict");
    // never two at once: a start, its end, the next start
    char *text = Slurp(out), *m1 = strstr(text, " start\n") ? strstr(text, "merge ") : NULL;
    int open = 0, most = 0;
    for (char *line = text; *line;) {
        size_t len = strcspn(line, "\n");
        if (Contains(line, len, " merge ") && Contains(line, len, " start")) open++;
        else if (Contains(line, len, " merge ") && Contains(line, len, ": MERGED")) open--;
        most = open > most ? open : most;
        line += len + (line[len] == '\n');
    }
    Expect(m1 && most == 1, "never two merge agents at the same time");
    free(text);
    for (int i = 0; i < 5; i++) CheckHistory(w[i], P, "done", true, false);
    ParEnd(P, 5, "after two conflicts");

    // a contradiction: the merge agent asks, another one lands meanwhile, the answer finishes it
    const char *q[] = {"2026-01-01_000076_q1", "2026-01-01_000077_q2", "2026-01-01_000078_q3"};
    ChatBundle(q[0], P, "[box:4]", false, NULL);
    ChatBundle(q[1], P, "[box:4] [merge-ask]", false, NULL);
    Expect(WaitState(q[1], "question", 60) && RowHas(q[1], " landing=waiting landing-for=finish "), "the merge agent asks: question, landing=waiting");
    ChatBundle(q[2], P, "[box:5]", false, NULL);
    const char *third[] = {q[2]};
    WaitLoading(40, P, third, 1);
    Expect(StateIs(q[2], "done") && StateIs(q[1], "question") && CountIn(map, q[2]) == 1 && CountIn(map, q[1]) == 0, "another request lands while it waits");
    char *answer = ChatFile("par-answer.txt", "both", 4);
    Step(0, NULL, "answer", q[1], answer, NULL);
    const char *second[] = {q[1]};
    WaitLoading(60, P, second, 1);
    Expect(StateIs(q[1], "done") && CountIn(map, q[0]) == 1 && CountIn(map, q[1]) == 1, "the answer: merged and landed, both changes are there");
    ParEnd(P, 8, "after the question");

    // a merge that fails twice; the same id twice
    const char *f[] = {"2026-01-01_000081_f1", "2026-01-01_000082_f2"};
    ChatBundle(f[0], P, "[box:6]", false, NULL);
    ChatBundle(f[1], P, "[box:6] [merge-fail]", false, NULL);
    WaitLoading(60, P, f, 2);
    Expect(StateIs(f[0], "done") && StateIs(f[1], "failed") && CountIn(map, f[1]) == 0 && FileHas(nob_temp_sprintf("%s/%s/unlanded.patch", gR, f[1]), Contains, f[1]) &&
               Lines(out, "merge ", nob_temp_sprintf("%s: FAILED", f[1])) == 2, "two failed merges: failed, nothing of it in the map, its change in unlanded.patch");
    ParEnd(P, 9, "after the failed merge");
    const char *d[] = {"2026-01-01_000083_d1", "2026-01-01_000084_d2"};
    ChatBundle(d[0], P, "[id:12] [box:7]", false, NULL);
    ChatBundle(d[1], P, "[id:12] [box:8]", false, NULL);
    WaitLoading(60, P, d, 2);
    Expect(StateIs(d[0], "done") && StateIs(d[1], "done") && CountIn(map, "id 12 ") == 1 && CountIn(map, d[0]) == 1 && CountIn(map, d[1]) == 1 &&
               FileHas(gLog, Contains, nob_temp_sprintf("landing-load-failed %s", d[1])), "the same id twice: the merge agent changes the second, both land");
    ParEnd(P, 11, "after the same id twice");
    StopStub(stub);
    free(map);
    free(P);

    // three parts, another request lands in between, a hand edit during the run; then stopped during a merge and during work
    ParFolder("stub-parts");
    P = SlotPackage("par_stub_parts");
    map = strdup(MapOf(P));
    out = strdup(nob_temp_sprintf("%s/stub-par-parts.out", gT));
    const char *p[] = {"2026-01-01_000091_p1", "2026-01-01_000092_p2"};
    ChatBundle(p[0], P, "[parts:3] [box:1]", false, NULL);
    stub = StartStub(out);
    bool part1 = WaitText(out, nob_temp_sprintf("part %s landed", p[0]), 30);
    Expect(part1 && CountIn(map, p[0]) == 1 && StateIs(p[0], "claimed"), "part 1 is in the real map while the request goes on");
    ChatBundle(p[1], P, "[box:5]", false, NULL);
    AppendLine(nob_temp_sprintf("%s/hand.txt", P), "by hand");
    WaitLoading(60, P, p, 2);
    Expect(StateIs(p[0], "done") && StateIs(p[1], "done") && CountIn(map, p[0]) == 3 && CountIn(map, p[1]) == 1, "three parts and the other request are in the map");
    char *subjects = NULL;
    GitT(&subjects, P, "log", "--reverse", "--format=%s", NULL);
    char *s1 = strstr(subjects, "p1 (part 1)"), *s2 = strstr(subjects, "p2: "), *s3 = strstr(subjects, "p1: ");
    Expect(s1 && s2 && s3 && s1 < s2 && s2 < s3 && strstr(subjects, "Hand edits before request "), "the other one landed between its parts, the hand edit is a commit of its own");
    free(subjects);
    PartPatches(p[0], P, 3);
    ParEnd(P, 5, "after three parts");

    const char *k[] = {"2026-01-01_000093_k1", "2026-01-01_000094_k2", "2026-01-01_000095_k3"};
    ChatBundle(k[0], P, "[box:6]", false, NULL);
    ChatBundle(k[1], P, "[box:6]", false, NULL);
    ChatBundle(k[2], P, "[parts:2] [box:7]", false, NULL);
    Expect(WaitText(out, nob_temp_sprintf("merge %s start", k[1]), 40), "a merge agent works");
    StopStub(stub);
    Expect(RowHas(k[1], " landing=merging "), "the coordinator is stopped in the middle of it");
    stub = StartStub(out);
    WaitLoading(90, P, k, 3);
    Expect(StateIs(k[0], "done") && StateIs(k[1], "done") && StateIs(k[2], "done") && CountIn(map, k[0]) == 1 && CountIn(map, k[1]) == 1 && CountIn(map, k[2]) == 2,
           "the next one merges again; every change is in the map once");
    ParEnd(P, 9, "after the stop during a merge");
    StopStub(stub);

    // an organize request waits for the older ones and holds up the newer ones
    ParFolder("stub-organize");
    const char *g[] = {"2026-01-01_000101_g1", "2026-01-01_000102_g2", "2026-01-01_000103_g3"};
    ChatBundle(g[0], P, "t", false, NULL);
    ChatBundle(g[1], P, "t", false, "  \"kind\": \"organize\",\n");
    ChatBundle(g[2], P, "t", false, NULL);
    out = strdup(nob_temp_sprintf("%s/stub-par-organize.out", gT));
    stub = StartStub(out);
    if (!WaitFor(60, AllFinal, g, 3)) Bad("not finished after 60 s");
    Expect(Overlap(g[0], g[1]) == 1 && Overlap(g[1], g[2]) == 1 && ClaimTime(g[1]) < ClaimTime(g[2]), "an organize request runs alone on its package, in its turn");
    StopStub(stub);
    free(map);
    free(P);
    RestoreEnv(room);
    RestoreEnv(work);
}

// Work that was lost, or could be, before 2026-12-22's independent test of the landing found it
static void ParNothingLost(void)
{
    Echo("14.7 nothing gets lost: a conflict without markers, a killed git's locks, an unfinished merge, two endings at once, an old commit");
    ParFolder("kept");
    char *P = SlotPackage("par_kept"), *texture = strdup(nob_temp_sprintf("%s/tile.bin", P));
    const char *B1 = "2026-01-01_000071_b1", *B2 = "2026-01-01_000072_b2", *F = "2026-01-01_000073_f", *G = "2026-01-01_000074_g",
               *H = "2026-01-01_000075_h", *O = "2026-01-01_000076_o";

    // both make the same binary file: git puts no markers in it
    ChatBundle(B1, P, "t", false, NULL);
    ChatBundle(B2, P, "t", false, NULL);
    Step(0, NULL, "claim", B1, NULL, NULL);
    Step(0, NULL, "claim", B2, NULL, NULL);
    char *c1 = CopyOf(B1), *c2 = CopyOf(B2);
    nob_write_entire_file(nob_temp_sprintf("%s/tile.bin", c1), "FIRST\0\n", 7);
    nob_write_entire_file(nob_temp_sprintf("%s/tile.bin", c2), "SECOND\0\n", 8);
    Result(B1);
    Result(B2);
    Step(0, NULL, "finish", B1, "done", NULL);
    Step(3, "conflict", "finish", B2, "done", NULL);
    Step(0, NULL, "merge", B2, NULL, NULL);
    Expect(FileHas(nob_temp_sprintf("%s/%s/landing.md", gR, B2), Contains, "- tile.bin (no conflict markers in it)") &&
               FileHas(nob_temp_sprintf("%s/%s/own-change.patch", gR, B2), Contains, "tile.bin"), "a binary conflict: landing.md marks it, own-change.patch has the request's change");
    if (Step(3, "merge.md doesn't say what became of tile.bin", "finish", B2, "done", NULL) && StateIs(B2, "claimed")) Ok("... nobody decided: it does not land");
    Step(0, NULL, "merge", B2, NULL, NULL);
    nob_write_entire_file(nob_temp_sprintf("%s/tile.bin", c2), "SECOND\0\n", 8);
    AppendLine(nob_temp_sprintf("%s/%s/merge.md", gR, B2), "tile.bin: took the second");
    Step(0, NULL, "finish", B2, "done", NULL);
    Expect(FileHas(texture, StartsWith, "SECOND"), "... decided and named in merge.md: it lands");

    // the locks of a killed git: in the bundle, and the copy's own
    ChatBundle(F, P, "t", false, NULL);
    Step(0, NULL, "claim", F, NULL, NULL);
    char *c = CopyOf(F), *head = NULL;
    Slot(c, 2, "# f");
    Result(F);
    AppendLine(nob_temp_sprintf("%s/%s/map-index.lock", gR, F), "");
    GitT(&head, c, "rev-parse", "--path-format=absolute", "--git-path", "HEAD.lock", NULL);
    AppendLine(head, "");
    Step(0, NULL, "finish", F, "done", NULL);
    Expect(CountIn(MapOf(P), "# f") == 1, "locks of a killed git in the bundle and the copy: it lands all the same");
    free(head);
    free(c);

    // a copy that can't be read is kept, never thrown away
    ChatBundle(G, P, "t", false, NULL);
    Step(0, NULL, "claim", G, NULL, NULL);
    c = CopyOf(G);
    Slot(c, 3, "# g");
    char *link = strdup(nob_temp_sprintf("%s/.git", c)), *away = strdup(nob_temp_sprintf("%s/%s/git-link", gR, G));
    rename(link, away);
    Step(1, "is kept", "finish", G, "failed", NULL);
    Expect(StateIs(G, "claimed") && CountIn(MapOf(c), "# g") == 1, "failed, but its change can't be read: exit 1, the copy is still there");
    rename(away, link);
    Step(0, NULL, "finish", G, "failed", NULL);
    Expect(FileHas(nob_temp_sprintf("%s/%s/unlanded.patch", gR, G), Contains, "+# g"), "... readable again: failed, the change is in unlanded.patch");
    free(link);
    free(away);
    free(c);

    // the developer's own merge is not finished in the package
    ChatBundle(H, P, "t", false, NULL);
    Step(0, NULL, "claim", H, NULL, NULL);
    c = CopyOf(H);
    Slot(c, 4, "# h");
    Result(H);
    char *branch = NULL;
    GitT(&branch, P, "symbolic-ref", "--short", "HEAD", NULL);
    GitT(NULL, P, "checkout", "-q", "-b", "theirs", NULL);
    Slot(P, 5, "# theirs");
    GitT(NULL, P, "commit", "-q", "-a", "-m", "theirs", NULL);
    GitT(NULL, P, "checkout", "-q", branch, NULL);
    Slot(P, 5, "# mine");
    GitT(NULL, P, "commit", "-q", "-a", "-m", "mine", NULL);
    GitT(NULL, P, "merge", "-q", "theirs", NULL);
    if (Step(1, "a git merge is not finished", "finish", H, "done", NULL) && Exists(H, "result.md") && StateIs(H, "claimed")) Ok("an unfinished merge in the package: exit 1, said");
    char *unmerged = NULL;
    GitT(&unmerged, P, "ls-files", "-u", NULL);
    Expect(*unmerged != 0, "... and still the developer's to finish");
    ChatBundle(O, P, "t", false, NULL);
    if (Step(1, "a git merge is not finished", "claim", O, NULL, NULL) && StateIs(O, "queued")) Ok("... a claim says the same and stays queued");
    GitT(NULL, P, "merge", "--abort", NULL);
    Step(0, NULL, "finish", H, "done", NULL);
    free(unmerged);
    free(branch);
    free(c);

    // a subagent checked out an older commit in its copy
    Step(0, NULL, "claim", O, NULL, NULL);
    c = CopyOf(O);
    GitT(NULL, c, "checkout", "-q", "HEAD~1", NULL);
    Slot(c, 6, "# o");
    Result(O);
    Step(0, NULL, "finish", O, "done", NULL);
    Expect(CountIn(MapOf(P), "# o") == 1 && CountIn(MapOf(P), "# h") == 1, "an older commit checked out in a copy: what landed since stays");
    free(c);

    // two endings at the same moment: only one counts, and the bundle says what the map has
    bool same = true;
    int landed = 0;
    for (int i = 0; i < 6; i++) {
        const char *id = nob_temp_sprintf("2026-01-01_00008%d_r", i), *file = nob_temp_sprintf("race-%d.txt", i);
        ChatBundle(id, P, "t", false, NULL);
        Step(0, NULL, "claim", id, NULL, NULL);
        c = CopyOf(id);
        AppendLine(nob_temp_sprintf("%s/%s", c, file), id);
        Result(id);
        pid_t pids[2];
        for (int k = 0; k < 2; k++) {
            fflush(NULL);
            if ((pids[k] = fork()) == 0) {
                int status;
                free(QueueRun(&status, "finish", id, k ? "cancelled" : "done", NULL));
                _exit(0);
            }
        }
        for (int k = 0; k < 2; k++) waitpid(pids[k], NULL, 0);
        bool in = CountIn(nob_temp_sprintf("%s/%s", P, file), id) == 1;
        same = same && StateIs(id, in ? "done" : "cancelled");
        landed += in;
        free(c);
    }
    Expect(same, "done and cancelled at the same moment, six times: the state says what is in the map (%d landed)", landed);
    ParEnd(P, 6 + landed, "after all of it");
    free(texture);
    free(c1);
    free(c2);
    free(P);
}

static void ParRunner(void)
{
    Echo("14.6 the request runner: a merge session, its question, a part, a stop during a merge");
    const char *agentLog = strdup(nob_temp_sprintf("%s/agent-par.log", gT));
    SavedEnv env[] = {
        SetEnvFor("MONOLITH_AI", "opencode"), SetEnvFor("MONOLITH_AI_PROGRAM", ToolProgram("stub-agent")), SetEnvFor("MONOLITH_STUB_AGENT_LOG", agentLog),
        SetEnvFor("MONOLITH_STUB_WORK", "2"), SetEnvFor("MONOLITH_MODEL_HEAVY", "other/heavy"), SetEnvFor("MONOLITH_GPU_FREE", "20000"),
        SetEnvFor("MONOLITH_AI_TIMEOUT", "60"), SetEnvFor("MONOLITH_AI_IDLE", "10"), SetEnvFor("MONOLITH_MODEL", ""),
    };
    ParFolder("runner");
    char *P = SlotPackage("par_runner"), *edits = strdup(nob_temp_sprintf("%s/stub-edit.txt", P));
    char *a = RunnerBundle(1, "a", P, "[edit] one", NULL), *b = RunnerBundle(2, "b", P, "[edit] two", NULL), *c = RunnerBundle(3, "c", P, "[parts:3] long", NULL);
    Runner run = StartRunner();
    const char *first[] = {a, b, c};
    WaitLoading(60, P, first, 3);
    Show(first, 3);
    Expect(Overlap(a, b) == 0 && Overlap(a, c) == 0, "three on one package at the same time");
    Expect(StateIs(a, "done") && StateIs(b, "done") && CountIn(edits, a) == 1 && CountIn(edits, b) == 1, "two that change the same file: both are in the map");
    // (whichever of the two landed second: they start together, and a busy computer decides)
    bool mergedA = FileHas(run.out, Contains, "] a: merge session started on "), mergedB = FileHas(run.out, Contains, "] b: merge session started on ");
    const char *merged = mergedA ? a : b;
    Expect(mergedA != mergedB, "a merge session of its own did it, for the one that landed second (%s)", mergedA ? "a" : "b");
    bool three = true;
    for (int i = 1; i <= 3; i++) three = three && CountIn(nob_temp_sprintf("%s/stub-part-%d.txt", P, i), c) == 1;
    Expect(StateIs(c, "done") && three && FileHas(nob_temp_sprintf("%s/%s/parts.txt", gR, c), StartsWith, "2 "), "PART: two parts landed, the session went on, done");
    PartPatches(c, P, 3);
    ParEnd(P, 5, "after the merge and the parts");
    char *asks = Slurp(nob_temp_sprintf("%s/%s/session/1-prompt.txt", gR, c)), *merges = Slurp(nob_temp_sprintf("%s/%s/merge/1-prompt.txt", gR, merged));
    Expect(strstr(asks, nob_temp_sprintf("/request-work/%s/par_runner", c)) && strstr(asks, P) && !strstr(asks, "<copy>") && !strstr(asks, "<package>") &&
               !strstr(asks, "An earlier session") && strstr(merges, nob_temp_sprintf("/request-work/%s/par_runner", merged)) && !strstr(merges, "<copy>") &&
               !strstr(merges, "has answered"), "the prompts name the copy and the package it stands for, no placeholder is left");
    free(asks);
    free(merges);

    // it gives up, with a result.md and a half-done edit
    char *up = RunnerBundle(14, "up", P, "[edit] [give-up] never mind", NULL);
    ExpectEnd(up, "failed", "Not in the map: ", "FAILED with a result.md: failed");
    Expect(CountIn(edits, up) == 0 && FileHas(nob_temp_sprintf("%s/%s/unlanded.patch", gR, up), Contains, up), "... its half-done edit is not in the map but in unlanded.patch");

    // (from here the second of each pair also has [quiet], 4 more seconds: it must be the one that lands last and
    // needs the merge, also on a busy computer)
    // the merge session asks; the answer goes to the next one
    char *d = RunnerBundle(4, "d", P, "[edit] three", NULL), *e = RunnerBundle(5, "e", P, "[edit] [quiet] [merge-ask] four", NULL);
    bool asked = WaitState(e, "question", 40);
    char *dora = RunnerBundle(6, "f", P, "[parts:1] beside it", NULL);
    ExpectEnd(dora, "done", "Stub agent:", "another request lands while the merge's question waits");
    char *answer = ChatFile("par-runner-answer.txt", "both of them", 12);
    Step(0, NULL, "answer", e, answer, NULL);
    ExpectEnd(e, "done", "Stub agent:", asked ? "the merge session asked, the answer went to the next one" : "the merge session did not ask");
    Expect(CountIn(edits, d) == 1 && CountIn(edits, e) == 1, "both edits are in the map");
    ParEnd(P, 8, "after the merge's question");

    // two merges fail; then the runner is killed during a merge and started again
    char *g = RunnerBundle(7, "g", P, "[edit] five", NULL), *h = RunnerBundle(8, "h", P, "[edit] [quiet] [merge-fail] six", NULL);
    ExpectEnd(h, "failed", "", "two merge sessions that fail");
    Expect(StateIs(g, "done") && CountIn(edits, h) == 0 && Exists(h, "unlanded.patch"), "... nothing of it is in the map");
    char *k = RunnerBundle(9, "k", P, "[edit] seven", NULL), *l = RunnerBundle(10, "l", P, "[edit] eight", NULL);
    bool merging = false;
    for (time_t t0 = time(NULL); !merging && time(NULL) - t0 < 40; Sleep(0.1)) merging = RowHas(l, " landing=merging ") || RowHas(k, " landing=merging ");
    char *runOut = strdup(run.out);
    EndRunner(&run, SIGTERM);
    run = StartRunner();
    const char *last[] = {k, l};
    WaitLoading(60, P, last, 2);
    Expect(merging && StateIs(k, "done") && StateIs(l, "done") && CountIn(edits, k) == 1 && CountIn(edits, l) == 1, "the runner stopped during a merge: the next one finishes it, each edit once (see %s)", runOut);
    ParEnd(P, 11, "after the runner's restart");

    // cancelled during its merge
    char *m = RunnerBundle(11, "m", P, "[edit] nine", NULL), *n = RunnerBundle(12, "n", P, "[edit] [quiet] ten", NULL);
    merging = false;
    for (time_t t0 = time(NULL); !merging && time(NULL) - t0 < 40; Sleep(0.1)) merging = RowHas(n, " landing=merging ");
    AppendLine(nob_temp_sprintf("%s/%s/cancel", gR, n), "2026-01-01T00:00:00");
    ExpectEnd(n, "cancelled", "Not in the map: Cancelled by the developer", merging ? "cancelled during its merge" : "no merge to cancel");
    Expect(merging && StateIs(m, "done") && CountIn(edits, m) == 1 && CountIn(edits, n) == 0 && FileHas(nob_temp_sprintf("%s/%s/unlanded.patch", gR, n), Contains, n), "... the map has nothing of it, unlanded.patch has its change");
    ParEnd(P, 12, "after the cancel");

    // stopped after a part: the next session is told what is done, and does only the rest
    char *o = RunnerBundle(13, "o", P, "[parts:2] long again", NULL);
    WaitText(nob_temp_sprintf("%s/%s/parts.txt", gR, o), "1 ", 30);
    EndRunner(&run, SIGTERM);
    run = StartRunner();
    ExpectEnd(o, "done", "Stub agent:", "stopped after a part");
    bool told = false;
    for (int i = 2; i <= 3; i++) told = told || FileHas(nob_temp_sprintf("%s/%s/session/%d-prompt.txt", gR, o, i), StartsWith, "An earlier session worked on this request");
    Expect(told && CountIn(nob_temp_sprintf("%s/stub-part-1.txt", P), o) == 1 && CountIn(nob_temp_sprintf("%s/stub-part-2.txt", P), o) == 1,
           "... the new session's prompt has the going on paragraph, each part is in the map once");
    PartPatches(o, P, 2);
    ParEnd(P, 14, "after the stop between two parts");
    int ended = EndRunner(&run, 0);
    Expect(ended == 0, "`stop`: the runner ended (exit %d)", ended);
    for (size_t i = NOB_ARRAY_LEN(env); i > 0; i--) RestoreEnv(env[i - 1]);
}

static void ParallelCases(void)
{
    const char *R = gR, *L = gLog;
    SavedEnv rd = SetEnvFor("MONOLITH_REQUESTS_DIR", gR), tmp = SetEnvFor("MONOLITH_TMP", ToolEnv("MONOLITH_TMP", ""));
    ParLoad();
    ParReady();
    ParLand();
    ParParts();
    ParRecover();
    ParStub();
    ParNothingLost();
    ParRunner();
    RestoreEnv(tmp);
    RestoreEnv(rd);
    gR = R;
    gLog = L;
}

// #endregion

int main(int argc, char **argv)
{
    ToolInit(argv, "test-coordinator", "test-coordinator");
    // cd "$ROOT": monolith, the bundles' paths and the messages are relative to the repo root
    if (chdir(gToolRoot) != 0) ToolDie(1, "cd %s: %s", gToolRoot, strerror(errno));
    // the parts don't depend on each other and may run at the same time; none named: all of them
    bool keep = false, mainPart = false, limitPart = false, historyPart = false, approvalPart = false, chatPart = false, parallelPart = false;
    bool opencodePart = false, opencodeFaults = false, codexPart = false, codexFaults = false;
    for (int i = 1; i < argc; i++) {
        keep = keep || strcmp(argv[i], "--keep") == 0;
        bool runner = strcmp(argv[i], "--runner") == 0;
        mainPart = mainPart || strcmp(argv[i], "--main") == 0;
        limitPart = limitPart || strcmp(argv[i], "--limit") == 0;
        historyPart = historyPart || strcmp(argv[i], "--history") == 0;
        approvalPart = approvalPart || strcmp(argv[i], "--approval") == 0;
        chatPart = chatPart || strcmp(argv[i], "--chat") == 0;
        parallelPart = parallelPart || strcmp(argv[i], "--parallel") == 0;
        opencodePart = opencodePart || runner || strcmp(argv[i], "--opencode") == 0;
        opencodeFaults = opencodeFaults || runner || strcmp(argv[i], "--opencode-faults") == 0;
        codexPart = codexPart || runner || strcmp(argv[i], "--codex") == 0;
        codexFaults = codexFaults || runner || strcmp(argv[i], "--codex-faults") == 0;
    }

    if (!mainPart && !limitPart && !historyPart && !approvalPart && !chatPart && !parallelPart && !opencodePart && !opencodeFaults && !codexPart && !codexFaults)
        mainPart = limitPart = historyPart = approvalPart = chatPart = parallelPart = opencodePart = opencodeFaults = codexPart = codexFaults = true;

    // what the test needs: monolith, flock (the editor's lock wrapper uses it), gio (the scratch folder goes to
    // the trash at the end, and the editor refuses to start a coordinator without it), the three programs
    gGame = strdup(nob_temp_sprintf("%s/build/linux/monolith", gToolRoot));
    if (access(gGame, X_OK) != 0) ToolDie(1, "%s missing (./build.sh)", gGame);
    ToolNeed("flock", "the editor's coordinator lock needs it; install util-linux and run again");
    ToolNeedGio();
    const char *terminal = strdup(ToolProgram("stub-terminal"));
    const char *claude = strdup(ToolProgram("stub-coordinator"));
    ToolProgram("request-queue");  // stub-coordinator runs it: say now, not inside coordinator.out

    // the scratch folder build/coordinator-test/<YYYYmmddHHMMSS>-<pid>/requests (the pid: parts started together)
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d%H%M%S", &tm);
    gT = strdup(nob_temp_sprintf("%s/build/coordinator-test/%s-%ld", gToolRoot, stamp, (long)getpid()));
    gR = strdup(nob_temp_sprintf("%s/requests", gT));
    gLog = strdup(nob_temp_sprintf("%s/.coordinator/log", gR));
    if (!ToolMkdirP(gR)) return 1;

    // the environment every monolith run and its children see
    setenv("MONOLITH_REQUESTS_DIR", gR, 1);
    setenv("MONOLITH_TERMINAL", terminal, 1);
    setenv("MONOLITH_STUB_RUN", nob_temp_sprintf("%s/coordinator.out", gT), 1);
    setenv("MONOLITH_STUB_OPENED", nob_temp_sprintf("%s/opened.txt", gT), 1);
    setenv("MONOLITH_CLAUDE", claude, 1);
    setenv("MONOLITH_WORKSPACE", "", 1);
    setenv("MONOLITH_LAUNCH", "coordinator", 1);
    setenv("MONOLITH_STUB_WORK", "6", 1);
    setenv("MONOLITH_CLASSIFIER", "off", 1);
    // sections 1-9 count terminals across editor runs: each run leaves the coordinator open (section 10 tests
    // the default, which closes an idle coordinator on exit)
    setenv("MONOLITH_CLOSE_ON_EXIT", "0", 1);
    setenv("MONOLITH_NOTIFY", "", 1);   // no notes on the developer's desktop (section 12 has a stub for them)
    // the work copies in the test's own folder; the computer's readings out of the way (3 requests at once)
    setenv("MONOLITH_TMP", nob_temp_sprintf("%s/tmp", gT), 1);
    setenv("MONOLITH_GPU_FREE", "?", 1);
    setenv("MONOLITH_CPU_LOAD", "?", 1);
    setenv("MONOLITH_MEM_AVAILABLE", "?", 1);
    setenv("MONOLITH_SHOTS_WAITING", "?", 1);
    unsetenv("MONOLITH_LOAD_TIME");
    unsetenv("MONOLITH_SHOT_LOCKS");
    unsetenv("MONOLITH_AI_PARALLEL");
    unsetenv("MONOLITH_LAND_STOP");
    unsetenv("MONOLITH_CLOSE_METHOD");
    unsetenv("MONOLITH_STUB_LOG");
    unsetenv("MONOLITH_CLAUDE_ARGS");
    unsetenv("MONOLITH_MODEL");
    // the developer's accounts stay out (sections 7 and 8 set their own)
    unsetenv("MONOLITH_CLAUDE_FALLBACK");
    unsetenv("MONOLITH_CLAUDE_ENV");
    unsetenv("MONOLITH_ACCOUNT");
    unsetenv("MONOLITH_STUB_LIMITED");
    unsetenv("MONOLITH_STUB_COORD_LIMIT");
    unsetenv("MONOLITH_LIMIT_RETRY");
    // the map history's commits (docs/request-queue.md section 4a) under an identity of the test's own, so
    // the test doesn't depend on the developer's git config; no private index or other repository inherited
    setenv("GIT_AUTHOR_NAME", "test-coordinator", 1);
    setenv("GIT_AUTHOR_EMAIL", "test-coordinator@example.invalid", 1);
    setenv("GIT_COMMITTER_NAME", "test-coordinator", 1);
    setenv("GIT_COMMITTER_EMAIL", "test-coordinator@example.invalid", 1);
    unsetenv("GIT_INDEX_FILE");
    unsetenv("GIT_DIR");
    unsetenv("GIT_WORK_TREE");
    unsetenv("MONOLITH_CODE_REPO");
    char *repoBefore = RepoState();
    const char *rootSlash = nob_temp_sprintf("%s/", gToolRoot);
    size_t rootLen = strlen(rootSlash);

    Echo("test-coordinator: scratch folder %s", gT + rootLen);
    if (!mainPart && !limitPart && !historyPart) goto parts;
    // three fresh map packages in the scratch folder (it is under build/, which the repo ignores, so --new-map
    // makes each a repository): map_a clean, map_b with hand edits before its first request, map_c made
    // without git in PATH (a plain folder that its first claim turns into a repository)
    const char *A = strdup(nob_temp_sprintf("%s/map_a", gT));
    const char *B = strdup(nob_temp_sprintf("%s/map_b", gT));
    const char *C = strdup(nob_temp_sprintf("%s/map_c", gT));
    const char *names[3] = {"a", "b", "c"};
    const char *maps[3] = {A, B, C};
    for (int i = 0; i < 3; i++) {
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, gGame, "--new-map", maps[i]);
        const char *out = nob_temp_sprintf("%s/newmap-%s.out", gT, names[i]);
        SavedEnv path = SetEnvFor("PATH", i == 2 ? NoProgramFolder("git") : getenv("PATH"));
        int status = ToolRun(&cmd, (ToolIo){.out = out, .errToOut = true});
        RestoreEnv(path);
        nob_cmd_free(cmd);
        if (status != 0) {
            fflush(stdout);
            fprintf(stderr, "--new-map failed\n");
            return 1;
        }
    }
    if (!mainPart) goto limit;
    Echo("0. --new-map makes a repository with one commit; without git a plain folder and a warning");
    {
        char *log = NULL, *status = NULL;
        GitT(&log, A, "log", "--format=%s", NULL);
        GitT(&status, A, "status", "--porcelain", NULL);
        if (strcmp(log, "Create map_a with monolith --new-map") == 0 && !*status) Ok("map_a: one commit \"%s\", status clean", log);
        else Bad("map_a: log \"%s\", status \"%s\"", log, status);
        free(log);
        free(status);
        struct stat stc;
        const char *outC = nob_temp_sprintf("%s/newmap-c.out", gT);
        if (stat(nob_temp_sprintf("%s/.git", C), &stc) != 0 && FileHas(outC, Contains, "warning: git not found") &&
            FileHas(outC, Contains, "; not a git repository)")) {
            Ok("map_c (no git in PATH): created, not a repository, one warning");
        } else {
            Bad("map_c without git (see %s)", outC);
        }
        AppendLine(nob_temp_sprintf("%s/map_b.map", B), "# a hand edit before the first request");
    }

    // 1. three submits, one terminal, all three at once, two of them on one package
    Echo("1. three submits (two on map_a, one on map_b): one terminal, all three at the same time");
    char *A1 = Submit(A, "[edit] test one on map a", NULL, 0);
    char *A2 = Submit(A, "test two on map a", NULL, 0);
    char *B1 = Submit(B, "[edit] test one on map b", NULL, 0);
    if (Opened() == 1) Ok("exactly one terminal opened for three submits");
    else Bad("%s terminals opened (want 1)", Terminals());
    const char *s1[] = {A1, A2, B1};
    if (!WaitFor(60, AllFinal, s1, 3)) Bad("requests not finished after 60 s");
    Show(s1, 3);
    int st = Overlap(A1, A2);
    if (st == 0) Ok("same package: %s and %s ran at the same time", A1 ? A1 : "", A2 ? A2 : "");
    else Bad("same package: no overlap (status %d)", st);
    if (Overlap(A1, B1) == 0 || Overlap(A2, B1) == 0) Ok("different packages ran in parallel");
    else Bad("map_b's request did not run in parallel with map_a's");
    if (Opened() == 1) Ok("still one terminal");
    else Bad("%s terminals", Terminals());

    // 2. a code request runs alone; the editor's HUD follows the state file
    Echo("2. a code request runs alone; the editor's HUD side follows the state");
    char *C1 = Submit(A, "[code] test engine change", NULL, 0);
    const char *waitLong[] = {"--submit-wait", "20"};
    char *B2 = Submit(B, "test two on map b", waitLong, 2);
    const char *s2[] = {C1, B2};
    if (!WaitFor(60, AllFinal, s2, 2)) Bad("not finished after 60 s");
    Show(s2, 2);
    st = Overlap(C1, B2);
    if (st == 1) Ok("the code request ran alone");
    else Bad("the code request overlapped (status %d)", st);
    // (the editor counts a request done as soon as result.md has a line, so it may never see "claimed -> done":
    // the stub writes result.md a moment before finishing the state)
    const char *out2 = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
    if (FileHas(out2, Contains, nob_temp_sprintf("request %s: queued -> claimed", B2 ? B2 : "")) &&
        FileHas(out2, Contains, nob_temp_sprintf("request %s done: Stub coordinator", B2 ? B2 : ""))) {
        Ok("the editor saw queued -> claimed, then done with result.md line 1");
    } else {
        Bad("the editor's log lacks the state changes of %s (see %s)", B2 ? B2 : "", out2);
    }

    // 3. CTRL+K n cancels a running request
    Echo("3. CTRL+K n on a running request cancels it");
    const char *cancelFlags[] = {"--submit-wait", "2.5", "--close-submitted"};
    char *X1 = Submit(A, "[edit] test cancel me", cancelFlags, 3);
    const char *out3 = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
    // grep -q "^close \[[0-9]*\]: cancelling", and the message is the first line "^close .*cancelling"
    bool asked = false;
    char *closeText = Slurp(out3);
    for (char *line = closeText; *line && !asked;) {
        char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        if (len >= 7 && strncmp(line, "close [", 7) == 0) {
            size_t q = 7;
            while (q < len && line[q] >= '0' && line[q] <= '9') q++;
            asked = len - q >= 13 && strncmp(line + q, "]: cancelling", 13) == 0;
        }
        line = nl ? nl + 1 : line + len;
    }
    free(closeText);
    if (asked) {
        char *msg = NULL;
        char *text = Slurp(out3);
        for (char *line = text; *line && !msg;) {
            char *nl = strchr(line, '\n');
            size_t len = nl ? (size_t)(nl - line) : strlen(line);
            if (len >= 6 && strncmp(line, "close ", 6) == 0 && Contains(line + 6, len - 6, "cancelling")) {
                msg = strndup(line, len);
            }
            line = nl ? nl + 1 : line + len;
        }
        free(text);
        Ok("the editor asked for the cancel (%s)", msg ? msg : "");
        free(msg);
    } else {
        Bad("no cancel message (see %s)", out3);
    }
    const char *s3[] = {X1};
    if (!WaitFor(20, AllFinal, s3, 1)) Bad("not finished");
    if (StateIs(X1 ? X1 : "", "cancelled")) {
        char *h = Head1(nob_temp_sprintf("%s/%s/result.md", gR, X1));
        Ok("state cancelled: %s", h);
        free(h);
    } else {
        char *s = StateOf(X1 ? X1 : "");
        Bad("state %s", s);
        free(s);
    }

    // 4. killing the coordinator mid-run: the next submit starts a new one, which requeues
    Echo("4. killing the coordinator mid-run: the next submit starts a new one, which requeues them");
    char *A3 = Submit(A, "[edit] test interrupted on map a", NULL, 0);
    char *B3 = Submit(B, "test untouched on map b", NULL, 0);
    const char *s4[] = {A3, B3};
    if (!WaitFor(30, AllClaimed, s4, 2)) Bad("not claimed");
    char *pg = LastGroup();
    if (KillGroup(pg)) Ok("killed the coordinator's process group %s while both were claimed", pg);
    else Bad("kill %s failed", pg);
    free(pg);
    if (WaitFor(10, LockFree, NULL, 0)) Ok("the lock was released");
    else Bad("the lock is still held");
    if (StateIs(A3 ? A3 : "", "claimed") && StateIs(B3 ? B3 : "", "claimed")) {
        Ok("both still claimed after the kill");
    } else {
        char *sa = StateOf(A3 ? A3 : ""), *sb = StateOf(B3 ? B3 : "");
        Bad("states: %s %s", sa, sb);
        free(sa);
        free(sb);
    }
    char *B4 = Submit(B, "test after restart on map b", NULL, 0);
    if (Opened() == 2) Ok("the submit started a second coordinator");
    else Bad("%s terminals (want 2)", Terminals());
    const char *s4b[] = {A3, B3, B4};
    if (!WaitFor(60, AllFinal, s4b, 3)) Bad("not finished after 60 s");
    Show(s4b, 3);
    if (FileHas(gLog, Contains, nob_temp_sprintf("requeued %s", B3 ? B3 : "")) && StateIs(B3 ? B3 : "", "done")) {
        Ok("untouched %s was requeued and done", B3);
    } else {
        char *s = StateOf(B3 ? B3 : "");
        Bad("%s: %s", B3 ? B3 : "", s);
        free(s);
    }
    {
        const char *result = nob_temp_sprintf("%s/%s/result.md", gR, A3 ? A3 : "");
        char *h = Head1(result);
        if (StateIs(A3 ? A3 : "", "done") && FileHas(gLog, Contains, nob_temp_sprintf("requeued %s", A3 ? A3 : "")) &&
            CountIn(nob_temp_sprintf("%s/stub-edit.txt", A), A3 ? A3 : "?") == 1) {
            Ok("%s, stopped in the middle of its edit, ran again from a fresh copy: its line is in the map once (%s)", A3, h);
        } else {
            char *s = StateOf(A3 ? A3 : "");
            Bad("%s: %s", A3 ? A3 : "", s);
            free(s);
        }
        free(h);
    }
    st = Overlap(B3, B4);
    if (st == 0) Ok("after the restart map_b's requests ran at the same time");
    else Bad("overlap %s / %s (status %d)", B3 ? B3 : "", B4 ? B4 : "", st);

    // 4b. the map history of every request so far, and a first request on a plain folder
    Echo("4b. map history: one commit per request that changed its package, map.patch in every bundle");
    char *P0 = Submit(C, "[edit] test plain folder", NULL, 0);
    const char *s4c[] = {P0};
    if (!WaitFor(30, AllFinal, s4c, 1)) Bad("not finished after 30 s");
    CheckHistory(A1, A, "done", true, false);
    CheckHistory(A2, A, "done", false, false);
    CheckHistory(B1, B, "done", true, false);
    {
        char *base = BundleValue(B1 ? B1 : "", "claim.txt", "base-map ");
        char *message = NULL, *count = NULL;
        GitT(&message, B, "log", "-1", "--format=%s", base, NULL);
        GitT(&count, B, "rev-list", "--count", "HEAD", NULL);
        const char *u = B1 ? strchr(strchr(B1, '_') + 1, '_') + 1 : "";
        if (strcmp(message, nob_temp_sprintf("Hand edits before request %s", u)) == 0) Ok("map_b's hand edits: their own commit \"%s\" before the request's", message);
        else Bad("map_b's base-map is \"%s\" (want the hand edits' commit)", message);
        free(message);
        free(count);
        free(base);
    }
    CheckHistory(C1, A, "done", false, false);
    CheckHistory(B2, B, "done", false, false);
    CheckHistory(X1, A, "cancelled", false, false);
    if (FileHas(nob_temp_sprintf("%s/%s/unlanded.patch", gR, X1 ? X1 : ""), Contains, "stub-edit.txt")) Ok("the cancelled request's edit is in unlanded.patch, not in the map");
    else Bad("the cancelled request's unlanded.patch");
    CheckHistory(A3, A, "done", true, false);
    CheckHistory(B3, B, "done", false, false);
    CheckHistory(B4, B, "done", false, false);
    {
        char *first = NULL;
        GitT(&first, C, "log", "--format=%s", "--reverse", NULL);
        if (strncmp(first, nob_temp_sprintf("Start the history of map_c (before request %s)", P0 ? P0 : ""), 40) == 0 &&
            FileHas(gLog, Contains, nob_temp_sprintf("map history %s: ", P0 ? P0 : ""))) {
            Ok("map_c: the claim made it a repository (\"%.60s...\")", first);
        } else {
            Bad("map_c's history: %s", first);
        }
        free(first);
    }
    CheckHistory(P0, C, "done", true, false);
    CheckClean(A);
    CheckClean(B);
    CheckClean(C);

    // 5. no coordinator: the editor cancels a queued request itself
    Echo("5. no coordinator: a queued request is cancelled by the editor itself");
    pg = LastGroup();
    KillGroup(pg);
    free(pg);
    if (!WaitFor(10, LockFree, NULL, 0)) Bad("the lock is still held");
    SavedEnv noClaude = SetEnvFor("MONOLITH_CLAUDE", "/nonexistent/claude");
    const char *noCoordFlags[] = {"--submit-wait", "0.5", "--close-submitted"};
    char *Y1 = Submit(A, "test no coordinator", noCoordFlags, 3);
    RestoreEnv(noClaude);
    if (FileHas(nob_temp_sprintf("%s/submit-%d.out", gT, gN), Contains, "coordinator could not start")) {
        Ok("the start failure was reported, the request stayed queued");
    } else {
        Bad("no start failure message");
    }
    if (StateIs(Y1 ? Y1 : "", "cancelled")) {
        char *h = Head1(nob_temp_sprintf("%s/%s/result.md", gR, Y1));
        Ok("the editor cancelled it: %s", h);
        free(h);
    } else {
        char *s = StateOf(Y1 ? Y1 : "");
        Bad("state %s", s);
        free(s);
    }

    // 5b. no gio: the editor refuses to start a coordinator (its sessions delete only with `gio trash`), the
    // request stays queued and no terminal opens
    Echo("5b. no gio in PATH: the editor starts no coordinator, the request stays queued");
    const char *noGioOpened = strdup(nob_temp_sprintf("%s/opened-no-gio.txt", gT));
    SavedEnv noGioPath = SetEnvFor("PATH", nob_temp_sprintf("%s:%s/build/tools", NoGioFolder(), gToolRoot));
    SavedEnv noGioStub = SetEnvFor("MONOLITH_STUB_OPENED", noGioOpened);
    char *Z1 = Submit(A, "test no gio", NULL, 0);
    RestoreEnv(noGioStub);
    RestoreEnv(noGioPath);
    char *noGioLine = FindLine(nob_temp_sprintf("%s/submit-%d.out", gT, gN), Contains,
                               "monolith: coordinator not started: gio not found", false);
    if (noGioLine) Ok("the editor refused: %s", strstr(noGioLine, "monolith: "));
    else Bad("no \"coordinator not started: gio not found\" line (see submit-%d.out)", gN);
    free(noGioLine);
    struct stat stNoGio;
    if (stat(noGioOpened, &stNoGio) != 0 || stNoGio.st_size == 0) Ok("no terminal opened");
    else Bad("a terminal opened (see %s)", noGioOpened);
    if (StateIs(Z1 ? Z1 : "", "queued")) {
        Ok("%s stayed queued", Z1);
    } else {
        char *s = StateOf(Z1 ? Z1 : "");
        Bad("state %s (want queued)", s);
        free(s);
    }

    // 6. per-request mode: one terminal per request, no state file, the old prompt
    Echo("6. per-request mode (MONOLITH_LAUNCH=per-request): one terminal per request, no state file");
    const char *argvLog = strdup(nob_temp_sprintf("%s/per-request-argv.txt", gT));
    SavedEnv launch = SetEnvFor("MONOLITH_LAUNCH", "per-request");
    SavedEnv run = SetEnvFor("MONOLITH_STUB_RUN", "");
    SavedEnv stubLog = SetEnvFor("MONOLITH_STUB_LOG", argvLog);
    char *P1 = Submit(A, "test per request mode", NULL, 0);
    RestoreEnv(stubLog);
    RestoreEnv(run);
    RestoreEnv(launch);
    struct stat st6;
    if (P1 && stat(nob_temp_sprintf("%s/%s/state", gR, P1), &st6) != 0 &&
        FileHas(argvLog, Exactly,
                nob_temp_sprintf("Map edit request: read requests/%s/request.md and carry it out.", P1))) {
        Ok("per-request terminal got the old prompt; no state file");
    } else {
        Bad("per-request mode (see %s)", argvLog);
    }

limit:
    if (!limitPart) goto history;
    // 7. the usage limit: the coordinator on main hits it, the editor restarts it on the fallback account
    Echo("7. usage limit: the coordinator restarts on the fallback account; after the reset the next start uses main");
    {
        // a requests folder of its own (no marker or coordinator of the sections before), the developer's
        // CLAUDE_CONFIG_DIR out of the way (main = the inherited environment)
        gR = strdup(nob_temp_sprintf("%s/requests-limit", gT));
        gLog = strdup(nob_temp_sprintf("%s/.coordinator/log", gR));
        ToolMkdirP(gR);
        const char *fbDir = strdup(nob_temp_sprintf("%s/fallback-config", gT));
        const char *out7 = strdup(nob_temp_sprintf("%s/coordinator-limit.out", gT));
        SavedEnv e1 = SetEnvFor("MONOLITH_REQUESTS_DIR", gR);
        SavedEnv e2 = SetEnvFor("MONOLITH_CLAUDE_FALLBACK", nob_temp_sprintf("CLAUDE_CONFIG_DIR=%s", fbDir));
        SavedEnv e3 = SetEnvFor("MONOLITH_STUB_LIMITED", "main");
        SavedEnv e4 = SetEnvFor("MONOLITH_STUB_COORD_LIMIT", "6");  // (both claimed by then)
        SavedEnv e5 = SetEnvFor("MONOLITH_LIMIT_RETRY", "14");
        SavedEnv e6 = SetEnvFor("MONOLITH_STUB_RUN", out7);
        SavedEnv e7 = SetEnvFor("MONOLITH_STUB_WORK", "12");  // (the limit comes in the middle of L1's work)
        char *oldConfig = getenv("CLAUDE_CONFIG_DIR") ? strdup(getenv("CLAUDE_CONFIG_DIR")) : NULL;
        unsetenv("CLAUDE_CONFIG_DIR");
        int opened0 = Opened();

        char *L1 = Submit(A, "[edit] test limit touched on map a", NULL, 0);
        char *L2 = Submit(B, "test limit b1 untouched", NULL, 0);  // (b1 < b2: ids of one second sort by slug)
        const char *waitLimit[] = {"--submit-wait", "30"};
        char *L3 = Submit(B, "test limit b2 queued", waitLimit, 2);
        const char *out3 = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
        const char *s7[] = {L1, L2, L3};
        if (!WaitFor(60, AllFinal, s7, 3)) Bad("requests not finished after 60 s");
        Show(s7, 3);
        if (Opened() == opened0 + 2) Ok("two coordinators: main, then the fallback");
        else Bad("%d terminals opened in this section (want 2)", Opened() - opened0);
        if (FileHas(out7, Contains, "stub-coordinator: account=main config=- prompt-account-line=yes") &&
            FileHas(out7, Contains, nob_temp_sprintf("stub-coordinator: account=fallback-config config=%s prompt-account-line=yes", fbDir))) {
            Ok("the first ran on main, the second with CLAUDE_CONFIG_DIR=%s", fbDir + rootLen);
        } else {
            Bad("the coordinators' accounts (see %s)", out7);
        }
        if (FileHas(out7, Contains, "--settings {\"hooks\":{\"StopFailure\":[{\"matcher\":\"rate_limit|billing_error\"")) {
            Ok("the coordinator got the StopFailure hook (--settings)");
        } else {
            Bad("no --settings with the StopFailure hook (see %s)", out7);
        }
        const char *marker = nob_temp_sprintf("%s/.coordinator/limit", gR);
        if (FileHas(marker, Contains, " account=main reset=") && FileHas(marker, Contains, " error=rate_limit")) {
            char *h = Head1(marker);
            Ok("limit marker: %s", h);
            free(h);
        } else {
            Bad("no limit line for main in %s", marker);
        }
        if (FileHas(out3, Contains, "usage limit on main: the coordinator restarted on fallback-config")) {
            Ok("the editor restarted the coordinator (usage limit on main: ... fallback-config)");
        } else {
            Bad("the editor's log has no restart line (see %s)", out3);
        }
        {
            const char *result = nob_temp_sprintf("%s/%s/result.md", gR, L1 ? L1 : "");
            char *h = Head1(result);
            if (StateIs(L1 ? L1 : "", "done") && FileHas(gLog, Contains, nob_temp_sprintf("requeued %s", L1 ? L1 : "")) &&
                CountIn(nob_temp_sprintf("%s/stub-edit.txt", A), L1 ? L1 : "?") == 1) {
                Ok("%s, stopped in the middle of its edit, ran again on the fallback; its line is in the map once", L1);
            } else {
                char *s = StateOf(L1 ? L1 : "");
                Bad("%s: %s: %s", L1 ? L1 : "", s, h);
                free(s);
            }
            free(h);
        }
        if (FileHas(gLog, Contains, nob_temp_sprintf("requeued %s", L2 ? L2 : "")) && StateIs(L2 ? L2 : "", "done")) {
            Ok("untouched %s was requeued and ran on the fallback", L2);
        } else {
            Bad("%s was not requeued and done", L2 ? L2 : "");
        }
        if (StateIs(L3 ? L3 : "", "done")) Ok("queued %s ran on the fallback", L3);
        else Bad("%s not done", L3 ? L3 : "");

        // back to main: the fallback coordinator stops (here: killed), main's reset time passes, the next
        // start uses main (MONOLITH_STUB_LIMITED empty: main answers again)
        char *pg7 = LastGroup();
        KillGroup(pg7);
        free(pg7);
        if (!WaitFor(10, LockFree, NULL, 0)) Bad("the lock is still held");
        {
            char *h = Head1(marker);
            struct tm tm = {0};
            time_t at = strptime(h, "%Y-%m-%dT%H:%M:%S", &tm) ? (tm.tm_isdst = -1, mktime(&tm)) : time(NULL);
            free(h);
            double left = (double)(at + 15 - time(NULL));
            if (left > 0) {
                Echo("  (waiting %.0f s for main's reset time, MONOLITH_LIMIT_RETRY=14)", left);
                Sleep(left);
            }
        }
        RestoreEnv(e3);
        SavedEnv e3b = SetEnvFor("MONOLITH_STUB_LIMITED", "");
        char *L4 = Submit(B, "test limit back on main", NULL, 0);
        const char *s7b[] = {L4};
        if (!WaitFor(30, AllFinal, s7b, 1)) Bad("not finished after 30 s");
        char *last = FindLine(out7, Contains, "stub-coordinator: account=", true);
        if (StateIs(L4 ? L4 : "", "done") && last && strstr(last, "account=main ")) Ok("after the reset the next coordinator ran on main");
        else Bad("after the reset: %s", last ? last : "(no start line)");
        free(last);
        pg7 = LastGroup();
        KillGroup(pg7);
        free(pg7);
        if (!WaitFor(10, LockFree, NULL, 0)) Bad("the lock is still held");

        // the hook's reset time: "resets 3:45pm" is read by request-queue limit --hook
        {
            const char *rq = nob_temp_sprintf("%s/requests-hook", gT);
            ToolMkdirP(rq);
            const char *in = nob_temp_sprintf("%s/hook.json", gT);
            FILE *f = fopen(in, "wb");
            if (f) {
                fputs("{\"hook_event_name\":\"StopFailure\",\"error\":\"rate_limit\",\"last_assistant_message\":\"You've hit your session limit \\u00b7 resets 3:45pm\"}\n", f);
                if (fclose(f) != 0) ToolErr("%s: %s", in, strerror(errno));
            }
            SavedEnv h1 = SetEnvFor("MONOLITH_REQUESTS_DIR", rq);
            SavedEnv h2 = SetEnvFor("MONOLITH_ACCOUNT", "main");
            Nob_Cmd cmd = {0};
            nob_cmd_append(&cmd, ToolProgram("request-queue"), "limit", "--hook");
            ToolRun(&cmd, (ToolIo){.in = in, .out = "/dev/null"});
            nob_cmd_free(cmd);
            RestoreEnv(h2);
            RestoreEnv(h1);
            char *h = Head1(nob_temp_sprintf("%s/.coordinator/limit", rq));
            if (strstr(h, " account=main reset=") && strstr(h, "T15:45:00 error=rate_limit")) Ok("hook text \"resets 3:45pm\": %s", h);
            else Bad("hook marker line: %s", h);
            free(h);

            // the weekly limit names a date: "resets Dec 22, 10am" (it was read as unknown, so the account was
            // retried after an hour and the queue stalled on it, 2026-12-21)
            f = fopen(in, "wb");
            if (f) {
                fputs("{\"hook_event_name\":\"StopFailure\",\"error\":\"rate_limit\",\"last_assistant_message\":\"You've hit your weekly limit \\u00b7 resets Dec 22, 10am (Europe/Istanbul)\"}\n", f);
                if (fclose(f) != 0) ToolErr("%s: %s", in, strerror(errno));
            }
            h1 = SetEnvFor("MONOLITH_REQUESTS_DIR", rq);
            h2 = SetEnvFor("MONOLITH_ACCOUNT", "main");
            cmd = (Nob_Cmd){0};
            nob_cmd_append(&cmd, ToolProgram("request-queue"), "limit", "--hook");
            ToolRun(&cmd, (ToolIo){.in = in, .out = "/dev/null"});
            nob_cmd_free(cmd);
            RestoreEnv(h2);
            RestoreEnv(h1);
            char *all = Slurp(nob_temp_sprintf("%s/.coordinator/limit", rq));
            for (size_t n = strlen(all); n > 0 && all[n - 1] == '\n'; n--) all[n - 1] = '\0';
            const char *last = strrchr(all, '\n') ? strrchr(all, '\n') + 1 : all;   // the marker's last line
            if (strstr(last, " account=main reset=") && strstr(last, "-12-22T10:00:00 error=rate_limit"))
                Ok("hook text \"resets Dec 22, 10am\": %s", last);
            else Bad("weekly limit marker line: %s", last);
            free(all);
        }

        // every account limited: main -> the fallback once, then it stays (no back-and-forth)
        {
            gR = strdup(nob_temp_sprintf("%s/requests-limit-all", gT));
            gLog = strdup(nob_temp_sprintf("%s/.coordinator/log", gR));
            ToolMkdirP(gR);
            SavedEnv a = SetEnvFor("MONOLITH_REQUESTS_DIR", gR);
            SavedEnv b = SetEnvFor("MONOLITH_STUB_LIMITED", "main,fallback-config");
            SavedEnv c = SetEnvFor("MONOLITH_STUB_COORD_LIMIT", "2");
            int opened1 = Opened();
            const char *waitAll[] = {"--submit-wait", "16"};
            char *Z = Submit(A, "test every account limited", waitAll, 2);
            const char *outZ = nob_temp_sprintf("%s/submit-%d.out", gT, gN);
            if (Opened() == opened1 + 2 && FileHas(outZ, Contains, "every other account is limited too: the coordinator stays")) {
                Ok("every account limited: one switch to the fallback, then the coordinator stays");
            } else {
                Bad("every account limited: %d terminals (want 2; see %s)", Opened() - opened1, outZ);
            }
            char *pgZ = LastGroup();
            KillGroup(pgZ);
            free(pgZ);
            if (!WaitFor(10, LockFree, NULL, 0)) Bad("the lock is still held");
            free(Z);
            RestoreEnv(c);
            RestoreEnv(b);
            RestoreEnv(a);
        }

        RestoreEnv(e3b);
        RestoreEnv(e7);
        RestoreEnv(e6);
        RestoreEnv(e5);
        RestoreEnv(e4);
        RestoreEnv(e2);
        RestoreEnv(e1);
        if (oldConfig) setenv("CLAUDE_CONFIG_DIR", oldConfig, 1);
        free(oldConfig);
    }

    // 8. the classifier: a usage limit on main runs it again on the fallback; other failures don't
    Echo("8. the classifier on a usage limit: once more on the fallback account; every account limited: default tier");
    {
        const char *stubClassifier = strdup(ToolProgram("stub-classifier"));
        const char *fbDir = strdup(nob_temp_sprintf("%s/fallback-config", gT));
        char *oldConfig = getenv("CLAUDE_CONFIG_DIR") ? strdup(getenv("CLAUDE_CONFIG_DIR")) : NULL;
        unsetenv("CLAUDE_CONFIG_DIR");
        SavedEnv c1 = SetEnvFor("MONOLITH_CLASSIFIER", stubClassifier);
        // one case: its own requests folder (the marker) and classifier log; returns the --classify output path
        // fallback "set": one fallback account (fallback-config); "two": two (fallback-config;fallback-two)
        struct {
            const char *name, *fallback, *mode, *limited;
        } cases[] = {
            {"limit-main", "set", "heavy", "main"},
            {"limit-all", "set", "heavy", "main,fallback-config"},
            {"other-error", "set", "fail", ""},
            {"no-fallback", "", "limit", ""},
            {"two-fallbacks", "two", "heavy", "main,fallback-config"},
            {"two-all", "two", "heavy", "main,fallback-config,fallback-two"},
        };
        enum { CASES = sizeof cases / sizeof cases[0] };
        const char *fbTwo = strdup(nob_temp_sprintf("%s/fallback-two", gT));
        const char *outs[CASES], *logs[CASES], *dirs[CASES];
        for (int k = 0; k < CASES; k++) {
            dirs[k] = strdup(nob_temp_sprintf("%s/requests-classify-%s", gT, cases[k].name));
            logs[k] = strdup(nob_temp_sprintf("%s/classifier-%s.log", gT, cases[k].name));
            outs[k] = strdup(nob_temp_sprintf("%s/classify-%s.out", gT, cases[k].name));
            ToolMkdirP(dirs[k]);
            SavedEnv a = SetEnvFor("MONOLITH_REQUESTS_DIR", dirs[k]);
            const char *fb = !*cases[k].fallback ? ""
                             : strcmp(cases[k].fallback, "two") == 0 ? nob_temp_sprintf("CLAUDE_CONFIG_DIR=%s; CLAUDE_CONFIG_DIR=%s", fbDir, fbTwo)
                                                                     : nob_temp_sprintf("CLAUDE_CONFIG_DIR=%s", fbDir);
            SavedEnv b = SetEnvFor("MONOLITH_CLAUDE_FALLBACK", fb);
            SavedEnv c = SetEnvFor("MONOLITH_STUB_CLASSIFIER", cases[k].mode);
            SavedEnv d = SetEnvFor("MONOLITH_STUB_LIMITED", cases[k].limited);
            SavedEnv e = SetEnvFor("MONOLITH_STUB_CLASSIFIER_LOG", logs[k]);
            Nob_Cmd cmd = {0};
            nob_cmd_append(&cmd, gGame, "--map", A, "--classify", "test classifier limit");
            ToolRun(&cmd, (ToolIo){.out = outs[k], .errToOut = true});
            nob_cmd_free(cmd);
            RestoreEnv(e);
            RestoreEnv(d);
            RestoreEnv(c);
            RestoreEnv(b);
            RestoreEnv(a);
        }
        // (a) main limited: the fallback answers
        if (FileHas(outs[0], Exactly, "tier: heavy") && FileHas(outs[0], Exactly, "classifier: ai") &&
            FileHas(outs[0], Exactly, "classifier account: fallback-config") &&
            FileHas(logs[0], Contains, "stub-classifier account: main config: -") &&
            FileHas(logs[0], Contains, nob_temp_sprintf("stub-classifier account: fallback-config config: %s", fbDir)) &&
            FileHas(nob_temp_sprintf("%s/.coordinator/limit", dirs[0]), Contains, " account=main reset=")) {
            Ok("limit on main: the fallback answered (heavy, classifier account fallback-config; main marked limited)");
        } else {
            Bad("limit on main (see %s, %s)", outs[0], logs[0]);
        }
        // (b) every account limited: default tier, the reason says so
        if (FileHas(outs[1], Exactly, "tier: default") && FileHas(outs[1], Exactly, "classifier: failed") &&
            FileHas(outs[1], Exactly, "reason: AI classifier failed (the usage limit was reached on every account)")) {
            Ok("limit on every account: default tier, \"the usage limit was reached on every account\"");
        } else {
            Bad("limit on every account (see %s)", outs[1]);
        }
        // (c) another error: no second run, no marker
        int runs = 0;
        {
            char *text = Slurp(logs[2]);
            for (char *p = strstr(text, "stub-classifier argv:"); p; p = strstr(p + 1, "stub-classifier argv:")) runs++;
            free(text);
        }
        struct stat stc;
        if (runs == 1 && FileHas(outs[2], Exactly, "classifier: failed") &&
            stat(nob_temp_sprintf("%s/.coordinator/limit", dirs[2]), &stc) != 0) {
            Ok("another failure: one run, no retry, no marker");
        } else {
            Bad("another failure: %d runs (see %s)", runs, outs[2]);
        }
        // (d) no fallback configured: the limit is an ordinary failure, no account fields
        if (FileHas(outs[3], Exactly, "reason: AI classifier failed (the account's usage limit was reached)") &&
            !FileHas(outs[3], StartsWith, "classifier account:") && !FileHas(logs[3], Contains, "account: main")) {
            Ok("no fallback: the limit fails as before (default tier), no MONOLITH_ACCOUNT");
        } else {
            Bad("no fallback (see %s, %s)", outs[3], logs[3]);
        }
        // (f) two fallbacks, tried in order: main and the first limited, the second answers; all three
        // limited: default tier
        if (FileHas(outs[4], Exactly, "tier: heavy") && FileHas(outs[4], Exactly, "classifier account: fallback-two") &&
            FileHas(logs[4], Contains, "stub-classifier account: main ") &&
            FileHas(logs[4], Contains, "stub-classifier account: fallback-config ") &&
            FileHas(logs[4], Contains, nob_temp_sprintf("stub-classifier account: fallback-two config: %s", fbTwo))) {
            Ok("two fallbacks: main, then fallback-config, then fallback-two answered");
        } else {
            Bad("two fallbacks (see %s, %s)", outs[4], logs[4]);
        }
        if (FileHas(outs[5], Exactly, "reason: AI classifier failed (the usage limit was reached on every account)")) {
            Ok("two fallbacks, all three limited: default tier");
        } else {
            Bad("two fallbacks, all limited (see %s)", outs[5]);
        }
        // (e) a submit (the classifier polled by the frame loop): the bundle records the account, and the
        // coordinator starts on the fallback (the classifier marked main limited)
        {
            gR = strdup(nob_temp_sprintf("%s/requests-classify-submit", gT));
            ToolMkdirP(gR);
            const char *outE = strdup(nob_temp_sprintf("%s/coordinator-classify.out", gT));
            SavedEnv a = SetEnvFor("MONOLITH_REQUESTS_DIR", gR);
            SavedEnv b = SetEnvFor("MONOLITH_CLAUDE_FALLBACK", nob_temp_sprintf("CLAUDE_CONFIG_DIR=%s", fbDir));
            SavedEnv c = SetEnvFor("MONOLITH_STUB_CLASSIFIER", "fast");
            SavedEnv d = SetEnvFor("MONOLITH_STUB_LIMITED", "main");
            SavedEnv e = SetEnvFor("MONOLITH_STUB_CLASSIFIER_LOG", nob_temp_sprintf("%s/classifier-submit.log", gT));
            SavedEnv f = SetEnvFor("MONOLITH_STUB_RUN", outE);
            const char *waitE[] = {"--submit-wait", "3"};
            char *E1 = Submit(A, "test classifier limit submit", waitE, 2);
            const char *json = nob_temp_sprintf("%s/%s/request.json", gR, E1 ? E1 : "");
            const char *md = nob_temp_sprintf("%s/%s/request.md", gR, E1 ? E1 : "");
            if (FileHas(json, Contains, "\"classifierAccount\": \"fallback-config\"") && FileHas(json, Contains, "\"format\": 12") &&
                FileHas(json, Contains, "\"program\": \"claude\"") && FileHas(md, Contains, "Model: haiku (fast tier)") && !FileHas(md, Contains, "chosen by")) {
                Ok("submit: the bundle says the fallback classified it (request.json classifierAccount; request.md names only the tier and model)");
            } else {
                Bad("submit: the bundle's model fields (see %s)", json);
            }
            if (FileHas(outE, Contains, "stub-coordinator: account=fallback-config ")) Ok("its coordinator started on the fallback");
            else Bad("its coordinator's account (see %s)", outE);
            const char *sE[] = {E1};
            WaitFor(20, AllFinal, sE, 1);
            char *pgE = LastGroup();
            KillGroup(pgE);
            free(pgE);
            if (!WaitFor(10, LockFree, NULL, 0)) Bad("the lock is still held");
            free(E1);
            RestoreEnv(f);
            RestoreEnv(e);
            RestoreEnv(d);
            RestoreEnv(c);
            RestoreEnv(b);
            RestoreEnv(a);
            free((char *)outE);
        }
        free((char *)fbTwo);
        for (int k = 0; k < CASES; k++) {
            free((char *)outs[k]);
            free((char *)logs[k]);
            free((char *)dirs[k]);
        }
        RestoreEnv(c1);
        if (oldConfig) setenv("CLAUDE_CONFIG_DIR", oldConfig, 1);
        free(oldConfig);
    }

history:
    if (!historyPart) goto parts;
    // 9. the map history run directly (no coordinator): a code request's code.patch, a package tracked by an
    // enclosing repository, no git identity, a bundle claimed by an older request-queue
    Echo("9. map history without a coordinator: code.patch, a tracked package, no identity, an old bundle");
    {
        gR = strdup(nob_temp_sprintf("%s/requests-history", gT));
        ToolMkdirP(gR);
        SavedEnv r = SetEnvFor("MONOLITH_REQUESTS_DIR", gR);
        // the code repository: a scratch one (MONOLITH_CODE_REPO), with a package it tracks
        const char *code = strdup(nob_temp_sprintf("%s/code-repo", gT));
        const char *tracked = strdup(nob_temp_sprintf("%s/code-repo/maps/tracked", gT));
        const char *D = strdup(nob_temp_sprintf("%s/map_d", gT));
        ToolMkdirP(nob_temp_sprintf("%s/maps", code));
        GitT(NULL, code, "init", "-q", NULL);
        AppendLine(nob_temp_sprintf("%s/engine.c", code), "int main(void) { return 0; }");
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, gGame, "--new-map", tracked);
        ToolRun(&cmd, (ToolIo){.out = nob_temp_sprintf("%s/newmap-tracked.out", gT), .errToOut = true});
        nob_cmd_append(&cmd, gGame, "--new-map", D);
        ToolRun(&cmd, (ToolIo){.out = nob_temp_sprintf("%s/newmap-d.out", gT), .errToOut = true});
        nob_cmd_free(cmd);
        struct stat stt;
        if (stat(nob_temp_sprintf("%s/.git", tracked), &stt) != 0 &&
            FileHas(nob_temp_sprintf("%s/newmap-tracked.out", gT), Contains, "inside another git repository's work tree")) {
            Ok("--new-map inside another work tree that doesn't ignore it: no git init, a warning");
        } else {
            Bad("--new-map inside another work tree (see newmap-tracked.out)");
        }
        // MR3D, a repository inside it (as the submodule is)
        const char *mr3d = strdup(nob_temp_sprintf("%s/submodules/mr3d", code));
        ToolMkdirP(mr3d);
        GitT(NULL, mr3d, "init", "-q", NULL);
        AppendLine(nob_temp_sprintf("%s/light.c", mr3d), "int light;");
        GitT(NULL, mr3d, "add", "-A", NULL);
        GitT(NULL, mr3d, "commit", "-q", "-m", "mr3d", NULL);
        GitT(NULL, code, "add", "-A", NULL);
        GitT(NULL, code, "commit", "-q", "-m", "code", NULL);
        SavedEnv cr = SetEnvFor("MONOLITH_CODE_REPO", code);
        char *codeHead = NULL, *codeIndex = NULL;
        GitT(&codeHead, code, "rev-parse", "HEAD", NULL);
        GitT(&codeIndex, code, "ls-files", "-s", NULL);

        // a code request on map_d: the map change (with a 64 KiB binary file) and a code change
        const char *H1 = "2026-01-01_000001_code-request";
        MakeBundle(H1, D);
        QueueT("claim", H1, "code", NULL);
        char *H1work = BundleValue(H1, "claim.txt", "work ");
        AppendLine(nob_temp_sprintf("%s/map_d.map", H1work), "box 0 0 0 1 1 1");
        FILE *f = fopen(nob_temp_sprintf("%s/models/blob.bin", H1work), "wb");
        free(H1work);
        if (f) {
            unsigned int x = 12345;
            for (int i = 0; i < 65536; i++) fputc((int)((x = x * 1103515245u + 12345u) >> 24), f);
            if (fclose(f) != 0) ToolErr("blob.bin: %s", strerror(errno));
        }
        AppendLine(nob_temp_sprintf("%s/engine.c", code), "// changed by the code request");
        AppendLine(nob_temp_sprintf("%s/new.c", code), "int added;");
        AppendLine(nob_temp_sprintf("%s/light.c", mr3d), "// changed by the code request");
        AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, H1), "Changed the engine and the map");
        QueueT("finish", H1, "done", NULL);
        CheckHistory(H1, D, "done", true, true);
        const char *codePatch = nob_temp_sprintf("%s/%s/code.patch", gR, H1);
        char *codePatchPath = strdup(codePatch);
        char *head2 = NULL, *index2 = NULL;
        GitT(&head2, code, "rev-parse", "HEAD", NULL);
        GitT(&index2, code, "ls-files", "-s", NULL);
        if (GitT(NULL, code, "apply", "-R", "--check", codePatchPath, NULL) == 0 && FileHas(codePatchPath, Contains, "+++ b/new.c") &&
            FileHas(codePatchPath, Contains, "+++ b/submodules/mr3d/light.c") &&
            !FileHas(codePatchPath, Contains, "maps/")) {
            Ok("code.patch: the engine change, the new file and the change in MR3D, repo-relative, reverts (apply -R --check)");
        } else {
            Bad("code.patch (see %s)", codePatchPath);
        }
        if (strcmp(head2, codeHead) == 0 && strcmp(index2, codeIndex) == 0) Ok("the code repository's HEAD and index are unchanged");
        else Bad("the code repository's HEAD or index changed");
        free(head2);
        free(index2);
        free(codePatchPath);

        // a package tracked by the code repository: a patch only, no commit, that repository's index unchanged
        const char *T1 = "2026-01-01_000002_tracked";
        MakeBundle(T1, tracked);
        QueueT("claim", T1, NULL);
        AppendLine(nob_temp_sprintf("%s/tracked.map", tracked), "box 0 0 0 1 1 1");
        AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, T1), "Changed the tracked map");
        QueueT("finish", T1, "done", NULL);
        char *tc = BundleValue(T1, "commit.txt", "commit ");
        const char *tp = nob_temp_sprintf("%s/%s/map.patch", gR, T1);
        char *tpPath = strdup(tp);
        PatchSize(tpPath);
        char *head3 = NULL, *index3 = NULL;
        GitT(&head3, code, "rev-parse", "HEAD", NULL);
        GitT(&index3, code, "ls-files", "-s", NULL);
        struct stat stp;
        if (strcmp(tc, "none") == 0 && FileHas(tpPath, StartsWith, "diff --git a/tracked.map b/tracked.map") &&
            GitT(NULL, tracked, "apply", "-R", "--check", tpPath, NULL) == 0 && strcmp(head3, codeHead) == 0 &&
            strcmp(index3, codeIndex) == 0 && stat(nob_temp_sprintf("%s/%s/code.patch", gR, T1), &stp) != 0) {
            Ok("tracked package: no commit, map.patch relative to the package reverts, the repository's HEAD and index unchanged, no code.patch");
        } else {
            Bad("tracked package: commit %s (see %s)", tc, tpPath);
        }
        free(tc);
        free(tpPath);
        free(head3);
        free(index3);

        // no git identity (hand edits at the claim too): no commit, commit=failed, the patch still written
        const char *N1 = "2026-01-01_000003_no-identity";
        MakeBundle(N1, D);
        AppendLine(nob_temp_sprintf("%s/map_d.map", D), "# a hand edit without an identity");
        char *headD = NULL;
        GitT(&headD, D, "rev-parse", "HEAD", NULL);
        SavedEnv i1 = SetEnvFor("GIT_CONFIG_GLOBAL", "/dev/null");
        SavedEnv i2 = SetEnvFor("GIT_CONFIG_NOSYSTEM", "1");
        SavedEnv i3 = SetEnvFor("GIT_CONFIG_COUNT", "1");  // (git must not guess one from the host name)
        SavedEnv i4 = SetEnvFor("GIT_CONFIG_KEY_0", "user.useConfigOnly");
        SavedEnv i5 = SetEnvFor("GIT_CONFIG_VALUE_0", "true");
        SavedEnv i6 = SetEnvFor("GIT_AUTHOR_NAME", "");
        SavedEnv i7 = SetEnvFor("GIT_AUTHOR_EMAIL", "");
        SavedEnv i8 = SetEnvFor("GIT_COMMITTER_NAME", "");
        SavedEnv i9 = SetEnvFor("GIT_COMMITTER_EMAIL", "");
        unsetenv("GIT_AUTHOR_NAME");
        unsetenv("GIT_AUTHOR_EMAIL");
        unsetenv("GIT_COMMITTER_NAME");
        unsetenv("GIT_COMMITTER_EMAIL");
        SavedEnv i10 = SetEnvFor("EMAIL", "");
        unsetenv("EMAIL");
        QueueT("claim", N1, NULL);
        AppendLine(nob_temp_sprintf("%s/map_d.map", D), "box 2 0 0 3 1 1");
        AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, N1), "Added a box without an identity");
        QueueT("finish", N1, "done", NULL);
        RestoreEnv(i10);
        RestoreEnv(i9);
        RestoreEnv(i8);
        RestoreEnv(i7);
        RestoreEnv(i6);
        RestoreEnv(i5);
        RestoreEnv(i4);
        RestoreEnv(i3);
        RestoreEnv(i2);
        RestoreEnv(i1);
        {
            char *nc = BundleValue(N1, "commit.txt", "commit ");
            char *head4 = NULL;
            GitT(&head4, D, "rev-parse", "HEAD", NULL);
            const char *np = nob_temp_sprintf("%s/%s/map.patch", gR, N1);
            char *npPath = strdup(np);
            PatchSize(npPath);
            char *listed = NULL;
            {
                Nob_Cmd lc = {0};
                nob_cmd_append(&lc, ToolProgram("request-queue"), "list", "--all");
                Nob_String_Builder out = {0};
                ToolCapture(&lc, &out, (ToolIo){0});
                nob_cmd_free(lc);
                nob_sb_append_null(&out);
                listed = out.items;
            }
            // N1's row (its first line) ends in "commit=failed patch=map"
            const char *row = strstr(listed, nob_temp_sprintf("%s state=done", N1));
            const char *end = row ? strchr(row, '\n') : NULL;
            const char *tail = " commit=failed patch=map";
            bool rowFailed = end && (size_t)(end - row) >= strlen(tail) && strncmp(end - strlen(tail), tail, strlen(tail)) == 0;
            if (strcmp(nc, "failed: no git identity") == 0 && strcmp(head4, headD) == 0 && rowFailed &&
                FileHas(npPath, Contains, "+box 2 0 0 3 1 1") && FileHas(npPath, Contains, "+# a hand edit without an identity") == false) {
                Ok("no identity: no commit (also none for the hand edits), list says commit=failed, map.patch holds only the request's change");
            } else {
                Bad("no identity: commit.txt \"%s\", HEAD %s (was %s), list row %s (see %s)", nc, head4, headD, row ? "found" : "missing", npPath);
            }
            free(listed);
            free(npPath);
            free(head4);
            free(nc);
        }
        free(headD);

        // an old bundle (claimed by a request-queue before the history): no commit, no patch, one line
        const char *O1 = "2026-01-01_000004_old-bundle";
        MakeBundle(O1, D);
        QueueT("claim", O1, NULL);
        {
            // (it had no copy either)
            char *work = BundleValue(O1, "claim.txt", "work ");
            GitT(NULL, D, "worktree", "remove", "--force", work, NULL);
            free(work);
            unlink(nob_temp_sprintf("%s/%s/work-base", gR, O1));
            // claim.txt as an older request-queue wrote it: the fingerprint lines only
            const char *claim = nob_temp_sprintf("%s/%s/claim.txt", gR, O1);
            char *text = Slurp(claim);
            Nob_String_Builder kept = {0};
            for (char *line = text; *line;) {
                char *nl = strchr(line, '\n');
                size_t len = nl ? (size_t)(nl - line + 1) : strlen(line);
                if (strncmp(line, "map-repo ", 9) != 0 && strncmp(line, "base-", 5) != 0 && strncmp(line, "work ", 5) != 0) nob_sb_append_buf(&kept, line, len);
                line += len;
            }
            FILE *cf = fopen(claim, "wb");
            if (cf) {
                fwrite(kept.items, 1, kept.count, cf);
                if (fclose(cf) != 0) ToolErr("claim.txt: %s", strerror(errno));
            }
            nob_sb_free(kept);
            free(text);
        }
        char *headO = NULL, *headO2 = NULL;
        GitT(&headO, D, "rev-parse", "HEAD", NULL);
        AppendLine(nob_temp_sprintf("%s/map_d.map", D), "box 4 0 0 5 1 1");
        AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, O1), "An old bundle");
        QueueT("finish", O1, "done", NULL);
        GitT(&headO2, D, "rev-parse", "HEAD", NULL);
        struct stat so;
        if (StateIs(O1, "done") && strcmp(headO, headO2) == 0 && stat(nob_temp_sprintf("%s/%s/map.patch", gR, O1), &so) != 0 &&
            FileHas(nob_temp_sprintf("%s/queue-direct.out", gT), Contains,
                    nob_temp_sprintf("%s: map history: claimed by an older request-queue", O1))) {
            Ok("old bundle (no map-repo line): done as before, no commit, no map.patch, one line saying so");
        } else {
            Bad("old bundle (see queue-direct.out)");
        }
        free(headO);
        free(headO2);
        free(codeHead);
        free(codeIndex);
        RestoreEnv(cr);
        RestoreEnv(r);
    }

    // 10. a restarted editor lists the requests again; an idle coordinator closes with the editor
    Echo("10. restart: the request list comes back from requests/*/state; an idle coordinator closes on exit");
    {
        // a requests folder of its own: no coordinator of the earlier sections holds its lock
        const char *R1 = gR;
        gR = strdup(nob_temp_sprintf("%s/requests-restart", gT));
        ToolMkdirP(gR);
        SavedEnv rd = SetEnvFor("MONOLITH_REQUESTS_DIR", gR);
        SavedEnv co = SetEnvFor("MONOLITH_CLOSE_ON_EXIT", "");
        unsetenv("MONOLITH_CLOSE_ON_EXIT");     // (the default)
        SavedEnv cm = SetEnvFor("MONOLITH_CLOSE_METHOD", "signal");
        SavedEnv wk = SetEnvFor("MONOLITH_STUB_WORK", "15");
        SavedEnv one = SetEnvFor("MONOLITH_AI_PARALLEL", "1");

        // two submits, one at a time: the first runs, the second waits; each editor run quits with work open
        char *E1 = Submit(A, "test restart one", NULL, 0);
        const char *outE1 = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
        char *E2 = Submit(A, "test restart two", NULL, 0);
        const char *e1[] = {E1};
        if (!WaitFor(20, AllClaimed, e1, 1)) Bad("%s not claimed after 20 s", E1 ? E1 : "");
        char *group = LastGroup();
        if (FileHas(outE1, Contains, "monolith: on exit: 1 request still queued or running, the coordinator stays open") && LockHeld())
            Ok("(b) the editor quit with a request queued: \"1 request still queued or running, the coordinator stays open\"");
        else Bad("(b) the first submit's run: no \"stays open\" line, or the lock is free (see %s)", outE1);

        // a restarted editor: E1 claimed [2], E2 queued [3], a bundle done 5 s ago [1] (fading), one done an hour
        // ago not listed
        MakeDoneBundle("2026-01-01_000000_old-done", "old-done", A, 3600);
        MakeDoneBundle("2026-01-01_000001_fresh-done", "fresh-done", A, 5);
        char *out = EditorRun("restart-1", A);
        bool listed = FileHas(out, Contains, "monolith: request 2026-01-01_000001_fresh-done restored [1]: done") &&
                      FileHas(out, Contains, nob_temp_sprintf("monolith: request %s restored [2]: claimed", E1 ? E1 : "")) &&
                      FileHas(out, Contains, nob_temp_sprintf("monolith: request %s restored [3]: queued", E2 ? E2 : "")) &&
                      !FileHas(out, Contains, "2026-01-01_000000_old-done restored") &&
                      FileHas(out, Contains, "monolith: 3 requests restored from ") && FileHas(out, Contains, "; coordinator running");
        if (listed) Ok("restored: [1] done 5 s ago, [2] %s claimed, [3] %s queued, the one done an hour ago left out; coordinator running",
                       E1 ? E1 : "", E2 ? E2 : "");
        else Bad("the restored list (see %s)", out);
        if (FileHas(out, Contains, "monolith: on exit: 2 requests still queued or running, the coordinator stays open") && LockHeld())
            Ok("(b) the restarted editor quit with one claimed and one queued: the coordinator still holds the lock");
        else Bad("(b) the restarted editor's exit (see %s)", out);
        free(out);

        // idle: MONOLITH_CLOSE_ON_EXIT=0 leaves it open, the default closes it (started by an earlier editor run)
        const char *e12[] = {E1, E2};
        if (!WaitFor(60, AllFinal, e12, 2)) Bad("%s and %s not finished after 60 s", E1 ? E1 : "", E2 ? E2 : "");
        SavedEnv off = SetEnvFor("MONOLITH_CLOSE_ON_EXIT", "0");
        out = EditorRun("restart-off", A);
        RestoreEnv(off);
        if (!FileHas(out, Contains, "monolith: on exit:") && LockHeld()) Ok("MONOLITH_CLOSE_ON_EXIT=0, nothing open: the coordinator stays");
        else Bad("MONOLITH_CLOSE_ON_EXIT=0 (see %s)", out);
        free(out);
        out = EditorRun("restart-2", A);
        bool closed = FileHas(out, Contains, "monolith: on exit: coordinator closed (idle)") && WaitFor(10, LockFree, NULL, 0);
        for (int i = 0; i < 50 && !GroupGone(group); i++) Sleep(0.1);
        if (closed && GroupGone(group))
            Ok("(c) a coordinator an earlier editor run started: closed on exit when idle (lock free, wrapper %s gone)", group);
        else Bad("(c) the idle coordinator of an earlier run was not closed (see %s; group %s %s)", out, group,
                 GroupGone(group) ? "gone" : "still there");
        free(out);
        free(group);

        // (a) the same editor run starts it, its request finishes, the editor quits: closed
        SavedEnv quick = SetEnvFor("MONOLITH_STUB_WORK", "2");
        const char *waitA[] = {"--submit-wait", "8"};
        char *E3 = Submit(A, "test close when idle", waitA, 2);
        const char *outE3 = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
        group = LastGroup();
        const char *e3[] = {E3};
        bool done = AllFinal(e3, 1);
        closed = FileHas(outE3, Contains, "monolith: on exit: coordinator closed (idle)") && WaitFor(10, LockFree, NULL, 0);
        for (int i = 0; i < 50 && !GroupGone(group); i++) Sleep(0.1);
        if (done && closed && GroupGone(group)) Ok("(a) every bundle finished, the editor quit: coordinator closed, lock free, wrapper %s gone", group);
        else Bad("(a) state %s, closed %d, group %s (see %s)", done ? "final" : "not final", closed, group, outE3);
        RestoreEnv(quick);
        free(group);
        free(E1);
        free(E2);
        free(E3);
        free((char *)outE1);
        free((char *)outE3);

        RestoreEnv(one);
        RestoreEnv(wk);
        RestoreEnv(cm);
        RestoreEnv(co);
        RestoreEnv(rd);
        free((char *)gR);
        gR = R1;
    }

    // 11. organize requests (docs/request-queue.md section 5a): run directly on hand-finished bundles, then end to
    // end with the stub coordinator and an editor that picks the organize bundle up and cancels it (CTRL+K n)
    Echo("11. organize requests: one organize bundle for a map-text file over the limit after a finished request");
    {
        const char *R1 = gR;
        gR = strdup(nob_temp_sprintf("%s/requests-organize", gT));
        ToolMkdirP(gR);
        SavedEnv rd = SetEnvFor("MONOLITH_REQUESTS_DIR", gR);
        SavedEnv ol = SetEnvFor("MONOLITH_ORGANIZE_LINES", "");
        unsetenv("MONOLITH_ORGANIZE_LINES");  // (the default, 1500)
        // the whole stub environment for the editor runs of this section: the stub classifier answers "default"
        SavedEnv cl = SetEnvFor("MONOLITH_CLASSIFIER", ToolProgram("stub-classifier"));
        SavedEnv cm = SetEnvFor("MONOLITH_STUB_CLASSIFIER", "default");
        SavedEnv cg = SetEnvFor("MONOLITH_STUB_CLASSIFIER_LOG", nob_temp_sprintf("%s/classifier-organize.log", gT));

        // over the limit: 1600 lines, 2 groups; a finished request makes exactly one organize bundle
        char *O = OrganizePackage("org_over", 1600, 2, 0, 0);
        const char *ORel = O + rootLen;
        FinishedBundle("2026-01-01_000001_org-x1", O, "done");
        char *out = QueueOut("organize", "2026-01-01_000001_org-x1", NULL);
        char *last = LastLineWith(out, "organize: ");
        char *org = NULL;
        if (strncmp(last, "organize: ", 10) == 0 && strncmp(last, "organize: not needed", 20) != 0) {
            org = strndup(last + 10, strcspn(last + 10, " "));
        }
        bool shape = org && strcmp(last + 10 + strlen(org), nob_temp_sprintf(" %s", ORel)) == 0 &&
                     strstr(org, "_organize-org_over") && strstr(out, "size org_over.map lines=1600 groups=2 over=yes\n");
        if (shape && CountOrganize() == 1) Ok("over the limit: \"%s\", one size line, one organize bundle", last);
        else Bad("over the limit: \"%s\", %d organize bundle(s) (see queue-direct.out)", last, CountOrganize());
        free(last);
        free(out);
        const char *orgId = org ? org : "none";
        {
            // the bundle: request.json parses, has the kind line, after and the files; request.md; state queued last
            const char *json = nob_temp_sprintf("%s/%s/request.json", gR, orgId);
            char *jsonPath = strdup(json);
            bool strict;
            bool parses = JsonParses(jsonPath, &strict);
            bool keys = FileHas(jsonPath, Exactly, "  \"kind\": \"organize\",") &&
                        FileHas(jsonPath, Exactly, "  \"after\": \"2026-01-01_000001_org-x1\",") &&
                        FileHas(jsonPath, Contains, "\"organize\": { \"limit\": 1500, \"files\": [ { \"path\": \"org_over.map\", \"lines\": 1600, \"groups\": 2, \"over\": true } ] }") &&
                        FileHas(jsonPath, Exactly, "  \"slug\": \"organize-org_over\",") &&
                        FileHas(jsonPath, Exactly, nob_temp_sprintf("    \"package\": \"%s\"", O));
            bool md = FileHas(nob_temp_sprintf("%s/%s/request.md", gR, orgId), Contains, ".claude/skills/organize-map/SKILL.md") &&
                      FileHas(nob_temp_sprintf("%s/%s/request.md", gR, orgId), Contains, "org_over.map  lines=1600 groups=2 over=yes");
            if (parses && keys && md && StateIs(orgId, "queued"))
                Ok("the bundle: request.json %s, kind/after/organize/package lines, request.md names the skill and the file, queued",
                   strict ? "parses (python3 json)" : "looks whole (no python3: braces only)");
            else Bad("the organize bundle %s: parses %d, keys %d, request.md %d (see %s)", orgId, parses, keys, md, jsonPath);
            free(jsonPath);
            // the listing: kind=organize on its row, kind=edit on the others
            char *listed = QueueOut("list", "--all", NULL);
            const char *row = strstr(listed, nob_temp_sprintf("%s state=queued ", orgId));
            const char *rowEnd = row ? strchr(row, '\n') : NULL;
            char *orgRow = row && rowEnd ? strndup(row, (size_t)(rowEnd - row)) : strdup("");
            if (strstr(orgRow, " classifier=override kind=organize cancel=no ") && strstr(orgRow, " tier=default ") &&
                strstr(listed, "2026-01-01_000001_org-x1 state=done ") && strstr(listed, " kind=edit "))
                Ok("list: kind=organize on its row (tier=default, classifier=override), kind=edit on the edit request's");
            else Bad("list: the organize row \"%s\"", orgRow);
            free(orgRow);
            free(listed);
        }

        // a second finish while the organize bundle is open: none
        FinishedBundle("2026-01-01_000002_org-x2", O, "done");
        OrganizeExpect("2026-01-01_000002_org-x2", nob_temp_sprintf("organize: not needed (organize bundle %s is open)", orgId), NULL,
                       1, "a second finish while one is open");
        // failed and cancelled requests: none
        FinishedBundle("2026-01-01_000003_org-x3", O, "failed");
        OrganizeExpect("2026-01-01_000003_org-x3", "organize: not needed (2026-01-01_000003_org-x3 is failed)", NULL, 1,
                       "a failed request");
        FinishedBundle("2026-01-01_000004_org-x4", O, "cancelled");
        OrganizeExpect("2026-01-01_000004_org-x4", "organize: not needed (2026-01-01_000004_org-x4 is cancelled)", NULL, 1,
                       "a cancelled request");
        // the restarted editor lists the queued organize bundle (no camera, no view.png): restored, a shot, no crash
        {
            char *run = EditorRun("organize-restore", A);
            struct stat sp;
            if (FileHas(run, Contains, nob_temp_sprintf("monolith: request %s restored [", orgId)) &&
                FileHas(run, Contains, nob_temp_sprintf("monolith: request %s restored", orgId)) &&
                stat(nob_temp_sprintf("%s/organize-restore.png", gT), &sp) == 0 && sp.st_size > 0) {
                char *line = FindLine(run, Contains, nob_temp_sprintf("monolith: request %s restored", orgId), false);
                Ok("a restarted editor lists the organize bundle (no camera, no view.png): \"%s\", shot written", line ? strstr(line, "request ") : "");
                free(line);
            } else {
                Bad("a restarted editor and the organize bundle (see %s)", run);
            }
            free(run);
        }
        // the organize bundle's own finish: none
        AppendLine(nob_temp_sprintf("%s/%s/result.md", gR, orgId), "Organized org_over into two parts");
        QueueT("finish", orgId, "done", NULL);
        OrganizeExpect(orgId, nob_temp_sprintf("organize: not needed (%s is an organize request)", orgId), NULL, 1,
                       "the organize bundle's own finish");
        // the check off: MONOLITH_ORGANIZE_LINES=0
        {
            SavedEnv zero = SetEnvFor("MONOLITH_ORGANIZE_LINES", "0");
            FinishedBundle("2026-01-01_000005_org-x5", O, "done");
            OrganizeExpect("2026-01-01_000005_org-x5", "organize: not needed (MONOLITH_ORGANIZE_LINES=0)", NULL, 1,
                           "MONOLITH_ORGANIZE_LINES=0");
            RestoreEnv(zero);
        }
        // --package --check: says needed (the organize bundle finished), makes nothing
        {
            char *chk = QueueOut("organize", "--package", ORel, "--check", NULL);
            char *l = LastLineWith(chk, "organize: ");
            if (strcmp(l, "organize: needed") == 0 && CountOrganize() == 1) Ok("--package %s --check: \"%s\", no bundle made", ORel, l);
            else Bad("--package --check: \"%s\"", l);
            free(l);
            free(chk);
        }
        // under the limit: none
        char *U = OrganizePackage("org_under", 100, 5, 0, 0);
        FinishedBundle("2026-01-01_000006_org-x6", U, "done");
        OrganizeExpect("2026-01-01_000006_org-x6", "organize: not needed (no file over 1500 lines)", "size org_under.map lines=100 groups=5 over=no\n",
                       1, "under the limit (100 lines)");
        // imports, each file counted on its own: main 800 + part 900 lines, both two groups: none
        char *I1 = OrganizePackage("org_parts_ok", 800, 2, 900, 2);
        FinishedBundle("2026-01-01_000007_org-x7", I1, "done");
        OrganizeExpect("2026-01-01_000007_org-x7", "organize: not needed (no file over 1500 lines)",
                       "size org_parts_ok.map lines=800 groups=2 over=no\nsize parts/part.map lines=900 groups=2 over=no\n", 1,
                       "main 800 + part 900 lines (1700 in all, each under)");
        // a part of 1600 lines with two groups: one
        char *I2 = OrganizePackage("org_parts_big", 800, 2, 1600, 2);
        FinishedBundle("2026-01-01_000008_org-x8", I2, "done");
        {
            char *o8 = QueueOut("organize", "2026-01-01_000008_org-x8", NULL);
            char *l8 = LastLineWith(o8, "organize: ");
            if (strstr(o8, "size org_parts_big.map lines=800 groups=2 over=no\nsize parts/part.map lines=1600 groups=2 over=yes\n") &&
                strstr(l8, "_organize-org_parts_big ") && CountOrganize() == 2)
                Ok("a part of 1600 lines with two groups: \"%s\"", l8);
            else Bad("a part over the limit: \"%s\", %d organize bundle(s)", l8, CountOrganize());
            free(l8);
            free(o8);
        }
        // a file over the limit holding one group counts too: one bundle, naming every file over the limit and
        // no other
        char *S = OrganizePackage("org_one_group", 2000, 1, 100, 1);
        FinishedBundle("2026-01-01_000009_org-x9", S, "done");
        {
            char *o9 = QueueOut("organize", "2026-01-01_000009_org-x9", NULL);
            char *l9 = LastLineWith(o9, "organize: ");
            char id9[256] = "";
            sscanf(l9, "organize: %255s", id9);
            const char *md9 = nob_temp_sprintf("%s/%s/request.md", gR, id9);
            if (strstr(o9, "size org_one_group.map lines=2000 groups=1 over=yes\nsize parts/part.map lines=100 groups=1 over=no\n") &&
                strstr(l9, "_organize-org_one_group ") && CountOrganize() == 3 &&
                FileHas(md9, Contains, "org_one_group.map  lines=2000 groups=1") && !FileHas(md9, Contains, "parts/part.map"))
                Ok("2000 lines in a single group: \"%s\", request.md names the file over the limit only", l9);
            else Bad("a single group over the limit: \"%s\", %d organize bundle(s), see %s", l9, CountOrganize(), md9);
            free(l9);
            free(o9);
        }
        // map-lines, the check a request session runs: the files over the limit, exit 1; the limit raised: exit 0
        {
            Nob_Cmd cmd = {0};
            Nob_String_Builder out = {0};
            nob_cmd_append(&cmd, ToolProgram("map-lines"), S);
            int over = ToolCapture(&cmd, &out, (ToolIo){.errToOut = true});
            nob_sb_append_null(&out);
            SavedEnv big = SetEnvFor("MONOLITH_ORGANIZE_LINES", "5000");
            Nob_String_Builder out2 = {0};
            nob_cmd_append(&cmd, ToolProgram("map-lines"), S);
            int under = ToolCapture(&cmd, &out2, (ToolIo){.errToOut = true});
            nob_sb_append_null(&out2);
            RestoreEnv(big);
            if (over == 1 && strstr(out.items, "over org_one_group.map lines=2000 groups=1\n") && !strstr(out.items, "parts/part.map") &&
                under == 0 && strstr(out2.items, "ok, no file over 5000 lines (2 files)"))
                Ok("map-lines: the file over the limit, exit 1; a higher limit: exit 0");
            else Bad("map-lines: exit %d \"%s\", at 5000 lines exit %d \"%s\"", over, out.items, under, out2.items);
            nob_cmd_free(cmd);
            nob_sb_free(out);
            nob_sb_free(out2);
        }
        // the package's opt-out file: none
        char *F = OrganizePackage("org_off", 1600, 2, 0, 0);
        AppendLine(nob_temp_sprintf("%s/.organize-off", F), "test: this package is never organized");
        FinishedBundle("2026-01-01_000010_org-x10", F, "done");
        OrganizeExpect("2026-01-01_000010_org-x10", nob_temp_sprintf("organize: not needed (%s/.organize-off)", F + rootLen), NULL, 3,
                       ".organize-off in the package");
        // main-cap: the main file's limit raised (map-lines, then organize), and edits keeping the line
        MainCapCases();
        char *C1 = CapPackage("cap_org", "main-cap 2", 2900, 2, 0, 0);
        FinishedBundle("2026-01-01_000011_org-x11", C1, "done");
        OrganizeExpect("2026-01-01_000011_org-x11", "organize: not needed (no file over 1500 lines, main file 3000)",
                       "size cap_org.map lines=2900 groups=2 limit=3000 over=no\n", 3, "main-cap 2, 2900 lines");
        char *C2 = CapPackage("cap_org_over", "main-cap 2", 3001, 2, 0, 0);
        FinishedBundle("2026-01-01_000012_org-x12", C2, "done");
        {
            char *o12 = QueueOut("organize", "2026-01-01_000012_org-x12", NULL);
            char *l12 = LastLineWith(o12, "organize: ");
            char id12[256] = "";
            sscanf(l12, "organize: %255s", id12);
            const char *json = strdup(nob_temp_sprintf("%s/%s/request.json", gR, id12));
            const char *md = strdup(nob_temp_sprintf("%s/%s/request.md", gR, id12));
            if (strstr(o12, "size cap_org_over.map lines=3001 groups=2 limit=3000 over=yes\n") && CountOrganize() == 4 &&
                FileHas(json, Contains, "\"organize\": { \"limit\": 1500, \"files\": [ { \"path\": \"cap_org_over.map\", "
                                        "\"lines\": 3001, \"groups\": 2, \"limit\": 3000, \"over\": true } ] }") &&
                FileHas(json, Contains, "files over 3000 lines into parts") &&
                FileHas(md, Contains, "**The main file's own limit:** 3000 lines") &&
                FileHas(md, Contains, "cap_org_over.map  lines=3001 groups=2 limit=3000 over=yes"))
                Ok("main-cap 2, 3001 lines: \"%s\", the bundle names the file's limit", l12);
            else Bad("main-cap 2, 3001 lines: \"%s\", %d organize bundle(s), see %s", l12, CountOrganize(), md);
            free((char *)json);
            free((char *)md);
            free(l12);
            free(o12);
        }
        free(C1);
        free(C2);
        MainCapEditCases();
        free(F);
        free(S);
        free(I2);
        free(I1);
        free(U);
        free(org);

        // end to end: a request on a package over the limit; the stub coordinator finishes it and runs organize,
        // the organize bundle is scheduled; the submitting editor (still polling, --submit-wait) picks it up
        // and its CTRL+K n (--close-submitted: the newest listed request) cancels it while it runs
        Echo("11b. end to end: the coordinator's organize step, the editor picks the bundle up, CTRL+K n cancels it");
        free((char *)gR);
        gR = strdup(nob_temp_sprintf("%s/requests-organize-e2e", gT));
        ToolMkdirP(gR);
        SavedEnv rd2 = SetEnvFor("MONOLITH_REQUESTS_DIR", gR);
        const char *outE = strdup(nob_temp_sprintf("%s/coordinator-organize.out", gT));
        SavedEnv run = SetEnvFor("MONOLITH_STUB_RUN", outE);
        SavedEnv wk = SetEnvFor("MONOLITH_STUB_WORK", "10");
        const char *E = strdup(nob_temp_sprintf("%s/org_e2e", gT));
        {
            Nob_Cmd cmd = {0};
            nob_cmd_append(&cmd, gGame, "--new-map", E);
            ToolRun(&cmd, (ToolIo){.out = nob_temp_sprintf("%s/newmap-org.out", gT), .errToOut = true});
            nob_cmd_free(cmd);
        }
        AppendMapLines(nob_temp_sprintf("%s/org_e2e.map", E), 1600, 2);
        // (the edit claimed at ~1 s and done at ~11 s, the organize bundle made then and claimed, done at ~22 s; the
        // editor tests every 2 s: picked up by ~14 s; the close at 19 s finds it running)
        const char *waitE[] = {"--submit-wait", "19", "--close-submitted"};
        char *E1 = Submit(E, "test organize end to end", waitE, 3);
        const char *subOut = strdup(nob_temp_sprintf("%s/submit-%d.out", gT, gN));
        char *made = FindLine(outE, Contains, nob_temp_sprintf("organize %s: organize: ", E1 ? E1 : "none"), false);
        char *eOrg = NULL;
        if (made) {
            const char *p = strstr(made, ": organize: ");
            p = p ? p + 12 : "";
            if (strncmp(p, "not needed", 10) != 0) eOrg = strndup(p, strcspn(p, " "));
        }
        const char *eId = eOrg ? eOrg : "none";
        if (eOrg && FileHas(outE, Contains, "Organizing ") && FileHas(outE, Contains, ": 1 file over 1500 lines (CTRL+K to cancel)."))
            Ok("the stub coordinator after finish done: \"%s\" and its \"Organizing ...\" line", strstr(made, "organize: "));
        else Bad("no organize bundle after the finished request (see %s)", outE);
        const char *e1[] = {eId};
        bool finished = WaitFor(30, AllFinal, e1, 1);
        char *picked = FindLine(subOut, Contains, nob_temp_sprintf("monolith: request %s picked up [", eId), false);
        if (picked) Ok("the running editor picked it up: \"%s\"", strstr(picked, "request "));
        else Bad("the running editor did not pick up %s (see %s)", eId, subOut);
        if (finished && StateIs(eId, "cancelled") && FileHas(subOut, Contains, "cancelling organize-org_e2e") &&
            FileHas(outE, Contains, nob_temp_sprintf("cancelled %s", eId)))
            Ok("CTRL+K n on it (--close-submitted): \"cancelling organize-org_e2e\", the coordinator cancelled it");
        else {
            char *state = StateOf(eId);
            Bad("cancelling the organize bundle: state %s (see %s, %s)", state, subOut, outE);
            free(state);
        }
        if (!FileHas(outE, Contains, nob_temp_sprintf("organize %s:", eId)))
            Ok("its cancel ran no organize step (only finish done does)");
        else Bad("the cancelled organize bundle ran an organize step (see %s)", outE);
        free(picked);
        free(made);
        free(eOrg);
        free(E1);
        char *pgO = LastGroup();
        KillGroup(pgO);
        free(pgO);
        free((char *)subOut);
        free((char *)E);
        free((char *)outE);

        RestoreEnv(wk);
        RestoreEnv(run);
        RestoreEnv(rd2);
        RestoreEnv(cg);
        RestoreEnv(cm);
        RestoreEnv(cl);
        RestoreEnv(ol);
        RestoreEnv(rd);
        free(O);
        free((char *)gR);
        gR = R1;
    }

parts:
    // 9b and 10b. a code change that waits for the developer's approval
    if (approvalPart) ApprovalCases();

    // 13. the chat session: watch, answer, chat-approve / chat-deny, cancel, pause and resume
    if (chatPart) ChatCases();

    // 14. requests on one map in parallel: work copies and landing
    if (parallelPart) ParallelCases();

    // 12. the request runner, which takes the coordinator's place for every other AI program
    if (opencodePart || opencodeFaults) RunnerCases("opencode", opencodePart, opencodeFaults);
    if (codexPart || codexFaults) RunnerCases("codex", codexPart, codexFaults);

    // the main repo: the queue never touched its HEAD, index or status
    {
        char *repoAfter = RepoState();
        if (strcmp(repoBefore, repoAfter) == 0) Ok("the main repo's HEAD, index and status are the same as before the test");
        else Bad("the main repo changed during the test (HEAD, index or git status; a concurrent edit by hand also shows here)");
        free(repoAfter);
        free(repoBefore);
        Echo("  (largest patch: %ld bytes)", gLargestPatch);
    }

    Echo("--- coordinator output: %s/coordinator.out, queue log: %s", gT + rootLen,
         strncmp(gLog, rootSlash, rootLen) == 0 ? gLog + rootLen : gLog);
    if (!keep && ToolTrash(gT, true) != 0) Echo("test-coordinator: could not trash %s", gT);
    if (!gFail) {
        Echo("test-coordinator: OK");
        return 0;
    }
    Echo("test-coordinator: FAILED");
    return 1;
}

// #endregion
