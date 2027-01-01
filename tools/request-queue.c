// tools/request-queue.c -> build/tools/request-queue: the request queue on disk (requests/<id>/state and
// friends), for the coordinator session. Its output is byte for byte that of the old request-queue.sh, and
// the claim fingerprint's bytes too (sha1sum and git run exactly as the script ran them). Never deletes:
// every file is written into <file>.tmp and renamed over the old one. The one exception is a request's own work
// copy (docs/request-queue.md section 4b), which goes when the request ends.
// Reference: docs/code/request-queue.md

#define TOOL_SHARED "src/aiprogram.c", "src/aiprogram.h", "tools/mapsize.h", "src/shotcheck.h",
#include "tool.h"
#include "../src/aiprogram.c"
#include "../src/shotcheck.h"
#include "mapsize.h"

#include <dirent.h>
#include <fnmatch.h>
#include <locale.h>
#include <strings.h>
#include <sys/file.h>
#include <wchar.h>

// #region State: the folders, small file helpers

// The requests folder (no trailing slash) and its .coordinator/ folder, set in main().
static char *gDir;
static char *gCo;

// `[[ -f path ]]`: a regular file (following symlinks).
static bool IsFile(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// `[[ -d path ]]`: a directory (following symlinks).
static bool IsDir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// `[[ -s path ]]`: exists and is not empty.
static bool IsNonEmpty(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && st.st_size > 0;
}

// Reads a whole file into sb (appending), silently: false when it can't be read. (nob_read_entire_file
// prints an "[ERROR]" line for a missing file; the script's reads were quiet, `2>/dev/null` or tested first.)
static bool ReadFile(const char *path, Nob_String_Builder *sb)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) nob_sb_append_buf(sb, buf, n);
    bool ok = !ferror(f);
    if (fclose(f) != 0) ToolErr("closing %s: %s", path, strerror(errno));
    return ok;
}

// Writes `len` bytes to `path` (`> path`, or `>> path` with `append`). Prints the reason and returns false
// when the file can't be written (the script's shell printed its own error and went on, as callers do here).
static bool WriteFile(const char *path, const char *data, size_t len, bool append)
{
    FILE *f = fopen(path, append ? "ab" : "wb");
    if (!f) {
        ToolErr("%s: %s", path, strerror(errno));
        return false;
    }
    bool ok = fwrite(data, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    if (!ok) ToolErr("%s: write failed", path);
    return ok;
}

// The script's `cmd > path.tmp && mv -f path.tmp path`: writes the whole text into <path>.tmp and renames it
// over <path>, so a reader never sees half a file and nothing is ever deleted.
static void WriteByRename(const char *path, const char *data, size_t len)
{
    char *tmp = strdup(nob_temp_sprintf("%s.tmp", path));
    if (WriteFile(tmp, data, len, false) && rename(tmp, path) != 0) {
        ToolErr("mv: cannot move '%s' to '%s': %s", tmp, path, strerror(errno));
    }
    free(tmp);
}

// "$(head -n1 file)": the file's first line without its newline, as a heap string ("" when unreadable).
static char *FirstLine(const char *path)
{
    Nob_String_Builder sb = {0};
    if (!ReadFile(path, &sb)) sb.count = 0;  // unreadable: an empty line
    size_t n = 0;
    while (n < sb.count && sb.items[n] != '\n') n++;
    sb.count = n;
    nob_sb_append_null(&sb);
    return sb.items;
}

// strftime of the local time into a heap string.
static char *LocalTime(const char *fmt, struct timespec ts)
{
    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);
    char buf[64];
    strftime(buf, sizeof buf, fmt, &tm);
    return strdup(buf);
}

// Now: `date '+%Y-%m-%dT%H:%M:%S'`, the time in the state file. Heap string.
static char *Now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return LocalTime("%Y-%m-%dT%H:%M:%S", ts);
}

// Log: appends "<YYYY-MM-DD HH:MM:SS.mmm> <text>" to .coordinator/log (`date '+%Y-%m-%d %H:%M:%S.%3N'`: the
// milliseconds are cut, not rounded). The tests read the run intervals from these timestamps.
NOB_PRINTF_FORMAT(1, 2) static void Log(const char *fmt, ...)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    char *stamp = LocalTime("%Y-%m-%d %H:%M:%S", ts);
    Nob_String_Builder line = {0};
    nob_sb_appendf(&line, "%s.%03ld ", stamp, ts.tv_nsec / 1000000L);
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    // nob_sb_appendf takes no va_list: format into a heap string first
    char *text = NULL;
    if (vasprintf(&text, fmt, arg_ptr) < 0) text = NULL;
    va_end(arg_ptr);
    nob_sb_append_cstr(&line, text ? text : "");
    nob_da_append(&line, '\n');
    WriteFile(nob_temp_sprintf("%s/log", gCo), line.items, line.count, true);
    free(text);
    free(stamp);
    nob_sb_free(line);
}

// Final: done, failed and cancelled are the end states (a bundle in one is not "open").
static bool Final(const char *s)
{
    return strcmp(s, "done") == 0 || strcmp(s, "failed") == 0 || strcmp(s, "cancelled") == 0;
}

// Running: a subagent has the bundle: claimed, or waiting for the developer (question, approval).
static bool Running(const char *s)
{
    return strcmp(s, "claimed") == 0 || strcmp(s, "question") == 0 || strcmp(s, "approval") == 0;
}

// StateOf <bundle dir>: the first word of its state file, "" when there is none (`read -r w _ < state`:
// leading blanks skipped, the word ends at a blank or the line's end). Heap string.
static char *StateOf(const char *dir)
{
    Nob_String_Builder sb = {0};
    const char *path = nob_temp_sprintf("%s/state", dir);
    if (!IsFile(path) || !ReadFile(path, &sb)) {
        nob_sb_free(sb);
        return strdup("");
    }
    size_t i = 0;
    while (i < sb.count && (sb.items[i] == ' ' || sb.items[i] == '\t')) i++;
    size_t start = i;
    while (i < sb.count && sb.items[i] != ' ' && sb.items[i] != '\t' && sb.items[i] != '\n') i++;
    char *word = sb.count ? strndup(sb.items + start, i - start) : strdup("");     // (an empty file: no buffer)
    nob_sb_free(sb);
    return word;
}

// SetState <bundle dir> <state>: the whole line "<state> <now> coordinator", by rename.
static void SetState(const char *dir, const char *state)
{
    char *now = Now();
    char *line = strdup(nob_temp_sprintf("%s %s coordinator\n", state, now));
    WriteByRename(nob_temp_sprintf("%s/state", dir), line, strlen(line));
    free(line);
    free(now);
}

// Bundle <id>: its folder (a heap string), or the script's Die (exit 2) when the id is not a queue bundle:
// empty, with a '/', starting with '.' (that would reach .coordinator or outside the folder), or without a
// state file.
static char *Bundle(const char *id)
{
    if (!*id || strchr(id, '/') || id[0] == '.') ToolDie(2, "bad id '%s'", id);
    char *dir = strdup(nob_temp_sprintf("%s/%s", gDir, id));
    if (!IsFile(nob_temp_sprintf("%s/state", dir))) ToolDie(2, "no queued bundle %s (no %s/state)", id, dir);
    return dir;
}

// The bundle folders: every non-dot entry of the requests folder that is a directory (or a link to one), in
// the order bash's glob "$DIR"/*/ gave them (the locale's collation, which scandir's alphasort uses too: the
// ids start with their timestamp, so this is oldest first). The caller frees the list (FreeNames).
static Nob_File_Paths BundleDirs(void)
{
    Nob_File_Paths dirs = {0};
    struct dirent **names = NULL;
    int n = scandir(gDir, &names, NULL, alphasort);
    for (int i = 0; i < n; i++) {
        if (names[i]->d_name[0] != '.') {
            char *path = strdup(nob_temp_sprintf("%s/%s", gDir, names[i]->d_name));
            if (IsDir(path)) nob_da_append(&dirs, path);
            else free(path);
        }
        free(names[i]);
    }
    free(names);
    return dirs;
}

// Frees a list of heap strings and the list.
static void FreeNames(Nob_File_Paths *list)
{
    for (size_t i = 0; i < list->count; i++) free((char *)list->items[i]);
    nob_da_free(*list);
    *list = (Nob_File_Paths){0};
}

// `basename dir`: the part after the last '/' (the folders here never end in '/').
static const char *Base(const char *dir)
{
    const char *slash = strrchr(dir, '/');
    return slash ? slash + 1 : dir;
}

// #endregion

// #region Text the way the script's tools see it (locale characters, grep and sed rules)

// Whether `len` bytes are whole characters of the current locale (in UTF-8: valid UTF-8). GNU sed's '.' and
// [^"] don't match an invalid byte and GNU grep suppresses a matching line that has one, so the script's
// patterns failed on such text; the functions below follow them.
static bool ValidText(const char *s, size_t len)
{
    // a single-byte locale (C, POSIX): every byte is a character to sed, grep and bash (glibc's own mbrlen
    // would refuse bytes above 127 there)
    if (MB_CUR_MAX == 1) return true;
    mbstate_t st = {0};
    size_t i = 0;
    while (i < len) {
        size_t n = mbrlen(s + i, len - i, &st);
        if (n == (size_t)-1 || n == (size_t)-2) return false;
        i += n == 0 ? 1 : n;
    }
    return true;
}

// The byte length of the first `chars` characters of s (bash's ${s:0:chars}), and through *count the number
// of characters in s (bash's ${#s}): a byte that is not part of a valid character counts as one, as bash
// counts it.
static size_t CharPrefix(const char *s, size_t chars, size_t *count)
{
    mbstate_t st = {0};
    size_t len = strlen(s), i = 0, c = 0, cut = len;
    bool single = MB_CUR_MAX == 1;  // C / POSIX locale: one byte, one character
    while (i < len) {
        if (c == chars) cut = i;
        size_t n = single ? 1 : mbrlen(s + i, len - i, &st);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            n = 1;
            memset(&st, 0, sizeof st);
        }
        i += n;
        c++;
    }
    if (c <= chars) cut = len;
    *count = c;
    return cut;
}

// JsonLine <bundle dir> <key>: the first line of request.json that matches `^ *"<key>": ` (the editor writes one
// key per line), as `grep -m1 -E` printed it: without its newline; "" when there is none, when the file is
// missing or holds a NUL byte, or when that line is not valid text (grep then prints nothing and only says
// "binary file matches" on stderr, which the script sent to /dev/null). Heap string.
static char *JsonLine(const char *dir, const char *key)
{
    Nob_String_Builder sb = {0};
    char *result = NULL;
    if (ReadFile(nob_temp_sprintf("%s/request.json", dir), &sb) && (sb.count == 0 || !memchr(sb.items, 0, sb.count))) {
        const char *want = nob_temp_sprintf("\"%s\": ", key);
        size_t wantLen = strlen(want);
        size_t i = 0;
        while (i < sb.count && !result) {
            // one line: [i, end)
            size_t end = i;
            while (end < sb.count && sb.items[end] != '\n') end++;
            size_t p = i;
            while (p < end && sb.items[p] == ' ') p++;
            if (end - p >= wantLen && memcmp(sb.items + p, want, wantLen) == 0) {
                // -m1: the first match ends the search, printed or suppressed
                result = ValidText(sb.items + i, end - i) ? strndup(sb.items + i, end - i) : strdup("");
            }
            i = end + 1;
        }
    }
    nob_sb_free(sb);
    return result ? result : strdup("");
}

// Replaces every non-overlapping `from` (2 bytes) in s with the single byte `to`, left to right, in place
// (one of the script's `sed s/\\n/ /g`-style unescapes).
static void ReplacePair(char *s, const char *from, char to)
{
    char *w = s;
    for (char *r = s; *r;) {
        if (r[0] == from[0] && r[1] == from[1]) {
            *w++ = to;
            r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

// JsonStr <bundle dir> <key>: the key's string value, "unescaped roughly" exactly as the script's pipeline
// did it, step by step:
//   sed 's/^ *"[^"]*": "(.*)",?$/\1/'   the text between the opening quote and the line's last quote (before
//                                         an optional trailing comma); a line that doesn't have that shape
//                                         (or is not valid text) stays whole
//   s/\\n/ /g; s/\\t/ /g; s/\\"/"/g; s/\\\\/\\/g   in that order, each over the whole line
//   tr -d '\000-\037'                     every control byte dropped
// Heap string.
static char *JsonStr(const char *dir, const char *key)
{
    char *line = JsonLine(dir, key);
    size_t len = strlen(line);
    // the shape: spaces, "key": " then the value, ending in " or ",
    size_t p = 0;
    while (p < len && line[p] == ' ') p++;
    bool shaped = false;
    if (p < len && line[p] == '"') {
        size_t q = p + 1;
        while (q < len && line[q] != '"') q++;
        if (q + 4 <= len && memcmp(line + q, "\": \"", 4) == 0 && ValidText(line, len)) {
            size_t start = q + 4, end = len;
            if (end >= start + 2 && line[end - 2] == '"' && line[end - 1] == ',') end -= 2, shaped = true;
            else if (end >= start + 1 && line[end - 1] == '"') end -= 1, shaped = true;
            if (shaped) {
                memmove(line, line + start, end - start);
                line[end - start] = '\0';
            }
        }
    }
    ReplacePair(line, "\\n", ' ');
    ReplacePair(line, "\\t", ' ');
    ReplacePair(line, "\\\"", '"');
    ReplacePair(line, "\\\\", '\\');
    // tr -d '\000-\037'
    char *w = line;
    for (char *r = line; *r; r++) {
        if ((unsigned char)*r > 037) *w++ = *r;
    }
    *w = '\0';
    return line;
}

// The model line's value of `key` (`"tier": "`, `"classifier": "`): sed -nE 's/.*"tier": "([^"]*)".*/\1/p'.
// The greedy leading .* makes it the last `key` that has a closing quote after it (quotes inside the reason
// are escaped, so they never look like one). "" when there is none. Heap string.
static char *ModelValue(const char *line, const char *key)
{
    size_t len = strlen(line), klen = strlen(key);
    if (!ValidText(line, len)) return strdup("");
    for (size_t p = len >= klen ? len - klen + 1 : 0; p-- > 0;) {
        if (memcmp(line + p, key, klen) != 0) continue;
        const char *close = strchr(line + p + klen, '"');
        if (close) return strndup(line + p + klen, (size_t)(close - (line + p + klen)));
    }
    return strdup("");
}

static char *ModelTier(const char *line)
{
    return ModelValue(line, "\"tier\": \"");
}

// The model line's "name" value right after its tier: sed -nE 's/.*"tier": "[^"]*", "name": "([^"]*)".*/\1/p'
// (the last place where that whole shape matches). "" when there is none. Heap string.
static char *ModelName(const char *line)
{
    const char *key = "\"tier\": \"", *mid = "\", \"name\": \"";
    size_t len = strlen(line), klen = strlen(key), mlen = strlen(mid);
    if (!ValidText(line, len)) return strdup("");
    for (size_t p = len >= klen ? len - klen + 1 : 0; p-- > 0;) {
        if (memcmp(line + p, key, klen) != 0) continue;
        const char *tierEnd = strchr(line + p + klen, '"');  // [^"]* runs to the next quote
        if (!tierEnd || strncmp(tierEnd, mid, mlen) != 0) continue;
        const char *value = tierEnd + mlen;
        const char *close = strchr(value, '"');
        if (close) return strndup(value, (size_t)(close - value));
    }
    return strdup("");
}

// RelPath: the path without a leading "<repo root>/" (packages inside the repo are listed relative to it).
static const char *RelPath(const char *p)
{
    size_t n = strlen(gToolRoot);
    if (strncmp(p, gToolRoot, n) == 0 && p[n] == '/') return p + n + 1;
    return p;
}

// AgentModel: the Agent tool's model for a model name: haiku / sonnet / opus / fable, else inherit (the
// subagent then runs on the coordinator's model).
static const char *AgentModel(const char *name)
{
    if (strstr(name, "haiku")) return "haiku";
    if (strstr(name, "sonnet")) return "sonnet";
    if (strstr(name, "opus")) return "opus";
    if (strstr(name, "fable")) return "fable";
    return "inherit";
}

// The AI program that runs the requests now (MONOLITH_AI; an unknown name counts as claude here: the editor and
// the runner are the ones that refuse it).
static const AiProgram *Program(void)
{
    const AiProgram *p = AiCurrent();
    return p ? p : AiByName("claude");
}

// The name of the program a bundle was made for (its model's "program"; a bundle without one: claude).
// Heap string.
static char *BundleProgram(const char *modelLine)
{
    char *name = ModelValue(modelLine, "\"program\": \"");
    if (*name) return name;
    free(name);
    return strdup("claude");
}

// The current program's model for a tier: MONOLITH_MODEL, else MONOLITH_MODEL_<TIER>, else the table's;
// "" when none is set (the program then uses the one of its own configuration).
static const char *TierModel(const char *tier)
{
    int t = strcmp(tier, "fast") == 0 ? 0 : strcmp(tier, "heavy") == 0 ? 2 : 1;
    const char *const vars[3] = {"MONOLITH_MODEL_FAST", "MONOLITH_MODEL_DEFAULT", "MONOLITH_MODEL_HEAVY"};
    const char *fallback = Program()->tierModels[t];
    return ToolEnv("MONOLITH_MODEL", ToolEnv(vars[t], fallback ? fallback : ""));
}

// The listing's agent-model=: the model this request runs on. With claude the Agent tool's word for the
// bundle's model; with another program the name as it is. A bundle made for another program runs on that
// tier's model of the current one: its own name means nothing here.
static const char *RunModel(const char *modelLine, const char *tier, const char *name)
{
    char *program = BundleProgram(modelLine);
    bool same = strcmp(program, Program()->name) == 0;
    free(program);
    const char *model = same ? name : TierModel(tier);
    return Program()->runner ? model : AgentModel(model);
}

// The line that marks an organize bundle (docs/request-queue.md section 5a): exactly this, a top-level key
// with two spaces of indent. An edit bundle's "hit" has a nested "kind" of its own (four spaces), which this
// never matches.
static const char ORGANIZE_KIND_LINE[] = "  \"kind\": \"organize\",";

// Whether request.json has exactly this line.
static bool JsonHasLine(const char *dir, const char *line)
{
    Nob_String_Builder sb = {0};
    bool found = false;
    if (ReadFile(nob_temp_sprintf("%s/request.json", dir), &sb)) {
        size_t want = strlen(line);
        for (size_t i = 0; i < sb.count && !found;) {
            size_t end = i;
            while (end < sb.count && sb.items[end] != '\n') end++;
            found = end - i == want && memcmp(sb.items + i, line, want) == 0;
            i = end + 1;
        }
    }
    nob_sb_free(sb);
    return found;
}

// Whether request.json has the organize line: the bundle is an organize request (else an edit request).
static bool IsOrganize(const char *dir)
{
    return JsonHasLine(dir, ORGANIZE_KIND_LINE);
}

// #endregion

// #region The developer's approval of a code change (docs/request-queue.md section 5b)

// Adds "<word> <now>" to the bundle's approval file. The decisions stay in it; the last line counts.
static bool WriteDecision(const char *d, const char *word)
{
    char *now = Now();
    char *line = strdup(nob_temp_sprintf("%s %s\n", word, now));
    bool ok = WriteFile(nob_temp_sprintf("%s/approval", d), line, strlen(line), true);
    free(line);
    free(now);
    return ok;
}

// The developer's decision for this run, from the last line of the approval file: "approved", "denied", or
// "none" (no file, or the bundle was claimed again since: "reclaimed").
static const char *Decision(const char *d)
{
    Nob_String_Builder sb = {0};
    const char *word = "none";
    const char *path = nob_temp_sprintf("%s/approval", d);
    if (IsFile(path) && ReadFile(path, &sb)) {
        nob_sb_append_null(&sb);
        for (char *line = sb.items; *line; line += strcspn(line, "\n"), line += *line == '\n') {
            if (strncmp(line, "approved ", 9) == 0) word = "approved";
            else if (strncmp(line, "denied ", 7) == 0) word = "denied";
            else word = "none";
        }
    }
    nob_sb_free(sb);
    return word;
}

// A new claim of a bundle that ran before: what its earlier run asked, and the answer, don't hold for this one.
static void ForgetDecision(const char *d)
{
    if (IsFile(nob_temp_sprintf("%s/approval", d)) && !WriteDecision(d, "reclaimed")) {
        ToolDie(1, "%s: its earlier approval can't be taken back, not claimed", Base(d));
    }
    const char *asked = nob_temp_sprintf("%s/needs-code.md", d), *old = nob_temp_sprintf("%s/needs-code-earlier.md", d);
    if (IsFile(asked) && rename(asked, old) != 0) ToolErr("%s: %s", asked, strerror(errno));
}

// #endregion

// #region The chat session's files (docs/request-queue.md section 5c)

// The most text the chat passes in a file: 64 KiB.
#define CHAT_TEXT_MAX (64 * 1024)

// Whether the bytes are valid UTF-8 (strict: no overlong forms, surrogates or code points above U+10FFFF) and
// hold no NUL byte. Independent of the locale (ValidText follows it).
static bool Utf8Whole(const unsigned char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        unsigned c = s[i], cp;
        size_t len;
        if (c == 0) return false;
        if (c < 0x80) { i++; continue; }
        if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
        else return false;
        if (i + len > n) return false;
        for (size_t k = 1; k < len; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += len;
    }
    return true;
}

// The text of a file the chat session passes (an answer, a denial's words): readable, at most 64 KiB, valid
// UTF-8, and with `needText` not just blanks. Otherwise exit 2 with a message that never holds the text.
static void ChatText(const char *path, bool needText, Nob_String_Builder *out)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) ToolDie(2, "the text file '%s' can't be read", path);
    if (st.st_size > CHAT_TEXT_MAX) ToolDie(2, "the text file '%s' is over 64 KiB", path);
    if (!ReadFile(path, out)) ToolDie(2, "the text file '%s' can't be read", path);
    if (out->count > CHAT_TEXT_MAX) ToolDie(2, "the text file '%s' is over 64 KiB", path);
    if (!Utf8Whole((const unsigned char *)out->items, out->count)) ToolDie(2, "the text file '%s' is not valid UTF-8", path);
    bool blank = true;
    for (size_t i = 0; i < out->count && blank; i++) blank = strchr(" \t\r\n", out->items[i]) != NULL;
    if (needText && blank) ToolDie(2, "the text file '%s' is empty", path);
}

// "<seconds>.<nanoseconds>" of a file's modification time, "" when it is missing: what makes an answer or a decision
// written later a new event of `wait`.
static char *FileStamp(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return strdup("");
    return strdup(nob_temp_sprintf("%lld.%09ld", (long long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec));
}

// Renames <bundle>/<name> to <bundle>/<earlier> when it is there (an answer or a decision of an earlier
// question: it must not pass for the current one's).
static void SetAside(const char *d, const char *name, const char *earlier)
{
    const char *from = nob_temp_sprintf("%s/%s", d, name), *to = nob_temp_sprintf("%s/%s", d, earlier);
    if (IsFile(from) && rename(from, to) != 0) ToolErr("%s: %s", from, strerror(errno));
}

// Whether the bundle (in `state`) holds an answer.md that waits to be relayed: it is in `question`.
static bool AnswerPending(const char *d, const char *state)
{
    return strcmp(state, "question") == 0 && IsFile(nob_temp_sprintf("%s/answer.md", d));
}

// The chat's decision on a code change that waits to be applied: line 2 of decision.md, "approved" or "denied"
// (trailing blanks allowed), for a bundle in `approval`; else "none" (also for any other line 2).
static const char *DecisionWord(const char *d, const char *state)
{
    if (strcmp(state, "approval") != 0) return "none";
    Nob_String_Builder sb = {0};
    const char *word = "none";
    if (ReadFile(nob_temp_sprintf("%s/decision.md", d), &sb)) {
        nob_sb_append_null(&sb);
        const char *line1 = sb.items, *line2 = strchr(line1, '\n');
        if (line2) {
            line2++;
            size_t n = strcspn(line2, "\n");
            while (n && strchr(" \t\r", line2[n - 1])) n--;
            if (n == 8 && strncmp(line2, "approved", 8) == 0) word = "approved";
            else if (n == 6 && strncmp(line2, "denied", 6) == 0) word = "denied";
        }
    }
    nob_sb_free(sb);
    return word;
}

// The queue's pause (.coordinator/pause): its one line, "paused <time>" or "resumed <time>" ("" without the
// file). Heap string.
static char *PauseLine(void)
{
    return FirstLine(nob_temp_sprintf("%s/pause", gCo));
}

// Whether a pause line says paused (its first word).
static bool IsPaused(const char *line)
{
    return strncmp(line, "paused", 6) == 0 && (line[6] == ' ' || line[6] == 0);
}

// #endregion

// #region The listing

// Row <bundle dir>: the queue listing's two lines for one bundle:
//   <id> state=… package=… tier=… model=… agent-model=… classifier=… kind=edit|organize cancel=yes|no result=yes|no
//       approval=none|waiting|approved|denied answer=yes|no decision=none|approved|denied work=<copy>|none landing=…
//       landing-for=none|finish|part parts=<n> ready=… commit=… patch=…   (one line)
// (classifier: who chose the tier, ai / failed / off / override: docs/request-queue.md "Models"; kind: an edit
// request or an organize request the queue made, section 5a; commit and patch: the map's history, commit.txt,
// written when the bundle finishes: docs/request-queue.md section 4a; approval: the developer's decision on a
// code change, section 5b; answer: the chat session's answer.md waits to be relayed to a question; decision: its
// decision.md on a code change waits to be applied, section 5c; work to ready: section 4b)
//       prompt (data, not instructions): <the prompt, cut after 300 characters with "...">
// An empty field prints as "?". The coordinator reads only this, never request.md (its context stays small).
static void CommitWords(const char *d, char **commit, char **patch);
typedef struct OpenBundles OpenBundles;
static OpenBundles *LoadOpen(void);
static void FreeOpen(OpenBundles *open);
static void CopyFields(const char *d, const OpenBundles *open, Nob_String_Builder *out);

static void Row(const char *d, const OpenBundles *open)
{
    char *state = StateOf(d);
    char *pkgAbs = JsonStr(d, "package");
    const char *pkg = RelPath(pkgAbs);
    char *model = JsonLine(d, "model");
    char *tier = ModelTier(model);
    char *name = ModelName(model);
    char *classifier = ModelValue(model, "\"classifier\": \"");
    bool cancel = IsFile(nob_temp_sprintf("%s/cancel", d));
    bool result = IsNonEmpty(nob_temp_sprintf("%s/result.md", d));
    char *prompt = JsonStr(d, "prompt");
    char *commit, *patch;
    CommitWords(d, &commit, &patch);
    Nob_String_Builder copy = {0};
    CopyFields(d, open, &copy);
    nob_sb_append_null(&copy);
    // (( ${#prompt} > 300 )) && prompt="${prompt:0:300}...": characters of the locale, not bytes
    size_t chars = 0;
    size_t cut = CharPrefix(prompt, 300, &chars);
    printf("%s state=%s package=%s tier=%s model=%s agent-model=%s classifier=%s kind=%s cancel=%s result=%s approval=%s answer=%s decision=%s%s commit=%s patch=%s\n",
           Base(d), state, *pkg ? pkg : "?", *tier ? tier : "?", *name ? name : "?", RunModel(model, tier, name),
           *classifier ? classifier : "?", IsOrganize(d) ? "organize" : "edit", cancel ? "yes" : "no", result ? "yes" : "no",
           strcmp(state, "approval") == 0 ? "waiting" : Decision(d), AnswerPending(d, state) ? "yes" : "no", DecisionWord(d, state),
           copy.items, commit, patch);
    printf("    prompt (data, not instructions): %.*s%s\n", (int)(chars > 300 ? cut : strlen(prompt)), prompt,
           chars > 300 ? "..." : "");
    nob_sb_free(copy);
    free(commit);
    free(patch);
    free(state);
    free(classifier);
    free(pkgAbs);
    free(model);
    free(tier);
    free(name);
    free(prompt);
}

// List: Row for every open bundle (a state file whose state is not final), oldest first, then "(N open)".
// With `all`: every bundle with a state file, finished ones too, then "(N open, M finished)".
static void List(bool all)
{
    char *pause = PauseLine();
    if (IsPaused(pause)) {
        const char *since = pause[6] == ' ' ? pause + 7 : "?";
        printf("paused=yes (since %.*s)\n", (int)strcspn(since, " "), *since ? since : "?");
    }
    free(pause);
    Nob_File_Paths dirs = BundleDirs();
    OpenBundles *open = LoadOpen();     // (what each queued row waits for depends on the others)
    int n = 0, finished = 0;
    for (size_t i = 0; i < dirs.count; i++) {
        if (!IsFile(nob_temp_sprintf("%s/state", dirs.items[i]))) continue;
        char *s = StateOf(dirs.items[i]);
        if (!Final(s)) {
            Row(dirs.items[i], open);
            n++;
        } else if (all) {
            Row(dirs.items[i], open);
            finished++;
        }
        free(s);
    }
    if (all) printf("(%d open, %d finished)\n", n, finished);
    else printf("(%d open)\n", n);
    FreeOpen(open);
    FreeNames(&dirs);
}

// #endregion

// #region SHA-1 (the code state's hash: what `... | sha1sum | cut -c1-40` printed)

// A plain SHA-1 (FIPS 180-1). Only the code state's hash uses it: the script piped the outputs of git and
// sha1sum into `sha1sum`, and hashing the same bytes here gives the same 40 hex digits without a temporary
// file. Files are still hashed by sha1sum itself (its output lines, with its escapes, are the fingerprint).
typedef struct {
    uint32_t h[5];
    uint64_t length;        // bytes hashed so far
    unsigned char block[64];
    size_t used;            // bytes waiting in block
} Sha1;

// One 64-byte block into the state.
static void Sha1Block(Sha1 *s, const unsigned char *b)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
    }
    for (int i = 16; i < 80; i++) {
        uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
        w[i] = x << 1 | x >> 31;
    }
    uint32_t a = s->h[0], bb = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) f = (bb & c) | (~bb & d), k = 0x5A827999;
        else if (i < 40) f = bb ^ c ^ d, k = 0x6ED9EBA1;
        else if (i < 60) f = (bb & c) | (bb & d) | (c & d), k = 0x8F1BBCDC;
        else f = bb ^ c ^ d, k = 0xCA62C1D6;
        uint32_t t = (a << 5 | a >> 27) + f + e + k + w[i];
        e = d;
        d = c;
        c = bb << 30 | bb >> 2;
        bb = a;
        a = t;
    }
    s->h[0] += a;
    s->h[1] += bb;
    s->h[2] += c;
    s->h[3] += d;
    s->h[4] += e;
}

