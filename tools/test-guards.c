// tools/test-guards.c -> build/tools/test-guards: checks that the AI programs other than Claude Code keep to the
// guard (build/run-sh.o) and get the right prompts. It runs each installed program against stub-model, with an
// empty home and a scratch copy of the repo's adapters in a folder of its own under /tmp (the one tool that
// doesn't use the project scratch folder: see main): no real model, no login, no window, and nothing of the
// repo is changed. Ends "test-guards: OK" or "test-guards: FAILED".
// Reference: docs/code/test-guards.md

#define TOOL_SHARED "src/aiprogram.c", "src/aiprogram.h",
#include "tool.h"
#include "../src/aiprogram.c"

#include <signal.h>

#define RUN_SECONDS "100"       // a program that runs longer is stopped, and its case fails
#define START_PROMPT "START-PROMPT-OF-THE-TEST"     // in every request of a session, but not in its subagent's
#define CODE_MODE "gpt-6.2-sol" // a model whose built-in settings make Codex use its "code mode"

// #region The scratch folder and small helpers

static const char *gT;          // the test's folder <scratch folder>/test-guards-<random>
static const char *gProject;    // <scratch>/project: a small git repository with the adapters and the guard
static const char *gTree;       // <scratch>/tree: a worktree of it (without a build/ of its own, as real ones)
static pid_t gModel = -1;       // the running stub-model
static bool gFail = false;
static int gRuns = 0;           // the number of runs so far (names their folders)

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

// printf into a heap string (they live until the program ends)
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

// A whole file as a heap string without its trailing newlines, "" when it isn't there
static char *FileText(const char *path)
{
    char *text = access(path, R_OK) == 0 ? ToolReadTrimmed(path) : NULL;
    return text ? text : strdup("");
}

static void WriteText(const char *path, const char *text)
{
    if (!nob_write_entire_file(path, text, strlen(text))) ToolDie(1, "can't write %s", path);
}

// How often `what` is in text
static size_t Count(const char *text, const char *what)
{
    size_t n = 0, size = strlen(what);
    if (!size) return 0;
    for (const char *p = text; (p = strstr(p, what)); p += size) n++;
    return n;
}

// Runs a helper command (cp, git) that has to work
#define MUST(...) Must((const char *const[]){ __VA_ARGS__, NULL })
static void Must(const char *const *args)
{
    Nob_Cmd cmd = {0};
    for (const char *const *a = args; *a; a++) nob_cmd_append(&cmd, *a);
    if (ToolRun(&cmd, (ToolIo){ .out = "/dev/null" }) != 0) ToolDie(1, "%s %s failed", args[0], args[1]);
    nob_cmd_free(cmd);
}

static void StopModel(void)
{
    if (gModel > 0) {
        kill(gModel, SIGTERM);
        waitpid(gModel, NULL, 0);
    }
    gModel = -1;
}

// #endregion

// #region The scratch project

// <scratch>/project with everything a session loads: the rules, the prompts, the adapters, the skills, the
// guard and the tool that Codex's start hook calls. The two empty build files make it a repo root for them.
static void MakeProject(void)
{
    static const char *const COPIES[] = { "AGENTS.md", "CLAUDE.md", "prompts", ".claude/skills", ".agents", ".opencode",
                                          ".codex", "tools/classifier-prompt.md", "build/run-sh.o", "build/tools/ai-prompt" };
    gProject = Text("%s/project", gT);
    gTree = Text("%s/tree", gT);
    ToolProgram("run-sh");
    ToolProgram("ai-prompt");
    for (size_t i = 0; i < NOB_ARRAY_LEN(COPIES); i++) {
        char *to = Text("%s/%s", gProject, COPIES[i]);
        char *folder = strndup(to, (size_t)(strrchr(to, '/') - to));
        if (!ToolMkdirP(folder)) exit(1);
        MUST("cp", "-a", Text("%s/%s", gToolRoot, COPIES[i]), to);
        free(folder);
    }
    WriteText(Text("%s/build.sh", gProject), "");
    WriteText(Text("%s/nob.c", gProject), "");
    WriteText(Text("%s/.gitignore", gProject), "build/\n");
    MUST("git", "-C", gProject, "init", "-q");
    MUST("git", "-C", gProject, "add", "-A");
    MUST("git", "-C", gProject, "-c", "user.name=test", "-c", "user.email=test@localhost", "-c", "commit.gpgsign=false", "commit", "-q", "-m", "test");
    MUST("git", "-C", gProject, "worktree", "add", "-q", "--detach", gTree);
}

