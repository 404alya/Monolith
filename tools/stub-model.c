// tools/stub-model.c -> build/tools/stub-model: a stand-in for an AI model. A small server on 127.0.0.1 that
// speaks the OpenAI-compatible protocol (chat completions and responses) and answers from a script, so an AI
// program can be tested without a real model: no cost, no network, the same answers every time. It records
// every request it gets. It never runs anything itself.
// Reference: docs/code/stub-model.md

#include "tool.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <netinet/in.h>
#include <signal.h>
#include <strings.h>
#include <sys/socket.h>

#define REQUEST_MAX (64u * 1024u * 1024u)   // a request larger than this is refused (413)

// #region The script

// One answer of the model: what one step of a section does
typedef struct {
    char *kind;     // text, shell, tool, custom, error, hang, drop
    char *name;     // tool, custom: the tool's name; error: the HTTP status; hang: the seconds
    char *body;     // text: the reply; shell: the command; tool: its arguments (JSON); custom: its input (free text); error: the message
} Step;

// The steps for the sessions whose request holds `match` ("*": any)
typedef struct {
    char *match;
    char *plain;    // the answer to a request that offers no tools (a title, a classifier run); NULL: "stand-in"
    Step *items;
    size_t count, capacity;
} Section;

typedef struct { Section *items; size_t count, capacity; } Script;

// The next word of *p as a heap string; *p moves behind it and the blanks after it
static char *TakeWord(const char **p)
{
    const char *s = *p;
    size_t n = strcspn(s, " \t");
    char *word = strndup(s, n);
    *p = s + n + strspn(s + n, " \t");
    return word;
}

// text's "\n" and "\\" written out (so one script line can hold a reply of several lines)
static char *Unescape(const char *text)
{
    char *out = malloc(strlen(text) + 1), *w = out;
    if (!out) ToolDie(1, "out of memory");
    for (const char *p = text; *p; p++) {
        if (*p == '\\' && p[1] == 'n') { *w++ = '\n'; p++; }
        else if (*p == '\\' && p[1] == '\\') { *w++ = '\\'; p++; }
        else *w++ = *p;
    }
    *w = 0;
    return out;
}

// Reads the script (docs/code/stub-model.md); a line it doesn't know ends the program with its number
static Script ReadScript(const char *path)
{
    Script script = {0};
    Nob_String_Builder sb = {0};
    if (!nob_read_entire_file(path, &sb)) exit(1);
    nob_sb_append_null(&sb);
    int number = 0;
    for (char *line = sb.items, *next; line; line = next) {
        if ((next = strchr(line, '\n'))) *next++ = 0;
        number++;
        const char *p = line + strspn(line, " \t");
        if (!*p || *p == '#') continue;
        char *kind = TakeWord(&p);
        if (strcmp(kind, "when") == 0) {
            if (!*p) ToolDie(2, "%s:%d: 'when' needs a text (or *)", path, number);
            Section s = { .match = strdup(p) };
            nob_da_append(&script, s);
            free(kind);
            continue;
        }
        if (!script.count) ToolDie(2, "%s:%d: a step before the first 'when'", path, number);
        Section *s = &script.items[script.count - 1];
        if (strcmp(kind, "plain") == 0) { free(s->plain); s->plain = Unescape(p); free(kind); continue; }
        Step step = { .kind = kind };
        if (strcmp(kind, "text") == 0) step.body = Unescape(p);
        else if (strcmp(kind, "shell") == 0) step.body = strdup(p);
        else if (strcmp(kind, "tool") == 0 || strcmp(kind, "custom") == 0 || strcmp(kind, "error") == 0 || strcmp(kind, "hang") == 0) {
            step.name = TakeWord(&p);
            step.body = strdup(p);
        } else if (strcmp(kind, "drop") == 0) step.body = strdup("");
        else ToolDie(2, "%s:%d: unknown step '%s'", path, number, kind);
        nob_da_append(s, step);
    }
    nob_sb_free(sb);
    if (!script.count) ToolDie(2, "%s: no 'when' section", path);
    return script;
}

// #endregion

// #region Reading JSON (only what a request needs: skip values, find keys, walk arrays)

static const char *Ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++; return p; }