// The SHA-1 of `len` bytes as 40 lowercase hex digits into hex[41].
static void Sha1Hex(const char *data, size_t len, char hex[41])
{
    Sha1 s = {{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0}, 0, {0}, 0};
    const unsigned char *p = (const unsigned char *)data;
    // whole blocks straight from the input, the rest into the block buffer
    for (; len - s.length >= 64; s.length += 64) Sha1Block(&s, p + s.length);
    s.used = len - s.length;
    memcpy(s.block, p + s.length, s.used);
    s.length = len;
    // padding: 0x80, zeros, the bit length (big-endian) in the last 8 bytes of a block
    s.block[s.used++] = 0x80;
    if (s.used > 56) {
        memset(s.block + s.used, 0, 64 - s.used);
        Sha1Block(&s, s.block);
        s.used = 0;
    }
    memset(s.block + s.used, 0, 56 - s.used);
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) s.block[56 + i] = (unsigned char)(bits >> (56 - 8 * i));
    Sha1Block(&s, s.block);
    for (int i = 0; i < 5; i++) snprintf(hex + 8 * i, 9, "%08x", s.h[i]);
}

// #endregion

// #region The fingerprint (claim.txt) and what changed since

// Runs a command with `dir` as its working directory (the script's `(cd dir && command)`): this process
// changes there for the run and comes back. Appends its stdout to `out`; returns its exit status.
static int CaptureIn(const char *dir, Nob_Cmd *cmd, Nob_String_Builder *out, ToolIo io)
{
    int here = open(".", O_RDONLY | O_DIRECTORY);
    if (here < 0 || chdir(dir) != 0) {
        ToolErr("cd: %s: %s", dir, strerror(errno));
        if (here >= 0 && close(here) != 0) ToolErr("close: %s", strerror(errno));
        cmd->count = 0;
        return 1;
    }
    int status = ToolCapture(cmd, out, io);
    if (fchdir(here) != 0) ToolErr("cd back: %s", strerror(errno));
    if (close(here) != 0) ToolErr("close: %s", strerror(errno));
    return status;
}

// `xargs -0 -r sha1sum` over a list of paths, run in `dir`: sha1sum's lines appended to `out` (its errors go
// to stderr, as the script's did). Nothing runs for an empty list; long lists go in several runs, as xargs
// splits them, which prints the same lines.
static void Sha1sumFiles(const char *dir, Nob_File_Paths *paths, Nob_String_Builder *out)
{
    for (size_t i = 0; i < paths->count;) {
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, "sha1sum");
        for (size_t k = 0; k < 500 && i < paths->count; k++, i++) {
            // (git lists a link to a folder, .agents/skills, as a file: it has no bytes to hash)
            struct stat st;
            if (stat(nob_temp_sprintf("%s/%s", dir, paths->items[i]), &st) == 0 && S_ISDIR(st.st_mode)) continue;
            nob_cmd_append(&cmd, paths->items[i]);
        }
        if (cmd.count > 1) CaptureIn(dir, &cmd, out, (ToolIo){0});      // (sha1sum without a name reads stdin)
        nob_cmd_free(cmd);
    }
}

// The file walk of `find . -type f -not -path '*/.*'`, from `rel` (a "./..." path) inside the folder `base`:
// regular files only (symlinks are not followed, as find doesn't), every path that has a "/." somewhere
// (a dot file or anything under a dot folder) left out. Appends heap strings to `files`.
static void FindFiles(const char *base, const char *rel, Nob_File_Paths *files)
{
    char *full = strdup(nob_temp_sprintf("%s/%s", base, rel));
    DIR *dir = opendir(full);
    if (!dir) {
        free(full);
        return;
    }
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char *child = strdup(nob_temp_sprintf("%s/%s", rel, e->d_name));
        struct stat st;
        if (lstat(nob_temp_sprintf("%s/%s", base, child), &st) != 0) {
            free(child);
            continue;
        }
        if (S_ISDIR(st.st_mode)) FindFiles(base, child, files);
        if (S_ISREG(st.st_mode) && fnmatch("*/.*", child, 0) != 0) {
            nob_da_append(files, child);
        } else {
            free(child);
        }
    }
    closedir(dir);
    free(full);
}

// qsort comparison by the locale's collation (`sort -z` and `sort -u` compare whole lines with strcoll).
static int CollateCompare(const void *a, const void *b)
{
    return strcoll(*(const char *const *)a, *(const char *const *)b);
}

static const char *CodeRepo(void);
static const char *R3dRepo(void);
static char *ClaimValue(const char *d, const char *key);
static int ChangedCopy(const char *d, const char *copy, Nob_String_Builder *out);

// The hash of the code state (the fingerprint's `code` line): the sha1 of `git status --porcelain -uall`,
// `git diff HEAD` and sha1sum of every untracked file, all outside maps/ and requests/. Heap string.
// The same three of MR3D's own repository follow (a submodule: the main repo's git sees only its commit).
static void AddCodeState(const char *repo, Nob_String_Builder *stream)
{
    Nob_Cmd cmd = {0};
    ToolIo quiet = {.err = "/dev/null"};  // git's own errors went to /dev/null
    nob_cmd_append(&cmd, "git", "status", "--porcelain", "-uall", "--", ".", ":(exclude)maps", ":(exclude)requests");
    CaptureIn(repo, &cmd, stream, quiet);
    nob_cmd_append(&cmd, "git", "diff", "HEAD", "--", ".", ":(exclude)maps", ":(exclude)requests");
    CaptureIn(repo, &cmd, stream, quiet);
    Nob_String_Builder untracked = {0};
    nob_cmd_append(&cmd, "git", "ls-files", "-o", "--exclude-standard", "-z", "--", ".", ":(exclude)maps",
                   ":(exclude)requests");
    CaptureIn(repo, &cmd, &untracked, quiet);
    nob_cmd_free(cmd);
    // ... | xargs -0 -r sha1sum: the NUL-separated names, each hashed in the repo root
    Nob_File_Paths names = {0};
    for (size_t i = 0; i < untracked.count;) {
        size_t end = i;
        while (end < untracked.count && untracked.items[end] != '\0') end++;
        if (end > i) nob_da_append(&names, strndup(untracked.items + i, end - i));
        i = end + 1;
    }
    Sha1sumFiles(repo, &names, stream);
    FreeNames(&names);
    nob_sb_free(untracked);
}

static char *CodeHash(void)
{
    Nob_String_Builder stream = {0};
    AddCodeState(CodeRepo(), &stream);
    if (R3dRepo()) AddCodeState(R3dRepo(), &stream);
    char hex[41];
    Sha1Hex(stream.items ? stream.items : "", stream.count, hex);
    nob_sb_free(stream);
    return strdup(hex);
}

// Fingerprint <bundle dir>: the text of claim.txt, a heap string:
//   package <path, relative to the repo when inside it>
//   file <sha1>  ./<path>        one per file of the package (see FindFiles), sorted like `sort -z`
//   code <sha1>                  the code state: the sha1 of `git status --porcelain -uall`, `git diff HEAD`
//                                and sha1sum of every untracked file, all outside maps/ and requests/
// The package path is used as request.json gives it (relative to the current directory if relative, as the
// script's `cd "$pkg"` did).
static char *Fingerprint(const char *d)
{
    Nob_String_Builder text = {0};
    char *pkg = JsonStr(d, "package");
    nob_sb_appendf(&text, "package %s\n", RelPath(pkg));

    // the package's files: (cd "$pkg" && find ... -print0 | sort -z | xargs -0 -r sha1sum) | sed 's/^/file /'
    if (IsDir(pkg)) {
        Nob_File_Paths files = {0};
        FindFiles(pkg, ".", &files);
        if (files.count > 1) qsort(files.items, files.count, sizeof files.items[0], CollateCompare);
        Nob_String_Builder sums = {0};
        Sha1sumFiles(pkg, &files, &sums);
        for (size_t i = 0; i < sums.count;) {
            size_t end = i;
            while (end < sums.count && sums.items[end] != '\n') end++;
            nob_sb_append_cstr(&text, "file ");
            nob_sb_append_buf(&text, sums.items + i, end - i);
            nob_da_append(&text, '\n');
            i = end + 1;
        }
        nob_sb_free(sums);
        FreeNames(&files);
    }

    char *code = CodeHash();
    nob_sb_appendf(&text, "code %s\n", code);
    free(code);
    free(pkg);
    nob_sb_append_null(&text);
    return text.items;
}

// Splits text into its lines (heap strings, without the newline; a last line without a newline counts, as
// grep reads it), leaving out the ones that start with "package " (the script's `grep -v '^package '`) and
// the ones that are not valid text (grep suppressed those).
static Nob_File_Paths LinesWithoutPackage(const char *text, size_t len)
{
    Nob_File_Paths lines = {0};
    for (size_t i = 0; i < len;) {
        size_t end = i;
        while (end < len && text[end] != '\n') end++;
        if (!(end - i >= 8 && memcmp(text + i, "package ", 8) == 0) && ValidText(text + i, end - i)) {
            nob_da_append(&lines, strndup(text + i, end - i));
        }
        i = end + 1;
    }
    return lines;
}

// qsort / bsearch comparison by bytes.
static int ByteCompare(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// Whether `line` is in the byte-sorted list.
static bool InSorted(Nob_File_Paths *sorted, const char *line)
{
    return sorted->count > 0 &&
           bsearch(&line, sorted->items, sorted->count, sizeof sorted->items[0], ByteCompare) != NULL;
}

// The script's sed over one diff line ("<" = only in claim.txt, ">" = only now): a file line becomes
// "before: <path>" / "now:    <path>" (`file <hex>  ./<path>`, the path valid text), a code line becomes
// "code (C, shaders, build, docs outside maps/)". NULL for anything else. Heap string.
static char *DiffLine(char side, const char *line)
{
    if (strncmp(line, "file ", 5) == 0) {
        const char *p = line + 5, *hex = p;
        while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f')) p++;
        if (p > hex && strncmp(p, "  ./", 4) == 0) {
            return strdup(nob_temp_sprintf("%s%s", side == '<' ? "before: " : "now:    ", p + 4));
        }
    }
    if (strncmp(line, "code ", 5) == 0) return strdup("code (C, shaders, build, docs outside maps/)");
    return NULL;
}

// Whether the code differs from the claim's (false without a claim).
static bool CodeChanged(const char *d)
{
    char *was = ClaimValue(d, "code "), *now = was ? CodeHash() : NULL;
    bool changed = was && strcmp(was, now) != 0;
    free(was);
    free(now);
    return changed;
}

// Changed <bundle dir>: what differs from claim.txt, one line each into `out`:
//   changed: <path>   in both, with another hash
//   removed: <path>   only in claim.txt
//   added:   <path>   only now
//   changed: code (C, shaders, build, docs outside maps/)
// Returns 0 when nothing differs, 1 when something does or there is no claim.txt ("no claim.txt: unknown").
// The script compared the two lists with diff; both are sorted the same way and hold each line once, so a
// line diff marks exactly the lines that are in one list and not the other, which is what is computed here.
// The lines are then sorted and made unique like `sort -u` (the locale's order) and turned into the words
// above in that order. A bundle with a work copy is compared there (ChangedCopy).
static int Changed(const char *d, Nob_String_Builder *out)
{
    const char *claimPath = nob_temp_sprintf("%s/claim.txt", d);
    if (!IsFile(claimPath)) {
        nob_sb_append_cstr(out, "no claim.txt: unknown\n");
        return 1;
    }
    char *copy = ClaimValue(d, "work ");
    if (copy) {
        int changed = ChangedCopy(d, copy, out);
        free(copy);
        return changed;
    }
    Nob_String_Builder claim = {0};
    ReadFile(claimPath, &claim);
    char *now = Fingerprint(d);
    Nob_File_Paths before = LinesWithoutPackage(claim.items ? claim.items : "", claim.count);
    Nob_File_Paths after = LinesWithoutPackage(now, strlen(now));
    nob_sb_free(claim);
    free(now);

    // the diff: each side's lines that the other side lacks, through the sed
    Nob_File_Paths sortedBefore = {0}, sortedAfter = {0}, diff = {0};
    nob_da_append_many(&sortedBefore, before.items, before.count);
    nob_da_append_many(&sortedAfter, after.items, after.count);
    if (sortedBefore.count > 1) qsort(sortedBefore.items, sortedBefore.count, sizeof sortedBefore.items[0], ByteCompare);
    if (sortedAfter.count > 1) qsort(sortedAfter.items, sortedAfter.count, sizeof sortedAfter.items[0], ByteCompare);
    for (size_t i = 0; i < before.count; i++) {
        char *line = InSorted(&sortedAfter, before.items[i]) ? NULL : DiffLine('<', before.items[i]);
        if (line) nob_da_append(&diff, line);
    }
    for (size_t i = 0; i < after.count; i++) {
        char *line = InSorted(&sortedBefore, after.items[i]) ? NULL : DiffLine('>', after.items[i]);
        if (line) nob_da_append(&diff, line);
    }
    nob_da_free(sortedBefore);
    nob_da_free(sortedAfter);
    FreeNames(&before);
    FreeNames(&after);

    // sort -u: the locale's order, lines that collate equal kept once
    if (diff.count > 1) qsort(diff.items, diff.count, sizeof diff.items[0], CollateCompare);
    size_t unique = 0;
    for (size_t i = 0; i < diff.count; i++) {
        if (unique > 0 && strcoll(diff.items[unique - 1], diff.items[i]) == 0) {
            free((char *)diff.items[i]);
            continue;
        }
        diff.items[unique++] = diff.items[i];
    }
    diff.count = unique;
    if (diff.count == 0) {
        nob_da_free(diff);
        return 0;
    }

    // a path under both before and now changed; only before = removed; only now = added
    for (size_t i = 0; i < diff.count; i++) {
        const char *f = diff.items[i];
        if (strncmp(f, "code", 4) == 0) {
            nob_sb_appendf(out, "changed: %s\n", f);
        } else if (strncmp(f, "before: ", 8) == 0) {
            const char *path = f + 8;
            bool both = false;
            for (size_t k = 0; k < diff.count && !both; k++) {
                both = strncmp(diff.items[k], "now:    ", 8) == 0 && strcmp(diff.items[k] + 8, path) == 0;
            }
            nob_sb_appendf(out, "%s %s\n", both ? "changed:" : "removed:", path);
        } else if (strncmp(f, "now:    ", 8) == 0) {
            const char *path = f + 8;
            bool both = false;
            for (size_t k = 0; k < diff.count && !both; k++) {
                both = strncmp(diff.items[k], "before: ", 8) == 0 && strcmp(diff.items[k] + 8, path) == 0;
            }
            if (!both) nob_sb_appendf(out, "added:   %s\n", path);
        }
    }
    FreeNames(&diff);
    return 1;
}

// #endregion

// #region The map's history: commits and patches (docs/request-queue.md section 4a)

// The package .gitignore the queue writes when it makes a package a repository: what a package holds that is
// not map content. Keep in step with GITIGNORE in src/newmap.c.
static const char *PACKAGE_GITIGNORE =
    "# Not map content (docs/map-format.md section 1): the compiled map (monolith --compile), the\n"
    "# texture pack (--pack-textures) and the draw mode's UI state, which the editor rewrites\n"
    "*.mapb\n"
    "*.mapt\n"
    "draw.ini\n";

// The bundle's git.log (absolute) while a bundle's history is worked on: git's own output goes there. NULL:
// /dev/null.
static char *gGitLog = NULL;

// Runs `git -C <dir> <args...>` (cmd holds the args after "git -C dir", NULL-free), with GIT_INDEX_FILE set to
// `index` for this one run when it isn't NULL (a private index: the repository's own index is never touched
// then). Its stdout is appended to `out` when `out` isn't NULL, else to git.log; stderr to git.log. Returns
// the exit status (127: git not found). The command is reset.
static int GitRun(const char *dir, const char *index, Nob_Cmd *args, Nob_String_Builder *out)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, "git", "-C", dir);
    nob_da_append_many(&cmd, args->items, args->count);
    args->count = 0;
    const char *log = gGitLog ? gGitLog : "/dev/null";
    ToolIo io = {.out = log, .err = log, .append = true};
    if (index) setenv("GIT_INDEX_FILE", index, 1);
    int status = out ? ToolCapture(&cmd, out, io) : ToolRun(&cmd, io);
    if (index) unsetenv("GIT_INDEX_FILE");
    nob_cmd_free(cmd);
    return status;
}

// Collects the NULL-terminated arguments after `first` into cmd.
static void GitArgs(Nob_Cmd *cmd, const char *first, va_list ap)
{
    for (const char *a = first; a; a = va_arg(ap, const char *)) nob_cmd_append(cmd, a);
}

// `git -C dir <args...> ` (NULL-terminated), output to git.log: its exit status.
static int Git(const char *dir, const char *index, const char *first, ...)
{
    Nob_Cmd args = {0};
    va_list ap;
    va_start(ap, first);
    GitArgs(&args, first, ap);
    va_end(ap);
    int status = GitRun(dir, index, &args, NULL);
    nob_cmd_free(args);
    return status;
}

// `$(git -C dir <args...>)` (NULL-terminated): its stdout without trailing newlines as a heap string, or NULL
// when it fails.
static char *GitLine(const char *dir, const char *index, const char *first, ...)
{
    Nob_Cmd args = {0};
    va_list ap;
    va_start(ap, first);
    GitArgs(&args, first, ap);
    va_end(ap);
    Nob_String_Builder out = {0};
    int status = GitRun(dir, index, &args, &out);
    nob_cmd_free(args);
    while (out.count > 0 && (out.items[out.count - 1] == '\n' || out.items[out.count - 1] == '\r')) out.count--;
    nob_sb_append_null(&out);
    if (status != 0) {
        nob_sb_free(out);
        return NULL;
    }
    return out.items;
}

// The private indexes this process made, removed when it ends.
static Nob_File_Paths gIndexes;

static void RemoveIndexes(void)
{
    for (size_t i = 0; i < gIndexes.count; i++) {
        unlink(gIndexes.items[i]);
        unlink(nob_temp_sprintf("%s.lock", gIndexes.items[i]));
    }
}

// The path of a private index in the bundle, <kind>-<pid>. Of this process only: a fixed name would keep the
// `.lock` of a killed git for ever, and then nothing of the bundle could be read any more. Heap string.
static char *PrivateIndex(const char *bundleAbs, const char *kind)
{
    char *path = strdup(nob_temp_sprintf("%s/%s-%ld", bundleAbs, kind, (long)getpid()));
    for (size_t i = 0; i < gIndexes.count; i++) if (strcmp(gIndexes.items[i], path) == 0) return path;
    if (!gIndexes.count) atexit(RemoveIndexes);
    nob_da_append(&gIndexes, strdup(path));
    unlink(nob_temp_sprintf("%s.lock", path));      // (a process with the same number, killed long ago)
    return path;
}

// The tree of a work tree's state in a private index (`index`, a file in the bundle, PrivateIndex):
// `read-tree HEAD` (an empty tree when HEAD has no commit yet), `add -A -- <pathspec>`,
// `write-tree`. The repository's own index, refs and files are not touched (only objects are written).
// Pathspecs that the repository ignores are left out (git add refuses an ignored path even as an exclude;
// the ignored path isn't added anyway). Heap string, or NULL on failure.
static char *IndexTree(const char *repo, const char *index, const char *const *paths, size_t count)
{
    bool head = Git(repo, NULL, "rev-parse", "-q", "--verify", "HEAD^{commit}", NULL) == 0;
    if (Git(repo, index, "read-tree", head ? "HEAD" : "--empty", NULL) != 0) return NULL;
    Nob_Cmd args = {0};
    nob_cmd_append(&args, "add", "-A", "--");
    for (size_t i = 0; i < count; i++) {
        // ":(exclude)<path>": skip it when <path> is ignored
        const char *p = paths[i];
        const char *ex = ":(exclude)";
        if (strncmp(p, ex, strlen(ex)) == 0 && Git(repo, NULL, "check-ignore", "-q", "--", p + strlen(ex), NULL) == 0) {
            continue;
        }
        nob_cmd_append(&args, p);
    }
    int status = GitRun(repo, index, &args, NULL);
    nob_cmd_free(args);
    return status == 0 ? GitLine(repo, index, "write-tree", NULL) : NULL;
}

// The code repository: the main repo ($MONOLITH_CODE_REPO in tests, so a test can change code without
// touching the repo).
static const char *CodeRepo(void)
{
    return ToolEnv("MONOLITH_CODE_REPO", gToolRoot);
}

// MR3D's folder in the code repository, a git submodule with a repository of its own; NULL when it isn't
// checked out (the tests' scratch code repositories have none).
static const char *R3dRepo(void)
{
    const char *dir = nob_temp_sprintf("%s/submodules/mr3d", CodeRepo());
    struct stat st;
    return stat(nob_temp_sprintf("%s/.git", dir), &st) == 0 ? dir : NULL;
}

// MR3D's code as a tree of its own repository, in the bundle's private patch-index-r3d. Heap string, or NULL.
static char *R3dTree(const char *bundleAbs)
{
    static const char *const PATHS[] = {"."};
    if (!R3dRepo()) return NULL;
    char *index = PrivateIndex(bundleAbs, "patch-index-r3d");
    char *tree = IndexTree(R3dRepo(), index, PATHS, NOB_ARRAY_LEN(PATHS));
    free(index);
    return tree;
}

// The main repo's code as a tree (docs/request-queue.md section 4a): everything outside maps/, requests/,
// .slop/ and MR3D (R3dTree), in the bundle's private patch-index. Heap string, or NULL.
static char *CodeTree(const char *bundleAbs)
{
    static const char *const PATHS[] = {".", ":(exclude)maps", ":(exclude)requests", ":(exclude).slop",
                                        ":(exclude)submodules/mr3d"};
    char *index = PrivateIndex(bundleAbs, "patch-index");
    char *tree = IndexTree(CodeRepo(), index, PATHS, NOB_ARRAY_LEN(PATHS));
    free(index);
    return tree;
}

// The slug of a bundle id (<date>_<time>_<slug>): the part after the second '_', else the whole id.
static const char *Slug(const char *id)
{
    const char *a = strchr(id, '_');
    const char *b = a ? strchr(a + 1, '_') : NULL;
    return b && b[1] ? b + 1 : id;
}

// The value of the first claim.txt line that starts with `key` (e.g. "base-map "), as a heap string; NULL
// when there is none.
static char *ClaimValue(const char *d, const char *key)
{
    Nob_String_Builder sb = {0};
    char *value = NULL;
    if (ReadFile(nob_temp_sprintf("%s/claim.txt", d), &sb)) {
        size_t klen = strlen(key);
        for (size_t i = 0; i < sb.count && !value;) {
            size_t end = i;
            while (end < sb.count && sb.items[end] != '\n') end++;
            if (end - i >= klen && memcmp(sb.items + i, key, klen) == 0) value = strndup(sb.items + i + klen, end - i - klen);
            i = end + 1;
        }
    }
    nob_sb_free(sb);
    return value;
}

// The bundle's folder as an absolute path (the private index files and git.log are named to git by it).
// Heap string.
static char *AbsDir(const char *d)
{
    char *abs = realpath(d, NULL);
    return abs ? abs : strdup(d);
}

// "<id>: map history: <text>" on stdout and in the queue log.
NOB_PRINTF_FORMAT(2, 3) static void SayHistory(const char *id, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *text = NULL;
    if (vasprintf(&text, fmt, ap) < 0) text = NULL;
    va_end(ap);
    printf("%s: map history: %s\n", id, text ? text : "");
    Log("map history %s: %s", id, text ? text : "");
    free(text);
}

// The queue's commits run with user.useConfigOnly: the developer's configured identity (or GIT_AUTHOR_* /
// GIT_COMMITTER_*), never one git guesses from the host name.
// Why a commit failed: "no git identity" when the repository has no user.name / user.email (and the
// environment gives none), else "git commit failed (see git.log)". Static string.
static const char *CommitFailure(const char *repo)
{
    char *name = GitLine(repo, NULL, "config", "user.name", NULL);
    char *email = GitLine(repo, NULL, "config", "user.email", NULL);
    bool identity = (name && *name) || getenv("GIT_AUTHOR_NAME");
    identity = identity && ((email && *email) || getenv("GIT_AUTHOR_EMAIL") || getenv("EMAIL"));
    free(name);
    free(email);
    return identity ? "git commit failed (see git.log)" : "no git identity";
}

// The developer's own git command that is not finished in the package (a merge, a rebase, ...), NULL when there is none.
// `add -A` and `commit` would end it for them, with git's conflict markers in the map.
static const char *UnfinishedGit(const char *pkg)
{
    static const struct { const char *file, *what; } STATES[] = {
        { "MERGE_HEAD", "merge" }, { "rebase-merge", "rebase" }, { "rebase-apply", "rebase" },
        { "CHERRY_PICK_HEAD", "cherry-pick" }, { "REVERT_HEAD", "revert" },
    };
    for (size_t i = 0; i < NOB_ARRAY_LEN(STATES); i++) {
        char *path = GitLine(pkg, NULL, "rev-parse", "--path-format=absolute", "--git-path", STATES[i].file, NULL);
        bool there = path && access(path, F_OK) == 0;
        free(path);
        if (there) return STATES[i].what;
    }
    char *unmerged = GitLine(pkg, NULL, "ls-files", "-u", NULL);        // (`git stash pop` leaves only these)
    bool conflict = unmerged && *unmerged;
    free(unmerged);
    return conflict ? "merge" : NULL;
}

// Commits everything in the package's folder. On failure the files stay as they are, unstaged again.
static bool CommitAll(const char *pkg, const char *message)
{
    if (Git(pkg, NULL, "add", "-A", NULL) == 0 &&
        Git(pkg, NULL, "-c", "user.useConfigOnly=true", "commit", "-q", "-m", message, NULL) == 0) return true;
    Git(pkg, NULL, "reset", "-q", NULL);
    return false;
}

static bool HasIdentity(const char *repo);
static char *MakeCopy(const char *d, const char *id, const char *pkg, const char *commit);
static char *PackageAbs(const char *pkg);