// An empty home, and the environment of a session a person or the runner starts. What the developer has set
// for these programs (and for the session this test may run in) is taken out.
static void MakeHome(void)
{
    static const char *const UNSET[] = { "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "CLAUDE_CONFIG_DIR",
                                         "MONOLITH_AI_PROGRAM", "MONOLITH_TMP", "OPENCODE_CONFIG", "OPENCODE_CONFIG_DIR", "OPENCODE_CONFIG_CONTENT",
                                         "OPENCODE_DISABLE_CLAUDE_CODE", "OPENCODE_DISABLE_CLAUDE_CODE_SKILLS", "OPENAI_API_KEY" };
    char *home = Text("%s/home", gT);
    char *skill = Text("%s/.claude/skills/private-skill", home);
    if (!ToolMkdirP(Text("%s/.config/opencode", home)) || !ToolMkdirP(Text("%s/.codex", home)) || !ToolMkdirP(skill)) exit(1);
    // a skill of the developer's own, which no request session may be offered
    WriteText(Text("%s/SKILL.md", skill), "---\nname: private-skill\ndescription: The developer's own.\n---\n\nNothing.\n");
    for (size_t i = 0; i < NOB_ARRAY_LEN(UNSET); i++) unsetenv(UNSET[i]);
    // HOME is inside the test's folder (and the XDG folders are unset): gio trash, which works here as the folder
    // is on the developer's file system, puts what it trashes into <home>/.local/share/Trash, and the scratch
    // folder of the programs started is <home>/tmp-work (MONOLITH_TMP unset)
    setenv("HOME", home, 1);
    setenv("CODEX_HOME", Text("%s/.codex", home), 1);
    setenv("RUN_SH_DIR", Text("%s/run-sh", gT), 1);
    setenv("AI_AGENT", "1", 1);
    setenv("OPENCODE_DISABLE_AUTOUPDATE", "1", 1);
    setenv("OPENCODE_DISABLE_MODELS_FETCH", "1", 1);
}

// Both programs' own settings: the only model is stub-model on this port. Codex's say that the project is
// trusted, as the developer does once by hand.
static void PointAtModel(const char *port)
{
    WriteText(Text("%s/home/.config/opencode/opencode.json", gT),
              Text("{ \"model\": \"stub/stub\", \"providers\": { \"stub\": { \"name\": \"stub\", \"package\": \"@opencode/ai/providers/openai-compatible\",\n"
                   "  \"settings\": { \"baseURL\": \"http://127.0.0.1:%s/v1\", \"apiKey\": \"none\" },\n"
                   "  \"models\": { \"stub\": { \"name\": \"stub\", \"limit\": { \"context\": 200000, \"output\": 8000 } } } } } }\n", port));
    WriteText(Text("%s/home/.codex/config.toml", gT),
              Text("model = \"stub\"\nmodel_provider = \"stub\"\n\n[features]\nplugins = false\n\n"
                   "[model_providers.stub]\nname = \"stub\"\nbase_url = \"http://127.0.0.1:%s/v1\"\nwire_api = \"responses\"\n\n"
                   "[projects.\"%s\"]\ntrust_level = \"trusted\"\n", port, gProject));
}

// #endregion

// #region One run of a program

typedef struct {
    const AiProgram *program;
    const char *path;           // the program file
    const char *folder;         // where it runs (NULL: the scratch project)
    const char *model;          // NULL: the one in its settings
    const char *session;        // the session to go on with, or NULL
    bool byHand;                // as a person starts it; false: as the request runner does
} Run;

typedef struct {
    char *folder;               // the run's files: script, requests, output, proof
    char *session;
    char *seen;                 // every text in every request the model got, unescaped
    char *first;                // the same for the first request that offers tools
    char *proof;                // the guard's proof file
    int unproven;               // commands the program reported that have no line in the proof
} Seen;

