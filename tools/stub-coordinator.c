// tools/stub-coordinator.c -> build/tools/stub-coordinator: a fake request coordinator for tests (no Claude,
// no window). It applies the coordinator skill's scheduling rules (§4) through build/tools/request-queue,
// and after every finished (done) request its organize step (docs/request-queue.md section 5a); keep them in
// step with the skill. Its "subagents" are child processes that sleep and write result.md.
// Reference: docs/code/stub-coordinator.md

#include "tool.h"

// The most subagents at once (one GPU renders every --shot).
#define MAX_RUNNING 3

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
    // the size lines (those with over=yes counted) and the last "organize: " line
    int over = 0;
    char *last = NULL;
    for (char *line = out.items; *line;) {
        char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        if (strncmp(line, "size ", 5) == 0 && len >= 9 && strncmp(line + len - 9, " over=yes", 9) == 0) over++;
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
        const char *limit = ToolEnv("MONOLITH_ORGANIZE_LINES", "1500");
        printf("%s Organizing %s: %d file%s over %s lines (CTRL+K to cancel).\n", T(t), pkg ? pkg + 1 : "?", over,
               over == 1 ? "" : "s", limit);
    }
    free(last);
    nob_sb_free(out);
}

// What a worker does in its turn. WORK_ASK, WORK_APPROVED and WORK_DENIED are a [needs-code] request's: it finds
// out that the engine has to change (needs-code.md, no result), then goes on with the developer's yes or no.
// WORK_QUESTION and WORK_ANSWERED are a [question] request's: it asks something (question.md, no result), then
// goes on with the answer (typed in the coordinator's terminal, or the chat session's answer.md).
typedef enum { WORK_EDIT, WORK_ASK, WORK_APPROVED, WORK_DENIED, WORK_QUESTION, WORK_ANSWERED } Work;

// One worker: the bundle id, the pid of the child doing its "work" (0 = none) and what its turn is.
typedef struct {
    char *id;
    pid_t pid;
    Work kind;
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
        if (waitpid(gChildren.items[i], NULL, WNOHANG) == gChildren.items[i]) {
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
static void ReadList(Row **rows, size_t *count, char ***prompts, size_t *promptCount)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, gQueue, "list");
    Nob_String_Builder out = {0};
    ToolCapture(&cmd, &out, (ToolIo){0});
    nob_cmd_free(cmd);
    *rows = NULL;
    *count = 0;
    *prompts = NULL;
    *promptCount = 0;
    for (size_t i = 0; i < out.count;) {
        size_t end = i;
        while (end < out.count && out.items[end] != '\n') end++;
        char *line = strndup(out.items + i, end - i);
        bool first = i == 0;
        i = end + 1;
        if (first) gPaused = strncmp(line, "paused=yes", 10) == 0;
        if (strncmp(line, "    prompt ", 11) == 0) {
            const char *colon = strstr(line, ": ");
            *prompts = realloc(*prompts, (*promptCount + 1) * sizeof **prompts);
            (*prompts)[(*promptCount)++] = strdup(colon ? colon + 2 : line);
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
            };
            (*count)++;
        }
        free(line);
    }
    nob_sb_free(out);
}

// The set of busy packages for one pass (the script's `busy` array).
typedef struct {
    char **items;
    size_t count, capacity;
} Names;

// Whether name is in the set.
static bool Has(Names *set, const char *name)
{
    for (size_t i = 0; i < set->count; i++) {
        if (strcmp(set->items[i], name) == 0) return true;
    }
    return false;
}

