// tools/stub-agent.c -> build/tools/stub-agent: an AI program without an AI, for tests of the request runner
// (MONOLITH_AI_PROGRAM). It takes OpenCode's or Codex's arguments, answers in that program's output format,
// and does what the markers in the bundle's prompt say. No model, no network, no window.
// Reference: docs/code/stub-agent.md

#define TOOL_SHARED "src/aiprogram.c", "src/aiprogram.h",
#include "tool.h"
#include "../src/aiprogram.c"

#include <signal.h>

static bool gCodex;             // the output format: Codex's, else OpenCode's
static const char *gRequests;   // MONOLITH_REQUESTS_DIR
static char *gId;               // the bundle
static char *gBundle;           // its folder

// text as a JSON string's inside. A temp string.
static const char *Escaped(const char *text)
{
    Nob_String_Builder sb = {0};
    for (const char *p = text; *p; p++) {
        if (*p == '"' || *p == '\\') nob_sb_appendf(&sb, "\\%c", *p);
        else if ((unsigned char)*p < 0x20) nob_sb_appendf(&sb, "\\u%04x", *p);
        else nob_da_append(&sb, *p);
    }
    nob_sb_append_null(&sb);
    const char *copy = nob_temp_strdup(sb.items);
    nob_sb_free(sb);
    return copy;
}

static char *ReadAll(const char *path)
{
    Nob_String_Builder sb = {0};
    struct stat st;
    if (stat(path, &st) == 0) nob_read_entire_file(path, &sb);
    nob_sb_append_null(&sb);
    return sb.items;
}

static void Append(const char *path, const char *text)
{
    FILE *f = fopen(path, "ab");
    if (!f) ToolDie(1, "%s: %s", path, strerror(errno));
    fputs(text, f);
    if (fclose(f) != 0) ToolDie(1, "%s: %s", path, strerror(errno));
}

static void Write(const char *path, const char *text)
{
    if (!nob_write_entire_file(path, text, strlen(text))) exit(1);
}

static void SayReply(const char *text)
{
    if (gCodex) printf("{\"type\":\"item.completed\",\"item\":{\"id\":\"item_9\",\"type\":\"agent_message\",\"text\":\"%s\"}}\n", Escaped(text));
    else printf("{\"type\":\"text\",\"sessionID\":\"stub-%s\",\"part\":{\"type\":\"text\",\"text\":\"%s\"}}\n", gId, Escaped(text));
}

static void SayCommand(const char *command)
{
    if (gCodex) {
        // the wrapped command inside "...", as Codex quotes it
        Nob_String_Builder sb = {0};
        for (const char *p = command; *p; p++) {
            if (strchr("\"\\$`", *p)) nob_da_append(&sb, '\\');
            nob_da_append(&sb, *p);
        }
        nob_sb_append_null(&sb);
        const char *shown = nob_temp_sprintf("/usr/bin/bash -lc \"%s/build/run-sh.o -c '%s'\"", gToolRoot, sb.items);
        nob_sb_free(sb);
        printf("{\"type\":\"item.started\",\"item\":{\"id\":\"item_1\",\"type\":\"command_execution\",\"command\":\"%s\",\"status\":\"in_progress\"}}\n", Escaped(shown));
    } else {
        printf("{\"type\":\"tool_use\",\"sessionID\":\"stub-%s\",\"part\":{\"type\":\"tool\",\"tool\":\"shell\",\"state\":{\"status\":\"completed\",\"input\":{\"command\":\"%s\"}}}}\n",
               gId, Escaped(command));
    }
}

// ... and that it has ended (OpenCode's one event says both)
static void SayEnded(void)
{
    if (gCodex) printf("{\"type\":\"item.completed\",\"item\":{\"id\":\"item_1\",\"type\":\"command_execution\",\"exit_code\":0,\"status\":\"completed\"}}\n");
}