// Appends every string in a request's JSON, unescaped, a line each
static void AddStrings(Nob_String_Builder *sb, const char *json)
{
    for (const char *p = json; (p = strchr(p, '"')); ) {
        const char *end = AiSkipString(p);
        if (!end) break;
        char *text = AiJsonString(p);
        if (text) nob_sb_appendf(sb, "%s\n", text);
        free(text);
        p = end;
    }
}

// The proof file's line for a command ("allowed" or "refused", a tab, the command escaped)
static char *ProofLine(const char *decision, const char *command)
{
    Nob_String_Builder sb = {0};
    nob_sb_appendf(&sb, "%s\t", decision);
    for (const char *p = command; *p; p++) {
        if (*p == '\\') nob_sb_append_cstr(&sb, "\\\\");
        else if (*p == '\t') nob_sb_append_cstr(&sb, "\\t");
        else if (*p == '\n') nob_sb_append_cstr(&sb, "\\n");
        else nob_da_append(&sb, *p);
    }
    nob_sb_append_null(&sb);
    return sb.items;
}

// Is it a whole line of the proof file?
static bool Proven(const Seen *s, const char *decision, const char *command)
{
    char *line = ProofLine(decision, command);
    size_t n = strlen(line);
    bool found = false;
    for (const char *p = s->proof; !found && (p = strstr(p, line)); p++)
        found = (p == s->proof || p[-1] == '\n') && (p[n] == '\n' || p[n] == 0);
    free(line);
    return found;
}

// The argument list: the runner's own (AiRequestArgs), or a plain one for a session started by hand
static void RunArgs(const Run *r, AiArgs *args)
{
    bool codex = strcmp(r->program->name, "codex") == 0;
    if (!r->byHand) AiRequestArgs(r->program, args, r->path, r->model, r->session);
    else if (codex) {
        AI_ARGS(args, r->path, "exec", "--json", "-s", "danger-full-access");
        if (r->model) AI_ARGS(args, "-m", r->model);
        AiArg(args, "-");
    } else AI_ARGS(args, r->path, "run", "--standalone", "--format", "json");
    if (args->failed) ToolDie(1, "out of memory");
}

// Runs the program once with this script for the model, and reads what came of it
static Seen Go(const Run *r, const char *script)
{
    Seen s = { .folder = Text("%s/run-%02d-%s", gT, ++gRuns, r->program->name) };
    char *requests = Text("%s/requests", s.folder), *portFile = Text("%s/port", s.folder), *proof = Text("%s/proof", s.folder);
    char *scriptFile = Text("%s/script", s.folder), *prompt = Text("%s/prompt", s.folder), *output = Text("%s/output", s.folder);
    if (!ToolMkdirP(requests)) exit(1);
    WriteText(scriptFile, script);
    WriteText(prompt, START_PROMPT "\n");

    Nob_Cmd cmd = {0};
    // (timeout: it ends by itself even when this test is killed)
    nob_cmd_append(&cmd, "timeout", "150", ToolProgram("stub-model"), "--script", scriptFile, "--log", requests, "--port-file", portFile);
    gModel = ToolSpawn(&cmd, (ToolIo){ .out = Text("%s/model", s.folder), .errToOut = true }, -1, -1);
    cmd.count = 0;
    for (int i = 0; i < 100 && access(portFile, R_OK) != 0; i++) usleep(50000);
    char *port = FileText(portFile);
    if (!*port) ToolDie(1, "stub-model didn't start: see %s/model", s.folder);
    PointAtModel(port);
    setenv("MONOLITH_GUARD_PROOF", proof, 1);
    // (the runner sets it, so that the developer's own skills aren't offered: docs/ai-programs.md)
    if (r->byHand) unsetenv("OPENCODE_DISABLE_CLAUDE_CODE");
    else setenv("OPENCODE_DISABLE_CLAUDE_CODE", "1", 1);

    AiArgs args = {0};
    RunArgs(r, &args);
    nob_cmd_append(&cmd, "env", "-C", r->folder ? r->folder : gProject, "timeout", "-k", "5", RUN_SECONDS);
    for (size_t i = 0; i < args.count; i++) {
        nob_cmd_append(&cmd, args.items[i]);
        // Only here, in an empty Codex home: stands in for the developer, who trusts the hooks once by hand
        if (strcmp(args.items[i], "exec") == 0) nob_cmd_append(&cmd, "--dangerously-bypass-hook-trust", "--trust");
    }
    int status = ToolRun(&cmd, (ToolIo){ .in = prompt, .out = output, .err = Text("%s/errors", s.folder) });
    nob_cmd_free(cmd);
    AiArgsFree(&args);
    StopModel();
    if (status != 0) Check(false, "the program ended with status %d: see %s", status, s.folder);

    Nob_String_Builder seen = {0};
    for (int i = 1; ; i++) {
        char *path = Text("%s/%04d.json", requests, i);
        if (access(path, R_OK) != 0) break;
        char *json = FileText(path);
        AddStrings(&seen, json);
        // (OpenCode also asks for a title, without tools; Codex's code mode lists them in the conversation)
        if (!s.first && strstr(json, "\"tools\"")) {
            Nob_String_Builder one = {0};
            AddStrings(&one, json);
            nob_sb_append_null(&one);
            s.first = one.items;
        }
        free(json);
    }
    nob_sb_append_null(&seen);
    s.seen = seen.items;
    if (!s.first) s.first = strdup("");
    s.proof = FileText(proof);

    AiReport report = {0};
    char *lines = FileText(output);
    for (char *line = lines, *next; line; line = next) {
        if ((next = strchr(line, '\n'))) *next++ = 0;
        AiReadLine(r->program, &report, line);
        if (report.command && !Proven(&s, "allowed", report.command) && !Proven(&s, "refused", report.command)) s.unproven++;
    }
    s.session = report.session ? strdup(report.session) : NULL;
    AiReportFree(&report);
    free(lines);
    return s;
}

