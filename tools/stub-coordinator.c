// tools/stub-coordinator.c -> build/tools/stub-coordinator: a fake request coordinator for tests (no Claude,
// no window). It applies the coordinator skill's scheduling rules (§4) through build/tools/request-queue
// (which row may start: the listing's ready=; how many at once: `load`'s suggest), lands what its workers did in
// their work copies, runs the merges (docs/request-queue.md section 4b), and after every finished (done) request
// its organize step (section 5a); keep them in step with the skill. Its "subagents" are child processes that sleep and write result.md.
// Reference: docs/code/stub-coordinator.md

#include "tool.h"

// The request-queue program (absolute path), set in main().
static const char *gQueue;

// T: `date '+%H:%M:%S.%3N'`, the time of day with milliseconds (cut, not rounded), into buf[32].
static const char *T(char buf[32])
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);
    char hms[16];
    strftime(hms, sizeof hms, "%H:%M:%S", &tm);
    snprintf(buf, 32, "%s.%03d", hms, (int)(ts.tv_nsec / 1000000L) % 1000);
    return buf;
}

// Runs request-queue with the given words; `quiet` sends its stdout to /dev/null (the script's
// `"$Q" ... > /dev/null`; its stderr stays ours). Returns its exit status.
static int Queue(bool quiet, const char *a, const char *b, const char *c, const char *d)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gQueue, a);
    if (b) nob_cmd_append(&cmd, b);
    if (c) nob_cmd_append(&cmd, c);
    if (d) nob_cmd_append(&cmd, d);
    int status = ToolRun(&cmd, (ToolIo){.out = quiet ? "/dev/null" : NULL});
    nob_cmd_free(cmd);
    return status;
}

// The coordinator's step after every `finish <id> done` (the coordinator skill; docs/request-queue.md section
// 5a): `request-queue organize <id>`, which makes an organize bundle when a map-text file of the package grew
// over the limit (and checks on its own that the bundle is done and not itself an organize bundle). Prints
// "<time> organize <id>: <its last line>" and, when it made one, the coordinator's line for the developer,
// "<time> Organizing <package>: <n> files over <limit> lines (CTRL+K to cancel)." The new bundle is scheduled
// like any other one of its package by the next pass.
static void Organize(const char *id)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gQueue, "organize", id);
    Nob_String_Builder out = {0};
    ToolCapture(&cmd, &out, (ToolIo){0});
    nob_cmd_free(cmd);
    nob_sb_append_null(&out);
    // the size lines (those with over=yes counted, and their limit when they share one: "limit=<n>" before
    // " over=yes" for a main file raised by main-cap) and the last "organize: " line
    int over = 0;
    long normal = strtol(ToolEnv("MONOLITH_ORGANIZE_LINES", "1500"), NULL, 10), shared = 0;
    bool mixed = false;
    char *last = NULL;
    for (char *line = out.items; *line;) {
        char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        if (strncmp(line, "size ", 5) == 0 && len >= 9 && strncmp(line + len - 9, " over=yes", 9) == 0) {
            size_t digits = len - 9;
            while (digits > 0 && line[digits - 1] >= '0' && line[digits - 1] <= '9') digits--;
            bool own = digits >= 7 && strncmp(line + digits - 7, " limit=", 7) == 0;
            long limit = own ? strtol(line + digits, NULL, 10) : normal;
            mixed |= over > 0 && limit != shared;
            shared = limit;
            over++;
        }
        if (strncmp(line, "organize: ", 10) == 0) {
            free(last);
            last = strndup(line, len);
        }
        line += len + (nl ? 1 : 0);
    }
    char t[32];
    printf("%s organize %s: %s\n", T(t), id, last ? last : "(no answer)");
    // "organize: <new-id> <package>": a bundle was made
    if (last && strncmp(last, "organize: not needed", 20) != 0) {
        const char *pkg = strchr(last + 10, ' ');
        char limits[64];
        if (mixed) snprintf(limits, sizeof(limits), "their line limits");
        else snprintf(limits, sizeof(limits), "%ld lines", shared);
        printf("%s Organizing %s: %d file%s over %s (CTRL+K to cancel).\n", T(t), pkg ? pkg + 1 : "?", over,
               over == 1 ? "" : "s", limits);
    }
    free(last);
    nob_sb_free(out);
}