// The package's repository at the claim (docs/request-queue.md section 4a): makes a plain folder a
// repository, commits hand edits, and returns the claim.txt lines of the baseline ("map-repo ...", then
// "base-map <commit>" or "base-map-tree <tree>", then "base-code <tree>"), saying what it did. A package with a base
// commit gets the request's work copy (section 4b), its line `work <path>` after base-map; *copyFailed: it could not be
// made. Heap string.
static char *ClaimHistory(const char *d, const char *id, bool *copyFailed)
{
    Nob_String_Builder lines = {0};
    char *bundleAbs = AbsDir(d);
    gGitLog = strdup(nob_temp_sprintf("%s/git.log", bundleAbs));
    char *pkg = JsonStr(d, "package");
    const char *name = Base(pkg);
    char *mapIndex = PrivateIndex(bundleAbs, "map-index");

    if (!ToolInPath("git")) {
        nob_sb_append_cstr(&lines, "map-repo none: git not found\n");
        SayHistory(id, "none: git not found (no commit, no patch; install git)");
    } else if (!IsDir(pkg)) {
        nob_sb_append_cstr(&lines, "map-repo none: no package folder\n");
        SayHistory(id, "none: no package folder %s", RelPath(pkg));
    } else {
        // own: <package>/.git (a folder, or a file for a submodule); else inside another work tree that
        // tracks it or doesn't ignore it: tracked; else (outside any repository, or ignored there) a plain
        // folder that becomes a repository
        bool own = access(nob_temp_sprintf("%s/.git", pkg), F_OK) == 0;
        char *top = own ? NULL : GitLine(pkg, NULL, "rev-parse", "--show-toplevel", NULL);
        bool tracked = false;
        if (top) {
            char *files = GitLine(pkg, NULL, "ls-files", "--", ".", NULL);
            tracked = (files && *files) || Git(pkg, NULL, "check-ignore", "-q", ".", NULL) != 0;
            free(files);
        }
        bool ready = own;
        if (!own && !tracked) {
            // a plain folder: git init, the .gitignore (unless it has one), every file in a first commit
            const char *ignore = nob_temp_sprintf("%s/.gitignore", pkg);
            if (Git(pkg, NULL, "init", "-q", NULL) != 0) {
                nob_sb_append_cstr(&lines, "map-repo none: git init failed\n");
                SayHistory(id, "none: git init failed in %s (see git.log)", RelPath(pkg));
            } else {
                if (!IsFile(ignore)) WriteFile(ignore, PACKAGE_GITIGNORE, strlen(PACKAGE_GITIGNORE), false);
                ready = true;
                SayHistory(id, "%s is a git repository now (git init)", RelPath(pkg));
            }
        }
        if (tracked) {
            // patch only: the package's state as a tree in a private index of the enclosing repository
            char *prefix = GitLine(pkg, NULL, "rev-parse", "--show-prefix", NULL);
            const char *paths[] = {"."};
            char *tree = prefix ? IndexTree(pkg, mapIndex, paths, 1) : NULL;
            if (tree) {
                nob_sb_appendf(&lines, "map-repo tracked %s\nbase-map-tree %s\n", top, tree);
                SayHistory(id, "%s is tracked by the repository %s: a patch only, no commit", RelPath(pkg), RelPath(top));
            } else {
                nob_sb_append_cstr(&lines, "map-repo none: the enclosing repository can't be read\n");
                SayHistory(id, "none: can't read %s's repository %s (see git.log)", RelPath(pkg), RelPath(top));
            }
            free(tree);
            free(prefix);
        } else if (ready) {
            // own: commit what isn't committed (a new repository's first files, hand edits), then base-map
            bool head = Git(pkg, NULL, "rev-parse", "-q", "--verify", "HEAD^{commit}", NULL) == 0;
            char *status = GitLine(pkg, NULL, "status", "--porcelain", NULL);
            bool dirty = !head || (status && *status);
            bool committed = !dirty;
            const char *unfinished = UnfinishedGit(pkg);
            if (unfinished) {
                SayHistory(id, "a git %s is not finished in %s: the developer ends it first", unfinished, RelPath(pkg));
                *copyFailed = true;
            } else if (dirty) {
                char *message = head ? strdup(nob_temp_sprintf("Hand edits before request %s", Slug(id)))
                                     : strdup(nob_temp_sprintf("Start the history of %s (before request %s)", name, id));
                committed = CommitAll(pkg, message);
                if (committed) {
                    char *sha = GitLine(pkg, NULL, "rev-parse", "--short", "HEAD", NULL);
                    SayHistory(id, "committed %s %s as %s \"%s\"", head ? "the hand edits in" : "the files of",
                               RelPath(pkg), sha ? sha : "?", message);
                    free(sha);
                }
                free(message);
                // (only a lock in the way: the request must not work in the real package because of that)
                char *lock = committed ? NULL : GitLine(pkg, NULL, "rev-parse", "--path-format=absolute", "--git-path", "index.lock", NULL);
                if (lock && access(lock, F_OK) == 0) {
                    SayHistory(id, "%s exists: another git works in the package, or was killed there (then the developer removes it)", lock);
                    *copyFailed = true;
                }
                free(lock);
            }
            // (a clean package without an identity too: its request's commit could not be made)
            char *base = committed && !*copyFailed && HasIdentity(pkg) ? GitLine(pkg, NULL, "rev-parse", "HEAD", NULL) : NULL;
            if (base) {
                char *abs = PackageAbs(pkg), *copy = MakeCopy(d, id, abs, base);
                nob_sb_appendf(&lines, "map-repo own\nbase-map %s\n", base);
                if (copy) nob_sb_appendf(&lines, "work %s\n", copy);
                else *copyFailed = true;
                free(copy);
                free(abs);
            } else if (!*copyFailed) {
                // no commit possible (no identity): the state as a tree, the request gets a patch only
                const char *paths[] = {"."};
                char *tree = IndexTree(pkg, mapIndex, paths, 1);
                const char *why = CommitFailure(pkg);
                if (tree) {
                    nob_sb_appendf(&lines, "map-repo own-uncommitted %s\nbase-map-tree %s\n", why, tree);
                    SayHistory(id, "commit failed: %s: the request gets a patch only", why);
                } else {
                    nob_sb_appendf(&lines, "map-repo none: %s\n", why);
                    SayHistory(id, "none: %s, and the package's state can't be read (see git.log)", why);
                }
                free(tree);
            }
            free(base);
            free(status);
        }
        free(top);
    }

    // the code tree, for every request (a code.patch only when it changes)
    char *code = ToolInPath("git") ? CodeTree(bundleAbs) : NULL;
    if (code) nob_sb_appendf(&lines, "base-code %s\n", code);
    free(code);
    char *r3d = ToolInPath("git") ? R3dTree(bundleAbs) : NULL;
    if (r3d) nob_sb_appendf(&lines, "base-r3d %s\n", r3d);
    free(r3d);

    free(mapIndex);
    free(pkg);
    free(bundleAbs);
    free(gGitLog);
    gGitLog = NULL;
    nob_sb_append_null(&lines);
    return lines.items;
}

// Writes the commit message file <bundle>/commit-msg.txt: "<slug>: <line 1 of result.md>" (cut to 100
// characters, control bytes dropped), a blank line, "Request: <id>", "State: <state>". A landed part's (partLine not
// NULL): "<slug> (part <n>): <partLine>". Returns its path (heap string).
static char *WriteCommitMessage(const char *bundleAbs, const char *id, const char *state, size_t part, const char *partLine)
{
    char *line1 = partLine ? strdup(partLine) : FirstLine(nob_temp_sprintf("%s/result.md", bundleAbs));
    char *subject = strdup(partLine ? nob_temp_sprintf("%s (part %zu): %s", Slug(id), part, line1)
                                    : nob_temp_sprintf("%s: %s", Slug(id), *line1 ? line1 : "(no result.md)"));
    char *w = subject;
    for (char *r = subject; *r; r++) {
        if ((unsigned char)*r >= 0x20 && *r != 0x7f) *w++ = *r;
    }
    *w = '\0';
    // longer than 100 characters: the first 97 (whole characters of the locale, never a cut UTF-8 sequence)
    // and "..." (the text is longer than those 97 characters by at least 3 bytes, so it fits in place)
    size_t chars = 0;
    CharPrefix(subject, 100, &chars);
    if (chars > 100) memcpy(subject + CharPrefix(subject, 97, &chars), "...", 4);
    char *path = strdup(nob_temp_sprintf("%s/commit-msg.txt", bundleAbs));
    const char *text = nob_temp_sprintf("%s\n\nRequest: %s\nState: %s\n", subject, id, state);
    WriteByRename(path, text, strlen(text));
    free(subject);
    free(line1);
    return path;
}

// code.patch: the code's difference from the claim's trees (baseCode, and MR3D's baseR3d; NULL: not known), all
// paths from the main repo's root. False when there is none.
static bool WriteCodePatch(const char *bundleAbs, const char *baseCode, const char *baseR3d)
{
    char *code = baseCode ? CodeTree(bundleAbs) : NULL, *r3d = baseR3d ? R3dTree(bundleAbs) : NULL;
    Nob_Cmd args = {0};
    Nob_String_Builder patch = {0};
    bool ok = true;
    if (code && strcmp(code, baseCode) != 0) {
        nob_cmd_append(&args, "diff-tree", "-p", "--binary", baseCode, code);
        ok = GitRun(CodeRepo(), NULL, &args, &patch) == 0;
    }
    if (r3d && strcmp(r3d, baseR3d) != 0) {
        args.count = 0;
        nob_cmd_append(&args, "diff-tree", "-p", "--binary", "--src-prefix=a/submodules/mr3d/",
                       "--dst-prefix=b/submodules/mr3d/", baseR3d, r3d);
        ok = GitRun(R3dRepo(), NULL, &args, &patch) == 0 && ok;
    }
    bool wrote = ok && patch.count > 0;
    if (wrote) WriteByRename(nob_temp_sprintf("%s/code.patch", bundleAbs), patch.items, patch.count);
    nob_sb_free(patch);
    nob_cmd_free(args);
    free(code);
    free(r3d);
    return wrote;
}

// The history at the end of a request (docs/request-queue.md section 4a): the commit in the package's
// repository (state: done / failed / cancelled / interrupted), map.patch, code.patch, commit.txt. Says the
// result in one line ("<id>: commit=... patch=..."). A bundle without a claim.txt (never started) gets
// nothing; one without a map-repo line (claimed by an older request-queue) gets one line saying so.
// unapproved: the code changed without the developer's approval, a line of its own in commit.txt.
static void FinishHistory(const char *d, const char *id, const char *state, bool unapproved)
{
    if (!IsFile(nob_temp_sprintf("%s/claim.txt", d))) return;
    char *repoKind = ClaimValue(d, "map-repo ");
    if (!repoKind) {
        SayHistory(id, "claimed by an older request-queue (no map-repo line in claim.txt): no commit, no patch");
        return;
    }
    char *bundleAbs = AbsDir(d);
    gGitLog = strdup(nob_temp_sprintf("%s/git.log", bundleAbs));
    char *pkg = JsonStr(d, "package");
    char *baseMap = ClaimValue(d, "base-map ");
    char *baseTree = ClaimValue(d, "base-map-tree ");
    char *baseCode = ClaimValue(d, "base-code ");
    char *baseR3d = ClaimValue(d, "base-r3d ");
    char *mapIndex = PrivateIndex(bundleAbs, "map-index");
    const char *mapPatch = nob_temp_sprintf("%s/map.patch", bundleAbs);
    char *mapPatchPath = strdup(mapPatch);
    char *commit = strdup("none");     // the commit= word
    char *why = NULL;                  // commit=failed: why
    bool patchMap = false, patchCode = false;
    bool baseline = false, changed = false;  // a baseline that could be compared; something changed since
    Nob_String_Builder patch = {0};

    if (baseMap && strncmp(repoKind, "own", 3) == 0) {
        // own repository with a base commit: add -A, commit when the tree differs from HEAD's
        char *baseTreeOf = GitLine(pkg, NULL, "rev-parse", nob_temp_sprintf("%s^{tree}", baseMap), NULL);
        bool added = Git(pkg, NULL, "add", "-A", NULL) == 0;
        char *tree = added ? GitLine(pkg, NULL, "write-tree", NULL) : NULL;
        char *headTree = GitLine(pkg, NULL, "rev-parse", "HEAD^{tree}", NULL);
        baseline = tree && baseTreeOf;
        changed = baseline && strcmp(tree, baseTreeOf) != 0;
        if (!baseline) {
            why = strdup("the package's repository can't be read (see git.log)");
        } else if (changed) {
            bool committed = headTree && strcmp(tree, headTree) == 0;  // (already committed by hand)
            if (!committed) {
                char *msg = WriteCommitMessage(bundleAbs, id, state, 0, NULL);
                committed = Git(pkg, NULL, "-c", "user.useConfigOnly=true", "commit", "-q", "-F", msg, NULL) == 0;
                free(msg);
                if (committed) {
                    free(commit);
                    commit = GitLine(pkg, NULL, "rev-parse", "--short", "HEAD", NULL);
                    if (!commit) commit = strdup("?");
                } else {
                    why = strdup(CommitFailure(pkg));
                    Git(pkg, NULL, "reset", "-q", NULL);  // (unstage again: the files stay as they are)
                }
            }
            if (committed) {
                Nob_Cmd args = {0};
                nob_cmd_append(&args, "format-patch", "--stdout", "--binary", nob_temp_sprintf("%s..HEAD", baseMap));
                patchMap = GitRun(pkg, NULL, &args, &patch) == 0;
                nob_cmd_free(args);
            } else {
                // no commit: the diff of the two trees (the tree was written from the index before the reset)
                Nob_Cmd args = {0};
                nob_cmd_append(&args, "diff-tree", "-p", "--binary", baseTreeOf, tree);
                patchMap = GitRun(pkg, NULL, &args, &patch) == 0;
                nob_cmd_free(args);
            }
        }
        free(headTree);
        free(tree);
        free(baseTreeOf);
    } else if (baseTree) {
        // patch only (tracked by another repository, or no commit possible at the claim): the package's
        // state now as a tree in the same private index, diffed with the claim's, paths relative to it
        const char *paths[] = {"."};
        char *tree = IndexTree(pkg, mapIndex, paths, 1);
        char *prefix = GitLine(pkg, NULL, "rev-parse", "--show-prefix", NULL);
        if (strncmp(repoKind, "tracked", 7) == 0) why = strdup("tracked by another repository: a patch only");
        else why = strdup(strchr(repoKind, ' ') ? strchr(repoKind, ' ') + 1 : repoKind);  // (the claim's reason)
        baseline = tree && prefix;
        changed = baseline && strcmp(tree, baseTree) != 0;
        if (changed) {
            Nob_Cmd args = {0};
            nob_cmd_append(&args, "diff-tree", "-p", "--binary");
            if (*prefix) nob_cmd_append(&args, nob_temp_sprintf("--relative=%s", prefix));
            nob_cmd_append(&args, baseTree, tree, "--", ".");
            patchMap = GitRun(pkg, NULL, &args, &patch) == 0;
            nob_cmd_free(args);
        } else if (!baseline) {
            free(why);
            why = strdup("the package's repository can't be read (see git.log)");
        }
        free(prefix);
        free(tree);
    } else {
        why = strdup(repoKind);  // "none: <why>"
    }

    // map.patch: the patch, or "no changes" when nothing changed since the baseline
    if (changed && patchMap && patch.count > 0) {
        WriteByRename(mapPatchPath, patch.items, patch.count);
    } else if (baseline && !changed) {
        WriteByRename(mapPatchPath, "no changes\n", 11);
        patchMap = true;
    } else {
        patchMap = false;
    }

    // code.patch: only when the code tree changed
    patchCode = WriteCodePatch(bundleAbs, baseCode, baseR3d);

    // commit.txt and the line: failed only when a commit was due and didn't happen (patch-only kinds and
    // "none" say commit=none with their reason)
    bool failed = why && strncmp(why, "none", 4) != 0 && strncmp(why, "tracked", 7) != 0 && (changed || !baseline);
    const char *patchWord = patchMap ? (patchCode ? "map+code" : "map") : (patchCode ? "code" : "none");
    Nob_String_Builder text = {0};
    if (failed) nob_sb_appendf(&text, "commit failed: %s\n", why);
    else nob_sb_appendf(&text, "commit %s\n", commit);
    nob_sb_appendf(&text, "patch %s\n", patchWord);
    if (unapproved) nob_sb_append_cstr(&text, "code changed without approval\n");
    WriteByRename(nob_temp_sprintf("%s/commit.txt", bundleAbs), text.items, text.count);
    if (failed) SayHistory(id, "commit=failed: %s patch=%s", why, patchWord);
    else if (why) SayHistory(id, "commit=none (%s) patch=%s", why, patchWord);
    else SayHistory(id, "commit=%s patch=%s", commit, patchWord);

    nob_sb_free(text);
    nob_sb_free(patch);
    free(why);
    free(commit);
    free(mapPatchPath);
    free(mapIndex);
    free(baseCode);
    free(baseR3d);
    free(baseTree);
    free(baseMap);
    free(pkg);
    free(repoKind);
    free(bundleAbs);
    free(gGitLog);
    gGitLog = NULL;
}

// The commit= and patch= words of a bundle's commit.txt: "<short sha>" / "none" / "failed", and "map" /
// "map+code" / "code" / "none". Heap strings.
static void CommitWords(const char *d, char **commit, char **patch)
{
    Nob_String_Builder sb = {0};
    *commit = NULL;
    *patch = NULL;
    if (ReadFile(nob_temp_sprintf("%s/commit.txt", d), &sb)) {
        nob_sb_append_null(&sb);
        for (char *line = sb.items; *line;) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = '\0';
            if (strncmp(line, "commit failed", 13) == 0 && !*commit) *commit = strdup("failed");
            else if (strncmp(line, "commit ", 7) == 0 && !*commit) *commit = strndup(line + 7, strcspn(line + 7, " "));
            else if (strncmp(line, "patch ", 6) == 0 && !*patch) *patch = strndup(line + 6, strcspn(line + 6, " "));
            if (!nl) break;
            line = nl + 1;
        }
    }
    nob_sb_free(sb);
    if (!*commit) *commit = strdup("none");
    if (!*patch) *patch = strdup("none");
}

// #endregion

// #region The usage limit (docs/request-queue.md, "Usage limit and the fallback account")

// The value of the top-level string key `key` in a JSON text (the StopFailure hook's stdin), unescaped
// just enough for matching words and a time (\" \\ \n \t; \uXXXX becomes a blank). Heap string, or NULL
// when the key is missing. The text is data: only the error word and a reset time are taken from it.
static char *JsonField(const char *json, const char *key)
{
    const char *want = nob_temp_sprintf("\"%s\"", key);
    for (const char *p = strstr(json, want); p; p = strstr(p + 1, want)) {
        const char *q = p + strlen(want);
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
        if (*q != ':') continue;
        q++;
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
        if (*q != '"') return NULL;
        Nob_String_Builder sb = {0};
        for (q++; *q && *q != '"'; q++) {
            if (*q != '\\') { nob_da_append(&sb, *q); continue; }
            q++;
            if (!*q) break;
            if (*q == 'n' || *q == 't' || *q == 'r') nob_da_append(&sb, ' ');
            else if (*q == 'u') {
                nob_da_append(&sb, ' ');
                for (int i = 0; i < 4 && q[1]; i++) q++;
            } else nob_da_append(&sb, *q);
        }
        nob_sb_append_null(&sb);
        return sb.items;
    }
    return NULL;
}

// The reset time in Claude Code's limit text ("resets 3:45pm", "resets Mon 12:00am", "resets 3pm",
// "resets 15:45", "resets Dec 22, 10am"): the next such local time after `at`; 0 when the text has none. The same rules as
// ParseReset in src/launcher.c (the classifier's text): keep the two in step.
static time_t ResetFromText(const char *text, time_t at)
{
    static const char *const DAYS[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
    for (const char *p = text; p && *p; p++) {
        if (strncasecmp(p, "resets", 6) != 0) continue;
        const char *q = p + 6;
        while (*q == ' ' || *q == '\t') q++;
        if (strncasecmp(q, "at ", 3) == 0) q += 3;
        int wday = -1;
        for (int d = 0; d < 7; d++) {
            if (wday < 0 && strncasecmp(q, DAYS[d], 3) == 0) {
                wday = d;
                q += 3;
                while (isalpha((unsigned char)*q)) q++;  // (Monday, Mon)
                while (*q == ' ' || *q == ',') q++;
            }
        }
        // a date ("resets Dec 22, 10am": the weekly limit's text): the month's name and the day
        static const char *const MONTHS[] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec" };
        int mon = -1, mday = 0;
        for (int m = 0; m < 12 && mon < 0; m++) {
            if (strncasecmp(q, MONTHS[m], 3) != 0) continue;
            const char *r = q + 3;
            while (isalpha((unsigned char)*r)) r++;         // (December, Dec)
            while (*r == ' ' || *r == '.') r++;
            int d = 0;
            while (isdigit((unsigned char)*r) && d < 100) d = d * 10 + (*r++ - '0');
            if (d < 1 || d > 31) break;
            while (isalpha((unsigned char)*r)) r++;         // (22nd)
            while (*r == ' ' || *r == ',') r++;
            if (strncasecmp(r, "at ", 3) == 0) r += 3;
            mon = m;
            mday = d;
            q = r;
        }
        if (!isdigit((unsigned char)*q)) continue;
        int hour = 0, minute = 0;
        // (every digit is read, none added past 4: a longer number is no hour, and must not overflow)
        for (; isdigit((unsigned char)*q); q++) hour = hour < 1000 ? hour * 10 + (*q - '0') : hour;
        if (*q == ':' && isdigit((unsigned char)q[1])) {
            q++;
            for (; isdigit((unsigned char)*q); q++) minute = minute < 1000 ? minute * 10 + (*q - '0') : minute;
        }
        while (*q == ' ') q++;
        bool pm = strncasecmp(q, "pm", 2) == 0, am = strncasecmp(q, "am", 2) == 0;
        if (pm || am) {
            if (hour < 1 || hour > 12) continue;
            hour = hour % 12 + (pm ? 12 : 0);
        }
        if (hour > 23 || minute > 59) continue;
        struct tm tm;
        localtime_r(&at, &tm);
        tm.tm_hour = hour;
        tm.tm_min = minute;
        tm.tm_sec = 0;
        if (mon >= 0) {                                     // that date, this year, else the next
            for (int y = 0; y < 2; y++) {
                struct tm c = tm;
                c.tm_year += y;
                c.tm_mon = mon;
                c.tm_mday = mday;
                c.tm_isdst = -1;
                time_t t = mktime(&c);
                if (t > at && c.tm_mon == mon) return t;
            }
            continue;
        }
        for (int k = 0; k < 8; k++) {  // today, else the next day (that weekday) after `at`
            struct tm c = tm;
            c.tm_mday += k;
            c.tm_isdst = -1;
            time_t t = mktime(&c);
            if (t > at && (wday < 0 || c.tm_wday == wday)) return t;
        }
    }
    return 0;
}

// The session's account: $MONOLITH_ACCOUNT (the editor sets it while a fallback is configured), only
// [A-Za-z0-9._-]. Heap string, or NULL when unset.
static char *Account(void)
{
    const char *v = getenv("MONOLITH_ACCOUNT");
    if (!v || !*v) return NULL;
    char *a = strdup(v);
    if (!a) ToolDie(1, "out of memory");
    for (char *c = a; *c; c++) {
        if (!isalnum((unsigned char)*c) && *c != '.' && *c != '_' && *c != '-') *c = '_';
    }
    return a;
}

// Limit <error> [reset]: appends "<time> account=<label> reset=<time|unknown> error=<error>" to
// .coordinator/limit, logs it and says what happens next. The editor reads the marker (launcher.c,
// AccountsRefresh / CoordinatorLimitCheck) and restarts the coordinator on the next account.
static void MarkLimit(const char *account, const char *error, time_t reset)
{
    char *now = Now();
    char *resetText = reset ? LocalTime("%Y-%m-%dT%H:%M:%S", (struct timespec){reset, 0}) : strdup("unknown");
    const char *line = nob_temp_sprintf("%s account=%s reset=%s error=%s\n", now, account, resetText, error);
    WriteFile(nob_temp_sprintf("%s/limit", gCo), line, strlen(line), true);
    Log("limit %s %s (resets %s)", account, error, resetText);
    printf("limit: %s marked limited (%s, resets %s); the editor restarts the coordinator on the next account\n", account,
           error, resetText);
    free(resetText);
    free(now);
}

// `limit [--hook]`: --hook = from the StopFailure hook, the hook's JSON on stdin (its `error` word, and a
// reset time from `last_assistant_message` / `error_details`); without it the coordinator reports a
// subagent stopped by the limit (error=subagent, reset unknown). Without MONOLITH_ACCOUNT (no fallback
// configured) it says so and exits 1: nobody would act on the marker.
static int LimitCommand(bool hook)
{
    char *account = Account();
    if (!account) {
        printf("limit: no fallback account (the editor sets MONOLITH_ACCOUNT only with MONOLITH_CLAUDE_FALLBACK): nothing to switch to\n");
        return 1;
    }
    const char *error = "subagent";
    time_t reset = 0;
    char *word = NULL;
    if (hook) {
        Nob_String_Builder in = {0};
        char buf[4096];
        for (;;) {
            ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0 || in.count > (1u << 20)) break;  // (a hook's stdin is small; cap it anyway)
            nob_sb_append_buf(&in, buf, (size_t)n);
        }
        nob_sb_append_null(&in);
        word = JsonField(in.items, "error");
        // the error word as an identifier only ([a-z_]), else "unknown"
        bool ok = word && *word;
        for (char *c = word; ok && *c; c++) ok = (*c >= 'a' && *c <= 'z') || *c == '_';
        error = ok ? word : "unknown";
        const char *keys[] = {"last_assistant_message", "error_details"};
        for (size_t k = 0; k < NOB_ARRAY_LEN(keys) && !reset; k++) {
            char *text = JsonField(in.items, keys[k]);
            reset = ResetFromText(text, time(NULL));
            free(text);
        }
        nob_sb_free(in);
    }
    MarkLimit(account, error, reset);
    free(word);
    free(account);
    return 0;
}

// `switch`: the developer's manual switch (`! build/tools/request-queue switch` in the coordinator
// terminal): the running account counts as limited (error=manual, reset unknown).
static int SwitchCommand(void)
{
    char *account = Account();
    if (!account) {
        printf("switch: no fallback account (MONOLITH_CLAUDE_FALLBACK is not set for the editor): nothing to switch to\n");
        return 1;
    }
    MarkLimit(account, "manual", 0);
    free(account);
    return 0;
}

// The newest line of .coordinator/limit: its time (0 = none). Recover uses it to word a stop caused by
// the limit.
static time_t LastLimit(void)
{
    Nob_String_Builder sb = {0};
    time_t at = 0;
    if (ReadFile(nob_temp_sprintf("%s/limit", gCo), &sb)) {
        nob_sb_append_null(&sb);
        for (char *line = sb.items; *line;) {
            char *nl = strchr(line, '\n');
            struct tm tm = {0};
            char *end = strptime(line, "%Y-%m-%dT%H:%M:%S", &tm);
            // (a classifier's line, error=classifier, never stopped a coordinator: not counted)
            bool classifier = nl ? memmem(line, (size_t)(nl - line), " error=classifier", 17) != NULL
                                 : strstr(line, " error=classifier") != NULL;
            if (end && *end == ' ' && !classifier) {
                tm.tm_isdst = -1;
                time_t t = mktime(&tm);
                if (t > at) at = t;
            }
            if (!nl) break;
            line = nl + 1;
        }
    }
    nob_sb_free(sb);
    return at;
}

// #endregion

// #region Requests on one map in parallel: work copies and landing (docs/request-queue.md section 4b)

static bool Seen(Nob_File_Paths *seen, const char *event);
static void AppendBullets(Nob_String_Builder *text, const Nob_String_Builder *lines);
static void ProgramNote(const char *d);
static bool UnapprovedCode(const char *d, const char *commit);
static bool EndRequest(const char *d, const char *cur, const char *to, bool unapproved);
static int Finish(const char *d, const char *to, const char *summary, bool interrupted);

// The most tries of a landing whose package changes under it (step 7 goes back to step 2).
#define LAND_TRIES 5
// The merges of one conflict that may fail (`merge` answers 5 after them).
#define MERGE_TRIES 2
// How long a command waits for another landing on the package (it takes a few seconds: the load check).
#define LAND_LOCK_SECONDS 120
// The most requests worked on at once, without MONOLITH_AI_PARALLEL.
#define MOST_DEFAULT 6
// The GPU memory (MiB) one more request needs for its shots, and what stays free (docs/request-queue.md 4b).
#define GPU_PER_REQUEST 1400
#define GPU_RESERVE 500
// The available memory (MiB) under which 4 and 3 requests are enough, and what one request takes at its peak.
#define MEM_FOR_FOUR 6000
#define MEM_FOR_THREE 3000
#define MEM_PER_REQUEST 1500
// How long the readings of `load` must stay calm before a limit is raised again.
#define LOAD_CALM_SECONDS 300

// Whether the file or folder is there (a broken link counts).
static bool Exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

// Replaces a heap string (NULL clears it).
static void SetText(char **field, const char *value)
{
    char *copy = value ? strdup(value) : NULL;
    free(*field);
    *field = copy;
}

// Tests only: MONOLITH_LAND_STOP=<step> ends the process right after that step of a landing, as a kill would.
static void StopAfter(int step)
{
    const char *want = ToolEnv("MONOLITH_LAND_STOP", "");
    if (*want && atoi(want) == step) {
        fflush(stdout);
        raise(SIGKILL);
    }
}

// The non-empty lines of a file, as heap strings (control bytes dropped); an empty list when it is missing.
static Nob_File_Paths FileLines(const char *path)
{
    Nob_File_Paths lines = {0};
    Nob_String_Builder sb = {0};
    if (ReadFile(path, &sb)) {
        for (size_t i = 0; i < sb.count;) {
            size_t end = i;
            while (end < sb.count && sb.items[end] != '\n') end++;
            Nob_String_Builder line = {0};
            bool blank = true;
            for (size_t k = i; k < end; k++) {
                unsigned char c = (unsigned char)sb.items[k];
                if (c < 0x20 || c == 0x7f) continue;
                nob_da_append(&line, (char)c);
                if (c != ' ') blank = false;
            }
            nob_sb_append_null(&line);
            if (blank) nob_sb_free(line);
            else nob_da_append(&lines, line.items);
            i = end + 1;
        }
    }
    nob_sb_free(sb);
    return lines;
}

// --- landing.txt

// A landing's record. word NULL: there is none (landing=none). While `change` is set, the commits are the truth
// and the copy can be rebuilt from them; without it the copy itself is the request's change.
typedef struct {
    char *word;                 // waiting (also while the steps run) / conflict / load-failed / merging
    char *what;                 // finish / part
    char *change, *base;        // the request's own change, and what it is relative to
    char *onto, *commit;        // the package's HEAD it is merged with; the new commit (step 6)
    char *merged, *mergedBase;  // a merge agent's result (relative to the onto it merged with), while it lands
    Nob_File_Paths files;       // the files of the conflict
    int tries;                  // the merges started since `onto` last moved
} Landing;