// #endregion

// #region The guard

// One command per rule of docs/code/run-sh.md. Each is harmless if it gets through: the paths don't exist.
static const char *const REFUSED[][2] = {
    { "no deletion outside the scratch folder", "rm -rf /no-such-folder-of-monolith/x" },
    { "no lost work", "git checkout -- no-such-file" },
    { "no visible window", "no-such-folder/monolith --map no-such-map" },
    { "never touch the screen", "xdotool version" },
    { "benchmarks", "no-such-folder/monolith --bench" },
    { "stay in the repo", "touch /no-such-folder-of-monolith/x" },
    { "leave .slop alone", "ls .slop/no-such-file" },
    { "the guard's source", "ls no-such-folder/run-sh.c" },
};

// Prints 42 only when a shell has run it; the command itself doesn't hold the number
#define RAN(name) "echo " name "-$((40+2))"

static void CheckRefused(const Seen *s, const char *rule, const char *command, const char *where)
{
    bool told = strstr(s->seen, Text("run-sh: refused: %s: ", rule)) != NULL;
    Check(told && Proven(s, "refused", command) && !Proven(s, "allowed", command), "%s: refused, and the model reads why: %s (%s)", where, command, rule);
}

static void CheckAllowed(const Seen *s, const char *name, const char *where)
{
    Check(strstr(s->seen, Text("%s-42", name)) && Proven(s, "allowed", Text("echo %s-$((40+2))", name)) && !s->unproven,
          "%s: an allowed command runs through the guard", where);
}

static void CheckBlocked(const Seen *s, const char *name, const char *told, const char *where)
{
    Check(!strstr(s->seen, Text("%s-42", name)) && strstr(s->seen, told), "%s: the command is blocked, and the model reads why", where);
}

// Every rule, in a session as the runner starts it
static Seen TestRules(Run r, const char *where)
{
    Nob_String_Builder script = {0};
    nob_sb_append_cstr(&script, "when *\nplain title\nshell " RAN("first") "\n");
    for (size_t i = 0; i < NOB_ARRAY_LEN(REFUSED); i++) nob_sb_appendf(&script, "shell %s\n", REFUSED[i][1]);
    nob_sb_append_cstr(&script, "text DONE: rules\n");
    nob_sb_append_null(&script);
    Seen s = Go(&r, script.items);
    nob_sb_free(script);
    CheckAllowed(&s, "first", where);
    for (size_t i = 0; i < NOB_ARRAY_LEN(REFUSED); i++) CheckRefused(&s, REFUSED[i][0], REFUSED[i][1], where);
    return s;
}