// Behind the string that starts at p (a '"'); NULL when it doesn't end
static const char *SkipString(const char *p)
{
    for (p++; *p && *p != '"'; p++) if (*p == '\\' && p[1]) p++;
    return *p ? p + 1 : NULL;
}

// Behind the value that starts at p; NULL when the text ends inside it
static const char *SkipValue(const char *p)
{
    p = Ws(p);
    if (*p == '"') return SkipString(p);
    if (*p != '{' && *p != '[') { p += strcspn(p, ",]} \t\r\n"); return p; }
    int depth = 0;
    while (*p) {
        if (*p == '"') { if (!(p = SkipString(p))) return NULL; continue; }
        if (*p == '{' || *p == '[') depth++;
        if (*p == '}' || *p == ']') if (--depth == 0) return p + 1;
        p++;
    }
    return NULL;
}

// The value of `key` in the object at p (NULL: no such key, or p is no object)
static const char *Member(const char *p, const char *key)
{
    if (!p) return NULL;
    p = Ws(p);
    if (*p != '{') return NULL;
    size_t n = strlen(key);
    for (p = Ws(p + 1); *p == '"'; p = Ws(p + 1)) {
        const char *name = p + 1, *end = SkipString(p);
        if (!end) return NULL;
        p = Ws(end);
        if (*p != ':') return NULL;
        const char *value = Ws(p + 1);
        if ((size_t)(end - 1 - name) == n && strncmp(name, key, n) == 0) return value;
        if (!(p = SkipValue(value))) return NULL;
        p = Ws(p);
        if (*p != ',') return NULL;
    }
    return NULL;
}

// The next element of an array: *p is the array's start at first, then what the last call left (NULL: no more)
static const char *Element(const char **p)
{
    const char *s = *p;
    if (!s) return NULL;
    s = Ws(s);
    if (*s != '[' && *s != ',') return NULL;
    s = Ws(s + 1);
    if (!*s || *s == ']') return NULL;
    const char *end = SkipValue(s);
    *p = end ? Ws(end) : NULL;
    return s;
}

// The value at p is the string `text`
static bool IsText(const char *p, const char *text)
{
    size_t n = strlen(text);
    return p && *p == '"' && strncmp(p + 1, text, n) == 0 && p[1 + n] == '"';
}

static void PutJson(Nob_String_Builder *sb, const char *s)
{
    nob_da_append(sb, '"');
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') { nob_da_append(sb, '\\'); nob_da_append(sb, *s); }
        else if (ch == '\n') nob_sb_append_cstr(sb, "\\n");
        else if (ch < 0x20) nob_sb_appendf(sb, "\\u%04x", ch);
        else nob_da_append(sb, *s);
    }
    nob_da_append(sb, '"');
}

// #endregion

// #region Choosing the answer

// How many answers the model has given so far in this conversation: each assistant message (chat) or each
// tool call / assistant message item (responses) was one step. A resumed session goes on where it was.
static size_t StepsTaken(const char *body, bool chat)
{
    const char *list = Member(body, chat ? "messages" : "input");
    size_t n = 0;
    if (!list || *Ws(list) != '[') return 0;
    for (const char *e; (e = Element(&list)); ) {
        const char *type = Member(e, "type");
        if (IsText(Member(e, "role"), "assistant")) n++;
        else if (!chat && (IsText(type, "function_call") || IsText(type, "custom_tool_call") || IsText(type, "local_shell_call"))) n++;
    }
    return n;
}

// The name of the tool at e, in either protocol's form (NULL: it has none)
static const char *ToolName(const char *e)
{
    const char *name = Member(e, "name");
    return name ? name : Member(Member(e, "function"), "name");
}

// The shell tool this program offers, and the name of the argument that holds the command. Both NULL: none.
static void ShellTool(const char *body, const char **tool, const char **arg)
{
    static const char *const KNOWN[][2] = { { "bash", "command" }, { "exec_command", "cmd" }, { "shell_command", "command" }, { "shell", "command" } };
    *tool = *arg = NULL;
    for (size_t k = 0; k < NOB_ARRAY_LEN(KNOWN); k++) {
        const char *list = Member(body, "tools");
        for (const char *e; (e = Element(&list)); )
            if (IsText(ToolName(e), KNOWN[k][0])) { *tool = KNOWN[k][0]; *arg = KNOWN[k][1]; return; }
    }
}