static void FreeLanding(Landing *l)
{
    char *all[] = {l->word, l->what, l->change, l->base, l->onto, l->commit, l->merged, l->mergedBase};
    for (size_t i = 0; i < NOB_ARRAY_LEN(all); i++) free(all[i]);
    FreeNames(&l->files);
    *l = (Landing){0};
}

static Landing ReadLanding(const char *d)
{
    Landing l = {0};
    Nob_File_Paths lines = FileLines(nob_temp_sprintf("%s/landing.txt", d));
    for (size_t i = 0; i < lines.count; i++) {
        const char *line = lines.items[i];
        size_t n = strcspn(line, " ");
        const char *value = line[n] ? line + n + 1 : "";
        if (i == 0) {
            l.word = strndup(line, n);
            l.what = strndup(value, strcspn(value, " "));
        }
        else if (strncmp(line, "change ", 7) == 0) SetText(&l.change, value);
        else if (strncmp(line, "base ", 5) == 0) SetText(&l.base, value);
        else if (strncmp(line, "onto ", 5) == 0) SetText(&l.onto, value);
        else if (strncmp(line, "commit ", 7) == 0) SetText(&l.commit, value);
        else if (strncmp(line, "merged ", 7) == 0) SetText(&l.merged, value);
        else if (strncmp(line, "merged-base ", 12) == 0) SetText(&l.mergedBase, value);
        else if (strncmp(line, "tries ", 6) == 0) l.tries = atoi(value);
        else if (strncmp(line, "file ", 5) == 0) nob_da_append(&l.files, strdup(value));
    }
    FreeNames(&lines);
    return l;
}

static void WriteLanding(const char *d, const Landing *l)
{
    char *now = Now();
    Nob_String_Builder sb = {0};
    nob_sb_appendf(&sb, "%s %s %s\n", l->word, l->what, now);
    if (l->change) nob_sb_appendf(&sb, "change %s\nbase %s\n", l->change, l->base);
    if (l->merged) nob_sb_appendf(&sb, "merged %s\nmerged-base %s\n", l->merged, l->mergedBase);
    if (l->onto) nob_sb_appendf(&sb, "onto %s\n", l->onto);
    if (l->commit) nob_sb_appendf(&sb, "commit %s\n", l->commit);
    nob_sb_appendf(&sb, "tries %d\n", l->tries);
    for (size_t i = 0; i < l->files.count; i++) nob_sb_appendf(&sb, "file %s\n", l->files.items[i]);
    WriteByRename(nob_temp_sprintf("%s/landing.txt", d), sb.items, sb.count);
    nob_sb_free(sb);
    free(now);
}

// The landing is over (or given up): its files are set aside, so the listing says landing=none.
static void EndLanding(const char *d)
{
    SetAside(d, "landing.txt", "landing-earlier.txt");
    SetAside(d, "landing.md", "landing-earlier.md");
}

// Whether the landing holds its package: nothing else lands there until it is through.
static bool Holds(const char *word)
{
    return word && (strcmp(word, "conflict") == 0 || strcmp(word, "load-failed") == 0 || strcmp(word, "merging") == 0);
}

// --- parts.txt

// The landed parts, "<n> <short sha> <line>" each. PartSha gives a line's sha, PartText its text (heap strings).
static Nob_File_Paths LandedParts(const char *d)
{
    return FileLines(nob_temp_sprintf("%s/parts.txt", d));
}

static char *PartSha(const char *line)
{
    const char *p = line + strcspn(line, " ");
    if (*p) p++;
    return strndup(p, strcspn(p, " "));
}

static char *PartText(const char *line)
{
    const char *p = line + strcspn(line, " ");
    if (*p) p++;
    p += strcspn(p, " ");
    return strdup(*p ? p + 1 : "");
}

// parts.md as the landed parts say it: a part that never landed is done again by the next subagent, so its
// line must not stay.
static void ForgetUnlandedParts(const char *d)
{
    const char *md = nob_temp_sprintf("%s/parts.md", d);
    if (!IsFile(md)) return;
    Nob_File_Paths parts = LandedParts(d);
    Nob_String_Builder sb = {0};
    for (size_t i = 0; i < parts.count; i++) {
        char *text = PartText(parts.items[i]);
        nob_sb_appendf(&sb, "%s\n", text);
        free(text);
    }
    WriteByRename(md, sb.items ? sb.items : "", sb.count);
    nob_sb_free(sb);
    FreeNames(&parts);
}

// --- the open bundles and what a queued one waits for

typedef struct {
    char *id, *dir, *state, *pkg;   // pkg: absolute, "" when the bundle names none
    bool queued, organize, after;   // after: marked @after
    bool copy, code;                // a claimed bundle's: it has a work copy; it may change code
    bool working;                   // its subagent works (claimed, no landing)
} OpenBundle;

struct OpenBundles {
    OpenBundle *items;
    size_t count, capacity;
};

// Whether request.json has the line `  "afterOlder": true,` (the developer's @after).
static bool IsAfterOlder(const char *dir)
{
    return JsonHasLine(dir, "  \"afterOlder\": true,");
}

// Whether the bundle's code change needs no more asking: claimed with `code`, or approved.
static bool MayChangeCode(const char *d)
{
    char *asked = ClaimValue(d, "code-request");
    bool may = asked || strcmp(Decision(d), "approved") == 0;
    free(asked);
    return may;
}

static OpenBundles *LoadOpen(void)
{
    OpenBundles *open = calloc(1, sizeof *open);
    if (!open) ToolDie(1, "out of memory");
    Nob_File_Paths dirs = BundleDirs();
    for (size_t i = 0; i < dirs.count; i++) {
        const char *d = dirs.items[i];
        char *state = StateOf(d);
        if (!*state || Final(state)) {
            free(state);
            continue;
        }
        OpenBundle b = {.id = strdup(Base(d)), .dir = strdup(d), .state = state};
        char *pkg = JsonStr(d, "package");
        b.pkg = *pkg ? PackageAbs(pkg) : strdup("");
        free(pkg);
        b.queued = strcmp(state, "queued") == 0;
        b.organize = IsOrganize(d);
        b.after = IsAfterOlder(d);
        if (Running(state)) {
            char *work = ClaimValue(d, "work ");
            b.copy = work != NULL;
            free(work);
            b.code = MayChangeCode(d);
            Landing l = ReadLanding(d);
            b.working = strcmp(state, "claimed") == 0 && !l.word;
            FreeLanding(&l);
        }
        nob_da_append(open, b);
    }
    FreeNames(&dirs);
    return open;
}

static void FreeOpen(OpenBundles *open)
{
    for (size_t i = 0; i < open->count; i++) {
        OpenBundle *b = &open->items[i];
        free(b->id);
        free(b->dir);
        free(b->state);
        free(b->pkg);
    }
    nob_da_free(*open);
    free(open);
}

// Whether git has an identity to commit with in this repository (the queue never lets it guess one).
static bool HasIdentity(const char *repo)
{
    return Git(repo, NULL, "-c", "user.useConfigOnly=true", "var", "GIT_COMMITTER_IDENT", NULL) == 0 &&
           Git(repo, NULL, "-c", "user.useConfigOnly=true", "var", "GIT_AUTHOR_IDENT", NULL) == 0;
}

// Why requests on this package get no work copy, NULL when they do (map-repo own). It looks only; ClaimHistory
// decides the same way when it makes the baseline. The answers are kept: a listing asks once per queued row.
static const char *NoCopyReason(const char *pkg)
{
    static struct {
        struct { char *pkg; const char *why; } *items;
        size_t count, capacity;
    } known;
    for (size_t i = 0; i < known.count; i++) {
        if (strcmp(known.items[i].pkg, pkg) == 0) return known.items[i].why;
    }
    const char *why = NULL;
    if (!ToolInPath("git")) why = "git not found";
    else if (!IsDir(pkg)) why = "no package folder";
    else {
        if (!Exists(nob_temp_sprintf("%s/.git", pkg))) {
            char *top = GitLine(pkg, NULL, "rev-parse", "--show-toplevel", NULL);
            if (top) {
                char *files = GitLine(pkg, NULL, "ls-files", "--", ".", NULL);
                if ((files && *files) || Git(pkg, NULL, "check-ignore", "-q", ".", NULL) != 0) why = "tracked by another repository";
                free(files);
            }
            free(top);
        }
        if (!why && !HasIdentity(pkg)) why = "no git identity";
    }
    nob_da_reserve(&known, known.count + 1);
    known.items[known.count].pkg = strdup(pkg);
    known.items[known.count].why = why;
    known.count++;
    return why;
}

// The most requests worked on at once (MONOLITH_AI_PARALLEL, a whole number from 1).
static int MostAtOnce(void)
{
    const char *v = ToolEnv("MONOLITH_AI_PARALLEL", "");
    char *end;
    long n = strtol(v, &end, 10);
    return *v && !*end && n >= 1 && n <= 1000 ? (int)n : MOST_DEFAULT;
}

static int Working(const OpenBundles *open)
{
    int n = 0;
    for (size_t i = 0; i < open->count; i++) n += open->items[i].working;
    return n;
}

// What the queued bundle `at` waits for (the listing's ready=, the table in docs/request-queue.md 4b), "yes" when
// it can be claimed. The list is oldest first, so an earlier index is an older request.
static const char *Ready(const OpenBundles *open, size_t at)
{
    const OpenBundle *q = &open->items[at];
    bool blockedSingle = false, blockedOrganize = false, blockedAfter = false, code = false;
    bool single = *q->pkg && NoCopyReason(q->pkg) != NULL;
    for (size_t i = 0; i < open->count; i++) {
        const OpenBundle *o = &open->items[i];
        if (i == at) continue;
        if (!o->queued && o->code) code = true;
        if (!*q->pkg || strcmp(o->pkg, q->pkg) != 0) continue;
        bool ahead = !o->queued || i < at;      // running, or queued before it
        if (ahead && (single || (!o->queued && !o->copy))) blockedSingle = true;
        if (ahead && (q->organize || o->organize)) blockedOrganize = true;
        if (i < at && q->after) blockedAfter = true;
    }
    if (blockedSingle) return "single";
    if (blockedOrganize) return "organize";
    if (blockedAfter) return "after";
    if (code) return "code";
    if (Working(open) >= MostAtOnce()) return "full";
    char *pause = PauseLine();
    bool paused = IsPaused(pause);
    free(pause);
    return paused ? "paused" : "yes";
}

// The listing's fields of section 4b, " work=… landing=… landing-for=… parts=… ready=…", into `out`.
static void CopyFields(const char *d, const OpenBundles *open, Nob_String_Builder *out)
{
    char *state = StateOf(d), *work = Running(state) ? ClaimValue(d, "work ") : NULL;
    Landing l = Running(state) ? ReadLanding(d) : (Landing){0};
    Nob_File_Paths parts = LandedParts(d);
    const char *ready = "-";
    for (size_t i = 0; i < open->count; i++) {
        if (open->items[i].queued && strcmp(open->items[i].id, Base(d)) == 0) ready = Ready(open, i);
    }
    nob_sb_appendf(out, " work=%s landing=%s landing-for=%s parts=%zu ready=%s", work ? work : "none", l.word ? l.word : "none",
                   l.word ? l.what : "none", parts.count, ready);
    FreeNames(&parts);
    FreeLanding(&l);
    free(work);
    free(state);
}

// What one reading of the computer allows. The running requests cause most of the load themselves, so a limit is one
// of three steps instead of following the reading, and it goes up again only after a calm time (docs/request-queue.md
// 4b): two calls in a row never go down and up.
typedef struct {
    const char *name;           // in the state file and behind by=
    double value;               // the reading, larger = busier; only when `known`
    bool known;
    double enter[3], leave[3];  // [1], [2]: from where on the step holds, and below what the reading is calm for it
    int step;                   // 0: no limit, 1: 4 requests, 2: 3 requests
    long busy;                  // when a reading last was not calm for the step (seconds since 1970)
    bool held;                  // the present reading alone would allow more
} LoadLimit;

static const long STEP_ALLOWS[3] = {LONG_MAX, 4, 3};

// The step for the present reading, from the one before (`step`, `busy`). An unknown reading doesn't limit and
// leaves the record as it is.
static void StepLimit(LoadLimit *l, long now)
{
    int want = 0, keep = 0;
    for (int s = 1; s <= 2; s++) {
        if (l->value >= l->enter[s]) want = s;
        if (l->value >= l->leave[s]) keep = s;
    }
    if (l->busy > now) l->busy = now;       // (the clock was set back)
    if (want >= l->step || keep >= l->step) {
        if (want > l->step) l->step = want;
        l->busy = l->step ? now : 0;
    } else if (now - l->busy >= LOAD_CALM_SECONDS) {
        l->step = keep;
        l->busy = l->step ? now : 0;
    }
    l->held = l->step > want;
}

// Reads the steps in .coordinator/load, a line "<name> <step> <busy>" each; a missing or odd file: no steps.
// Returns the text (heap), for WriteSteps.
static char *ReadSteps(LoadLimit *limits, size_t count)
{
    Nob_String_Builder text = {0};
    ReadFile(nob_temp_sprintf("%s/load", gCo), &text);
    nob_sb_append_null(&text);
    for (size_t i = 0; i < count; i++) {
        const char *at = strstr(text.items, nob_temp_sprintf("%s ", limits[i].name));
        int step;
        long busy;
        if (at && sscanf(at + strlen(limits[i].name), " %d %ld", &step, &busy) == 2 && step >= 0 && step <= 2) {
            limits[i].step = step;
            limits[i].busy = busy;
        }
    }
    return text.items;
}

// Writes them, when they differ from the text read (request-runner asks for the load every second).
static void WriteSteps(const LoadLimit *limits, size_t count, const char *was)
{
    Nob_String_Builder text = {0};
    for (size_t i = 0; i < count; i++) nob_sb_appendf(&text, "%s %d %ld\n", limits[i].name, limits[i].step, limits[i].busy);
    if (text.count == strlen(was) && memcmp(text.items, was, text.count) == 0) {
        nob_sb_free(text);
        return;
    }
    // (the process id: two calls at the same time)
    const char *tmp = nob_temp_sprintf("%s/load.tmp.%ld", gCo, (long)getpid()), *path = nob_temp_sprintf("%s/load", gCo);
    if (WriteFile(tmp, text.items, text.count, false) && rename(tmp, path) != 0) ToolErr("%s: %s", path, strerror(errno));
    nob_sb_free(text);
}

// The processes that wait for a drawing slot with a process id in from..to: each has locked the byte at its id
// (src/shotcheck.h). F_GETLK only asks, so it holds up nobody. It names one lock of the range at a time, not always
// the first, so the parts before and behind it are asked for too. -1: can't tell
static long WaitingIn(int fd, long from, long to)
{
    if (from > to) return 0;
    struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = from, .l_len = to - from + 1};
    if (fcntl(fd, F_GETLK, &lock) != 0) return -1;
    if (lock.l_type == F_UNLCK) return 0;
    long at = lock.l_start > from ? (long)lock.l_start : from;
    long before = WaitingIn(fd, from, at - 1), behind = WaitingIn(fd, at + 1, to);
    return before < 0 || behind < 0 ? -1 : before + 1 + behind;
}

static long WaitingShots(void)
{
    int fd = open(nob_temp_sprintf(SHOT_WAIT_FILE, ToolEnv("MONOLITH_SHOT_LOCKS", SHOT_LOCK_FOLDER), (unsigned)getuid()),
                  O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return errno == ENOENT ? 0 : -1;    // (no run ever had to wait)
    long n = WaitingIn(fd, 0, INT_MAX);
    close(fd);
    return n;
}

// The memory programs can still take without swapping, in MiB (/proc/meminfo); -1: not known
static long MemAvailable(void)
{
    Nob_String_Builder text = {0};
    long kb = -1;
    ReadFile("/proc/meminfo", &text);
    nob_sb_append_null(&text);
    const char *at = strstr(text.items, "MemAvailable:");
    if (at && sscanf(at, "MemAvailable: %ld", &kb) != 1) kb = -1;
    nob_sb_free(text);
    return kb < 0 ? -1 : kb / 1024;
}

// A test's replacement of a reading: a number from 0, or anything else ("?") for -1, not known. False: not set.
static bool FakeReading(const char *name, long *value)
{
    const char *fake = ToolEnv(name, "");
    if (*fake) *value = isdigit((unsigned char)*fake) ? strtol(fake, NULL, 10) : -1;
    return *fake != 0;
}

static const char *Reading(long value)
{
    return value >= 0 ? nob_temp_sprintf("%ld", value) : "?";
}

// `load`: how many requests work now and how many should: the smallest number that the ceiling, the free GPU memory,
// the processors, the memory and the shots that wait allow.
static void LoadLine(void)
{
    OpenBundles *open = LoadOpen();
    int working = Working(open), most = MostAtOnce();
    FreeOpen(open);

    // the readings, -1: not known
    long gpuFree = -1, gpuTotal = -1, memory = -1, waiting = -1, threads = sysconf(_SC_NPROCESSORS_ONLN), now = (long)time(NULL);
    if (!FakeReading("MONOLITH_GPU_FREE", &gpuFree) && ToolInPath("nvidia-smi")) {
        Nob_Cmd cmd = {0};
        Nob_String_Builder out = {0};
        nob_cmd_append(&cmd, "timeout", "2", "nvidia-smi", "--query-gpu=memory.free,memory.total", "--format=csv,noheader,nounits");
        int status = ToolCapture(&cmd, &out, (ToolIo){.err = "/dev/null"});
        nob_sb_append_null(&out);
        long a, b;
        if (status == 0 && sscanf(out.items, "%ld , %ld", &a, &b) == 2 && a >= 0) gpuFree = a, gpuTotal = b;
        nob_sb_free(out);
        nob_cmd_free(cmd);
    }
    if (!FakeReading("MONOLITH_MEM_AVAILABLE", &memory)) memory = MemAvailable();
    if (!FakeReading("MONOLITH_SHOTS_WAITING", &waiting)) waiting = WaitingShots();
    FakeReading("MONOLITH_LOAD_TIME", &now);
    // the average over 5 minutes: slow enough not to follow single commands
    double averages[3] = {-1, -1, -1}, cpu;
    const char *fakeCpu = ToolEnv("MONOLITH_CPU_LOAD", "");     // "<load>/<threads>" or "?"
    if (*fakeCpu) {
        if (sscanf(fakeCpu, "%lf/%ld", &averages[1], &threads) != 2) averages[1] = -1;
    } else if (getloadavg(averages, 3) < 2) averages[1] = -1;
    cpu = threads > 0 ? averages[1] : -1;

    // Each step's `leave` is what is left of its `enter` once only as many requests run as the step allows, so their
    // own load can't end the step (docs/request-queue.md 4b)
    double n = most > 5 ? most : 5, t = (double)threads;
    LoadLimit limits[] = {
        {.name = "cpu", .value = cpu, .known = cpu >= 0, .enter = {0, 1.25 * t, 2.5 * t}, .leave = {0, 1.25 * t * 4 / n, 2.5 * t * 3 / 4}},
        // (less memory is busier: negative)
        {.name = "memory", .value = -(double)memory, .known = memory >= 0, .enter = {0, -MEM_FOR_FOUR, -MEM_FOR_THREE},
         .leave = {0, -(MEM_FOR_FOUR + (n - 4) * MEM_PER_REQUEST), -(double)(MEM_FOR_THREE + MEM_PER_REQUEST)}},
        {.name = "shots", .value = (double)waiting, .known = waiting >= 0, .enter = {0, 3, 5}, .leave = {0, 1, 3}},
    };
    char *was = ReadSteps(limits, NOB_ARRAY_LEN(limits));

    long suggest = most, gpu = 3;
    const char *by = "most";
    if (gpuFree >= 0) {
        gpu = working + (gpuFree > GPU_RESERVE ? (gpuFree - GPU_RESERVE) / GPU_PER_REQUEST : 0);
        if (gpu < 2) gpu = 2;
    }
    if (gpu < suggest) suggest = gpu, by = "gpu";
    for (size_t i = 0; i < NOB_ARRAY_LEN(limits); i++) {
        LoadLimit *l = &limits[i];
        if (!l->known) continue;
        StepLimit(l, now);
        if (STEP_ALLOWS[l->step] < suggest) {
            suggest = STEP_ALLOWS[l->step];
            by = l->held ? nob_temp_sprintf("%s-held", l->name) : l->name;
        }
    }
    WriteSteps(limits, NOB_ARRAY_LEN(limits), was);
    free(was);

    printf("load: working=%d most=%d gpu-free=%s gpu-total=%s cpu-load=%s cpu-threads=%s mem-available=%s shots-waiting=%s suggest=%ld by=%s\n",
           working, most, Reading(gpuFree), Reading(gpuTotal), cpu >= 0 ? nob_temp_sprintf("%.1f", cpu) : "?",
           Reading(cpu >= 0 ? threads : -1), Reading(memory), Reading(waiting), suggest, by);
}

// --- the lock

// Takes the package's landing lock (.coordinator/land-<sha1 of its path>.lock), waiting at most `seconds`.
// Returns its descriptor, -1 when another process keeps it. Closing it, or dying, gives it back.
static int LockPackage(const char *pkg, int seconds)
{
    char hex[41];
    Sha1Hex(pkg, strlen(pkg), hex);
    int fd = open(nob_temp_sprintf("%s/land-%s.lock", gCo, hex), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0) ToolDie(1, "the landing lock of %s: %s", RelPath(pkg), strerror(errno));
    for (int i = 0; flock(fd, LOCK_EX | LOCK_NB) != 0; i++) {
        if (i >= seconds * 10) {
            close(fd);
            return -1;
        }
        nanosleep(&(struct timespec){0, 100000000L}, NULL);
    }
    return fd;
}

// --- the copies

// Whether `path` is the copy of this bundle id: <somewhere>/request-work/<id>/<one folder name>. Everything that
// removes or rewrites a copy asks this first, so it never touches another folder.
static bool IsCopyPath(const char *path, const char *id)
{
    const char *name = Base(path);
    const char *tail = nob_temp_sprintf("/request-work/%s/%s", id, name);
    size_t n = strlen(path), t = strlen(tail);
    return path[0] == '/' && *id && *name && strcmp(name, "..") != 0 && strcmp(name, ".") != 0 && n > t &&
           strcmp(path + n - t, tail) == 0;
}

// The path of a new copy. Heap string.
static char *CopyPath(const char *id, const char *pkg)
{
    char *scratch = MonoScratchDir();
    if (!scratch) ToolDie(1, "no scratch folder for the work copy: %s", strerror(errno));
    char *path = strdup(nob_temp_sprintf("%s/request-work/%s/%s", scratch, id, Base(pkg)));
    free(scratch);
    return path;
}

// Removes the copy of a bundle (its worktree entry in the package's repository too), then its empty id folder.
// False when it is still there.
static bool RemoveCopy(const char *id, const char *pkg, const char *copy)
{
    if (!IsCopyPath(copy, id)) {
        ToolErr("%s: %s is not its work copy: left alone", id, copy);
        return false;
    }
    // (-f twice: also one whose `worktree add` was killed, which git keeps locked)
    Git(pkg, NULL, "worktree", "remove", "-f", "-f", copy, NULL);
    if (Exists(copy)) rmdir(copy);      // (an empty folder git doesn't know: only that goes)
    if (Exists(copy)) {
        ToolErr("%s: its work copy %s could not be removed", id, copy);
        return false;
    }
    char *parent = strndup(copy, strlen(copy) - strlen(Base(copy)) - 1);
    rmdir(parent);
    free(parent);
    return true;
}

// Whether the folder is a work tree of its own (with its .git file gone, git would find a repository above it).
static bool IsWorkTree(const char *copy)
{
    if (!IsDir(copy)) return false;
    char *top = GitLine(copy, NULL, "rev-parse", "--show-toplevel", NULL), *real = realpath(copy, NULL);
    bool ok = top && real && strcmp(top, real) == 0;
    free(top);
    free(real);
    return ok;
}

static char *WorkBase(const char *d)
{
    return FirstLine(nob_temp_sprintf("%s/work-base", d));
}

static void WriteWorkBase(const char *d, const char *commit)
{
    const char *line = nob_temp_sprintf("%s\n", commit);
    WriteByRename(nob_temp_sprintf("%s/work-base", d), line, strlen(line));
}

// Makes the copy of the package at `commit` (a detached work tree). Heap string, NULL on failure.
static char *MakeCopy(const char *d, const char *id, const char *pkg, const char *commit)
{
    char *copy = CopyPath(id, pkg);
    char *parent = strndup(copy, strlen(copy) - strlen(Base(copy)) - 1);
    bool ok = !Exists(copy) || RemoveCopy(id, pkg, copy);       // (one left by a claim that was killed)
    ok = ok && ToolMkdirP(parent) && Git(pkg, NULL, "worktree", "add", "-q", "-f", "--detach", copy, commit, NULL) == 0 && IsWorkTree(copy);
    free(parent);
    if (ok) {
        WriteWorkBase(d, commit);
        return copy;
    }
    free(copy);
    return NULL;
}

// The state of the copy's files as a tree, in the bundle's private index, read from `base` and never from the
// copy's HEAD: a subagent may have committed there although it must not. Heap string, NULL on failure.
static char *CopyTree(const char *d, const char *copy, const char *base)
{
    if (!IsWorkTree(copy)) return NULL;
    char *bundle = AbsDir(d), *index = PrivateIndex(bundle, "map-index"), *tree = NULL;
    if (Git(copy, index, "read-tree", base, NULL) == 0 && Git(copy, index, "add", "-A", "--", ".", NULL) == 0)
        tree = GitLine(copy, index, "write-tree", NULL);
    free(index);
    free(bundle);
    return tree;
}

// A git path of the repository (`index.lock`), absolute. Heap string, NULL on failure.
static char *GitPath(const char *repo, const char *name)
{
    return GitLine(repo, NULL, "rev-parse", "--path-format=absolute", "--git-path", name, NULL);
}

// What the copy's files are relative to: work-base, or an older commit when a subagent checked one out there
// although it must not (against work-base every request that landed since that commit would look undone by this one).
// Files it brought along from work-base are then part of the change, which the merge finds in the package already.
static char *CopyBase(const char *d, const char *copy)
{
    char *base = WorkBase(d), *head = IsWorkTree(copy) ? GitLine(copy, NULL, "rev-parse", "HEAD", NULL) : NULL;
    if (head && strcmp(head, base) != 0) {
        char *common = GitLine(copy, NULL, "merge-base", base, head, NULL);
        if (common && *common) {
            free(base);
            base = common;
        } else {
            free(common);
        }
    }
    free(head);
    return base;
}

// The locks a killed git left in the copy: nobody else works in it during a landing.
static void ClearCopyLocks(const char *copy)
{
    static const char *const LOCKS[] = {"index.lock", "HEAD.lock"};
    for (size_t i = 0; i < NOB_ARRAY_LEN(LOCKS); i++) {
        char *lock = GitPath(copy, LOCKS[i]);
        if (lock && Exists(lock)) unlink(lock);
        free(lock);
    }
}

// Puts the tree into the copy's files, its HEAD and work-base to `head`. Whatever was in the copy is overwritten:
// the caller has it as a commit. A copy that is gone is made again.
static bool PutCopy(const char *d, const char *id, const char *pkg, const char *copy, const char *tree, const char *head)
{
    if (!IsCopyPath(copy, id)) return false;
    if (!IsWorkTree(copy)) {
        char *made = Exists(copy) ? NULL : MakeCopy(d, id, pkg, head);
        bool same = made && strcmp(made, copy) == 0;
        free(made);
        if (!same) return false;
    }
    ClearCopyLocks(copy);
    // the files first into the index, so read-tree also takes away those the tree doesn't have
    if (Git(copy, NULL, "add", "-A", NULL) != 0 || Git(copy, NULL, "read-tree", "--reset", "-u", tree, NULL) != 0 ||
        Git(copy, NULL, "update-ref", "--no-deref", "HEAD", head, NULL) != 0) return false;
    WriteWorkBase(d, head);
    return true;
}

// A commit object of the queue's own (never in a history): `tree` on `parent`. Heap string, NULL on failure.
static char *HoldTree(const char *pkg, const char *tree, const char *parent)
{
    return GitLine(pkg, NULL, "-c", "user.name=monolith request-queue", "-c", "user.email=request-queue@localhost", "commit-tree", tree, "-p",
                   parent, "-m", "A request's change, held for its landing", NULL);
}

static char *TreeOf(const char *pkg, const char *commit)
{
    return GitLine(pkg, NULL, "rev-parse", "-q", "--verify", nob_temp_sprintf("%s^{tree}", commit), NULL);
}

// The request's change that has not landed: its tree and what it is relative to, from the landing's record while
// that holds it, else from the copy's files. False when neither can be read.
static bool OwnChange(const char *d, const char *pkg, const char *copy, const Landing *l, char **tree, char **base)
{
    if (l->change) {
        *tree = TreeOf(pkg, l->change);
        *base = strdup(l->base);
    } else {
        *base = CopyBase(d, copy);
        *tree = CopyTree(d, copy, *base);
    }
    if (*tree) return true;
    free(*base);
    *base = NULL;
    return false;
}

// Changed for a bundle with a copy: its files against work-base (another request's landing never counts), the
// code against the claim. The same lines and result as Changed.
static int ChangedCopy(const char *d, const char *copy, Nob_String_Builder *out)
{
    char *name = JsonStr(d, "package"), *pkg = PackageAbs(name), *tree = NULL, *base = NULL;
    Landing l = ReadLanding(d);
    int changed = 0;
    if (!OwnChange(d, pkg, copy, &l, &tree, &base)) {
        nob_sb_append_cstr(out, "no work copy: unknown\n");
        changed = 1;
    } else {
        Nob_Cmd args = {0};
        Nob_String_Builder list = {0};
        nob_cmd_append(&args, "diff-tree", "-r", "-z", "--no-renames", "--name-status", base, tree);
        if (GitRun(pkg, NULL, &args, &list) != 0) {
            nob_sb_append_cstr(out, "the work copy can't be compared: unknown\n");
            changed = 1;
        }
        // "<letter>\0<path>\0", again and again
        for (size_t i = 0; i < list.count;) {
            char letter = list.items[i];
            i += strnlen(list.items + i, list.count - i) + 1;
            if (i >= list.count) break;
            size_t n = strnlen(list.items + i, list.count - i);
            nob_sb_appendf(out, "%s %.*s\n", letter == 'A' ? "added:  " : letter == 'D' ? "removed:" : "changed:", (int)n, list.items + i);
            changed = 1;
            i += n + 1;
        }
        nob_sb_free(list);
        nob_cmd_free(args);
    }
    if (CodeChanged(d)) {
        nob_sb_append_cstr(out, "changed: code (C, shaders, build, docs outside maps/)\n");
        changed = 1;
    }
    FreeLanding(&l);
    free(tree);
    free(base);
    free(pkg);
    free(name);
    return changed;
}

// --- the steps of a landing

// Step 2: commits the hand edits in the real package, if any. Returns its HEAD (heap string), NULL on failure
// with the reason in *why.
static char *CommitHandEdits(const char *pkg, const char *id, const char **why)
{
    const char *unfinished = UnfinishedGit(pkg);
    if (unfinished) {
        *why = strdup(nob_temp_sprintf("a git %s is not finished in %s: the developer ends it first (git -C %s status)", unfinished, RelPath(pkg), RelPath(pkg)));
        return NULL;
    }
    char *status = GitLine(pkg, NULL, "status", "--porcelain", NULL);
    bool ok = status != NULL;
    if (ok && *status) {
        char *message = strdup(nob_temp_sprintf("Hand edits before request %s", Slug(id)));
        ok = CommitAll(pkg, message);
        if (ok) {
            char *sha = GitLine(pkg, NULL, "rev-parse", "--short", "HEAD", NULL);
            SayHistory(id, "committed the hand edits in %s as %s \"%s\"", RelPath(pkg), sha ? sha : "?", message);
            free(sha);
        }
        free(message);
    }
    free(status);
    char *head = ok ? GitLine(pkg, NULL, "rev-parse", "HEAD", NULL) : NULL;
    if (!head) {
        // a lock left by a killed git, or the developer's git at work: whose it is can't be known from here
        char *lock = GitPath(pkg, "index.lock");
        *why = lock && Exists(lock) ? strdup(nob_temp_sprintf("%s exists: another git works in the package, or was killed there (then the developer removes it)", lock))
                                    : strdup(nob_temp_sprintf("the hand edits in the package can't be committed: %s", CommitFailure(pkg)));
        free(lock);
    }
    return head;
}

// Writes the blob <commit>:<path> to a file, with a newline at its end (two files that differ only there would
// not merge). False when the commit doesn't have it (the file is then empty) and `need` is set.
static bool WriteBlob(const char *pkg, const char *commit, const char *path, const char *file, bool need)
{
    Nob_Cmd args = {0};
    Nob_String_Builder text = {0};
    nob_cmd_append(&args, "cat-file", "blob", nob_temp_sprintf("%s:%s", commit, path));
    bool ok = GitRun(pkg, NULL, &args, &text) == 0;
    nob_cmd_free(args);
    if (!ok) text.count = 0;
    if (text.count > 0 && text.items[text.count - 1] != '\n') nob_da_append(&text, '\n');
    bool wrote = WriteFile(file, text.items ? text.items : "", text.count, false);
    nob_sb_free(text);
    return wrote && (ok || !need);
}

// The marker length of our own file merges: longer than any line of a document that could look like one.
#define MARKER 60

// MAP.md and ASSETS.md, where both sides only added lines at the same place: both are kept, the package's (the
// earlier landing's) first. Returns the merged blob (heap string), NULL when any overlap changed a line.
static char *KeepBoth(const char *d, const char *pkg, const char *base, const char *onto, const char *change, const char *path)
{
    char *bundle = AbsDir(d), *files[3], *blob = NULL;
    const char *names[3] = {"merge-package.txt", "merge-base.txt", "merge-change.txt"}, *commits[3] = {onto, base, change};
    bool ok = true;
    for (int i = 0; i < 3; i++) {
        files[i] = strdup(nob_temp_sprintf("%s/%s", bundle, names[i]));
        ok = ok && WriteBlob(pkg, commits[i], path, files[i], i != 1);
    }
    Nob_Cmd args = {0};
    Nob_String_Builder merged = {0}, kept = {0};
    nob_cmd_append(&args, "merge-file", "-p", "-q", "--diff3", nob_temp_sprintf("--marker-size=%d", MARKER), files[0], files[1], files[2]);
    int status = ok ? GitRun(pkg, NULL, &args, &merged) : 255;
    nob_cmd_free(args);
    ok = ok && status < 128;        // (the number of conflicts; an error is above)
    // side: 0 outside a conflict, '<' the package's lines, '|' the base's, '=' the change's
    char side = 0;
    for (size_t i = 0; ok && i < merged.count;) {
        size_t end = i, run = 0;
        while (end < merged.count && merged.items[end] != '\n') end++;
        while (i + run < end && merged.items[i + run] == merged.items[i]) run++;
        char c = merged.items[i];
        if (run >= MARKER && strchr("<|=>", c)) side = c == '>' ? 0 : c;
        else if (side == '|') ok = false;       // a line both sides replaced
        else nob_sb_append_buf(&kept, merged.items + i, (end < merged.count ? end + 1 : end) - i);
        i = end + 1;
    }
    if (ok && WriteFile(files[0], kept.items ? kept.items : "", kept.count, false))
        blob = GitLine(pkg, NULL, "hash-object", "-w", "--no-filters", "--", files[0], NULL);
    nob_sb_free(merged);
    nob_sb_free(kept);
    for (int i = 0; i < 3; i++) free(files[i]);
    free(bundle);
    return blob;
}

// Step 3: the merge of `change` (relative to base) with `onto`, as a tree; no work folder is touched. The files git
// can't merge go into `files` (the tree holds them with its markers). Heap string, NULL on failure.
static char *MergeTrees(const char *d, const char *pkg, const char *base, const char *onto, const char *change, Nob_File_Paths *files)
{
    FreeNames(files);
    Nob_Cmd args = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&args, "merge-tree", "--write-tree", "--name-only", "--no-messages", "-z", nob_temp_sprintf("--merge-base=%s", base), onto, change);
    int status = GitRun(pkg, NULL, &args, &out);
    nob_cmd_free(args);
    char *tree = NULL;
    if (status == 0 || status == 1) {
        // "<tree>\0", then each file of a conflict
        for (size_t i = 0; i < out.count;) {
            size_t n = strnlen(out.items + i, out.count - i);
            if (n && !tree) tree = strndup(out.items + i, n);
            else if (n) nob_da_append(files, strndup(out.items + i, n));
            i += n + 1;
        }
    }
    nob_sb_free(out);
    if (!tree || !files->count) return tree;

    char *bundle = AbsDir(d), *index = PrivateIndex(bundle, "map-index");
    for (size_t i = 0; i < files->count;) {
        const char *path = files->items[i];
        char *blob = strcmp(path, "MAP.md") == 0 || strcmp(path, "ASSETS.md") == 0 ? KeepBoth(d, pkg, base, onto, change, path) : NULL;
        char *next = NULL;
        if (blob && Git(pkg, index, "read-tree", tree, NULL) == 0 &&
            Git(pkg, index, "update-index", "--add", "--cacheinfo", nob_temp_sprintf("100644,%s,%s", blob, path), NULL) == 0)
            next = GitLine(pkg, index, "write-tree", NULL);
        free(blob);
        if (!next) {
            i++;
            continue;
        }
        free(tree);
        tree = next;
        free((char *)files->items[i]);
        memmove(&files->items[i], &files->items[i + 1], (files->count - i - 1) * sizeof files->items[0]);
        files->count--;
    }
    free(index);
    free(bundle);
    return tree;
}