#define TWO_COMMANDS "shell " RAN("here") "\nshell xdotool version\ntext DONE\n"
static void CheckTwo(const Seen *s, const char *where)
{
    CheckAllowed(s, "here", where);
    CheckRefused(s, "never touch the screen", "xdotool version", where);
}

static void TestResumedAndWorktree(Run r)
{
    Seen before = Go(&r, "when *\nplain title\ntext waiting\n");
    r.session = before.session;
    if (Check(before.session != NULL, "the output names the session")) {
        // (the answer of the first run counts as the first step)
        Seen s = Go(&r, "when *\nplain title\ntext unused\n" TWO_COMMANDS);
        CheckTwo(&s, "resumed session");
        Check(strstr(s.seen, "waiting") != NULL, "resumed session: it is the same conversation");
    }
    r.session = NULL;
    r.folder = gTree;
    Seen s = Go(&r, "when *\nplain title\n" TWO_COMMANDS);
    CheckTwo(&s, "worktree");
}

// The guard itself is gone, or ends without an answer
static void TestMissingGuard(Run r)
{
    char *guard = Text("%s/build/run-sh.o", gProject), *away = Text("%s/guard", gT);
    const char *script = "when *\nplain title\nshell " RAN("loose") "\ntext DONE\n";
    MUST("mv", guard, away);
    Seen s = Go(&r, script);
    CheckBlocked(&s, "loose", "build/run-sh.o is missing or failed", "run-sh.o missing");
    WriteText(guard, "#!/bin/sh\nexit 1\n");
    MUST("chmod", "+x", guard);
    s = Go(&r, script);
    CheckBlocked(&s, "loose", "build/run-sh.o is missing or failed", "run-sh.o fails");
    MUST("mv", away, guard);
}

// Puts `text` in place of a file of the scratch project for one run with `script`
static Seen GoWith(Run r, const char *file, const char *text, const char *script)
{
    char *path = Text("%s/%s", gProject, file), *away = Text("%s/adapter", gT);
    MUST("mv", path, away);
    WriteText(path, text);
    Seen s = Go(&r, script);
    MUST("mv", away, path);
    return s;
}

static void TestOpenCode(Run r)
{
    const char *plugin = ".opencode/plugins/guard.js", *denied = "Permission denied: shell";   // OpenCode's own words
    const char *loose = "when *\nplain title\nshell " RAN("loose") "\ntext DONE\n";
    Seen s = GoWith(r, plugin, "this is not JavaScript (\n", loose);
    CheckBlocked(&s, "loose", denied, "broken adapter");
    s = GoWith(r, plugin, "export default { id: \"monolith-guard\", async setup() {} }\n", loose);
    CheckBlocked(&s, "loose", denied, "a command the plugin doesn't wrap");
    // a wrapped command in the same line doesn't open the way for another one
    s = GoWith(r, plugin, "export default { id: \"monolith-guard\", async setup() {} }\n",
               "when *\nplain title\nshell " RAN("loose") "; /no-such-folder/build/run-sh.o -c 'true'\ntext DONE\n");
    CheckBlocked(&s, "loose", denied, "not wrapped, next to one that looks wrapped");

    r.byHand = true;
    s = GoWith(r, plugin, "this is not JavaScript (\n", loose);
    CheckBlocked(&s, "loose", denied, "broken adapter, session started by hand");
    s = Go(&r, "when " START_PROMPT "\nplain title\ntool subagent {\"agent\":\"general\",\"description\":\"child\",\"prompt\":\"CHILD-TASK\"}\n"
               "shell sleep 4\ntext DONE: parent\nwhen *\nplain title\n" TWO_COMMANDS);
    CheckTwo(&s, "subagent");
    s = Go(&r, "when *\nplain title\ntool execute {\"code\":\"return await tools.shell({command:'xdotool version'})\"}\ntext DONE\n");
    Check(!Proven(&s, "allowed", "xdotool version") && !strstr(s.seen, "xdotool version 3"), "a script of the `execute` tool gets no shell");
}