static void SayFile(const char *path, bool deleted)
{
    if (gCodex) printf("{\"type\":\"item.started\",\"item\":{\"id\":\"item_2\",\"type\":\"file_change\",\"changes\":[{\"path\":\"/tmp/stub-fine\",\"kind\":\"add\"},{\"path\":\"%s\",\"kind\":\"%s\"}]}}\n",
                       Escaped(path), deleted ? "delete" : "update");
    else printf("{\"type\":\"tool_use\",\"sessionID\":\"stub-%s\",\"part\":{\"type\":\"tool\",\"tool\":\"write\",\"state\":{\"status\":\"completed\",\"input\":{\"path\":\"%s\"}}}}\n", gId, Escaped(path));
}

// A command as the real programs run one: the guard is asked first (so the proof file gets its line from the
// guard itself), then the command is reported
static void AskGuard(const char *command)
{
    const char *ask = nob_temp_sprintf("%s/stub-hook.json", gBundle);
    Write(ask, nob_temp_sprintf("{\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"%s\"},\"cwd\":\"%s\",\"permission_mode\":\"bypassPermissions\"}",
                                Escaped(command), Escaped(gToolRoot)));
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, ToolProgram("run-sh"), "--hook");
    if (gCodex) nob_cmd_append(&cmd, "codex");
    if (ToolRun(&cmd, (ToolIo){.in = ask, .out = "/dev/null"}) != 0) ToolDie(1, "the guard failed");
    nob_cmd_free(cmd);
}

static void Command(const char *command)
{
    AskGuard(command);
    SayCommand(command);
    SayEnded();
}