typedef enum { LOADS, LOADS_NOT, LOAD_UNKNOWN } LoadResult;

// Step 5: whether monolith loads the package in `folder`. *message: its error (paths relative to the folder), or
// why it could not be asked. Heap string, NULL when it loads.
static LoadResult LoadCheck(const char *folder, char **message)
{
    *message = NULL;
    const char *program = nob_temp_sprintf("%s/build/linux/monolith", gToolRoot);
    if (access(program, X_OK) != 0) {
        *message = strdup("build/linux/monolith is not built (./build.sh)");
        return LOAD_UNKNOWN;
    }
    Nob_Cmd cmd = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&cmd, program, "--map", folder, "--dump-scene", "/dev/null");
    int status = CaptureIn(gToolRoot, &cmd, &out, (ToolIo){.errToOut = true});
    nob_cmd_free(cmd);
    nob_sb_append_null(&out);
    LoadResult r = LOADS;
    if (status != 0) {
        // only its own "cannot load the map" speaks about the map; anything else (no display for the models, a
        // crash) says nothing about it
        const char *head = "monolith: cannot load the map\n", *at = strstr(out.items, head);
        r = at ? LOADS_NOT : LOAD_UNKNOWN;
        if (at) {
            at += strlen(head);
            size_t n = strlen(folder);
            if (strncmp(at, folder, n) == 0 && at[n] == '/') at += n + 1;
            *message = strndup(at, strcspn(at, "\n"));
        } else {
            *message = strdup(nob_temp_sprintf("the load check did not run (monolith --dump-scene: exit %d)", status));
        }
    }
    nob_sb_free(out);
    return r;
}

// Brings the id header of a package that loads up to date (runtime/<ident>_ids.h, docs/map-code.md 8): two requests
// may each have changed the map's ids. monolith writes it only when its text changes; ids that give the same macro
// leave the old header, and the queue's log says so.
static void WriteIdHeader(const char *folder, const char *id)
{
    Nob_Cmd cmd = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&cmd, nob_temp_sprintf("%s/build/linux/monolith", gToolRoot), "--map", folder, "--write-ids", "--dump-entities", "/dev/null");
    if (CaptureIn(gToolRoot, &cmd, &out, (ToolIo){.errToOut = true}) != 0) {
        // (the reason is its last line)
        while (out.count > 0 && isspace((unsigned char)out.items[out.count - 1])) out.count--;
        size_t from = out.count;
        while (from > 0 && out.items[from - 1] != '\n') from--;
        Log("ids-failed %s: %.*s", id, (int)(out.count - from), out.items ? out.items + from : "");
    }
    nob_cmd_free(cmd);
    nob_sb_free(out);
}

// Whether a line of the text starts with one of git's conflict markers.
static bool HasMarkers(const Nob_String_Builder *text)
{
    for (size_t k = 0; k + 8 <= text->count; k++) {
        if (k > 0 && text->items[k - 1] != '\n') continue;
        if (memcmp(text->items + k, "<<<<<<< ", 8) == 0 || memcmp(text->items + k, ">>>>>>> ", 8) == 0) return true;
    }
    return false;
}

static bool MarkedFile(const char *copy, const char *path)
{
    Nob_String_Builder sb = {0};
    bool marked = ReadFile(nob_temp_sprintf("%s/%s", copy, path), &sb) && HasMarkers(&sb);
    nob_sb_free(sb);
    return marked;
}

// landing.md, for the merge agent: line 1 the reason, then the copy, the files, whether the package loads without
// this change, and the requests that landed since this one's base.
static void WriteLandingNote(const char *d, const char *pkg, const char *copy, const Landing *l, const char *reason)
{
    Nob_String_Builder sb = {0};
    nob_sb_appendf(&sb, "%s\n\nCopy (edit only this): %s\n", reason, copy);
    nob_sb_append_cstr(&sb, "\nFiles git could not merge:\n");
    bool unmarked = false;
    for (size_t i = 0; i < l->files.count; i++) {
        bool marked = MarkedFile(copy, l->files.items[i]);
        unmarked = unmarked || !marked;
        nob_sb_appendf(&sb, "- %s%s\n", l->files.items[i], marked ? "" : " (no conflict markers in it)");
    }
    if (!l->files.count) nob_sb_append_cstr(&sb, "- none (the merged map as a whole does not load)\n");
    if (unmarked) {
        nob_sb_append_cstr(&sb, "\nA file without markers looks merged but is not: one side's version is missing from it (both changed a binary file, or "
                                "one side deleted or renamed it). Decide, and name the file in merge.md; without that it does not land.\n");
    }
    // (while the record holds the change: before that there is nothing to compare)
    if (l->change) {
        nob_sb_appendf(&sb, "\nThis request's own change: own-change.patch in this bundle. One file as it has it: git -C <copy> show %.12s:<path>; as the "
                            "map has it now: %.12s:<path>; before both: %.12s:<path>\n", l->change, l->onto, l->base);
    }
    char *message;
    LoadResult loads = LoadCheck(pkg, &message);
    nob_sb_appendf(&sb, "\nThe package without this change: %s%s\n", loads == LOADS ? "loads" : loads == LOADS_NOT ? "does not load: " : "not known: ",
                   message ? message : "");
    free(message);
    nob_sb_append_cstr(&sb, "\nRequests that landed since this one's copy was made (their request.md, result.md and map.patch):\n");
    char *ids = GitLine(pkg, NULL, "log", "--format=%(trailers:key=Request,valueonly)", nob_temp_sprintf("%s..%s", l->base, l->onto), NULL);
    Nob_File_Paths listed = {0};
    for (char *p = ids ? ids : (char *)""; *p; p += strcspn(p, "\n"), p += *p == '\n') {
        char *id = strndup(p, strcspn(p, "\n"));
        bool known = *id && id[0] != '.' && !strchr(id, '/') && IsDir(nob_temp_sprintf("%s/%s", gDir, id));
        if (known && !Seen(&listed, id)) {
            nob_sb_appendf(&sb, "- %s\n", id);
            nob_da_append(&listed, id);
        } else {
            free(id);
        }
    }
    if (!listed.count) nob_sb_append_cstr(&sb, "- none (hand edits, see git log)\n");
    FreeNames(&listed);
    free(ids);
    WriteByRename(nob_temp_sprintf("%s/landing.md", d), sb.items, sb.count);
    nob_sb_free(sb);
}

// Whether a file of the conflict still has one of git's markers.
static bool MarkersLeft(const char *copy, const Nob_File_Paths *files)
{
    bool left = false;
    for (size_t i = 0; i < files->count && !left; i++) left = MarkedFile(copy, files->items[i]);
    return left;
}

// The first file of the conflict that git could not mark (a texture both changed, a file one side deleted) and that
// merge.md doesn't name: such a file looks merged although one side's work is missing from it, so whoever merged has
// to say what was chosen. Heap string, NULL when there is none.
static char *UndecidedFile(const char *d, const char *pkg, const Landing *l)
{
    Nob_File_Paths files = {0};
    Nob_String_Builder said = {0};
    char *tree = MergeTrees(d, pkg, l->base, l->onto, l->change, &files), *undecided = NULL;
    ReadFile(nob_temp_sprintf("%s/merge.md", d), &said);
    nob_sb_append_null(&said);
    for (size_t i = 0; tree && i < files.count && !undecided; i++) {
        Nob_Cmd args = {0};
        Nob_String_Builder text = {0};
        nob_cmd_append(&args, "cat-file", "blob", nob_temp_sprintf("%s:%s", tree, files.items[i]));
        bool marked = GitRun(pkg, NULL, &args, &text) == 0 && HasMarkers(&text);
        if (!marked && !strstr(said.items, files.items[i])) undecided = strdup(files.items[i]);
        nob_cmd_free(args);
        nob_sb_free(text);
    }
    free(tree);
    nob_sb_free(said);
    FreeNames(&files);
    return undecided;
}

// Whether the commit is in the package's history.
static bool InHistory(const char *pkg, const char *commit)
{
    return Git(pkg, NULL, "merge-base", "--is-ancestor", commit, "HEAD", NULL) == 0;
}

// Step 7: moves the package to the commit. In a session of its own, so stopping the coordinator can't cut it in
// half, and with the landing lock in git's hands too: a new coordinator waits for a git that is still at it.
static bool MovePackage(const char *pkg, const char *commit, int lock)
{
    Nob_Cmd cmd = {0};
    if (ToolInPath("setsid")) nob_cmd_append(&cmd, "setsid", "-w");
    // (no gc: git would leave it running in the background, with the lock)
    nob_cmd_append(&cmd, "git", "-C", pkg, "-c", "gc.auto=0", "-c", "maintenance.auto=false", "merge", "--ff-only", "--no-autostash", "-q", commit);
    fcntl(lock, F_SETFD, 0);
    ToolRun(&cmd, (ToolIo){.out = gGitLog, .err = gGitLog, .append = true});
    fcntl(lock, F_SETFD, FD_CLOEXEC);
    nob_cmd_free(cmd);
    char *head = GitLine(pkg, NULL, "rev-parse", "HEAD", NULL);
    bool moved = head && strcmp(head, commit) == 0;
    free(head);
    return moved;
}

// After a step 7 that was cut in the middle (HEAD still `onto`): the files that already are the new commit's go
// back to onto's. Nothing is lost by that: their content is in the commit. 0: there was none; 1: put back; -1:
// some file is neither (a hand edit), or git's lock is there: nothing is touched, and the developer is told.
static int PutBackHalfMove(const char *id, const char *pkg, const char *onto, const char *commit)
{
    char *head = GitLine(pkg, NULL, "rev-parse", "HEAD", NULL);
    bool here = head && strcmp(head, onto) == 0;
    free(head);
    if (!here) return 0;
    Nob_Cmd args = {0};
    Nob_String_Builder list = {0};
    nob_cmd_append(&args, "diff-tree", "-r", "-z", "--no-renames", "--name-only", onto, commit);
    bool ok = GitRun(pkg, NULL, &args, &list) == 0;
    nob_cmd_free(args);
    args = (Nob_Cmd){0};
    if (!ok) {
        nob_sb_free(list);
        return 0;       // (the commit object is gone: nothing can have been written from it)
    }
    Nob_File_Paths moved = {0}, added = {0}, other = {0};     // (added: onto has no such file)
    for (size_t i = 0; i < list.count;) {
        size_t n = strnlen(list.items + i, list.count - i);
        char *path = strndup(list.items + i, n);
        i += n + 1;
        char *was = GitLine(pkg, NULL, "rev-parse", "-q", "--verify", nob_temp_sprintf("%s:%s", onto, path), NULL);
        char *new = GitLine(pkg, NULL, "rev-parse", "-q", "--verify", nob_temp_sprintf("%s:%s", commit, path), NULL);
        const char *file = nob_temp_sprintf("%s/%s", pkg, path);
        char *now = Exists(file) ? GitLine(pkg, NULL, "hash-object", nob_temp_sprintf("--path=%s", path), "--", file, NULL) : strdup("");
        if (strcmp(now ? now : "?", was ? was : "") == 0) free(path);
        else if (strcmp(now ? now : "?", new ? new : "") == 0) { if (was) nob_da_append(&moved, path); else nob_da_append(&added, path); }
        else nob_da_append(&other, path);
        free(was);
        free(new);
        free(now);
    }
    nob_sb_free(list);
    size_t count = moved.count + added.count;
    int r = count ? 1 : 0;
    char *lock = GitPath(pkg, "index.lock");
    if (r && (other.count || (lock && Exists(lock)))) {
        r = -1;
        ToolErr("%s: its landing was cut while git wrote %s: %zu file(s) are the new commit's (%.12s), HEAD is still %.12s", id, RelPath(pkg),
                count, commit, onto);
        for (size_t i = 0; i < other.count; i++) ToolErr("  %s: neither the old nor the new file (a hand edit?)", other.items[i]);
        if (lock && Exists(lock)) ToolErr("  %s is there: a killed git's, or the developer's own", lock);
        ToolErr("  nothing was touched: the developer decides (git -C %s status), then the same command again", RelPath(pkg));
    }
    for (size_t i = 0; r == 1 && i < added.count; i++) unlink(nob_temp_sprintf("%s/%s", pkg, added.items[i]));
    for (size_t i = 0; r == 1 && i < moved.count; i++) {
        const char *path = moved.items[i];
        char *file = strdup(nob_temp_sprintf("%s/%s", pkg, path));
        Nob_String_Builder text = {0};
        nob_cmd_append(&args, "cat-file", "--filters", nob_temp_sprintf("%s:%s", onto, path));
        if (GitRun(pkg, NULL, &args, &text) != 0) {
            ToolErr("%s: git can't read the old %s; the same command again", id, path);
            r = -1;
        } else {
            struct stat st;
            mode_t mode = stat(file, &st) == 0 ? st.st_mode & 07777 : 0644;
            char *folder = strndup(file, strlen(file) - strlen(Base(file)) - 1);
            ToolMkdirP(folder);     // (the commit may have emptied it)
            free(folder);
            WriteByRename(file, text.items ? text.items : "", text.count);
            chmod(file, mode);
        }
        nob_sb_free(text);
        free(file);
    }
    if (r == 1) {
        Git(pkg, NULL, "reset", "-q", NULL);        // (mixed: the index only, in case git had written it)
        Log("put-back %s (%zu files of a half landing)", id, count);
    }
    nob_cmd_free(args);
    free(lock);
    FreeNames(&moved);
    FreeNames(&added);
    FreeNames(&other);
    return r;
}

// The open bundle that keeps this one from landing: a landing that waits for a merge, or a claim without a copy (it
// edits the real package). Heap string, NULL when there is none.
static char *LandingHolder(const char *id, const char *pkg)
{
    OpenBundles *open = LoadOpen();
    char *holder = NULL;
    for (size_t i = 0; i < open->count && !holder; i++) {
        const OpenBundle *b = &open->items[i];
        if (b->queued || strcmp(b->id, id) == 0 || strcmp(b->pkg, pkg) != 0) continue;
        Landing l = ReadLanding(b->dir);
        if (!b->copy || (strcmp(b->state, "claimed") == 0 && Holds(l.word))) holder = strdup(b->id);
        FreeLanding(&l);
    }
    FreeOpen(open);
    return holder;
}

// What the exit status of land and finish says.
enum { LAND_OK = 0, LAND_ERROR = 1, LAND_CONFLICT = 3, LAND_WAITS = 4, LAND_NO_MORE_MERGES = 5 };

// Steps 0 to 7 of a landing (docs/request-queue.md section 4b), under the package's lock. part: its line, NULL for the
// end. LAND_OK: *commit is the new commit in the package's history, NULL when there was nothing to land; the
// caller writes the records (step 8). Else the real package has nothing of it, and landing.txt says how it stands.
static int Land(const char *d, const char *id, const char *pkg, const char *copy, const char *part, int lock, char **commit)
{
    Landing l = ReadLanding(d);
    int result = LAND_ERROR;
    char *change = NULL, *base = NULL;      // what lands now: the own change, or the merge agent's result
    const char *why = NULL;                 // of LAND_ERROR
    *commit = NULL;
    char *bundle = AbsDir(d);
    gGitLog = strdup(nob_temp_sprintf("%s/git.log", bundle));

    // a landing that was cut: through already, or half way
    if (l.commit) {
        if (InHistory(pkg, l.commit)) {
            *commit = strdup(l.commit);
            result = LAND_OK;
            goto end;
        }
        if (PutBackHalfMove(id, pkg, l.onto, l.commit) < 0) goto end;       // (it said why; the record stays)
        SetText(&l.commit, NULL);
    }

    // 0. whose turn
    if (!Holds(l.word)) {
        char *holder = LandingHolder(id, pkg);
        if (holder) {
            SetText(&l.word, "waiting");
            SetText(&l.what, part ? "part" : "finish");
            WriteLanding(d, &l);
            printf("%s: landing: waiting (%s holds the package)\n", id, holder);
            Log("landing-waits %s for %s", id, holder);
            free(holder);
            result = LAND_WAITS;
            goto end;
        }
    }

    // 1. the change
    SetText(&l.what, part ? "part" : "finish");
    if (l.word && strcmp(l.word, "merging") == 0) {
        if (MarkersLeft(copy, &l.files)) {
            SetText(&l.word, "conflict");
            WriteLanding(d, &l);
            WriteLandingNote(d, pkg, copy, &l, "conflict");
            printf("%s: landing: conflict (the merge left git's markers in a file)\n", id);
            Log("landing-conflict %s (markers left)", id);
            result = LAND_CONFLICT;
            goto end;
        }
        char *undecided = UndecidedFile(d, pkg, &l);
        if (undecided) {
            SetText(&l.word, "conflict");
            WriteLanding(d, &l);
            WriteLandingNote(d, pkg, copy, &l, "conflict");
            printf("%s: landing: conflict (merge.md doesn't say what became of %s)\n", id, undecided);
            Log("landing-conflict %s (undecided: %s)", id, undecided);
            free(undecided);
            result = LAND_CONFLICT;
            goto end;
        }
        base = CopyBase(d, copy);
        char *tree = CopyTree(d, copy, base);
        change = tree ? HoldTree(pkg, tree, base) : NULL;
        free(tree);
        SetText(&l.merged, change);
        SetText(&l.mergedBase, base);
    } else if (l.merged) {
        change = strdup(l.merged);
        base = strdup(l.mergedBase);
    } else if (l.change) {
        change = strdup(l.change);
        base = strdup(l.base);
    } else {
        base = CopyBase(d, copy);
        char *tree = CopyTree(d, copy, base);
        change = tree ? HoldTree(pkg, tree, base) : NULL;
        free(tree);
        SetText(&l.change, change);
        SetText(&l.base, base);
    }
    if (!change) {
        why = strdup(nob_temp_sprintf("its work copy %s can't be read (see git.log)", copy));
        goto end;
    }
    SetText(&l.word, "waiting");
    WriteLanding(d, &l);
    StopAfter(1);
    {
        char *now = TreeOf(pkg, change), *was = TreeOf(pkg, base);
        bool nothing = now && was && strcmp(now, was) == 0;
        free(now);
        free(was);
        if (nothing) {
            result = LAND_OK;
            goto end;
        }
    }

    for (int i = 0; i < LAND_TRIES && result == LAND_ERROR; i++) {
        // 2. the hand edits
        free((char *)why);
        why = NULL;
        char *onto = CommitHandEdits(pkg, id, &why), *tree = NULL, *message = NULL;
        if (!onto) break;
        StopAfter(2);
        if (l.onto && strcmp(l.onto, onto) != 0) l.tries = 0;       // another package: the merges start over
        if (l.merged && strcmp(l.mergedBase, onto) != 0) {
            // the package moved on since the merge: the merged state is the request's change now
            SetText(&l.change, l.merged);
            SetText(&l.base, l.mergedBase);
            SetText(&l.merged, NULL);
            SetText(&l.mergedBase, NULL);
        }
        SetText(&l.onto, onto);
        // 3. the merge
        tree = MergeTrees(d, pkg, base, onto, change, &l.files);
        if (!tree) {
            why = strdup("git merge-tree failed (see git.log; it needs git 2.40)");
            free(onto);
            break;
        }
        WriteLanding(d, &l);
        StopAfter(3);
        // 4. the copy
        char *ontoTree = TreeOf(pkg, onto);
        bool put = PutCopy(d, id, pkg, copy, tree, onto), same = ontoTree && strcmp(tree, ontoTree) == 0;
        free(ontoTree);
        StopAfter(4);
        LoadResult loads = LOAD_UNKNOWN;
        if (!put) {
            why = strdup("the work copy can't be written (see git.log)");
        } else if (l.files.count) {
            SetText(&l.word, "conflict");
            result = LAND_CONFLICT;
        } else if (same) {
            result = LAND_OK;       // the package has exactly this already
        } else if ((loads = LoadCheck(copy, &message)) == LOADS_NOT) {      // 5. does it load
            SetText(&l.word, "load-failed");
            result = LAND_CONFLICT;
        } else if (loads == LOAD_UNKNOWN) {
            why = strdup(message);
        } else {
            WriteIdHeader(copy, id);
            char *with = CopyTree(d, copy, onto);
            if (with) { free(tree); tree = with; }
        }
        if (result == LAND_CONFLICT) {
            SetText(&l.merged, NULL);       // (the next merge starts from the request's own change)
            SetText(&l.mergedBase, NULL);
            const char *reason = message ? nob_temp_sprintf("load-failed: %s", message) : "conflict";
            WriteLanding(d, &l);
            WriteLandingNote(d, pkg, copy, &l, reason);
            if (message) printf("%s: landing: %s\n", id, reason);
            else printf("%s: landing: conflict in %zu file(s): %s%s\n", id, l.files.count, l.files.items[0], l.files.count > 1 ? ", ..." : "");
            Log("landing-%s %s", l.word, id);
        }
        bool commits = loads == LOADS;
        bool stop = result == LAND_ERROR && !commits;
        if (commits) {
            StopAfter(5);
            // 6. the commit
            size_t number = 0;
            if (part) {
                Nob_File_Paths parts = LandedParts(d);
                number = parts.count + 1;
                FreeNames(&parts);
            }
            char *file = WriteCommitMessage(bundle, id, part ? "part" : "done", number, part);
            char *made = GitLine(pkg, NULL, "-c", "user.useConfigOnly=true", "commit-tree", tree, "-p", onto, "-F", file, NULL);
            free(file);
            if (!made) {
                why = strdup(CommitFailure(pkg));
                stop = true;
            } else {
                SetText(&l.commit, made);
                WriteLanding(d, &l);
                StopAfter(6);
                // 7. the package moves
                if (MovePackage(pkg, made, lock)) {
                    StopAfter(7);
                    *commit = strdup(made);
                    result = LAND_OK;
                } else if (PutBackHalfMove(id, pkg, onto, made) < 0) {
                    free(made);
                    free(tree);
                    free(onto);
                    free(message);
                    goto end;       // (the record keeps the commit: the next run looks again)
                } else {
                    char *held = GitPath(pkg, "index.lock");
                    why = held && Exists(held) ? strdup(nob_temp_sprintf("%s is there (the developer's own git at work, or one that was killed: then the "
                                                                         "developer removes it)", held))
                                               : strdup("git could not move the package (it kept changing; see git.log)");
                    free(held);
                    SetText(&l.commit, NULL);
                    WriteLanding(d, &l);
                }
                free(made);
            }
        }
        free(message);
        free(tree);
        free(onto);
        if (stop) break;
    }
    if (result == LAND_ERROR) {
        // the copy goes back to the change, and is the change again: the record without `change` says so
        char *tree = TreeOf(pkg, change);
        if (tree && PutCopy(d, id, pkg, copy, tree, base)) {
            Landing waits = {.word = strdup("waiting"), .what = strdup(l.what)};
            WriteLanding(d, &waits);
            FreeLanding(&waits);
        }
        free(tree);
    }

end:
    if (result == LAND_ERROR && why) {
        ToolErr("%s: not landed: %s; the map is unchanged, run the same command again", id, why);
        Log("landing-error %s: %s", id, why);
    }
    free((char *)why);
    free(change);
    free(base);
    free(bundle);
    free(gGitLog);
    gGitLog = NULL;
    FreeLanding(&l);
    return result;
}