// What a worker does in its turn. WORK_ASK, WORK_APPROVED and WORK_DENIED are a [needs-code] request's: it finds
// out that the engine has to change (needs-code.md, no result), then goes on with the developer's yes or no.
// WORK_QUESTION and WORK_ANSWERED are a [question] request's: it asks something (question.md, no result), then
// goes on with the answer (typed in the coordinator's terminal, or the chat session's answer.md). WORK_PART: one part
// of a [parts:<k>] request (a line in parts.md, no result). WORK_MERGE: the merge agent of a landing.
typedef enum { WORK_EDIT, WORK_ASK, WORK_APPROVED, WORK_DENIED, WORK_QUESTION, WORK_ANSWERED, WORK_PART, WORK_MERGE } Work;

// The merge agent's exit status: its reply MERGED, FAILED or QUESTION.
enum { MERGE_MERGED = 0, MERGE_FAILED = 3, MERGE_QUESTION = 4 };

// One worker: the bundle id, the pid of the child doing its "work" (0 = none), what its turn is, and its exit
// status once it is reaped.
typedef struct {
    char *id;
    pid_t pid;
    Work kind;
    int status;
} Worker;

// Whether the listing's first line said the queue is paused (the pause file): nothing new is claimed.
static bool gPaused = false;

// The workers started and not yet finished or cancelled (the script's `worker` array), and every child
// pid not yet reaped (a bash background job is reaped by bash; here the loop reaps them, so none stays a
// zombie, and a reaped pid is never signalled).
static struct {
    Worker *items;
    size_t count, capacity;
} gWorkers;
static struct {
    pid_t *items;
    size_t count, capacity;
} gChildren;

// The worker of a bundle, or NULL.
static Worker *FindWorker(const char *id)
{
    for (size_t i = 0; i < gWorkers.count; i++) {
        if (strcmp(gWorkers.items[i].id, id) == 0) return &gWorkers.items[i];
    }
    return NULL;
}

// `unset "worker[$id]"`: forgets the bundle's worker (the child itself is reaped by ReapChildren).
static void ForgetWorker(const char *id)
{
    for (size_t i = 0; i < gWorkers.count; i++) {
        if (strcmp(gWorkers.items[i].id, id) == 0) {
            free(gWorkers.items[i].id);
            gWorkers.items[i] = gWorkers.items[--gWorkers.count];
            return;
        }
    }
}

// Reaps every child that has exited, without waiting.
static void ReapChildren(void)
{
    for (size_t i = 0; i < gChildren.count;) {
        int status = 0;
        if (waitpid(gChildren.items[i], &status, WNOHANG) == gChildren.items[i]) {
            for (size_t k = 0; k < gWorkers.count; k++) {
                if (gWorkers.items[k].pid == gChildren.items[i]) gWorkers.items[k].status = ToolStatus(status);
            }
            gChildren.items[i] = gChildren.items[--gChildren.count];
        } else {
            i++;
        }
    }
}

// Whether the pid is a child not yet reaped (so signalling it reaches our worker, not a reused pid).
static bool Alive(pid_t pid)
{
    for (size_t i = 0; i < gChildren.count; i++) {
        if (gChildren.items[i] == pid) return true;
    }
    return false;
}

// One bundle of the listing: the id and the fields the rules need, the rest of its row (" state=... ...", with
// a leading space, as the script's `rest=" $rest"`), and its prompt line's text.
typedef struct {
    char *id;
    char *rest;
    char *prompt;
} Row;

// The value of " <key>=" in rest: sed -nE 's/.* key=([^ ]*).*/\1/p', i.e. after the last " key=", up to the
// next space. Heap string ("" when the key is missing).
static char *Field(const char *rest, const char *key)
{
    const char *want = nob_temp_sprintf(" %s=", key);
    const char *at = NULL;
    for (const char *p = strstr(rest, want); p; p = strstr(p + 1, want)) at = p;
    if (!at) return strdup("");
    at += strlen(want);
    return strndup(at, strcspn(at, " "));
}

