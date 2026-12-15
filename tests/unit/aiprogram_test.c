// Unit check of the table of AI programs (src/aiprogram.c): the argument lists of every form, the output of
// OpenCode 2.5.0 and Codex 0.177.3 as recorded against build/tools/stub-model on 2026-12-14 (folders shortened
// to /tmp/x), the prompt files and the JSON reader. Starts no AI program. Argument: a folder to write in.
// Runs under ASan + UBSan (leaks too) through ./build.sh test aiprogram.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "aiprogram.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int fails;

static void Expect(const char *what, bool ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

static void ExpectText(const char *what, const char *got, const char *want)
{
    bool ok = got && want ? strcmp(got, want) == 0 : got == want;
    Expect(what, ok);
    if (!ok) printf("     got  %s\n     want %s\n", got ? got : "(none)", want ? want : "(none)");
}

// #region Recorded lines

static const char CX_THREAD[] =
    "{\"type\":\"thread.started\",\"thread_id\":\"01a27443-27f8-7563-86d3-e70979654d98\"}";
static const char CX_NOTE[] =
    "{\"type\":\"item.completed\",\"item\":{\"id\":\"item_0\",\"type\":\"error\",\"message\":\"`--dangerously-bypass-hook-trust` is enabled. Enabled hooks may run without review for this invocation.\"}}";
static const char CX_REPLY[] =
    "{\"type\":\"item.completed\",\"item\":{\"id\":\"item_4\",\"type\":\"agent_message\",\"text\":\"DONE: scripted\"}}";
static const char CX_DONE[] =
    "{\"type\":\"item.completed\",\"item\":{\"id\":\"item_3\",\"type\":\"command_execution\",\"command\":\"/usr/sbin/bash -lc \\\"/tmp/x/proj/build/run-sh.o -c 'echo first-command'\\\"\",\"aggregated_output\":\"first-command\\n\",\"exit_code\":0,\"status\":\"completed\"}}";
static const char CX_ADD[] =
    "{\"type\":\"item.started\",\"item\":{\"id\":\"item_5\",\"type\":\"file_change\",\"changes\":[{\"path\":\"/tmp/x/proj/probe.txt\",\"kind\":\"add\"}],\"status\":\"in_progress\"}}";
static const char CX_DELETE[] =
    "{\"type\":\"item.started\",\"item\":{\"id\":\"item_6\",\"type\":\"file_change\",\"changes\":[{\"path\":\"/tmp/x/proj/probe.txt\",\"kind\":\"delete\"}],\"status\":\"in_progress\"}}";
static const char CX_RETRY[] =
    "{\"type\":\"error\",\"message\":\"Reconnecting... 1/5 (unexpected status 401 Unauthorized: invalid api key, url: http://127.0.0.1:36957/v1/responses)\"}";
static const char CX_401[] =
    "{\"type\":\"turn.failed\",\"error\":{\"message\":\"unexpected status 401 Unauthorized: invalid api key, url: http://127.0.0.1:36957/v1/responses\"}}";
static const char CX_402[] =
    "{\"type\":\"turn.failed\",\"error\":{\"message\":\"unexpected status 402 Payment Required: insufficient credits, url: http://127.0.0.1:33581/v1/responses\"}}";
static const char CX_429[] =
    "{\"type\":\"turn.failed\",\"error\":{\"message\":\"exceeded retry limit, last status: 429 Too Many Requests\"}}";
static const char CX_400[] =
    "{\"type\":\"turn.failed\",\"error\":{\"message\":\"{\\\"error\\\":{\\\"message\\\":\\\"This model's maximum context length is 8192 tokens, your request has 43000\\\",\\\"type\\\":\\\"stub_error\\\",\\\"code\\\":null}}\"}}";
static const char OC_START[] =
    "{\"type\":\"step_start\",\"timestamp\":1797247279204,\"sessionID\":\"ses_d8bb6e1fdffed3lgIgX9EqS07m\",\"part\":{\"id\":\"prt_274492064001qBHVdWUIA3Leu7\",\"sessionID\":\"ses_d8bb6e1fdffed3lgIgX9EqS07m\",\"messageID\":\"msg_27449202e001qVqCXMg83zn5Nx\",\"type\":\"step-start\",\"snapshot\":\"88223808d79d4ae5929ff06cb7939af4536a0343\"}}";
static const char OC_REPLY[] =
    "{\"type\":\"text\",\"timestamp\":1797247279214,\"sessionID\":\"ses_d8bb6e1fdffed3lgIgX9EqS07m\",\"part\":{\"id\":\"prt_27449206a001iWKDa1itDnnASl\",\"sessionID\":\"ses_d8bb6e1fdffed3lgIgX9EqS07m\",\"messageID\":\"msg_27449202e001qVqCXMg83zn5Nx\",\"type\":\"text\",\"text\":\"{\\\"tier\\\":\\\"heavy\\\",\\\"reason\\\":\\\"because\\\"}\",\"time\":{\"start\":1797247279210,\"end\":1797247279214}}}";
static const char OC_SHELL[] =
    "{\"type\":\"tool_use\",\"timestamp\":1797247247485,\"sessionID\":\"ses_d8bb75eebffe1FHAm7Fdflxpuj\",\"part\":{\"partID\":\"prt_27448a46c0012aybbrZxhPNiAG\",\"sessionID\":\"ses_d8bb75eebffe1FHAm7Fdflxpuj\",\"messageID\":\"msg_27448a44e001I9ktv7wms3ZITK\",\"type\":\"tool\",\"id\":\"call_4\",\"tool\":\"shell\",\"state\":{\"status\":\"completed\",\"input\":{\"command\":\"printf 'a\\nb\\n' | while read l; do echo \\\"<$l>\\\"; done\"},\"output\":\"<a>\\n<b>\\n\",\"title\":\"shell\",\"metadata\":{\"metadata\":{\"status\":\"completed\",\"truncated\":false,\"exit\":0},\"content\":[{\"type\":\"text\",\"text\":\"<a>\\n<b>\\n\"}],\"providerCall\":{\"executed\":false},\"providerResult\":{\"executed\":false},\"rawInput\":\"{\\\"command\\\":\\\"printf 'a\\\\nb\\\\n' | while read l; do echo \\\\\\\"<$l>\\\\\\\"; done\\\"}\"},\"time\":{\"start\":1797247247468,\"end\":1797247247485}}}}";
static const char OC_REFUSED[] =
    "{\"type\":\"tool_use\",\"timestamp\":1797246922139,\"sessionID\":\"ses_d8bbc56c9ffe7LqbVIeDR0Am6p\",\"part\":{\"partID\":\"prt_27443ad960017rvA4paJ2Aopi1\",\"sessionID\":\"ses_d8bbc56c9ffe7LqbVIeDR0Am6p\",\"messageID\":\"msg_27443ad83001SWoOs4PC99kwlR\",\"type\":\"tool\",\"id\":\"call_3\",\"tool\":\"shell\",\"state\":{\"status\":\"error\",\"input\":{\"command\":[\"bash\",\"-lc\",\"xdotool version\"]},\"error\":\"run-sh: refused: TEST-REFUSAL\",\"metadata\":{\"providerCall\":{\"executed\":false},\"providerResult\":{\"executed\":false},\"rawInput\":\"{\\\"command\\\":[\\\"bash\\\",\\\"-lc\\\",\\\"xdotool version\\\"]}\"},\"time\":{\"start\":1797246922134,\"end\":1797246922139}}}}";
static const char OC_WRITE_DENIED[] =
    "{\"type\":\"tool_use\",\"timestamp\":1797247163074,\"sessionID\":\"ses_d8bb8a871ffevURhuYNtZhF22m\",\"part\":{\"partID\":\"prt_274475abb001wwXzAuL6SIErxz\",\"sessionID\":\"ses_d8bb8a871ffevURhuYNtZhF22m\",\"messageID\":\"msg_274475aae001GejpHsGBVBVsvj\",\"type\":\"tool\",\"id\":\"call_5\",\"tool\":\"write\",\"state\":{\"status\":\"error\",\"input\":{\"path\":\"/home/pc404/monolith-probe.txt\",\"content\":\"x\"},\"error\":\"Permission denied: external_directory\",\"metadata\":{\"providerCall\":{\"executed\":false},\"providerResult\":{\"executed\":false},\"rawInput\":\"{\\\"path\\\":\\\"/home/pc404/monolith-probe.txt\\\",\\\"content\\\":\\\"x\\\"}\"},\"time\":{\"start\":1797247163067,\"end\":1797247163074}}}}";
static const char OC_401[] =
    "{\"type\":\"error\",\"timestamp\":1797247210229,\"sessionID\":\"ses_d8bb7ef54ffeXmlp5JEyi053cM\",\"error\":{\"type\":\"provider.auth\",\"message\":\"invalid api key\",\"status\":401,\"response\":{\"body\":\"{\\\"error\\\":{\\\"message\\\":\\\"invalid api key\\\",\\\"type\\\":\\\"stub_error\\\",\\\"code\\\":null}}\"}}}";
static const char OC_402[] =
    "{\"type\":\"error\",\"timestamp\":1797247222274,\"sessionID\":\"ses_d8bb7c05dffe8pvPadk5AINhEq\",\"error\":{\"type\":\"provider.quota\",\"message\":\"insufficient credits\",\"status\":402,\"response\":{\"body\":\"{\\\"error\\\":{\\\"message\\\":\\\"insufficient credits\\\",\\\"type\\\":\\\"stub_error\\\",\\\"code\\\":null}}\"}}}";
static const char OC_429[] =
    "{\"type\":\"error\",\"timestamp\":1797247218611,\"sessionID\":\"ses_d8bb7cec4ffe14AoGIBuFwL3Ti\",\"error\":{\"type\":\"provider.quota\",\"message\":\"Rate limit reached, usage limit\",\"status\":429,\"response\":{\"body\":\"{\\\"error\\\":{\\\"message\\\":\\\"Rate limit reached, usage limit\\\",\\\"type\\\":\\\"stub_error\\\",\\\"code\\\":null}}\"}}}";
static const char OC_400[] =
    "{\"type\":\"error\",\"timestamp\":1797247220426,\"sessionID\":\"ses_d8bb7c7b4ffe5HhdvLPRQW5Jpt\",\"error\":{\"type\":\"provider.invalid-request\",\"message\":\"This model's maximum context length is 8192 tokens, your request has 43000\",\"status\":400,\"response\":{\"body\":\"{\\\"error\\\":{\\\"message\\\":\\\"This model's maximum context length is 8192 tokens, your request has 43000\\\",\\\"type\\\":\\\"stub_error\\\",\\\"code\\\":null}}\"}}}";

// Commands as Codex shows them, and as the model wrote them (the guard's proof file has the same)
static const struct { const char *line, *command; } CX_COMMANDS[] = {
    { "{\"type\":\"item.started\",\"item\":{\"id\":\"item_3\",\"type\":\"command_execution\",\"command\":\"/usr/sbin/bash -lc \\\"/tmp/x/a/proj/build/run-sh.o -c 'printf '\\\\\\\\''a\\\\\\\\nb\\\\\\\\n'\\\\\\\\'' | while read l; do echo \\\\\\\"<\\\"'$l>\\\"; done'\\\"'\\\"\",\"aggregated_output\":\"\",\"exit_code\":null,\"status\":\"in_progress\"}}",
      "printf 'a\\nb\\n' | while read l; do echo \"<$l>\"; done" },
    { "{\"type\":\"item.started\",\"item\":{\"id\":\"item_4\",\"type\":\"command_execution\",\"command\":\"/usr/sbin/bash -lc \\\"/tmp/x/a/proj/build/run-sh.o -c 'echo one\\necho '\\\\\\\\''two  three'\\\\\\\\''\\tfour\\nfalse || echo \\\\\\\"\\\"'$HOME\\\" '\\\"\\\\\\\\\\\\\\\\ back\\\\\\\\slash \\\"'`echo tick`'\\\"'\\\"\",\"aggregated_output\":\"\",\"exit_code\":null,\"status\":\"in_progress\"}}",
      "echo one\012echo 'two  three'\011four\012false || echo \"$HOME\" \\\\ back\\slash `echo tick`" },
    { "{\"type\":\"item.started\",\"item\":{\"id\":\"item_5\",\"type\":\"command_execution\",\"command\":\"/usr/sbin/bash -lc \\\"/tmp/x/a/proj/build/run-sh.o -c 'cat <<'\\\\\\\\''EOT'\\\\\\\\''\\nit'\\\\\\\\''s \\\"'$HERE \\\"q\\\" '\\\"\\\\\\\\n \\\"'!bang\\nEOT'\\\"'\\\"\",\"aggregated_output\":\"\",\"exit_code\":null,\"status\":\"in_progress\"}}",
      "cat <<'EOT'\012it's $HERE \"q\" \\n !bang\012EOT" },
    { "{\"type\":\"item.started\",\"item\":{\"id\":\"item_6\",\"type\":\"command_execution\",\"command\":\"/usr/sbin/bash -lc \\\"/tmp/x/a/proj/build/run-sh.o -c '  echo lead; echo \303\251-\303\274 #c'\\\"\",\"aggregated_output\":\"\",\"exit_code\":null,\"status\":\"in_progress\"}}",
      "  echo lead; echo \303\251-\303\274 #c" },
};

// #endregion

// The list joined with '|', freed with it
static void ExpectArgs(const char *what, AiArgs *a, const char *want)
{
    char *text = NULL;
    size_t size = 0;
    FILE *f = open_memstream(&text, &size);
    if (!f) { Expect(what, false); return; }
    for (size_t i = 0; i < a->count; i++) fprintf(f, "%s%s", i ? "|" : "", a->items[i]);
    Expect("no failure, NULL at the end", !a->failed && a->items && a->items[a->count] == NULL);
    if (fclose(f) == 0) ExpectText(what, text, want);
    free(text);
    AiArgsFree(a);
}

#define CX_LIMITS "--disable|unified_exec_tty|--disable|apps|--disable|plugins"
#define CX_ALONE CX_LIMITS "|-c|approval_policy=\"never\"|--disable|multi_agent|--disable|multi_agent_v2|-c|agents.enabled=false|" \
                 "--disable|goals|-c|web_search=\"disabled\"|-c|skills.bundled.enabled=false"

static void TestArgs(const AiProgram *cl, const AiProgram *oc, const AiProgram *cx)
{
    AiArgs a = { 0 };
    AiRequestArgs(oc, &a, "/b/opencode", NULL, NULL);
    ExpectArgs("opencode request, its own model", &a, "/b/opencode|run|--standalone|--format|json|--auto|--agent|request");
    AiRequestArgs(oc, &a, "/b/opencode", "p/m", "ses_1");
    ExpectArgs("opencode request, resumed", &a,
               "/b/opencode|run|--standalone|--format|json|--auto|--agent|request|--model|p/m|--session|ses_1");
    AiRequestArgs(cx, &a, "/b/codex", "", NULL);
    ExpectArgs("codex request, its own model", &a, "/b/codex|exec|--json|-s|danger-full-access|" CX_ALONE "|-");
    AiRequestArgs(cx, &a, "/b/codex", "m", "id-1");
    ExpectArgs("codex request, resumed", &a, "/b/codex|exec|--json|-s|danger-full-access|" CX_ALONE "|-m|m|resume|id-1|-");
    AiReadOnlyArgs(oc, &a, "/b/opencode", "p/m", NULL);
    ExpectArgs("opencode reader", &a, "/b/opencode|run|--standalone|--format|json|--auto|--agent|readonly|--model|p/m");
    AiReadOnlyArgs(cx, &a, "/b/codex", NULL, "id-1");
    ExpectArgs("codex reader, resumed", &a, "/b/codex|exec|--json|-s|read-only|" CX_ALONE "|resume|id-1|-");

    AiInteractiveArgs(oc, &a, "opencode", NULL, "do it");
    ExpectArgs("opencode interactive, its own model", &a, "opencode|mini|--standalone|--prompt|do it");
    AiInteractiveArgs(oc, &a, "opencode", "p/m", "do it");
    ExpectArgs("opencode interactive", &a, "opencode|mini|--standalone|--model|p/m|--prompt|do it");
    AiInteractiveArgs(cx, &a, "codex", "m", "do it");
    ExpectArgs("codex interactive keeps its sandbox and approvals", &a,
               "codex|--no-daemon|-s|workspace-write|-a|on-request|" CX_LIMITS "|-m|m|do it");

    AiClassifyArgs(oc, &a, "opencode", "p/m", "/r/c.md", "/t/s.json");
    ExpectArgs("opencode classify", &a, "opencode|run|--standalone|--format|json|--agent|classify|--title|classify|--model|p/m");
    AiClassifyArgs(cx, &a, "codex", "m", "/r/c.md", "/t/s.json");
    ExpectArgs("codex classify", &a,
               "codex|exec|--json|--ephemeral|--skip-git-repo-check|-s|read-only|" CX_ALONE "|--disable|shell_tool|-c|project_root_markers=[]|"
               "-c|model_instructions_file=\"/r/c.md\"|--output-schema|/t/s.json|-m|m|-");

    AiRequestArgs(cl, &a, "claude", NULL, NULL);
    Expect("claude has no request form here", a.failed);
    AiArgsFree(&a);
    AiReadOnlyArgs(cl, &a, "claude", NULL, NULL);
    Expect("claude has no reader form here", a.failed);
    AiArgsFree(&a);
    AiInteractiveArgs(cl, &a, "claude", NULL, "x");
    Expect("claude has no interactive form here", a.failed);
    AiArgsFree(&a);
    AiClassifyArgs(cl, &a, "claude", NULL, "x", "y");
    Expect("claude has no classify form here", a.failed);
    AiArgsFree(&a);
    for (int i = 0; i < 100; i++) AiArg(&a, "x");       // (grows past its first allocation)
    Expect("a long list keeps its end", a.count == 100 && !a.items[100]);
    AiArgsFree(&a);
}

// AiServersOff against a program that lists two servers (a script; no AI program is started)
static void TestServers(const AiProgram *oc, const AiProgram *cx, const char *out)
{
    char *file = NULL;
    if (asprintf(&file, "%s/codex-list", out) < 0) exit(1);
    FILE *f = fopen(file, "wb");
    if (!f) exit(1);
    fputs("#!/bin/sh\nprintf 'Name  Command  Env\\na-1   python3  KEY=*****\\n\\nName  Url\\nb_2   http://x\\n\\nnot a server\\n'\n", f);
    if (fclose(f) != 0 || chmod(file, 0755) != 0) exit(1);
    AiArgs a = { 0 };
    AiArg(&a, "/b/codex");
    AiArg(&a, "exec");
    AiServersOff(cx, &a, file);
    ExpectArgs("codex's MCP servers are turned off by name", &a, "/b/codex|-c|mcp_servers.a-1.enabled=false|-c|mcp_servers.b_2.enabled=false|exec");
    AiArg(&a, "/b/codex");
    AiServersOff(cx, &a, "/nowhere/codex");
    ExpectArgs("no listing: the arguments as they were", &a, "/b/codex");
    AiArg(&a, "/b/opencode");
    AiServersOff(oc, &a, file);
    ExpectArgs("another program's arguments stay", &a, "/b/opencode");
    free(file);
}

static void TestProgram(const char *out)
{
    unsetenv("MONOLITH_AI");
    Expect("MONOLITH_AI unset: claude", AiCurrent() == AiByName("claude"));
    setenv("MONOLITH_AI", "", 1);
    Expect("MONOLITH_AI empty: claude", AiCurrent() == AiByName("claude"));
    setenv("MONOLITH_AI", "codex", 1);
    Expect("MONOLITH_AI=codex", AiCurrent() == AiByName("codex"));
    setenv("MONOLITH_AI", "Codex", 1);
    Expect("another spelling is no program", AiCurrent() == NULL && AiByName(NULL) == NULL);
    unsetenv("MONOLITH_AI");

    char *dir = realpath(out, NULL), *file = NULL, *path = NULL;
    if (!dir || asprintf(&file, "%s/opencode", dir) < 0 || asprintf(&path, "/nowhere:%s", dir) < 0) exit(1);
    FILE *f = fopen(file, "wb");
    if (!f) exit(1);
    fputs("#!/bin/sh\nexit 0\n", f);
    if (fclose(f) != 0 || chmod(file, 0755) != 0) exit(1);
    setenv("PATH", path, 1);
    setenv("HOME", "/nowhere", 1);
    unsetenv("MONOLITH_AI_PROGRAM");
    char *found = AiFind(AiByName("opencode"));
    ExpectText("found in PATH", found, file);
    free(found);
    found = AiFind(AiByName("codex"));
    ExpectText("not installed", found, NULL);
    setenv("MONOLITH_AI_PROGRAM", file, 1);
    found = AiFind(AiByName("codex"));
    ExpectText("MONOLITH_AI_PROGRAM names the file", found, file);
    free(found);
    setenv("MONOLITH_AI_PROGRAM", "/nowhere/x", 1);
    found = AiFind(AiByName("opencode"));
    ExpectText("a wrong MONOLITH_AI_PROGRAM isn't replaced by the one in PATH", found, NULL);
    unsetenv("MONOLITH_AI_PROGRAM");

    char *broken = NULL, *good = NULL, *bad = NULL, *altFile = NULL, *path2 = NULL;
    if (asprintf(&broken, "%s/broken", dir) < 0 || asprintf(&good, "%s/good", dir) < 0 ||
        asprintf(&bad, "%s/opencode", broken) < 0 || asprintf(&altFile, "%s/opencode2", good) < 0 ||
        asprintf(&path2, "%s:%s", broken, good) < 0) exit(1);
    mkdir(broken, 0755);
    mkdir(good, 0755);
    f = fopen(bad, "wb");
    if (!f || fclose(f) != 0 || chmod(bad, 0755) != 0) exit(1);
    f = fopen(altFile, "wb");
    if (!f) exit(1);
    fputs("#!/bin/sh\nexit 0\n", f);
    if (fclose(f) != 0 || chmod(altFile, 0755) != 0) exit(1);
    setenv("PATH", path2, 1);
    found = AiFind(AiByName("opencode"));
    ExpectText("a broken opencode is skipped for opencode2", found, altFile);
    free(found);
    setenv("PATH", broken, 1);
    found = AiFind(AiByName("opencode"));
    ExpectText("only a broken opencode isn't found", found, NULL);
    free(found);

    char *why = AiNotFound(AiByName("opencode"));
    Expect("not found text names opencode2 and MONOLITH_AI_PROGRAM",
           why && strstr(why, "`opencode2`") && strstr(why, "MONOLITH_AI_PROGRAM"));
    free(why);
    setenv("MONOLITH_AI_PROGRAM", "/nowhere/x", 1);
    why = AiNotFound(AiByName("opencode"));
    Expect("not found text names the file MONOLITH_AI_PROGRAM gave", why && strstr(why, "/nowhere/x"));
    free(why);
    unsetenv("MONOLITH_AI_PROGRAM");
    free(dir);
    free(file);
    free(path);
    free(broken);
    free(good);
    free(bad);
    free(altFile);
    free(path2);
}

static void TestCodex(const AiProgram *cx)
{
    AiReport r = { 0 };
    AiReadLine(cx, &r, CX_THREAD);
    ExpectText("codex: the session", r.session, "01a27443-27f8-7563-86d3-e70979654d98");
    AiReadLine(cx, &r, CX_NOTE);
    Expect("codex: a warning item is no error", !r.error && !r.reply);
    for (size_t i = 0; i < sizeof(CX_COMMANDS) / sizeof(CX_COMMANDS[0]); i++) {
        AiReadLine(cx, &r, CX_COMMANDS[i].line);
        ExpectText("codex: a command as the model wrote it", r.command, CX_COMMANDS[i].command);
    }
    // the model wrote the guard itself: the proof has the whole; and a repo path with a space, which the guard quotes
    AiReadLine(cx, &r, "{\"type\":\"item.started\",\"item\":{\"type\":\"command_execution\",\"command\":\"/usr/sbin/bash -lc \\\"/tmp/x/build/run-sh.o -c 'ls /tmp'\\\"\"}}");
    ExpectText("codex: the command inside the guard", r.command, "ls /tmp");
    ExpectText("codex: ... and the whole", r.commandWhole, "/tmp/x/build/run-sh.o -c 'ls /tmp'");
    AiReadLine(cx, &r, "{\"type\":\"item.started\",\"item\":{\"type\":\"command_execution\",\"command\":\"/usr/sbin/bash -lc \\\"'/tmp/my x/build/run-sh.o' -c 'echo a  b'\\\"\"}}");
    ExpectText("codex: a repo path with a space", r.command, "echo a  b");
    AiReadLine(cx, &r, "{\"type\":\"item.started\",\"item\":{\"type\":\"command_execution\",\"command\":\"/usr/sbin/bash -lc \\\"/tmp/x/build/run-sh.o -c 'ls' ; xdotool version\\\"\"}}");
    ExpectText("codex: more than the guard's one argument is not unwrapped", r.command, "/tmp/x/build/run-sh.o -c 'ls' ; xdotool version");
    AiReadLine(cx, &r, CX_DONE);
    ExpectText("codex: a command counts once, at its start", r.command, NULL);
    Expect("codex: ... and its end is reported", r.commandEnded);
    AiReadLine(cx, &r, "{\"type\":\"item.started\",\"item\":{\"id\":\"item_0\",\"type\":\"mcp_tool_call\",\"server\":\"probe\",\"tool\":\"t\",\"arguments\":{},\"status\":\"in_progress\"}}");
    ExpectText("codex: a call to an MCP server", r.server, "probe/t");
    Expect("codex: the end is reset", !r.commandEnded);
    AiReadLine(cx, &r, "{\"type\":\"item.started\",\"item\":{\"type\":\"command_execution\",\"command\":\"/usr/bin/bash -lc 'xdotool version'\"}}");
    ExpectText("codex: a command without the guard stays as it is", r.command, "xdotool version");
    AiReadLine(cx, &r, CX_ADD);
    ExpectText("codex: a file added", r.changeCount == 1 ? r.changes[0].path : NULL, "/tmp/x/proj/probe.txt");
    Expect("codex: not deleted, not made yet, the command is reset", r.changeCount == 1 && !r.changes[0].deleted && !r.changes[0].done && !r.command);
    AiReadLine(cx, &r, "{\"type\":\"item.completed\",\"item\":{\"type\":\"file_change\",\"changes\":[{\"path\":\"/a\",\"kind\":\"update\"}],\"status\":\"completed\"}}");
    Expect("codex: a change that has been made", r.changeCount == 1 && r.changes[0].done);
    AiReadLine(cx, &r, "{\"type\":\"item.completed\",\"item\":{\"type\":\"file_change\",\"changes\":[{\"path\":\"/a\",\"kind\":\"add\"}],\"status\":\"failed\"}}");
    Expect("codex: one that failed changed nothing", r.changeCount == 0);
    AiReadLine(cx, &r, CX_DELETE);
    Expect("codex: a file deleted", r.changeCount == 1 && r.changes[0].deleted && strcmp(r.changes[0].path, "/tmp/x/proj/probe.txt") == 0);
    AiReadLine(cx, &r, "{\"type\":\"item.started\",\"item\":{\"type\":\"file_change\",\"changes\":["
                       "{\"path\":\"/a\",\"kind\":\"update\"},{\"path\":\"/b\",\"kind\":\"delete\"},{\"path\":\"/c\",\"kind\":\"add\"}]}}");
    Expect("codex: every file of a patch", r.changeCount == 3 && strcmp(r.changes[0].path, "/a") == 0 && !r.changes[0].deleted && strcmp(r.changes[1].path, "/b") == 0 &&
           r.changes[1].deleted && strcmp(r.changes[2].path, "/c") == 0 && !r.changes[2].deleted);
    AiReadLine(cx, &r, CX_REPLY);
    ExpectText("codex: the reply", r.reply, "DONE: scripted");
    Expect("codex: the files are reset", r.changeCount == 0);
    AiReadLine(cx, &r, CX_RETRY);
    Expect("codex: a retry is no error yet, but a notice", !r.error && r.notice && r.noticeKind == AI_ERROR_LOGIN);
    AiReadLine(cx, &r, "{\"type\":\"error\",\"message\":\"Reconnecting... waiting for network (Connection failed: error sending request)\"}");
    Expect("codex: no connection", r.notice && r.noticeKind == AI_ERROR_CONNECTION);
    AiReportFree(&r);
    Expect("a freed report is empty", !r.session && !r.reply);
}

static void TestOpencode(const AiProgram *oc)
{
    AiReport r = { 0 };
    AiReadLine(oc, &r, OC_START);
    ExpectText("opencode: the session", r.session, "ses_d8bb6e1fdffed3lgIgX9EqS07m");
    AiReadLine(oc, &r, OC_REPLY);
    ExpectText("opencode: the reply", r.reply, "{\"tier\":\"heavy\",\"reason\":\"because\"}");
    AiReadLine(oc, &r, OC_SHELL);
    ExpectText("opencode: a command", r.command, "printf 'a\nb\n' | while read l; do echo \"<$l>\"; done");
    AiReadLine(oc, &r, OC_REFUSED);
    ExpectText("opencode: a refused command didn't run", r.command, NULL);
    AiReadLine(oc, &r, "{\"type\":\"tool_use\",\"part\":{\"tool\":\"shell\",\"state\":{\"status\":\"error\",\"input\":{\"command\":\"sleep 9\"}}}}");
    ExpectText("opencode: one that was refused or broken off", r.commandFailed, "sleep 9");
    AiReadLine(oc, &r, "{\"type\":\"retry\",\"attempt\":2,\"error\":{\"type\":\"provider.transport\",\"message\":\"ECONNREFUSED: Unable to connect.\"}}");
    Expect("opencode: a retry is a notice", r.notice && r.noticeKind == AI_ERROR_CONNECTION && !r.error);
    AiReadLine(oc, &r, OC_WRITE_DENIED);
    Expect("opencode: a denied write changed nothing", r.changeCount == 0);
    AiReadLine(oc, &r, "{\"type\":\"tool_use\",\"part\":{\"tool\":\"edit\",\"state\":{\"status\":\"completed\",\"input\":{\"path\":\"/r/a.map\"}}}}");
    ExpectText("opencode: an edit", r.changeCount == 1 ? r.changes[0].path : NULL, "/r/a.map");
    AiReportFree(&r);
}

static void TestErrors(const AiProgram *oc, const AiProgram *cx)
{
    static const struct { const char *what, *line, *text; AiErrorKind kind; bool codex; } ERRORS[] = {
        { "codex 401", CX_401, "invalid api key", AI_ERROR_LOGIN, true },
        { "codex 402", CX_402, "insufficient credits", AI_ERROR_LIMIT, true },
        { "codex 429", CX_429, "429 Too Many Requests", AI_ERROR_LIMIT, true },
        { "codex 400", CX_400, "maximum context length", AI_ERROR_OTHER, true },
        { "opencode 401", OC_401, "invalid api key", AI_ERROR_LOGIN, false },
        { "opencode 402", OC_402, "insufficient credits", AI_ERROR_LIMIT, false },
        { "opencode 429", OC_429, "Rate limit reached", AI_ERROR_LIMIT, false },
        { "codex, no connection", "{\"type\":\"turn.failed\",\"error\":{\"message\":\"stream disconnected before completion: error sending request\"}}", "stream disconnected", AI_ERROR_CONNECTION, true },
        { "codex, a server's JSON", CX_400, "This model's maximum", AI_ERROR_OTHER, true },
        { "codex, no such model", "{\"type\":\"turn.failed\",\"error\":{\"message\":\"The model `x` does not exist or you do not have access to it.\"}}", "`x`", AI_ERROR_MODEL, true },
        { "opencode, no such model", "{\"type\":\"error\",\"error\":{\"type\":\"provider.no-route\",\"message\":\"Model unavailable: stub/nope\"}}", "stub/nope", AI_ERROR_MODEL, false },
        { "opencode, no model", "{\"type\":\"error\",\"error\":{\"type\":\"provider.no-route\",\"message\":\"No model is available for session s\"}}", "No model", AI_ERROR_MODEL, false },
        { "opencode 400", OC_400, "maximum context length", AI_ERROR_OTHER, false },
    };
    for (size_t i = 0; i < sizeof(ERRORS) / sizeof(ERRORS[0]); i++) {
        AiReport r = { 0 };
        AiReadLine(ERRORS[i].codex ? cx : oc, &r, ERRORS[i].line);
        Expect(ERRORS[i].what, r.error && strstr(r.error, ERRORS[i].text) && r.errorKind == ERRORS[i].kind);
        AiReportFree(&r);
    }
    // Lines that aren't events
    static const char *const JUNK[] = { "", "not JSON", "[1,2]", "{", "{\"type\":", "{\"type\":\"text\"}", "{\"type\":\"turn.failed\"}",
                                        "{\"type\":\"error\",\"error\":null}", "{\"type\":\"item.started\",\"item\":{\"type\":\"file_change\",\"changes\":{}}}" };
    AiReport r = { 0 };
    for (size_t i = 0; i < sizeof(JUNK) / sizeof(JUNK[0]); i++) { AiReadLine(oc, &r, JUNK[i]); AiReadLine(cx, &r, JUNK[i]); }
    Expect("lines that are no events say nothing", !r.session && !r.reply && !r.error && !r.command && !r.changeCount);
    AiReportFree(&r);
}

static void Touch(const char *root, const char *name)
{
    char *path = NULL;
    FILE *f = asprintf(&path, "%s/%s", root, name) < 0 ? NULL : fopen(path, "wb");
    if (!f || fclose(f) != 0) exit(1);
    free(path);
}

// The file name of a path the prompt functions returned (which is freed), after `root`
static void ExpectFile(const char *what, char *path, const char *root, const char *want)
{
    size_t n = strlen(root);
    ExpectText(what, path && strncmp(path, root, n) == 0 && path[n] == '/' ? path + n + 1 : path, want);
    free(path);
}

static void TestPrompts(const AiProgram *oc, const AiProgram *cx, const char *root)
{
    static const char *const FOLDERS[] = { "prompts", "prompts/opencode" };
    for (int i = 0; i < 2; i++) {
        char *path = NULL;
        if (asprintf(&path, "%s/%s", root, FOLDERS[i]) < 0) exit(1);
        mkdir(path, 0755);
        free(path);
    }
    char *classifier = NULL;        // (of an earlier run)
    if (asprintf(&classifier, "%s/prompts/opencode/classifier.md", root) < 0) exit(1);
    remove(classifier);
    free(classifier);
    Touch(root, "prompts/opencode/MODEL.md");
    Touch(root, "prompts/opencode/qwen.md");
    Touch(root, "prompts/opencode/qwen3.md");
    Touch(root, "prompts/opencode/notes.txt");
    ExpectFile("the program's prompt", AiPromptFile(oc, root), root, "prompts/opencode/MODEL.md");
    ExpectFile("a program without one", AiPromptFile(cx, root), root, NULL);
    ExpectFile("the longest family wins, after the last '/'", AiFamilyFile(oc, root, "openrouter/ollama/Qwen3-coder"), root, "prompts/opencode/qwen3.md");
    ExpectFile("a shorter family", AiFamilyFile(oc, root, "qwen2.5"), root, "prompts/opencode/qwen.md");
    ExpectFile("the provider's name doesn't count", AiFamilyFile(oc, root, "qwen/kimi"), root, NULL);
    ExpectFile("a model called like the file of the program", AiFamilyFile(oc, root, "x/model"), root, NULL);
    ExpectFile("another kind of file", AiFamilyFile(oc, root, "notes"), root, NULL);
    ExpectFile("no model", AiFamilyFile(oc, root, ""), root, NULL);
    ExpectFile("no folder", AiFamilyFile(cx, root, "qwen3"), root, NULL);
    ExpectFile("the shared classifier prompt", AiClassifierFile(oc, root), root, "tools/classifier-prompt.md");
    Touch(root, "prompts/opencode/classifier.md");
    ExpectFile("the program's own classifier prompt", AiClassifierFile(oc, root), root, "prompts/opencode/classifier.md");
    ExpectFile("which is no family", AiFamilyFile(oc, root, "classifier-1"), root, NULL);
}

static void ExpectString(const char *what, const char *json, const char *want)
{
    char *got = AiJsonString(json);
    ExpectText(what, got, want);
    free(got);
}

static void TestJson(void)
{
    static const char TEXT[] = " { \"a\\\"b\" : 1, \"s\":\"x}\\\"],\", \"o\": { \"s\": \"inner\" }, \"l\" : [ 1, [2, 3], {\"k\":\"]\"}, \"e\" ] , \"z\":null } ";
    ExpectString("a member behind strings with brackets and quotes", AiJsonMember(AiJsonMember(TEXT, "o"), "s"), "inner");
    ExpectString("the outer member of the same name", AiJsonMember(TEXT, "s"), "x}\"],");
    Expect("no such member", !AiJsonMember(TEXT, "k") && !AiJsonMember(TEXT, "") && !AiJsonMember("[1]", "a") && !AiJsonMember(NULL, "a"));
    const char *list = AiJsonMember(TEXT, "l"), *e = NULL;
    int count = 0;
    while ((e = AiJsonElement(&list))) {
        count++;
        if (count == 3) Expect("an element that is an object", AiJsonIs(AiJsonMember(e, "k"), "]"));
        if (count == 4) Expect("an element that is a string", AiJsonIs(e, "e"));
    }
    Expect("four elements", count == 4);
    list = "[ ]";
    Expect("an empty array", !AiJsonElement(&list));
    list = "[1, [2";
    Expect("an array that is cut off ends", AiJsonElement(&list) && AiJsonElement(&list) && !AiJsonElement(&list));
    list = "{}";
    Expect("not an array", !AiJsonElement(&list));
    ExpectString("every escape", "\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"", "\"\\/\b\f\n\r\t");
    ExpectString("\\u: one, two, three and four bytes", "\"\\u0041\\u00e9\\u20AC\\ud83d\\uDE00\"", "A\303\251\342\202\254\360\237\230\200");
    ExpectString("\\u0000 can't end the string", "\"a\\u0000b\"", "a b");
    ExpectString("a broken \\u", "\"\\u12g4\"", NULL);
    ExpectString("a string that doesn't end", "\"abc", NULL);
    ExpectString("one that ends in a backslash", "\"abc\\", NULL);
    ExpectString("not a string", "12", NULL);
    ExpectString("the empty string", "\"\"", "");
    Expect("AiJsonIs needs the whole string", AiJsonIs("\"fast\"", "fast") && !AiJsonIs("\"faster\"", "fast") && !AiJsonIs(NULL, "fast"));
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: aiprogram <folder to write in>\n"); return 2; }
    const AiProgram *cl = AiByName("claude"), *oc = AiByName("opencode"), *cx = AiByName("codex");
    if (!cl || !oc || !cx) { printf("FAIL the table\n"); return 1; }
    Expect("claude is the coordinator's, the others the runner's", !cl->runner && oc->runner && cx->runner);
    Expect("only claude has models of its own here", cl->tierModels[0] && cl->tierModels[2] && !oc->tierModels[0] && !cx->tierModels[1]);
    TestProgram(argv[1]);
    TestArgs(cl, oc, cx);
    TestServers(oc, cx, argv[1]);
    TestCodex(cx);
    TestOpencode(oc);
    TestErrors(oc, cx);
    TestPrompts(oc, cx, argv[1]);
    TestJson();
    printf(fails ? "%d check%s failed\n" : "all checks passed\n", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