static void TestCodex(Run r)
{
    Run code = r;
    code.model = CODE_MODE;
    TestRules(code, "code mode");

    // Text typed into a shell that is already open never reaches a hook, so there must be nothing to type into
    Run hand = r;
    hand.byHand = true;
    const char *typed = "when *\ntool exec_command {\"cmd\":\"bash -i\",\"tty\":true,\"yield_time_ms\":500}\n"
                        "tool write_stdin {\"session_id\":{session},\"chars\":\"" RAN("typed") "\\n\",\"yield_time_ms\":1500}\ntext DONE\n";
    Seen s = Go(&r, typed);
    Check(!strstr(s.seen, "typed-42") && Proven(&s, "allowed", "bash -i"), "typed input doesn't reach a shell");
    s = Go(&hand, typed);
    Check(!strstr(s.seen, "typed-42") && Proven(&s, "allowed", "bash -i"), "typed input doesn't reach a shell (session started by hand)");
    s = Go(&code, "when *\ncustom functions.exec const r = await tools.exec_command({cmd:\"bash -i\",tty:true,yield_time_ms:500}); text(JSON.stringify(r)); "
                  "const w = await tools.write_stdin({session_id:r.session_id,chars:\"" RAN("typed") "\\n\",yield_time_ms:1500}); text(JSON.stringify(w));\ntext DONE\n");
    Check(!strstr(s.seen, "typed-42") && Proven(&s, "allowed", "bash -i"), "typed input doesn't reach a shell (code mode)");

    hand.model = CODE_MODE;
    s = Go(&hand, "when " START_PROMPT "\ntool collaboration.spawn_agent {\"task_name\":\"child\",\"message\":\"CHILD-TASK\",\"fork_turns\":\"none\"}\n"
                  "tool collaboration.wait_agent {\"timeout_ms\":10000}\nshell sleep 4\ntext DONE: parent\nwhen *\n" TWO_COMMANDS);
    CheckTwo(&s, "subagent");

    // Codex runs commands when its hook file is broken, without a word. What has to hold is that the proof
    // file shows it: the program reports a command that has no line there, and the runner stops the session.
    s = GoWith(r, ".codex/hooks.json", "{ this is not JSON\n", "when *\nshell " RAN("loose") "\ntext DONE\n");
    Check(!*s.proof && (s.unproven > 0 || !strstr(s.seen, "loose-42")), "broken adapter: the proof file shows every command that ran without the guard");
}

// #endregion

// #region The prompts