// Starts the "subagent" of a claimed bundle: a child that (with [edit], but not before it asks) appends a line
// to the package's stub-edit.txt, sleeps MONOLITH_STUB_WORK seconds and writes the bundle's result.md (or its
// needs-code.md), then exits. An approved one changes <MONOLITH_CODE_REPO>/src/engine.c (never the real
// repository: nothing when the variable isn't set). Returns its pid.
static pid_t StartWorker(const char *id, const char *pkg, bool edit, Work kind, double work)
{
    // abs: the package as an absolute path (relative ones are relative to the repo root)
    char *abs = pkg[0] == '/' ? strdup(pkg) : strdup(nob_temp_sprintf("%s/%s", gToolRoot, pkg));
    const char *requests = ToolEnv("MONOLITH_REQUESTS_DIR", nob_temp_sprintf("%s/requests", gToolRoot));
    char *result = strdup(nob_temp_sprintf("%s/%s/%s", requests, id, kind == WORK_ASK ? "needs-code.md" : kind == WORK_QUESTION ? "question.md" : "result.md"));
    const char *code = ToolEnv("MONOLITH_CODE_REPO", "");
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        // the child: no stdio buffers of the parent are flushed again (_exit), nothing else is touched
        if (edit && kind != WORK_ASK && kind != WORK_QUESTION) {
            const char *editPath = nob_temp_sprintf("%s/stub-edit.txt", abs);
            FILE *f = fopen(editPath, "ab");
            if (f) {
                fprintf(f, "stub edit for %s\n", id);
                if (fclose(f) != 0) ToolErr("%s: %s", editPath, strerror(errno));
            }
        }
        if (kind == WORK_APPROVED && *code) {
            const char *engine = nob_temp_sprintf("%s/src/engine.c", code);
            FILE *f = fopen(engine, "ab");
            if (f) {
                fprintf(f, "// changed for %s\n", id);
                if (fclose(f) != 0) ToolErr("%s: %s", engine, strerror(errno));
            }
        }
        struct timespec ts = {(time_t)work, (long)((work - (double)(time_t)work) * 1e9)};
        while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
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
    free(result);
    return pid;
}

// Starts a worker and remembers it as the bundle's.
static void StartTurn(const char *id, const char *pkg, const char *prompt, Work kind, double work)
{
    pid_t pid = StartWorker(id, pkg, strstr(prompt, "[edit]") != NULL, kind, work);
    if (pid > 0) nob_da_append(&gChildren, pid);
    ForgetWorker(id);
    nob_da_append(&gWorkers, ((Worker){strdup(id), pid, kind}));
}