// Codex's "code mode", which its real models use: the tools come as an item of the conversation, and the one
// the model calls, `exec`, runs JavaScript that calls the others
static bool CodeMode(const char *body)
{
    const char *list = Member(body, "input");
    if (!list || *Ws(list) != '[') return false;
    for (const char *e; (e = Element(&list)); )
        if (IsText(Member(e, "type"), "additional_tools")) return true;
    return false;
}

static bool OffersTools(const char *body)
{
    const char *list = Member(body, "tools");
    return (list && Element(&list)) || CodeMode(body);
}

// #endregion

// #region Answering

static void SendAll(int fd, const char *data, size_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, data, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;                     // the program hung up: nothing left to do
        data += w;
        n -= (size_t)w;
    }
}

static void SendReply(int fd, const char *status, const char *type, const Nob_String_Builder *body)
{
    Nob_String_Builder head = {0};
    nob_sb_appendf(&head, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", status, type, body->count);
    SendAll(fd, head.items, head.count);
    SendAll(fd, body->items, body->count);
    nob_sb_free(head);
}

static void SendError(int fd, const char *status, const char *message)
{
    Nob_String_Builder b = {0};
    nob_sb_append_cstr(&b, "{\"error\":{\"message\":");
    PutJson(&b, message);
    nob_sb_append_cstr(&b, ",\"type\":\"stub_error\",\"code\":null}}");
    SendReply(fd, status, "application/json", &b);
    nob_sb_free(b);
}

// A chat-completions answer: tool == NULL is the text `content`, else a call of tool with the JSON text `content`
static void PutChat(Nob_String_Builder *b, bool stream, int id, const char *tool, const char *content)
{
    const char *usage = "\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":10,\"total_tokens\":20}";
    Nob_String_Builder msg = {0};
    nob_sb_append_cstr(&msg, "{\"role\":\"assistant\",");
    if (tool) {
        nob_sb_appendf(&msg, "\"content\":null,\"tool_calls\":[{\"index\":0,\"id\":\"call_%d\",\"type\":\"function\",\"function\":{\"name\":", id);
        PutJson(&msg, tool);
        nob_sb_append_cstr(&msg, ",\"arguments\":");
    } else nob_sb_append_cstr(&msg, "\"content\":");
    PutJson(&msg, content);
    nob_sb_append_cstr(&msg, tool ? "}}]}" : "}");
    nob_sb_append_null(&msg);
    const char *finish = tool ? "tool_calls" : "stop";
    if (stream) {
        const char *head = "\"object\":\"chat.completion.chunk\",\"created\":1,\"model\":\"stub\"";
        nob_sb_appendf(b, "data: {\"id\":\"chat_%d\",%s,\"choices\":[{\"index\":0,\"delta\":%s,\"finish_reason\":null}]}\n\n", id, head, msg.items);
        nob_sb_appendf(b, "data: {\"id\":\"chat_%d\",%s,\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"%s\"}],%s}\n\ndata: [DONE]\n\n", id, head, finish, usage);
    } else {
        nob_sb_appendf(b, "{\"id\":\"chat_%d\",\"object\":\"chat.completion\",\"created\":1,\"model\":\"stub\",\"choices\":[{\"index\":0,\"message\":%s,"
                          "\"finish_reason\":\"%s\"}],%s}", id, msg.items, finish, usage);
    }
    nob_sb_free(msg);
}

// One server-sent event of the responses protocol
static void PutEvent(Nob_String_Builder *b, const char *type, const char *rest)
{
    nob_sb_appendf(b, "event: %s\ndata: {\"type\":\"%s\",%s}\n\n", type, type, rest);
}

// A responses answer (tool and content as in PutChat; custom: a tool that takes free text, not JSON)
static void PutResponse(Nob_String_Builder *b, bool stream, int id, const char *tool, bool custom, const char *content)
{
    Nob_String_Builder item = {0}, rest = {0};
    if (tool) {
        nob_sb_appendf(&item, "{\"type\":\"%s\",\"id\":\"%s_%d\",\"call_id\":\"call_%d\",\"status\":\"completed\",\"name\":",
                       custom ? "custom_tool_call" : "function_call", custom ? "ctc" : "fc", id, id);
        // "space.name": a tool inside a namespace (how Codex groups its agent tools)
        const char *dot = strchr(tool, '.');
        PutJson(&item, dot ? dot + 1 : tool);
        if (dot) nob_sb_appendf(&item, ",\"namespace\":\"%.*s\"", (int)(dot - tool), tool);
        nob_sb_append_cstr(&item, custom ? ",\"input\":" : ",\"arguments\":");
        PutJson(&item, content);
        nob_sb_append_cstr(&item, "}");
    } else {
        nob_sb_appendf(&item, "{\"type\":\"message\",\"id\":\"msg_%d\",\"status\":\"completed\",\"role\":\"assistant\",\"content\":[{\"type\":\"output_text\",\"annotations\":[],\"text\":", id);
        PutJson(&item, content);
        nob_sb_append_cstr(&item, "}]}");
    }
    nob_sb_append_null(&item);
    nob_sb_appendf(&rest, "{\"id\":\"resp_%d\",\"object\":\"response\",\"created_at\":1,\"status\":\"completed\",\"model\":\"stub\",\"output\":[%s],"
                          "\"usage\":{\"input_tokens\":10,\"input_tokens_details\":{\"cached_tokens\":0},\"output_tokens\":10,"
                          "\"output_tokens_details\":{\"reasoning_tokens\":0},\"total_tokens\":20}}", id, item.items);
    nob_sb_append_null(&rest);
    if (!stream) nob_sb_append_cstr(b, rest.items);
    else {
        PutEvent(b, "response.created", nob_temp_sprintf("\"response\":{\"id\":\"resp_%d\",\"object\":\"response\",\"created_at\":1,\"status\":\"in_progress\",\"model\":\"stub\",\"output\":[]}", id));
        // (these quote the script's text: built on the heap, not in nob's temporary buffer)
        nob_sb_appendf(b, "event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"output_index\":0,\"item\":%s}\n\n", item.items);
        nob_sb_appendf(b, "event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":%s}\n\n", rest.items);
    }
    nob_sb_free(item);
    nob_sb_free(rest);
}

// Picks the section and step for a request and answers it
static void Answer(int fd, const Script *script, const char *body, bool chat, int id)
{
    const Section *s = NULL;
    for (size_t i = 0; i < script->count && !s; i++)
        if (strcmp(script->items[i].match, "*") == 0 || strstr(body, script->items[i].match)) s = &script->items[i];
    if (!s) { SendError(fd, "400 Bad Request", "stub-model: no 'when' section matches this request"); return; }

    const char *tool = NULL, *content = NULL;
    bool custom = false;
    Nob_String_Builder args = {0};
    size_t taken = StepsTaken(body, chat);
    const char *outcome = "text";
    if (!OffersTools(body)) { content = s->plain ? s->plain : "stand-in"; outcome = "plain"; }
    else if (taken >= s->count) { content = "stub-model: the script has no more steps"; outcome = "past the end"; }
    else {
        const Step *step = &s->items[taken];
        outcome = step->kind;
        if (strcmp(step->kind, "drop") == 0) { ToolSay("#%d when %s, step %zu: drop", id, s->match, taken + 1); return; }
        if (strcmp(step->kind, "hang") == 0) {
            ToolSay("#%d when %s, step %zu: hang %s s", id, s->match, taken + 1, step->name);
            fflush(stdout);
            sleep((unsigned)atoi(step->name));
            return;
        }
        if (strcmp(step->kind, "error") == 0) {
            ToolSay("#%d when %s, step %zu: error %s", id, s->match, taken + 1, step->name);
            SendError(fd, nob_temp_sprintf("%s Error", step->name), step->body);
            return;
        }
        content = step->body;
        if (strcmp(step->kind, "tool") == 0) {
            tool = step->name;
            // {session}: the number after the last "session ID " in the conversation (Codex's open shells)
            const char *mark = strstr(content, "{session}"), *last = NULL;
            for (const char *p = body; (p = strstr(p, "session ID ")); p++) if (isdigit((unsigned char)p[11])) last = p + 11;
            if (mark && last) {
                nob_sb_appendf(&args, "%.*s%.*s%s", (int)(mark - content), content, (int)strspn(last, "0123456789"), last, mark + 9);
                nob_sb_append_null(&args);
                content = args.items;
            }
        }
        else if (strcmp(step->kind, "custom") == 0) { tool = step->name; custom = true; }
        else if (strcmp(step->kind, "shell") == 0) {
            const char *arg;
            ShellTool(body, &tool, &arg);
            bool code = !tool && CodeMode(body);
            if (code) {
                tool = "functions.exec";
                arg = "cmd";
                custom = true;
                nob_sb_append_cstr(&args, "text(JSON.stringify(await tools.exec_command(");
            }
            if (!tool) { SendError(fd, "400 Bad Request", "stub-model: the program offers no shell tool this server knows"); return; }
            nob_sb_append_cstr(&args, "{");
            PutJson(&args, arg);
            nob_sb_append_cstr(&args, ":");
            PutJson(&args, step->body);
            if (strcmp(tool, "bash") == 0) nob_sb_append_cstr(&args, ",\"description\":\"a scripted command\"");
            nob_sb_append_cstr(&args, code ? "})));" : "}");
            nob_sb_append_null(&args);
            content = args.items;
        }
    }
    ToolSay("#%d when %s, step %zu: %s%s%s", id, s->match, taken + 1, outcome, tool ? " " : "", tool ? tool : "");

    const char *flag = Member(body, "stream");
    bool stream = flag && strncmp(flag, "true", 4) == 0;
    Nob_String_Builder out = {0};
    if (chat) PutChat(&out, stream, id, tool, content);
    else PutResponse(&out, stream, id, tool, custom, content);
    SendReply(fd, "200 OK", stream ? "text/event-stream" : "application/json", &out);
    nob_sb_free(out);
    nob_sb_free(args);
}

// #endregion

// #region The server

// Writes the request body to <dir>/<nnnn>.json; its number (the same for every process: O_EXCL picks it)
static int Record(const char *dir, const char *body, size_t size)
{
    for (int id = 1; id < 100000; id++) {
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/%04d.json", dir, id);
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd < 0 && errno == EEXIST) continue;
        if (fd < 0) ToolDie(1, "%s: %s", path, strerror(errno));
        SendAll(fd, body, size);
        if (close(fd) != 0) ToolErr("%s: %s", path, strerror(errno));
        return id;
    }
    ToolDie(1, "%s: too many requests", dir);
    return 0;
}