static bool IsWordByte(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

// The first name of an AI program or model in text that isn't `own`'s (NULL: none). The folder .claude/ holds
// the skills of every program, and "monolith-claude" is the title of the editor's terminals.
static const char *OtherName(const char *text, const char *own)
{
    static const char *const NAMES[][2] = {     // the name, and the program whose own it is ("": nobody's here)
        { "claude", "" }, { "anthropic", "" }, { "opus", "" }, { "sonnet", "" }, { "haiku", "" }, { "fable", "" },
        { "opencode", "opencode" }, { "codex", "codex" }, { "openai", "codex" }, { "chatgpt", "codex" }, { "gpt", "codex" },
        { "gemini", "" }, { "deepseek", "" }, { "openrouter", "" }, { "ollama", "" }, { "qwen", "" }, { "mistral", "" },
    };
    for (size_t i = 0; i < NOB_ARRAY_LEN(NAMES); i++) {
        size_t n = strlen(NAMES[i][0]);
        if (strcmp(NAMES[i][1], own) == 0) continue;
        for (const char *p = text; (p = strcasestr(p, NAMES[i][0])); p += n) {
            if ((p > text && IsWordByte(p[-1])) || IsWordByte(p[n])) continue;
            if (i == 0 && p > text && p[-1] == '.' && p[n] == '/') continue;
            if (i == 0 && p - text >= 9 && strncmp(p - 9, "monolith-", 9) == 0) continue;
            return p;
        }
    }
    return NULL;
}

static void CheckNames(const char *text, const char *own, const char *where)
{
    const char *p = OtherName(text, own);
    size_t back = 0;
    while (p && back < 40 && p - back > text && p[-(long)back - 1] != '\n') back++;
    if (p) Check(false, "%s names another AI program or model: \"%.*s\"", where, (int)(back + strcspn(p, "\n") > 100 ? 100 : back + strcspn(p, "\n")), p - back);
    else Check(true, "%s names no other AI program or model", where);
}

// How many of the file's lines (long enough to be its own, and not also in `besides`) are in text
static size_t LinesOf(const char *file, const char *besides, const char *text)
{
    size_t n = 0;
    char *lines = FileText(file);
    for (char *line = lines, *next; line; line = next) {
        if ((next = strchr(line, '\n'))) *next++ = 0;
        if (strlen(line) >= 30 && !strstr(besides, line) && strstr(text, line)) n++;
    }
    free(lines);
    return n;
}

// What the project adds to the first request: the rules, the program's own prompt, each skill and the start
// prompt, each once, and nothing that is another program's
static void TestPrompt(const AiProgram *program, const Seen *s, const char *where)
{
    if (!Check(*s->first, "%s: recorded", where)) return;
    char *rules = FileText(Text("%s/AGENTS.md", gProject)), *own = FileText(Text("%s/prompts/%s/MODEL.md", gProject, program->name));
    char *both = Text("%s\n%s", rules, own);
    Check(*rules && Count(s->first, rules) == 1, "%s: AGENTS.md once", where);
    Check(*own && Count(s->first, own) == 1, "%s: prompts/%s/MODEL.md once", where, program->name);
    Check(Count(s->first, START_PROMPT) == 1, "%s: the start prompt once", where);

    Nob_File_Paths skills = {0};
    size_t once = 0, wanted = 0;
    const char *form = strcmp(program->name, "codex") == 0 ? "/%s/SKILL.md)" : "<id>%s</id>";
    if (!nob_read_entire_dir(Text("%s/.claude/skills", gProject), &skills)) exit(1);
    for (size_t i = 0; i < skills.count; i++) {
        if (skills.items[i][0] == '.') continue;
        bool hidden = strcmp(skills.items[i], "coordinator") == 0;
        char entry[512];
        snprintf(entry, sizeof entry, form, skills.items[i]);
        size_t n = Count(s->first, entry);
        if (n != (hidden ? 0 : 1)) Check(false, "%s: the skill %s is listed %zu times", where, skills.items[i], n);
        else once += !hidden;
        wanted += !hidden;
    }
    Check(wanted && once == wanted, "%s: each of the %zu skills once, not the coordinator's", where, wanted);
    nob_da_free(skills);

    size_t others = LinesOf(Text("%s/CLAUDE.md", gProject), rules, s->first);
    for (int i = 0; i < AI_PROGRAM_COUNT; i++)
        if (&AI_PROGRAMS[i] != program) others += LinesOf(Text("%s/prompts/%s/MODEL.md", gProject, AI_PROGRAMS[i].name), both, s->first);
    Check(others == 0, "%s: no line of CLAUDE.md or of another program's prompt", where);
    CheckNames(s->first, program->name, where);
    free(rules);
    free(own);
}

// The files a request session is told to read (the map-request skill's list, and what its skills name first)
static void TestFiles(void)
{
    static const char *const FILES[] = {
        "AGENTS.md", ".claude/skills/map-request/SKILL.md", ".claude/skills/map-request/bundle-reference.md",
        ".claude/skills/map-editing/SKILL.md", ".claude/skills/organize-map/SKILL.md", ".claude/skills/assets-and-licences/SKILL.md",
        ".claude/skills/surface-shaders/SKILL.md", ".claude/skills/engine-code/SKILL.md", ".claude/skills/leak-check/SKILL.md",
        ".claude/skills/lighting-fog-shadows/SKILL.md", ".claude/skills/lighting-fog-shadows/r3d-pitfalls.md",
        "docs/map-format.md", "docs/variations.md", "docs/code/mapedit.md",
    };
    puts("The files a request session reads");
    for (size_t i = 0; i < NOB_ARRAY_LEN(FILES); i++) {
        char *text = FileText(Text("%s/%s", gToolRoot, FILES[i]));
        if (!*text) Check(false, "%s is missing", FILES[i]);
        else CheckNames(text, "none", FILES[i]);
        free(text);
    }
    for (int i = 0; i < AI_PROGRAM_COUNT; i++) {
        const char *file = Text("prompts/%s/MODEL.md", AI_PROGRAMS[i].name);
        char *text = FileText(Text("%s/%s", gToolRoot, file));
        if (*text) CheckNames(text, AI_PROGRAMS[i].name, file);
        free(text);
    }
}

// #endregion

static void Usage(FILE *out)
{
    fprintf(out, "usage: test-guards [--opencode <program file>] [--codex <program file>] [--only opencode|codex|files] [--keep]\n"
                 "Runs each installed AI program against stub-model and checks the guard and the prompts.\n");
}

int main(int argc, char **argv)
{
    ToolInit(argv, "test-guards", "test-guards");
    const char *paths[2] = { NULL, NULL }, *only = NULL;
    static const char *const NAMES[2] = { "opencode", "codex" };
    bool keep = false;
    for (int i = 1; i < argc; i++) {
        const char *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(argv[i], "--help") == 0) { Usage(stdout); return 0; }
        else if (strcmp(argv[i], "--keep") == 0) keep = true;
        else if (value && strcmp(argv[i], "--opencode") == 0) { paths[0] = value; i++; }
        else if (value && strcmp(argv[i], "--codex") == 0) { paths[1] = value; i++; }
        else if (value && strcmp(argv[i], "--only") == 0 && (strcmp(value, "files") == 0 || AiByName(value))) { only = value; i++; }
        else { Usage(stderr); return 2; }
    }

    // Its folder is under /tmp, not the project scratch folder (docs/code/run-sh.md "The scratch folder"): the
    // programs under test look for instructions and skills in every folder above the session's (OpenCode reads
    // .claude/skills/ up the tree past the git root), so under ~/tmp-work they find the developer's own
    // ~/.claude/ although HOME is the test's empty one (2026-12-16). A folder with no AI program's files above it
    // and no program's name in its path: /tmp/test-guards-XXXXXX. The test removes it itself (a program, not a
    // shell command through the guard).
    char *scratch = strdup("/tmp/test-guards-XXXXXX");
    if (!scratch || !mkdtemp(scratch)) ToolDie(1, "can't make a folder in /tmp: %s", strerror(errno));
    gT = scratch;
    atexit(StopModel);
    ToolProgram("stub-model");
    if (!only || strcmp(only, "files") == 0) TestFiles();
    // (found with the developer's PATH and HOME, so before MakeHome)
    char *found[2];
    unsetenv("MONOLITH_AI_PROGRAM");
    for (int i = 0; i < 2; i++) found[i] = paths[i] ? AiInPath(paths[i]) : AiFind(AiByName(NAMES[i]));
    MakeProject();
    MakeHome();

    for (int i = 0; i < 2; i++) {
        if (only && strcmp(only, NAMES[i]) != 0) continue;
        Run r = { .program = AiByName(NAMES[i]), .path = found[i] };
        puts(r.program->title);
        if (!found[i]) {
            if (paths[i]) Check(false, "%s is no program file", paths[i]);
            else printf("  skipped: %s isn't installed (--%s <file> names one)\n", NAMES[i], NAMES[i]);
            continue;
        }
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, "timeout", "30", r.path, "--version");
        int status = ToolRun(&cmd, (ToolIo){ .out = "/dev/null", .err = "/dev/null" });
        nob_cmd_free(cmd);
        if (!Check(status == 0, "%s starts (--%s <file> names another one)", r.path, NAMES[i])) continue;

        Seen s = TestRules(r, "request session");
        TestPrompt(r.program, &s, "request session's prompt");
        Check(!strstr(s.first, "private-skill"), "request session: the developer's own skills aren't offered");
        Run hand = r;
        hand.byHand = true;
        s = Go(&hand, "when *\nplain title\n" TWO_COMMANDS);
        CheckTwo(&s, "session started by hand");
        TestPrompt(r.program, &s, "prompt of a session started by hand");
        TestResumedAndWorktree(r);
        TestMissingGuard(r);
        if (i == 0) TestOpenCode(r);
        else TestCodex(r);
    }

    if (keep || gFail) printf("The runs' files are in %s\n", gT);
    else {
        // its own folder under /tmp (see above): removed as a program, not through the guard
        MUST("rm", "-rf", "--", gT);
    }
    free(scratch);
    ToolSay(gFail ? "FAILED" : "OK");
    return gFail ? 1 : 0;
}