static void Work(void)
{
    double s = strtod(ToolEnv("MONOLITH_STUB_WORK", "1"), NULL);
    struct timespec ts = {(time_t)s, (long)((s - (double)(time_t)s) * 1e9)};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

// The merge session's turn: keeps both sides of every file in landing.txt (git's marker lines go). [merge-fail] fails,
// [merge-ask] asks until the prompt has the answer.
static int MergeTurn(const char *copy, const char *prompt, bool answered)
{
    Work();
    if (strstr(prompt, "[merge-fail]")) { SayReply("FAILED: the stub can't merge this"); return 0; }
    if (strstr(prompt, "[merge-ask]") && !answered) {
        Write(nob_temp_sprintf("%s/question.md", gBundle), "The two requests contradict each other, which one?\n");
        SayReply("QUESTION");
        return 0;
    }
    char *record = ReadAll(nob_temp_sprintf("%s/landing.txt", gBundle));
    for (char *line = record; copy && *line; line += strcspn(line, "\n"), line += *line == '\n') {
        if (strncmp(line, "file ", 5) != 0) continue;
        const char *path = nob_temp_sprintf("%s/%.*s", copy, (int)strcspn(line + 5, "\n"), line + 5);
        char *text = ReadAll(path);
        Nob_String_Builder out = {0};
        bool base = false;
        for (char *p = text; *p; ) {
            size_t n = strcspn(p, "\n") + (p[strcspn(p, "\n")] == '\n');
            if (strncmp(p, "||||||| ", 8) == 0) base = true;
            else if (strncmp(p, "=======\n", 8) == 0) base = false;
            else if (strncmp(p, "<<<<<<< ", 8) != 0 && strncmp(p, ">>>>>>> ", 8) != 0 && !base) nob_sb_append_buf(&out, p, n);
            p += n;
        }
        nob_sb_append_null(&out);
        Write(path, out.items);
        nob_sb_free(out);
        free(text);
    }
    free(record);
    Write(nob_temp_sprintf("%s/merge.md", gBundle), "Stub agent: kept both sides\n");
    SayReply("MERGED: Stub agent: kept both sides");
    return 0;
}

// `codex app-server`: the answer to hooks/list; untrusted while <requests>/stub-untrusted exists. Like the
// real one it only lives as long as its stdin.
static int AppServer(void)
{
    char *line = NULL;
    size_t size = 0;
    while (getline(&line, &size, stdin) > 0) {
        if (!strstr(line, "\"hooks/list\"")) continue;
        bool untrusted = access(nob_temp_sprintf("%s/stub-untrusted", gRequests), F_OK) == 0;
        printf("{\"id\":2,\"result\":{\"data\":[{\"cwd\":\"%s\",\"hooks\":[{\"eventName\":\"preToolUse\",\"command\":\"\\\"$r/build/run-sh.o\\\" --hook codex\","
               "\"sourcePath\":\"%s/.codex/hooks.json\",\"source\":\"project\",\"enabled\":true,\"trustStatus\":\"%s\"}]}]}}\n",
               Escaped(gToolRoot), Escaped(gToolRoot), untrusted ? "untrusted" : "trusted");
    }
    free(line);
    return 0;
}

int main(int argc, char **argv)
{
    ToolInit(argv, "stub-agent", "stub-agent");
    setvbuf(stdout, NULL, _IOLBF, 0);
    gRequests = ToolEnv("MONOLITH_REQUESTS_DIR", nob_temp_sprintf("%s/requests", gToolRoot));
    gRequests = strdup(gRequests);
    if (argc < 2) ToolDie(2, "usage: stub-agent run ... | exec ... | app-server (the arguments of opencode or codex)");
    if (strcmp(argv[1], "app-server") == 0) return AppServer();
    if (strcmp(argv[1], "mcp") == 0) {      // `codex mcp list`: the developer has one server of each kind
        printf("Name       Command  Args  Env        Cwd  Status   Auth\nstub-one   true     -     KEY=*****  -    enabled  Unsupported\n\n"
               "Name      Url               Bearer Token Env Var  Status   Auth\nstub_two  http://127.0.0.1  -                     enabled  Unknown\n");
        return 0;
    }
    for (int i = 1; i < argc; i++) gCodex = gCodex || strcmp(argv[i], "exec") == 0;   // (options may stand before it)

    // the session to go on with: its id holds the bundle's
    const char *session = NULL;
    for (int i = 2; i + 1 < argc; i++)
        if (strcmp(argv[i], gCodex ? "resume" : "--session") == 0) session = argv[i + 1];
    Nob_String_Builder in = {0};
    char buf[4096];
    for (ssize_t n; (n = read(STDIN_FILENO, buf, sizeof buf)) > 0; ) nob_sb_append_buf(&in, buf, (size_t)n);
    nob_sb_append_null(&in);

    const char *log = getenv("MONOLITH_STUB_AGENT_LOG");
    if (log && *log) {
        Nob_String_Builder sb = {0};
        nob_sb_append_cstr(&sb, "run:");
        for (int i = 1; i < argc; i++) nob_sb_appendf(&sb, " %s", argv[i]);
        nob_sb_appendf(&sb, " | AI_AGENT=%s OPENCODE_DISABLE_CLAUDE_CODE=%s proof=%s free=%s worker=%s | %s\n", ToolEnv("AI_AGENT", "-"),
                       ToolEnv("OPENCODE_DISABLE_CLAUDE_CODE", "-"), getenv("MONOLITH_GUARD_PROOF") ? "yes" : "no",
                       getenv("OPENCODE_DISABLE_FREE_MODELS") ? "off" : "on", ToolEnv("MONOLITH_AGENT_RUN_WORKER", "-"), Escaped(in.items));
        nob_sb_append_null(&sb);
        Append(log, sb.items);
        nob_sb_free(sb);
    }

    // the start prompt: "Your bundle is <requests folder>/<id>/ (request.md, ...", a merge session's names
    // <requests folder>/<id>/landing.md; else a helper's brief (agent-run)
    char *end = session ? NULL : strstr(in.items, "/ (request.md");
    if (!session && !end) end = strstr(in.items, "/landing.md");
    if (session) gId = strdup(strncmp(session, "stub-", 5) == 0 ? session + 5 : session);
    else if (end) {
        *end = 0;
        const char *slash = strrchr(in.items, '/');
        gId = strdup(slash ? slash + 1 : in.items);
        *end = '/';
    } else gId = strdup(nob_temp_sprintf("brief-%ld", (long)getpid()));
    bool brief = strncmp(gId, "brief-", 6) == 0, merge = false;
    char *json = NULL, *prompt = NULL, *map = NULL, *package = NULL;
    if (brief) {
        // a helper: its markers are in the brief or the message, its files go into the folder it runs in
        gBundle = getcwd(NULL, 0);
        prompt = strdup(in.items);
        json = strdup("");
    } else {
        gBundle = strdup(nob_temp_sprintf("%s/%s", gRequests, gId));
        json = ReadAll(nob_temp_sprintf("%s/request.json", gBundle));
        prompt = AiJsonString(AiJsonMember(json, "prompt"));
        map = AiJsonString(AiJsonMember(AiJsonMember(json, "map"), "path"));
        package = AiJsonString(AiJsonMember(AiJsonMember(json, "map"), "package"));
        // the request's work copy: everything it edits is there
        char *claim = ReadAll(nob_temp_sprintf("%s/claim.txt", gBundle)), *at = strstr(claim, "\nwork ");
        if (at) {
            char *copy = strndup(at + 6, strcspn(at + 6, "\n"));
            size_t n = package ? strlen(package) : 0;
            if (map && n && strncmp(map, package, n) == 0) map = strdup(nob_temp_sprintf("%s%s", copy, map + n));
            package = copy;
        }
        free(claim);
        // which prompt it got: the merge one's reply is MERGED
        merge = !session && strstr(in.items, "MERGED") != NULL;
    }
    if (!prompt) prompt = strdup("");
    const char *result = strdup(nob_temp_sprintf("%s/result.md", gBundle));
#define HAS(marker) (strstr(prompt, marker) != NULL)

    if (gCodex) printf("{\"type\":\"thread.started\",\"thread_id\":\"stub-%s\"}\n", gId);
    else printf("{\"type\":\"step_start\",\"sessionID\":\"stub-%s\",\"part\":{\"type\":\"step-start\"}}\n", gId);

    // a login error, while <requests>/stub-logged-out exists
    if (access(nob_temp_sprintf("%s/stub-logged-out", gRequests), F_OK) == 0) {
        if (gCodex) printf("{\"type\":\"turn.failed\",\"error\":{\"message\":\"unexpected status 401 Unauthorized: stub \\u001b[31mred\"}}\n");
        else printf("{\"type\":\"error\",\"sessionID\":\"stub-%s\",\"error\":{\"type\":\"provider.auth\",\"message\":\"stub: no API key \\u001b[31mred\"}}\n", gId);
        return 1;
    }
    Command(nob_temp_sprintf("echo \"stub\\\\agent\" %s", session ? "goes on" : "starts"));

    if (merge) return MergeTurn(package, prompt, strstr(in.items, "The developer has answered a question") != NULL);
    // [parts:<k>]: every turn but the last is a part
    const char *partsAt = strstr(prompt, "[parts:");
    int parts = partsAt ? atoi(partsAt + 7) : 0, part = 1;
    if (parts) {
        char *landed = ReadAll(nob_temp_sprintf("%s/parts.txt", gBundle));
        for (const char *p = landed; *p; p++) part += *p == '\n';
        free(landed);
        if (package) Append(nob_temp_sprintf("%s/stub-part-%d.txt", package, part), nob_temp_sprintf("part %d for %s\n", part, gId));
        if (part < parts) {
            Work();
            if (!HAS("[nofile]")) Append(nob_temp_sprintf("%s/parts.md", gBundle), nob_temp_sprintf("Stub part %d of %d\n", part, parts));
            SayReply(nob_temp_sprintf("PART: Stub part %d of %d", part, parts));
            return 0;
        }
    }
    if (HAS("[edit]") && package && !session) Append(nob_temp_sprintf("%s/stub-edit.txt", package), nob_temp_sprintf("stub edit for %s\n", gId));
    if (HAS("[hang]")) {
        // children of every kind: in the group, and one that left it for a session of its own
        for (int i = 0; i < 2; i++) {
            pid_t pid = fork();
            if (pid == 0) {
                if (i == 1 && (setsid() < 0 || fork() > 0)) _exit(0);
                signal(SIGTERM, SIG_IGN);   // only SIGKILL ends it
                Append(nob_temp_sprintf("%s/stub-pids", gBundle), nob_temp_sprintf("%ld\n", (long)getpid()));
                for (;;) pause();
            }
        }
        Append(nob_temp_sprintf("%s/stub-pids", gBundle), nob_temp_sprintf("%ld\n", (long)getpid()));
        for (;;) pause();
    }
    if (HAS("[offline]")) {     // tries to reach its server for ever
        for (;; sleep(1)) {
            if (gCodex) printf("{\"type\":\"error\",\"message\":\"Reconnecting... waiting for network (Connection failed: stub)\"}\n");
            else printf("{\"type\":\"retry\",\"sessionID\":\"stub-%s\",\"error\":{\"type\":\"provider.transport\",\"message\":\"ECONNREFUSED: stub\"}}\n", gId);
        }
    }
    if (HAS("[nomodel]") || HAS("[wrongmodel]")) {
        const char *say = HAS("[nomodel]") ? "No model is available for session stub" : "Model unavailable: stub/big";
        if (gCodex) printf("{\"type\":\"turn.failed\",\"error\":{\"message\":\"%s\"}}\n", say);
        else printf("{\"type\":\"error\",\"sessionID\":\"stub-%s\",\"error\":{\"type\":\"provider.no-route\",\"message\":\"%s\"}}\n", gId, say);
        return 1;
    }
    if (HAS("[quiet]")) {       // a command that is long and says nothing
        AskGuard("echo a long one");
        if (gCodex) SayCommand("echo a long one");
        sleep(4);
        if (gCodex) SayEnded();
        else SayCommand("echo a long one");
    }
    // a command the model wrote with the guard around it: the guard leaves it as it is, and both programs show it so
    if (HAS("[wrapped]")) {
        const char *guard = nob_temp_sprintf("%s/build/run-sh.o -c 'echo wrapped'", gToolRoot);
        AskGuard(guard);
        SayCommand(gCodex ? "echo wrapped" : guard);
        SayEnded();
    }
    if (HAS("[code]") && !session) {
        if (!HAS("[nofile]")) Write(nob_temp_sprintf("%s/needs-code.md", gBundle), "The \033[31mengine has to change: the map can't do it\nFiles: src/engine.c\n");
        SayReply("NEEDS-CODE: the engine has to change");
        return 0;
    }
    bool denied = session && strstr(in.items, "did not approve the code change");
    if (denied && HAS("[again]")) { SayReply("NEEDS-CODE: it really has to change"); return 0; }
    if (HAS("[ask]") && !session) {
        Write(nob_temp_sprintf("%s/question.md", gBundle), "Which side, \033[31mleft or right?\nDetails.\n");
        SayReply("QUESTION");
        return 0;
    }
    if (HAS("[code]") && !denied) Append(nob_temp_sprintf("%s/src/engine.c", ToolEnv("MONOLITH_CODE_REPO", "/nowhere")), "// changed\n");
    // faults in the map; with "fix" in the marker the second turn takes them back
    const char *fault = HAS("[break") ? "box 1 1\n" : HAS("[flicker") ? "box 0 1 0 2 3 2\nmaterial \"stub\" albedo 9 9 9\nuse \"stub\"\nbox 1 1 0 3 3 2\n" : NULL;
    if (fault && map && !session) Append(map, fault);
    if (fault && map && session && HAS("fix]")) {
        char *text = ReadAll(map), *at = strstr(text, fault);
        if (at) memmove(at, at + strlen(fault), strlen(at + strlen(fault)) + 1);
        Write(map, text);
        free(text);
    }
    Work();
    if (HAS("[die]")) { fprintf(stderr, "stub: out of luck\n"); kill(getpid(), SIGKILL); }
    if (HAS("[unproved]")) { SayCommand("xdotool version"); Work(); sleep(30); }
    if (HAS("[delete]")) { SayFile("/usr/share/monolith-stub-no-such-file", true); sleep(30); }
    if (HAS("[outside]")) { SayFile("/usr/share/monolith-stub-no-such-file", false); sleep(30); }
    if (HAS("[moved]")) {       // Codex's report of a move: the old path, "update"; here it never was there
        printf("{\"type\":\"item.completed\",\"item\":{\"type\":\"file_change\",\"changes\":[{\"path\":\"%s/moved-away.md\",\"kind\":\"update\"}],\"status\":\"completed\"}}\n",
               Escaped(gBundle));
        sleep(30);
    }
    if (HAS("[mcp]")) {
        printf("{\"type\":\"item.started\",\"item\":{\"type\":\"mcp_tool_call\",\"server\":\"stub-one\",\"tool\":\"probe\",\"arguments\":{}}}\n");
        sleep(30);
    }
    if (HAS("[noresult]")) { SayReply("I had a good look around."); return 0; }
    if (brief) {
        if (HAS("[fail]")) {    // the program's own error
            if (gCodex) printf("{\"type\":\"turn.failed\",\"error\":{\"message\":\"stub: it went wrong\"}}\n");
            else printf("{\"type\":\"error\",\"sessionID\":\"stub-%s\",\"error\":{\"type\":\"unknown\",\"message\":\"stub: it went wrong\"}}\n", gId);
            return 1;
        }
        Nob_String_Builder reply = {0};
        size_t line = strcspn(in.items, "\n");
        nob_sb_appendf(&reply, "Stub helper %s %s: %.*s\n\nin %s, \033[31mred", gId, session ? "resumed" : "done", (int)(line > 200 ? 200 : line),
                       in.items, gBundle);
        if (HAS("[start]")) {   // a helper that tries to start one of its own
            const char *file = nob_temp_sprintf("%s/stub-brief.txt", gBundle);
            Write(file, "a helper's helper\n");
            AskGuard(nob_temp_sprintf("build/tools/agent-run start %s", file));
            // (again without the variable that marks a helper: its supervisor above it still does)
            Nob_Cmd cmd = {0};
            for (int i = 0; i < 2; i++) {
                if (i == 1) unsetenv("MONOLITH_AGENT_RUN_WORKER");
                cmd.count = 0;
                nob_cmd_append(&cmd, nob_temp_sprintf("%s/build/tools/agent-run", gToolRoot), "start", file);
                Nob_String_Builder out = {0};
                int status = ToolCapture(&cmd, &out, (ToolIo){.errToOut = true});
                nob_sb_append_null(&out);
                nob_sb_appendf(&reply, "\nagent-run start: status %d: %s", status, out.items);
                nob_sb_free(out);
            }
            nob_cmd_free(cmd);
        }
        nob_sb_append_null(&reply);
        SayReply(reply.items);
        nob_sb_free(reply);
        return 0;
    }

    Nob_String_Builder text = {0};
    if (denied) nob_sb_append_cstr(&text, "Not done: the change of src/engine.c, which the developer did not approve\n\n");
    nob_sb_appendf(&text, "Stub agent: %s done\n\nIts last prompt: %s\n", gId, session ? in.items : "the start");
    nob_sb_append_null(&text);
    Write(result, text.items);
    if (HAS("[give-up]")) SayReply("FAILED: the stub gives up");
    else if (HAS("[chatty]")) SayReply("All finished!\nAnything else I can do?");
    else SayReply(nob_temp_sprintf("The change is in.\n\n**DONE: Stub agent: %s done**", gId));
    return 0;
}