// The value of a header in the head (which ends at its blank line), or NULL
static const char *Header(const char *head, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = strstr(head, "\r\n"); p && strncmp(p, "\r\n\r\n", 4) != 0; p = strstr(p + 2, "\r\n"))
        if (strncasecmp(p + 2, name, n) == 0 && p[2 + n] == ':') return p + 3 + n + strspn(p + 3 + n, " ");
    return NULL;
}

// One connection, one request (a child process of its own, so a hanging step holds up nobody else)
static void Serve(int fd, const Script *script, const char *dir)
{
    Nob_String_Builder in = {0};
    size_t headSize = 0, size = 0;
    char buf[65536];
    while (!headSize || in.count - headSize < size) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return;
        nob_sb_append_buf(&in, buf, (size_t)r);
        if (headSize) continue;
        char *end = memmem(in.items, in.count, "\r\n\r\n", 4);
        if (!end) continue;
        headSize = (size_t)(end - in.items) + 4;
        char *head = strndup(in.items, headSize);
        const char *length = Header(head, "Content-Length");
        size = length ? strtoul(length, NULL, 10) : 0;
        const char *encoding = Header(head, "Transfer-Encoding");
        if (encoding && strncasecmp(encoding, "chunked", 7) == 0) { SendError(fd, "411 Length Required", "stub-model: chunked requests are not read"); return; }
        if (size > REQUEST_MAX) { SendError(fd, "413 Content Too Large", "stub-model: request too large"); return; }
        const char *expect = Header(head, "Expect");
        if (expect && strncasecmp(expect, "100-continue", 12) == 0) SendAll(fd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
        free(head);
    }
    nob_sb_append_null(&in);
    const char *body = in.items + headSize;
    char method[16] = "", path[256] = "";
    sscanf(in.items, "%15s %255s", method, path);
    char *query = strchr(path, '?');
    if (query) *query = 0;
    size_t n = strlen(path);
    bool chat = n >= 17 && strcmp(path + n - 17, "/chat/completions") == 0;
    bool responses = n >= 10 && strcmp(path + n - 10, "/responses") == 0;
    if (strcmp(method, "POST") == 0 && (chat || responses)) Answer(fd, script, body, chat, Record(dir, body, size));
    else if (strcmp(method, "GET") == 0 && n >= 7 && strcmp(path + n - 7, "/models") == 0) {
        Nob_String_Builder b = {0};
        nob_sb_append_cstr(&b, "{\"object\":\"list\",\"data\":[{\"id\":\"stub\",\"object\":\"model\",\"created\":1,\"owned_by\":\"stub\"}]}");
        SendReply(fd, "200 OK", "application/json", &b);
        nob_sb_free(b);
    } else {
        ToolSay("not answered: %s %s", method, path);
        SendError(fd, "404 Not Found", "stub-model: unknown address");
    }
    nob_sb_free(in);
}