// Reads `request-queue list` into rows: a line starting with "    prompt " gives the prompt of the row
// before it (the text after its first ": "), a line with " state=" is a row (`read -r id rest`: the first
// word, then the rest with outer blanks removed); "(N open)" is skipped.
static void ReadList(Row **rows, size_t *count)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gQueue, "list");
    Nob_String_Builder out = {0};
    ToolCapture(&cmd, &out, (ToolIo){0});
    nob_cmd_free(cmd);
    *rows = NULL;
    *count = 0;
    for (size_t i = 0; i < out.count;) {
        size_t end = i;
        while (end < out.count && out.items[end] != '\n') end++;
        char *line = strndup(out.items + i, end - i);
        bool first = i == 0;
        i = end + 1;
        if (first) gPaused = strncmp(line, "paused=yes", 10) == 0;
        if (strncmp(line, "    prompt ", 11) == 0) {
            const char *colon = strstr(line, ": ");
            if (*count) {
                free((*rows)[*count - 1].prompt);
                (*rows)[*count - 1].prompt = strdup(colon ? colon + 2 : line);
            }
        } else if (strstr(line, " state=")) {
            // read -r id rest: blanks around the words go
            char *p = line;
            while (*p == ' ' || *p == '\t') p++;
            size_t idLen = strcspn(p, " \t");
            char *rest = p + idLen;
            while (*rest == ' ' || *rest == '\t') rest++;
            size_t restLen = strlen(rest);
            while (restLen > 0 && (rest[restLen - 1] == ' ' || rest[restLen - 1] == '\t')) restLen--;
            *rows = realloc(*rows, (*count + 1) * sizeof **rows);
            (*rows)[*count] = (Row){
                .id = strndup(p, idLen),
                .rest = strdup(nob_temp_sprintf(" %.*s", (int)restLen, rest)),
                .prompt = strdup(""),
            };
            (*count)++;
        }
        free(line);
    }
    nob_sb_free(out);
}

static void FreeRows(Row *rows, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        free(rows[i].id);
        free(rows[i].rest);
        free(rows[i].prompt);
    }
    free(rows);
}

// The number in the prompt's "[<word>:<n>]", 0 when it has none.
static int PromptNumber(const char *prompt, const char *word)
{
    const char *at = strstr(prompt, nob_temp_sprintf("[%s:", word));
    return at ? atoi(at + strlen(word) + 2) : 0;
}

// The requests folder.
static const char *Requests(void)
{
    return ToolEnv("MONOLITH_REQUESTS_DIR", nob_temp_sprintf("%s/requests", gToolRoot));
}

// Appends a line to a file.
static void AppendLine(const char *path, const char *line)
{
    FILE *f = fopen(path, "ab");
    if (!f) return;
    fprintf(f, "%s\n", line);
    if (fclose(f) != 0) ToolErr("%s: %s", path, strerror(errno));
}

// Rewrites a text file line by line: `edit` gets each line (without its newline) and appends what it becomes.
typedef void (*LineEdit)(Nob_String_Builder *out, const char *line, void *data);

static void EditLines(const char *path, LineEdit edit, void *data)
{
    Nob_String_Builder text = {0}, out = {0};
    if (access(path, R_OK) != 0 || !nob_read_entire_file(path, &text)) return;
    nob_sb_append_null(&text);
    for (char *line = text.items; *line;) {
        size_t n = strcspn(line, "\n");
        bool more = line[n] == '\n';
        line[n] = '\0';
        edit(&out, line, data);
        line += n + more;
    }
    if (!nob_write_entire_file(path, out.items ? out.items : "", out.count)) ToolErr("%s: not written", path);
    nob_sb_free(text);
    nob_sb_free(out);
}

// [box:<n>]: the line "# slot <n>" of the main map becomes a box that names the request ("id <k> box ..." with
// [id:<k>]).
typedef struct {
    int slot, idNumber;
    const char *id;
} SlotEdit;

static void FillSlot(Nob_String_Builder *out, const char *line, void *data)
{
    const SlotEdit *e = data;
    if (strcmp(line, nob_temp_sprintf("# slot %d", e->slot)) != 0) {
        nob_sb_appendf(out, "%s\n", line);
        return;
    }
    if (e->idNumber) nob_sb_appendf(out, "id %d ", e->idNumber);
    nob_sb_appendf(out, "box %d 0 0 %d 1 1 # %s\n", 4 * e->slot, 4 * e->slot + 1, e->id);
}