// The developer's answer to a code change: a test makes the file stub-approve or stub-deny in the bundle.
static bool Answered(const char *id, const char *name)
{
    const char *requests = ToolEnv("MONOLITH_REQUESTS_DIR", nob_temp_sprintf("%s/requests", gToolRoot));
    return access(nob_temp_sprintf("%s/%s/%s", requests, id, name), F_OK) == 0;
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
    const char *requests = ToolEnv("MONOLITH_REQUESTS_DIR", nob_temp_sprintf("%s/requests", gToolRoot));
    char *hookIn = strdup(nob_temp_sprintf("%s/.coordinator/stub-hook.json", requests));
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
        char **prompts;
        size_t promptCount;
        ReadList(&rows, &count, &prompts, &promptCount);
        Names busy = {0};
        int running = 0, open = 0;      // subagents at work; every bundle that isn't queued (it keeps code from starting)
        bool code = false;
        size_t approved = count;        // the oldest approved code request that hasn't gone on yet (count: none)
        int waiting = 0;                // how many of those there are

        // The running ones: finished (result.md), cancelled, or still busy
        for (size_t i = 0; i < count; i++) {
            char *state = Field(rows[i].rest, "state");
            char *pkg = Field(rows[i].rest, "package");
            const char *id = rows[i].id;
            const char *prompt = i < promptCount ? prompts[i] : "";
            if (strcmp(state, "claimed") == 0 || strcmp(state, "question") == 0 || strcmp(state, "approval") == 0) {
                if (strstr(rows[i].rest, " result=yes")) {
                    if (Queue(true, "finish", id, "done", NULL) == 0) {
                        printf("%s end %s\n", T(t), id);
                        Organize(id);
                    }
                    ForgetWorker(id);
                } else if (strstr(rows[i].rest, " cancel=yes")) {
                    Worker *w = FindWorker(id);
                    if (w && w->pid > 0 && Alive(w->pid)) kill(w->pid, SIGTERM);
                    ForgetWorker(id);
                    if (Queue(true, "finish", id, "cancelled", "Cancelled by the developer while running") == 0) {
                        printf("%s cancelled %s\n", T(t), id);
                    }
                } else {
                    open++;
                    nob_da_append(&busy, strdup(pkg));
                    if (strstr(prompt, "[code]")) code = true;
                    char *decision = Field(rows[i].rest, "approval");
                    Worker *w = FindWorker(id);
                    char *chat = Field(rows[i].rest, "decision"), *answer = Field(rows[i].rest, "answer");
                    if (strcmp(state, "approval") == 0) {
                        // waits for the developer, like a question: holds nothing back but its package. The word comes
                        // from the chat session's decision.md (the listing's decision=; the coordinator reads that
                        // fixed word and nothing else) or from a file a test makes (stub-approve, stub-deny)
                        if (Answered(id, "stub-approve") || strcmp(chat, "approved") == 0) {
                            if (Queue(true, "approve", id, NULL, NULL) == 0) printf("%s approved %s\n", T(t), id);
                        } else if ((Answered(id, "stub-deny") || strcmp(chat, "denied") == 0) && Queue(true, "deny", id, NULL, NULL) == 0) {
                            printf("%s denied %s\n", T(t), id);
                            StartTurn(id, pkg, prompt, WORK_DENIED, work);
                            running++;
                        }
                    } else if (strcmp(state, "question") == 0) {
                        // waits for the developer: holds its package only. The chat session's answer (answer=yes) is
                        // relayed: claimed again, and the worker goes on (its text is below line 1 of answer.md; the
                        // stub doesn't read it, as the coordinator doesn't)
                        if (strcmp(answer, "yes") == 0 && Queue(true, "set", id, "claimed", NULL) == 0) {
                            printf("%s answered %s\n", T(t), id);
                            StartTurn(id, pkg, prompt, WORK_ANSWERED, work);
                            running++;
                        }
                    } else if (w && w->kind == WORK_QUESTION && !Alive(w->pid)) {
                        // its worker has ended without a result: it asked something
                        ForgetWorker(id);
                        if (Queue(true, "set", id, "question", NULL) == 0) printf("%s question %s\n", T(t), id);
                    } else if (strcmp(decision, "approved") == 0) {
                        code = true;
                        if (w) running++;
                        else if (waiting++ == 0) approved = i;
                    } else if (strstr(prompt, "[needs-code]") && strcmp(decision, "none") == 0 && w && !Alive(w->pid)) {
                        // its worker has ended without a result: it replied NEEDS-CODE
                        ForgetWorker(id);
                        if (Queue(true, "set", id, "approval", NULL) == 0) printf("%s approval %s (needs a code change)\n", T(t), id);
                    } else {
                        running++;
                    }
                    free(decision);
                    free(chat);
                    free(answer);
                }
            }
            free(state);
            free(pkg);
        }

        // The approved code request goes on once every other open bundle only waits for the same
        if (approved < count && open == waiting) {
            char *pkg = Field(rows[approved].rest, "package");
            printf("%s resume %s [code]\n", T(t), rows[approved].id);
            StartTurn(rows[approved].id, pkg, approved < promptCount ? prompts[approved] : "", WORK_APPROVED, work);
            running++;
            free(pkg);
        }

        // The queued ones, oldest first
        for (size_t i = 0; i < count; i++) {
            char *state = Field(rows[i].rest, "state");
            char *pkg = Field(rows[i].rest, "package");
            const char *id = rows[i].id;
            const char *prompt = i < promptCount ? prompts[i] : "";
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
                } else if (Has(&busy, pkg)) {
                    // same package is claimed (or an older one waits): the next one
                } else if (running >= MAX_RUNNING) {
                    stop = true;
                } else if (Queue(true, "claim", id, isCode ? "code" : NULL, NULL) == 0) {
                    printf("%s start %s %s%s\n", T(t), id, pkg, isCode ? " [code]" : "");
                    StartTurn(id, pkg, prompt, strstr(prompt, "[needs-code]") ? WORK_ASK : strstr(prompt, "[question]") ? WORK_QUESTION : WORK_EDIT, work);
                    running++;
                    open++;
                    nob_da_append(&busy, strdup(pkg));
                    if (isCode) code = true;
                }
            }
            free(state);
            free(pkg);
            if (stop) break;
        }

        // this pass's lists go
        for (size_t i = 0; i < busy.count; i++) free(busy.items[i]);
        nob_da_free(busy);
        for (size_t i = 0; i < count; i++) {
            free(rows[i].id);
            free(rows[i].rest);
        }
        free(rows);
        for (size_t i = 0; i < promptCount; i++) free(prompts[i]);
        free(prompts);
        nob_temp_reset();

        // Wait for the next event, or a second (workers finish without an event)
        Queue(true, "wait", "--timeout", "1", NULL);
    }
}