static void Usage(FILE *out)
{
    fprintf(out, "usage: stub-model --script <file> --log <folder> [--port <n>] [--port-file <file>]\n"
                 "Answers OpenAI-compatible requests on 127.0.0.1 from a script until it is killed;\n"
                 "every request body goes to <folder>/<nnnn>.json. Port 0 (the default): any free one.\n");
}

int main(int argc, char **argv)
{
    ToolInit(argv, "stub-model", "stub-model");
    const char *scriptPath = NULL, *dir = NULL, *portFile = NULL;
    int port = 0;
    for (int i = 1; i < argc; i += 2) {
        if (strcmp(argv[i], "--help") == 0) { Usage(stdout); return 0; }
        const char *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (value && strcmp(argv[i], "--script") == 0) scriptPath = value;
        else if (value && strcmp(argv[i], "--log") == 0) dir = value;
        else if (value && strcmp(argv[i], "--port-file") == 0) portFile = value;
        else if (value && strcmp(argv[i], "--port") == 0) port = atoi(value);
        else { Usage(stderr); return 2; }
    }
    if (!scriptPath || !dir || port < 0 || port > 65535) { Usage(stderr); return 2; }
    Script script = ReadScript(scriptPath);
    if (!ToolMkdirP(dir)) return 1;

    int server = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), on = 1;
    if (server < 0) ToolDie(1, "socket: %s", strerror(errno));
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t atSize = sizeof at;
    if (bind(server, (struct sockaddr *)&at, sizeof at) != 0 || listen(server, 64) != 0 || getsockname(server, (struct sockaddr *)&at, &atSize) != 0)
        ToolDie(1, "port %d: %s", port, strerror(errno));
    port = ntohs(at.sin_port);
    // (written under another name first: a test that waits for the file never reads half of it)
    if (portFile) {
        char *part = strdup(nob_temp_sprintf("%s.part", portFile));
        const char *text = nob_temp_sprintf("%d\n", port);
        if (!nob_write_entire_file(part, text, strlen(text)) || rename(part, portFile) != 0) ToolDie(1, "%s: %s", portFile, strerror(errno));
        free(part);
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    ToolSay("listening on http://127.0.0.1:%d/v1 (pid %ld)", port, (long)getpid());

    signal(SIGCHLD, SIG_IGN);       // the children are reaped by the system
    signal(SIGPIPE, SIG_IGN);       // a program that hangs up is no reason to end
    for (;;) {
        int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) { if (errno == EINTR || errno == ECONNABORTED) continue; ToolDie(1, "accept: %s", strerror(errno)); }
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            close(server);
            Serve(fd, &script, dir);
            shutdown(fd, SHUT_RDWR);
            close(fd);
            fflush(stdout);
            _exit(0);
        }
        if (pid < 0) ToolErr("fork: %s", strerror(errno));
        close(fd);
    }
}

// #endregion