// The merge agent's keep-both: git's marker lines go (and the base part some configurations add).
static void KeepBoth(Nob_String_Builder *out, const char *line, void *data)
{
    bool *base = data;
    if (strncmp(line, "||||||| ", 8) == 0) *base = true;
    else if (strcmp(line, "=======") == 0) *base = false;
    else if (strncmp(line, "<<<<<<< ", 8) != 0 && strncmp(line, ">>>>>>> ", 8) != 0 && !*base) nob_sb_appendf(out, "%s\n", line);
}

// The merge agent's way out of a duplicate id: the request's own lines lose theirs.
static void DropOwnId(Nob_String_Builder *out, const char *line, void *data)
{
    const char *id = data;
    if (strncmp(line, "id ", 3) == 0 && strstr(line, id)) {
        line += 3;
        line += strcspn(line, " ");
        line += *line == ' ';
    }
    nob_sb_appendf(out, "%s\n", line);
}

// The merge agent's work in the copy, by the prompt's words: [merge-fail] fails, [merge-ask] asks until there is an
// answer.md, else both sides are kept. Its exit status.
static int Merge(const char *bundle, const char *id, const char *copy, const char *prompt)
{
    if (strstr(prompt, "[merge-fail]")) return MERGE_FAILED;
    if (strstr(prompt, "[merge-ask]") && access(nob_temp_sprintf("%s/answer.md", bundle), F_OK) != 0) {
        AppendLine(nob_temp_sprintf("%s/question.md", bundle), "Stub: the two requests contradict each other, which one?");
        return MERGE_QUESTION;
    }
    Nob_String_Builder text = {0};
    if (!nob_read_entire_file(nob_temp_sprintf("%s/landing.txt", bundle), &text)) return MERGE_FAILED;
    nob_sb_append_null(&text);
    int files = 0;
    for (char *line = text.items; *line;) {
        size_t n = strcspn(line, "\n");
        if (strncmp(line, "file ", 5) == 0) {
            bool base = false;
            EditLines(nob_temp_sprintf("%s/%.*s", copy, (int)(n - 5), line + 5), KeepBoth, &base);
            files++;
        }
        line += n + (line[n] == '\n');
    }
    nob_sb_free(text);
    if (!files) EditLines(nob_temp_sprintf("%s/%s.map", copy, nob_path_name(copy)), DropOwnId, (void *)id);
    AppendLine(nob_temp_sprintf("%s/merge.md", bundle), files ? "Stub: kept both sides" : "Stub: dropped the second id");
    return MERGE_MERGED;
}