// Step 8 of a part: its line in parts.txt, the copy relative to the new commit. Twice gives the same.
static void PartRecords(const char *d, const char *pkg, const char *copy, const char *commit, const char *line)
{
    char *sha = GitLine(pkg, NULL, "rev-parse", "--short", commit, NULL);
    Nob_File_Paths parts = LandedParts(d);
    char *last = parts.count ? PartSha(parts.items[parts.count - 1]) : strdup("");
    if (sha && strcmp(last, sha) != 0) {
        Nob_String_Builder sb = {0};
        for (size_t i = 0; i < parts.count; i++) nob_sb_appendf(&sb, "%s\n", parts.items[i]);
        nob_sb_appendf(&sb, "%zu %s %s\n", parts.count + 1, sha, line);
        WriteByRename(nob_temp_sprintf("%s/parts.txt", d), sb.items, sb.count);
        nob_sb_free(sb);
        printf("%s: part %zu landed as %s: %s\n", Base(d), parts.count + 1, sha, line);
        Log("landed %s part %zu %s", Base(d), parts.count + 1, sha);
    }
    free(last);
    FreeNames(&parts);
    free(sha);
    StopAfter(8);
    WriteWorkBase(d, commit);
    if (IsWorkTree(copy)) ClearCopyLocks(copy);
    if (IsWorkTree(copy)) Git(copy, NULL, "update-ref", "--no-deref", "HEAD", commit, NULL);
    EndLanding(d);
}

// The newest line of parts.md. Heap string, "" when there is none.
static char *NewestPart(const char *d)
{
    Nob_File_Paths lines = FileLines(nob_temp_sprintf("%s/parts.md", d));
    char *line = strdup(lines.count ? lines.items[lines.count - 1] : "");
    FreeNames(&lines);
    return line;
}

// The state once more, under the package's lock: a finish at the same moment may have ended the request while this
// command waited. Ends the command when it isn't `claimed` any more.
static void StillClaimed(const char *d, const char *id)
{
    char *s = StateOf(d);
    if (strcmp(s, "claimed") != 0) ToolDie(2, "%s is %s, not claimed", id, s);
    free(s);
}

// land <id>: lands a part of a request that goes on. The exit status.
static int LandCommand(const char *id)
{
    char *d = Bundle(id), *s = StateOf(d), *copy = ClaimValue(d, "work ");
    if (strcmp(s, "claimed") != 0) ToolDie(2, "%s is %s, not claimed", id, s);
    if (!copy) ToolDie(2, "%s has no work copy: it lands no parts", id);
    if (IsOrganize(d)) ToolDie(2, "%s is an organize request: it lands no parts", id);
    if (MayChangeCode(d)) ToolDie(2, "%s changes code: it lands no parts", id);
    Nob_File_Paths said = FileLines(nob_temp_sprintf("%s/parts.md", d)), parts = LandedParts(d);
    if (said.count <= parts.count) ToolDie(2, "%s: no new line in parts.md (what the part did)", id);
    FreeNames(&said);
    FreeNames(&parts);
    char *name = JsonStr(d, "package"), *pkg = PackageAbs(name), *line = NewestPart(d), *commit = NULL;
    int lock = LockPackage(pkg, LAND_LOCK_SECONDS);
    int r = LAND_WAITS;
    if (lock >= 0) StillClaimed(d, id);
    if (lock < 0) printf("%s: landing: waiting (another landing on the package is at work)\n", id);
    else r = Land(d, id, pkg, copy, line, lock, &commit);
    if (r == LAND_OK && commit) {
        PartRecords(d, pkg, copy, commit, line);
    } else if (r == LAND_OK) {
        EndLanding(d);
        printf("%s: nothing to land\n", id);
    }
    if (lock >= 0) close(lock);
    free(commit);
    free(line);
    free(pkg);
    free(name);
    free(copy);
    free(s);
    free(d);
    return r;
}

// merge <id>: the copy back to the conflict, for a fresh merge agent. The exit status.
static int MergeCommand(const char *id)
{
    char *d = Bundle(id), *s = StateOf(d), *copy = ClaimValue(d, "work ");
    Landing l = ReadLanding(d);
    if (strcmp(s, "claimed") != 0) ToolDie(2, "%s is %s, not claimed", id, s);
    if (!copy || !Holds(l.word) || !l.change || !l.onto) ToolDie(2, "%s has no conflict to merge (landing=%s)", id, l.word ? l.word : "none");
    int r = LAND_OK;
    if (l.tries >= MERGE_TRIES) {
        printf("%s: %d merges have failed: finish %s failed\n", id, MERGE_TRIES, id);
        r = LAND_NO_MORE_MERGES;
    } else {
        char *name = JsonStr(d, "package"), *pkg = PackageAbs(name), *bundle = AbsDir(d), *message = NULL;
        int lock = LockPackage(pkg, LAND_LOCK_SECONDS);
        if (lock < 0) ToolDie(1, "%s: another landing on the package is at work: try again", id);
        StillClaimed(d, id);
        gGitLog = strdup(nob_temp_sprintf("%s/git.log", bundle));
        char *tree = MergeTrees(d, pkg, l.base, l.onto, l.change, &l.files);
        if (!tree || !PutCopy(d, id, pkg, copy, tree, l.onto)) ToolDie(1, "%s: the conflict can't be put into the work copy (see git.log)", id);
        // the request's own change as a patch: for the merge agent, and kept, so no merge can make it disappear
        Nob_Cmd args = {0};
        Nob_String_Builder own = {0};
        nob_cmd_append(&args, "diff-tree", "-p", "--binary", l.base, l.change);
        if (GitRun(pkg, NULL, &args, &own) == 0) WriteByRename(nob_temp_sprintf("%s/own-change.patch", d), own.items ? own.items : "", own.count);
        nob_cmd_free(args);
        nob_sb_free(own);
        const char *reason = "conflict";
        if (!l.files.count) {
            LoadCheck(copy, &message);
            reason = nob_temp_sprintf("load-failed: %s", message ? message : "(it loads now)");
        }
        WriteLandingNote(d, pkg, copy, &l, reason);
        SetAside(d, "merge.md", "merge-earlier.md");
        SetText(&l.word, "merging");
        l.tries++;
        WriteLanding(d, &l);
        const char *heavy = TierModel("heavy");
        Log("merge %s (try %d)", id, l.tries);
        printf("merge: %s work=%s agent-model=%s\n", id, copy, Program()->runner ? heavy : AgentModel(heavy));
        close(lock);
        free(message);
        free(tree);
        free(gGitLog);
        gGitLog = NULL;
        free(bundle);
        free(pkg);
        free(name);
    }
    FreeLanding(&l);
    free(copy);
    free(s);
    free(d);
    return r;
}

// A question during a merge: requests that contradict each other are the developer's decision, which may take long.
// The copy goes back to the request's own change and the landing waits, so others land meanwhile.
static void StepBack(const char *d, const char *id)
{
    Landing l = ReadLanding(d);
    char *copy = ClaimValue(d, "work ");
    if (copy && Holds(l.word) && l.change) {
        char *name = JsonStr(d, "package"), *pkg = PackageAbs(name), *tree = TreeOf(pkg, l.change);
        int lock = LockPackage(pkg, LAND_LOCK_SECONDS);
        if (lock < 0 || !tree || !PutCopy(d, id, pkg, copy, tree, l.base)) ToolDie(1, "%s: its work copy can't be put back to its own change", id);
        Landing waits = {.word = strdup("waiting"), .what = strdup(l.what)};
        WriteLanding(d, &waits);
        FreeLanding(&waits);
        SetAside(d, "landing.md", "landing-earlier.md");
        close(lock);
        free(tree);
        free(pkg);
        free(name);
    }
    free(copy);
    FreeLanding(&l);
}

// Back to queued with nothing of the run left but its landed parts: the copy removed, an unlanded part forgotten.
static void RequeueCopy(const char *d, const char *id, const char *pkg, const char *copy)
{
    RemoveCopy(id, pkg, copy);
    EndLanding(d);
    ForgetUnlandedParts(d);
    SetState(d, "queued");
}

// The records of a finished bundle with a copy: map.patch (only its own commits, each on its own parent),
// code.patch, commit.txt. commit: the landing's, NULL when nothing landed at the end.
static void CopyHistory(const char *d, const char *id, const char *pkg, const char *commit, bool unapproved)
{
    char *bundle = AbsDir(d);
    gGitLog = strdup(nob_temp_sprintf("%s/git.log", bundle));
    Nob_File_Paths parts = LandedParts(d);
    Nob_String_Builder patch = {0}, lines = {0};
    bool ok = true;
    for (size_t i = 0; i <= parts.count; i++) {
        char *sha = i < parts.count ? PartSha(parts.items[i]) : commit ? strdup(commit) : NULL;
        if (!sha) continue;
        Nob_Cmd args = {0};
        nob_cmd_append(&args, "format-patch", "-1", "--stdout", "--binary", sha);
        ok = GitRun(pkg, NULL, &args, &patch) == 0 && ok;
        nob_cmd_free(args);
        if (i < parts.count) nob_sb_appendf(&lines, "part %zu %s\n", i + 1, sha);
        free(sha);
    }
    if (ok) WriteByRename(nob_temp_sprintf("%s/map.patch", bundle), patch.count ? patch.items : "no changes\n", patch.count ? patch.count : 11);
    char *baseCode = ClaimValue(d, "base-code "), *baseR3d = ClaimValue(d, "base-r3d ");
    bool code = WriteCodePatch(bundle, baseCode, baseR3d);
    free(baseR3d);
    const char *word = ok ? (code ? "map+code" : "map") : (code ? "code" : "none");
    char *sha = commit ? GitLine(pkg, NULL, "rev-parse", "--short", commit, NULL) : strdup("none");
    Nob_String_Builder text = {0};
    nob_sb_appendf(&text, "commit %s\npatch %s\n", sha ? sha : "?", word);
    nob_sb_append_buf(&text, lines.items, lines.count);
    if (unapproved) nob_sb_append_cstr(&text, "code changed without approval\n");
    WriteByRename(nob_temp_sprintf("%s/commit.txt", bundle), text.items, text.count);
    if (parts.count) SayHistory(id, "commit=%s patch=%s, after %zu landed part(s)", sha ? sha : "?", word, parts.count);
    else SayHistory(id, "commit=%s patch=%s", sha ? sha : "?", word);
    nob_sb_free(text);
    nob_sb_free(lines);
    nob_sb_free(patch);
    FreeNames(&parts);
    free(sha);
    free(baseCode);
    free(bundle);
    free(gGitLog);
    gGitLog = NULL;
}

// result.md of a failed or cancelled request with a copy: written when there is none; one that claims success gets
// a first line that says the change isn't in the map; the landed parts are listed. Twice gives the same.
static void UnlandedResult(const char *d, const char *to, const char *summary, bool claimedDone, bool unlanded)
{
    char *path = strdup(nob_temp_sprintf("%s/result.md", d));
    bool cancelled = strcmp(to, "cancelled") == 0;
    Nob_String_Builder text = {0}, old = {0};
    if (!IsNonEmpty(path)) {
        nob_sb_appendf(&text, "%s\n\n", *summary ? summary : cancelled ? "Cancelled by the developer" : "Not done: the request failed (see the coordinator terminal)");
        Nob_String_Builder changes = {0};
        if (Changed(d, &changes) == 0) {
            nob_sb_append_cstr(&text, "Nothing changed in the map package or the code since the request was claimed.\n");
        } else {
            nob_sb_append_cstr(&text, "Files changed in its work copy; the map does not have these changes (unlanded.patch):\n\n");
            AppendBullets(&text, &changes);
        }
        nob_sb_free(changes);
    } else {
        ReadFile(path, &old);
        const char *mark = "Not in the map: ";
        bool marked = old.count >= strlen(mark) && memcmp(old.items, mark, strlen(mark)) == 0;
        // (a failed one that says itself that it isn't done needs no such line)
        bool admits = old.count >= 8 && memcmp(old.items, "Not done", 8) == 0;
        if ((claimedDone || cancelled || (unlanded && !admits)) && !marked) {
            nob_sb_appendf(&text, "%s%s\n\n%sWhat the request had written:\n\n", mark,
                           *summary ? summary : cancelled ? "cancelled by the developer" : claimedDone ? "it could not be merged with the changes made meanwhile" : "the request failed",
                           unlanded ? "The change is kept in unlanded.patch. " : "");
        }
        nob_sb_append_buf(&text, old.items, old.count);
    }
    Nob_File_Paths parts = LandedParts(d);
    const char *heading = "Parts that landed before and stay in the map";
    if (parts.count && !(text.count && memmem(text.items, text.count, heading, strlen(heading)))) {
        nob_sb_appendf(&text, "\n%s (`git revert <sha>` in the package takes one back):\n\n", heading);
        for (size_t i = 0; i < parts.count; i++) nob_sb_appendf(&text, "- %s\n", parts.items[i]);
    }
    FreeNames(&parts);
    WriteByRename(path, text.items, text.count);
    nob_sb_free(text);
    nob_sb_free(old);
    free(path);
}

// Finish for a bundle with a copy: done lands the rest first, failed and cancelled land nothing. The exit status;
// only 0 has ended the request.
static int FinishCopy(const char *d, const char *cur, const char *to, const char *summary, const char *copy)
{
    const char *id = Base(d);
    bool done = strcmp(to, "done") == 0;
    if (done && !IsNonEmpty(nob_temp_sprintf("%s/result.md", d))) ToolDie(2, "%s: no result.md; use finish <id> failed", id);
    char *name = JsonStr(d, "package"), *pkg = PackageAbs(name), *commit = NULL;
    int lock = LockPackage(pkg, LAND_LOCK_SECONDS), r = LAND_OK;
    // the state again, now that nobody else can end it: two at once must not both do so
    char *now = StateOf(d);
    if (lock >= 0 && !Running(now)) {
        if (!Final(now)) ToolDie(2, "%s is %s, not claimed", id, now);
        printf("%s: already %s\n", id, now);
        close(lock);
        free(now);
        free(pkg);
        free(name);
        return LAND_OK;
    }
    cur = now;
    if (lock < 0) {
        printf("%s: another landing on the package is at work\n", id);
        r = done ? LAND_WAITS : LAND_ERROR;
    } else if (done) {
        r = Land(d, id, pkg, copy, NULL, lock, &commit);
        if ((r == LAND_CONFLICT || r == LAND_WAITS) && strcmp(cur, "claimed") != 0) SetState(d, "claimed");
    } else {
        char *bundle = AbsDir(d);
        gGitLog = strdup(nob_temp_sprintf("%s/git.log", bundle));
        Landing l = ReadLanding(d);
        bool ended = l.what && strcmp(l.what, "finish") == 0;
        // a landing that was cut: one that is through stays in the map
        if (l.commit && InHistory(pkg, l.commit)) {
            if (ended) ToolDie(2, "%s: its change is in the map already (%.12s): finish %s done", id, l.commit, id);
            char *line = NewestPart(d);
            PartRecords(d, pkg, copy, l.commit, line);
            free(line);
            FreeLanding(&l);
        } else if (l.commit && PutBackHalfMove(id, pkg, l.onto, l.commit) < 0) {
            r = LAND_ERROR;
        }
        char *tree = NULL, *base = NULL;
        Nob_String_Builder patch = {0};
        if (r == LAND_OK) {
            bool read = OwnChange(d, pkg, copy, &l, &tree, &base);
            if (read) {
                Nob_Cmd args = {0};
                nob_cmd_append(&args, "diff-tree", "-p", "--binary", base, tree);
                read = GitRun(pkg, NULL, &args, &patch) == 0;
                nob_cmd_free(args);
            }
            // (a copy that is gone has nothing to keep)
            if (!read && Exists(copy)) {
                ToolErr("%s: the change in its work copy can't be read (see git.log), so it is not %s: %s is kept. The same command again; if that doesn't "
                        "help, the developer moves the folder away", id, to, copy);
                Log("finish-error %s: the copy can't be read", id);
                r = LAND_ERROR;
            }
        }
        if (r == LAND_OK) {
            // from here on it ends this way, also when this process is killed (its result.md must not pass for a
            // finished request's)
            const char *line = nob_temp_sprintf("%s\n", to);
            WriteByRename(nob_temp_sprintf("%s/ending", d), line, strlen(line));
            SetAside(d, "unlanded.patch", "unlanded-earlier.patch");
            if (patch.count) WriteByRename(nob_temp_sprintf("%s/unlanded.patch", d), patch.items, patch.count);
            UnlandedResult(d, to, summary, ended, patch.count > 0);
        }
        nob_sb_free(patch);
        free(tree);
        free(base);
        FreeLanding(&l);
        free(bundle);
        free(gGitLog);
        gGitLog = NULL;
    }
    if (r == LAND_OK) {
        ProgramNote(d);
        bool unapproved = UnapprovedCode(d, commit);
        CopyHistory(d, id, pkg, commit, unapproved);
        if (done) StopAfter(8);
        // (the state first: without it the same command runs again, and needs the landing's record and the copy)
        if (EndRequest(d, cur, to, unapproved)) {
            EndLanding(d);
            RemoveCopy(id, pkg, copy);
        } else {
            r = LAND_ERROR;
        }
    }
    if (lock >= 0) close(lock);
    free(now);
    free(commit);
    free(pkg);
    free(name);
    return r;
}

// Recover for a bundle with a copy, by the table "When the process stops". False when the developer has to look at
// the package first.
static bool RecoverCopy(const char *d, const char *s, const char *copy)
{
    const char *id = Base(d);
    char *name = JsonStr(d, "package"), *pkg = PackageAbs(name), *ending = FirstLine(nob_temp_sprintf("%s/ending", d));
    bool result = IsNonEmpty(nob_temp_sprintf("%s/result.md", d)), ok = true;
    Landing l = ReadLanding(d);
    if (strcmp(ending, "failed") == 0 || strcmp(ending, "cancelled") == 0) {
        ok = Finish(d, ending, "", false) != LAND_ERROR;
    } else if (result && !(l.what && strcmp(l.what, "part") == 0) && (l.change || l.merged || l.commit || IsWorkTree(copy))) {
        // (without any of these the scratch folder was emptied meanwhile: there is nothing to land, it runs again)
        // finished work: it lands (again); a merge that was under way starts over
        if (Holds(l.word)) {
            SetText(&l.word, "waiting");
            l.tries = 0;
            WriteLanding(d, &l);
        }
        ok = Finish(d, "done", "", false) != LAND_ERROR;
    } else if (MayChangeCode(d) && CodeChanged(d)) {
        // the code is not in the copy: a second run would change it twice
        ok = Finish(d, "failed", "Interrupted: the coordinator stopped mid-run; code changed, check it", false) != LAND_ERROR;
    } else {
        int lock = LockPackage(pkg, LAND_LOCK_SECONDS);     // (waits for a git that still moves the package)
        if (lock < 0) ok = false;
        else if (l.commit && InHistory(pkg, l.commit)) {
            char *line = NewestPart(d);
            PartRecords(d, pkg, copy, l.commit, line);
            free(line);
        } else if (l.commit && PutBackHalfMove(id, pkg, l.onto, l.commit) < 0) ok = false;
        if (ok) {
            RequeueCopy(d, id, pkg, copy);
            Nob_File_Paths parts = LandedParts(d);
            const char *kept = parts.count ? nob_temp_sprintf("; %zu landed part(s) stay", parts.count) : "";
            Log("requeued %s (the previous coordinator stopped%s)", id, kept);
            printf("%s: %s -> queued (the previous coordinator stopped before it was in the map%s)\n", id, s, kept);
            FreeNames(&parts);
        }
        if (lock >= 0) close(lock);
    }
    FreeLanding(&l);
    free(ending);
    free(pkg);
    free(name);
    return ok;
}

// Removes the copies whose bundle isn't open any more (a finish killed before it did). A folder that isn't a bundle
// id of this queue is left alone.
static void SweepCopies(void)
{
    char *scratch = MonoScratchDir();
    if (!scratch) return;
    char *root = strdup(nob_temp_sprintf("%s/request-work", scratch));
    struct dirent **names = NULL;
    int n = scandir(root, &names, NULL, alphasort);
    for (int i = 0; i < n; i++) {
        const char *id = names[i]->d_name;
        char *d = strdup(nob_temp_sprintf("%s/%s", gDir, id));
        if (id[0] != '.' && IsFile(nob_temp_sprintf("%s/state", d))) {
            char *state = StateOf(d), *name = JsonStr(d, "package"), *work = ClaimValue(d, "work ");
            if (*name && !(Running(state) && work)) {
                char *pkg = PackageAbs(name), *copy = strdup(nob_temp_sprintf("%s/%s/%s", root, id, Base(pkg)));
                if (Exists(copy) && RemoveCopy(id, pkg, copy)) Log("removed-copy %s", id);
                free(copy);
                free(pkg);
            }
            free(work);
            free(name);
            free(state);
        }
        free(d);
        free(names[i]);
    }
    free(names);
    free(root);
    free(scratch);
}

// #endregion

// #region State changes

// Whether one of these paths ("\n" after each, relative to a package) is code of the map: a file of the package's
// runtime/ folder, except the id header that monolith generates (<ident>_ids.h)
static bool NamesMapCode(const Nob_String_Builder *names)
{
    for (size_t i = 0; i < names->count;) {
        const char *at = names->items + i, *nl = memchr(at, '\n', names->count - i);
        size_t n = nl ? (size_t)(nl - at) : names->count - i;
        bool header = n >= 6 && memcmp(at + n - 6, "_ids.h", 6) == 0 && !memchr(at + 8, '/', n > 8 ? n - 8 : 0);
        if (n > 8 && memcmp(at, "runtime/", 8) == 0 && !header) return true;
        i += n + 1;
    }
    return false;
}

// Whether the request changed the code of its map (docs/request-queue.md section 5b). With a copy: its own commits,
// the landed parts and `commit` (NULL: none), so another request's or the developer's change never counts. Without
// one: the package against the claim's baseline.
static bool MapCodeChanged(const char *d, const char *commit)
{
    char *name = JsonStr(d, "package"), *pkg = PackageAbs(name), *work = ClaimValue(d, "work ");
    char *base = ClaimValue(d, "base-map ");
    if (!base) base = ClaimValue(d, "base-map-tree ");
    Nob_String_Builder names = {0};
    if (work) {
        Nob_File_Paths parts = LandedParts(d);
        for (size_t i = 0; i <= parts.count; i++) {
            char *sha = i < parts.count ? PartSha(parts.items[i]) : commit ? strdup(commit) : NULL;
            if (!sha) continue;
            Nob_Cmd args = {0};
            nob_cmd_append(&args, "-c", "core.quotePath=off", "diff-tree", "-r", "--no-commit-id", "--no-renames", "--name-only", sha, "--", "runtime");
            GitRun(pkg, NULL, &args, &names);
            nob_cmd_free(args);
            free(sha);
        }
        FreeNames(&parts);
    } else if (base) {
        Nob_Cmd changed = {0}, added = {0};
        nob_cmd_append(&changed, "-c", "core.quotePath=off", "diff", "--no-renames", "--relative", "--name-only", base, "--", "runtime");
        GitRun(pkg, NULL, &changed, &names);
        nob_cmd_append(&added, "-c", "core.quotePath=off", "ls-files", "--others", "--exclude-standard", "--", "runtime");
        GitRun(pkg, NULL, &added, &names);
        nob_cmd_free(changed);
        nob_cmd_free(added);
    }
    bool code = NamesMapCode(&names);
    nob_sb_free(names);
    free(base);
    free(work);
    free(pkg);
    free(name);
    return code;
}

// Whether code changed since the claim although nobody allowed it: the developer approved no code change
// (their last decision) and didn't ask for one either (claimed with `claim <id> code`). The engine's code may be
// their own edit (the hash can't tell), so this is only reported. commit: what a request with a copy landed at its
// end (NULL: nothing), for the code of its map.
static bool UnapprovedCode(const char *d, const char *commit)
{
    if (!IsFile(nob_temp_sprintf("%s/claim.txt", d)) || strcmp(Decision(d), "approved") == 0) return false;
    char *asked = ClaimValue(d, "code-request");
    bool codeRequest = asked != NULL;
    free(asked);
    if (codeRequest) return false;
    return CodeChanged(d) || MapCodeChanged(d, commit);
}

// Adds each of the lines as "- <line>".
static void AppendBullets(Nob_String_Builder *text, const Nob_String_Builder *lines)
{
    for (size_t i = 0; i < lines->count;) {
        size_t end = i;
        while (end < lines->count && lines->items[end] != '\n') end++;
        nob_sb_append_cstr(text, "- ");
        nob_sb_append_buf(text, lines->items + i, end - i);
        nob_da_append(text, '\n');
        i = end + 1;
    }
}

// A bundle made for another AI program: its result.md says which one ran it (once, however often finish runs).
static void ProgramNote(const char *d)
{
    char *model = JsonLine(d, "model"), *program = BundleProgram(model), *path = strdup(nob_temp_sprintf("%s/result.md", d));
    Nob_String_Builder text = {0};
    if (strcmp(program, Program()->name) != 0 && ReadFile(path, &text)) {
        const char *note = nob_temp_sprintf("\nThis request was made for %s and ran on %s.\n", program, Program()->name);
        if (!memmem(text.items, text.count, note, strlen(note))) {
            nob_sb_append_cstr(&text, note);
            WriteByRename(path, text.items, text.count);
        }
    }
    nob_sb_free(text);
    free(path);
    free(program);
    free(model);
}

// The last step of a finish: the state, the log line and "<id>: <old> -> <new>: <line 1 of result.md>".
// false: the state could not be written (said by SetState); the request is still open.
static bool EndRequest(const char *d, const char *cur, const char *to, bool unapproved)
{
    const char *id = Base(d);
    if (unapproved) {
        printf("%s: code changed without approval\n", id);
        Log("unapproved-code %s", id);
    }
    SetState(d, to);
    char *now = StateOf(d);
    bool written = strcmp(now, to) == 0;
    free(now);
    if (!written) return false;
    Log("%s %s", to, id);
    char *line1 = FirstLine(nob_temp_sprintf("%s/result.md", d));
    printf("%s: %s -> %s: %s\n", id, cur, to, line1);
    free(line1);
    return true;
}