// Starts the "subagent" of a claimed bundle: a child that does what the prompt's words say in `folder` (its work
// copy, or the package when it has none), sleeps MONOLITH_STUB_WORK seconds and writes the bundle's result.md (or its
// needs-code.md, question.md, or a line of parts.md), then exits. An approved one changes
// <MONOLITH_CODE_REPO>/src/engine.c (never the real repository: nothing when the variable isn't set). part: which
// part of a [parts:<k>] request, from 1. Returns its pid.
static pid_t StartWorker(const char *id, const char *folder, const char *prompt, Work kind, int part, double work)
{
    // abs: the folder as an absolute path (relative ones are relative to the repo root)
    char *abs = folder[0] == '/' ? strdup(folder) : strdup(nob_temp_sprintf("%s/%s", gToolRoot, folder));
    char *bundle = strdup(nob_temp_sprintf("%s/%s", Requests(), id));
    char *result = strdup(nob_temp_sprintf("%s/%s", bundle, kind == WORK_ASK ? "needs-code.md" : kind == WORK_QUESTION ? "question.md" : "result.md"));
    const char *code = ToolEnv("MONOLITH_CODE_REPO", "");
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        // the child: no stdio buffers of the parent are flushed again (_exit), nothing else is touched
        struct timespec ts = {(time_t)work, (long)((work - (double)(time_t)work) * 1e9)};
        if (kind == WORK_MERGE) {
            while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
            _exit(Merge(bundle, id, abs, prompt));
        }
        if (kind != WORK_ASK && kind != WORK_QUESTION) {
            if (strstr(prompt, "[edit]")) AppendLine(nob_temp_sprintf("%s/stub-edit.txt", abs), nob_temp_sprintf("stub edit for %s", id));
            if (strstr(prompt, "[brief]")) AppendLine(nob_temp_sprintf("%s/MAP.md", abs), nob_temp_sprintf("- stub brief for %s", id));
            int slot = PromptNumber(prompt, "box");
            if (slot) {
                SlotEdit e = {slot + (part ? part - 1 : 0), PromptNumber(prompt, "id"), id};
                EditLines(nob_temp_sprintf("%s/%s.map", abs, nob_path_name(abs)), FillSlot, &e);
            }
        }
        if (kind == WORK_APPROVED && *code) AppendLine(nob_temp_sprintf("%s/src/engine.c", code), nob_temp_sprintf("// changed for %s", id));
        while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
        if (kind == WORK_PART) {
            AppendLine(nob_temp_sprintf("%s/parts.md", bundle), nob_temp_sprintf("Stub part %d of %d", part, PromptNumber(prompt, "parts")));
            _exit(0);
        }
        FILE *f = fopen(result, "wb");
        if (f) {
            if (kind == WORK_ASK) fprintf(f, "Stub: the engine has to change for this\n\nFiles: src/engine.c\n");
            else if (kind == WORK_QUESTION) fprintf(f, "Stub: which one do you want?\n\nA or B.\n");
            else if (kind == WORK_ANSWERED) fprintf(f, "Stub coordinator: %s done (answered)\n\nNothing was changed (test double).\n", id);
            else if (kind == WORK_DENIED) fprintf(f, "Not done: the change of src/engine.c, not approved (%s)\n", id);
            else fprintf(f, "Stub coordinator: %s done\n\nNothing was changed (test double).\n", id);
            if (fclose(f) != 0) {
                ToolErr("%s: %s", result, strerror(errno));
                _exit(1);
            }
        }
        _exit(0);
    }
    free(abs);
    free(bundle);
    free(result);
    return pid;
}

// The folder a row's workers edit: its work copy (work=), else the package. Heap string.
static char *WorkFolder(const Row *row)
{
    char *work = Field(row->rest, "work");
    if (strcmp(work, "none") != 0) return work;
    free(work);
    return Field(row->rest, "package");
}

// Starts a worker and remembers it as the bundle's. A [parts:<k>] request's turn is its next part, and the last
// one ends like any request.
static void StartTurn(const Row *row, Work kind, double work)
{
    char *folder = WorkFolder(row), *landed = Field(row->rest, "parts");
    int part = PromptNumber(row->prompt, "parts") ? atoi(landed) + 1 : 0;
    if (kind == WORK_EDIT && part && part < PromptNumber(row->prompt, "parts")) kind = WORK_PART;
    pid_t pid = StartWorker(row->id, folder, row->prompt, kind, part, work);
    if (pid > 0) nob_da_append(&gChildren, pid);
    ForgetWorker(row->id);
    nob_da_append(&gWorkers, ((Worker){strdup(row->id), pid, kind, 0}));
    free(landed);
    free(folder);
}

// Ends or lands a row: `finish <id> done`, or `land <id>` for a part. When it is through, the request has ended or
// goes on with its next part; else the listing's landing= says what the next pass does. False: it stays as it is.
static bool Land(const char *id, bool part)
{
    char t[32];
    int status = Queue(true, part ? "land" : "finish", id, part ? NULL : "done", NULL);
    if (status == 0 && !part) {
        printf("%s end %s\n", T(t), id);
        ForgetWorker(id);
        Organize(id);
    } else if (status == 0) {
        printf("%s part %s landed\n", T(t), id);
        ForgetWorker(id);       // (no worker, no landing: the next pass starts its next turn)
    } else if (status != 4) {
        printf("%s landing %s: exit %d\n", T(t), id, status);
    }
    return status == 0;
}

// `load`'s working < suggest: there is room for one more.
static bool Room(void)
{
    Nob_Cmd cmd = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&cmd, gQueue, "load");
    ToolCapture(&cmd, &out, (ToolIo){0});
    nob_cmd_free(cmd);
    nob_sb_append_null(&out);
    char *working = Field(out.items, "working"), *suggest = Field(out.items, "suggest");
    suggest[strcspn(suggest, "\n")] = '\0';
    bool room = atoi(working) < atoi(suggest);
    free(working);
    free(suggest);
    nob_sb_free(out);
    return room;
}

// The developer's answer to a code change: a test makes the file stub-approve or stub-deny in the bundle.
static bool Answered(const char *id, const char *name)
{
    return access(nob_temp_sprintf("%s/%s/%s", Requests(), id, name), F_OK) == 0;
}

// Whether $MONOLITH_ACCOUNT ("main" when unset) is in the comma-separated MONOLITH_STUB_LIMITED: this
// "account" has reached its usage limit (the same rule as stub-classifier's)
static bool Limited(void)
{
    const char *list = ToolEnv("MONOLITH_STUB_LIMITED", "");
    const char *account = ToolEnv("MONOLITH_ACCOUNT", "main");
    size_t n = strlen(account);
    for (const char *p = list; *p;) {
        size_t len = strcspn(p, ",");
        if (len == n && strncmp(p, account, n) == 0) return true;
        p += len;
        if (*p == ',') p++;
    }
    return false;
}

// The usage limit, as a real coordinator meets it (the coordinator skill, §6a): its subagents stop
// (SIGTERM to the workers), Claude Code's StopFailure hook runs `request-queue limit --hook` with the
// hook's JSON on stdin (no reset time in the text: the editor counts MONOLITH_LIMIT_RETRY), and the
// session waits at its prompt, holding the lock, until the editor stops it.
static void HitLimit(void)
{
    char t[32];
    printf("%s stub-coordinator: usage limit reached (account %s)\n", T(t), ToolEnv("MONOLITH_ACCOUNT", "main"));
    for (size_t i = 0; i < gWorkers.count; i++) {
        if (gWorkers.items[i].pid > 0 && Alive(gWorkers.items[i].pid)) kill(gWorkers.items[i].pid, SIGTERM);
    }
    char *hookIn = strdup(nob_temp_sprintf("%s/.coordinator/stub-hook.json", Requests()));
    const char *json = "{\"hook_event_name\":\"StopFailure\",\"error\":\"rate_limit\",\"error_details\":\"429 Too Many Requests\","
                       "\"last_assistant_message\":\"You've hit your session limit\"}\n";
    FILE *f = fopen(hookIn, "wb");
    if (f) {
        fputs(json, f);
        if (fclose(f) != 0) ToolErr("%s: %s", hookIn, strerror(errno));
    }
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gQueue, "limit", "--hook");
    ToolRun(&cmd, (ToolIo){.in = hookIn});
    nob_cmd_free(cmd);
    free(hookIn);
    for (;;) {
        ReapChildren();
        nanosleep(&(struct timespec){1, 0}, NULL);
    }
}