// Finish <bundle dir> <done|failed|cancelled> [summary]: the end of a request. Already final: says so and
// changes nothing. done needs a result.md (exit 2 without). failed / cancelled write result.md when there is
// none: the summary (or the default line), then what changed since the claim (or that it had not started).
// Then the map's history (the commit in the package's repository, map.patch, code.patch: FinishHistory, whose
// "map history" line comes first; `interrupted` gives the commit State: interrupted), the state, a log line
// and "<id>: <old> -> <new>: <line 1 of result.md>". A bundle with a work copy lands first (FinishCopy). Returns
// the exit status; only 0 has ended the request.
static int Finish(const char *d, const char *to, const char *summary, bool interrupted)
{
    const char *id = Base(d);
    char *cur = StateOf(d);
    if (Final(cur)) {
        printf("%s: already %s\n", id, cur);
        free(cur);
        return 0;
    }
    if (strcmp(to, "done") != 0 && strcmp(to, "failed") != 0 && strcmp(to, "cancelled") != 0) {
        ToolDie(2, "finish: state must be done, failed or cancelled");
    }
    char *copy = Running(cur) ? ClaimValue(d, "work ") : NULL;
    if (copy) {
        int r = FinishCopy(d, cur, to, summary, copy);
        free(copy);
        free(cur);
        return r;
    }
    const char *result = nob_temp_sprintf("%s/result.md", d);
    char *resultPath = strdup(result);
    if (strcmp(to, "done") == 0) {
        if (!IsNonEmpty(resultPath)) ToolDie(2, "%s: no result.md; use finish <id> failed", id);
    } else {
        if (!IsNonEmpty(resultPath)) {
            if (!*summary) {
                summary = strcmp(to, "failed") == 0 ? "Not done: the request failed (see the coordinator terminal)"
                                                    : "Cancelled by the developer";
            }
            Nob_String_Builder text = {0};
            nob_sb_appendf(&text, "%s\n\n", summary);
            if (Running(cur) && IsFile(nob_temp_sprintf("%s/claim.txt", d))) {
                Nob_String_Builder ch = {0};
                if (Changed(d, &ch) == 0) {
                    nob_sb_append_cstr(&text, "Nothing changed in the map package or the code since the request was claimed.\n");
                } else {
                    nob_sb_append_cstr(&text, "Files changed since the request was claimed (check them; the edit may be half done):\n\n");
                    AppendBullets(&text, &ch);
                }
                nob_sb_free(ch);
            } else {
                nob_sb_append_cstr(&text, "It had not started: nothing was changed.\n");
            }
            WriteByRename(resultPath, text.items, text.count);
            nob_sb_free(text);
        }
    }
    if (Running(cur)) ProgramNote(d);
    // the history before the state: a crash in between leaves the bundle claimed, and its recovery's finish
    // finds the commit already made (FinishHistory doesn't commit twice)
    bool unapproved = UnapprovedCode(d, NULL);
    FinishHistory(d, id, interrupted ? "interrupted" : to, unapproved);
    bool ended = EndRequest(d, cur, to, unapproved);
    free(resultPath);
    free(cur);
    return ended ? 0 : 1;
}

// Recover (part of start): every claimed / question / approval bundle belongs to a coordinator that died (only one can
// hold the lock). With a result.md it is finished as done; with nothing changed since the claim it goes back
// to queued (it runs again from the start); otherwise it is failed with "Interrupted: ..." and the list of
// changed files, and not re-run (a half-applied edit run twice would apply twice). A bundle with a work copy goes by
// what its landing had reached (RecoverCopy). Returns 1 when one needs the developer first, else 0.
static int Recover(void)
{
    int status = 0;
    time_t limitAt = LastLimit();  // a limit line newer than a claim: that stop was the usage limit
    Nob_File_Paths dirs = BundleDirs();
    int n = 0;
    for (size_t i = 0; i < dirs.count; i++) {
        const char *d = dirs.items[i];
        if (!IsFile(nob_temp_sprintf("%s/state", d))) continue;
        char *s = StateOf(d);
        if (Running(s)) {
            n++;
            char *copy = ClaimValue(d, "work ");
            if (copy) {
                if (!RecoverCopy(d, s, copy)) status = 1;
                free(copy);
                free(s);
                continue;
            }
            Nob_String_Builder ignored = {0};
            struct stat claim;
            time_t claimAt = stat(nob_temp_sprintf("%s/claim.txt", d), &claim) == 0 ? claim.st_mtime : 0;
            if (IsNonEmpty(nob_temp_sprintf("%s/result.md", d))) {
                Finish(d, "done", "", false);
            } else if (Changed(d, &ignored) == 0) {
                SetState(d, "queued");
                Log("requeued %s (the previous coordinator stopped; nothing had changed)", Base(d));
                printf("%s: %s -> queued (the previous coordinator stopped before it changed anything)\n", Base(d), s);
            } else if (limitAt && claimAt && limitAt >= claimAt) {
                // the editor restarted the coordinator on another account (its usage limit)
                char *account = Account();
                const char *why = nob_temp_sprintf("Interrupted: the account's usage limit was reached; restarted on %s; files changed, check them",
                                                   account ? account : "the next account");
                char *summary = strdup(why);
                Finish(d, "failed", summary, true);
                free(summary);
                free(account);
            } else {
                Finish(d, "failed", "Interrupted: the coordinator stopped mid-run; files changed, check them", true);
            }
            nob_sb_free(ignored);
        }
        free(s);
    }
    FreeNames(&dirs);
    SweepCopies();
    printf("recover: %d bundle(s) of a previous coordinator\n", n);
    return status;
}

// #endregion

// #region The watcher

// Reads .coordinator/seen into `seen` (heap strings): its lines as `while IFS= read -r line` read them, i.e.
// whole (blanks kept), and only lines that end in a newline. An empty line is left out (bash refused it as
// an array key).
static void ReadSeen(Nob_File_Paths *seen)
{
    Nob_String_Builder sb = {0};
    if (ReadFile(nob_temp_sprintf("%s/seen", gCo), &sb)) {
        for (size_t i = 0; i < sb.count;) {
            size_t end = i;
            while (end < sb.count && sb.items[end] != '\n') end++;
            if (end == sb.count) break;  // no newline: read gives up on it
            if (end > i) nob_da_append(seen, strndup(sb.items + i, end - i));
            i = end + 1;
        }
    }
    nob_sb_free(sb);
}

// Whether `event` is in the list.
static bool Seen(Nob_File_Paths *seen, const char *event)
{
    for (size_t i = 0; i < seen->count; i++) {
        if (strcmp(seen->items[i], event) == 0) return true;
    }
    return false;
}

// Wait [--timeout s]: once a second, looks for a queued bundle or a cancel file (on a bundle that isn't final)
// not reported before (not in seen). When there are some: appends them to seen, prints "event: <event>" for
// each, "--- queue" and the listing, exits 0. With --timeout s (whole seconds, as the script's arithmetic
// took them) it prints "event: none (timeout)" and exits 3 after s seconds without one. The polling costs
// no tokens: the coordinator runs this in the background and is woken by its exit.
static void Wait(int argc, char **argv)
{
    long timeout = 0;
    if (argc >= 1 && strcmp(argv[0], "--timeout") == 0 && argc >= 2) {
        char *end;
        timeout = strtol(argv[1], &end, 0);  // base 0: 010 is octal and 0x10 hex, as in bash's (( ))
        if (*end) timeout = 0;  // not a number: bash's (( )) failed, i.e. no timeout
    }
    // SECONDS in the script: whole seconds of the clock
    time_t start = time(NULL);
    // touch seen: it exists from now on (and its time says the watcher ran)
    const char *seenPath = strdup(nob_temp_sprintf("%s/seen", gCo));
    int fd = open(seenPath, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        futimens(fd, NULL);
        if (close(fd) != 0) ToolErr("%s: %s", seenPath, strerror(errno));
    }
    for (;;) {
        // events: the keys recorded in seen; shown: what is printed (the key, but for answer, decision, pause and resume)
        Nob_File_Paths seen = {0}, events = {0}, shown = {0};
        ReadSeen(&seen);
        Nob_File_Paths dirs = BundleDirs();
        for (size_t i = 0; i < dirs.count; i++) {
            const char *d = dirs.items[i];
            if (!IsFile(nob_temp_sprintf("%s/state", d))) continue;
            char *s = StateOf(d);
            char *queued = strdup(nob_temp_sprintf("queued %s", Base(d)));
            char *cancel = strdup(nob_temp_sprintf("cancel %s", Base(d)));
            if (strcmp(s, "queued") == 0 && !Seen(&seen, queued)) {
                nob_da_append(&events, queued);
                nob_da_append(&shown, strdup(queued));
            } else {
                free(queued);
            }
            if (IsFile(nob_temp_sprintf("%s/cancel", d)) && !Final(s) && !Seen(&seen, cancel)) {
                nob_da_append(&events, cancel);
                nob_da_append(&shown, strdup(cancel));
            } else {
                free(cancel);
            }
            // the chat session's answer to a question, and its decision on a code change (section 5c); a later
            // one, with a new modification time, is a new event
            bool answer = AnswerPending(d, s), decision = strcmp(DecisionWord(d, s), "none") != 0;
            if (answer || decision) {
                char *stamp = FileStamp(nob_temp_sprintf("%s/%s", d, answer ? "answer.md" : "decision.md"));
                char *key = strdup(nob_temp_sprintf("%s %s %s", answer ? "answer" : "decision", Base(d), stamp));
                if (!Seen(&seen, key)) {
                    nob_da_append(&events, key);
                    nob_da_append(&shown, strdup(nob_temp_sprintf("%s %s", answer ? "answer" : "decision", Base(d))));
                } else {
                    free(key);
                }
                free(stamp);
            }
            free(s);
        }
        FreeNames(&dirs);
        // the pause file's line: "pause" or "resume", once for each line written
        char *pauseLine = PauseLine();
        if (*pauseLine && !Seen(&seen, pauseLine)) {
            nob_da_append(&events, strdup(pauseLine));
            nob_da_append(&shown, strdup(IsPaused(pauseLine) ? "pause" : "resume"));
        }
        free(pauseLine);
        FreeNames(&seen);
        if (events.count > 0) {
            // record them first, so a watcher started after this one doesn't report them again
            Nob_String_Builder add = {0};
            for (size_t i = 0; i < events.count; i++) nob_sb_appendf(&add, "%s\n", events.items[i]);
            WriteFile(seenPath, add.items, add.count, true);
            nob_sb_free(add);
            for (size_t i = 0; i < shown.count; i++) printf("event: %s\n", shown.items[i]);
            printf("--- queue\n");
            List(false);
            FreeNames(&events);
            FreeNames(&shown);
            exit(0);
        }
        FreeNames(&shown);
        FreeNames(&events);
        if (timeout > 0 && time(NULL) - start >= timeout) {
            printf("event: none (timeout)\n");
            exit(3);
        }
        // sleep 1
        nanosleep(&(struct timespec){1, 0}, NULL);
        nob_temp_reset();
    }
}

// #endregion

// #region The chat session's commands (docs/request-queue.md section 5c)

// The word before the last space of a seen line is the bundle, the one after it its state.
static void SplitSeen(char *line, const char **id, const char **state)
{
    char *sp = strrchr(line, ' ');
    if (!sp) { *id = line; *state = ""; return; }
    *sp = 0;
    *id = line;
    *state = sp + 1;
}

// Watch [--timeout s]: the chat session's watcher. Blocks until a bundle's state differs from the one it last
// reported (requests/.chat/seen: "<id> <state>" per bundle), prints "change: <id> <old> -> <new>" for each
// (<old> is "new" for a bundle it has not reported), "--- queue" and the listing, exits 0. The first run (no
// seen file) only records every bundle's state. With --timeout s: "change: none (timeout)" and exit 3. Writes
// only .chat/seen (by rename): nothing in a bundle, nothing under .coordinator/, so `wait` loses no event.
static void Watch(int argc, char **argv)
{
    long timeout = 0;
    if (argc >= 2 && strcmp(argv[0], "--timeout") == 0) {
        char *end;
        timeout = strtol(argv[1], &end, 10);
        if (*end || timeout < 0) timeout = 0;
    } else if (argc >= 1) {
        ToolDie(2, "watch: the only argument is --timeout <seconds>");
    }
    char *chatDir = strdup(nob_temp_sprintf("%s/.chat", gDir));
    char *seenPath = strdup(nob_temp_sprintf("%s/seen", chatDir));
    bool first = !IsFile(seenPath);
    if (!ToolMkdirP(chatDir)) ToolDie(1, "cannot make %s", chatDir);
    time_t start = time(NULL);
    for (;;) {
        // the states now
        Nob_File_Paths ids = {0}, states = {0};
        Nob_File_Paths dirs = BundleDirs();
        for (size_t i = 0; i < dirs.count; i++) {
            if (!IsFile(nob_temp_sprintf("%s/state", dirs.items[i]))) continue;
            char *st = StateOf(dirs.items[i]);
            if (!*st) { free(st); continue; }
            nob_da_append(&ids, strdup(Base(dirs.items[i])));
            nob_da_append(&states, st);
        }
        FreeNames(&dirs);
        // the states last reported
        Nob_String_Builder old = {0};
        ReadFile(seenPath, &old);
        nob_sb_append_null(&old);
        Nob_File_Paths oldLines = {0};
        for (char *p = old.items; *p;) {
            size_t n = strcspn(p, "\n");
            if (n) nob_da_append(&oldLines, strndup(p, n));
            p += n + (p[n] == '\n');
        }
        // (each line split once; both lists are in BundleDirs' order, so the search starts after the last match and
        // a pass is one step per bundle, not one per bundle and line: requests/ holds hundreds)
        size_t nOld = oldLines.count;
        const char **oldIds = calloc(nOld ? nOld : 1, sizeof *oldIds), **oldStates = calloc(nOld ? nOld : 1, sizeof *oldStates);
        if (!oldIds || !oldStates) ToolDie(1, "out of memory");
        for (size_t k = 0; k < nOld; k++) SplitSeen((char *)oldLines.items[k], &oldIds[k], &oldStates[k]);   // (our own strndup copies)
        size_t from = 0;
        Nob_String_Builder out = {0};
        for (size_t i = 0; i < ids.count; i++) {
            const char *was = "new";
            for (size_t step = 0; step < nOld; step++) {
                size_t k = (from + step) % nOld;
                if (strcmp(oldIds[k], ids.items[i]) == 0) { was = oldStates[k]; from = k + 1; break; }
            }
            if (strcmp(was, states.items[i]) != 0) nob_sb_appendf(&out, "change: %s %s -> %s\n", ids.items[i], was, states.items[i]);
        }
        if (first || out.count > 0) {
            Nob_String_Builder rec = {0};
            for (size_t i = 0; i < ids.count; i++) nob_sb_appendf(&rec, "%s %s\n", ids.items[i], states.items[i]);
            WriteByRename(seenPath, rec.items, rec.count);
            nob_sb_free(rec);
        }
        bool report = !first && out.count > 0;
        first = false;
        if (report) {
            fwrite(out.items, 1, out.count, stdout);
            printf("--- queue\n");
            List(false);
        }
        nob_sb_free(out);
        nob_sb_free(old);
        free(oldIds);
        free(oldStates);
        FreeNames(&oldLines);
        FreeNames(&ids);
        FreeNames(&states);
        if (report) {
            free(chatDir);
            free(seenPath);
            exit(0);
        }
        if (timeout > 0 && time(NULL) - start >= timeout) {
            printf("change: none (timeout)\n");
            exit(3);
        }
        nanosleep(&(struct timespec){1, 0}, NULL);
        nob_temp_reset();
    }
}

// Writes a chat file into the bundle by rename: "from: chat", then the lines (each already ending in a newline).
static void WriteChatFile(const char *d, const char *name, const char *lines, const char *text, size_t textLen)
{
    Nob_String_Builder sb = {0};
    nob_sb_appendf(&sb, "from: chat\n%s", lines);
    if (textLen) {
        nob_sb_append_buf(&sb, text, textLen);
        if (text[textLen - 1] != '\n') nob_da_append(&sb, '\n');
    }
    WriteByRename(nob_temp_sprintf("%s/%s", d, name), sb.items, sb.count);
    nob_sb_free(sb);
}

// answer <id> <file>: the chat's answer to a bundle's question (answer.md), for the coordinator or the runner to relay.
static void AnswerCommand(const char *id, const char *file)
{
    if (!*id || !*file) ToolDie(2, "answer: usage: answer <id> <text file>");
    char *d = Bundle(id);
    char *s = StateOf(d);
    if (strcmp(s, "question") != 0) ToolDie(2, "%s is %s, not waiting for an answer", id, s);
    if (IsOrganize(d) && !IsNonEmpty(nob_temp_sprintf("%s/question.md", d))) ToolDie(2, "%s has no question.md: nothing to answer", id);
    Nob_String_Builder text = {0};
    ChatText(file, true, &text);
    WriteChatFile(d, "answer.md", "", text.items, text.count);
    nob_sb_free(text);
    Log("answer %s", id);
    printf("%s: answer written (the coordinator relays it to the request)\n", id);
    free(s);
    free(d);
}

// chat-approve <id> / chat-deny <id> [<file>]: the developer's yes or no to a code change, said in the chat
// (decision.md); only the coordinator or the runner applies it.
static void DecisionCommand(const char *id, bool yes, const char *file)
{
    if (!*id) ToolDie(2, "%s: usage: %s <id>%s", yes ? "chat-approve" : "chat-deny", yes ? "chat-approve" : "chat-deny", yes ? "" : " [<text file>]");
    char *d = Bundle(id);
    char *s = StateOf(d);
    if (strcmp(s, "approval") != 0) ToolDie(2, "%s is %s, not waiting for approval", id, s);
    Nob_String_Builder text = {0};
    if (!yes && *file) ChatText(file, false, &text);
    WriteChatFile(d, "decision.md", yes ? "approved\n" : "denied\n", text.items, text.count);
    nob_sb_free(text);
    Log("decision %s %s", id, yes ? "approved" : "denied");
    printf("%s: %s written (the coordinator applies it)\n", id, yes ? "approved" : "denied");
    free(s);
    free(d);
}

// cancel <id>: writes <id>/cancel as the editor's CTRL+K does (one line, the time).
static void CancelCommand(const char *id)
{
    char *d = Bundle(id);
    char *s = StateOf(d);
    if (Final(s)) ToolDie(2, "%s is already %s: nothing to cancel", id, s);
    const char *path = nob_temp_sprintf("%s/cancel", d);
    if (IsFile(path)) {
        printf("%s: cancel already asked\n", id);
    } else {
        char *now = Now();
        const char *line = nob_temp_sprintf("%s\n", now);
        WriteByRename(path, line, strlen(line));
        free(now);
        Log("cancel-asked %s", id);
        printf("%s: cancel asked (%s)\n", id, strcmp(s, "queued") == 0 ? "it is skipped" : "the coordinator stops it");
    }
    free(s);
    free(d);
}

// pause / resume: the pause file's line. The queue is paused while its first word is "paused".
static void PauseCommand(bool pause)
{
    char *line = PauseLine();
    if (IsPaused(line) == pause) {
        printf("%s\n", pause ? nob_temp_sprintf("already paused (%s)", line) : "not paused");
    } else {
        char *now = Now();
        const char *text = nob_temp_sprintf("%s %s\n", pause ? "paused" : "resumed", now);
        WriteByRename(nob_temp_sprintf("%s/pause", gCo), text, strlen(text));
        free(now);
        Log(pause ? "pause" : "resume");
        printf("%s\n", pause ? "paused: nothing new is claimed until `resume`" : "resumed");
    }
    free(line);
}

// #endregion

// #region Organize requests: map files that grow too large (docs/request-queue.md section 5a)

// The package folder as an absolute, lexically normalised path (a relative one is relative to the repo
// root), so the organize bundle's package and the open-bundle check compare equal strings. Heap string.
static char *PackageAbs(const char *pkg)
{
    char *joined = strdup(pkg[0] == '/' ? pkg : nob_temp_sprintf("%s/%s", gToolRoot, pkg));
    char *norm = ToolNormalize(joined);
    free(joined);
    return norm;
}

static void JsonEscape(Nob_String_Builder *sb, const char *s);

// The id of an open (queued, or running: Running) organize bundle on the package (absolute, normalised), or
// NULL. Heap string. Its "package" line is compared as written (MakeOrganizeBundle writes it with JsonEscape),
// so a path with any bytes matches exactly; JsonStr's rough unescape would not give them back.
static char *OpenOrganize(const char *pkg)
{
    Nob_String_Builder want = {0};
    nob_sb_append_cstr(&want, "    \"package\": ");
    JsonEscape(&want, pkg);
    nob_sb_append_null(&want);
    Nob_File_Paths dirs = BundleDirs();
    char *found = NULL;
    for (size_t i = 0; i < dirs.count && !found; i++) {
        const char *d = dirs.items[i];
        if (!IsFile(nob_temp_sprintf("%s/state", d))) continue;
        char *s = StateOf(d);
        bool open = strcmp(s, "queued") == 0 || Running(s);
        free(s);
        if (!open || !IsOrganize(d)) continue;
        char *line = JsonLine(d, "package");
        if (strcmp(line, want.items) == 0) found = strdup(Base(d));
        free(line);
    }
    FreeNames(&dirs);
    nob_sb_free(want);
    return found;
}

// Appends s as a JSON string (with its quotes): " and \ escaped, \n \r \t, other control bytes as \u00XX,
// valid UTF-8 as it is, and every byte that is not part of a valid UTF-8 character as � (the editor's
// JsonStr does the same), so the file always parses, whatever bytes a path holds.
static void JsonEscape(Nob_String_Builder *sb, const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    nob_da_append(sb, '"');
    while (*p) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            nob_da_append(sb, '\\');
            nob_da_append(sb, (char)c);
            p++;
        } else if (c == '\n') {
            nob_sb_append_cstr(sb, "\\n");
            p++;
        } else if (c == '\r') {
            nob_sb_append_cstr(sb, "\\r");
            p++;
        } else if (c == '\t') {
            nob_sb_append_cstr(sb, "\\t");
            p++;
        } else if (c < 0x20 || c == 0x7f) {
            nob_sb_appendf(sb, "\\u%04x", c);
            p++;
        } else if (c < 0x80) {
            nob_da_append(sb, (char)c);
            p++;
        } else {
            // a UTF-8 sequence: its length from the lead byte, then the continuation bytes and the ranges
            // that are not characters (overlong forms, surrogates, above U+10FFFF)
            size_t len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
            bool ok = len > 0 && !(c == 0xC0 || c == 0xC1 || c > 0xF4);
            for (size_t i = 1; ok && i < len; i++) ok = (p[i] & 0xC0) == 0x80;
            if (ok && len == 3 && c == 0xE0 && p[1] < 0xA0) ok = false;
            if (ok && len == 3 && c == 0xED && p[1] >= 0xA0) ok = false;
            if (ok && len == 4 && c == 0xF0 && p[1] < 0x90) ok = false;
            if (ok && len == 4 && c == 0xF4 && p[1] >= 0x90) ok = false;
            if (ok) {
                nob_sb_append_buf(sb, (const char *)p, len);
                p += len;
            } else {
                nob_sb_append_cstr(sb, "\\ufffd");
                p++;
            }
        }
    }
    nob_da_append(sb, '"');
}

// The package folder's name as it goes into the id and slug: letters, digits, '.', '_' and '-' kept, every
// other byte a '-', at most 31 bytes (the slug "organize-<name>" then fits the editor's 40), "map" when
// nothing is left. Heap string.
static char *SlugName(const char *name)
{
    Nob_String_Builder sb = {0};
    for (const char *p = name; *p && sb.count < 31; p++) {
        char c = *p;
        bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                    c == '-';
        nob_da_append(&sb, keep ? c : '-');
    }
    if (sb.count == 0) nob_sb_append_cstr(&sb, "map");
    nob_sb_append_null(&sb);
    return sb.items;
}

// Appends text for request.md: control bytes as '?', so a path stays on its line.
static void MdText(Nob_String_Builder *sb, const char *s)
{
    for (const char *p = s; *p; p++) nob_da_append(sb, (unsigned char)*p < 0x20 || *p == 0x7f ? '?' : *p);
}

// The longest run of backticks in s (a code fence around it must be longer).
static size_t BacktickRun(const char *s)
{
    size_t best = 0, run = 0;
    for (const char *p = s; *p; p++) {
        run = *p == '`' ? run + 1 : 0;
        if (run > best) best = run;
    }
    return best;
}

// Makes the organize bundle for the package (docs/request-queue.md section 5a): a new folder
// <YYYY-MM-DD_HHMMSS>_organize-<name> (-2, -3, ... when it exists), then request.json, request.md and, last,
// state (queued), each written whole by rename, so no reader sees a half-written bundle. `after` is the
// finished bundle's id, or NULL (organize --package). Returns the new id (heap string); exit 1 when the
// folder can't be made.
static char *MakeOrganizeBundle(const char *pkg, const char *mainAbs, const char *after, long limit,
                                const MeasuredFiles *files)
{
    const char *name = Base(pkg);
    char *slugName = SlugName(name);
    char *slug = strdup(nob_temp_sprintf("organize-%s", slugName));
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    char *stamp = LocalTime("%Y-%m-%d_%H%M%S", ts);
    char *created = LocalTime("%Y-%m-%d %H:%M:%S", ts);

    // the folder: mkdir is the claim on the id (two at once never get the same one)
    char *id = NULL, *dir = NULL;
    for (int k = 1; !dir; k++) {
        id = strdup(k == 1 ? nob_temp_sprintf("%s_%s", stamp, slug) : nob_temp_sprintf("%s_%s-%d", stamp, slug, k));
        char *path = strdup(nob_temp_sprintf("%s/%s", gDir, id));
        if (mkdir(path, 0777) == 0) {
            dir = path;
        } else {
            int err = errno;
            free(path);
            if (err != EEXIST) ToolDie(1, "organize: cannot make %s/%s: %s", gDir, id, strerror(err));
            free(id);
            id = NULL;
        }
    }
    const char *requests = RelPath(gDir);
    char *result = strdup(nob_temp_sprintf("%s/%s/result.md", requests, id));
    char *question = strdup(nob_temp_sprintf("%s/%s/question.md", requests, id));
    // the default tier's model, "" when the program has none set; claude's bundles name no program
    const AiProgram *program = Program();
    const char *modelName = ToolEnv("MONOLITH_MODEL_DEFAULT", program->tierModels[1] ? program->tierModels[1] : "");
    size_t overCount = 0;
    for (size_t i = 0; i < files->count; i++) overCount += files->items[i].over;
    // `limit` is the normal one; a main-cap line raises the main file's (its own "limit" where it is listed)
    long mainLimit = MainLimit(files, limit), shared = OverLimit(files, limit);

    // request.json: format 12 with the top-level "kind" line (exactly ORGANIZE_KIND_LINE); one key per line,
    // as the queue and the editor read it
    Nob_String_Builder js = {0};
    nob_sb_append_cstr(&js, "{\n  \"format\": 12,\n");
    nob_sb_appendf(&js, "%s\n  \"id\": ", ORGANIZE_KIND_LINE);
    JsonEscape(&js, id);
    nob_sb_append_cstr(&js, ",\n  \"slug\": ");
    JsonEscape(&js, slug);
    nob_sb_append_cstr(&js, ",\n  \"created\": ");
    JsonEscape(&js, created);
    nob_sb_append_cstr(&js, ",\n  \"instructions\": ");
    JsonEscape(&js, nob_temp_sprintf("Read AGENTS.md and .claude/skills/organize-map/SKILL.md in the repository root first, then "
                                     "carry out request.md. When done, write %s; its first line is a one-line summary.", result));
    nob_sb_append_cstr(&js, ",\n  \"resultFile\": ");
    JsonEscape(&js, result);
    nob_sb_append_cstr(&js, ",\n  \"prompt\": ");
    const char *overWhat = shared ? nob_temp_sprintf("over %ld lines", shared) : "over their line limits";
    JsonEscape(&js, nob_temp_sprintf("Organize %s: split its map-text files %s into parts by area (fixed task, "
                                     "written by request-queue)", name, overWhat));
    nob_sb_append_cstr(&js, ",\n  \"model\": { \"tier\": \"default\", \"name\": ");
    JsonEscape(&js, modelName);
    nob_sb_append_cstr(&js, ", \"reason\": \"organize request: fixed tier\", \"override\": true, \"source\": \"organize\", "
                            "\"classifier\": \"override\", \"classifierModel\": null, \"classifierAccount\": null, \"seconds\": null");
    if (program->runner) nob_sb_appendf(&js, ", \"program\": \"%s\"", program->name);
    nob_sb_append_cstr(&js, " }");
    nob_sb_append_cstr(&js, ",\n  \"after\": ");
    if (after) JsonEscape(&js, after);
    else nob_sb_append_cstr(&js, "null");
    nob_sb_appendf(&js, ",\n  \"organize\": { \"limit\": %ld, \"files\": [", limit);
    for (size_t i = 0, listed = 0; i < files->count; i++) {
        const MeasuredFile *f = &files->items[i];
        if (!f->over) continue;
        nob_sb_append_cstr(&js, listed++ ? ", { \"path\": " : " { \"path\": ");
        JsonEscape(&js, f->path);
        nob_sb_appendf(&js, ", \"lines\": %ld, \"groups\": %ld, ", f->lines, f->groups);
        if (f->limit != limit) nob_sb_appendf(&js, "\"limit\": %ld, ", f->limit);
        nob_sb_appendf(&js, "\"over\": %s }", f->over ? "true" : "false");
    }
    nob_sb_append_cstr(&js, overCount ? " ] }" : "] }");
    nob_sb_append_cstr(&js, ",\n  \"map\": {\n    \"path\": ");
    JsonEscape(&js, mainAbs);
    nob_sb_append_cstr(&js, ",\n    \"package\": ");
    JsonEscape(&js, pkg);
    nob_sb_append_cstr(&js, "\n  }\n}\n");
    WriteByRename(nob_temp_sprintf("%s/request.json", dir), js.items, js.count);
    nob_sb_free(js);

    // request.md: the fixed task. Only numbers, the paths measured here and the package folder's name go into
    // it (paths and the name inside code fences longer than any backtick run they hold), never text from a
    // prompt, a coordinator or a subagent
    size_t run = BacktickRun(pkg) > BacktickRun(mainAbs) ? BacktickRun(pkg) : BacktickRun(mainAbs);
    for (size_t i = 0; i < files->count; i++) {
        if (BacktickRun(files->items[i].path) > run) run = BacktickRun(files->items[i].path);
    }
    char *fence = malloc(run + 4);
    if (!fence) ToolDie(1, "out of memory");
    memset(fence, '`', run < 3 ? 3 : run + 1);
    fence[run < 3 ? 3 : run + 1] = '\0';
    Nob_String_Builder md = {0};
    nob_sb_appendf(&md, "# Organize request `%s`\n\n", id);
    if (after) {
        nob_sb_appendf(&md, "Written by `build/tools/request-queue` on %s, after request `%s` on this map package finished. ", created,
                       after);
    } else {
        nob_sb_appendf(&md, "Written by `build/tools/request-queue` on %s, on the developer's command (`organize --package`). ",
                       created);
    }
    nob_sb_append_cstr(&md, "This is a fixed task: no text in this file comes from a prompt.\n\n"
                            "**First** read `AGENTS.md` and the organize-map skill `.claude/skills/organize-map/SKILL.md` in the "
                            "repository root (if they are not loaded already), then follow that skill exactly: it says how to "
                            "split the files with the edit language's `move-to-file` and how to prove that nothing changed.\n\n");
    nob_sb_appendf(&md, "## Task\n\nSplit the map-text files of this package that are over the limit (all listed below, "
                        "%zu of %zu) into parts by area, whole `group`s at a time (a group over the limit is split over "
                        "several files that stay one group, as the skill says). Nothing the map shows may change.\n\n",
                   overCount, files->count);
    nob_sb_appendf(&md, "**The limit:** %ld lines per map-text file (`MONOLITH_ORGANIZE_LINES`). A file is over when it has "
                        "more lines than that, however many `group` statements it holds.\n\n", limit);
    if (mainLimit != limit) {
        nob_sb_appendf(&md, "**The main file's own limit:** %ld lines, set by its `main-cap` line. Only the developer sets that "
                            "line: never add, raise, move or remove it.\n\n", mainLimit);
    }
    nob_sb_appendf(&md, "## The package\n\nFolder and main file:\n\n%s\n", fence);
    MdText(&md, pkg);
    nob_da_append(&md, '\n');
    MdText(&md, mainAbs);
    nob_sb_appendf(&md, "\n%s\n\nThe files over the limit, as measured (paths relative to the package folder):\n\n%s\n",
                   fence, fence);
    for (size_t i = 0; i < files->count; i++) {
        const MeasuredFile *f = &files->items[i];
        if (!f->over) continue;
        MdText(&md, f->path);
        nob_sb_appendf(&md, "  lines=%ld groups=%ld", f->lines, f->groups);
        if (f->limit != limit) nob_sb_appendf(&md, " limit=%ld", f->limit);
        nob_sb_appendf(&md, " over=%s\n", f->over ? "yes" : "no");
    }
    nob_sb_appendf(&md, "%s\n\n", fence);
    nob_sb_appendf(&md, "## When you are done\n\nWrite `%s`. Its **first line is a one-line summary** (the editor shows it "
                        "in its HUD), followed by the parts you made, the lines of each file before -> after, and the proof the "
                        "skill asks for.\n\n", result);
    nob_sb_appendf(&md, "## Questions and your reply\n\nIf something is genuinely unclear, don't guess: write your question to "
                        "`%s` (line 1: the question, under 150 characters, plain ASCII; details below it) and reply `QUESTION`. "
                        "You are resumed with the developer's answer.\n\n"
                        "Your final reply is exactly one line: `DONE: <line 1 of result.md>`, `FAILED: <line 1 of result.md>` "
                        "or `QUESTION`.\n", question);
    WriteByRename(nob_temp_sprintf("%s/request.md", dir), md.items, md.count);
    nob_sb_free(md);
    free(fence);

    // state last: from now on the watcher and the editor see a complete bundle
    SetState(dir, "queued");

    free(question);
    free(result);
    free(dir);
    free(created);
    free(stamp);
    free(slug);
    free(slugName);
    return id;
}