int main(int argc, char **argv)
{
    ToolInit(argv, "stub-coordinator", "stub-coordinator");
    gQueue = strdup(ToolProgram("request-queue"));
    // its output goes to a file (the stub terminal's MONOLITH_STUB_RUN) and it ends by being killed: every
    // line must be in the file as soon as it is printed, as the script's echo put it there
    setvbuf(stdout, NULL, _IOLBF, 0);
    char *workText = strdup(ToolEnv("MONOLITH_STUB_WORK", "3"));
    double work = strtod(workText, NULL);
    char t[32];

    printf("%s stub-coordinator: started (pid %ld), args: %d\n", T(t), (long)getpid(), argc - 1);
    // which account it runs on (the editor's env words: MONOLITH_ACCOUNT, the fallback's CLAUDE_CONFIG_DIR)
    printf("%s stub-coordinator: account=%s config=%s prompt-account-line=%s\n", T(t), ToolEnv("MONOLITH_ACCOUNT", "-"),
           ToolEnv("CLAUDE_CONFIG_DIR", "-"), argc > 1 && strstr(argv[argc - 1], "\nAccount: ") ? "yes" : "no");
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--settings") == 0) printf("%s stub-coordinator: --settings %s\n", T(t), argv[i + 1]);
    }
    // MONOLITH_STUB_COORD_LIMIT=<s>: on an account in MONOLITH_STUB_LIMITED, the limit comes s seconds in
    double limitAfter = Limited() ? strtod(ToolEnv("MONOLITH_STUB_COORD_LIMIT", "0"), NULL) : 0.0;
    struct timespec started;
    clock_gettime(CLOCK_MONOTONIC, &started);
    Queue(false, "start", NULL, NULL, NULL);

    for (;;) {
        ReapChildren();
        if (limitAfter > 0.0) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if ((double)(now.tv_sec - started.tv_sec) + (now.tv_nsec - started.tv_nsec) / 1e9 >= limitAfter) HitLimit();
        }
        Row *rows;
        size_t count;
        ReadList(&rows, &count);
        int open = 0;                   // every bundle that isn't queued (it keeps code from starting)
        bool code = false;
        bool again = false;             // something was claimed: the next pass reads the new listing at once
        size_t approved = count;        // the oldest approved code request that hasn't gone on yet (count: none)
        int waiting = 0;                // how many of those there are

        // The running ones: finished (result.md), landing, cancelled, or still busy
        for (size_t i = 0; i < count; i++) {
            char *state = Field(rows[i].rest, "state");
            char *landing = Field(rows[i].rest, "landing"), *landingFor = Field(rows[i].rest, "landing-for");
            const char *id = rows[i].id, *prompt = rows[i].prompt;
            Worker *w = FindWorker(id);
            bool part = strcmp(landingFor, "part") == 0, lands = strcmp(landing, "none") != 0;
            bool claimed = strcmp(state, "claimed") == 0, result = strstr(rows[i].rest, " result=yes") != NULL;
            if (claimed || strcmp(state, "question") == 0 || strcmp(state, "approval") == 0) {
                if (strstr(rows[i].rest, " cancel=yes") && (lands || !result)) {
                    if (w && w->pid > 0 && Alive(w->pid)) kill(w->pid, SIGTERM);
                    ForgetWorker(id);
                    if (Queue(true, "finish", id, "cancelled", "Cancelled by the developer while running") == 0) {
                        printf("%s cancelled %s\n", T(t), id);
                    }
                } else if (claimed && lands) {
                    open++;
                    bool merging = strcmp(landing, "merging") == 0;
                    bool failed = false;
                    if (strcmp(landing, "waiting") == 0) {
                        Land(id, part);
                    } else if (merging && w && w->kind == WORK_MERGE && !Alive(w->pid)) {
                        int status = w->status;
                        ForgetWorker(id);
                        printf("%s merge %s: %s\n", T(t), id, status == MERGE_MERGED ? "MERGED" : status == MERGE_QUESTION ? "QUESTION" : "FAILED");
                        if (status == MERGE_MERGED) Land(id, part);
                        else if (status == MERGE_QUESTION) Queue(true, "set", id, "question", NULL);
                        else failed = true;
                    }
                    // a fresh merge agent: for a conflict, and again after one that failed
                    if (failed || (!merging && strcmp(landing, "waiting") != 0)) {
                        int status = Queue(true, "merge", id, NULL, NULL);
                        if (status == 0) {
                            printf("%s merge %s start\n", T(t), id);
                            StartTurn(&rows[i], WORK_MERGE, work);
                        } else if (status == 5 && Queue(true, "finish", id, "failed", "two merges with the other requests' changes failed") == 0) {
                            printf("%s failed %s (two merges failed)\n", T(t), id);
                        }
                    }
                } else if (result && strcmp(state, "question") != 0) {
                    if (!Land(id, false)) open++;
                } else {
                    open++;
                    if (strstr(prompt, "[code]")) code = true;
                    char *decision = Field(rows[i].rest, "approval");
                    char *chat = Field(rows[i].rest, "decision"), *answer = Field(rows[i].rest, "answer");
                    if (strcmp(state, "approval") == 0) {
                        // waits for the developer, like a question: it holds nothing back. The word comes
                        // from the chat session's decision.md (the listing's decision=; the coordinator reads that
                        // fixed word and nothing else) or from a file a test makes (stub-approve, stub-deny)
                        if (Answered(id, "stub-approve") || strcmp(chat, "approved") == 0) {
                            if (Queue(true, "approve", id, NULL, NULL) == 0) printf("%s approved %s\n", T(t), id);
                        } else if ((Answered(id, "stub-deny") || strcmp(chat, "denied") == 0) && Queue(true, "deny", id, NULL, NULL) == 0) {
                            printf("%s denied %s\n", T(t), id);
                            StartTurn(&rows[i], WORK_DENIED, work);
                        }
                    } else if (strcmp(state, "question") == 0) {
                        // waits for the developer. The chat session's answer (answer=yes) is relayed: claimed again,
                        // and the worker goes on, or its landing does when the merge agent had asked (the text is
                        // below line 1 of answer.md; the stub doesn't read it, as the coordinator doesn't)
                        if (strcmp(answer, "yes") == 0 && Queue(true, "set", id, "claimed", NULL) == 0) {
                            printf("%s answered %s\n", T(t), id);
                            if (!lands) StartTurn(&rows[i], WORK_ANSWERED, work);
                        }
                    } else if (w && w->kind == WORK_QUESTION && !Alive(w->pid)) {
                        // its worker has ended without a result: it asked something
                        ForgetWorker(id);
                        if (Queue(true, "set", id, "question", NULL) == 0) printf("%s question %s\n", T(t), id);
                    } else if (w && w->kind == WORK_PART && !Alive(w->pid)) {
                        // it replied PART: that much lands, then its next turn
                        Land(id, true);
                    } else if (!w && PromptNumber(prompt, "parts")) {
                        StartTurn(&rows[i], WORK_EDIT, work);
                    } else if (strcmp(decision, "approved") == 0) {
                        code = true;
                        if (!w && waiting++ == 0) approved = i;
                    } else if (strstr(prompt, "[needs-code]") && strcmp(decision, "none") == 0 && w && !Alive(w->pid)) {
                        // its worker has ended without a result: it replied NEEDS-CODE
                        ForgetWorker(id);
                        if (Queue(true, "set", id, "approval", NULL) == 0) printf("%s approval %s (needs a code change)\n", T(t), id);
                    }
                    free(decision);
                    free(chat);
                    free(answer);
                }
            }
            free(state);
            free(landing);
            free(landingFor);
        }

        // The approved code request goes on once every other open bundle only waits for the same
        if (approved < count && open == waiting) {
            printf("%s resume %s [code]\n", T(t), rows[approved].id);
            StartTurn(&rows[approved], WORK_APPROVED, work);
        }

        // The queued ones, oldest first: the first that is ready starts, when there is room
        for (size_t i = 0; i < count && !again; i++) {
            char *state = Field(rows[i].rest, "state"), *pkg = Field(rows[i].rest, "package"), *ready = Field(rows[i].rest, "ready");
            const char *id = rows[i].id, *prompt = rows[i].prompt;
            bool stop = false;
            if (strcmp(state, "queued") == 0) {
                bool isCode = strstr(prompt, "[code]") != NULL;
                if (strstr(rows[i].rest, " cancel=yes")) {
                    if (Queue(true, "finish", id, "cancelled", "Cancelled by the developer before it started") == 0) {
                        printf("%s cancelled %s (queued)\n", T(t), id);
                    }
                } else if (gPaused) {
                    // the queue is paused (the pause file): nothing new is claimed; running ones go on
                } else if (code) {
                    stop = true;  // a code request runs or waits: nothing newer starts
                } else if (isCode && open > 0) {
                    code = true;
                    printf("%s wait %s (code request: waits until it is alone)\n", T(t), id);
                    stop = true;
                } else if (strcmp(ready, "yes") != 0) {
                    // it waits for something (its package, an older request): the next one
                } else if (!Room()) {
                    stop = true;
                } else if (Queue(true, "claim", id, isCode ? "code" : NULL, NULL) == 0) {
                    printf("%s start %s %s%s\n", T(t), id, pkg, isCode ? " [code]" : "");
                    again = true;
                }
            }
            free(state);
            free(pkg);
            free(ready);
            if (again) {
                // its row as it is now names the work copy
                Row *now;
                size_t n;
                ReadList(&now, &n);
                for (size_t k = 0; k < n; k++) {
                    if (strcmp(now[k].id, id) == 0) {
                        StartTurn(&now[k], strstr(prompt, "[needs-code]") ? WORK_ASK : strstr(prompt, "[question]") ? WORK_QUESTION : WORK_EDIT, work);
                    }
                }
                FreeRows(now, n);
            }
            if (stop) break;
        }

        // this pass's lists go
        FreeRows(rows, count);
        nob_temp_reset();

        // Wait for the next event, or a second (workers finish without an event)
        if (!again) Queue(true, "wait", "--timeout", "1", NULL);
    }
}