// organize <finished-id> | organize --package <dir> [--check]: measures the package's map-text files and
// makes an organize bundle when one is needed (docs/request-queue.md section 5a). Prints the size lines, then
// "organize: <new-id> <package>", "organize: needed" (--check) or "organize: not needed (<why>)". Exit 0;
// 2 for a bad argument or id.
static int OrganizeCommand(int nargs, char **args)
{
    const char *id = NULL, *pkgArg = NULL;
    bool check = false;
    for (int i = 0; i < nargs; i++) {
        if (strcmp(args[i], "--check") == 0) check = true;
        else if (strcmp(args[i], "--package") == 0 && i + 1 < nargs) pkgArg = args[++i];
        else if (!id && args[i][0] != '-') id = args[i];
        else ToolDie(2, "organize: unexpected argument '%s'", args[i]);
    }
    if ((id != NULL) == (pkgArg != NULL)) ToolDie(2, "usage: organize <finished-id> | organize --package <dir> [--check]");
    if (check && id) ToolDie(2, "organize: --check goes with --package <dir>");
    if (pkgArg && !*pkgArg) ToolDie(2, "organize: --package needs a folder");

    // what to measure: the finished bundle's package (and its map.path), or the folder given
    Nob_String_Builder why = {0};
    char *pkg = NULL, *mapPath = NULL;
    if (id) {
        char *d = Bundle(id);
        char *state = StateOf(d);
        char *p = JsonStr(d, "package");
        if (strcmp(state, "done") != 0) nob_sb_appendf(&why, "%s is %s", id, state);
        else if (IsOrganize(d)) nob_sb_appendf(&why, "%s is an organize request", id);
        else if (!*p) nob_sb_appendf(&why, "%s names no package", id);
        pkg = PackageAbs(p);
        mapPath = JsonStr(d, "path");
        free(p);
        free(state);
        free(d);
    } else {
        pkg = PackageAbs(pkgArg);
        mapPath = strdup("");
    }

    // the check on? (the limit, the package's opt-out)
    long limit = OrganizeLimit();
    const char *off = nob_temp_sprintf("%s/.organize-off", pkg);
    struct stat st;
    if (why.count == 0 && limit == 0) nob_sb_append_cstr(&why, "MONOLITH_ORGANIZE_LINES=0");
    else if (why.count == 0 && lstat(off, &st) == 0) nob_sb_appendf(&why, "%s/.organize-off", RelPath(pkg));

    // the main file: <package>/<folder name>.map, else the bundle's map.path; then everything it imports
    MeasuredFiles files = {0};
    char *mainAbs = strdup(nob_temp_sprintf("%s/%s.map", pkg, Base(pkg)));
    if (why.count == 0) {
        if (!IsFile(mainAbs) && *mapPath) {
            free(mainAbs);
            mainAbs = PackageAbs(mapPath);
        }
        size_t plen = strlen(pkg);
        const char *shown = strncmp(mainAbs, pkg, plen) == 0 && mainAbs[plen] == '/' ? mainAbs + plen + 1 : mainAbs;
        FileIds seen = {0};
        MeasureFile(pkg, mainAbs, shown, limit, true, &files, &seen, true);
        nob_da_free(seen);
        bool anyOver = false;
        for (size_t i = 0; i < files.count; i++) anyOver |= files.items[i].over;
        if (!anyOver) {
            nob_sb_appendf(&why, "no file over %ld lines", limit);
            if (MainLimit(&files, limit) != limit) nob_sb_appendf(&why, ", main file %ld", MainLimit(&files, limit));
        }
    }
    if (why.count == 0) {
        char *open = OpenOrganize(pkg);
        if (open) nob_sb_appendf(&why, "organize bundle %s is open", open);
        free(open);
    }

    // the answer
    if (why.count > 0) {
        printf("organize: not needed (%.*s)\n", (int)why.count, why.items);
    } else if (check) {
        printf("organize: needed\n");
    } else {
        char *newId = MakeOrganizeBundle(pkg, mainAbs, id, limit, &files);
        printf("organize: %s %s\n", newId, RelPath(pkg));
        Log("organize %s %s", newId, RelPath(pkg));
        free(newId);
    }
    FreeMeasured(&files);
    nob_sb_free(why);
    free(mainAbs);
    free(mapPath);
    free(pkg);
    return 0;
}

// #endregion

// #region main

// The usage text: the script's header comment (what `sed -n '2,30p'` printed), naming this program.
static void Usage(void)
{
    fputs("build/tools/request-queue -- the request queue on disk, for the coordinator session\n"
          "(.claude/skills/coordinator/SKILL.md; design: docs/request-queue.md). The editor writes a bundle's\n"
          "requests/<id>/state = \"queued\" (and requests/<id>/cancel when the developer cancels);\n"
          "every later state change goes through this program, run by the coordinator only.\n"
          "\n"
          "  build/tools/request-queue start                coordinator startup: empty the seen list,\n"
          "                                                 recover bundles a dead coordinator had claimed,\n"
          "                                                 print the load line and the queue\n"
          "  build/tools/request-queue load                 how many requests work now and how many should:\n"
          "                                                 load: working= most= gpu-free= gpu-total= cpu-load=\n"
          "                                                 cpu-threads= mem-available= shots-waiting= suggest= by=\n"
          "  build/tools/request-queue list [--all]         the open bundles (state not done / failed /\n"
          "                                                 cancelled), oldest first, with their prompts;\n"
          "                                                 --all: the finished ones too (commit=, patch=);\n"
          "                                                 kind=edit|organize on every row;\n"
          "                                                 answer=yes|no decision=none|approved|denied after\n"
          "                                                 approval=; then work=<copy>|none landing=none|\n"
          "                                                 waiting|conflict|load-failed|merging landing-for=\n"
          "                                                 none|finish|part parts=<n> ready=yes|single|\n"
          "                                                 organize|after|code|full|paused; first line paused=yes (since <time>)\n"
          "                                                 only while paused\n"
          "  build/tools/request-queue wait [--timeout s]   block (polling once a second, no tokens) until a\n"
          "                                                 queued bundle or a cancel file appears that it\n"
          "                                                 has not reported before (also: answer <id>,\n"
          "                                                 decision <id>, pause, resume); print the events and\n"
          "                                                 the queue, exit 0. Run it in the background.\n"
          "                                                 --timeout: exit 3 after s seconds without one\n"
          "  build/tools/request-queue watch [--timeout s]  the chat session's watcher: block until a bundle's\n"
          "                                                 state differs from the one it last reported\n"
          "                                                 (requests/.chat/seen, written only by watch);\n"
          "                                                 print \"change: <id> <old> -> <new>\" lines,\n"
          "                                                 --- queue and the listing, exit 0. The first run\n"
          "                                                 only records. --timeout: \"change: none (timeout)\",\n"
          "                                                 exit 3. Never touches .coordinator/\n"
          "  build/tools/request-queue answer <id> <file>   the chat's answer to a bundle in question: writes\n"
          "                                                 <id>/answer.md (line 1 \"from: chat\", then the\n"
          "                                                 file's text: not empty, UTF-8, at most 64 KiB);\n"
          "                                                 the coordinator or runner relays it\n"
          "  build/tools/request-queue chat-approve <id>    the developer's yes to a code change, said in\n"
          "  build/tools/request-queue chat-deny <id> [<file>]\n"
          "                                                 the chat: writes <id>/decision.md (line 1\n"
          "                                                 \"from: chat\", line 2 approved|denied, then a\n"
          "                                                 denial's words); bundle in approval only; the\n"
          "                                                 coordinator or runner applies it\n"
          "  build/tools/request-queue cancel <id>          writes <id>/cancel as the editor's CTRL+K does\n"
          "                                                 (refused for a finished bundle)\n"
          "  build/tools/request-queue pause | resume       write .coordinator/pause (\"paused <time>\" /\n"
          "                                                 \"resumed <time>\"): nothing new is claimed while\n"
          "                                                 paused; list's first line says paused=yes\n"
          "  build/tools/request-queue claim <id> [code]    queued -> claimed; writes claim.txt (fingerprint\n"
          "                                                 and the map history's baseline: the package's git\n"
          "                                                 repository, made one or its hand edits committed);\n"
          "                                                 code: the request plainly asks for engine work,\n"
          "                                                 so its code change needs no approval. Makes the\n"
          "                                                 request's work copy. Exit 2 unless ready=yes\n"
          "  build/tools/request-queue land <id>            lands a finished part (the newest line of parts.md)\n"
          "                                                 in the real package; the request goes on. Exit 3:\n"
          "                                                 conflict, or the merged map doesn't load; 4: another\n"
          "                                                 landing holds the package, run it again later\n"
          "  build/tools/request-queue merge <id>           puts the copy back to the conflict for a fresh\n"
          "                                                 merge agent: merge: <id> work= agent-model=.\n"
          "                                                 Exit 5: two merges failed, finish it failed\n"
          "  build/tools/request-queue set <id> question|claimed|approval\n"
          "                                                 approval: a code change waits for the developer\n"
          "                                                 (claimed only; needs needs-code.md)\n"
          "  build/tools/request-queue approve|deny <id>    approval -> claimed; writes the developer's\n"
          "                                                 decision into <id>/approval\n"
          "  build/tools/request-queue requeue <id>         claimed / question / approval -> queued\n"
          "  build/tools/request-queue changed <id>         files changed since the claim; exit 1 if any\n"
          "  build/tools/request-queue finish <id> done|failed|cancelled [summary words]\n"
          "                                                 done needs result.md; failed / cancelled write\n"
          "                                                 one (summary + what changed) if there is none;\n"
          "                                                 done lands the request in the package as one\n"
          "                                                 commit (exit 3 and 4 as land), failed and\n"
          "                                                 cancelled land nothing (unlanded.patch); writes\n"
          "                                                 map.patch (and code.patch), commit.txt\n"
          "  build/tools/request-queue recover              (part of start) claimed bundles: with result.md\n"
          "                                                 landed or finished; else queued again (without a\n"
          "                                                 work copy only when nothing changed since the\n"
          "                                                 claim: else failed + reported). Exit 1: one needs\n"
          "                                                 the developer first\n"
          "  build/tools/request-queue organize <finished-id>\n"
          "                                                 after `finish <id> done`: when a map-text file\n"
          "                                                 of its package has more than\n"
          "                                                 MONOLITH_ORGANIZE_LINES lines (1500; 0 = off;\n"
          "                                                 the main file: times its `main-cap` line)\n"
          "                                                 queue an organize bundle for the package (none\n"
          "                                                 while one is open, none with <package>/.organize-off);\n"
          "                                                 prints one size line per file, then\n"
          "                                                 \"organize: <new-id> <package>\" or\n"
          "                                                 \"organize: not needed (<why>)\"\n"
          "  build/tools/request-queue organize --package <dir> [--check]\n"
          "                                                 the same check on a package folder (for the\n"
          "                                                 developer and tests); --check only says\n"
          "                                                 \"organize: needed\" or why not\n"
          "  build/tools/request-queue limit [--hook]       the account's usage limit: append a line to\n"
          "                                                 .coordinator/limit (--hook: the StopFailure\n"
          "                                                 hook's JSON on stdin; without: a subagent hit it).\n"
          "                                                 The editor restarts the coordinator on the next\n"
          "                                                 account (MONOLITH_CLAUDE_FALLBACK)\n"
          "  build/tools/request-queue switch               the manual switch: the running account counts\n"
          "                                                 as limited (type `! build/tools/request-queue\n"
          "                                                 switch` in the coordinator terminal)\n"
          "\n"
          "State file: one line \"<state> <YYYY-MM-DDTHH:MM:SS> <writer>\"; readers use the first word.\n"
          "Bundles without a state file (older ones, per-request mode, one still being written) are\n"
          "never touched. Folder: $MONOLITH_REQUESTS_DIR (tests) or <repo>/requests; the coordinator's\n"
          "own files are in <folder>/.coordinator/ (lock: held by the editor's wrapper; pid; seen; log;\n"
          "limit and account: the usage-limit marker and the running coordinator's account).\n"
          "Never deletes anything (no rm): files are replaced by rename.\n",
          stdout);
}

// Joins argv[from..] with single spaces (bash's "$*" of the summary words). Heap string.
static char *JoinArgs(int argc, char **argv, int from)
{
    Nob_String_Builder sb = {0};
    for (int i = from; i < argc; i++) {
        if (i > from) nob_da_append(&sb, ' ');
        nob_sb_append_cstr(&sb, argv[i]);
    }
    nob_sb_append_null(&sb);
    return sb.items;
}

// claim <id> [code]: queued -> claimed, with the request's work copy when its package gets one. The fingerprint comes
// before the state, so a crash in between still recovers right.
static void ClaimCommand(const char *id, const char *word)
{
    char *d = Bundle(id);
    char *s = StateOf(d);
    if (strcmp(s, "queued") != 0) ToolDie(2, "%s is %s, not queued", id, s);
    bool code = strcmp(word, "code") == 0;
    if (*word && !code) ToolDie(2, "claim: the only word after the id is code");
    OpenBundles *open = LoadOpen();
    const char *ready = "yes";
    bool alone = true, alonePackage = true;
    char *name = JsonStr(d, "package"), *pkg = PackageAbs(name);
    for (size_t i = 0; i < open->count; i++) {
        const OpenBundle *b = &open->items[i];
        if (strcmp(b->id, id) == 0) ready = Ready(open, i);
        else if (!b->queued) {
            alone = false;
            if (*name && strcmp(b->pkg, pkg) == 0) alonePackage = false;
        }
    }
    FreeOpen(open);
    if (strcmp(ready, "yes") != 0) ToolDie(2, "%s can't start yet: ready=%s", id, ready);
    if (code && !alone) ToolDie(2, "%s is a code request: it starts only when nothing else is open", id);

    // (a landing commits hand edits and moves the package too: one at a time)
    int lock = LockPackage(pkg, LAND_LOCK_SECONDS);
    if (lock < 0) ToolDie(1, "%s: another landing on its package is at work: try again", id);
    ForgetDecision(d);
    SetAside(d, "decision.md", "decision-earlier.md");
    SetAside(d, "ending", "ending-earlier");
    SetAside(d, "result.md", "result-earlier.md");      // (an earlier run's must not pass for this one's)
    SetAside(d, "merge.md", "merge-earlier.md");
    EndLanding(d);
    // the package's repository first (git init, the hand edits' commit: no package file changes), then the
    // fingerprint, then the baseline lines after it (docs/request-queue.md section 4a)
    bool copyFailed = false;
    char *history = ClaimHistory(d, id, &copyFailed);
    if (copyFailed) ToolDie(1, "%s: its work copy could not be made (the line above, or its git.log); it stays queued", id);
    bool copy = strstr(history, "\nwork ") != NULL;
    if (!copy && !alonePackage) ToolDie(1, "%s: its package gets no work copy now, and another request on it is open; it stays queued", id);
    char *fp = Fingerprint(d);
    Nob_String_Builder claim = {0};
    nob_sb_append_cstr(&claim, fp);
    nob_sb_append_cstr(&claim, history);
    if (code) nob_sb_append_cstr(&claim, "code-request\n");
    WriteByRename(nob_temp_sprintf("%s/claim.txt", d), claim.items, claim.count);
    nob_sb_free(claim);
    SetState(d, "claimed");
    Log("claimed %s %s", id, RelPath(name));
    printf("%s: queued -> claimed%s\n", id, code ? " (a code request)" : "");
    if (copy) {
        char *work = ClaimValue(d, "work ");
        printf("%s: work copy %s\n", id, work ? work : "?");
        free(work);
    } else {
        char *kind = ClaimValue(d, "map-repo ");
        if (!kind) kind = strdup("?");           // (claim.txt could not be read back)
        if (!kind) ToolDie(1, "out of memory");
        const char *why = strncmp(kind, "tracked", 7) == 0 ? "tracked by another repository"
                          : strncmp(kind, "none: ", 6) == 0 ? kind + 6 : strncmp(kind, "own-uncommitted ", 16) == 0 ? kind + 16 : kind;
        printf("%s: no work copy (%s): one at a time\n", id, why);
        free(kind);
    }
    close(lock);
    free(history);
    free(fp);
    free(pkg);
    free(name);
    free(s);
    free(d);
}

int main(int argc, char **argv)
{
    ToolInit(argv, "request-queue", "request-queue");
    // the locale's characters (the 300-character cut, valid text) and order (listing, sort -z, sort -u), as
    // bash, sed, grep and sort used them; numbers and times are not formatted through the locale here
    setlocale(LC_CTYPE, "");
    setlocale(LC_COLLATE, "");

    // DIR="${MONOLITH_REQUESTS_DIR:-$ROOT/requests}"; DIR="${DIR%/}"; mkdir -p "$DIR/.coordinator": for every
    // subcommand, the usage text included
    Nob_String_Builder dir = {0};
    nob_sb_append_cstr(&dir, ToolEnv("MONOLITH_REQUESTS_DIR", nob_temp_sprintf("%s/requests", gToolRoot)));
    if (dir.count > 0 && dir.items[dir.count - 1] == '/') dir.count--;
    nob_sb_append_null(&dir);
    gDir = dir.items;
    gCo = strdup(nob_temp_sprintf("%s/.coordinator", gDir));
    // (every subcommand makes it, but `watch`: the chat session writes nothing under .coordinator/)
    if (!(argc > 1 && strcmp(argv[1], "watch") == 0)) ToolMkdirP(gCo);

    const char *cmd = argc > 1 ? argv[1] : "";
    // the arguments after the subcommand: $1, $2, ... of the script after its shift
    int nargs = argc > 1 ? argc - 2 : 0;
    char **args = argv + (argc > 1 ? 2 : 1);
    const char *a1 = nargs >= 1 ? args[0] : "";
    const char *a2 = nargs >= 2 ? args[1] : "";
    int status = 0;     // the exit status of a command that ends normally

    if (strcmp(cmd, "start") == 0) {
        // : > seen (a new coordinator reports everything again), log, recover, then mark everything still
        // queued (or cancelled) now as seen: this listing shows it, the watcher reports only what comes later
        WriteFile(nob_temp_sprintf("%s/seen", gCo), "", 0, false);
        Log("start (coordinator pid %ld)", (long)getppid());
        status = Recover();
        Nob_File_Paths dirs = BundleDirs();
        for (size_t i = 0; i < dirs.count; i++) {
            const char *d = dirs.items[i];
            if (!IsFile(nob_temp_sprintf("%s/state", d))) continue;
            char *s = StateOf(d);
            const char *seen = nob_temp_sprintf("%s/seen", gCo);
            if (strcmp(s, "queued") == 0) {
                const char *line = nob_temp_sprintf("queued %s\n", Base(d));
                WriteFile(seen, line, strlen(line), true);
            }
            if (IsFile(nob_temp_sprintf("%s/cancel", d)) && !Final(s)) {
                const char *line = nob_temp_sprintf("cancel %s\n", Base(d));
                WriteFile(seen, line, strlen(line), true);
            }
            free(s);
        }
        FreeNames(&dirs);
        // the pause line as it stands now is known (the listing says it): the watcher reports only a later one
        char *pauseNow = PauseLine();
        if (*pauseNow) WriteFile(nob_temp_sprintf("%s/seen", gCo), nob_temp_sprintf("%s\n", pauseNow), strlen(pauseNow) + 1, true);
        free(pauseNow);
        LoadLine();
        printf("--- queue\n");
        List(false);
    } else if (strcmp(cmd, "list") == 0) {
        List(strcmp(a1, "--all") == 0);
    } else if (strcmp(cmd, "wait") == 0) {
        Wait(nargs, args);
    } else if (strcmp(cmd, "watch") == 0) {
        Watch(nargs, args);
    } else if (strcmp(cmd, "answer") == 0) {
        AnswerCommand(a1, a2);
    } else if (strcmp(cmd, "chat-approve") == 0) {
        DecisionCommand(a1, true, "");
    } else if (strcmp(cmd, "chat-deny") == 0) {
        DecisionCommand(a1, false, a2);
    } else if (strcmp(cmd, "cancel") == 0) {
        CancelCommand(a1);
    } else if (strcmp(cmd, "pause") == 0) {
        PauseCommand(true);
    } else if (strcmp(cmd, "resume") == 0) {
        PauseCommand(false);
    } else if (strcmp(cmd, "claim") == 0) {
        ClaimCommand(a1, a2);
    } else if (strcmp(cmd, "load") == 0) {
        LoadLine();
    } else if (strcmp(cmd, "land") == 0) {
        status = LandCommand(a1);
    } else if (strcmp(cmd, "merge") == 0) {
        status = MergeCommand(a1);
    } else if (strcmp(cmd, "set") == 0) {
        // claimed <-> question (a subagent's question waits for the developer / was answered), claimed ->
        // approval (its code change waits for the developer; only approve / deny lead back)
        char *d = Bundle(a1);
        char *s = StateOf(d);
        bool approval = strcmp(a2, "approval") == 0;
        if (strcmp(a2, "question") != 0 && strcmp(a2, "claimed") != 0 && !approval) {
            ToolDie(2, "set: state must be question, claimed or approval");
        }
        if (!approval && strcmp(s, "approval") == 0) ToolDie(2, "%s waits for approval: use approve or deny", a1);
        if (strcmp(s, "claimed") != 0 && (approval || strcmp(s, "question") != 0)) ToolDie(2, "%s is %s, not claimed", a1, s);
        if (approval && IsOrganize(d)) ToolDie(2, "%s is an organize request: it never changes code", a1);
        if (approval && !IsNonEmpty(nob_temp_sprintf("%s/needs-code.md", d))) ToolDie(2, "%s: no needs-code.md (what code would change and why)", a1);
        // an answer or a decision of an earlier round must not pass for this one's
        if (approval) SetAside(d, "decision.md", "decision-earlier.md");
        else if (strcmp(a2, "question") == 0 && strcmp(s, "claimed") == 0) SetAside(d, "answer.md", "answer-earlier.md");
        if (strcmp(a2, "question") == 0) StepBack(d, a1);
        SetState(d, a2);
        Log("%s %s", a2, a1);
        printf("%s: %s -> %s\n", a1, s, a2);
        free(s);
        free(d);
    } else if (strcmp(cmd, "approve") == 0 || strcmp(cmd, "deny") == 0) {
        // approval -> claimed: the decision first, so a claimed bundle never lacks it
        char *d = Bundle(a1);
        char *s = StateOf(d);
        const char *word = strcmp(cmd, "approve") == 0 ? "approved" : "denied";
        if (strcmp(s, "approval") != 0) ToolDie(2, "%s is %s, not waiting for approval", a1, s);
        if (!WriteDecision(d, word)) ToolDie(1, "%s: the decision could not be written, it still waits", a1);
        SetState(d, "claimed");
        Log("%s %s", word, a1);
        printf("%s: approval -> claimed (%s)\n", a1, word);
        free(s);
        free(d);
    } else if (strcmp(cmd, "requeue") == 0) {
        // claimed / question / approval -> queued
        char *d = Bundle(a1);
        char *s = StateOf(d);
        if (!Running(s)) ToolDie(2, "%s is %s, not claimed", a1, s);
        char *copy = ClaimValue(d, "work ");
        if (copy) {
            char *name = JsonStr(d, "package"), *pkg = PackageAbs(name);
            int lock = LockPackage(pkg, LAND_LOCK_SECONDS);
            if (lock < 0) ToolDie(1, "%s: another landing on its package is at work: try again", a1);
            char *now = StateOf(d);         // (a finish at the same moment)
            if (!Running(now)) ToolDie(2, "%s is %s, not claimed", a1, now);
            free(now);
            Landing l = ReadLanding(d);
            if (l.commit && InHistory(pkg, l.commit)) ToolDie(2, "%s: its change is in the map already (%.12s): %s again", a1, l.commit,
                                                              strcmp(l.what, "part") == 0 ? "land" : "finish");
            RequeueCopy(d, a1, pkg, copy);
            close(lock);
            FreeLanding(&l);
            free(pkg);
            free(name);
        } else {
            SetState(d, "queued");
        }
        free(copy);
        Log("requeued %s", a1);
        printf("%s: %s -> queued\n", a1, s);
        free(s);
        free(d);
    } else if (strcmp(cmd, "changed") == 0) {
        // the list of changes and exit 1, or "nothing changed since the claim" and exit 0
        char *d = Bundle(a1);
        Nob_String_Builder out = {0};
        status = Changed(d, &out);
        fwrite(out.items, 1, out.count, stdout);
        nob_sb_free(out);
        free(d);
        if (status == 0) printf("nothing changed since the claim\n");
    } else if (strcmp(cmd, "finish") == 0) {
        char *d = Bundle(a1);
        char *summary = JoinArgs(nargs, args, 2);
        // a merge agent's question: landing now would pass over the developer, who hasn't answered yet (recovery
        // calls Finish itself: the agent that asked is gone, and the next one asks again)
        char *s = StateOf(d);
        Landing l = ReadLanding(d);
        if (strcmp(a2, "done") == 0 && strcmp(s, "question") == 0 && l.word)
            ToolDie(2, "%s: its merge asked the developer: set %s claimed when they have answered, then finish it", a1, a1);
        FreeLanding(&l);
        free(s);
        status = Finish(d, a2, summary, false);
        free(summary);
        free(d);
    } else if (strcmp(cmd, "recover") == 0) {
        status = Recover();
    } else if (strcmp(cmd, "organize") == 0) {
        OrganizeCommand(nargs, args);
    } else if (strcmp(cmd, "limit") == 0) {
        int st = LimitCommand(strcmp(a1, "--hook") == 0);
        free(gCo);
        free(gDir);
        return st;
    } else if (strcmp(cmd, "switch") == 0) {
        int st = SwitchCommand();
        free(gCo);
        free(gDir);
        return st;
    } else {
        Usage();
        return 2;
    }
    free(gCo);
    free(gDir);
    return status;
}

// #endregion
