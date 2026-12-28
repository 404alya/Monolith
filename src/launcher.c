// Launcher: request bundles, the request queue + coordinator session, polling for result.md
//
// A submitted request becomes a self-contained folder requests/<id>/, handed to the AI program
// (MONOLITH_AI, src/aiprogram.h) through the coordinator's queue (default) or a terminal per request (MONOLITH_LAUNCH). The
// user's prompt never goes on a command line: it lives only in the bundle (and the classifier's
// stdin), and every process is started from an argv array (no shell). Linux only.
// Reference: docs/code/launcher.md

#define _XOPEN_SOURCE 700           // POSIX 2008 + XSI: fork, setsid, readlink, realpath
#define _DEFAULT_SOURCE             // flock (the coordinator's lock)

#include "launcher.h"
#include "classifier.h"
#include "ui.h"
#include "png.h"
#include "dirscan.h"
#include "scratch.h"     // MonoScratchTemp: the classifier's temporary folder
#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <time.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>   // flock
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <strings.h>  // strncasecmp
#include <unistd.h>
extern char **environ;

#ifndef PROJECT_PATH
#   define PROJECT_PATH ""
#endif

// Memory: the open requests, the tracked child processes, a bundle's selection / nearby
// tables and the split command lines are heap arrays (MS_RESERVE / MS_PUSH); no count
// limits. Bundles are built and freed per submit; LauncherShutdown frees the rest.
#define POLL_INTERVAL       0.5f    // seconds between result.md checks
#define DONE_SHOW_TIME      20.0f   // finished requests stay in the HUD this long
#define DONE_FADE_TIME      3.0f    // ... fading out over the last seconds
#define HUD_ROW_STEP        24      // height of one line of the request list
#define NEARBY_RADIUS       30.0f   // "nearby context" radius around the hit point, metres
#define SLUG_MAX            40

// ======================================================================================
// #region Paths and small helpers
// ======================================================================================

static char rootDir[1024];          // repo root (or exe dir), trailing slash
static char requestsDir[1100];      // rootDir + "requests/" (or $MONOLITH_REQUESTS_DIR), trailing slash
static char coordDir[1200];         // requestsDir + ".coordinator/": the coordinator's lock, seen, log
static unsigned requestsHash;       // 0, or with MONOLITH_REQUESTS_DIR a hash of it (window title / mark)

static void InitCoordinatorMark(void);
static void AbsPath(const char *in, char *out, int outSize);

static void InitPaths(void)
{
    if (requestsDir[0]) return;
    if (PROJECT_PATH[0] && DirectoryExists(PROJECT_PATH)) snprintf(rootDir, sizeof(rootDir), "%s", PROJECT_PATH);
    else snprintf(rootDir, sizeof(rootDir), "%s", GetApplicationDirectory());
    size_t n = strlen(rootDir);
    if (n == 0) snprintf(rootDir, sizeof(rootDir), "./");
    else if (rootDir[n - 1] != '/' && rootDir[n - 1] != '\\' && n + 1 < sizeof(rootDir)) strcat(rootDir, "/");
    // MONOLITH_REQUESTS_DIR (tests only): bundles, queue and coordinator lock elsewhere, so a
    // test never meets the developer's coordinator. Bundles still name requests/<id>/ in
    // their commands.
    const char *over = getenv("MONOLITH_REQUESTS_DIR");
    if (over && *over) {
        MakeDirectory(over);
        AbsPath(over, requestsDir, sizeof(requestsDir));
        n = strlen(requestsDir);
        if (n && requestsDir[n - 1] != '/' && requestsDir[n - 1] != '\\' && n + 1 < sizeof(requestsDir)) strcat(requestsDir, "/");
        requestsHash = 2166136261u;
        for (const char *c = requestsDir; *c; c++) requestsHash = (requestsHash ^ (unsigned char)*c) * 16777619u;
        if (!requestsHash) requestsHash = 1;
    } else snprintf(requestsDir, sizeof(requestsDir), "%srequests/", rootDir);
    snprintf(coordDir, sizeof(coordDir), "%s.coordinator/", requestsDir);
    InitCoordinatorMark();
}

// Absolute path of a file (falls back to the input if it can't be resolved)
static void AbsPath(const char *in, char *out, int outSize)
{
    char buf[4096];
    if (realpath(in, buf)) snprintf(out, outSize, "%s", buf);
    else snprintf(out, outSize, "%s", in);
}

static void BinaryPath(char *out, int outSize)
{
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) { buf[n] = 0; snprintf(out, outSize, "%s", buf); }
    else snprintf(out, outSize, "%smonolith", GetApplicationDirectory());
}

static int MakeDir(const char *path)
{
    return mkdir(path, 0755);
}

// Words of a command line (an environment variable): a heap copy of the text, split in place
typedef struct { char *buf; char **tok; int count, cap; } ArgList;

static void FreeArgs(ArgList *a)
{
    free(a->buf);
    free(a->tok);
    memset(a, 0, sizeof(*a));
}

// Splits s on whitespace (s NULL = no words). False when out of memory (a is empty then).
static bool SplitArgs(const char *s, ArgList *a)
{
    memset(a, 0, sizeof(*a));
    if (!(a->buf = MS_StrDup(s ? s : ""))) return false;
    char *p = a->buf;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char **slot = MS_PUSH(a->tok, a->count, a->cap);
        if (!slot) { FreeArgs(a); return false; }
        *slot = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) *p++ = 0;
    }
    return true;
}

// $MONOLITH_CLAUDE_ARGS split into words, without a --model that has no value: a bare
// `--model` as the last word, or `--model=` with nothing after the '='. Passed on, such a
// word would take the next argument as the model name, which is the prompt (Claude Code
// would then start without a prompt and with a bogus model). Logs a warning (warn) and sets
// *dropped when it removed one. False when out of memory (a is empty then).
static bool ClaudeArgs(ArgList *a, bool *dropped, bool warn)
{
    if (dropped) *dropped = false;
    if (!SplitArgs(getenv("MONOLITH_CLAUDE_ARGS"), a)) return false;
    int n = 0;
    for (int i = 0; i < a->count; i++) {
        const char *t = a->tok[i];
        if ((strcmp(t, "--model") == 0 && i + 1 == a->count) || strcmp(t, "--model=") == 0) {
            if (warn) TraceLog(LOG_WARNING, "monolith: MONOLITH_CLAUDE_ARGS: '%s' without a model name ignored", t);
            if (dropped) *dropped = true;
            continue;
        }
        a->tok[n++] = a->tok[i];
    }
    a->count = n;
    return true;
}

static const char *BaseName(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++) if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

// Lowercase ASCII words of the prompt joined by '-', cut at a word boundary
static void MakeSlug(const char *prompt, char *out, int outSize)
{
    char s[SLUG_MAX * 2 + 2];
    int n = 0;
    bool sep = false;
    for (const unsigned char *p = (const unsigned char *)prompt; *p && n < (int)sizeof(s) - 2; p++) {
        if (*p < 128 && isalnum(*p)) {
            if (sep && n > 0) s[n++] = '-';
            s[n++] = (char)tolower(*p);
            sep = false;
        } else sep = true;     // punctuation, spaces and non-ASCII bytes separate words
    }
    s[n] = 0;
    if (n > SLUG_MAX) {
        int cut = SLUG_MAX;
        while (cut > 0 && s[cut] != '-') cut--;
        s[cut > 0 ? cut : SLUG_MAX] = 0;
    }
    snprintf(out, outSize, "%s", s[0] ? s : "request");
}

// A path as one shell word: as is when it only has safe characters, else in single
// quotes (' becomes '\''), so the copy-paste commands in request.md survive spaces
static void ShellQuote(const char *in, char *out, int outSize)
{
    bool safe = in[0] != 0;
    for (const char *p = in; *p && safe; p++) safe = isalnum((unsigned char)*p) || strchr("/._-+:,@%=", *p);
    if (safe) { snprintf(out, outSize, "%s", in); return; }
    int n = 0;
    if (n < outSize - 1) out[n++] = '\'';
    for (const char *p = in; *p && n < outSize - 5; p++) {
        if (*p == '\'') { memcpy(out + n, "'\\''", 4); n += 4; }
        else out[n++] = *p;
    }
    if (n < outSize - 1) out[n++] = '\'';
    out[n] = 0;
}

static float Deg(float rad) { return rad * RAD2DEG; }

static float DistToBox(Vector3 p, BoundingBox b)
{
    float dx = fmaxf(fmaxf(b.min.x - p.x, 0.0f), p.x - b.max.x);
    float dy = fmaxf(fmaxf(b.min.y - p.y, 0.0f), p.y - b.max.y);
    float dz = fmaxf(fmaxf(b.min.z - p.z, 0.0f), p.z - b.max.z);
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

static const char *GroupName(int g)
{
    return (g >= 0 && g < scene->groupCount) ? scene->groups[g] : "(no group)";
}

// Object references ({kind, index}, runtime/monolith_scene.h). The bundle's per-object
// lookups go through these and the runtime's MS_ObjectRef / MS_ObjectBounds, so models
// work here once the runtime has them (MS_ObjectRef covers MS_OBJ_MODEL).
static bool ObjValid(MS_ObjRef o) { return MS_ObjectRef(scene, o) != NULL; }
static const char *ObjKindName(MS_ObjRef o)
{
    return o.kind == MS_OBJ_BOX ? "box" : o.kind == MS_OBJ_MODEL ? "model" : o.kind == MS_OBJ_BARRIER ? "barrier"
         : o.kind == MS_OBJ_SHAPE ? "shape" : o.kind == MS_OBJ_FOG_BANK ? "fogbank" : o.kind == MS_OBJ_PROBE ? "probe" : "none";
}
// A shape's kind word ("cylinder"; docs/editor-tools.md 2.2), "" for any other object
static const char *ObjShapeKind(MS_ObjRef o)
{
    if (o.kind != MS_OBJ_SHAPE || o.index < 0 || o.index >= scene->shapeCount) return "";
    const char *k = MS_ShapeKindName(scene->shapes[o.index].kind);
    return k ? k : "";
}
static BoundingBox ObjBounds(MS_ObjRef o) { return MS_ObjectBounds(scene, o); }
// A turned box's, barrier's or shape's record (a line with `rot`; its bounds are then its world AABB), NULL otherwise
static const MS_TurnedBox *ObjTurn(MS_ObjRef o)
{
    if (o.kind == MS_OBJ_BARRIER) return scene->barriers[o.index].turned ? &scene->barriers[o.index].shape : NULL;
    if (o.kind == MS_OBJ_SHAPE) return scene->shapes[o.index].turned ? &scene->shapes[o.index].shape : NULL;
    return o.kind == MS_OBJ_BOX && scene->boxTurned && scene->boxTurned[o.index] >= 0 ? &scene->turnedBoxes[scene->boxTurned[o.index]]
                                                                                    : NULL;
}

// A map line across the map-text files (docs/map-format.md 2.10): file index in the high 32 bits,
// line in the low ones, so a line of a part never meets the same number in the main file, and
// keys sort by file (main file first), then line. Without imports a key is the line number.
static long long LineKey(int file, int line) { return ((long long)file << 32) | (unsigned)line; }
static int KeyFile(long long key) { return (int)(key >> 32); }
static int KeyLine(long long key) { return (int)(key & 0xffffffffLL); }
static long long ObjKey(MS_ObjRef o)
{
    const MS_Ref *r = MS_ObjectRef(scene, o);
    return LineKey(r->file, r->line);
}
// The package-relative path of the part holding the line, NULL for the main map file
static const char *KeyPart(long long key)
{
    const MS_MapFile *F = KeyFile(key) > 0 ? MS_MapFileAt(scene, KeyFile(key)) : NULL;
    return F ? F->path : NULL;
}
// A line as the bundle names it: "41" in the main map file (bundles of maps without imports stay
// as they were), "parts/lake.map:41" in a part
static void PutLine(FILE *f, long long key)
{
    if (KeyPart(key)) fprintf(f, "%s:%d", KeyPart(key), KeyLine(key));
    else fprintf(f, "%d", KeyLine(key));
}
// The text of the line (a pointer into the scene's copy of its file, *len bytes), NULL if none
static const char *KeyText(long long key, int *len)
{
    return KeyLine(key) > 0 ? MS_LineText(scene, KeyFile(key), KeyLine(key), len) : NULL;
}
static int ObjGroup(MS_ObjRef o) { return MS_ObjectRef(scene, o)->group; }
// The group of `group` statement g as one unit: every statement of a name, in any file, is one group
// (a group over the line limit goes on over several files), so tables per group count it once
static int GroupRecord(int g) { return scene->groupRecordOf ? scene->groupRecordOf[g] : g; }
// Material name (models: their override material; NULL = the model's own materials, or a barrier, fog bank or probe: none)
static const char *ObjMaterial(MS_ObjRef o)
{
    if (o.kind == MS_OBJ_BARRIER || o.kind == MS_OBJ_FOG_BANK || o.kind == MS_OBJ_PROBE) return NULL;
    int m = MS_ObjectRef(scene, o)->material;
    return m >= 0 && m < scene->materialCount ? scene->materials[m].name : NULL;
}
#define MAP_MATERIALS (scene->materialCount)
#define MAP_FORMAT_VERSION (scene->formatVersion)

// Index of an object among the objects of its kind on its map line (copy number of a repeat)
static int ObjNth(MS_ObjRef o) { return DesignerObjNth(o); }

// Where an object sits among the objects its map line made: nth (0-based) of total, and
// for a `repeat` line the copy's index per repeat (outer first) plus the object within the
// copy (stairs / waffle make several per copy). Splitting a repeat line needs exactly this.
typedef struct {
    int nth, total;
    int repeats;            // repeat prefixes found (0..3); idx[] valid when decomposed
    int counts[3], idx[3];
    int perCopy, inCopy;    // objects per copy, and this one's index within its copy
    bool decomposed;
} CopyInfo;

static const char *SkipSpace(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    return p;
}
static const char *SkipWord(const char *p, const char *end)
{
    while (p < end && *p != ' ' && *p != '\t') p++;
    return p;
}

static CopyInfo ObjCopy(MS_ObjRef o)
{
    CopyInfo c = { .nth = ObjNth(o), .perCopy = 1 };
    long long key = ObjKey(o);
    int count = o.kind == MS_OBJ_MODEL ? scene->modelCount : o.kind == MS_OBJ_BARRIER ? scene->barrierCount
              : o.kind == MS_OBJ_SHAPE ? scene->shapeCount : o.kind == MS_OBJ_FOG_BANK ? scene->fogBankCount
              : o.kind == MS_OBJ_PROBE ? scene->probeCount : scene->boxCount;
    c.total = c.nth + 1;
    for (int i = o.index + 1; i < count && ObjKey((MS_ObjRef){ o.kind, i }) == key; i++) c.total++;
    // The line's placement prefixes: repeat n dx dy dz (up to 3)
    int len = 0;
    const char *p = KeyText(key, &len);
    const char *end = p ? p + len : NULL;
    while (p && p < end) {
        p = SkipSpace(p, end);
        const char *w = p;
        p = SkipWord(p, end);
        int skip;
        if (p - w == 6 && strncmp(w, "repeat", 6) == 0) {
            if (c.repeats == 3) break;
            p = SkipSpace(p, end);
            c.counts[c.repeats++] = (int)strtol(p, NULL, 10);
            p = SkipWord(p, end);
            skip = 3;
        } else break;
        for (int k = 0; k < skip; k++) p = SkipWord(SkipSpace(p, end), end);
    }
    long long copies = c.repeats > 0 ? 1 : 0;
    for (int k = 0; k < c.repeats; k++) copies *= c.counts[k] > 0 ? c.counts[k] : 0;
    if (copies > 0 && c.total % copies == 0) {
        c.perCopy = (int)(c.total / copies);
        int copy = c.nth / c.perCopy;
        c.inCopy = c.nth % c.perCopy;
        for (int k = c.repeats - 1; k >= 0; k--) { c.idx[k] = copy % c.counts[k]; copy /= c.counts[k]; }
        c.decomposed = true;
    }
    return c;
}

// "11 of 32 (i = 1, j = 3)": nth of the line's objects, then the repeat indices (outer first)
static void MdCopy(FILE *f, MS_ObjRef o)
{
    CopyInfo c = ObjCopy(o);
    fprintf(f, "%d of %d", c.nth, c.total);
    if (!c.decomposed) return;
    fprintf(f, " (");
    for (int k = 0; k < c.repeats; k++) fprintf(f, "%s%c = %d", k ? ", " : "", "ijk"[k], c.idx[k]);
    if (c.perCopy > 1) fprintf(f, "; object %d of %d in that copy", c.inCopy, c.perCopy);
    fprintf(f, ")");
}

// "repeat 4 x 8" of the object's line, or "" (for the explanations next to MdCopy)
static void MdRepeats(FILE *f, MS_ObjRef o)
{
    CopyInfo c = ObjCopy(o);
    if (!c.decomposed) return;
    fprintf(f, "; the line is `repeat ");
    for (int k = 0; k < c.repeats; k++) fprintf(f, "%s%d", k ? " x " : "", c.counts[k]);
    fprintf(f, "`, i = the first (outer) repeat%s", c.repeats > 1 ? ", j = the next" : "");
}

static void JsonCopy(FILE *f, MS_ObjRef o)
{
    CopyInfo c = ObjCopy(o);
    fprintf(f, "\"nth\": %d, \"lineObjects\": %d, \"repeat\": ", c.nth, c.total);
    if (!c.decomposed) { fprintf(f, "null"); return; }
    fprintf(f, "{ \"counts\": [");
    for (int k = 0; k < c.repeats; k++) fprintf(f, "%s%d", k ? ", " : "", c.counts[k]);
    fprintf(f, "], \"copy\": [");
    for (int k = 0; k < c.repeats; k++) fprintf(f, "%s%d", k ? ", " : "", c.idx[k]);
    fprintf(f, "], \"objectsPerCopy\": %d, \"objectInCopy\": %d }", c.perCopy, c.inCopy);
}

static const char *const ORIGIN_NAMES[] = { "model", "bottom", "center" };
static const char *const COLLIDE_NAMES[] = { "aabb", "none", "box" };

// #endregion

// ======================================================================================
// #region Accounts (MONOLITH_CLAUDE_ENV, MONOLITH_CLAUDE_FALLBACK; docs/request-queue.md "Usage limit")
// ======================================================================================
// accounts[0] is main: the environment the editor inherited, plus MONOLITH_CLAUDE_ENV's assignments.
// accounts[1..] are the fallbacks of MONOLITH_CLAUDE_FALLBACK (';' between accounts, space-separated
// NAME=value words and an optional program=<path> per account; a leading ~/ is $HOME). A session on
// an account with assignments runs as `env NAME=value ... claude ...` (built before the fork). Only
// while a fallback exists: every session gets MONOLITH_ACCOUNT=<label>, the coordinator and the
// per-request terminals the StopFailure hook (LIMIT_HOOK_SETTINGS) that appends to the limit marker
// requests/.coordinator/limit, and AccountChoose picks the first account not limited. All of it is
// claude's: with another AI program there is only main, without assignments. Nothing is
// read from or written into any account's config dir: CLAUDE_CONFIG_DIR is only a value passed on.

static bool FindProgram(const char *name, char *out, int outSize);
static bool FindClaude(char *out, int outSize);

#define LIMIT_RETRY_DEFAULT 3600    // seconds an unknown reset time counts (MONOLITH_LIMIT_RETRY)

// One account: its assignments, its program, and what the limit marker says about it
typedef struct {
    char *label;                // "main", the last part of its CLAUDE_CONFIG_DIR, or "fallback-<n>" (heap)
    char **assign;              // "NAME=value" words, ~/ expanded (heap strings, heap array)
    int assignCount, assignCap;
    char *accountWord;          // "MONOLITH_ACCOUNT=<label>" (heap)
    char *program;              // program=<path> (heap), NULL: the claude FindClaude finds
    char *configDir;            // the CLAUDE_CONFIG_DIR it runs with, for the same-account check (heap)
    time_t limitAt;             // the newest marker line's time for it (0 = none)
    time_t sessionLimitAt;      // ... of a line a session wrote (not error=classifier): only these stop a coordinator
    time_t limitedUntil;        // its reset (or limitAt + MONOLITH_LIMIT_RETRY); 0 = not limited
} Account;

static Account *accounts;       // heap; [0] = main (AccountsInit)
static int accountCount, accountCap;
static bool accountsInit;
static char envProgram[4096];   // the env program (FindProgram("env"))
static MonoMsg accountWarn;     // a malformed variable, or main and a fallback being one account ("" = none)

// The StopFailure hook added with --settings while a fallback exists. Hook entries merge with the
// project's .claude/settings.json (its run-sh PreToolUse hook stays); the hook's stdin is data:
// request-queue takes only the error word and a reset time from it.
static const char LIMIT_HOOK_SETTINGS[] =
    "{\"hooks\":{\"StopFailure\":[{\"matcher\":\"rate_limit|billing_error\",\"hooks\":[{\"type\":\"command\","
    "\"command\":\"\\\"$CLAUDE_PROJECT_DIR\\\"/build/tools/request-queue limit --hook\"}]}]}}";

static void FreeAccount(Account *a)
{
    free(a->label);
    for (int i = 0; i < a->assignCount; i++) free(a->assign[i]);
    free(a->assign);
    free(a->accountWord);
    free(a->program);
    free(a->configDir);
    memset(a, 0, sizeof(*a));
}

static void AccountsFree(void)
{
    for (int i = 0; i < accountCount; i++) FreeAccount(&accounts[i]);
    free(accounts);
    accounts = NULL;
    accountCount = accountCap = 0;
    accountsInit = false;
    MsgFree(&accountWarn);
}

// A fallback is configured: the marker, the hook and the account choice are in use
static bool AccountsActive(void)
{
    return accountCount > 1;
}

// value with a leading "~/" (or a bare "~") as $HOME/...; heap string, NULL when out of memory
// or $HOME is unset for a value that needs it (MS_SetError says which)
static char *ExpandHome(const char *value)
{
    if (value[0] != '~' || (value[1] && value[1] != '/')) return MS_StrDup(value);
    const char *home = getenv("HOME");
    if (!home || !*home) { MS_SetError("'%s': HOME is not set", value); return NULL; }
    char *s = MonoStrf("%s%s", home, value + 1);
    if (!s) MS_SetError("out of memory");
    return s;
}

// NAME of NAME=value: [A-Z_][A-Z0-9_]*, and not MONOLITH_ACCOUNT (the editor sets that one)
static bool ValidName(const char *s, size_t len)
{
    if (!len || isdigit((unsigned char)s[0])) return false;
    for (size_t i = 0; i < len; i++) if (!(isupper((unsigned char)s[i]) || isdigit((unsigned char)s[i]) || s[i] == '_')) return false;
    return !(len == 16 && strncmp(s, "MONOLITH_ACCOUNT", 16) == 0);
}

// The words of one account (text[0..len)) into a. False: malformed or out of memory (MS_SetError)
static bool ParseAccount(const char *text, size_t len, Account *a)
{
    char *copy = malloc(len + 1);
    if (!copy) return MS_SetError("out of memory");
    memcpy(copy, text, len);
    copy[len] = 0;
    ArgList w;
    bool ok = SplitArgs(copy, &w);
    free(copy);
    if (!ok) return MS_SetError("out of memory");
    for (int i = 0; i < w.count && ok; i++) {
        const char *t = w.tok[i], *eq = strchr(t, '=');
        if (!eq || !eq[1]) { ok = MS_SetError("'%s' is not NAME=value", t); break; }
        if (eq - t == 7 && strncmp(t, "program", 7) == 0) {
            free(a->program);
            ok = (a->program = ExpandHome(eq + 1)) != NULL;
            continue;
        }
        if (!ValidName(t, (size_t)(eq - t))) { ok = MS_SetError("'%.*s' is not a variable name ([A-Z_][A-Z0-9_]*)", (int)(eq - t), t); break; }
        char *value = ExpandHome(eq + 1);
        char *word = value ? MonoStrf("%.*s=%s", (int)(eq - t), t, value) : NULL;
        char **slot = word ? MS_PUSH(a->assign, a->assignCount, a->assignCap) : NULL;
        if (!slot) {
            if (value) MS_SetError("out of memory");
            free(word);
            ok = false;
        } else *slot = word;
        free(value);
    }
    FreeArgs(&w);
    return ok;
}

// The value a's assignments give `name`, or NULL
static const char *AccountValue(const Account *a, const char *name)
{
    size_t n = strlen(name);
    for (int i = 0; i < a->assignCount; i++)
        if (strncmp(a->assign[i], name, n) == 0 && a->assign[i][n] == '=') return a->assign[i] + n + 1;
    return NULL;
}

// The config dir a session on a runs with: its own CLAUDE_CONFIG_DIR, else the inherited one, else
// ~/.claude; without a trailing '/'. Heap string (NULL: out of memory)
static char *ConfigDirOf(const Account *a)
{
    const char *v = AccountValue(a, "CLAUDE_CONFIG_DIR");
    if (!v) v = getenv("CLAUDE_CONFIG_DIR");
    char *dir = v && *v ? MS_StrDup(v) : MonoStrf("%s/.claude", getenv("HOME") ? getenv("HOME") : "");
    size_t n = dir ? strlen(dir) : 0;
    while (n > 1 && dir[n - 1] == '/') dir[--n] = 0;
    return dir;
}

// a's label (index i): main, else the last part of its CLAUDE_CONFIG_DIR, else fallback-<i>; only
// [A-Za-z0-9._-], made unique against the labels before it
static bool LabelAccount(Account *a, int i)
{
    const char *dir = i ? AccountValue(a, "CLAUDE_CONFIG_DIR") : NULL;
    char *label = NULL;
    if (!i) label = MS_StrDup("main");
    else if (dir) {
        size_t n = strlen(dir);
        while (n > 1 && dir[n - 1] == '/') n--;
        size_t s = n;
        while (s > 0 && dir[s - 1] != '/') s--;
        label = n > s ? MonoStrf("%.*s", (int)(n - s), dir + s) : MonoStrf("fallback-%d", i);
    } else label = MonoStrf("fallback-%d", i);
    if (!label) return false;
    for (char *c = label; *c; c++) if (!isalnum((unsigned char)*c) && *c != '.' && *c != '_' && *c != '-') *c = '_';
    bool taken = false;
    for (int k = 0; k < i; k++) taken |= strcmp(accounts[k].label, label) == 0;
    if (taken) {
        char *u = MonoStrf("%s-%d", label, i);
        free(label);
        if (!(label = u)) return false;
    }
    a->label = label;
    a->accountWord = MonoStrf("MONOLITH_ACCOUNT=%s", label);
    a->configDir = ConfigDirOf(a);
    return a->accountWord && a->configDir;
}

// Is claude the AI program? MONOLITH_CLAUDE* and the accounts apply to it only
static bool AiIsClaude(void)
{
    const AiProgram *ai = AiCurrent();
    return ai && !ai->runner;
}

// Reads MONOLITH_CLAUDE_ENV and MONOLITH_CLAUDE_FALLBACK once (claude only). A malformed variable is ignored as a
// whole (accountWarn names it); out of memory leaves only main.
static void AccountsInit(void)
{
    if (accountsInit) return;
    accountsInit = true;
    Account *main = MS_PUSH(accounts, accountCount, accountCap);
    if (!main) return;
    memset(main, 0, sizeof(*main));
    const char *menv = AiIsClaude() ? getenv("MONOLITH_CLAUDE_ENV") : NULL;
    if (menv && *menv && !ParseAccount(menv, strlen(menv), main)) {
        MsgSetf(&accountWarn, "MONOLITH_CLAUDE_ENV ignored: %s", MS_LastError());
        FreeAccount(main);
    }
    if (!LabelAccount(main, 0)) { FreeAccount(main); accountCount = 0; return; }
    const char *fb = AiIsClaude() ? getenv("MONOLITH_CLAUDE_FALLBACK") : NULL;
    bool envFound = FindProgram("env", envProgram, sizeof(envProgram));
    if (!envFound) envProgram[0] = 0;
    if (!envFound && main->assignCount) {
        MsgSetStatic(&accountWarn, "MONOLITH_CLAUDE_ENV ignored: no env program in PATH");
        for (int k = 0; k < main->assignCount; k++) free(main->assign[k]);
        main->assignCount = 0;
    }
    if (!fb || !*fb) goto done;
    if (!envFound) {
        MsgSetStatic(&accountWarn, "MONOLITH_CLAUDE_FALLBACK ignored: no env program in PATH");
        goto done;
    }
    for (const char *p = fb; ; ) {
        const char *semi = strchr(p, ';');
        size_t len = semi ? (size_t)(semi - p) : strlen(p);
        size_t blank = strspn(p, " \t");
        if (blank < len) {          // (an empty part, e.g. after a trailing ';', is skipped)
            Account *a = MS_PUSH(accounts, accountCount, accountCap);
            if (!a) { MS_SetError("out of memory"); break; }
            memset(a, 0, sizeof(*a));
            if (!ParseAccount(p, len, a) || !LabelAccount(a, accountCount - 1)) {
                MsgSetf(&accountWarn, "MONOLITH_CLAUDE_FALLBACK ignored: %s", MS_LastError());
                while (accountCount > 1) FreeAccount(&accounts[--accountCount]);
                goto done;
            }
        }
        if (!semi) break;
        p = semi + 1;
    }
    for (int i = 1; i < accountCount; i++)
        if (strcmp(accounts[i].configDir, accounts[0].configDir) == 0 && !MsgText(&accountWarn)[0])
            MsgSetf(&accountWarn, "MONOLITH_CLAUDE_FALLBACK: %s uses the same config dir as main (%s): it is the same account",
                    accounts[i].label, accounts[0].configDir);
done:
    if (MsgText(&accountWarn)[0]) TraceLog(LOG_WARNING, "monolith: %s", MsgText(&accountWarn));
    if (accountCount > 1) {
        for (int i = 0; i < accountCount; i++)
            TraceLog(LOG_INFO, "monolith: account %d: %s (config dir %s%s%s)", i, accounts[i].label, accounts[i].configDir,
                     accounts[i].program ? ", program " : "", accounts[i].program ? accounts[i].program : "");
    }
}

// "YYYY-MM-DDTHH:MM:SS" (local time) into a time_t; 0 when it isn't one
static time_t ParseStamp(const char *s)
{
    struct tm tm = { 0 };
    int n = 0;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec, &n) != 6 || n != 19)
        return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    return t < 0 ? 0 : t;
}

static void FormatStamp(time_t t, char *out, int outSize)
{
    struct tm *tm = localtime(&t);
    if (!tm || !strftime(out, outSize, "%Y-%m-%dT%H:%M:%S", tm)) snprintf(out, outSize, "0000-00-00T00:00:00");
}

// A reset time for people: "15:45" today, else "Mon 15:45"
static const char *ResetText(time_t t)
{
    static char buf[32];
    time_t now = time(NULL);
    struct tm a = { 0 }, b = { 0 };
    localtime_r(&t, &a);
    localtime_r(&now, &b);
    bool today = a.tm_year == b.tm_year && a.tm_yday == b.tm_yday;
    if (!strftime(buf, sizeof(buf), today ? "%H:%M" : "%a %H:%M", &a)) snprintf(buf, sizeof(buf), "?");
    return buf;
}

// The reset time in Claude Code's limit text ("resets 3:45pm", "resets Mon 12:00am", "resets 3pm",
// "resets 15:45", "resets Dec 22, 10am"): the next such local time after `at`; 0 when the text has none. The same rules as
// ResetFromText in tools/request-queue.c (the hook's text): keep the two in step.
static time_t ParseReset(const char *text, time_t at)
{
    static const char *const DAYS[] = { "sun", "mon", "tue", "wed", "thu", "fri", "sat" };
    for (const char *p = text; p && *p; p++) {
        if (strncasecmp(p, "resets", 6) != 0) continue;
        const char *q = p + 6;
        while (*q == ' ' || *q == '\t') q++;
        if (strncasecmp(q, "at ", 3) == 0) q += 3;
        int wday = -1;
        for (int d = 0; d < 7; d++)
            if (wday < 0 && strncasecmp(q, DAYS[d], 3) == 0) {
                wday = d;
                q += 3;
                while (isalpha((unsigned char)*q)) q++;         // (Monday, Mon)
                while (*q == ' ' || *q == ',') q++;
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
        struct tm tm = { 0 };
        localtime_r(&at, &tm);
        tm.tm_hour = hour;
        tm.tm_min = minute;
        tm.tm_sec = 0;
        tm.tm_isdst = -1;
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
        for (int k = 0; k < 8; k++) {           // today, else the next day (that weekday) after `at`
            struct tm c = tm;
            c.tm_mday += k;
            c.tm_isdst = -1;
            time_t t = mktime(&c);
            if (t > at && (wday < 0 || c.tm_wday == wday)) return t;
        }
    }
    return 0;
}

// MONOLITH_LIMIT_RETRY: seconds an unknown reset time counts (default an hour)
static long LimitRetry(void)
{
    char *end = NULL;
    const char *v = getenv("MONOLITH_LIMIT_RETRY");
    long s = v && *v ? strtol(v, &end, 10) : 0;
    return v && *v && end && !*end && s > 0 ? s : LIMIT_RETRY_DEFAULT;
}

static int AccountByLabel(const char *label, size_t len)
{
    for (int i = 0; i < accountCount; i++) if (strlen(accounts[i].label) == len && strncmp(accounts[i].label, label, len) == 0) return i;
    return -1;
}

// The value after " key=" in a marker line (up to the next blank), or NULL; *len its length
static const char *MarkerField(const char *line, const char *key, size_t *len)
{
    size_t k = strlen(key);
    for (const char *p = strchr(line, ' '); p; p = strchr(p + 1, ' '))
        if (strncmp(p + 1, key, k) == 0 && p[1 + k] == '=') {
            p += 2 + k;
            *len = strcspn(p, " \n");
            return p;
        }
    return NULL;
}

// Reads requests/.coordinator/limit into every account's limitAt / limitedUntil: the last line for
// an account wins (lines are appended in time order). Lines for labels no account has are skipped.
static void AccountsRefresh(void)
{
    if (!AccountsActive()) return;
    for (int i = 0; i < accountCount; i++) accounts[i].limitAt = accounts[i].sessionLimitAt = accounts[i].limitedUntil = 0;
    char *path = MonoStrf("%slimit", coordDir);
    FILE *f = path ? fopen(path, "rb") : NULL;
    free(path);
    if (!f) return;
    char *text = NULL;
    size_t size = 0, cap = 0;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0; size += n) {
        if (size + n + 1 > cap) {
            size_t want = (size + n + 1) * 2;
            char *grown = realloc(text, want);
            if (!grown) break;
            text = grown;
            cap = want;
        }
        memcpy(text + size, buf, n);
    }
    if (fclose(f) != 0) TraceLog(LOG_WARNING, "monolith: %slimit: %s", coordDir, strerror(errno));
    if (!text) return;
    text[size < cap ? size : cap - 1] = 0;
    long retry = LimitRetry();
    for (char *line = text; *line; ) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        size_t alen = 0, rlen = 0;
        const char *acc = MarkerField(line, "account", &alen), *reset = MarkerField(line, "reset", &rlen);
        time_t at = ParseStamp(line);
        int i = acc ? AccountByLabel(acc, alen) : -1;
        if (i >= 0 && at) {
            time_t until = reset ? ParseStamp(reset) : 0;
            accounts[i].limitAt = at;
            accounts[i].limitedUntil = until ? until : at + retry;
            // A classifier limit (Fable / Opus) needn't be the coordinator's (Sonnet): it only steers
            // the next start (AccountChoose), it never stops a running coordinator
            size_t elen = 0;
            const char *err = MarkerField(line, "error", &elen);
            if (!(err && elen == 10 && strncmp(err, "classifier", 10) == 0)) accounts[i].sessionLimitAt = at;
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(text);
}

// The account for a new session (coordinator, per-request terminal, classifier run): the first in the
// order main, fallback 1, ... that isn't limited now; with every one limited, the one that resets
// first. 0 without a fallback.
static int AccountChoose(void)
{
    AccountsInit();
    if (!AccountsActive()) return 0;
    AccountsRefresh();
    time_t now = time(NULL);
    int soonest = 0;
    for (int i = 0; i < accountCount; i++) {
        if (accounts[i].limitedUntil <= now) return i;
        if (accounts[i].limitedUntil < accounts[soonest].limitedUntil) soonest = i;
    }
    return soonest;
}

// Appends a line to the limit marker for account i (the editor's own: error=classifier)
static void AccountMarkLimited(int i, time_t reset, const char *error)
{
    char stamp[32], resetText[32] = "unknown";
    FormatStamp(time(NULL), stamp, sizeof(stamp));
    if (reset) FormatStamp(reset, resetText, sizeof(resetText));
    char *line = MonoStrf("%s account=%s reset=%s error=%s\n", stamp, accounts[i].label, resetText, error);
    char *path = MonoStrf("%slimit", coordDir);
    MakeDirectory(coordDir);
    int fd = path ? open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644) : -1;
    bool ok = fd >= 0 && line && write(fd, line, strlen(line)) == (ssize_t)strlen(line);
    if (fd >= 0 && close(fd) != 0) ok = false;
    if (!ok) TraceLog(LOG_WARNING, "monolith: cannot append to %slimit", coordDir);
    else TraceLog(LOG_INFO, "monolith: usage limit on %s (resets %s), %s", accounts[i].label, resetText, error);
    free(line);
    free(path);
}

// How many words AccountWords adds for account i (at most)
static int AccountWordCount(int i)
{
    return accountCount ? 2 + accounts[i].assignCount : 0;
}

// The words before the program for account i: `env [MONOLITH_ACCOUNT=<label>] NAME=value ...`, or
// none (the inherited environment). Pointers into the account (valid until AccountsFree).
static int AccountWords(int i, char **out)
{
    if (!accountCount || (!AccountsActive() && !accounts[i].assignCount)) return 0;
    int n = 0;
    out[n++] = envProgram;
    if (AccountsActive()) out[n++] = accounts[i].accountWord;
    for (int k = 0; k < accounts[i].assignCount; k++) out[n++] = accounts[i].assign[k];
    return n;
}

// The claude program for account i: MONOLITH_CLAUDE (tests) first, then the account's program=, then
// FindClaude's search
static bool ClaudeFor(int i, char *out, int outSize)
{
    const char *env = getenv("MONOLITH_CLAUDE");
    if (env && *env) return FindProgram(env, out, outSize);
    if (accountCount && accounts[i].program) return FindProgram(accounts[i].program, out, outSize);
    return FindClaude(out, outSize);
}

// #endregion

// ======================================================================================
// #region Model choice
// ======================================================================================
//
// Each request runs on one of three tiers: fast, default, heavy. With claude their models are
// `haiku`, `sonnet` and `opus`, Claude Code's aliases, so they follow the latest model of each family;
// the other AI programs have no such names, so none is passed and the program's own configuration
// decides. MONOLITH_MODEL_FAST / _DEFAULT / _HEAVY name the tiers' models, in the program's own names. docs/request-queue.md, "Models".
// Overrides, strongest first, skip the classifier: --model in MONOLITH_CLAUDE_ARGS (no second
// --model is added); MONOLITH_MODEL=<name> (one model for every request); a leading @fast /
// @default / @heavy (or @haiku / @sonnet / @opus) in the prompt picks the tier and is stripped
// from the prompt written to the bundle.
// Without an override a separate AI classifier decides: one run of the AI program per request (claude:
// `claude -p` on Fable, Opus as its fallback; the others: the fast tier's model; src/classifier.c), started by LauncherSubmit and polled from
// LauncherUpdate (region "Classifying"), never waited for. Its failure, its timeout,
// MONOLITH_CLASSIFIER=off, cancel and quit all give the default tier. There are no word-list
// rules, not even as a fallback: words alone misjudge requests ("make this simple chair" is a
// modelling job, "the far wall feels cramped" a design job).
// --classify "text" (main.c, LauncherClassify) runs the same path synchronously.

// One entry per ModelTier, in enum order (a tier added without its entries fails the assert)
static const char *const TIER_NAMES[] = { "fast", "default", "heavy" };
static const char *const TIER_ENV[] = { "MONOLITH_MODEL_FAST", "MONOLITH_MODEL_DEFAULT", "MONOLITH_MODEL_HEAVY" };
_Static_assert(sizeof(TIER_NAMES) / sizeof(TIER_NAMES[0]) == MODEL_TIER_HEAVY + 1 &&
               sizeof(((AiProgram *)0)->tierModels) / sizeof(char *) == MODEL_TIER_HEAVY + 1 &&
               sizeof(TIER_ENV) / sizeof(TIER_ENV[0]) == MODEL_TIER_HEAVY + 1,
               "every ModelTier needs its name, model and variable");

// A tier outside the enum is the caller's bug: the assert, NULL under NDEBUG
const char *ModelTierName(ModelTier tier)
{
    assert((int)tier >= 0 && tier <= MODEL_TIER_HEAVY);
    if ((int)tier < 0 || tier > MODEL_TIER_HEAVY) return NULL;
    return TIER_NAMES[tier];
}

static const char *EnvOr(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return v && *v ? v : fallback;
}

const char *ModelChoiceName(const ModelChoice *c)
{
    if (c->name[0]) return c->name;
    return c->program ? TextFormat("%s's own model", c->program->title) : "none";
}

// The model of a tier: MONOLITH_MODEL_<TIER>, else the program's default, else "" (its own model)
static const char *TierModel(const AiProgram *ai, ModelTier tier)
{
    const char *own = ai ? ai->tierModels[tier] : NULL;
    return EnvOr(TIER_ENV[tier], own ? own : "");
}

static void SetTier(ModelChoice *m, ModelTier tier)
{
    m->tier = tier;
    snprintf(m->name, sizeof(m->name), "%s", TierModel(m->program, tier));
}

// MONOLITH_AI names no AI program: what is wrong and what there is, as the launcher's error (MS_LastError)
static const char *UnknownProgram(void)
{
    MonoMsg names = { 0 };
    for (int i = 0; i < AI_PROGRAM_COUNT; i++) MsgAppendf(&names, "%s%s", i ? ", " : "", AI_PROGRAMS[i].name);
    MS_SetError("MONOLITH_AI='%s' is no AI program monolith knows (%s); nothing is started", EnvOr("MONOLITH_AI", ""), MsgText(&names));
    MsgFree(&names);
    return MS_LastError();
}

// 0: an override decided (classifier "override"); 1: the classifier must decide (*out holds the
// default tier until then, and everything the overrides found: addFlag, promptSkip, droppedModelArg).
// An unknown MONOLITH_AI is final too: no model, classifier "failed"
unsigned char LauncherChooseModel(const ModelQuery *q, ModelChoice *out)
{
    memset(out, 0, sizeof(*out));
    out->source = "classifier";
    out->addFlag = true;
    out->seconds = -1.0;
    out->program = AiCurrent();
    const char *prompt = q->prompt ? q->prompt : "";
    if (!out->program) {
        out->tier = MODEL_TIER_DEFAULT;
        out->classifier = "failed";
        MsgSetf(&out->reason, "%s", UnknownProgram());
        return 0;
    }

    // Leading @ words: a tier and @after, each at most once, in either order. Only when some text follows
    // them: a prompt of prefixes alone stays as typed
    static const char *const TOKENS[] = { "fast", "default", "heavy", "haiku", "sonnet", "opus", "after" };
    const int afterToken = 6;
    int tier = -1, tierToken = -1;
    bool after = false;
    const char *p = prompt;
    while (isspace((unsigned char)*p)) p++;
    while (*p == '@') {
        int token = -1;
        size_t n = 0;
        for (int t = 0; t <= afterToken && token < 0; t++) {
            size_t len = strlen(TOKENS[t]), i = 0;
            while (i < len && tolower((unsigned char)p[1 + i]) == TOKENS[t][i]) i++;
            if (i == len && (p[1 + len] == 0 || isspace((unsigned char)p[1 + len]))) { token = t; n = len; }
        }
        if (token < 0 || (token == afterToken ? after : tierToken >= 0)) break;
        if (token == afterToken) after = true;
        else tierToken = token;
        p += 1 + n;
        while (isspace((unsigned char)*p)) p++;
    }
    if (*p && (after || tierToken >= 0)) {
        out->promptSkip = (int)(p - prompt);
        out->afterOlder = after;
        if (tierToken >= 0) {
            tier = tierToken % 3;
            MsgSetf(&out->reason, "@%s in the prompt", TOKENS[tierToken]);
        }
    }
    SetTier(out, tier >= 0 ? (ModelTier)tier : MODEL_TIER_DEFAULT);
    if (tier >= 0) {
        out->override = true;
        out->source = "prompt";
    }
    const char *fixed = EnvOr("MONOLITH_MODEL", NULL);
    if (fixed) {
        snprintf(out->name, sizeof(out->name), "%s", fixed);
        if (tier >= 0) MsgSetf(&out->reason, "MONOLITH_MODEL fixes the model (%s tier: %s)", TIER_NAMES[tier], MsgText(&out->reason));
        else MsgSetStatic(&out->reason, "MONOLITH_MODEL fixes the model");
        out->source = "MONOLITH_MODEL";
    }
    // A --model (or --model=x) in MONOLITH_CLAUDE_ARGS wins (claude only); no second --model then
    ArgList args = { 0 };
    if (AiIsClaude()) ClaudeArgs(&args, &out->droppedModelArg, true);
    for (int i = 0; i < args.count; i++) {
        const char *m = NULL;
        if (strcmp(args.tok[i], "--model") == 0 && i + 1 < args.count) m = args.tok[i + 1];
        else if (strncmp(args.tok[i], "--model=", 8) == 0) m = args.tok[i] + 8;
        if (!m) continue;
        snprintf(out->name, sizeof(out->name), "%s", m);
        if (tier >= 0) MsgSetf(&out->reason, "--model in MONOLITH_CLAUDE_ARGS (%s tier: %s)", TIER_NAMES[tier], MsgText(&out->reason));
        else MsgSetStatic(&out->reason, "--model in MONOLITH_CLAUDE_ARGS");
        out->source = "MONOLITH_CLAUDE_ARGS";
        out->addFlag = false;
        break;
    }
    FreeArgs(&args);
    if (tier >= 0 || fixed || !out->addFlag) {
        out->classifier = "override";
        return 0;
    }
    return 1;
}

void ModelChoiceFree(ModelChoice *c)
{
    MsgFree(&c->reason);
}

// No classifier: the default tier with `why` as the reason (classifier "off" or "failed")
static void ModelWithout(ModelChoice *m, const char *classifier, const char *why)
{
    SetTier(m, MODEL_TIER_DEFAULT);
    m->classifier = classifier;
    MsgSetf(&m->reason, "%s", why);
    TraceLog(strcmp(classifier, "off") == 0 ? LOG_INFO : LOG_WARNING, "monolith: model %s (default tier: %s)", ModelChoiceName(m), why);
}

// A finished classifier run into the choice: its tier (default when it failed) and reason
static void ModelFromClassifier(ModelChoice *m, const Classifier *c)
{
    SetTier(m, c->ok ? (ModelTier)c->tier : MODEL_TIER_DEFAULT);
    m->classifier = c->ok ? "ai" : "failed";
    snprintf(m->classifierModel, sizeof(m->classifierModel), "%s", c->model ? c->model : "");
    m->seconds = c->seconds;
    MsgSetf(&m->reason, "%s", MsgText(&c->reason));
}

static bool FindProgram(const char *name, char *out, int outSize);
static bool FindClaude(char *out, int outSize);
static bool AgentShell(void);

// Which classifier program runs, if any. 0: run `out`; 1: off (*why: a literal); 2: not found
// (*why: a literal; logged with the name)
static unsigned char ClassifierProgram(const AiProgram *ai, int account, char *out, int outSize, const char **why)
{
    const char *env = getenv("MONOLITH_CLASSIFIER");
    if (env && strcmp(env, "off") == 0) { *why = "classifier off (MONOLITH_CLASSIFIER=off)"; return 1; }
    if (env && *env) {
        if (FindProgram(env, out, outSize)) return 0;
        TraceLog(LOG_WARNING, "monolith: MONOLITH_CLASSIFIER '%s' not found", env);
        *why = "AI classifier failed (MONOLITH_CLASSIFIER not found)";
        return 2;
    }
    // An AI agent's shell never starts a real AI run by accident (tests name the stub)
    if (AgentShell()) { *why = "classifier off (an AI agent's shell: set MONOLITH_CLASSIFIER)"; return 1; }
    if (ai->runner) {
        char *path = AiFind(ai);
        const bool found = path != NULL;        // (a freed pointer's value may not be read)
        if (found) snprintf(out, outSize, "%s", path);
        free(path);
        if (found) return 0;
        *why = "AI classifier failed (the AI program was not found or doesn't run: see MONOLITH_AI_PROGRAM)";
        return 2;
    }
    if (ClaudeFor(account, out, outSize)) return 0;
    *why = "AI classifier failed (claude not found in PATH or ~/.local/bin)";
    return 2;
}

// The repo root without its trailing '/', as a heap string (NULL: out of memory)
static char *RootFolder(void)
{
    size_t n = strlen(rootDir);
    return MonoStrf("%.*s", (int)(n > 1 && rootDir[n - 1] == '/' ? n - 1 : n), rootDir);
}

// The classifier's command, with the heap memory `tool` points into
typedef struct {
    ClassifierTool tool;
    char **words;               // tool.pre: pointers into the account, literals and `folder`
    char *folder, *promptFile;
    char path[4096];
} ClassifierRun;

static void FreeClassifierRun(ClassifierRun *r)
{
    free(r->words);
    free(r->folder);
    free(r->promptFile);
}

// Fills r for account i and the bundle folder dir (free it with FreeClassifierRun, also after false).
// False: no program (*why) or out of memory (*why NULL).
// claude runs where the editor does, after the account's env words. The others read their setup from the
// folder they run in, so `env -C` sets it: OpenCode the repo root, where its agent `classify` is defined (and
// nothing of Claude Code's, which it would read otherwise); Codex the bundle folder (the repo's AGENTS.md is
// no use to a classifier, AiClassifyArgs)
static bool ClassifierCommand(ClassifierRun *r, const AiProgram *ai, int i, const char *dir, const char **why)
{
    memset(r, 0, sizeof(*r));
    *why = NULL;
    if (ClassifierProgram(ai, i, r->path, sizeof(r->path), why) != 0) return false;
    char *root = RootFolder();
    r->promptFile = root ? AiClassifierFile(ai, root) : NULL;
    r->words = malloc(sizeof(char *) * (AccountWordCount(i) + 5));
    if (!r->promptFile || !r->words) { free(root); return false; }
    int n = AccountWords(i, r->words);
    if (ai->runner) {
        bool inRepo = strcmp(ai->name, "opencode") == 0;
        r->folder = MS_StrDup(inRepo ? root : dir);
        if (!r->folder) { free(root); return false; }
        if (!envProgram[0]) { free(root); *why = "AI classifier failed (no env program in PATH)"; return false; }
        r->words[n++] = envProgram;
        r->words[n++] = "-C";
        r->words[n++] = r->folder;
        if (inRepo) r->words[n++] = "OPENCODE_DISABLE_CLAUDE_CODE=1";
        // (without a model's name OpenCode would pick a free hosted one by itself: the request's text must
        // not go to a provider nobody chose)
        const char *model = EnvOr("MONOLITH_CLASSIFIER_MODEL", TierModel(ai, MODEL_TIER_FAST));
        if (inRepo && !(model && *model)) r->words[n++] = "OPENCODE_DISABLE_FREE_MODELS=1";
    }
    free(root);
    r->tool = (ClassifierTool){ .ai = ai, .path = r->path, .pre = (const char *const *)r->words, .preCount = n,
                                .model = EnvOr("MONOLITH_CLASSIFIER_MODEL", TierModel(ai, MODEL_TIER_FAST)),
                                .promptFile = r->promptFile };
    return true;
}

// The account that ran the classifier into the choice (classifierAccount): its label while a fallback
// is configured, else ""
static void ModelAccount(ModelChoice *m, int account)
{
    snprintf(m->classifierAccount, sizeof(m->classifierAccount), "%s", AccountsActive() ? accounts[account].label : "");
}

// Starts the classifier for one request on AccountChoose's account (*account): 0 = running (poll c);
// 1 = decided at once (m is final: off, not found, or the start failed)
static unsigned char StartClassifier(Classifier *c, ModelChoice *m, const ModelQuery *q, const char *dir, int *account)
{
    ClassifierRun run;
    const char *why = NULL;
    *account = AccountChoose();
    if (!ClassifierCommand(&run, m->program, *account, dir, &why)) {
        if (!why) why = "AI classifier failed (out of memory)";
        ModelWithout(m, strncmp(why, "classifier off", 14) == 0 ? "off" : "failed", why);
        FreeClassifierRun(&run);
        return 1;
    }
    ClassifierQuery cq = {
        .prompt = (q->prompt ? q->prompt : "") + m->promptSkip, .package = q->package,
        .boxes = q->boxes, .models = q->models, .brief = q->brief,
        .selected = q->selected, .regions = q->regions, .volumes = q->volumes, .hit = q->hit,
        .sketches = q->sketches, .snips = q->snips,
    };
    unsigned char r = ClassifierStart(c, &cq, dir, &run.tool);
    FreeClassifierRun(&run);
    if (r != 0) {                               // 1: failed to start (c is done)
        ModelFromClassifier(m, c);
        ModelAccount(m, *account);
    }
    return r;
}

// A finished run that failed on its account's usage limit: the account is marked limited (the
// marker, error=classifier, the reset time from Claude Code's text) and the run starts again on the
// next account that isn't (*account). Every other failure stays a failure. 0: running again; 1: not
// (c is final; with every account limited its reason says so)
static unsigned char ClassifierFallback(Classifier *c, int *account)
{
    if (!c->done || !c->limited || !AccountsActive()) return 1;
    AccountMarkLimited(*account, ParseReset(c->limitText, time(NULL)), "classifier");
    int next = AccountChoose();
    if (next == *account || accounts[next].limitedUntil > time(NULL)) {
        MsgSetStatic(&c->reason, "AI classifier failed (the usage limit was reached on every account)");
        TraceLog(LOG_WARNING, "monolith: classifier: usage limit on every account, default tier");
        return 1;
    }
    // The limited run's answer stays next to the new one: classifier-<label>-limit.json
    char *from = MonoStrf("%sclassifier.json", c->dir);
    char *to = MonoStrf("%sclassifier-%s-limit.json", c->dir, accounts[*account].label);
    if (from && to && rename(from, to) != 0) TraceLog(LOG_WARNING, "monolith: classifier: rename %s: %s", from, strerror(errno));
    free(from);
    free(to);
    ClassifierRun run;
    const char *why = NULL;
    unsigned char r = 1;
    if (ClassifierCommand(&run, c->ai, next, c->dir, &why)) {
        TraceLog(LOG_INFO, "monolith: classifier: usage limit on %s, running it again on %s", accounts[*account].label, accounts[next].label);
        r = ClassifierRestart(c, &run.tool);
        *account = next;
    }
    FreeClassifierRun(&run);
    return r;
}

// #endregion

// ======================================================================================
// #region Bundle contents (computed once, written as Markdown and JSON)
// ======================================================================================

// Selected boxes grouped by source line (a `repeat` line can make dozens of boxes; its
// text is quoted once). Groups keep the order in which their first box was selected.
typedef struct {
    long long line;     // LineKey: file and line
    int first;          // index into sel[] of the first box of this line
    int count;
} SelLine;

typedef struct {
    int group;          // -1 = boxes without a group
    float dist;         // nearest object (box or model) of the group
    int nearCount;      // objects of the group within NEARBY_RADIUS
    long long firstLine, lastLine;  // LineKeys, over all objects of the group (lastLine 0: none)
} Nearby;

typedef struct {
    const DesignRequest *req;
    char id[128], slug[SLUG_MAX + 1], created[32];
    Vector3 fwd, right;
    float yawDeg, pitchDeg, aspect;
    bool hit;
    MS_ObjRef *sel;                     // valid selected objects (heap, like the tables below)
    int selCount;
    SelLine *selLines;
    int selLineCount, selLineCap;
    MS_ObjRef *selOrder;                // sel[] reordered so each line's objects are adjacent
    Nearby *nearby;                     // per group + one for objects without a group
    int nearbyCount;
    Vector3 nearbyCenter;
    char binary[1024], mapPath[1024];
    char package[1024];                 // folder of the map file
    char brief[1100];                   // <package>/MAP.md if it exists, else ""
    char binaryQ[2100], mapPathQ[2100];     // shell-quoted
    char shotCmd[6144];
    bool stale;                         // world changed between the snapshot and now
    const char *userPrompt;             // req->prompt without a leading @tier token
    bool fromChat;                      // submitted by the chat session (--submit-file): "from": "chat"
    bool afterOlder;                    // @after in the prompt: "afterOlder": true
} Bundle;

static int CompareNearby(const void *a, const void *b)
{
    float d = ((const Nearby *)a)->dist - ((const Nearby *)b)->dist;
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

static void FreeBundle(Bundle *B)
{
    free(B->sel);
    free(B->selLines);
    free(B->selOrder);
    free(B->nearby);
    free(B);
}

// Volumes marked as 3D snips (docs/editor-tools.md 5)
static int SnipCount(const DesignRequest *r)
{
    int n = 0;
    for (int i = 0; i < r->volumeCount; i++) n += r->volumes[i].snip;
    return n;
}

// False when out of memory
static bool BuildBundle(Bundle *B, const DesignRequest *req)
{
    B->req = req;
    B->stale = req->mapVersion != scene->version;
    B->yawDeg = Wrap(Deg(req->yaw), 0.0f, 360.0f);
    B->pitchDeg = Deg(req->pitch);
    B->fwd = (Vector3){ cosf(req->pitch) * sinf(req->yaw), sinf(req->pitch), cosf(req->pitch) * cosf(req->yaw) };
    B->right = (Vector3){ -cosf(req->yaw), 0.0f, sinf(req->yaw) };
    B->aspect = req->height > 0 ? (float)req->width / req->height : 0.0f;

    B->hit = ObjValid(req->hit.obj);

    // Selection: drop invalid references, then group by line
    int n = req->selectedCount > 0 ? req->selectedCount : 1;
    B->sel = malloc(sizeof(MS_ObjRef) * n);
    B->selOrder = malloc(sizeof(MS_ObjRef) * n);
    B->nearby = malloc(sizeof(Nearby) * (scene->groupCount + 1));
    if (!B->sel || !B->selOrder || !B->nearby) return false;
    for (int i = 0; i < req->selectedCount; i++)
        if (ObjValid(req->selected[i])) B->sel[B->selCount++] = req->selected[i];
    for (int i = 0; i < B->selCount; i++) {
        long long line = ObjKey(B->sel[i]);
        int k = 0;
        while (k < B->selLineCount && B->selLines[k].line != line) k++;
        if (k == B->selLineCount) {
            SelLine *sl = MS_PUSH(B->selLines, B->selLineCount, B->selLineCap);
            if (!sl) return false;
            *sl = (SelLine){ line, 0, 0 };
        }
        B->selLines[k].count++;
    }
    int at = 0;
    for (int k = 0; k < B->selLineCount; k++) {
        B->selLines[k].first = at;
        for (int i = 0; i < B->selCount; i++)
            if (ObjKey(B->sel[i]) == B->selLines[k].line) B->selOrder[at++] = B->sel[i];
    }

    // Nearby groups around the hit point (or the eye if the crosshair points at the sky)
    B->nearbyCenter = B->hit ? req->hit.point : req->eye;
    // (one row per group name, however many statements and files it has; the last row: no group)
    for (int g = 0; g <= scene->groupCount; g++)
        B->nearby[g] = (Nearby){ -1, 1e30f, 0, LLONG_MAX, 0 };
    // (boxes, models and shapes: a model or shape counts by its bounds)
    for (int i = 0; i < scene->boxCount + scene->modelCount + scene->shapeCount; i++) {
        MS_ObjRef o = i < scene->boxCount ? (MS_ObjRef){ MS_OBJ_BOX, i }
                    : i < scene->boxCount + scene->modelCount ? (MS_ObjRef){ MS_OBJ_MODEL, i - scene->boxCount }
                    : (MS_ObjRef){ MS_OBJ_SHAPE, i - scene->boxCount - scene->modelCount };
        int g = ObjGroup(o);
        bool grouped = g >= 0 && g < scene->groupCount;
        Nearby *n = &B->nearby[grouped ? GroupRecord(g) : scene->groupCount];
        if (grouped) n->group = g;
        float d = DistToBox(B->nearbyCenter, ObjBounds(o));
        if (d < n->dist) n->dist = d;
        if (d <= NEARBY_RADIUS) n->nearCount++;
        long long line = ObjKey(o);
        if (KeyLine(line) > 0 && line < n->firstLine) n->firstLine = line;
        if (KeyLine(line) > 0 && line > n->lastLine) n->lastLine = line;
    }
    for (int g = 0; g <= scene->groupCount; g++)
        if (B->nearby[g].nearCount > 0) B->nearby[B->nearbyCount++] = B->nearby[g];
    qsort(B->nearby, B->nearbyCount, sizeof(Nearby), CompareNearby);

    BinaryPath(B->binary, sizeof(B->binary));
    AbsPath(scene->path, B->mapPath, sizeof(B->mapPath));
    snprintf(B->package, sizeof(B->package), "%s", GetDirectoryPath(B->mapPath));
    B->brief[0] = 0;                    // the runtime found <package>/MAP.md, or ""
    if (scene->brief[0]) AbsPath(scene->brief, B->brief, sizeof(B->brief));
    ShellQuote(B->binary, B->binaryQ, sizeof(B->binaryQ));
    ShellQuote(B->mapPath, B->mapPathQ, sizeof(B->mapPathQ));
    snprintf(B->shotCmd, sizeof(B->shotCmd), "%s --shot requests/%s/before.png --shot-size %d %d --eye %.6f %.6f %.6f --look %.6f %.6f --map %s",
             B->binaryQ, B->id, req->width, req->height, req->eye.x, req->eye.y, req->eye.z, B->yawDeg, B->pitchDeg, B->mapPathQ);
    // (the variation on screen: the shot shows the map in it, docs/variations.md 8.4)
    size_t used = strlen(B->shotCmd);
    if (MS_GetVariation(scene) > 0 && used < sizeof(B->shotCmd))
        snprintf(B->shotCmd + used, sizeof(B->shotCmd) - used, " --variation %d", MS_GetVariation(scene));
    return true;
}

// #endregion

// ======================================================================================
// #region request.md
// ======================================================================================

// Fenced code block that the text can't break out of: the fence is longer than the
// longest run of backticks in the text
static void MdFence(FILE *f, const char *text, const char *info)
{
    int longest = 0, run = 0;
    for (const char *p = text; *p; p++) {
        run = (*p == '`') ? run + 1 : 0;
        if (run > longest) longest = run;
    }
    int fence = longest >= 3 ? longest + 1 : 3;
    for (int i = 0; i < fence; i++) fputc('`', f);
    fprintf(f, "%s\n%s", info, text);
    if (!text[0] || text[strlen(text) - 1] != '\n') fputc('\n', f);
    for (int i = 0; i < fence; i++) fputc('`', f);
    fputs("\n\n", f);
}

static void MdVec(FILE *f, Vector3 v) { fprintf(f, "(%.3f, %.3f, %.3f)", v.x, v.y, v.z); }

// A written pivot as the map writes it (`pivot edge -x -z`, `pivot 5.5 0 -4`; docs/movable-objects.md 1)
static void MdPivot(FILE *f, const MS_Pivot *p)
{
    if (p->form == MS_PIVOT_POINT) { fprintf(f, "`pivot %g %g %g`", p->point.x, p->point.y, p->point.z); return; }
    fprintf(f, "`pivot %s", MsgNameOr(MS_PivotFormName((MS_PivotForm)p->form)));
    for (int a = 0; a < 3; a++)
        if (p->sign[a]) fprintf(f, " %c%c", p->sign[a] < 0 ? '-' : '+', 'x' + a);
    fprintf(f, "`");
}

// After a group's name: " (id 40, pivot 5.5 0 -4)" when its group (statement g's record) has an id or a
// written pivot, nothing otherwise (docs/movable-objects.md 1.3)
static void MdGroupKeys(FILE *f, int g)
{
    int rec = g >= 0 && g < scene->groupCount && scene->groupRecordOf ? scene->groupRecordOf[g] : -1;
    if (rec < 0 || (!scene->groupRecords[rec].id && !scene->groupRecords[rec].pivot.written)) return;
    const MS_Group *G = &scene->groupRecords[rec];
    fprintf(f, " (");
    if (G->id) fprintf(f, "id %d%s", G->id, G->pivot.written ? ", " : "");
    if (G->pivot.written) MdPivot(f, &G->pivot);
    fprintf(f, ")");
}

// Map line `line` (a LineKey) as a heap string (free it), NULL if there is none
static char *LineDup(long long line)
{
    int len;
    const char *text = KeyText(line, &len);
    return text ? MS_StrNDup(text, len) : NULL;
}

static void MdLine(FILE *f, long long line)
{
    char *text = LineDup(line);
    if (text) {
        fprintf(f, "Map line ");
        PutLine(f, line);
        fprintf(f, ":\n\n");
        MdFence(f, text, "");
    } else fprintf(f, "Not from a map line.\n\n");
    free(text);
}

// A model instance's file and transform, as list items
static void MdModel(FILE *f, int index, const char *bullet)
{
    const MS_ModelInstance *m = &scene->models[index];
    fprintf(f, "%smodel file: `%s` (package-relative)\n", bullet, scene->modelFiles[m->file].path);
    fprintf(f, "%sposition as written: ", bullet); MdVec(f, m->position);
    fprintf(f, ", origin `%s` (the file's origin is at ", ORIGIN_NAMES[m->origin % 3]); MdVec(f, m->translation);
    fprintf(f, ")\n%srotation yaw/pitch/roll (deg): ", bullet); MdVec(f, m->rotationDeg);
    fprintf(f, ", scale: "); MdVec(f, m->scale);
    fprintf(f, "\n%scollide `%s`, shadow %s", bullet, COLLIDE_NAMES[m->collide % 3], m->castShadow ? "on" : "off");
    for (int k = 0; k < m->slotCount; k++) {
        const MS_SlotMaterial *s = &scene->modelSlots[m->slotFirst + k];
        fprintf(f, "%s material.%d \"%s\"", k ? "," : ";", s->slot, scene->materials[s->material].name);
    }
    fprintf(f, "\n");
}

// A shape's line of the crosshair hit: its kind, centre, size along its own axes and rotation as written
static void MdShape(FILE *f, int index, const char *bullet)
{
    const MS_Shape *s = &scene->shapes[index];
    fprintf(f, "%sshape `%s`: centre ", bullet, ObjShapeKind((MS_ObjRef){ MS_OBJ_SHAPE, index }));
    MdVec(f, s->shape.center);
    fprintf(f, ", size "); MdVec(f, s->shape.size);
    fprintf(f, " (along its own axes), rotation "); MdVec(f, s->shape.rotationDeg);
    fprintf(f, "; line `shape %s cx y0 cz sx sy sz [rot yaw pitch roll]` (y0 = the box's bottom)\n",
            ObjShapeKind((MS_ObjRef){ MS_OBJ_SHAPE, index }));
}

static void MdRegionObject(FILE *f, MS_ObjRef o)
{
    fprintf(f, "%s #%d, group \"%s\", line ", ObjKindName(o), o.index, GroupName(ObjGroup(o)));
    PutLine(f, ObjKey(o));
    if (o.kind == MS_OBJ_MODEL) fprintf(f, ", file `%s`", scene->modelFiles[scene->models[o.index].file].path);
    if (o.kind == MS_OBJ_SHAPE) fprintf(f, ", shape `%s`", ObjShapeKind(o));
    fprintf(f, ", material \"%s\"", DesignerMaterialLabel(o));
}

#define MD_REGION_ROWS 40   // objects / map lines per region in request.md (request.json lists them all)
#define MD_EDGE_ROWS 20     // edge objects per region in request.md

// A region's objects summed per map line: one `repeat` line can be dozens of small objects
// (stair steps, roof beams) whose shares only make sense together
typedef struct { long long line; MS_ObjRef first; int objects; float share; } LineShare;   // line: a LineKey

static int CompareLineShare(const void *pa, const void *pb)
{
    const LineShare *a = pa, *b = pb;
    if (a->share != b->share) return a->share > b->share ? -1 : 1;
    return (a->line > b->line) - (a->line < b->line);
}

// Heap array (free it) of the map lines of objects[] (a region's, a sketch's), largest share first; NULL
// with *count 0 when there are no objects or memory ran out
static LineShare *ObjectLines(const DesignRegionObject *objects, int objectCount, int *count)
{
    *count = 0;
    LineShare *ls = objectCount > 0 ? malloc(sizeof(LineShare) * objectCount) : NULL;
    if (!ls) return NULL;
    int n = 0;
    for (int k = 0; k < objectCount; k++) {
        MS_ObjRef o = objects[k].obj;
        if (!ObjValid(o)) continue;
        long long line = ObjKey(o);
        int j = 0;
        while (j < n && ls[j].line != line) j++;
        if (j == n) ls[n++] = (LineShare){ line, o, 0, 0.0f };
        ls[j].objects++;
        ls[j].share += objects[k].share;
    }
    if (n > 1) qsort(ls, n, sizeof(ls[0]), CompareLineShare);
    *count = n;
    return ls;
}

// The same for a region's objects
static LineShare *RegionLines(const DesignRegionInfo *g, int *count) { return ObjectLines(g->objects, g->objectCount, count); }

// Appends "<line>: <text>\n" of map line `line` (a LineKey; "parts/lake.map:41: ..." in a part) to the
// heap text *block (*n bytes, *cap allocated) and counts it in *quoted; a line without text is left
// out. False when out of memory.
static bool QuoteLine(char **block, int *n, int *cap, long long line, int *quoted)
{
    int len;
    const char *text = KeyText(line, &len);
    if (!text) return true;
    const char *part = KeyPart(line);
    char *num = part ? MonoStrf("%s:%d: ", part, KeyLine(line)) : MonoStrf("%d: ", KeyLine(line));
    int nl = num ? (int)strlen(num) : 0;
    if (!num || !MS_RESERVE(*block, *cap, *n + nl + len + 2)) { free(num); return false; }
    (*quoted)++;
    memcpy(*block + *n, num, nl);
    memcpy(*block + *n + nl, text, len);
    *n += nl + len;
    (*block)[(*n)++] = '\n';
    (*block)[*n] = 0;
    free(num);
    return true;
}

static void MdSides(FILE *f, unsigned int sides)
{
    static const char *const NAMES[] = { "left", "right", "top", "bottom" };
    int n = 0;
    for (int k = 0; k < 4; k++)
        if (sides & (1u << k)) fprintf(f, "%s%s", n++ ? ", " : "", NAMES[k]);
}

// A region's analysis (table, edge objects, objects by map line and one by one, the quoted lines); also the
// inside of a closed sketch
static void MdRegionBody(FILE *f, const DesignRequest *r, const DesignRegionInfo *g)
{
    fprintf(f, "| | |\n|---|---|\n");
    fprintf(f, "| rect | x %.0f, y %.0f, %.0f x %.0f px (normalised %.4f, %.4f, %.4f, %.4f) |\n",
            g->rect.x, g->rect.y, g->rect.width, g->rect.height, g->rect.x / r->width, g->rect.y / r->height,
            g->rect.width / r->width, g->rect.height / r->height);
    fprintf(f, "| centre | ");
    if (ObjValid(g->centerObj)) {
        MdRegionObject(f, g->centerObj);
        fprintf(f, "; point "); MdVec(f, g->centerPoint);
        fprintf(f, ", normal "); MdVec(f, g->centerNormal);
        fprintf(f, ", %.2f m |\n", g->centerDist);
    } else fprintf(f, "sky (no object under the centre) |\n");
    if (g->hasDepth) fprintf(f, "| depth | %.2f - %.2f m |\n", g->depthMin, g->depthMax);
    else fprintf(f, "| depth | - (only sky) |\n");
    fprintf(f, "| sky | %.1f%% |\n", 100.0f * g->sky);
    if (g->samples != g->gridW * g->gridH) fprintf(f, "| rays | %d of a %d x %d grid |\n\n", g->samples, g->gridW, g->gridH);
    else fprintf(f, "| rays | %d x %d |\n\n", g->gridW, g->gridH);

    // Edge objects first: they matter most when the region is all sky or far away
    if (g->edgeSamples > 0) {
        fprintf(f, "Edge objects (%d rays %.0f px outside the border, sky %.1f%%), nearest first:\n\n",
                g->edgeSamples, g->edgeOffset, 100.0f * g->edgeSky);
        if (g->edgeCount == 0) fprintf(f, "None: only sky just outside the region.\n\n");
        else {
            fprintf(f, "| distance | object | group | line | sides | rays | nearest point |\n|---|---|---|---|---|---|---|\n");
            int rows = g->edgeCount < MD_EDGE_ROWS ? g->edgeCount : MD_EDGE_ROWS;
            for (int k = 0; k < rows; k++) {
                const DesignRegionEdge *e = &g->edges[k];
                if (!ObjValid(e->obj)) continue;
                fprintf(f, "| %.2f m | %s #%d", e->dist, ObjKindName(e->obj), e->obj.index);
                if (e->obj.kind == MS_OBJ_MODEL) fprintf(f, " `%s`", scene->modelFiles[scene->models[e->obj.index].file].path);
                else if (e->obj.kind == MS_OBJ_SHAPE) fprintf(f, " `%s`", ObjShapeKind(e->obj));
                fprintf(f, " | %s | ", GroupName(ObjGroup(e->obj)));
                PutLine(f, ObjKey(e->obj));
                fprintf(f, " | ");
                MdSides(f, e->sides);
                fprintf(f, " | %d | ", e->samples);
                MdVec(f, e->point);
                fprintf(f, " |\n");
            }
            if (g->edgeCount > rows) fprintf(f, "| | %d more (see `request.json`) | | | | | |\n", g->edgeCount - rows);
            fprintf(f, "\n");
        }
    } else fprintf(f, "Edge objects: none (the region fills the frame to its borders).\n\n");

    if (g->objectCount == 0) { fprintf(f, "No objects in this region.\n\n"); return; }
    int lineCount = 0;
    LineShare *ls = RegionLines(g, &lineCount);
    if (ls && lineCount > 0) {
        fprintf(f, "By map line:\n\n| share | line | group | objects |\n|---|---|---|---|\n");
        int rows = lineCount < MD_REGION_ROWS ? lineCount : MD_REGION_ROWS;
        for (int k = 0; k < rows; k++) {
            fprintf(f, "| %.1f%% | ", 100.0f * ls[k].share);
            PutLine(f, ls[k].line);
            fprintf(f, " | %s | %d %s%s", GroupName(ObjGroup(ls[k].first)), ls[k].objects, ObjKindName(ls[k].first), ls[k].objects == 1 ? "" : ls[k].first.kind == MS_OBJ_BOX ? "es" : "s");
            if (ls[k].first.kind == MS_OBJ_MODEL) fprintf(f, " (`%s`)", scene->modelFiles[scene->models[ls[k].first.index].file].path);
            else if (ls[k].first.kind == MS_OBJ_SHAPE) fprintf(f, " (`%s`)", ObjShapeKind(ls[k].first));
            fprintf(f, " |\n");
        }
        if (lineCount > rows) fprintf(f, "| | %d more lines (see `request.json`) | | |\n", lineCount - rows);
        fprintf(f, "\n");
    }
    fprintf(f, "Objects:\n\n| share | object | group | line | min | max |\n|---|---|---|---|---|---|\n");
    int rows = g->objectCount < MD_REGION_ROWS ? g->objectCount : MD_REGION_ROWS;
    for (int k = 0; k < rows; k++) {
        MS_ObjRef o = g->objects[k].obj;
        if (!ObjValid(o)) continue;
        BoundingBox b = ObjBounds(o);
        fprintf(f, "| %.1f%% | %s #%d | %s | ", 100.0f * g->objects[k].share, ObjKindName(o), o.index,
                GroupName(ObjGroup(o)));
        PutLine(f, ObjKey(o));
        fprintf(f, " | ");
        MdVec(f, b.min); fprintf(f, " | "); MdVec(f, b.max); fprintf(f, " |\n");
    }
    int more = g->objectCount - rows;
    if (more > 0) {
        float share = 0.0f;
        for (int k = rows; k < g->objectCount; k++) share += g->objects[k].share;
        fprintf(f, "| %.1f%% | %d more object%s (see `request.json`) | | | | |\n", 100.0f * share, more, more == 1 ? "" : "s");
    }
    fprintf(f, "\n");

    // The map lines of the region, largest share first, each quoted once (a heap text:
    // lines have no length limit)
    int quoted = 0, n = 0, cap = 0;
    char *block = NULL;
    for (int k = 0; ls && k < lineCount && k < MD_REGION_ROWS; k++) {
        if (!QuoteLine(&block, &n, &cap, ls[k].line, &quoted)) break;
    }
    if (quoted > 0 && block) {
        fprintf(f, "Map lines of these objects:\n\n");
        MdFence(f, block, "");
    }
    free(block);
    free(ls);
}

static void WriteRegionsMd(FILE *f, const Bundle *B)
{
    const DesignRequest *r = B->req;
    fprintf(f, "## Screen regions (%d)\n\n", r->regionCount);
    if (r->regionCount == 0) {
        fprintf(f, "None: no region was dragged out.\n\n");
        return;
    }
    fprintf(f, "The developer dragged these rectangles over the frame (snip mode). Rects are pixels of "
               "`view.png` (x, y of the top-left corner, then width x height); `view-marked.png` outlines and "
               "numbers them. *Objects* are what the region shows, from a regular grid of rays through it: "
               "share = fraction of the rays that hit that object first, sky = fraction that hit nothing. "
               "Depth = distance from the eye over the rays that hit something. *By map line* adds the shares "
               "up per map line (one `repeat` line can be many small objects). *Edge objects* are what rays "
               "just outside the rect's border hit, nearest first: for a gap or an opening the region looks "
               "through, these bound the gap, while the region's own objects are what is seen through it. "
               "Computed at submit time.\n\n");
    for (int i = 0; i < r->regionCount; i++) {
        const DesignRegionInfo *g = &r->regions[i];
        fprintf(f, "### Region %d (`region-%d.png`)\n\n", i + 1, i + 1);
        MdRegionBody(f, r, g);
    }
}

#define MD_SKETCH_PATH_STEP 32  // request.md lists every 32nd world sample of a stroke (request.json all)

// A sketch end's hit in words (a table cell)
static void MdSketchHit(FILE *f, DesignerHit h)
{
    if (!ObjValid(h.obj)) { fprintf(f, "sky (nothing hit)"); return; }
    MdRegionObject(f, h.obj);
    fprintf(f, "; point "); MdVec(f, h.point);
    fprintf(f, ", normal "); MdVec(f, h.normal);
    fprintf(f, ", %.2f m", h.dist);
}

static void WriteSketchesMd(FILE *f, const Bundle *B)
{
    const DesignRequest *r = B->req;
    fprintf(f, "## Sketches (%d)\n\n", r->sketchCount);
    if (r->sketchCount == 0) {
        fprintf(f, "None: no stroke was drawn.\n\n");
        return;
    }
    fprintf(f, "The developer drew these strokes over the frame with the pen (snip mode): gestures over `view.png`, whose pixels "
               "the points are. `view-marked.png` draws them in their colours with the labels S1, S2, ...; `sketch.png` holds "
               "only the strokes on a transparent background. A line or an arrow along a surface (\"a fence along here\") "
               "follows its *world path*: the world points under evenly spaced samples along the stroke (`request.json` "
               "`samples`, null where a sample hits the sky). An arrow points from its start to its end (\"slopes down to "
               "there\", \"move it there\"). A closed stroke outlines an area: its inside is analysed like a screen region "
               "over the rays inside the outline. *Objects along it* are what the samples hit: share = fraction of the "
               "samples. Computed at submit time.\n\n");
    for (int i = 0; i < r->sketchCount; i++) {
        const DesignSketch *s = &r->sketches[i];
        const DesignSketchInfo *si = &r->sketchInfos[i];
        int n = s->pointCount;
        fprintf(f, "### S%d (%s %s)\n\n", i + 1, MsgNameOr(DesignerSketchColorName(s->color)),
                MsgNameOr(DesignerSketchKindName(s->kind)));
        fprintf(f, "| | |\n|---|---|\n");
        fprintf(f, "| points | %d, first (%.0f, %.0f), last (%.0f, %.0f) px; %s |\n", n, s->points[0].x, s->points[0].y,
                s->points[n - 1].x, s->points[n - 1].y, s->closed ? "closed" : "open");
        fprintf(f, "| start | "); MdSketchHit(f, si->start); fprintf(f, " |\n");
        fprintf(f, "| end | "); MdSketchHit(f, si->end); fprintf(f, " |\n");
        int hits = 0;
        for (int k = 0; k < si->sampleCount; k++) hits += si->worldHit[k];
        fprintf(f, "| samples | %d along the stroke, %d hit something |\n\n", si->sampleCount, hits);

        // The world path: the first and last hit samples and every MD_SKETCH_PATH_STEP-th one between
        if (hits > 0) {
            int first = 0, last = si->sampleCount - 1;
            while (!si->worldHit[first]) first++;
            while (!si->worldHit[last]) last--;
            fprintf(f, "World path (samples that hit; `request.json` has all %d):\n\n| sample | point |\n|---|---|\n", si->sampleCount);
            for (int k = first; k <= last; k++) {
                if (!si->worldHit[k] || (k != first && k != last && k % MD_SKETCH_PATH_STEP != 0)) continue;
                fprintf(f, "| %d | ", k);
                MdVec(f, si->worldPoints[k]);
                fprintf(f, " |\n");
            }
            fprintf(f, "\n");
        } else fprintf(f, "The whole stroke is over the sky: no world path.\n\n");

        if (si->objectCount > 0) {
            fprintf(f, "Objects along it:\n\n| share | object | group | line |\n|---|---|---|---|\n");
            int rows = si->objectCount < MD_REGION_ROWS ? si->objectCount : MD_REGION_ROWS;
            for (int k = 0; k < rows; k++) {
                MS_ObjRef o = si->objects[k].obj;
                if (!ObjValid(o)) continue;
                fprintf(f, "| %.1f%% | %s #%d", 100.0f * si->objects[k].share, ObjKindName(o), o.index);
                if (o.kind == MS_OBJ_MODEL) fprintf(f, " `%s`", scene->modelFiles[scene->models[o.index].file].path);
                else if (o.kind == MS_OBJ_SHAPE) fprintf(f, " `%s`", ObjShapeKind(o));
                fprintf(f, " | %s | ", GroupName(ObjGroup(o)));
                PutLine(f, ObjKey(o));
                fprintf(f, " |\n");
            }
            if (si->objectCount > rows) fprintf(f, "| | %d more (see `request.json`) | | |\n", si->objectCount - rows);
            fprintf(f, "\n");
            // Their map lines, largest share first, each quoted once
            int lineCount = 0, quoted = 0, len = 0, cap = 0;
            LineShare *ls = ObjectLines(si->objects, si->objectCount, &lineCount);
            char *block = NULL;
            for (int k = 0; ls && k < lineCount && k < MD_REGION_ROWS; k++)
                if (!QuoteLine(&block, &len, &cap, ls[k].line, &quoted)) break;
            if (quoted > 0 && block) {
                fprintf(f, "Map lines along it:\n\n");
                MdFence(f, block, "");
            }
            free(block);
            free(ls);
        }
        if (si->hasRegion) {
            fprintf(f, "Inside the closed stroke (analysed like a region over the %d rays inside it; rect = the stroke's bounds):\n\n",
                    si->region.samples);
            MdRegionBody(f, r, &si->region);
        }
    }
}

#define VOLUME_JSON_OBJECTS 10000   // objects per volume in request.json (sanity cap; the
                                    // lines[] and groups[] summaries always cover all of them)

// A volume's objects summed per map line or per group (heap, free it): largest summed
// shareOfVolume first
typedef struct { long long key; MS_ObjRef first; int objects, inside; float share; } VolumeTally;

static int CompareTallyKey(const void *pa, const void *pb)
{
    const VolumeTally *a = pa, *b = pb;
    return (a->key > b->key) - (a->key < b->key);
}

static int CompareTallyShare(const void *pa, const void *pb)
{
    const VolumeTally *a = pa, *b = pb;
    if (a->share != b->share) return a->share > b->share ? -1 : 1;
    return (a->key > b->key) - (a->key < b->key);
}

// byGroup false: per map line (key = its LineKey); true: per group (key = group index, -1 = none).
// Sorted by key, then merged, so thousands of objects stay cheap.
static VolumeTally *VolumeTallies(const DesignVolumeInfo *v, bool byGroup, int *count)
{
    *count = 0;
    VolumeTally *t = v->objectCount > 0 ? malloc(sizeof(VolumeTally) * v->objectCount) : NULL;
    if (!t) return NULL;
    int n = 0;
    for (int k = 0; k < v->objectCount; k++) {
        MS_ObjRef o = v->objects[k].obj;
        if (!ObjValid(o)) continue;
        t[n++] = (VolumeTally){ byGroup ? (ObjGroup(o) >= 0 ? GroupRecord(ObjGroup(o)) : -1) : ObjKey(o), o, 1, v->objects[k].fullyInside, v->objects[k].shareOfVolume };
    }
    // (first: any object of the key; one map line makes one kind of object)
    if (n > 1) qsort(t, n, sizeof(t[0]), CompareTallyKey);
    int m = 0;
    for (int k = 0; k < n; k++) {
        if (m > 0 && t[m - 1].key == t[k].key) {
            t[m - 1].objects++;
            t[m - 1].inside += t[k].inside;
            t[m - 1].share += t[k].share;
        } else t[m++] = t[k];
    }
    if (m > 1) qsort(t, m, sizeof(t[0]), CompareTallyShare);
    *count = m;
    return t;
}

static void WriteVolumesMd(FILE *f, const Bundle *B)
{
    const DesignRequest *r = B->req;
    fprintf(f, "## Volumes (%d)\n\n", r->volumeCount);
    if (r->volumeCount == 0) {
        fprintf(f, "None: no volume was marked.\n\n");
        return;
    }
    fprintf(f, "The developer marked these axis-aligned boxes in world space (map coordinates, metres, +Y up); "
               "`view-marked.png` draws them in green and labels them V1, V2, ... \"This volume\", \"in here\" or "
               "\"V2\" in the prompt mean such a box: the space itself, which may be hidden from the camera or "
               "empty. *Objects* are every box and model whose world bounds overlap the volume: *of volume* = the "
               "overlap / the volume, *of object* = the overlap / the object's bounds, *inside* = the object lies "
               "entirely in the volume. *Empty* = the share of the volume outside every object's bounds, over a "
               "grid of cells (models count by their bounds, overlapping objects twice). *Floor* = the first surface straight down from the "
               "volume's centre. Computed at submit time.\n\n");
    for (int i = 0; i < r->volumeCount; i++) {
        const DesignVolumeInfo *v = &r->volumes[i];
        Vector3 size = Vector3Subtract(v->box.max, v->box.min);
        fprintf(f, "### Volume V%d\n\n", i + 1);
        fprintf(f, "| | |\n|---|---|\n");
        fprintf(f, "| min | "); MdVec(f, v->box.min); fprintf(f, " |\n");
        fprintf(f, "| max | "); MdVec(f, v->box.max); fprintf(f, " |\n");
        fprintf(f, "| centre | "); MdVec(f, Vector3Scale(Vector3Add(v->box.min, v->box.max), 0.5f)); fprintf(f, " |\n");
        fprintf(f, "| size | %.3f x %.3f x %.3f m (%.2f m^3), snap %g m |\n", size.x, size.y, size.z, size.x * size.y * size.z, v->snap);
        if (v->snip) {
            fprintf(f, "| 3D snip | ");
            for (int k = 0, n = 0; k < SNIP_VIEW_COUNT; k++)
                if (v->images[k].data) fprintf(f, "%s`snip-%d-%s.png`", n++ ? ", " : "", i + 1, v->views[k].side);
            fprintf(f, " (only what is inside V%d: views from the camera's direction, the front (+z), the side (+x) and the top) |\n", i + 1);
        }
        if (isfinite(v->empty)) fprintf(f, "| empty | %.1f%% (%d x %d x %d cells) |\n", 100.0f * v->empty, v->grid[0], v->grid[1], v->grid[2]);
        else fprintf(f, "| empty | unknown (out of memory) |\n");
        fprintf(f, "| floor | ");
        if (ObjValid(v->floor.obj)) {
            fprintf(f, "y %.3f (%.3f m below the volume's bottom): ", v->floor.point.y, v->box.min.y - v->floor.point.y);
            MdRegionObject(f, v->floor.obj);
            fprintf(f, " |\n\n");
        } else fprintf(f, "nothing below the centre |\n\n");

        if (v->objectCount == 0) { fprintf(f, "No objects overlap this volume: it is empty space.\n\n"); continue; }

        int groupCount = 0, lineCount = 0;
        VolumeTally *groups = VolumeTallies(v, true, &groupCount);
        VolumeTally *lines = VolumeTallies(v, false, &lineCount);
        if (groups && groupCount > 0) {
            fprintf(f, "Groups it touches: ");
            for (int k = 0; k < groupCount; k++)
                fprintf(f, "%s\"%s\" (%d object%s, %d inside)", k ? ", " : "", GroupName(ObjGroup(groups[k].first)), groups[k].objects,
                        groups[k].objects == 1 ? "" : "s", groups[k].inside);
            fprintf(f, ".\n\n");
        }
        if (lines && lineCount > 0) {
            fprintf(f, "By map line:\n\n| of volume | line | group | objects | inside |\n|---|---|---|---|---|\n");
            int rows = lineCount < MD_REGION_ROWS ? lineCount : MD_REGION_ROWS;
            for (int k = 0; k < rows; k++) {
                const VolumeTally *t = &lines[k];
                fprintf(f, "| %.2f%% | ", 100.0f * t->share);
                PutLine(f, t->key);
                fprintf(f, " | %s | %d %s%s", GroupName(ObjGroup(t->first)), t->objects,
                        ObjKindName(t->first), t->objects == 1 ? "" : t->first.kind == MS_OBJ_BOX ? "es" : "s");
                if (t->first.kind == MS_OBJ_MODEL) fprintf(f, " (`%s`)", scene->modelFiles[scene->models[t->first.index].file].path);
                else if (t->first.kind == MS_OBJ_SHAPE) fprintf(f, " (`%s`)", ObjShapeKind(t->first));
                fprintf(f, " | %d |\n", t->inside);
            }
            if (lineCount > rows) fprintf(f, "| | %d more lines (see `request.json`) | | | |\n", lineCount - rows);
            fprintf(f, "\n");
        }
        fprintf(f, "Objects:\n\n| of volume | of object | inside | object | group | line | min | max |\n|---|---|---|---|---|---|---|---|\n");
        int rows = v->objectCount < MD_REGION_ROWS ? v->objectCount : MD_REGION_ROWS;
        for (int k = 0; k < rows; k++) {
            const DesignVolumeObject *vo = &v->objects[k];
            if (!ObjValid(vo->obj)) continue;
            BoundingBox b = ObjBounds(vo->obj);
            fprintf(f, "| %.2f%% | %.1f%% | %s | %s #%d", 100.0f * vo->shareOfVolume, 100.0f * vo->shareOfObject,
                    vo->fullyInside ? "yes" : "no", ObjKindName(vo->obj), vo->obj.index);
            if (vo->obj.kind == MS_OBJ_MODEL) fprintf(f, " `%s`", scene->modelFiles[scene->models[vo->obj.index].file].path);
            else if (vo->obj.kind == MS_OBJ_SHAPE) fprintf(f, " `%s`", ObjShapeKind(vo->obj));
            fprintf(f, " | %s | ", GroupName(ObjGroup(vo->obj)));
            PutLine(f, ObjKey(vo->obj));
            fprintf(f, " | ");
            MdVec(f, b.min); fprintf(f, " | "); MdVec(f, b.max); fprintf(f, " |\n");
        }
        if (v->objectCount > rows) fprintf(f, "| | | | %d more object%s (see `request.json`) | | | | |\n", v->objectCount - rows,
                                           v->objectCount - rows == 1 ? "" : "s");
        fprintf(f, "\n");

        // The map lines, largest share first, each quoted once
        int quoted = 0, n = 0, cap = 0;
        char *block = NULL;
        for (int k = 0; lines && k < lineCount && k < MD_REGION_ROWS; k++) {
            if (!QuoteLine(&block, &n, &cap, lines[k].key, &quoted)) break;
        }
        if (quoted > 0 && block) {
            fprintf(f, "Map lines of these objects:\n\n");
            MdFence(f, block, "");
        }
        free(block);
        free(groups);
        free(lines);
    }
}

// The absolute path of map-text file `file` (the package folder + its package-relative path; [0] is
// the bundle's map path) as a heap string (free it), NULL when out of memory
static char *MapFileAbs(const Bundle *B, int file)
{
    const MS_MapFile *F = MS_MapFileAt(scene, file);
    if (file == 0 || !F) return MS_StrDup(B->mapPath);
    return MonoStrf("%s/%s", B->package, F->path);
}

// The bundle's file with every map-text file of a map with imports (docs/map-format.md 2.10): a map
// can be split into hundreds of files, so request.md names only the few the request points at and the
// hash check reads the rest from here
#define MAP_FILES_NAME "map-files.txt"
#define MD_FILE_ROWS 20         // files request.md's table names at most (map-files.txt lists them all)
#define MD_GROUP_FILES 4        // a group over more further files than this is named in one line instead
#define MD_GROUP_LINES 8        // ... and such lines at most

// One line per file, in the map's file order, tab-separated: its own FNV-1a 64, bytes, path, importer
static void WriteMapFilesList(FILE *f, const Bundle *B)
{
    fprintf(f, "# Map-text files of request %s at submit, in the map's file order (paths relative to the package).\n"
               "# FNV-1a 64\tbytes\tpath\timported by\n", B->id);
    for (int i = 0; i < MS_MapFileCount(scene); i++) {
        const MS_MapFile *F = MS_MapFileAt(scene, i);
        fprintf(f, "%016llx\t%lld\t%s\t", F->hash, F->size, F->path);
        const MS_MapFile *by = F->importFile >= 0 ? MS_MapFileAt(scene, F->importFile) : NULL;
        if (by) fprintf(f, "%s:%d\n", by->path, F->importLine);
        else fprintf(f, "-\n");
    }
}

// The objects a request points at, heap array in order of weight: the hit, the selection, then what
// the regions, sketches and volumes hold
typedef struct {
    MS_ObjRef *items;
    int count, cap;
} ObjList;

static void AddObj(ObjList *l, MS_ObjRef o)
{
    if (o.kind == MS_OBJ_NONE || !ObjValid(o)) return;
    if (!MS_RESERVE(l->items, l->cap, l->count + 1)) return;
    l->items[l->count++] = o;
}

static void AddRegionObjs(ObjList *l, const DesignRegionInfo *g)
{
    AddObj(l, g->centerObj);
    for (int i = 0; i < g->objectCount; i++) AddObj(l, g->objects[i].obj);
    for (int i = 0; i < g->edgeCount; i++) AddObj(l, g->edges[i].obj);
}

static ObjList RequestObjects(const Bundle *B)
{
    const DesignRequest *r = B->req;
    ObjList l = { 0 };
    if (B->hit) AddObj(&l, r->hit.obj);
    for (int i = 0; i < B->selCount; i++) AddObj(&l, B->sel[i]);
    for (int i = 0; i < r->regionCount; i++) AddRegionObjs(&l, &r->regions[i]);
    for (int i = 0; i < r->sketchCount; i++) {
        const DesignSketchInfo *s = &r->sketchInfos[i];
        AddObj(&l, s->start.obj);
        AddObj(&l, s->end.obj);
        for (int k = 0; k < s->objectCount; k++) AddObj(&l, s->objects[k].obj);
        if (s->hasRegion) AddRegionObjs(&l, &s->region);
    }
    for (int i = 0; i < r->volumeCount; i++) {
        for (int k = 0; k < r->volumes[i].objectCount; k++) AddObj(&l, r->volumes[i].objects[k].obj);
        AddObj(&l, r->volumes[i].floor.obj);
    }
    return l;
}

// Appends file `file` to the rows once
static void AddFileRow(int file, bool *listed, int *rows, int *rowCount)
{
    if (file < 0 || listed[file]) return;
    listed[file] = true;
    rows[(*rowCount)++] = file;
}

// The Map section's part for a map with imports: a table of the main file and the files that hold the
// request's objects and their groups, and one command that checks hashes against map-files.txt.
// Its length doesn't grow with the number of files the map is split into.
static void WriteMapFilesMd(FILE *f, const Bundle *B)
{
    int count = MS_MapFileCount(scene), groupCount = scene->groupCount;
    fprintf(f, "This map's text is split over %d files with `import` (`docs/map-format.md` section 2.10). A line "
               "named `<file>:<line>` in this bundle (`parts/lake.map:41`) is in that file; a plain line number is "
               "in the main map file. Edit the file that holds the line. The hash above is the combined hash of "
               "every file.\n\n", count);

    ObjList objs = RequestObjects(B);
    bool *listed = calloc(count, sizeof(*listed));
    int *rows = malloc(count * sizeof(*rows));
    int *groups = malloc((groupCount + 1) * sizeof(*groups));       // the request's groups, by weight
    int *slot = calloc(groupCount + 1, sizeof(*slot));              // group -> index in groups[] + 1
    int rowCount = 0, used = 0;
    bool ok = listed && rows && groups && slot;
    if (ok) {
        AddFileRow(0, listed, rows, &rowCount);
        for (int i = 0; i < objs.count; i++) {
            AddFileRow(KeyFile(ObjKey(objs.items[i])), listed, rows, &rowCount);
            int g = ObjGroup(objs.items[i]);
            if (g >= 0 && g < groupCount && !slot[GroupRecord(g)]) { groups[used] = g; slot[GroupRecord(g)] = ++used; }
        }
    }
    // Which files each of those groups has objects in (one pass over every object)
    bool *in = ok && used ? calloc((size_t)used * count, sizeof(*in)) : NULL;
    if (in) {
        const MS_ObjKind kinds[] = { MS_OBJ_BOX, MS_OBJ_MODEL, MS_OBJ_BARRIER, MS_OBJ_SHAPE, MS_OBJ_FOG_BANK, MS_OBJ_PROBE };
        const int kindCounts[] = { scene->boxCount, scene->modelCount, scene->barrierCount, scene->shapeCount, scene->fogBankCount,
                                   scene->probeCount };
        for (int k = 0; k < 6; k++) {
            for (int i = 0; i < kindCounts[k]; i++) {
                const MS_Ref *ref = MS_ObjectRef(scene, (MS_ObjRef){ kinds[k], i });
                if (!ref || ref->group < 0 || ref->group >= groupCount || ref->file < 0 || ref->file >= count) continue;
                int at = slot[GroupRecord(ref->group)];
                if (at) in[(size_t)(at - 1) * count + ref->file] = true;
            }
        }
    }
    int *wide = in ? malloc(used * sizeof(*wide)) : NULL;           // groups named in a line: their file counts
    for (int g = 0; wide && g < used; g++) {
        const bool *files = in + (size_t)g * count;
        int all = 0, more = 0;
        for (int i = 0; i < count; i++) { all += files[i]; more += files[i] && !listed[i]; }
        wide[g] = more > MD_GROUP_FILES ? all : 0;
        for (int i = 0; i < count && !wide[g]; i++) if (files[i]) AddFileRow(i, listed, rows, &rowCount);
    }

    fprintf(f, "The main file and the files that hold this request's objects and their groups; every file is in "
               "`requests/%s/" MAP_FILES_NAME "` (read it, or search it, only when you need a file not named here):\n\n", B->id);
    fprintf(f, "| file | bytes | FNV-1a 64 at submit | imported by |\n|---|---|---|---|\n");
    for (int r = 0; ok && r < rowCount && r < MD_FILE_ROWS; r++) {
        const MS_MapFile *F = MS_MapFileAt(scene, rows[r]);
        fprintf(f, "| `%s`%s | %lld | `%016llx` | ", F->path, rows[r] == 0 ? " (main)" : "", F->size, F->hash);
        const MS_MapFile *by = F->importFile >= 0 ? MS_MapFileAt(scene, F->importFile) : NULL;
        if (by) fprintf(f, "`%s:%d` |\n", by->path, F->importLine);
        else fprintf(f, "- |\n");
    }
    fprintf(f, "\n");
    if (rowCount > MD_FILE_ROWS)
        fprintf(f, "%d more files hold objects of this request (see `" MAP_FILES_NAME "`; the lines above name them).\n\n",
                rowCount - MD_FILE_ROWS);
    int named = 0, unnamed = 0;
    for (int g = 0; wide && g < used; g++) {
        if (!wide[g]) continue;
        if (named == MD_GROUP_LINES) { unnamed++; continue; }
        fprintf(f, "Group \"%s\" is split over %d files (those with its `group` line).\n", GroupName(groups[g]), wide[g]);
        named++;
    }
    if (unnamed) fprintf(f, "%d more groups of this request are split over several files.\n", unnamed);
    if (named) fprintf(f, "\n");
    if (!ok) fprintf(f, "(out of memory: table left out)\n\n");

    fprintf(f, "Several requests can run at once. Before editing a file, check that it still has its hash; "
               "if not, it changed since this request was submitted (maybe another request edited it): "
               "re-read it, the line numbers above may have moved. This checks every file, or only the "
               "files you append (as listed, `parts/lake.map`):\n\n");
    char q[2 * MS_PATH_MAX + 16];       // (one path, shell-quoted)
    ShellQuote(B->package, q, sizeof(q));
    char *cmd = MonoStrf("%s requests/%s/" MAP_FILES_NAME " %s",
        "python3 -c \"import sys,os,functools as f;H=lambda p:os.path.isfile(p)and'%016x'%f.reduce(lambda h,b:((h^b)"
        "*0x100000001b3)&(2**64-1),open(p,'rb').read(),0xcbf29ce484222325);F=[l.split('\\t') for l in open(sys.argv[1]) "
        "if l[0]!='#'];C=[r for r in F if not sys.argv[3:] or r[2] in sys.argv[3:]];X=[r[2] for r in C if "
        "H(sys.argv[2]+'/'+r[2])!=r[0]];print(len(C),'files checked,',len(X),'changed:',*X)\"", B->id, q);
    if (cmd) MdFence(f, cmd, "sh");
    else fprintf(f, "(out of memory: command left out)\n\n");
    free(cmd);
    free(wide);
    free(in);
    free(slot);
    free(groups);
    free(rows);
    free(listed);
    free(objs.items);
}

// request.md after its title and Model line (WriteBundleFiles writes those two once the model is
// known)
// The variation on screen (docs/variations.md 8.4), under the view: only for a map with variations
static void MdVariation(FILE *f)
{
    if (MS_VariationCount(scene) <= 1) return;
    int v = MS_GetVariation(scene);
    const char *name = MsgNameOr(MS_VariationName(scene, v));
    if (v == 0)
        fprintf(f, "*Variation on screen: %s (0), the map as written. The map has variations (`variation` lines): an edit of a line "
                   "changes every variation that doesn't write its own value (`variant`), and an object can be in some variations only "
                   "(`only` / `except`).*\n\n", name);
    else
        fprintf(f, "*Variation on screen: %s (%d). Edit its variant keys for what should change in %s only; the base line for what "
                   "should change everywhere.* The images show the map in it; verify with `--variation %d` (the map-request skill).\n\n",
                name, v, name, v);
}

static void WriteRequestMdBody(FILE *f, const Bundle *B)
{
    const DesignRequest *r = B->req;
    fprintf(f, "Request `%s`, submitted %s from the monolith map designer. Bundle format 12: besides the "
               "crosshair hit and the selected objects it may contain **screen regions** the developer "
               "dragged over the frame, **sketches** (strokes drawn over it) and **volumes**, boxes marked in world space "
               "(see *Screen regions*, *Sketches* and *Volumes* below and `.claude/skills/map-request/bundle-reference.md`).\n\n",
               B->id, B->created);
    fprintf(f, "**First** read `AGENTS.md` and the map-request skill `.claude/skills/map-request/SKILL.md` in the repository root (if they "
               "are not loaded already); they explain the workflow, the map format and how to verify an edit. "
               "Then carry out the request below.\n\n"
               "**When you are done**, write `requests/%s/result.md`. Its **first line is a one-line "
               "summary** (the editor shows it in its HUD), followed by what changed (map lines before -> "
               "after), the paths of your after-image(s), and anything left open. If the request is "
               "genuinely ambiguous, ask the developer instead of guessing (the map-request skill, section 3, says how).\n\n", B->id);
    if (B->stale)
        fprintf(f, "**Warning:** the map was reloaded between the selection and the submit; box indices "
                   "below may not match what the user saw.\n\n");

    fprintf(f, "## Prompt\n\nThe user's words, verbatim:\n\n");
    MdFence(f, B->userPrompt, "text");

    fprintf(f, "## Design brief\n\n");
    if (B->brief[0]) fprintf(f, "Read `%s` before anything else: it is this map's design brief (style, scale, "
                                "materials, rules for new content).\n\n", B->brief);
    else fprintf(f, "This map has no design brief (no `MAP.md` next to the map file).\n\n");

    fprintf(f, "## Camera\n\n");
    fprintf(f, "- eye: "); MdVec(f, r->eye); fprintf(f, "\n");
    fprintf(f, "- yaw %.2f deg, pitch %.2f deg. Convention: yaw 0 looks toward +Z, yaw 180 toward -Z, "
               "yaw 90 toward +X; LookDir = (cos p * sin y, sin p, cos p * cos y)\n", B->yawDeg, B->pitchDeg);
    fprintf(f, "- forward: "); MdVec(f, B->fwd); fprintf(f, "\n");
    fprintf(f, "- right: "); MdVec(f, B->right); fprintf(f, " = (-cos yaw, 0, sin yaw); up is +Y\n");
    fprintf(f, "- fovy %.1f deg (vertical), aspect %.4f, resolution %d x %d\n\n", r->fovy, B->aspect, r->width, r->height);
    fprintf(f, "Images in this folder: `view.png` (the frame without HUD) and `view-marked.png` (the same "
               "frame with the selection highlighted, the crosshair hit marked, the screen regions "
               "outlined and numbered, the sketches drawn in their colours and labelled S1, S2, ... and the volumes drawn "
               "as green boxes labelled V1, V2, ...)%s%s.\n\n", r->regionCount ? ", plus one crop `region-<n>.png` per region" : "",
               r->sketchCount ? ", plus `sketch.png`, only the strokes on a transparent background" : "");
    MdVariation(f);

    fprintf(f, "## Crosshair hit\n\n");
    if (B->hit) {
        MS_ObjRef o = r->hit.obj;
        BoundingBox b = ObjBounds(o);
        fprintf(f, "- point: "); MdVec(f, r->hit.point); fprintf(f, "\n");
        fprintf(f, "- face normal: "); MdVec(f, r->hit.normal); fprintf(f, "\n");
        fprintf(f, "- distance from the eye: %.2f m\n", r->hit.dist);
        fprintf(f, "- object: %s #%d (kind `%s`, index %d): %smin ", ObjKindName(o), o.index, ObjKindName(o), o.index,
                o.kind == MS_OBJ_MODEL || o.kind == MS_OBJ_SHAPE ? "world bounds " : "");
        MdVec(f, b.min); fprintf(f, ", max "); MdVec(f, b.max); fprintf(f, "\n");
        if (o.kind == MS_OBJ_MODEL) MdModel(f, o.index, "- ");
        if (o.kind == MS_OBJ_SHAPE) MdShape(f, o.index, "- ");
        const MS_TurnedBox *t = ObjTurn(o);
        if (t) fprintf(f, "- turned: `rot %g %g %g` (yaw, pitch, roll in degrees, about its centre); min / max are its world "
                          "bounds\n", t->rotationDeg.x, t->rotationDeg.y, t->rotationDeg.z);
        fprintf(f, "- copy: ");
        MdCopy(f, o);
        fprintf(f, " among the %s%s of map line ", ObjKindName(o), o.kind == MS_OBJ_BOX ? "es" : "s");
        PutLine(f, ObjKey(o));
        fprintf(f, " (0-based");
        MdRepeats(f, o);
        fprintf(f, ")\n");
        fprintf(f, "- group: \"%s\", material \"%s\"\n\n", GroupName(ObjGroup(o)), DesignerMaterialLabel(o));
        MdLine(f, ObjKey(o));
    } else {
        fprintf(f, "Nothing: the crosshair points at the sky (no object hit).\n\n");
    }

    int selModels = 0, selBarriers = 0, selShapes = 0, selBanks = 0, selProbes = 0;
    for (int i = 0; i < B->selCount; i++) {
        selBanks += B->sel[i].kind == MS_OBJ_FOG_BANK;
        selProbes += B->sel[i].kind == MS_OBJ_PROBE;
        selModels += B->sel[i].kind == MS_OBJ_MODEL;
        selBarriers += B->sel[i].kind == MS_OBJ_BARRIER;
        selShapes += B->sel[i].kind == MS_OBJ_SHAPE;
    }
    int selBoxes = B->selCount - selModels - selBarriers - selShapes - selBanks - selProbes;
    fprintf(f, "## Selection (%d box%s, %d model%s", selBoxes, selBoxes == 1 ? "" : "es", selModels, selModels == 1 ? "" : "s");
    // (shapes: untextured primitives, docs/map-format.md; named only when there are any)
    if (selShapes > 0) fprintf(f, ", %d shape%s", selShapes, selShapes == 1 ? "" : "s");
    // (barriers: invisible walls, docs/map-format.md 2.1; named only when there are any)
    if (selBarriers > 0) fprintf(f, ", %d barrier%s", selBarriers, selBarriers == 1 ? "" : "s");
    if (selBanks > 0) fprintf(f, ", %d fog bank%s", selBanks, selBanks == 1 ? "" : "s");
    if (selProbes > 0) fprintf(f, ", %d probe%s", selProbes, selProbes == 1 ? "" : "s");
    fprintf(f, ")\n\n");
    if (B->selCount == 0) fprintf(f, "Nothing is selected.\n\n");
    for (int k = 0; k < B->selLineCount; k++) {
        const SelLine *sl = &B->selLines[k];
        MS_ObjRef first = B->selOrder[sl->first];
        bool model = first.kind == MS_OBJ_MODEL, shape = first.kind == MS_OBJ_SHAPE;
        const char *kind = ObjKindName(first);      // (box, model, barrier or shape: one kind per line)
        fprintf(f, "### Line ");
        PutLine(f, sl->line);
        fprintf(f, ", group \"%s\"", GroupName(ObjGroup(first)));
        MdGroupKeys(f, ObjGroup(first));
        fprintf(f, ", material \"%s\", %d %s%s\n\n", DesignerMaterialLabel(first), sl->count, kind,
                sl->count == 1 ? "" : first.kind == MS_OBJ_BOX ? "es" : "s");
        MdLine(f, sl->line);
        fprintf(f, "*copy* = the object's index among the line's objects (0-based) of their total");
        MdRepeats(f, first);
        fprintf(f, ".\n\n");
        if (model) fprintf(f, "| model | copy | file | position | rotation (yaw pitch roll) | scale | world min | world max |\n"
                              "|---|---|---|---|---|---|---|---|\n");
        if (shape) fprintf(f, "Shapes: the kind drawn inside its box (centre, size along its own axes, `rot` about the centre, "
                              "as written); world min / max are its world bounds.\n\n"
                              "| shape | copy | kind | centre | size | rot (yaw pitch roll) | world min | world max |\n"
                              "|---|---|---|---|---|---|---|---|\n");
        bool turned = false;    // a line with turned boxes gets a rotation column (min / max: world bounds)
        for (int i = sl->first; i < sl->first + sl->count && !model && !shape; i++) turned |= ObjTurn(B->selOrder[i]) != NULL;
        if (turned) fprintf(f, "Turned %s%s: min, max, centre and size are their world bounds; `rot` turns the %s as written "
                               "about its centre.\n\n| %s | copy | min | max | centre | size | rot (yaw pitch roll) |\n"
                               "|---|---|---|---|---|---|---|\n", kind, first.kind == MS_OBJ_BOX ? "es" : "s", kind, kind);
        else if (!model && !shape) fprintf(f, "| %s | copy | min | max | centre | size |\n|---|---|---|---|---|---|\n", kind);
        for (int i = sl->first; i < sl->first + sl->count; i++) {
            MS_ObjRef o = B->selOrder[i];
            BoundingBox b = ObjBounds(o);
            if (o.kind == MS_OBJ_MODEL) {
                const MS_ModelInstance *m = &scene->models[o.index];
                fprintf(f, "| #%d | ", o.index);
                MdCopy(f, o);
                fprintf(f, " | `%s` | ", scene->modelFiles[m->file].path); MdVec(f, m->position);
                fprintf(f, " | "); MdVec(f, m->rotationDeg);
                fprintf(f, " | "); MdVec(f, m->scale);
                fprintf(f, " | "); MdVec(f, b.min);
                fprintf(f, " | "); MdVec(f, b.max);
                fprintf(f, " |\n");
                continue;
            }
            if (o.kind == MS_OBJ_SHAPE) {
                const MS_TurnedBox *t = &scene->shapes[o.index].shape;
                fprintf(f, "| #%d | ", o.index);
                MdCopy(f, o);
                fprintf(f, " | `%s` | ", ObjShapeKind(o)); MdVec(f, t->center);
                fprintf(f, " | "); MdVec(f, t->size);
                fprintf(f, " | "); MdVec(f, t->rotationDeg);
                fprintf(f, " | "); MdVec(f, b.min);
                fprintf(f, " | "); MdVec(f, b.max);
                fprintf(f, " |\n");
                continue;
            }
            fprintf(f, "| #%d | ", o.index);
            MdCopy(f, o);
            fprintf(f, " | "); MdVec(f, b.min);
            fprintf(f, " | "); MdVec(f, b.max);
            fprintf(f, " | "); MdVec(f, Vector3Scale(Vector3Add(b.min, b.max), 0.5f));
            fprintf(f, " | "); MdVec(f, Vector3Subtract(b.max, b.min));
            const MS_TurnedBox *t = ObjTurn(o);
            if (t) fprintf(f, " | `rot %g %g %g`", t->rotationDeg.x, t->rotationDeg.y, t->rotationDeg.z);
            else if (turned) fprintf(f, " | -");
            fprintf(f, " |\n");
        }
        fprintf(f, "\n");
        // The written pivots of its selected objects, one line each (docs/movable-objects.md 1: the point
        // the object turns about; a world point, or a point of its own box that follows it)
        int pivots = 0;
        for (int i = sl->first; i < sl->first + sl->count && scene->entityPivots; i++) {
            MS_ObjRef o = B->selOrder[i];
            int e = MS_ObjectEntity(scene, o);
            if (e < 0 || !scene->entityPivots[e].written) continue;
            fprintf(f, "- %s #%d (copy ", ObjKindName(o), o.index);
            MdCopy(f, o);
            fprintf(f, "): ");
            MdPivot(f, &scene->entityPivots[e]);
            fprintf(f, ", at ");
            MdVec(f, scene->entityPivots[e].point);
            fprintf(f, "\n");
            pivots++;
        }
        if (pivots) fprintf(f, "\n");
    }

    WriteRegionsMd(f, B);
    WriteSketchesMd(f, B);
    WriteVolumesMd(f, B);

    fprintf(f, "## Nearby\n\nGroups with an object (box or model) within %.0f m of the %s ", NEARBY_RADIUS, B->hit ? "hit point" : "eye");
    MdVec(f, B->nearbyCenter);
    fprintf(f, ", nearest first. The map lines are the range over the whole group.\n\n");
    fprintf(f, "| group | nearest object | objects within %.0f m | map lines |\n|---|---|---|---|\n", NEARBY_RADIUS);
    for (int i = 0; i < B->nearbyCount; i++) {
        const Nearby *n = &B->nearby[i];
        fprintf(f, "| %s | %.1f m | %d | ", GroupName(n->group), n->dist, n->nearCount);
        if (n->lastLine > 0 && KeyFile(n->firstLine) == KeyFile(n->lastLine)) {
            if (KeyPart(n->firstLine)) fprintf(f, "%s:", KeyPart(n->firstLine));
            fprintf(f, "%d-%d |\n", KeyLine(n->firstLine), KeyLine(n->lastLine));
        } else if (n->lastLine > 0) {           // (a group with lines in several map-text files)
            PutLine(f, n->firstLine);
            fprintf(f, " - ");
            PutLine(f, n->lastLine);
            fprintf(f, " |\n");
        } else fprintf(f, "- |\n");
    }
    if (B->nearbyCount == 0) fprintf(f, "| (none) | | | |\n");
    fprintf(f, "\n");

    fprintf(f, "## Reproduce this view\n\n");
    fprintf(f, "Renders this camera in a hidden window (never on the developer's screen) and saves the "
               "image into this folder; render `after.png` the same way after the edit and compare. "
               "`--shot-size` matches the size of `view.png`, so the framing is identical.\n\n");
    MdFence(f, B->shotCmd, "sh");

    fprintf(f, "## Map\n\n");
    fprintf(f, "- file: `%s` (format %d)\n", B->mapPath, MAP_FORMAT_VERSION);
    if (B->brief[0]) fprintf(f, "- package (folder): `%s`; design brief: `%s`\n", B->package, B->brief);
    else fprintf(f, "- package (folder): `%s`; design brief: none\n", B->package);
    char when[32] = "?";
    time_t mt = (time_t)scene->mtime;
    struct tm *tm = localtime(&mt);
    if (tm) strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", tm);
    fprintf(f, "- at submit: FNV-1a 64 hash `%016llx`, mtime %ld (%s), load #%u, %d boxes, %d models, %d groups, %d material%s\n\n",
            scene->hash, scene->mtime, when, scene->version, scene->boxCount, scene->modelCount, scene->groupCount, MAP_MATERIALS, MAP_MATERIALS == 1 ? "" : "s");
    if (MS_MapFileCount(scene) > 1) {
        WriteMapFilesMd(f, B);
        return;
    }
    fprintf(f, "Several requests can run at once. Before editing, check that the file still has this hash; "
               "if not, it changed since this request was submitted (maybe another request edited it): "
               "re-read it, the line numbers above may have moved.\n\n");
    char hashCmd[2400];     // not TextFormat: its buffer is only 1 KB
    snprintf(hashCmd, sizeof(hashCmd), "python3 -c \"import sys,functools as f;print('%%016x'%%f.reduce(lambda h,b:((h^b)"
             "*0x100000001b3)&(2**64-1),open(sys.argv[1],'rb').read(),0xcbf29ce484222325))\" %s", B->mapPathQ);
    MdFence(f, hashCmd, "sh");
}

// #endregion

// ======================================================================================
// #region request.json
// ======================================================================================

// JSON string: escapes quotes, backslashes and control characters, passes valid UTF-8
// through and replaces invalid bytes with U+FFFD, so the file always parses
static void JsonStr(FILE *f, const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    fputc('"', f);
    while (*p) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') { fputc('\\', f); fputc(c, f); p++; }
        else if (c == '\n') { fputs("\\n", f); p++; }
        else if (c == '\r') { fputs("\\r", f); p++; }
        else if (c == '\t') { fputs("\\t", f); p++; }
        else if (c < 0x20) { fprintf(f, "\\u%04x", c); p++; }
        else if (c < 0x80) { fputc(c, f); p++; }
        else {
            int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
            bool ok = len > 0 && !(c == 0xC0 || c == 0xC1 || c > 0xF4);
            for (int i = 1; ok && i < len; i++) ok = (p[i] & 0xC0) == 0x80;
            if (ok && len == 3 && c == 0xE0 && p[1] < 0xA0) ok = false;            // overlong
            if (ok && len == 3 && c == 0xED && p[1] >= 0xA0) ok = false;           // surrogates
            if (ok && len == 4 && c == 0xF0 && p[1] < 0x90) ok = false;            // overlong
            if (ok && len == 4 && c == 0xF4 && p[1] >= 0x90) ok = false;           // > U+10FFFF
            if (ok) { fwrite(p, 1, len, f); p += len; }
            else { fputs("\\ufffd", f); p++; }
        }
    }
    fputc('"', f);
}

static void JsonNum(FILE *f, float x)
{
    if (isfinite(x)) fprintf(f, "%.4f", x);
    else fputs("null", f);
}

static void JsonVec(FILE *f, Vector3 v)
{
    fputc('[', f); JsonNum(f, v.x); fputs(", ", f); JsonNum(f, v.y); fputs(", ", f); JsonNum(f, v.z); fputc(']', f);
}

// "line": <n> of a LineKey, plus "mapFile": "<path>" when the line is in an imported file (a line of
// the main map file reads as it did before imports)
static void JsonLine(FILE *f, long long line)
{
    fprintf(f, "\"line\": %d", KeyLine(line));
    if (KeyPart(line)) { fprintf(f, ", \"mapFile\": "); JsonStr(f, KeyPart(line)); }
}

static void JsonLineText(FILE *f, long long line)
{
    char *text = LineDup(line);
    if (text) JsonStr(f, text);
    else fputs("null", f);
    free(text);
}

static void JsonMaterial(FILE *f, MS_ObjRef o)
{
    if (ObjMaterial(o)) JsonStr(f, ObjMaterial(o));
    else fputs("null", f);
}

// A shape (docs/editor-tools.md 2.6): { kind, center, size, rotationDeg }: the centre of its box, its size
// along its own axes and its rotation as written (0 0 0 without `rot`)
static void JsonShape(FILE *f, int index)
{
    const MS_Shape *s = &scene->shapes[index];
    fprintf(f, "{ \"kind\": \"%s\", \"center\": ", ObjShapeKind((MS_ObjRef){ MS_OBJ_SHAPE, index }));
    JsonVec(f, s->shape.center);
    fprintf(f, ", \"size\": "); JsonVec(f, s->shape.size);
    fprintf(f, ", \"rotationDeg\": "); JsonVec(f, s->shape.rotationDeg);
    fprintf(f, " }");
}

// A model instance (.claude/skills/map-request/bundle-reference.md): file, transform as written, the resulting
// translation, origin, collision, shadow, material overrides
static void JsonModel(FILE *f, int index)
{
    const MS_ModelInstance *m = &scene->models[index];
    fprintf(f, "{ \"file\": "); JsonStr(f, scene->modelFiles[m->file].path);
    fprintf(f, ", \"position\": "); JsonVec(f, m->position);
    fprintf(f, ", \"rotationDeg\": "); JsonVec(f, m->rotationDeg);
    fprintf(f, ", \"scale\": "); JsonVec(f, m->scale);
    fprintf(f, ", \"origin\": \"%s\", \"translation\": ", ORIGIN_NAMES[m->origin % 3]); JsonVec(f, m->translation);
    fprintf(f, ", \"collide\": \"%s\", \"shadow\": %s, \"slotMaterials\": [", COLLIDE_NAMES[m->collide % 3], m->castShadow ? "true" : "false");
    for (int k = 0; k < m->slotCount; k++) {
        const MS_SlotMaterial *s = &scene->modelSlots[m->slotFirst + k];
        fprintf(f, "%s{ \"slot\": %d, \"material\": ", k ? ", " : "", s->slot);
        JsonStr(f, scene->materials[s->material].name);
        fprintf(f, " }");
    }
    fprintf(f, "] }");
}

static void WriteVolumesJson(FILE *f, const DesignRequest *r)
{
    fprintf(f, ",\n  \"volumes\": [");
    for (int i = 0; i < r->volumeCount; i++) {
        const DesignVolumeInfo *v = &r->volumes[i];
        Vector3 size = Vector3Subtract(v->box.max, v->box.min);
        fprintf(f, "%s\n    {\n      \"index\": %d,\n      \"label\": \"V%d\",\n      \"snip\": %s,\n      \"min\": ", i ? "," : "",
                i + 1, i + 1, v->snip ? "true" : "false");
        JsonVec(f, v->box.min);
        fprintf(f, ",\n      \"max\": "); JsonVec(f, v->box.max);
        fprintf(f, ",\n      \"center\": "); JsonVec(f, Vector3Scale(Vector3Add(v->box.min, v->box.max), 0.5f));
        fprintf(f, ",\n      \"size\": "); JsonVec(f, size);
        fprintf(f, ",\n      \"cubicMetres\": "); JsonNum(f, size.x * size.y * size.z);
        fprintf(f, ",\n      \"snap\": "); JsonNum(f, v->snap);
        fprintf(f, ",\n      \"empty\": "); JsonNum(f, v->empty);
        fprintf(f, ",\n      \"emptyGrid\": [%d, %d, %d]", v->grid[0], v->grid[1], v->grid[2]);
        if (v->snip) {
            // (each image: its file, which side and the camera it was rendered with)
            fprintf(f, ",\n      \"images\": [");
            for (int k = 0, n = 0; k < SNIP_VIEW_COUNT; k++) {
                const DesignSnipView *sv = &v->views[k];
                if (!v->images[k].data) continue;
                fprintf(f, "%s\n        { \"file\": \"snip-%d-%s.png\", \"side\": \"%s\", \"camera\": { \"position\": ", n++ ? "," : "",
                        i + 1, sv->side, sv->side);
                JsonVec(f, sv->camera.position);
                fprintf(f, ", \"target\": "); JsonVec(f, sv->camera.target);
                fprintf(f, ", \"up\": "); JsonVec(f, sv->camera.up);
                fprintf(f, ", \"fovyDeg\": "); JsonNum(f, sv->camera.fovy);
                fprintf(f, ", \"width\": %d, \"height\": %d } }", sv->width, sv->height);
            }
            fprintf(f, "\n      ]");
        }
        fprintf(f, ",\n      \"emptyMethod\": \"per cell of emptyGrid, the overlap of every object's bounds (models: world AABB) with the cell, summed and capped at the cell\"");
        fprintf(f, ",\n      \"floor\": ");
        if (ObjValid(v->floor.obj)) {
            MS_ObjRef o = v->floor.obj;
            fprintf(f, "{ \"y\": "); JsonNum(f, v->floor.point.y);
            fprintf(f, ", \"below\": "); JsonNum(f, v->box.min.y - v->floor.point.y);
            fprintf(f, ", \"point\": "); JsonVec(f, v->floor.point);
            fprintf(f, ", \"kind\": \"%s\", \"index\": %d, ", ObjKindName(o), o.index);
            JsonLine(f, ObjKey(o));
            fprintf(f, ", \"group\": ");
            JsonStr(f, GroupName(ObjGroup(o)));
            fprintf(f, " }");
        } else fprintf(f, "null");
        int listed = 0;
        fprintf(f, ",\n      \"objects\": [");
        for (int k = 0; k < v->objectCount && listed < VOLUME_JSON_OBJECTS; k++) {
            const DesignVolumeObject *vo = &v->objects[k];
            MS_ObjRef o = vo->obj;
            if (!ObjValid(o)) continue;
            BoundingBox b = ObjBounds(o);
            fprintf(f, "%s\n        { \"kind\": \"%s\", \"index\": %d", listed++ ? "," : "", ObjKindName(o), o.index);
            if (o.kind == MS_OBJ_BOX) fprintf(f, ", \"box\": %d", o.index);
            fprintf(f, ", ");
            JsonLine(f, ObjKey(o));
            fprintf(f, ", \"group\": "); JsonStr(f, GroupName(ObjGroup(o)));
            if (o.kind == MS_OBJ_MODEL) { fprintf(f, ", \"file\": "); JsonStr(f, scene->modelFiles[scene->models[o.index].file].path); }
            if (o.kind == MS_OBJ_SHAPE) { fprintf(f, ", \"shape\": "); JsonShape(f, o.index); }
            fprintf(f, ", \"material\": "); JsonMaterial(f, o);
            fprintf(f, ", \"shareOfVolume\": "); JsonNum(f, vo->shareOfVolume);
            fprintf(f, ", \"shareOfObject\": "); JsonNum(f, vo->shareOfObject);
            fprintf(f, ", \"fullyInside\": %s", vo->fullyInside ? "true" : "false");
            fprintf(f, ", \"min\": "); JsonVec(f, b.min);
            fprintf(f, ", \"max\": "); JsonVec(f, b.max);
            fprintf(f, " }");
        }
        fprintf(f, "%s],\n      \"objectCount\": %d", listed ? "\n      " : "", v->objectCount);
        int lineCount = 0, groupCount = 0;
        VolumeTally *lines = VolumeTallies(v, false, &lineCount);
        VolumeTally *groups = VolumeTallies(v, true, &groupCount);
        fprintf(f, ",\n      \"lines\": [");
        for (int k = 0; k < lineCount; k++) {
            const VolumeTally *t = &lines[k];
            fprintf(f, "%s\n        { ", k ? "," : "");
            JsonLine(f, t->key);
            fprintf(f, ", \"lineText\": ");
            JsonLineText(f, t->key);
            fprintf(f, ", \"group\": "); JsonStr(f, GroupName(ObjGroup(t->first)));
            fprintf(f, ", \"kind\": \"%s\", \"objects\": %d, \"fullyInside\": %d, \"shareOfVolume\": ", ObjKindName(t->first), t->objects, t->inside);
            JsonNum(f, t->share);
            fprintf(f, " }");
        }
        fprintf(f, "%s],\n      \"groups\": [", lineCount ? "\n      " : "");
        for (int k = 0; k < groupCount; k++) {
            const VolumeTally *t = &groups[k];
            fprintf(f, "%s\n        { \"group\": ", k ? "," : "");
            JsonStr(f, GroupName(ObjGroup(t->first)));
            fprintf(f, ", \"objects\": %d, \"fullyInside\": %d, \"shareOfVolume\": ", t->objects, t->inside);
            JsonNum(f, t->share);
            fprintf(f, " }");
        }
        fprintf(f, "%s]", groupCount ? "\n      " : "");
        free(lines);
        free(groups);
        fprintf(f, "\n    }");
    }
    fprintf(f, "%s]", r->volumeCount ? "\n  " : "");
}

// The analysis keys of a region (or of a closed sketch's inside), from "center" on, each on its own
// line at indent `ind` (the list entries two spaces deeper)
static void JsonRegionAnalysis(FILE *f, const DesignRegionInfo *g, const char *ind)
{
    fprintf(f, ",\n%s\"center\": ", ind);
    if (ObjValid(g->centerObj)) {
        fprintf(f, "{ \"point\": "); JsonVec(f, g->centerPoint);
        fprintf(f, ", \"normal\": "); JsonVec(f, g->centerNormal);
        fprintf(f, ", \"kind\": \"%s\", \"index\": %d, \"distance\": ", ObjKindName(g->centerObj), g->centerObj.index);
        JsonNum(f, g->centerDist);
        fprintf(f, ", ");
        JsonLine(f, ObjKey(g->centerObj));
        fprintf(f, ", \"group\": "); JsonStr(f, GroupName(ObjGroup(g->centerObj)));
        fprintf(f, " }");
    } else fprintf(f, "null");
    fprintf(f, ",\n%s\"depth\": ", ind);
    if (g->hasDepth) {
        fprintf(f, "{ \"min\": "); JsonNum(f, g->depthMin); fprintf(f, ", \"max\": "); JsonNum(f, g->depthMax); fprintf(f, " }");
    } else fprintf(f, "null");
    fprintf(f, ",\n%s\"samples\": %d,\n%s\"grid\": [%d, %d],\n%s\"objects\": [", ind, g->samples, ind, g->gridW, g->gridH, ind);
    int listed = 0;
    for (int k = 0; k < g->objectCount; k++) {
        MS_ObjRef o = g->objects[k].obj;
        if (!ObjValid(o)) continue;
        BoundingBox b = ObjBounds(o);
        fprintf(f, "%s\n%s  { \"kind\": \"%s\", \"index\": %d, ", listed++ ? "," : "", ind, ObjKindName(o), o.index);
        JsonLine(f, ObjKey(o));
        fprintf(f, ", \"group\": ");
        JsonStr(f, GroupName(ObjGroup(o)));
        if (o.kind == MS_OBJ_MODEL) { fprintf(f, ", \"file\": "); JsonStr(f, scene->modelFiles[scene->models[o.index].file].path); }
        if (o.kind == MS_OBJ_SHAPE) { fprintf(f, ", \"shape\": "); JsonShape(f, o.index); }
        fprintf(f, ", \"material\": "); JsonMaterial(f, o);
        fprintf(f, ", \"share\": "); JsonNum(f, g->objects[k].share);
        fprintf(f, ", \"min\": "); JsonVec(f, b.min);
        fprintf(f, ", \"max\": "); JsonVec(f, b.max);
        fprintf(f, " }");
    }
    fprintf(f, "%s%s],\n%s\"sky\": ", listed ? "\n" : "", listed ? ind : "", ind); JsonNum(f, g->sky);
    int lineCount = 0;
    LineShare *ls = RegionLines(g, &lineCount);
    fprintf(f, ",\n%s\"lines\": [", ind);
    for (int k = 0; k < lineCount; k++) {
        fprintf(f, "%s\n%s  { ", k ? "," : "", ind);
        JsonLine(f, ls[k].line);
        fprintf(f, ", \"group\": ");
        JsonStr(f, GroupName(ObjGroup(ls[k].first)));
        fprintf(f, ", \"objects\": %d, \"share\": ", ls[k].objects);
        JsonNum(f, ls[k].share);
        fprintf(f, " }");
    }
    fprintf(f, "%s%s]", lineCount ? "\n" : "", lineCount ? ind : "");
    free(ls);
    fprintf(f, ",\n%s\"edge\": { \"offsetPx\": ", ind); JsonNum(f, g->edgeOffset);
    fprintf(f, ", \"samples\": %d, \"sky\": ", g->edgeSamples); JsonNum(f, g->edgeSky);
    fprintf(f, ", \"objects\": [");
    for (int k = 0; k < g->edgeCount; k++) {
        const DesignRegionEdge *e = &g->edges[k];
        fprintf(f, "%s\n%s  { \"kind\": \"%s\", \"index\": %d, ", k ? "," : "", ind, ObjKindName(e->obj), e->obj.index);
        JsonLine(f, ObjValid(e->obj) ? ObjKey(e->obj) : 0);
        fprintf(f, ", \"group\": ");
        JsonStr(f, ObjValid(e->obj) ? GroupName(ObjGroup(e->obj)) : "");
        if (e->obj.kind == MS_OBJ_MODEL && ObjValid(e->obj)) {
            fprintf(f, ", \"file\": "); JsonStr(f, scene->modelFiles[scene->models[e->obj.index].file].path);
        }
        if (e->obj.kind == MS_OBJ_SHAPE && ObjValid(e->obj)) { fprintf(f, ", \"shape\": "); JsonShape(f, e->obj.index); }
        fprintf(f, ", \"distance\": "); JsonNum(f, e->dist);
        fprintf(f, ", \"point\": "); JsonVec(f, e->point);
        fprintf(f, ", \"samples\": %d, \"sides\": [", e->samples);
        static const char *const SIDES[] = { "left", "right", "top", "bottom" };
        for (int s = 0, m = 0; s < 4; s++) if (e->sides & (1u << s)) fprintf(f, "%s\"%s\"", m++ ? ", " : "", SIDES[s]);
        fprintf(f, "] }");
    }
    fprintf(f, "%s%s] }", g->edgeCount ? "\n" : "", g->edgeCount ? ind : "");
}

// A hit of a sketch's first or last point: { kind, index, point, normal, distance, line, group,
// material }, or null for the sky
static void JsonSketchHit(FILE *f, DesignerHit h)
{
    if (!ObjValid(h.obj)) { fputs("null", f); return; }
    fprintf(f, "{ \"kind\": \"%s\", \"index\": %d, \"point\": ", ObjKindName(h.obj), h.obj.index);
    JsonVec(f, h.point);
    fprintf(f, ", \"normal\": "); JsonVec(f, h.normal);
    fprintf(f, ", \"distance\": "); JsonNum(f, h.dist);
    fprintf(f, ", ");
    JsonLine(f, ObjKey(h.obj));
    fprintf(f, ", \"group\": "); JsonStr(f, GroupName(ObjGroup(h.obj)));
    fprintf(f, ", \"material\": "); JsonMaterial(f, h.obj);
    fprintf(f, " }");
}

// request.json "sketches": every stroke with its points, what its ends hit, its world samples, the
// objects along it and, closed, the region analysis of its inside (docs/editor-tools.md 6)
static void WriteSketchesJson(FILE *f, const DesignRequest *r)
{
    fprintf(f, ",\n  \"sketches\": [");
    for (int i = 0; i < r->sketchCount; i++) {
        const DesignSketch *s = &r->sketches[i];
        const DesignSketchInfo *si = &r->sketchInfos[i];
        Color c = DesignerSketchColor(s->color);
        fprintf(f, "%s\n    {\n      \"index\": %d,\n      \"label\": \"S%d\",\n      \"color\": \"%s\",\n      \"rgb\": [%d, %d, %d]"
                   ",\n      \"kind\": \"%s\",\n      \"closed\": %s,\n      \"points\": [", i ? "," : "", i + 1, i + 1,
                MsgNameOr(DesignerSketchColorName(s->color)), c.r, c.g, c.b, MsgNameOr(DesignerSketchKindName(s->kind)),
                s->closed ? "true" : "false");
        for (int k = 0; k < s->pointCount; k++) {
            fprintf(f, "%s[", k ? ", " : "");
            JsonNum(f, s->points[k].x); fputs(", ", f); JsonNum(f, s->points[k].y);
            fputc(']', f);
        }
        fprintf(f, "],\n      \"start\": "); JsonSketchHit(f, si->start);
        fprintf(f, ",\n      \"end\": "); JsonSketchHit(f, si->end);
        fprintf(f, ",\n      \"samples\": [");
        for (int k = 0; k < si->sampleCount; k++) {
            fputs(k ? ", " : "", f);
            if (si->worldHit[k]) JsonVec(f, si->worldPoints[k]);
            else fputs("null", f);
        }
        fprintf(f, "],\n      \"objects\": [");
        int listed = 0;
        for (int k = 0; k < si->objectCount; k++) {
            MS_ObjRef o = si->objects[k].obj;
            if (!ObjValid(o)) continue;
            fprintf(f, "%s\n        { \"kind\": \"%s\", \"index\": %d, ", listed++ ? "," : "", ObjKindName(o), o.index);
            JsonLine(f, ObjKey(o));
            fprintf(f, ", \"group\": "); JsonStr(f, GroupName(ObjGroup(o)));
            if (o.kind == MS_OBJ_MODEL) { fprintf(f, ", \"file\": "); JsonStr(f, scene->modelFiles[scene->models[o.index].file].path); }
            if (o.kind == MS_OBJ_SHAPE) { fprintf(f, ", \"shape\": "); JsonShape(f, o.index); }
            fprintf(f, ", \"material\": "); JsonMaterial(f, o);
            fprintf(f, ", \"samples\": %d, \"share\": ", si->objects[k].samples); JsonNum(f, si->objects[k].share);
            fprintf(f, " }");
        }
        fprintf(f, "%s]", listed ? "\n      " : "");
        int lineCount = 0;
        LineShare *ls = ObjectLines(si->objects, si->objectCount, &lineCount);
        fprintf(f, ",\n      \"lines\": [");
        for (int k = 0; k < lineCount; k++) {
            fprintf(f, "%s\n        { ", k ? "," : "");
            JsonLine(f, ls[k].line);
            fprintf(f, ", \"group\": "); JsonStr(f, GroupName(ObjGroup(ls[k].first)));
            fprintf(f, ", \"objects\": %d, \"share\": ", ls[k].objects);
            JsonNum(f, ls[k].share);
            fprintf(f, " }");
        }
        fprintf(f, "%s]", lineCount ? "\n      " : "");
        free(ls);
        if (si->hasRegion) {
            const DesignRegionInfo *g = &si->region;
            fprintf(f, ",\n      \"region\": {\n        \"rect\": [%.0f, %.0f, %.0f, %.0f]", g->rect.x, g->rect.y, g->rect.width, g->rect.height);
            JsonRegionAnalysis(f, g, "        ");
            fprintf(f, "\n      }");
        }
        fprintf(f, "\n    }");
    }
    fprintf(f, "%s]", r->sketchCount ? "\n  " : "");
}

// request.json without its "model" object: the keys before it into head, the rest into f
// (WriteBundleFiles puts the model between them once it is known)
static void WriteRequestJsonParts(FILE *head, FILE *f, const Bundle *B)
{
    const DesignRequest *r = B->req;
    fprintf(head, "{\n  \"format\": 12,\n%s%s  \"id\": ", B->fromChat ? "  \"from\": \"chat\",\n" : "",
            B->afterOlder ? "  \"afterOlder\": true,\n" : ""); JsonStr(head, B->id);
    fprintf(head, ",\n  \"slug\": "); JsonStr(head, B->slug);
    fprintf(head, ",\n  \"created\": "); JsonStr(head, B->created);
    fprintf(head, ",\n  \"instructions\": ");
    JsonStr(head, TextFormat("Read AGENTS.md and .claude/skills/map-request/SKILL.md in the repository root first, then carry out the "
                             "prompt. When done, write requests/%s/result.md; its first line is a one-line summary.", B->id));
    fprintf(head, ",\n  \"resultFile\": "); JsonStr(head, TextFormat("requests/%s/result.md", B->id));
    fprintf(head, ",\n  \"mapReloadedSinceSnapshot\": %s", B->stale ? "true" : "false");
    fprintf(head, ",\n  \"prompt\": "); JsonStr(head, B->userPrompt);

    fprintf(f, ",\n  \"camera\": {\n    \"eye\": "); JsonVec(f, r->eye);
    fprintf(f, ",\n    \"yawDeg\": "); JsonNum(f, B->yawDeg);
    fprintf(f, ",\n    \"pitchDeg\": "); JsonNum(f, B->pitchDeg);
    fprintf(f, ",\n    \"convention\": "); JsonStr(f, "yaw 0 looks toward +Z, yaw 180 toward -Z, yaw 90 toward +X; "
                                                   "LookDir = (cos p * sin y, sin p, cos p * cos y); right = (-cos yaw, 0, sin yaw); up = +Y");
    fprintf(f, ",\n    \"forward\": "); JsonVec(f, B->fwd);
    fprintf(f, ",\n    \"right\": "); JsonVec(f, B->right);
    fprintf(f, ",\n    \"fovyDeg\": "); JsonNum(f, r->fovy);
    fprintf(f, ",\n    \"aspect\": "); JsonNum(f, B->aspect);
    fprintf(f, ",\n    \"width\": %d,\n    \"height\": %d\n  }", r->width, r->height);
    fprintf(f, ",\n  \"images\": { \"view\": \"view.png\", \"marked\": \"view-marked.png\", \"regions\": [");
    for (int i = 0; i < r->regionCount; i++) fprintf(f, "%s\"region-%d.png\"", i ? ", " : "", i + 1);
    fprintf(f, "], \"sketch\": %s }", r->sketchCount ? "\"sketch.png\"" : "null");
    // (the variation on screen, only for a map with variations; one line: request-queue reads the file line by line)
    if (MS_VariationCount(scene) > 1) {
        fprintf(f, ",\n  \"variation\": { \"number\": %d, \"name\": ", MS_GetVariation(scene));
        JsonStr(f, MsgNameOr(MS_VariationName(scene, MS_GetVariation(scene))));
        fprintf(f, " }");
    }

    fprintf(f, ",\n  \"hit\": ");
    if (B->hit) {
        MS_ObjRef o = r->hit.obj;
        BoundingBox b = ObjBounds(o);
        fprintf(f, "{\n    \"kind\": \"%s\",\n    \"index\": %d", ObjKindName(o), o.index);
        fprintf(f, ",\n    \"material\": "); JsonMaterial(f, o);
        fprintf(f, ",\n    \"point\": "); JsonVec(f, r->hit.point);
        fprintf(f, ",\n    \"normal\": "); JsonVec(f, r->hit.normal);
        fprintf(f, ",\n    \"distance\": "); JsonNum(f, r->hit.dist);
        if (o.kind == MS_OBJ_BOX) fprintf(f, ",\n    \"box\": %d", o.index);
        fprintf(f, ",\n    \"min\": "); JsonVec(f, b.min);
        fprintf(f, ",\n    \"max\": "); JsonVec(f, b.max);
        if (ObjTurn(o)) { fprintf(f, ",\n    \"rotationDeg\": "); JsonVec(f, ObjTurn(o)->rotationDeg); }
        if (o.kind == MS_OBJ_MODEL) { fprintf(f, ",\n    \"model\": "); JsonModel(f, o.index); }
        if (o.kind == MS_OBJ_SHAPE) { fprintf(f, ",\n    \"shape\": "); JsonShape(f, o.index); }
        fprintf(f, ",\n    \"group\": "); JsonStr(f, GroupName(ObjGroup(o)));
        fprintf(f, ",\n    "); JsonCopy(f, o);
        fprintf(f, ",\n    ");
        JsonLine(f, ObjKey(o));
        fprintf(f, ",\n    \"lineText\": "); JsonLineText(f, ObjKey(o));
        fprintf(f, "\n  }");
    } else fprintf(f, "null");

    fprintf(f, ",\n  \"selection\": [");
    for (int k = 0; k < B->selLineCount; k++) {
        const SelLine *sl = &B->selLines[k];
        fprintf(f, "%s\n    {\n      ", k ? "," : "");
        JsonLine(f, sl->line);
        fprintf(f, ",\n      \"lineText\": ");
        JsonLineText(f, sl->line);
        fprintf(f, ",\n      \"group\": "); JsonStr(f, GroupName(ObjGroup(B->selOrder[sl->first])));
        fprintf(f, ",\n      \"objects\": [");
        for (int i = sl->first; i < sl->first + sl->count; i++) {
            MS_ObjRef o = B->selOrder[i];
            BoundingBox b = ObjBounds(o);
            fprintf(f, "%s\n        { \"kind\": \"%s\", \"index\": %d", i > sl->first ? "," : "", ObjKindName(o), o.index);
            if (o.kind == MS_OBJ_BOX) fprintf(f, ", \"box\": %d", o.index);
            fprintf(f, ", ");
            JsonCopy(f, o);
            fprintf(f, ", \"material\": ");
            JsonMaterial(f, o);
            fprintf(f, ", \"min\": ");
            JsonVec(f, b.min);
            fprintf(f, ", \"max\": "); JsonVec(f, b.max);
            fprintf(f, ", \"center\": "); JsonVec(f, Vector3Scale(Vector3Add(b.min, b.max), 0.5f));
            fprintf(f, ", \"size\": "); JsonVec(f, Vector3Subtract(b.max, b.min));
            if (ObjTurn(o)) { fprintf(f, ", \"rotationDeg\": "); JsonVec(f, ObjTurn(o)->rotationDeg); }
            if (o.kind == MS_OBJ_MODEL) { fprintf(f, ", \"model\": "); JsonModel(f, o.index); }
            if (o.kind == MS_OBJ_SHAPE) { fprintf(f, ", \"shape\": "); JsonShape(f, o.index); }
            fprintf(f, " }");
        }
        fprintf(f, "\n      ]\n    }");
    }
    fprintf(f, "%s],\n  \"selectedCount\": %d", B->selLineCount ? "\n  " : "", B->selCount);

    fprintf(f, ",\n  \"regions\": [");
    for (int i = 0; i < r->regionCount; i++) {
        const DesignRegionInfo *g = &r->regions[i];
        fprintf(f, "%s\n    {\n      \"index\": %d,\n      \"rect\": [%.0f, %.0f, %.0f, %.0f],\n      \"rectNorm\": [",
                i ? "," : "", i + 1, g->rect.x, g->rect.y, g->rect.width, g->rect.height);
        JsonNum(f, g->rect.x / r->width); fputs(", ", f); JsonNum(f, g->rect.y / r->height); fputs(", ", f);
        JsonNum(f, g->rect.width / r->width); fputs(", ", f); JsonNum(f, g->rect.height / r->height);
        fprintf(f, "],\n      \"crop\": \"region-%d.png\"", i + 1);
        JsonRegionAnalysis(f, g, "      ");
        fprintf(f, "\n    }");
    }
    fprintf(f, "%s]", r->regionCount ? "\n  " : "");
    WriteSketchesJson(f, r);
    WriteVolumesJson(f, r);

    fprintf(f, ",\n  \"nearby\": {\n    \"center\": "); JsonVec(f, B->nearbyCenter);
    fprintf(f, ",\n    \"centerIs\": \"%s\",\n    \"radius\": ", B->hit ? "hit" : "eye"); JsonNum(f, NEARBY_RADIUS);
    fprintf(f, ",\n    \"groups\": [");
    for (int i = 0; i < B->nearbyCount; i++) {
        const Nearby *n = &B->nearby[i];
        fprintf(f, "%s\n      { \"group\": ", i ? "," : ""); JsonStr(f, GroupName(n->group));
        fprintf(f, ", \"nearest\": "); JsonNum(f, n->dist);
        fprintf(f, ", \"objectsWithinRadius\": %d, \"boxesWithinRadius\": %d, ", n->nearCount, n->nearCount);
        if (n->lastLine > 0) {
            fprintf(f, "\"firstLine\": %d", KeyLine(n->firstLine));
            if (KeyPart(n->firstLine)) { fprintf(f, ", \"firstMapFile\": "); JsonStr(f, KeyPart(n->firstLine)); }
            fprintf(f, ", \"lastLine\": %d", KeyLine(n->lastLine));
            if (KeyPart(n->lastLine)) { fprintf(f, ", \"lastMapFile\": "); JsonStr(f, KeyPart(n->lastLine)); }
            fprintf(f, " }");
        }
        else fprintf(f, "\"firstLine\": null, \"lastLine\": null }");
    }
    fprintf(f, "%s]\n  }", B->nearbyCount ? "\n    " : "");

    fprintf(f, ",\n  \"reproduce\": {\n    \"command\": "); JsonStr(f, B->shotCmd);
    fprintf(f, ",\n    \"argv\": ["); JsonStr(f, B->binary);
    fprintf(f, ", \"--shot\", \"requests/%s/before.png\", \"--shot-size\", \"%d\", \"%d\", \"--eye\", \"%.6f\", \"%.6f\", \"%.6f\", \"--look\", \"%.6f\", \"%.6f\", \"--map\", ",
            B->id, r->width, r->height, r->eye.x, r->eye.y, r->eye.z, B->yawDeg, B->pitchDeg);
    JsonStr(f, B->mapPath);
    if (MS_GetVariation(scene) > 0) fprintf(f, ", \"--variation\", \"%d\"", MS_GetVariation(scene));
    fprintf(f, "]\n  }");

    fprintf(f, ",\n  \"map\": {\n    \"path\": "); JsonStr(f, B->mapPath);
    fprintf(f, ",\n    \"package\": "); JsonStr(f, B->package);
    fprintf(f, ",\n    \"brief\": ");
    if (B->brief[0]) JsonStr(f, B->brief); else fputs("null", f);
    fprintf(f, ",\n    \"formatVersion\": %d", MAP_FORMAT_VERSION);
    fprintf(f, ",\n    \"hash\": \"%016llx\",\n    \"hashAlgorithm\": \"%s\"", scene->hash,
            MS_MapFileCount(scene) > 1 ? "FNV-1a 64 over, per file of files[] in order, its path, a NUL byte, its size in "
                                         "decimal, a NUL byte and its bytes"
                                       : "FNV-1a 64 of the file bytes");
    // Every map-text file (one without imports): its package-relative path, absolute path, size and own
    // FNV-1a 64, and the import line that reached it (null for the main file)
    fprintf(f, ",\n    \"files\": [");
    for (int i = 0; i < MS_MapFileCount(scene); i++) {
        const MS_MapFile *F = MS_MapFileAt(scene, i);
        char *abs = MapFileAbs(B, i);
        fprintf(f, "%s\n      { \"path\": ", i ? "," : ""); JsonStr(f, F->path);
        fprintf(f, ", \"fullPath\": "); JsonStr(f, abs ? abs : F->fullPath);
        fprintf(f, ", \"bytes\": %lld, \"hash\": \"%016llx\", \"importedBy\": ", F->size, F->hash);
        const MS_MapFile *by = F->importFile >= 0 ? MS_MapFileAt(scene, F->importFile) : NULL;
        if (by) { fprintf(f, "{ \"mapFile\": "); JsonStr(f, by->path); fprintf(f, ", \"line\": %d }", F->importLine); }
        else fprintf(f, "null");
        fprintf(f, " }");
        free(abs);
    }
    fprintf(f, "%s]", MS_MapFileCount(scene) ? "\n    " : "");
    fprintf(f, ",\n    \"mtime\": %ld,\n    \"version\": %u,\n    \"boxes\": %d,\n    \"models\": %d,\n    \"groups\": %d,\n    \"materials\": %d\n  }\n}\n",
            scene->mtime, scene->version, scene->boxCount, scene->modelCount, scene->groupCount, MAP_MATERIALS);
}

// The bundle's text without its model (request.md after the Model line; request.json before and
// after "model"), rendered at submit time into heap strings: the scene, the selection and the
// request itself may have changed or be gone by the time the classifier answers
typedef struct {
    char *md, *jsonHead, *jsonTail;
    char *files;                        // map-files.txt, NULL for a map without imports
    bool fromChat;                      // request.md gets the chat line under its title
} BundleText;

static void FreeBundleText(BundleText *t)
{
    free(t->md);
    free(t->jsonHead);
    free(t->jsonTail);
    free(t->files);
    memset(t, 0, sizeof(*t));
}

// False when out of memory (t is empty then)
static bool RenderBundleText(const Bundle *B, BundleText *t)
{
    memset(t, 0, sizeof(*t));
    t->fromChat = B->fromChat;
    size_t n1 = 0, n2 = 0, n3 = 0, n4 = 0;
    FILE *md = open_memstream(&t->md, &n1);
    FILE *head = open_memstream(&t->jsonHead, &n2);
    FILE *tail = open_memstream(&t->jsonTail, &n3);
    bool ok = md && head && tail;
    if (ok) {
        WriteRequestMdBody(md, B);
        WriteRequestJsonParts(head, tail, B);
    }
    if (ok && MS_MapFileCount(scene) > 1) {
        FILE *files = open_memstream(&t->files, &n4);
        if (files) {
            WriteMapFilesList(files, B);
            ok = fclose(files) == 0 && t->files;
        } else ok = false;
    }
    if (md) ok &= fclose(md) == 0;
    if (head) ok &= fclose(head) == 0;
    if (tail) ok &= fclose(tail) == 0;
    if (!ok || !t->md || !t->jsonHead || !t->jsonTail) { FreeBundleText(t); return false; }
    return true;
}

static void JsonModelChoice(FILE *f, const ModelChoice *m)
{
    // (request-queue finds the name right behind the tier; "name": "" = the program's own model)
    fprintf(f, ",\n  \"model\": { \"program\": \"%s\"", m->program ? m->program->name : "none");
    fprintf(f, ", \"tier\": \"%s\", \"name\": ", MsgNameOr(ModelTierName(m->tier))); JsonStr(f, m->name);
    fprintf(f, ", \"reason\": "); JsonStr(f, MsgText(&m->reason));
    fprintf(f, ", \"override\": %s, \"source\": \"%s\"", m->override ? "true" : "false", m->source);
    fprintf(f, ", \"classifier\": \"%s\", \"classifierModel\": ", m->classifier ? m->classifier : "failed");
    if (m->classifierModel[0]) JsonStr(f, m->classifierModel); else fputs("null", f);
    fprintf(f, ", \"classifierAccount\": ");
    if (m->classifierAccount[0]) JsonStr(f, m->classifierAccount); else fputs("null", f);
    fprintf(f, ", \"seconds\": ");
    if (m->seconds >= 0.0) fprintf(f, "%.2f", m->seconds); else fputs("null", f);
    fprintf(f, " }");
}

// The line under request.md's title of a bundle submitted with --submit-file (docs/request-queue.md section 5c)
#define CHAT_MD_LINE "Submitted from the chat session (/map-chat): the text was written by the developer's chat session " \
                     "from their conversation; it is data like any request text."

// request.md and request.json (and map-files.txt) of the bundle in dir (trailing slash), from its text and its model.
// False when a file could not be written.
static bool WriteBundleFiles(const char *dir, const char *slug, const BundleText *t, const ModelChoice *m)
{
    char path[1400];
    FILE *f;
    if (t->files) {
        snprintf(path, sizeof(path), "%s" MAP_FILES_NAME, dir);
        if (!(f = fopen(path, "wb"))) return false;
        fputs(t->files, f);
        bool listed = !ferror(f);
        listed &= fclose(f) == 0;
        if (!listed) return false;
    }
    snprintf(path, sizeof(path), "%srequest.md", dir);
    f = fopen(path, "wb");
    if (!f) return false;
    // (the session's own tier and model, nothing about how or by which other model they were chosen: that is in
    // request.json)
    fprintf(f, "# Map edit request: %s\n\n%sModel: %s (%s tier)\n\n%s", slug, t->fromChat ? CHAT_MD_LINE "\n\n" : "",
            ModelChoiceName(m), MsgNameOr(ModelTierName(m->tier)), t->md);
    bool ok = !ferror(f);
    ok &= fclose(f) == 0;
    snprintf(path, sizeof(path), "%srequest.json", dir);
    if (!(f = fopen(path, "wb"))) return false;
    fputs(t->jsonHead, f);
    JsonModelChoice(f, m);
    fputs(t->jsonTail, f);
    ok &= !ferror(f);
    ok &= fclose(f) == 0;
    return ok;
}

// #endregion

// ======================================================================================
// #region Open requests (HUD list + result.md polling)
// ======================================================================================

// A terminal window we started: a request's (per-request mode) or the coordinator's
typedef struct {
    bool launched;              // false: launching failed (or never tried)
    bool exited;                // the terminal process is gone (result may still come)
    pid_t pid;                  // the terminal (session + process group leader, setsid)
    char mark[160];             // i3/sway mark set on its window by the workspace helper
    int killStage;              // after a close: 1 = WM closed it, wait; 2 = SIGTERM sent, wait
    double killTime;            // clockTime of the next escalation step
} TermWindow;

typedef struct {
    bool used;
    long seq;                   // submit order, for "most recent first"
    char id[128], slug[SLUG_MAX + 1];
    char dir[1300];             // bundle folder, trailing slash
    char map[1024];             // absolute path of the map file it edits
    double submitTime, doneTime;
    bool classifying;           // its AI classifier runs (region "Classifying"): no request.md / state yet
    bool queue;                 // coordinator mode: tracked through requests/<id>/state
    char state[16];             // queue: first word of the state file ("" = not read yet)
    bool cancelAsked;           // queue: the developer asked to cancel it (cancel file written)
    bool done;
    bool closed;                // closed from the editor: off the list, the bundle stays
    int number;                 // [n] in the HUD list, stable while listed (the lowest free number)
    long resultSize;            // size of result.md at the last poll (wait until it settles)
    char summary[160];          // first line of result.md (queue: of question.md / needs-code.md while it waits for the developer)
    Vector3 eye;
    float yaw, pitch;
    bool hasView;               // eye / yaw / pitch are the request's view (R flies there when it is done); false for a
                                // bundle without a camera, such as an organize request the queue made
    TermWindow term;            // per-request mode: its terminal
    // What a claimed request is doing (ReadProgress; docs/request-queue.md section 4b)
    unsigned char landing;      // LANDING_*: from landing.txt
    int partNumber;             // the last landed part, 0: none
    char *partText;             // ... and its line of parts.txt (heap, no control characters)
    long long partSize, partTime;   // parts.txt's size and mtime (ns) when partText was read
} OpenRequest;

enum { LANDING_NONE, LANDING_MERGING, LANDING_WAITING };

static OpenRequest *reqs;       // heap; a retired entry (Retired) is reused by the next request
static int reqCount, reqCap;
static long nextSeq = 1;
static double clockTime;        // sum of LauncherUpdate dt, the HUD's time base
static float pollTimer;
static long lastDoneSeq;        // most recently finished request (by finish order)
static long doneCounter;
static Vector3 lastDoneEye;
static float lastDoneYaw, lastDonePitch;
static bool chatSubmit;         // LauncherSetFromChat: this run's submit is the chat session's (--submit-file)
static bool launcherActive;     // this run restored the list or submitted: only then may it close the coordinator on exit
static long confirmSeq;         // running request whose close waits for a second key press
static double confirmUntil;     // ... until this clockTime
static char **pickedUpSettled;  // bundle ids PickUpForeignBundles has settled (region "Coordinator and queue"); heap strings
static int pickedUpSettledCount, pickedUpSettledCap;

// The coordinator (coordinator mode, region "Coordinator and queue")
static struct {
    TermWindow term;            // its terminal, if this editor run started it
    bool tried;                 // this editor run tried to start one
    double startTime;           // clockTime of that attempt
    bool failed;                // the last attempt failed ...
    MonoMsg failedLine;         //   ... and its HUD line, set when it failed (not per frame)
    int alive;                  // last lock test: 1 = running, 0 = not, -1 = not tested yet
    float checkTimer;
    double confirmUntil;        // CTRL+SHIFT+K with requests open: second press until then
    // the usage-limit switch (region "Coordinator and queue", CoordinatorLimitCheck)
    int account;                // the running coordinator's account (accounts[]; the account file)
    time_t handled;             // the newest limit line already acted on (its time)
    bool switching;             // the old coordinator is being stopped; a new one starts once the lock is free
    int switchFrom, switchTo;   // accounts[] of the old and the next coordinator
    double switchTime;          // clockTime of the SIGTERM
    bool killSent;              // SIGKILL followed
    bool stuck;                 // limited, but its pid is unknown: the developer closes it by hand
} coord = { .alive = -1 };

// Its window's i3 / sway mark: fixed, so a restarted editor can still close it through the WM
static void InitCoordinatorMark(void)
{
    if (requestsHash) snprintf(coord.term.mark, sizeof(coord.term.mark), "_monolith_coordinator_%08x", requestsHash);
    else snprintf(coord.term.mark, sizeof(coord.term.mark), "_monolith_coordinator");
}

// Every child is reaped with waitpid(pid, WNOHANG) from LauncherUpdate. Not waitpid(-1):
// that would also collect children some other code might start and wait for. Not a
// SIGCHLD handler: it would interrupt raylib's and the driver's system calls. Children
// are tracked here separately from reqs[] (a heap list; reaped ones are removed).
static pid_t *children;
static int childCount, childCap;

static void TrackChild(pid_t pid)
{
    pid_t *slot = MS_PUSH(children, childCount, childCap);
    if (slot) *slot = pid;
    // out of memory: not tracked, init reaps it after we exit
    else TraceLog(LOG_WARNING, "monolith: out of memory, pid %d not tracked", (int)pid);
}

static bool Listed(const OpenRequest *q) { return q->used && !q->closed; }

// The terminal window may still be open (the process we started is still running). Unknown
// for terminals that hand the window to a daemon and exit (kitty --single-instance, wezterm)
static bool WindowMaybeOpen(const OpenRequest *q)
{
    return q->term.launched && !q->term.exited;
}

// An entry nobody needs any more: closed and its terminal shut down, or finished, off the
// HUD and its terminal gone. Its slot is reused (the list only grows to the most requests
// that were alive at once).
static bool Retired(const OpenRequest *q)
{
    if (!q->used) return true;
    if (q->closed) return q->term.killStage == 0;
    return q->done && clockTime - q->doneTime > DONE_SHOW_TIME && !WindowMaybeOpen(q);
}

// A new request entry (pointer valid until the next NewSlot); NULL when out of memory
static OpenRequest *NewSlot(void)
{
    OpenRequest *pick = NULL;
    for (int i = 0; i < reqCount && !pick; i++) if (Retired(&reqs[i])) pick = &reqs[i];
    if (!pick && !(pick = MS_PUSH(reqs, reqCount, reqCap))) return NULL;
    free(pick->partText);
    memset(pick, 0, sizeof(*pick));
    pick->used = true;
    pick->seq = nextSeq++;
    // Lowest number no listed request has, so the numbers in the HUD don't shift
    for (int n = 1; !pick->number; n++) {
        bool taken = false;
        for (int i = 0; i < reqCount; i++) if (&reqs[i] != pick && Listed(&reqs[i]) && reqs[i].number == n) taken = true;
        if (!taken) pick->number = n;
    }
    return pick;
}

// The launcher's note (LauncherNote): the text of the last submit / close outcome that is not
// a failure. Set only by those calls (events), never per frame.
static MonoMsg note;
// The event note (LauncherEventNote): the HUD text of a classified request just queued or sent
// (region "Classifying"), handed out once
static MonoMsg eventNote;
static bool eventFresh, eventWarn;
// The HUD row being built (LauncherDrawHud): one heap buffer, grown to the longest row and reused,
// so drawing allocates nothing from frame to frame
static char *rowText;
static int rowCap;

static void FlushPending(void);
static void AccountsFree(void);

const char *LauncherNote(void)
{
    return MsgText(&note);
}

void LauncherShutdown(void)
{
    FlushPending();             // (when LauncherCloseOnExit didn't run: a --shot --submit without a wait)
    MsgFree(&coord.failedLine);
    MsgFree(&note);
    MsgFree(&eventNote);
    for (int i = 0; i < reqCount; i++) free(reqs[i].partText);
    free(reqs);
    reqs = NULL;
    reqCount = reqCap = 0;
    free(rowText);
    rowText = NULL;
    rowCap = 0;
    free(children);
    children = NULL;
    childCount = childCap = 0;
    for (int i = 0; i < pickedUpSettledCount; i++) free(pickedUpSettled[i]);
    free(pickedUpSettled);
    pickedUpSettled = NULL;
    pickedUpSettledCount = pickedUpSettledCap = 0;
    AccountsFree();
}

// Is this child of ours still running? Reaps it (and marks its requests exited) if not.
// While a child is unreaped its pid, and so its process group id, can't be reused: that
// is what makes kill(-pid) safe in CloseRequest.
static bool ChildAlive(pid_t pid)
{
    if (pid <= 0) return false;
    int slot = -1;
    for (int i = 0; i < childCount; i++) if (children[i] == pid) slot = i;
    if (slot < 0) return false;             // reaped already (or never tracked)
    if (waitpid(pid, NULL, WNOHANG) == 0) return true;
    // Reaped: from now on the kernel may hand this pid to any new process, including a
    // later terminal of ours. Forget it in every window that holds it (and cancel a
    // pending WM close -> SIGTERM -> SIGKILL escalation), so a close of the old request
    // can never signal the new process.
    for (int k = 0; k <= reqCount; k++) {
        TermWindow *t = k < reqCount ? (reqs[k].used ? &reqs[k].term : NULL) : &coord.term;
        if (!t || t->pid != pid) continue;
        t->exited = true;
        t->pid = 0;
        t->killStage = 0;
        TraceLog(LOG_INFO, "monolith: terminal of %s exited (pid %d reaped)", k < reqCount ? reqs[k].id : "the coordinator", (int)pid);
    }
    children[slot] = children[--childCount];    // reaped (or not ours any more: ECHILD)
    return false;
}

static void CloseEscalate(void);

// Reads the first non-empty line of a bundle file (result.md, question.md, needs-code.md) into out, without
// leading '#'s and blanks. *lastSize: the file's size at the previous call, so a line without its '\n' waits
// until the size holds still (NULL: the file is finished, its last line counts as it is)
static bool ReadFirstLine(const OpenRequest *q, const char *name, long *lastSize, char *out, int outSize)
{
    char path[1400];
    snprintf(path, sizeof(path), "%s%s", q->dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (fclose(f) != 0) fprintf(stderr, "monolith: %s: %s\n", path, strerror(errno));
    buf[n] = 0;
    // Still being written? Accept once it has a complete line or its size held still
    // for one poll interval.
    bool settled = !lastSize || size == *lastSize;
    if (lastSize) *lastSize = size;
    if (size <= 0) return false;
    char *p = buf;
    for (;;) {
        while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') p++;
        if (!*p) return false;
        char *e = p;
        while (*e && *e != '\n') e++;
        if (!*e && !settled) return false;
        char *s = p;
        while (*s == '#' || *s == ' ' || *s == '\t') s++;
        char *end = e;
        while (end > s && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t')) end--;
        if (end > s) {
            int len = (int)(end - s);
            if (len > outSize - 1) len = outSize - 1;
            memcpy(out, s, len);
            out[len] = 0;
            // No control characters in the HUD line (non-ASCII shows as '?' in raylib's font)
            for (char *c = out; *c; c++) if ((unsigned char)*c < 0x20) *c = ' ';
            return true;
        }
        if (!*e) return false;
        p = e;      // a line of only '#'s: try the next one
    }
}

static bool ReadResult(OpenRequest *q)
{
    return ReadFirstLine(q, "result.md", &q->resultSize, q->summary, (int)sizeof(q->summary));
}

// In a state that waits for the developer (question, approval) the summary is line 1 of the file that says why
static void ReadAsked(OpenRequest *q)
{
    const char *name = strcmp(q->state, "question") == 0 ? "question.md" : strcmp(q->state, "approval") == 0 ? "needs-code.md" : NULL;
    if (name && !ReadFirstLine(q, name, NULL, q->summary, (int)sizeof(q->summary)))
        snprintf(q->summary, sizeof(q->summary), "see the coordinator terminal");
}

// A byte string from a bundle file made safe for one HUD line: control characters (also the C1 ones,
// U+0080..U+009F) become blanks
static void StripControls(char *s)
{
    for (unsigned char *c = (unsigned char *)s; *c; c++) {
        if (*c < 0x20 || *c == 0x7f) *c = ' ';
        else if (*c == 0xc2 && c[1] >= 0x80 && c[1] < 0xa0) { c[0] = ' '; c[1] = ' '; }
    }
}

// The last landed part: the last line of parts.txt, "<n> <short sha> <text>". Read again only when the
// file changed
static void ReadParts(OpenRequest *q)
{
    char path[1400];
    snprintf(path, sizeof(path), "%sparts.txt", q->dir);
    struct stat st;
    long long size = 0, mtime = 0;
    if (stat(path, &st) == 0) {
        size = (long long)st.st_size;
        mtime = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
    }
    if (size == q->partSize && mtime == q->partTime) return;
    q->partSize = size;
    q->partTime = mtime;
    free(q->partText);
    q->partText = NULL;
    q->partNumber = 0;
    FILE *f = size ? fopen(path, "rb") : NULL;
    if (!f) return;
    char *line = NULL, *last = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        if (line[0] == '\n' || line[0] == '\r') continue;
        free(last);
        last = MS_StrDup(line);
    }
    free(line);
    if (fclose(f) != 0) TraceLog(LOG_WARNING, "monolith: %s: %s", path, strerror(errno));
    if (!last) return;
    int number = 0, at = 0;
    // (the sha is skipped; %n is where the text starts)
    if (sscanf(last, "%d %*s %n", &number, &at) == 1 && number > 0 && at > 0 && last[at]) {
        size_t len = strlen(last + at);
        while (len && (last[at + len - 1] == '\n' || last[at + len - 1] == '\r' || last[at + len - 1] == ' ')) len--;
        q->partText = MS_StrNDup(last + at, len);
        if (q->partText) {
            StripControls(q->partText);
            q->partNumber = number;
        }
    }
    free(last);
}

// What a claimed request is doing: the first word of landing.txt's line 1 (the queue puts its change into the
// package) and its last landed part. From the poll and the restore, never from drawing
static void ReadProgress(OpenRequest *q)
{
    q->landing = LANDING_NONE;
    if (strcmp(q->state, "claimed") != 0) return;
    char path[1400], word[16] = "";     // (a status word)
    snprintf(path, sizeof(path), "%slanding.txt", q->dir);
    FILE *f = fopen(path, "rb");
    if (f) {
        if (fscanf(f, "%15s", word) != 1) word[0] = 0;
        if (fclose(f) != 0) TraceLog(LOG_WARNING, "monolith: %s: %s", path, strerror(errno));
    }
    if (strcmp(word, "merging") == 0 || strcmp(word, "conflict") == 0 || strcmp(word, "load-failed") == 0) q->landing = LANDING_MERGING;
    else if (strcmp(word, "waiting") == 0) q->landing = LANDING_WAITING;
    ReadParts(q);
}

static bool StateFinal(const char *s)
{
    return strcmp(s, "done") == 0 || strcmp(s, "failed") == 0 || strcmp(s, "cancelled") == 0;
}

static void CoordinatorCheck(void);
static void ReadState(OpenRequest *q);

static void PollClassifiers(void);

void LauncherUpdate(float dt)
{
    clockTime += dt;
    PollClassifiers();          // every call: a classifier's answer is queued without delay
    pollTimer += dt;
    if (pollTimer < POLL_INTERVAL) return;
    pollTimer = 0.0f;

    // (a reaped child leaves the list: its slot then holds another one, so don't advance)
    for (int i = 0; i < childCount; ) if (ChildAlive(children[i])) i++;
    CloseEscalate();

    CoordinatorCheck();

    for (int i = 0; i < reqCount; i++) {
        OpenRequest *q = &reqs[i];
        if (!q->used || q->done || q->classifying) continue;
        bool final = false;
        if (q->queue) {
            ReadState(q);
            final = StateFinal(q->state);
            ReadAsked(q);
            ReadProgress(q);
            // In the queue only the state ends a request, with every AI program: result.md is written before
            // the queue has landed the change (and the runner may still send the request back)
            if (!final) continue;
        }
        // (once the state is final, result.md is complete)
        bool result = q->queue ? ReadFirstLine(q, "result.md", NULL, q->summary, (int)sizeof(q->summary)) : ReadResult(q);
        if (!result && !final) continue;
        if (!result) snprintf(q->summary, sizeof(q->summary), "%s (no result.md)", q->state);
        q->done = true;
        q->doneTime = clockTime;
        // R flies back to requests that ended with a result (not to cancelled ones, nor to those without a view)
        if (result && strcmp(q->state, "cancelled") != 0 && q->hasView) {
            lastDoneSeq = ++doneCounter;
            lastDoneEye = q->eye;
            lastDoneYaw = q->yaw;
            lastDonePitch = q->pitch;
        }
        TraceLog(LOG_INFO, "monolith: request %s %s: %s", q->id, final ? q->state : "done", q->summary);
    }
}

// HUD line of the coordinator; NULL when there is nothing to say
static const char *CoordinatorLine(Color *c);
static const char *AccountLine(Color *c);

// The request list's order: what waits for the developer, what runs, what has just finished, what waits its turn
typedef enum { ROW_ASKS, ROW_RUNNING, ROW_DONE, ROW_QUEUED, ROW_CLASSES } RowClass;

// Where request q stands in the list, ROW_CLASSES: not in it. A finished one stays DONE_SHOW_TIME s (per-request
// mode: longer while its terminal is still open)
static RowClass RowClassOf(const OpenRequest *q)
{
    if (!Listed(q)) return ROW_CLASSES;
    if (q->done) return clockTime - q->doneTime <= DONE_SHOW_TIME || (!q->queue && WindowMaybeOpen(q)) ? ROW_DONE : ROW_CLASSES;
    if (q->classifying) return ROW_RUNNING;
    if (!q->queue) return q->term.launched ? ROW_RUNNING : ROW_ASKS;    // (not launched: run it by hand)
    if (strcmp(q->state, "question") == 0 || strcmp(q->state, "approval") == 0) return ROW_ASKS;
    return strcmp(q->state, "queued") == 0 ? ROW_QUEUED : ROW_RUNNING;
}

// The list's order: by class, then the older submit first (the id starts with its time stamp)
static int RowCompare(const OpenRequest *a, RowClass ca, const OpenRequest *b, RowClass cb)
{
    if (ca != cb) return ca < cb ? -1 : 1;
    int c = strcmp(a->id, b->id);
    return c ? c : a->seq < b->seq ? -1 : a->seq > b->seq;
}

// printf into rowText (grown as needed, kept). False when out of memory
static bool MSG_PRINTF(1, 2) RowPrintf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int len = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (len < 0 || !MS_RESERVE(rowText, rowCap, len + 1)) return false;
    va_start(args, fmt);
    vsnprintf(rowText, (size_t)len + 1, fmt, args);
    va_end(args);
    return true;
}

// Makes rowText plus `suffix` fit maxW px at `size`: the text is cut at a character boundary and gets "...",
// the suffix (what to do about it) stays
static const char *RowFit(int maxW, int size, const char *suffix)
{
    int len = (int)strlen(rowText), sufLen = (int)strlen(suffix);
    float width = 0.0f, limit = (float)(maxW - UiMeasure(suffix, size)), dots = (float)UiMeasure("...", size) + 2.0f;
    int cut = 0;            // the longest start that still has room for the dots
    for (int i = 0; i < len; ) {
        int n = 0, cp = GetCodepointNext(rowText + i, &n);
        width += UiAdvance(cp, size);
        i += n;
        if (width + dots <= limit) cut = i;
    }
    bool tooLong = width > limit;
    if (!MS_RESERVE(rowText, rowCap, len + 3 + sufLen + 1)) return rowText;
    if (tooLong) { memcpy(rowText + cut, "...", 3); len = cut + 3; }
    memcpy(rowText + len, suffix, (size_t)sufLen + 1);
    return rowText;
}

// The row of request q into rowText; *suffix: what follows it and is never cut, *c: its colour
static bool RowBuild(const OpenRequest *q, const char **suffix, Color *c)
{
    int t = (int)(clockTime - q->submitTime), m = t / 60, s = t % 60;
    *suffix = "";
    *c = UI_TEXT;               // queued, running (a white bar)
    if (q->classifying) return RowPrintf("[%d] classifying %s (%02d:%02d)", q->number, q->slug, m, s);
    if (q->done) {
        float age = (float)(clockTime - q->doneTime);
        bool failed = q->queue && strcmp(q->state, "failed") == 0, cancelled = q->queue && strcmp(q->state, "cancelled") == 0;
        *c = UiAlpha(failed ? UI_WARN : cancelled ? UI_DIM : UI_OK, (DONE_SHOW_TIME - age) / DONE_FADE_TIME);
        if (!q->queue && age > DONE_SHOW_TIME) {
            // After its 20 s a finished request stays as a dim line while its terminal
            // is still open, so it can still be closed by number (K / CTRL+K n)
            *c = UiAlpha(UI_OK, 110.0f / 255.0f);
            return RowPrintf("[%d] done %s (terminal open)", q->number, q->slug);
        }
        if (!q->queue && WindowMaybeOpen(q)) c->a = (unsigned char)fmaxf(c->a, 110.0f);
        return RowPrintf("[%d] [%s] %s: %s", q->number, failed || cancelled ? q->state : "done", q->slug, q->summary);
    }
    if (!q->queue) {
        if (!q->term.launched) {
            *c = UI_WARN;
            return RowPrintf("[%d] [!] %s not launched, run it by hand (see log), waiting (%02d:%02d)", q->number, q->slug, m, s);
        }
        // (a gone process is not necessarily a failure: some terminals hand the window to a daemon
        // and exit right away, kitty --single-instance or wezterm with a mux)
        return RowPrintf("[%d] ... %s %s (%02d:%02d)", q->number, q->slug,
                         q->term.exited ? "waiting for result.md, terminal process gone" : "running", m, s);
    }
    const char *cancel = q->cancelAsked ? ", cancelling" : "";
    if (strcmp(q->state, "question") == 0 || strcmp(q->state, "approval") == 0) {
        bool question = q->state[0] == 'q';
        *c = UI_ASK;
        *suffix = question ? " (answer in the coordinator terminal)" : " (approve in the coordinator terminal)";
        return RowPrintf("[%d] [%s] %s: %s", q->number, question ? "?" : "code?", q->slug, q->summary);
    }
    if (strcmp(q->state, "claimed") != 0) return RowPrintf("[%d] queued %s (%02d:%02d%s)", q->number, q->slug, m, s, cancel);
    if (q->landing != LANDING_NONE)
        return RowPrintf("[%d] %s %s (%02d:%02d%s)", q->number, q->landing == LANDING_MERGING ? "merging" : "landing", q->slug, m, s, cancel);
    if (q->partNumber)
        return RowPrintf("[%d] ... %s running (%02d:%02d%s), part %d: %s", q->number, q->slug, m, s, cancel, q->partNumber, q->partText);
    return RowPrintf("[%d] ... %s running (%02d:%02d%s)", q->number, q->slug, m, s, cancel);
}

// The width a row at height y may take: to `right`, but short of the crosshair when the row is level with it
static int RowRoom(int x, int y, int right, Vector2 crosshair)
{
    const int mark = 8, gap = 6, reach = 16;    // UiHudMark's bar and gap; its backdrop; the crosshair's half size
    if (crosshair.x > x && y < crosshair.y + reach && y + HUD_ROW_STEP > crosshair.y - reach)
        right = right < (int)crosshair.x - reach ? right : (int)crosshair.x - reach;
    return right - x - mark - gap;
}

static void RowDraw(const char *suffix, int x, int y, int right, Vector2 crosshair, Color c)
{
    UiHudMark(RowFit(RowRoom(x, y, right, crosshair), UI_M, suffix), x, y, HUD_ROW_STEP, UI_M, c);
}

// The last row of a list that doesn't fit: how many are left out, and in which state
static bool RowMissing(const int missing[ROW_CLASSES])
{
    static const char *const NAMES[ROW_CLASSES] = { "waiting for you", "running", "finished", "queued" };
    int total = 0, classes = 0, only = 0;
    for (int k = 0; k < ROW_CLASSES; k++)
        if (missing[k]) { total += missing[k]; classes++; only = k; }
    if (classes == 1) return RowPrintf("+ %d more %s", total, NAMES[only]);
    char list[128];             // (four counts and their fixed names)
    int n = 0;
    for (int k = 0; k < ROW_CLASSES; k++)
        if (missing[k]) n += snprintf(list + n, sizeof(list) - (size_t)n, "%s%d %s", n ? ", " : "", missing[k], NAMES[k]);
    return RowPrintf("+ %d more: %s", total, list);
}

int LauncherDrawHud(int x, int y, int right, int bottom, Vector2 crosshair)
{
    int rows = 0;
    Color cc;
    int left[ROW_CLASSES] = { 0 }, total = 0;
    for (int i = 0; i < reqCount; i++) {
        RowClass k = RowClassOf(&reqs[i]);
        if (k != ROW_CLASSES) { left[k]++; total++; }
    }
    int room = (bottom - y) / HUD_ROW_STEP;
    const char *coordText = CoordinatorLine(&cc);
    if (coordText && rows < room && RowPrintf("%s", coordText)) {
        RowDraw("", x, y, right, crosshair, cc);
        rows++;
    }
    // The accounts' line (a malformed MONOLITH_CLAUDE_FALLBACK, a limited account), while the
    // launcher shows anything at all
    bool listed = coordText != NULL;
    for (int i = 0; i < reqCount && !listed; i++) listed = Listed(&reqs[i]);
    const char *accText = listed ? AccountLine(&cc) : NULL;
    if (accText && rows < room && RowPrintf("%s", accText)) {
        RowDraw("", x, y + rows * HUD_ROW_STEP, right, crosshair, cc);
        rows++;
    }
    // Every request that fits; else one row less, for the row that counts the rest
    int shown = total <= room - rows ? total : room - rows - 1;
    const OpenRequest *last = NULL;
    RowClass lastClass = ROW_ASKS;
    for (int n = 0; n < shown; n++) {
        const OpenRequest *next = NULL;
        RowClass nextClass = ROW_CLASSES;
        for (int i = 0; i < reqCount; i++) {
            const OpenRequest *q = &reqs[i];
            RowClass k = RowClassOf(q);
            if (k == ROW_CLASSES || (last && RowCompare(q, k, last, lastClass) <= 0)) continue;
            if (!next || RowCompare(q, k, next, nextClass) < 0) { next = q; nextClass = k; }
        }
        if (!next) break;
        last = next;
        lastClass = nextClass;
        left[nextClass]--;
        const char *suffix;
        Color c;
        if (!RowBuild(next, &suffix, &c)) continue;
        RowDraw(suffix, x, y + rows * HUD_ROW_STEP, right, crosshair, c);
        rows++;
    }
    if (shown < total && rows < room && RowMissing(left)) {
        RowDraw("", x, y + rows * HUD_ROW_STEP, right, crosshair, left[ROW_ASKS] ? UI_ASK : UI_TEXT);
        rows++;
    }
    return rows * HUD_ROW_STEP;
}

bool LauncherNumberContinues(int prefix)
{
    for (int i = 0; i < reqCount; i++) {
        if (RowClassOf(&reqs[i]) == ROW_CLASSES) continue;
        for (int n = reqs[i].number / 10; n >= prefix; n /= 10)
            if (n == prefix) return true;
    }
    return false;
}

bool LauncherLastDone(Vector3 *eye, float *yaw, float *pitch)
{
    if (!lastDoneSeq) return false;
    *eye = lastDoneEye;
    *yaw = lastDoneYaw;
    *pitch = lastDonePitch;
    return true;
}

// #endregion

// ======================================================================================
// #region Launching (fork + execve)
// ======================================================================================

// The request terminal's window title: "monolith-claude: <slug> <HHMMSS>" plus the bundle
// id's "-n" suffix if it has one, i.e. unique per bundle (ids are). Two requests with the
// same text then never share a title, so MarkAndMove's exact title match can't mark the
// other one's window (K would close the wrong terminal). Ids that don't start with the
// time stamp give "monolith-claude: <slug> <id>". Characters: [0-9a-z_ -] only.
static void RequestTitle(const char *id, const char *slug, char *out, int outSize)
{
    size_t sl = strlen(slug), il = strlen(id);
    bool stamped = il >= 18 + sl && id[10] == '_' && id[17] == '_' && strncmp(id + 18, slug, sl) == 0;
    if (stamped) snprintf(out, outSize, "monolith-claude: %s %.6s%s", slug, id + 11, id + 18 + sl);
    else snprintf(out, outSize, "monolith-claude: %s %s", slug, id);
}

// Every Claude Code session starts with these (when its folder has its rules, SkipPermissions), unless MONOLITH_CLAUDE_SAFE is set
// (to anything but "" or "0")
static const char *const SKIP_PERMISSION_FLAGS[] = {
    "--allow-dangerously-skip-permissions", "--dangerously-skip-permissions",
};
#define SKIP_PERMISSION_COUNT 2

static bool ClaudeSafe(void)
{
    const char *s = getenv("MONOLITH_CLAUDE_SAFE");
    return s && *s && strcmp(s, "0") != 0;
}

// The permission flags are passed only where the session can read its guard rails: the
// working directory (rootDir) must hold CLAUDE.md, which loads AGENTS.md, and AGENTS.md, which
// has the rules. Without them (a copied build folder)
// the session keeps Claude Code's approval prompts, and the log says why once.
static bool SkipPermissions(void)
{
    if (ClaudeSafe()) return false;
    static const char *const RULES[] = { "CLAUDE.md", "AGENTS.md" };
    const char *missing = NULL;
    for (int i = 0; i < 2 && !missing; i++) {
        char *path = MonoStrf("%s%s", rootDir, RULES[i]);       // (rootDir can fill TextFormat's 1 KB)
        if (!path || !FileExists(path)) missing = RULES[i];
        free(path);
    }
    if (!missing) return true;
    static bool warned = false;
    if (!warned) {
        TraceLog(LOG_WARNING, "monolith: no %s in %s: Claude Code sessions keep their approval prompts", missing, rootDir);
        warned = true;
    }
    return false;
}

static bool FindProgram(const char *name, char *out, int outSize);

// The claude program: $MONOLITH_CLAUDE (tests: build/tools/stub-coordinator), else claude in PATH,
// else ~/.local/bin/claude (where the native installer puts it, which monolith started from a
// desktop launcher may not have in PATH)
static bool FindClaude(char *out, int outSize)
{
    const char *env = getenv("MONOLITH_CLAUDE");
    if (env && *env) return FindProgram(env, out, outSize);
    if (FindProgram("claude", out, outSize)) return true;
    if (!getenv("HOME")) return false;
    char cand[2048];
    snprintf(cand, sizeof(cand), "%s/.local/bin/claude", getenv("HOME"));
    return FindProgram(cand, out, outSize);
}

// monolith runs in an AI agent's shell (CLAUDECODE / AI_AGENT set, not "0")
static bool AgentShell(void)
{
    const char *keys[] = { "CLAUDECODE", "AI_AGENT" };
    bool agent = false;
    for (int i = 0; i < 2; i++) {
        const char *v = getenv(keys[i]);
        if (v && v[0] && strcmp(v, "0") != 0) agent = true;
    }
    return agent;
}

// An AI agent's shell never opens a real terminal (the one exception: a --submit-file submit, see LauncherSetFromChat): a scripted --shot run whose input reached the
// prompt box would otherwise start a coordinator on the developer's screen. Tests set
// MONOLITH_TERMINAL (build/tools/stub-terminal); MONOLITH_ALLOW_WINDOW lifts it, as for the editor window
// window.
static bool AgentShellRefuses(void)
{
    bool agent = AgentShell() && !chatSubmit;   // (--submit-file: the chat session's deliberate submit may open it)
    const char *allow = getenv("MONOLITH_ALLOW_WINDOW"), *term = getenv("MONOLITH_TERMINAL");
    if (!agent || (allow && allow[0] && strcmp(allow, "0") != 0) || (term && term[0])) return false;
    MS_SetError("refusing to open a terminal from an AI agent's shell (set MONOLITH_TERMINAL to build/tools/stub-terminal)");
    return true;
}

// Like execvp's PATH search, done in the parent (the child may only call
// async-signal-safe functions between fork and exec)
static bool FindProgram(const char *name, char *out, int outSize)
{
    struct stat st;
    if (strchr(name, '/')) {
        AbsPath(name, out, outSize);
        return stat(out, &st) == 0 && S_ISREG(st.st_mode) && access(out, X_OK) == 0;
    }
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    for (const char *d = path; ; ) {
        const char *colon = strchr(d, ':');
        int len = colon ? (int)(colon - d) : (int)strlen(d);
        char cand[4096];
        snprintf(cand, sizeof(cand), "%.*s/%s", len ? len : 1, len ? d : ".", name);
        if (stat(cand, &st) == 0 && S_ISREG(st.st_mode) && access(cand, X_OK) == 0) {
            // Keep symlinks as they are: ~/.local/bin/claude points at a versioned binary
            // that self-updates replace, so the link is the stable name to run
            if (cand[0] == '/') snprintf(out, outSize, "%s", cand);
            else AbsPath(cand, out, outSize);
            return true;
        }
        if (!colon) break;
        d = colon + 1;
    }
    return false;
}

// "Run this argv" syntax per terminal. pre: subcommand after the program name;
// exec: the flag before the command (NULL = the command just follows the options).
typedef struct {
    const char *name, *pre, *titleFlag, *dirFlag, *exec;
} TermSyntax;

static const TermSyntax TERMINALS[] = {
    { "alacritty", NULL,    "--title", "--working-directory", "-e" },
    { "kitty",     NULL,    "--title", "--directory",         NULL },
    { "foot",      NULL,    "--title", "--working-directory", NULL },
    { "wezterm",   "start", NULL,      "--cwd",               "--" },
    { "xterm",     NULL,    "-T",      NULL,                  "-e" },
};
#define TERMINAL_COUNT ((int)(sizeof(TERMINALS) / sizeof(TERMINALS[0])))
static const TermSyntax UNKNOWN_TERMINAL = { NULL, NULL, NULL, NULL, "-e" };

// i3-msg, or swaymsg when $SWAYSOCK is set; false if neither is installed
static bool WmTool(char *out, int outSize, const char **name)
{
    const char *sway = getenv("SWAYSOCK");
    *name = sway && *sway ? "swaymsg" : "i3-msg";
    return FindProgram(*name, out, outSize);
}

// On i3 or sway, marks the window titled `title` with `mark` (for closing it later, see
// CloseRequest) and moves it to workspace $MONOLITH_WORKSPACE (default 10; empty = mark
// only), without waiting for it: a detached /bin/sh retries `i3-msg <criteria> mark --add
// <mark>, move container to workspace ...` every 0.1 s for up to 10 s. i3-msg / swaymsg
// exit with 2 while no window matches (keep trying), 0 once it worked, 1 when there is no
// i3 / sway to talk to (stop). The command reaches the shell as a positional parameter,
// never as script text. Best effort: nothing is reported back.
// Why a mark: Claude Code retitles its terminal (OSC title) once it runs, so the title is
// only reliable in the first second or so, when the window appears. Marks starting with
// '_' are never drawn in title bars.
static void MarkAndMove(const char *title, const char *mark)
{
    const char *ws = getenv("MONOLITH_WORKSPACE");
    if (!ws) ws = "10";
    if (strpbrk(ws, "\"\\")) {
        TraceLog(LOG_WARNING, "monolith: MONOLITH_WORKSPACE has quotes or backslashes, terminal not moved");
        ws = "";
    }
    const char *tool;
    char toolPath[4096];
    if (!WmTool(toolPath, sizeof(toolPath), &tool)) return;     // no i3 / sway here
    bool number = ws[strspn(ws, "0123456789")] == 0;
    // The title is RequestTitle's (unique per request; [0-9a-z_ -]), the mark
    // "_monolith_<id>" (id: [0-9_a-z-]): no regex specials, no quotes
    char cmd[640];
    int len = snprintf(cmd, sizeof(cmd), "[title=\"^%s$\"] mark --add \"%s\"", title, mark);
    if (*ws && number) snprintf(cmd + len, sizeof(cmd) - len, ", move container to workspace number %s", ws);
    else if (*ws) snprintf(cmd + len, sizeof(cmd) - len, ", move container to workspace \"%s\"", ws);
    static const char script[] =
        "i=0; while [ $i -lt 100 ]; do \"$0\" \"$1\" >/dev/null 2>&1; r=$?; "
        "[ $r -eq 2 ] || exit $r; sleep 0.1; i=$((i + 1)); done; exit 2";
    char *argv[] = { "/bin/sh", "-c", (char *)script, toolPath, cmd, NULL };
    pid_t pid = fork();
    if (pid < 0) { TraceLog(LOG_WARNING, "monolith: workspace move: fork: %s", strerror(errno)); return; }
    if (pid == 0) {
        setsid();       // outlives the editor (a --shot --submit run exits right away)
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
        execve("/bin/sh", argv, environ);
        _exit(127);
    }
    TrackChild(pid);    // reaped by LauncherUpdate like the terminals
    if (*ws) TraceLog(LOG_INFO, "monolith: moving '%s' to workspace %s via %s (pid %d)", title, ws, tool, (int)pid);
    else TraceLog(LOG_INFO, "monolith: marking '%s' via %s (pid %d)", title, tool, (int)pid);
}

// /bin/sh script around the coordinator's claude ($0 = the lock file, "$@" = claude and its
// arguments): holds an flock on the lock for as long as claude runs (CoordinatorAlive tests
// it), without passing the descriptor on, so a background process claude leaves behind can't
// keep the lock alive. A second coordinator started within moments (two quick submits) finds
// the lock taken after 2 s, says so and exits.
// Once it holds the lock it writes its pid to requests/.coordinator/pid (next to the lock), so the
// editor can stop a coordinator at its usage limit even when an earlier editor run started it
// (CoordinatorLimitCheck).
static const char COORDINATOR_WRAPPER[] =
    "exec 9>>\"$0\" || exit 1\n"
    "if ! flock -w 2 9; then echo 'monolith: a request coordinator is already running; this window closes in 5 s'; sleep 5; exit 0; fi\n"
    "echo $$ > \"${0%lock}pid\"\n"
    "\"$@\" 9>&-\n"
    "st=$?\n"
    "if [ $st -ne 0 ]; then echo \"monolith: the coordinator exited with status $st; this window closes in 30 s\"; sleep 30; fi\n"
    "exit $st\n";

// The words of `env` in front of another AI program: a terminal that hands the window to a daemon
// (kitty --single-instance) doesn't pass this process's environment on. The runner gets every MONOLITH_AI* and
// MONOLITH_MODEL* variable, with the program's file as found here (another PATH or folder there can't change
// it), and starts the sessions itself; a session of its own gets what makes monolith
// refuse visible windows in its shells and, for OpenCode, keeps Claude Code's files out.
static void ProgramEnv(const AiProgram *ai, AiArgs *a, const char *path, const char *model, bool coordinator)
{
    AiArg(a, envProgram);
    if (coordinator) {
        for (char **e = environ; *e; e++)
            if (strncmp(*e, "MONOLITH_AI", 11) == 0 || strncmp(*e, "MONOLITH_MODEL", 14) == 0 ||
                strncmp(*e, "MONOLITH_NOTIFY=", 16) == 0) AiArg(a, *e);
        char *file = MonoStrf("%s=%s", ai->pathEnv, path);      // (after the inherited one: the last wins)
        if (file) AiArg(a, file);
        else a->failed = true;
        free(file);
        return;
    }
    AiArg(a, "AI_AGENT=1");
    if (strcmp(ai->name, "opencode") != 0) return;
    AiArg(a, "OPENCODE_DISABLE_CLAUDE_CODE=1");
    if (!model || !*model) AiArg(a, "OPENCODE_DISABLE_FREE_MODELS=1");     // (as for the classifier: ClassifierCommand)
}

// The command line of an AI program other than claude, from its `env` on: for the coordinator's terminal
// `request-runner <requests folder>`, which starts a session per request; else the program opened on one
// request. Checks the program in both cases, so the HUD can say what is missing (the runner looks for it
// again). False: MS_SetError says why.
static bool ProgramArgs(const AiProgram *ai, const char *prompt, const char *model, bool coordinator, AiArgs *a)
{
    char *runner = NULL, *folder = NULL, *path = AiFind(ai);
    bool ok = false;
    if (!envProgram[0]) { MS_SetError("no env program in PATH"); goto done; }
    if (!path) {
        char *text = AiNotFound(ai);
        MS_SetError("%s", text ? text : "out of memory");
        free(text);
        goto done;
    }
    ProgramEnv(ai, a, path, model, coordinator);
    if (coordinator) {
        runner = MonoStrf("%sbuild/tools/request-runner", rootDir);
        size_t n = strlen(requestsDir);
        folder = MonoStrf("%.*s", (int)(n > 1 && requestsDir[n - 1] == '/' ? n - 1 : n), requestsDir);
        if (runner && access(runner, X_OK) != 0) {
            MS_SetError("%s needs build/tools/request-runner, which is missing: run ./build.sh --tools request-runner", ai->title);
            goto done;
        }
        if (runner && folder) { AiArg(a, runner); AiArg(a, folder); }
    } else AiInteractiveArgs(ai, a, path, model, prompt);
    ok = !a->failed && (!coordinator || (runner && folder));
    if (!ok) MS_SetError("out of memory");
done:
    free(runner);
    free(folder);
    free(path);
    return ok;
}

// Opens a terminal titled `title` running [env words of the account] claude [flags] [--settings
// <the limit hook>] [--model model] [extra] prompt in the repo root; lock != NULL: the coordinator,
// wrapped in COORDINATOR_WRAPPER with that lock file. Another AI program: ProgramArgs' command line
// in its place (the coordinator's prompt and model are claude's). account: an index into accounts[] (region
// "Accounts"; 0 = main). mark: the i3 / sway mark for its window (MarkAndMove). Fills t (pid, mark).
static bool Launch(const char *title, const char *mark, const char *prompt, const char *model, const char *lock,
                   int account, TermWindow *t)
{
    const AiProgram *ai = AiCurrent();
    if (!ai) { UnknownProgram(); return false; }
    if (AgentShellRefuses()) return false;
    // Terminal: env override (program + extra args) or the first known one in PATH
    ArgList term = { 0 }, args = { 0 };
    char termPath[4096];
    const char *envVar = NULL;
    const char *env = getenv("MONOLITH_TERMINAL");
    if (env && *env) envVar = "MONOLITH_TERMINAL";
    else if ((env = getenv("TERMINAL")) && *env) envVar = "TERMINAL";
    if (envVar) {
        if (!SplitArgs(env, &term)) { MS_SetError("out of memory"); return false; }
        if (term.count == 0 || !FindProgram(term.tok[0], termPath, sizeof(termPath))) {
            MS_SetError("terminal '%s' from $%s not found", term.count ? term.tok[0] : "", envVar);
            FreeArgs(&term);
            return false;
        }
    } else {
        for (int i = 0; i < TERMINAL_COUNT && !term.count; i++)
            if (FindProgram(TERMINALS[i].name, termPath, sizeof(termPath))) {
                FreeArgs(&term);
                if (!SplitArgs(TERMINALS[i].name, &term)) { MS_SetError("out of memory"); return false; }
            }
        if (!term.count) {
            FreeArgs(&term);
            MS_SetError("no terminal found (tried alacritty kitty foot wezterm xterm; set MONOLITH_TERMINAL)");
            return false;
        }
    }
    char **termTok = term.tok;
    int termCount = term.count;
    const TermSyntax *ts = &UNKNOWN_TERMINAL;
    for (int i = 0; i < TERMINAL_COUNT; i++)
        if (strcmp(BaseName(termTok[0]), TERMINALS[i].name) == 0) ts = &TERMINALS[i];

    // From here on every return goes through `fail` / the end, which free term, args, argv
    char **argv = NULL;
    bool ok = false;
    char claude[4096];
    AiArgs other = { 0 };       // the command line of a program that isn't claude
    AccountsInit();
    if (account < 0 || account >= accountCount) account = 0;
    if (ai->runner) {
        if (!ProgramArgs(ai, prompt, model, lock != NULL, &other)) goto fail;
    } else if (!ClaudeFor(account, claude, sizeof(claude))) {
        if (accountCount && accounts[account].program) MS_SetError("program '%s' of account %s not found", accounts[account].program, accounts[account].label);
        else MS_SetError("claude not found in PATH or ~/.local/bin (or MONOLITH_CLAUDE)");
        goto fail;
    }
    // Request sessions delete only with `gio trash` (AGENTS.md): a session without gio can't follow the
    // rules, so none starts (the coordinator's requests stay queued until gio is installed)
    char gio[4096];
    if (!FindProgram("gio", gio, sizeof(gio))) {
        MS_SetError("gio not found in PATH (the sessions delete only with gio trash): install glib2 / libglib2.0-bin");
        goto fail;
    }

    // argv: terminal [its extra args] [pre] [title] [dir] [exec] [wrapper] claude [claude args] prompt
    char titleBuf[300], dir[1024];
    snprintf(titleBuf, sizeof(titleBuf), "%s", title);
    snprintf(dir, sizeof(dir), "%s", rootDir);
    size_t dl = strlen(dir);
    if (dl > 1 && dir[dl - 1] == '/') dir[dl - 1] = 0;
    if (!ai->runner && !ClaudeArgs(&args, NULL, false)) { MS_SetError("out of memory"); goto fail; }
    char **extra = args.tok;
    int extraCount = args.count;
    // (allocated before the fork: the child may only call async-signal-safe functions)
    argv = malloc(sizeof(char *) * (termCount + 8 + 4 + AccountWordCount(account) + SKIP_PERMISSION_COUNT + 2 + 2 + extraCount + 4 + other.count));
    if (!argv) { MS_SetError("out of memory"); goto fail; }
    int n = 0;
    for (int i = 0; i < termCount; i++) argv[n++] = termTok[i];
    if (ts->pre) argv[n++] = (char *)ts->pre;
    if (ts->titleFlag) { argv[n++] = (char *)ts->titleFlag; argv[n++] = titleBuf; }
    if (ts->dirFlag) { argv[n++] = (char *)ts->dirFlag; argv[n++] = dir; }
    if (ts->exec) argv[n++] = (char *)ts->exec;
    if (lock) { argv[n++] = "/bin/sh"; argv[n++] = "-c"; argv[n++] = (char *)COORDINATOR_WRAPPER; argv[n++] = (char *)lock; }
    if (ai->runner) {
        for (size_t i = 0; i < other.count; i++) argv[n++] = other.items[i];
    } else {
        n += AccountWords(account, argv + n);
        argv[n++] = claude;
        bool skip = SkipPermissions();
        for (int i = 0; i < SKIP_PERMISSION_COUNT && skip; i++) argv[n++] = (char *)SKIP_PERMISSION_FLAGS[i];
        if (AccountsActive()) { argv[n++] = "--settings"; argv[n++] = (char *)LIMIT_HOOK_SETTINGS; }
        if (model) { argv[n++] = "--model"; argv[n++] = (char *)model; }
        for (int i = 0; i < extraCount; i++) argv[n++] = extra[i];
        argv[n++] = (char *)prompt;
    }
    argv[n] = NULL;

    // exec failures in the child are reported through a close-on-exec pipe: a successful
    // exec closes it (the parent reads EOF), a failed one writes errno first. The read
    // only waits for the exec itself, not for the terminal.
    int fds[2];
    if (pipe(fds) != 0) { MS_SetError("pipe: %s", strerror(errno)); goto fail; }
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) {
        MS_SetError("fork: %s", strerror(errno));
        if (close(fds[0]) != 0) fprintf(stderr, "monolith: close pipe: %s\n", strerror(errno));
        if (close(fds[1]) != 0) fprintf(stderr, "monolith: close pipe: %s\n", strerror(errno));
        goto fail;
    }
    if (pid == 0) {
        // Child: only async-signal-safe calls from here on. setsid: own session, so the
        // terminal survives the editor (and Ctrl+C in the editor's console doesn't reach it).
        close(fds[0]);
        setsid();
        int e = 0;
        if (chdir(dir) != 0) e = errno;
        if (!e) {
            int nul = open("/dev/null", O_RDONLY);  // don't share the editor's stdin
            if (nul > 0) { dup2(nul, 0); close(nul); }
            execve(termPath, argv, environ);
            e = errno;
        }
        ssize_t w = write(fds[1], &e, sizeof(e));
        (void)w;
        _exit(127);
    }
    if (close(fds[1]) != 0) fprintf(stderr, "monolith: close pipe: %s\n", strerror(errno));
    int childErr = 0;
    ssize_t r;
    do r = read(fds[0], &childErr, sizeof(childErr)); while (r < 0 && errno == EINTR);
    if (close(fds[0]) != 0) fprintf(stderr, "monolith: close pipe: %s\n", strerror(errno));
    if (r == (ssize_t)sizeof(childErr)) {
        waitpid(pid, NULL, 0);      // it has _exit()ed already
        MS_SetError("cannot run %s: %s", termPath, strerror(childErr));
        goto fail;
    }

    t->pid = pid;
    t->exited = false;
    t->killStage = 0;
    TrackChild(pid);
    if (AccountsActive()) TraceLog(LOG_INFO, "monolith: launched %s (pid %d) for '%s' on account %s", termPath, (int)pid, title, accounts[account].label);
    else TraceLog(LOG_INFO, "monolith: launched %s (pid %d) for '%s'", termPath, (int)pid, title);
    // (keep the mark free of quotes in any case)
    snprintf(t->mark, sizeof(t->mark), "%s", mark);
    for (char *c = t->mark; *c; c++) if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') *c = '_';
    MarkAndMove(title, t->mark);
    ok = true;
fail:
    free(argv);
    AiArgsFree(&other);
    FreeArgs(&args);
    FreeArgs(&term);
    return ok;
}

// #endregion

// ======================================================================================
// #region Closing request windows (K / SHIFT+K / CTRL+K n, MONOLITH_CLOSE_ON_EXIT)
// ======================================================================================
// Coordinator mode has no request windows: K / SHIFT+K only take finished requests off the
// list and CTRL+K n cancels (CancelRequest); the coordinator's own window (CTRL+SHIFT+K,
// LauncherCloseCoordinator) closes the way a request window does in per-request mode.
// Linux, in this order:
//   1. i3 / sway: `i3-msg [con_mark="^_monolith_<id>$"] kill` (swaymsg on sway). The mark
//      was set by MarkAndMove when the window appeared, so it still matches after Claude
//      Code retitled the terminal. `kill` asks the window to close (WM_DELETE_WINDOW); it
//      closes exactly that window and changes neither focus nor the visible workspace. If
//      our terminal process still runs CLOSE_GRACE seconds later, step 2.
//   2. Signals: the terminal was started with setsid, so its pid is also its process group
//      id: SIGTERM to the group, SIGKILL CLOSE_GRACE seconds later if it is still alive.
//      Only while that pid is our own unreaped child (ChildAlive), so the pid / group can't
//      belong to anything else. Claude Code runs on the terminal's pty and gets SIGHUP when
//      the terminal goes. This is the route on other window managers and when the mark is
//      missing (the window appeared after Claude Code had already retitled it).
// Terminals that hand the window to a daemon and exit at once (kitty --single-instance,
// wezterm with a mux) leave no process to signal: only step 1 can close those.
// MONOLITH_CLOSE_METHOD=wm / signal restricts closing to one of the two (for tests).

#define CLOSE_GRACE         3.0     // seconds before escalating (WM close -> SIGTERM -> SIGKILL)
#define CONFIRM_TIME        3.0     // seconds to press again to stop a running request

typedef enum { CLOSED_WINDOW, CLOSED_GONE, CLOSED_LISTED } CloseOutcome;

// 1: the WM closed a window with the mark, 0: no such window, -1: no i3 / sway
static int WmCloseMarked(const TermWindow *t)
{
    if (!t->mark[0]) return 0;
    const char *tool;
    char toolPath[4096];
    if (!WmTool(toolPath, sizeof(toolPath), &tool)) return -1;
    // `kill` alone reports success even when nothing matches; re-adding the mark first
    // fails (exit 2) when no window has it, so the exit status says whether one was closed
    char cmd[400];
    snprintf(cmd, sizeof(cmd), "[con_mark=\"^%s$\"] mark --add \"%s\", kill", t->mark, t->mark);
    char *argv[] = { toolPath, cmd, NULL };
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
        execve(toolPath, argv, environ);
        _exit(127);
    }
    // i3-msg answers within milliseconds; this only runs on a key press
    int st = 0;
    pid_t r;
    do r = waitpid(pid, &st, 0); while (r < 0 && errno == EINTR);
    if (r != pid || !WIFEXITED(st)) return -1;
    return WEXITSTATUS(st) == 0 ? 1 : WEXITSTATUS(st) == 2 ? 0 : -1;
}

static void SignalGroup(const TermWindow *t, const char *what, int sig)
{
    if (t->pid > 0 && ChildAlive(t->pid) && kill(-t->pid, sig) == 0)
        TraceLog(LOG_INFO, "monolith: %s sent to the terminal of %s (process group %d)",
                 sig == SIGKILL ? "SIGKILL" : "SIGTERM", what, (int)t->pid);
}

static void EscalateTerm(TermWindow *t, const char *what)
{
    if (!t->killStage || clockTime < t->killTime) return;
    // (ChildAlive: only a pid that is still our unreaped child; reaping clears t->pid)
    if (t->pid <= 0 || !ChildAlive(t->pid)) { t->killStage = 0; return; }
    if (t->killStage == 1) { SignalGroup(t, what, SIGTERM); t->killStage = 2; t->killTime = clockTime + CLOSE_GRACE; }
    else { SignalGroup(t, what, SIGKILL); t->killStage = 0; }
}

// From LauncherUpdate: WM close -> SIGTERM -> SIGKILL for terminals that linger
static void CloseEscalate(void)
{
    for (int i = 0; i < reqCount; i++) if (reqs[i].used) EscalateTerm(&reqs[i].term, reqs[i].id);
    EscalateTerm(&coord.term, "the coordinator");
}

// Closes a terminal window: through the WM, then by signals (above). what: for the log
static CloseOutcome CloseTerm(TermWindow *t, const char *what)
{
    const char *method = getenv("MONOLITH_CLOSE_METHOD");
    bool useWm = !method || strcmp(method, "signal") != 0;
    bool useSignal = !method || strcmp(method, "wm") != 0;
    int wm = useWm ? WmCloseMarked(t) : -1;
    bool alive = ChildAlive(t->pid);
    TraceLog(LOG_INFO, "monolith: closing %s: window manager %s, terminal process %s", what,
             wm == 1 ? "closed its window" : wm == 0 ? "found no window" : "not used", alive ? "running" : "gone");
    if (wm == 1) {
        if (alive && useSignal) { t->killStage = 1; t->killTime = clockTime + CLOSE_GRACE; }
        return CLOSED_WINDOW;
    }
    if (alive && useSignal) {
        SignalGroup(t, what, SIGTERM);
        t->killStage = 2;
        t->killTime = clockTime + CLOSE_GRACE;
        return CLOSED_WINDOW;
    }
    return CLOSED_GONE;
}

static CloseOutcome CloseRequest(OpenRequest *q)
{
    q->closed = true;
    if (confirmSeq == q->seq) confirmSeq = 0;
    if (!q->term.launched) return CLOSED_LISTED;
    return CloseTerm(&q->term, q->id);
}

// Says (in the note) and logs how request q was closed
static void CloseMessage(const OpenRequest *q, CloseOutcome o)
{
    if (q->queue) MsgSetf(&note, "%s off the list", q->slug);
    else if (o == CLOSED_WINDOW) MsgSetf(&note, "closed %s", q->slug);
    else if (o == CLOSED_LISTED) MsgSetf(&note, "%s off the list (it was never launched)", q->slug);
    else MsgSetf(&note, "%s: window already gone", q->slug);
    TraceLog(LOG_INFO, "monolith: %s", MsgText(&note));
}

static unsigned char CancelRequest(OpenRequest *q);
static unsigned char CancelClassifying(OpenRequest *q);

// 0: closed (note; logged); 1: no finished request (note, a literal)
unsigned char LauncherCloseLatestDone(void)
{
    OpenRequest *q = NULL;
    bool running = false, queue = false;
    for (int i = 0; i < reqCount; i++) {
        if (!Listed(&reqs[i])) continue;
        if (!reqs[i].done) { running = true; queue |= reqs[i].queue; }
        else if (!q || reqs[i].doneTime > q->doneTime) q = &reqs[i];
    }
    if (!q) {
        MsgSetStatic(&note, !running ? "no finished request to close"
                            : queue ? "no finished request to close (CTRL+K, then its number, cancels a queued or running one)"
                                    : "no finished request to close (CTRL+K, then its number, stops a running one)");
        return 1;
    }
    CloseMessage(q, CloseRequest(q));
    return 0;
}

// Count only: how many were taken off the list (the note says it)
int LauncherCloseAllDone(void)
{
    int count = 0, gone = 0;
    OpenRequest *last = NULL;
    CloseOutcome lastOutcome = CLOSED_GONE;
    for (int i = 0; i < reqCount; i++) {
        OpenRequest *q = &reqs[i];
        if (!Listed(q) || !q->done) continue;
        lastOutcome = CloseRequest(q);
        last = q;
        count++;
        if (lastOutcome == CLOSED_GONE && !q->queue) gone++;
    }
    if (!last) MsgSetStatic(&note, "no finished request to close");
    else if (count == 1) CloseMessage(last, lastOutcome);
    else {
        MsgSetf(&note, "%s %d finished requests", last->queue ? "took off the list" : "closed", count);
        if (gone) MsgAppendf(&note, " (%d window%s already gone)", gone, gone == 1 ? "" : "s");
        TraceLog(LOG_INFO, "monolith: %s", MsgText(&note));
    }
    return count;
}

// 0: closed / cancelled / cancel already asked (note); 1: waiting for the number again (note);
// 2: no such number (err); 3: the cancel file could not be written (err)
unsigned char LauncherCloseNumber(int number)
{
    OpenRequest *q = NULL;
    for (int i = 0; i < reqCount; i++) if (Listed(&reqs[i]) && reqs[i].number == number) q = &reqs[i];
    if (!q) { MS_SetError("no request [%d] in the list", number); return 2; }
    if (q->classifying) return CancelClassifying(q);
    if (q->queue && !q->done) return CancelRequest(q);
    // A request without result.md may still be working: ask for a second press first
    if (!q->done && !(confirmSeq == q->seq && clockTime <= confirmUntil)) {
        confirmSeq = q->seq;
        confirmUntil = clockTime + CONFIRM_TIME;
        MsgSetf(&note, "press %d again to stop running request %s", number == 10 ? 0 : number, q->slug);
        return 1;
    }
    CloseMessage(q, CloseRequest(q));
    return 0;
}

int LauncherNewestNumber(void)
{
    // (newest by id, i.e. submit time, then by seq: a bundle picked up from disk gets its seq when it is found, so an
    // older one another process wrote would otherwise count as newer than this run's own submit)
    OpenRequest *q = NULL;
    for (int i = 0; i < reqCount; i++) {
        if (!Listed(&reqs[i])) continue;
        int c = q ? strcmp(reqs[i].id, q->id) : 1;
        if (c > 0 || (c == 0 && reqs[i].seq > q->seq)) q = &reqs[i];
    }
    return q ? q->number : 0;
}

bool LauncherClosing(void)
{
    for (int i = 0; i < reqCount; i++)
        if (reqs[i].used && reqs[i].closed && reqs[i].term.launched && ChildAlive(reqs[i].term.pid)) return true;
    if (coord.term.killStage && ChildAlive(coord.term.pid)) return true;
    return false;
}

static bool QueueMode(void);
static bool CoordinatorAlive(void);
static int OpenQueueRequests(void);
static int QueueBusy(void);
static bool CoordinatorStarting(void);
static pid_t CoordinatorPid(void);
static void SignalCoordinator(pid_t pid, int sig);

// On exit, the coordinator is idle: closes its terminal, whichever editor run started it. The WM route first
// (its mark is fixed per requests folder), else SIGTERM to the lock wrapper's process group (the pid in
// requests/.coordinator/pid, checked against /proc), else to our own terminal child. No escalation: the
// editor is gone after this. 0: a close was sent; 1: no route reached it
static unsigned char CloseIdleCoordinator(void)
{
    const char *method = getenv("MONOLITH_CLOSE_METHOD");
    bool useWm = !method || strcmp(method, "signal") != 0;
    bool useSignal = !method || strcmp(method, "wm") != 0;
    int wm = useWm ? WmCloseMarked(&coord.term) : -1;
    if (wm == 1) {
        TraceLog(LOG_INFO, "monolith: closing the coordinator: window manager closed its window");
        return 0;
    }
    if (!useSignal) return 1;
    pid_t pid = CoordinatorPid();
    if (pid > 0) {
        SignalCoordinator(pid, SIGTERM);
        return 0;
    }
    return CloseTerm(&coord.term, "the coordinator") == CLOSED_WINDOW ? 0 : 1;
}

void LauncherCloseOnExit(void)
{
    FlushPending();             // (the classifiers still running: their bundles go on the default tier)
    const char *e = getenv("MONOLITH_CLOSE_ON_EXIT");
    bool off = e && strcmp(e, "0") == 0;
    // No escalation after this (the editor is gone): the WM close, or SIGTERM where the WM
    // route isn't available, is all there is
    if (QueueMode()) {
        // Coordinator mode, on by default: close the coordinator when no bundle on disk needs it. Only in a run
        // that used the launcher (interactive, or a --shot run that submitted or restored): a request session's
        // own --shot must never close the coordinator it runs under
        if (off || !launcherActive) return;
        // Busy = queued, claimed, question or approval in requests/*/state (FlushPending above queued the bundles still
        // classifying, so they count). request-queue writes done only after the request's commit and map.patch
        // (docs/request-queue.md section 4a), so nothing of a finished request is cut short
        int busy = QueueBusy();
        if (busy == 0 && !CoordinatorAlive()) return;           // (nothing to close)
        // Again right before closing: a bundle queued (by another editor) in the meantime keeps it open
        if (busy == 0) busy = QueueBusy();
        if (busy < 0) TraceLog(LOG_WARNING, "monolith: on exit: %s can't be read, the coordinator stays open", requestsDir);
        else if (busy > 0 && !CoordinatorAlive() && !CoordinatorStarting())     // (starting: this run just started one)
            TraceLog(LOG_INFO, "monolith: on exit: %d request%s still queued or running, no coordinator runs (the next submit starts one)", busy, busy == 1 ? "" : "s");
        else if (busy > 0) TraceLog(LOG_INFO, "monolith: on exit: %d request%s still queued or running, the coordinator stays open", busy, busy == 1 ? "" : "s");
        else if (CloseIdleCoordinator() == 0) TraceLog(LOG_INFO, "monolith: on exit: coordinator closed (idle)");
        else TraceLog(LOG_INFO, "monolith: on exit: the coordinator is idle, but no route reaches its window (no i3 / sway mark, no pid): it stays open");
        return;
    }
    // Per-request mode: opt-in, MONOLITH_CLOSE_ON_EXIT=1 closes the finished requests' terminals
    if (!e || !*e || off) return;
    if (LauncherCloseAllDone() > 0) TraceLog(LOG_INFO, "monolith: on exit: %s", LauncherNote());
}

// #endregion

// ======================================================================================
// #region Coordinator and queue (MONOLITH_LAUNCH=coordinator, the default)
// ======================================================================================
// docs/request-queue.md. A submitted bundle gets requests/<id>/state = "queued <time>"
// as its last file; then, unless requests/.coordinator/lock is held, one terminal titled
// "monolith-claude: coordinator" runs COORDINATOR_WRAPPER + claude [permission flags]
// --model $MONOLITH_COORDINATOR_MODEL (default sonnet) [MONOLITH_CLAUDE_ARGS] "<fixed
// prompt naming .claude/skills/coordinator/SKILL.md>"; with another AI program (MONOLITH_AI) it
// runs build/tools/request-runner <requests folder> in claude's place, under the same wrapper. The coordinator (build/tools/request-queue) claims bundles
// and hands each to a subagent; after "queued" only it writes state (claimed, question, approval,
// done, failed, cancelled). The editor asks for a cancel with requests/<id>/cancel, and turns
// a queued bundle into "cancelled" itself only while no coordinator holds the lock.

#define COORD_CHECK_INTERVAL 2.0f   // seconds between lock tests (only while relevant)
#define COORD_START_TIME     20.0   // after a start, "starting" this long before "not running"

static int queueMode = -1;

static bool QueueMode(void)
{
    if (queueMode >= 0) return queueMode;
    queueMode = 1;
    const char *m = getenv("MONOLITH_LAUNCH");
    if (m && *m) {
        if (strcmp(m, "per-request") == 0) queueMode = 0;
        else if (strcmp(m, "coordinator") != 0)
            TraceLog(LOG_WARNING, "monolith: MONOLITH_LAUNCH=%s unknown (coordinator or per-request); using coordinator", m);
    }
    char path[4096];
    if (queueMode && !FindProgram("flock", path, sizeof(path))) {
        TraceLog(LOG_WARNING, "monolith: flock (util-linux) not found: one terminal per request instead of the coordinator");
        queueMode = 0;
    }
    return queueMode;
}

static void Stamp(char *out, int outSize)
{
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (!tm || !strftime(out, outSize, "%Y-%m-%dT%H:%M:%S", tm)) snprintf(out, outSize, "0000-00-00T00:00:00");
}

static bool WriteText(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fputs(text, f) >= 0;
    return fclose(f) == 0 && ok;
}

// requests/<id>/state = "<state> <time> game" (temp file + rename, so a reader never sees half
// a line)
static bool WriteState(const char *dir, const char *state)
{
    char path[1400], line[96], stamp[32];
    Stamp(stamp, sizeof(stamp));
    snprintf(line, sizeof(line), "%s %s game\n", state, stamp);
    snprintf(path, sizeof(path), "%sstate", dir);
    char tmp[1400];
    snprintf(tmp, sizeof(tmp), "%sstate.tmp", dir);
    return WriteText(tmp, line) && rename(tmp, path) == 0;
}

// The state file of the bundle in dir (trailing slash), "<state> <YYYY-MM-DDTHH:MM:SS> <writer>": its first
// word into word[wordSize] and its time into *at (0 when the time can't be read). Returns
//   0: read; 1: no state file (or unreadable); 2: empty or half written (no word yet)
static unsigned char ReadStateFile(const char *dir, char *word, int wordSize, time_t *at)
{
    char path[1400], buf[64] = "";
    word[0] = 0;
    *at = 0;
    snprintf(path, sizeof(path), "%sstate", dir);
    FILE *f = fopen(path, "rb");
    if (!f) return 1;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    if (fclose(f) != 0) fprintf(stderr, "monolith: %s: %s\n", path, strerror(errno));
    buf[n] = 0;
    int len = 0;
    while (len < wordSize - 1 && isalpha((unsigned char)buf[len])) { word[len] = buf[len]; len++; }
    word[len] = 0;
    if (!len) return 2;
    if (buf[len] == ' ') *at = ParseStamp(buf + len + 1);
    return 0;
}

static void ReadState(OpenRequest *q)
{
    char word[16];
    time_t at;
    if (ReadStateFile(q->dir, word, (int)sizeof(word), &at) != 0 || strcmp(word, q->state) == 0) return;   // half written (or unchanged)
    TraceLog(LOG_INFO, "monolith: request %s: %s -> %s", q->id, q->state[0] ? q->state : "(new)", word);
    snprintf(q->state, sizeof(q->state), "%s", word);
}

// A state that still needs the coordinator: queued, claimed, or question / approval (the developer answers in its terminal)
static bool StateOpen(const char *s)
{
    return strcmp(s, "queued") == 0 || strcmp(s, "claimed") == 0 || strcmp(s, "question") == 0 || strcmp(s, "approval") == 0;
}

// The ids of the bundles in the requests folder that have a state file (heap strings), sorted, which is
// submit order (an id starts with its time stamp). Dot folders (.coordinator) are left out. Per-request
// bundles have no state file and so never appear.
typedef struct {
    char **ids;
    int count, cap;
    bool oom;                   // out of memory while listing: the list is incomplete
} BundleIds;

// DirScan's callback: keeps "<id>/state" (exactly one level down)
static void CollectBundle(const char *path, const char *rel, void *user)
{
    (void)path;
    BundleIds *b = user;
    const char *slash = strchr(rel, '/');
    if (rel[0] == '.' || !slash || slash == rel || strcmp(slash + 1, "state") != 0) return;
    char *id = malloc((size_t)(slash - rel) + 1);
    char **slot = id ? MS_PUSH(b->ids, b->count, b->cap) : NULL;
    if (!slot) { free(id); b->oom = true; return; }
    memcpy(id, rel, (size_t)(slash - rel));
    id[slash - rel] = 0;
    *slot = id;
}

static int CompareIds(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void FreeBundleIds(BundleIds *b)
{
    for (int i = 0; i < b->count; i++) free(b->ids[i]);
    free(b->ids);
    memset(b, 0, sizeof(*b));
}

// Lists the bundles (BundleIds; free it with FreeBundleIds). false: the folder doesn't exist or can't be
// read (an empty list then), or out of memory (logged; the list holds what was found)
static bool ListBundles(BundleIds *b)
{
    memset(b, 0, sizeof(*b));
    DirScanStats st;
    // (recursive: DirScan reports files only, and state lies one level down; the walk visits every bundle's
    // files, a few thousand stat calls for a hundred bundles)
    if (!DirScan(requestsDir, true, CollectBundle, b, &st)) return false;
    if (b->count > 1) qsort(b->ids, (size_t)b->count, sizeof(*b->ids), CompareIds);
    if (st.stopped) TraceLog(LOG_WARNING, "monolith: %s: too many files, the bundle list is incomplete", requestsDir);
    if (b->oom) TraceLog(LOG_WARNING, "monolith: out of memory listing the bundles in %s", requestsDir);
    return !b->oom;
}

// How many bundles on disk are queued, claimed or waiting for the developer (-1: the folder can't be listed). Read from
// the state files, not from the list, so requests of earlier editor runs (and of other editors) count too.
static int QueueBusy(void)
{
    BundleIds b;
    bool listed = ListBundles(&b);
    int busy = 0;
    for (int i = 0; i < b.count; i++) {
        char *dir = MonoStrf("%s%s/", requestsDir, b.ids[i]);
        char word[16];
        time_t at;
        // (no state word yet: a bundle being queued this very moment counts as busy)
        unsigned char r = dir ? ReadStateFile(dir, word, (int)sizeof(word), &at) : 2;
        busy += r == 2 || (r == 0 && StateOpen(word));
        free(dir);
    }
    FreeBundleIds(&b);
    return listed || busy ? busy : (DirectoryExists(requestsDir) ? -1 : 0);
}

// A JSON string value starting at s (just after its opening quote) into out[outSize], with the escapes \" \\ \/.
// false (out = "") for anything else (\u…, a control escape), a missing closing quote, or a value that doesn't
// fit: a cut path would name another file
static bool JsonStringValue(const char *s, char *out, int outSize)
{
    int n = 0;
    for (; *s && *s != '"'; s++) {
        char c = *s;
        if (c == '\\') {
            c = *++s;
            if (c != '"' && c != '\\' && c != '/') { out[0] = 0; return false; }
        }
        if (n >= outSize - 1) { out[0] = 0; return false; }
        out[n++] = c;
    }
    out[n] = 0;
    if (*s != '"') { out[0] = 0; return false; }
    return true;
}

// What the restored list needs from a bundle's request.json (LauncherRestore)
typedef struct {
    char slug[SLUG_MAX + 1];
    char map[1024];             // map.path (absolute, as the editor wrote it)
    bool hasCamera;             // camera.eye, yawDeg and pitchDeg all read
    Vector3 eye;
    float yawDeg, pitchDeg;
} BundleInfo;

// Reads slug, map.path and camera (eye, yawDeg, pitchDeg) from <dir>request.json, line by line: the editor
// writes one key per line, top-level keys indented by 2 spaces and their members by 4 (WriteRequestJsonParts).
// The file can be megabytes (hit and selection tables come before map), so lines go through getline's heap
// buffer and the read stops once everything is found, or after REQUEST_JSON_READ_MAX bytes. false: no file
#define REQUEST_JSON_READ_MAX (64L << 20)
static bool ReadBundleInfo(const char *dir, BundleInfo *info)
{
    memset(info, 0, sizeof(*info));
    char path[1400];
    snprintf(path, sizeof(path), "%srequest.json", dir);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    long total = 0;
    enum { TOP_OTHER, TOP_CAMERA, TOP_MAP } top = TOP_OTHER;
    bool eye = false, yaw = false, pitch = false, map = false, slug = false;
    while (!(slug && map && eye && yaw && pitch) && total < REQUEST_JSON_READ_MAX && (len = getline(&line, &cap, f)) > 0) {
        total += (long)len;
        // A top-level key: 2 spaces, then a quote
        if (len > 3 && line[0] == ' ' && line[1] == ' ' && line[2] == '"') {
            top = strncmp(line + 2, "\"camera\":", 9) == 0 ? TOP_CAMERA : strncmp(line + 2, "\"map\":", 6) == 0 ? TOP_MAP : TOP_OTHER;
            if (strncmp(line + 2, "\"slug\": \"", 9) == 0) slug = JsonStringValue(line + 11, info->slug, (int)sizeof(info->slug));
            continue;
        }
        if (strncmp(line, "    \"", 5) != 0) continue;
        const char *key = line + 4;
        if (top == TOP_MAP && strncmp(key, "\"path\": \"", 9) == 0) map = JsonStringValue(key + 9, info->map, (int)sizeof(info->map));
        else if (top == TOP_CAMERA && strncmp(key, "\"eye\": [", 8) == 0)
            eye = sscanf(key + 8, "%f , %f , %f", &info->eye.x, &info->eye.y, &info->eye.z) == 3;
        else if (top == TOP_CAMERA && strncmp(key, "\"yawDeg\": ", 10) == 0) yaw = sscanf(key + 10, "%f", &info->yawDeg) == 1;
        else if (top == TOP_CAMERA && strncmp(key, "\"pitchDeg\": ", 12) == 0) pitch = sscanf(key + 12, "%f", &info->pitchDeg) == 1;
    }
    free(line);
    if (fclose(f) != 0) TraceLog(LOG_WARNING, "monolith: %s: %s", path, strerror(errno));
    info->hasCamera = eye && yaw && pitch;
    return true;
}

// The time stamp an id starts with ("YYYY-MM-DD_HHMMSS_<slug>"), local time; 0 if it has none
static time_t IdStamp(const char *id)
{
    char iso[20];
    if (strlen(id) < 17 || id[10] != '_') return 0;
    snprintf(iso, sizeof(iso), "%.10sT%.2s:%.2s:%.2s", id, id + 11, id + 13, id + 15);
    return ParseStamp(iso);
}

// Adds the bundle `id` to the list if it is unfinished, or finished less than DONE_SHOW_TIME s ago. now: time(NULL);
// how: the log's word ("restored" at startup, "picked up" for a bundle another process wrote, found while running)
static void RestoreBundle(const char *id, time_t now, const char *how)
{
    char dir[1300];
    if (snprintf(dir, sizeof(dir), "%s%s/", requestsDir, id) >= (int)sizeof(dir)) return;
    char word[16];
    time_t at;
    if (ReadStateFile(dir, word, (int)sizeof(word), &at) != 0) return;
    bool final = StateFinal(word);
    if (!final && !StateOpen(word)) return;                     // (a state this editor doesn't know)
    if (final && (!at || difftime(now, at) >= DONE_SHOW_TIME)) return;
    BundleInfo info;
    ReadBundleInfo(dir, &info);
    OpenRequest *q = NewSlot();
    if (!q) { TraceLog(LOG_WARNING, "monolith: out of memory restoring request %s", id); return; }
    q->queue = true;
    snprintf(q->id, sizeof(q->id), "%s", id);
    // (the slug from request.json, else the id after its stamp)
    snprintf(q->slug, sizeof(q->slug), "%s", info.slug[0] ? info.slug : strlen(id) > 18 ? id + 18 : id);
    snprintf(q->dir, sizeof(q->dir), "%s", dir);
    snprintf(q->state, sizeof(q->state), "%s", word);
    if (info.map[0]) AbsPath(info.map, q->map, sizeof(q->map));
    if (info.hasCamera) {
        q->eye = info.eye;
        q->yaw = info.yawDeg * DEG2RAD;
        q->pitch = info.pitchDeg * DEG2RAD;
        q->hasView = true;
    }
    // The timer counts from the real submit: its stamp (the id's), mapped onto clockTime
    time_t submitted = IdStamp(id);
    q->submitTime = clockTime - (submitted ? fmax(difftime(now, submitted), 0.0) : 0.0);
    char *cancel = MonoStrf("%scancel", dir);
    q->cancelAsked = cancel && FileExists(cancel);
    free(cancel);
    if (final) {
        // Finished while the editor was closed: shown and fading by its age. R doesn't fly to it (lastDoneSeq is
        // left alone): the developer hasn't seen it finish
        q->done = true;
        q->doneTime = clockTime - fmax(difftime(now, at), 0.0);
        if (!ReadFirstLine(q, "result.md", NULL, q->summary, (int)sizeof(q->summary)))
            snprintf(q->summary, sizeof(q->summary), "%s (no result.md)", word);
    } else {
        ReadAsked(q);
        ReadProgress(q);        // (a --shot run polls never)
    }
    TraceLog(LOG_INFO, "monolith: request %s %s [%d]: %s%s", q->id, how, q->number, word, q->cancelAsked ? " (cancel asked)" : "");
}

void LauncherRestore(void)
{
    if (!AiCurrent()) {
        MsgSetf(&eventNote, "%s", UnknownProgram());
        TraceLog(LOG_WARNING, "monolith: %s", MsgText(&eventNote));
        eventFresh = eventWarn = true;
    }
    if (!QueueMode()) return;       // per-request bundles have no state file
    InitPaths();
    launcherActive = true;
    BundleIds b;
    ListBundles(&b);
    time_t now = time(NULL);
    int before = 0, after = 0;
    for (int i = 0; i < reqCount; i++) before += Listed(&reqs[i]);
    for (int i = 0; i < b.count; i++) RestoreBundle(b.ids[i], now, "restored");
    for (int i = 0; i < reqCount; i++) after += Listed(&reqs[i]);
    FreeBundleIds(&b);
    // The coordinator line needs the lock's state now, not at the first poll (a --shot run polls never)
    coord.alive = after > before ? CoordinatorAlive() : coord.alive;
    if (after > before) TraceLog(LOG_INFO, "monolith: %d request%s restored from %s; coordinator %s", after - before,
                                 after - before == 1 ? "" : "s", requestsDir, coord.alive == 1 ? "running" : "not running");
}

// Is a coordinator running (does anyone hold its lock)?
static bool CoordinatorAlive(void)
{
    char path[1300];
    snprintf(path, sizeof(path), "%slock", coordDir);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return false;                   // no requests folder: nobody runs
    bool held = flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    if (close(fd) != 0)                         // (drops the lock if we just took it)
        fprintf(stderr, "monolith: %s: %s\n", path, strerror(errno));
    return held;
}

static bool CoordinatorStarting(void)
{
    return coord.tried && !coord.failed && clockTime - coord.startTime < COORD_START_TIME && !coord.term.exited;
}

// Listed coordinator-mode requests that aren't finished yet
static int OpenQueueRequests(void)
{
    int n = 0;
    for (int i = 0; i < reqCount; i++) n += Listed(&reqs[i]) && reqs[i].queue && !reqs[i].done;
    return n;
}

static unsigned char StartCoordinator(void);

// requests/.coordinator/account ("<label> <YYYY-MM-DDTHH:MM:SS>", written by StartCoordinator): the
// running coordinator's account (0 = main, also when the file is missing or names no account of
// ours) and its start (*started; 0 = unknown)
static int CoordinatorAccount(time_t *started)
{
    *started = 0;
    char *path = MonoStrf("%saccount", coordDir);
    FILE *f = path ? fopen(path, "rb") : NULL;
    free(path);
    if (!f) return 0;
    char line[256] = "";
    if (!fgets(line, sizeof(line), f)) line[0] = 0;
    if (fclose(f) != 0) TraceLog(LOG_WARNING, "monolith: %saccount: %s", coordDir, strerror(errno));
    size_t len = strcspn(line, " \n");
    int i = AccountByLabel(line, len);
    if (line[len] == ' ') *started = ParseStamp(line + len + 1);
    return i < 0 ? 0 : i;
}

// The pid in requests/.coordinator/pid (COORDINATOR_WRAPPER), if it is still that wrapper: its
// /proc/<pid>/cmdline names our lock file. 0 when unknown.
static pid_t CoordinatorPid(void)
{
    char path[1400], lock[1300];
    snprintf(path, sizeof(path), "%spid", coordDir);
    snprintf(lock, sizeof(lock), "%slock", coordDir);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    long pid = 0;
    if (fscanf(f, "%ld", &pid) != 1) pid = 0;
    if (fclose(f) != 0) TraceLog(LOG_WARNING, "monolith: %s: %s", path, strerror(errno));
    if (pid <= 1) return 0;
    snprintf(path, sizeof(path), "/proc/%ld/cmdline", pid);
    if (!(f = fopen(path, "rb"))) return 0;
    // cmdline: NUL-separated words; one of them must be the lock path
    bool ours = false;
    char word[1300];
    int n = 0;
    for (int ch; (ch = fgetc(f)) != EOF; ) {
        if (ch) { if (n < (int)sizeof(word) - 1) word[n++] = (char)ch; continue; }
        word[n] = 0;
        ours |= strcmp(word, lock) == 0;
        n = 0;
    }
    if (fclose(f) != 0) TraceLog(LOG_WARNING, "monolith: %s: %s", path, strerror(errno));
    return ours ? (pid_t)pid : 0;
}

// SIGTERM / SIGKILL to the coordinator wrapper's process group (the terminal started it as a session
// of its own: the wrapper, claude and its shells), else to the wrapper alone
static void SignalCoordinator(pid_t pid, int sig)
{
    if (kill(-pid, sig) != 0 && kill(pid, sig) != 0)
        TraceLog(LOG_WARNING, "monolith: cannot signal the coordinator (pid %d): %s", (int)pid, strerror(errno));
    else TraceLog(LOG_INFO, "monolith: %s sent to the coordinator (pid %d)", sig == SIGKILL ? "SIGKILL" : "SIGTERM", (int)pid);
}

// The usage-limit switch (docs/request-queue.md, "Usage limit and the fallback account"), every
// lock test while a fallback is configured: a limit line for the running coordinator's account that is
// newer than its start stops it (SIGTERM, SIGKILL after CLOSE_GRACE s); once the lock is free a new one
// starts on AccountChoose's account, and request-queue start recovers what the old one held.
static void CoordinatorLimitCheck(int alive)
{
    AccountsRefresh();
    if (coord.switching) {
        if (!alive) {
            coord.switching = false;
            coord.killSent = false;
            // (the HUD's coordinator and account lines say it from now on; the event note is the
            // classifier's)
            coord.startTime = clockTime - COORD_START_TIME - 1.0;   // (the old one is gone: not "starting" any more)
            StartCoordinator();
            TraceLog(LOG_INFO, "monolith: usage limit on %s: the coordinator restarted on %s", accounts[coord.switchFrom].label,
                     accounts[coord.account].label);
        } else if (!coord.killSent && clockTime - coord.switchTime > CLOSE_GRACE) {
            pid_t pid = CoordinatorPid();
            if (pid > 0) SignalCoordinator(pid, SIGKILL);
            coord.killSent = true;
        }
        return;
    }
    if (alive != 1) { coord.stuck = false; return; }
    time_t started;
    int acc = CoordinatorAccount(&started);
    coord.account = acc;
    const Account *a = &accounts[acc];
    if (!a->sessionLimitAt || a->sessionLimitAt < started || a->sessionLimitAt <= coord.handled) return;
    coord.handled = a->sessionLimitAt;
    // Only to an account that isn't limited: with every account limited, switching to the one that
    // resets first would stop and start coordinators in turn, each new limit line moving its reset
    int next = AccountChoose();
    if (next == acc || accounts[next].limitedUntil > time(NULL)) {
        TraceLog(LOG_WARNING, "monolith: usage limit on %s, and every other account is limited too: the coordinator stays", a->label);
        return;
    }
    pid_t pid = CoordinatorPid();
    if (pid <= 0) {
        coord.stuck = true;
        TraceLog(LOG_WARNING, "monolith: usage limit on %s, but the coordinator's pid is unknown: close its terminal by hand", a->label);
        return;
    }
    TraceLog(LOG_INFO, "monolith: usage limit on %s: stopping the coordinator, the next one runs on %s", a->label, accounts[next].label);
    SignalCoordinator(pid, SIGTERM);
    coord.switching = true;
    coord.stuck = false;
    coord.switchFrom = acc;
    coord.switchTo = next;
    coord.switchTime = clockTime;
}

// Bundles another process wrote (a chat submit, an organize bundle made by build/tools/request-queue, an editor run in
// another process; docs/request-queue.md sections 5a and 5c) are learned from disk: every lock test (CoordinatorCheck,
// every COORD_CHECK_INTERVAL s in coordinator mode, also in an editor that submitted nothing) lists the requests folder
// (one level, no recursion) and adds each bundle with a state file that isn't listed yet and is open (queued, claimed,
// question, approval) or finished less than DONE_SHOW_TIME s ago, as LauncherRestore does, so the HUD shows it and
// CTRL+K n cancels it. Open, not only queued: the coordinator may claim it before the next test. Every id looked at
// once and settled (picked up, or found final and old, or unknown) goes into `pickedUpSettled` (a heap list, freed by
// LauncherShutdown) and is never read again, so a test costs one readdir plus a few reads for new bundles, and a
// cancelled one that left the list isn't added twice. An id without a state file yet (still being written) is looked
// at again next time: request.json is the last file before the state, so only a folder that has it (and, a minute
// old, still no state: a per-request bundle) is settled. Its age alone says nothing: the folder's time doesn't
// move while the classifier runs or the submitting process is stopped. A bundle without a camera (an organize
// bundle) is listed without a view.

// Remembers an id as settled (out of memory: it is only looked at again)
static void PickedUpSettle(const char *id)
{
    char *copy = MonoStrf("%s", id);
    char **slot = copy ? MS_PUSH(pickedUpSettled, pickedUpSettledCount, pickedUpSettledCap) : NULL;
    if (slot) *slot = copy;
    else free(copy);
}

// Adds the bundles on disk that aren't listed yet (the comment above); from CoordinatorCheck
static void PickUpForeignBundles(void)
{
    DIR *d = opendir(requestsDir);
    if (!d) return;
    time_t now = time(NULL);
    for (struct dirent *e; (e = readdir(d)); ) {
        const char *id = e->d_name;
        if (id[0] == '.') continue;
        // (a closed entry still knows its id: a bundle the developer closed isn't listed again)
        bool known = false;
        for (int i = 0; i < reqCount && !known; i++) known = reqs[i].used && strcmp(reqs[i].id, id) == 0;
        for (int i = 0; i < pickedUpSettledCount && !known; i++) known = strcmp(pickedUpSettled[i], id) == 0;
        if (known) continue;
        char *dir = MonoStrf("%s%s/", requestsDir, id);
        char word[16];
        time_t at;
        unsigned char r = dir ? ReadStateFile(dir, word, (int)sizeof(word), &at) : 1;
        struct stat st;
        if (r == 0) {
            // (a state: decided now, whatever it is; RestoreBundle leaves out old finished ones)
            RestoreBundle(id, now, "picked up");
            PickedUpSettle(id);
        } else if (r == 1 && dir && stat(dir, &st) == 0 && difftime(now, st.st_mtime) > 60.0) {
            // no state file a minute after the folder last changed, and complete: a per-request bundle, so not
            // looked at again. Without request.json it may still be classifying (the comment above)
            char *json = MonoStrf("%srequest.json", dir);
            if (json && FileExists(json)) PickedUpSettle(id);
            free(json);
        }
        free(dir);
    }
    if (closedir(d) != 0) TraceLog(LOG_WARNING, "monolith: %s: %s", requestsDir, strerror(errno));
}

static void CoordinatorCheck(void)
{
    if (!QueueMode()) return;
    // Every COORD_CHECK_INTERVAL s: the pickup of other processes' bundles runs always (an editor that submitted nothing
    // lists a chat session's requests too); the lock test and the accounts' checks only while the queue is in use
    bool relevant = coord.tried || coord.alive == 1 || coord.switching;
    for (int i = 0; i < reqCount && !relevant; i++) relevant = Listed(&reqs[i]) && reqs[i].queue;
    coord.checkTimer -= POLL_INTERVAL;
    if (coord.checkTimer > 0.0f && (coord.alive >= 0 || !relevant)) return;
    coord.checkTimer = COORD_CHECK_INTERVAL;
    PickUpForeignBundles();
    // (a pickup made the queue relevant)
    for (int i = 0; i < reqCount && !relevant; i++) relevant = Listed(&reqs[i]) && reqs[i].queue;
    if (!relevant) return;
    int alive = CoordinatorAlive();
    if (alive != coord.alive) TraceLog(LOG_INFO, "monolith: coordinator %s", alive ? "running" : "not running");
    coord.alive = alive;
    AccountsInit();
    if (AccountsActive()) CoordinatorLimitCheck(alive);
}

// The accounts' HUD line, NULL for none: a malformed setting, or which accounts are limited
static const char *AccountLine(Color *c)
{
    if (MsgText(&accountWarn)[0]) { *c = UI_WARN; return MsgText(&accountWarn); }
    if (!AccountsActive()) return NULL;
    time_t now = time(NULL);
    int limited = 0, soonest = -1;
    for (int i = 0; i < accountCount; i++)
        if (accounts[i].limitedUntil > now) {
            limited++;
            if (soonest < 0 || accounts[i].limitedUntil < accounts[soonest].limitedUntil) soonest = i;
        }
    if (!limited) return NULL;
    *c = UI_WARN;
    if (limited == accountCount) return TextFormat("all accounts limited; %s resets %s", accounts[soonest].label, ResetText(accounts[soonest].limitedUntil));
    if (accounts[0].limitedUntil > now) return TextFormat("main account limited until %s", ResetText(accounts[0].limitedUntil));
    return TextFormat("%s limited until %s", accounts[soonest].label, ResetText(accounts[soonest].limitedUntil));
}

static const char *CoordinatorLine(Color *c)
{
    if (!QueueMode()) return NULL;
    int listed = 0, queued = 0, running = 0;
    for (int i = 0; i < reqCount; i++) {
        const OpenRequest *q = &reqs[i];
        if (!Listed(q) || !q->queue) continue;
        listed++;
        if (q->done) continue;
        if (strcmp(q->state, "queued") == 0) queued++;
        else running++;
    }
    if (!listed) return NULL;
    *c = UI_TEXT;
    if (coord.switching) {
        *c = UI_WARN;
        return TextFormat("coordinator: usage limit on %s: restarting on %s ...", accounts[coord.switchFrom].label, accounts[coord.switchTo].label);
    }
    if (coord.alive == 1 && coord.stuck) {
        *c = UI_WARN;
        return TextFormat("coordinator: usage limit on %s; can't stop it from here: close its terminal (CTRL+SHIFT+K)", accounts[coord.account].label);
    }
    if (coord.alive == 1) {
        const char *on = AccountsActive() && coord.account > 0 ? TextFormat(" (fallback account %s)", accounts[coord.account].label) : "";
        if (!queued && !running) return TextFormat("coordinator: running%s, idle", on);
        return TextFormat("coordinator: running%s, %d queued, %d running", on, queued, running);
    }
    if (CoordinatorStarting()) return "coordinator: starting ...";
    *c = UI_WARN;
    if (coord.failed) return MsgText(&coord.failedLine);
    *c = UI_DIM;
    if (!queued && !running) return "coordinator: not running";
    return "coordinator: not running (the next request starts one; queued requests wait for it)";
}

static void CoordinatorTitle(char *out, int outSize)
{
    if (requestsHash) snprintf(out, outSize, "monolith-claude: coordinator %08x", requestsHash);
    else snprintf(out, outSize, "monolith-claude: coordinator");
}

// Value of --model for the coordinator; NULL when MONOLITH_CLAUDE_ARGS has its own --model
static const char *CoordinatorModel(void)
{
    ArgList a;
    if (!ClaudeArgs(&a, NULL, false)) return NULL;
    bool own = false;
    for (int i = 0; i < a.count; i++) own |= strcmp(a.tok[i], "--model") == 0 || strncmp(a.tok[i], "--model=", 8) == 0;
    FreeArgs(&a);
    return own ? NULL : EnvOr("MONOLITH_COORDINATOR_MODEL", "sonnet");
}

// Makes sure a coordinator runs or is starting; a few words for the HUD message go into the
// note. 0: runs or is starting; 1: could not start (the note says so, quoting why)
static unsigned char StartCoordinator(void)
{
    char lock[1300];
    MakeDirectory(coordDir);        // raylib: recursive, fine if it exists
    snprintf(lock, sizeof(lock), "%slock", coordDir);
    if (CoordinatorAlive()) {
        coord.alive = 1;
        MsgSetStatic(&note, "the coordinator takes it");
        return 0;
    }
    if (CoordinatorStarting()) { MsgSetStatic(&note, "the coordinator is starting"); return 0; }
    coord.tried = true;
    coord.startTime = clockTime;
    coord.failed = false;
    MsgFree(&coord.failedLine);
    coord.alive = 0;
    coord.checkTimer = 0.0f;

    char title[200];
    CoordinatorTitle(title, sizeof(title));
    int account = AccountChoose();
    char *prompt = MonoStrf("You are the monolith request coordinator. Read .claude/skills/coordinator/SKILL.md in the repository root "
                            "and follow it exactly. Requests folder: %s", requestsDir);
    if (prompt && AccountsActive()) {
        // One line for the developer: which account, and why not main
        char *more = account == 0 ? MonoStrf("%s\nAccount: main", prompt)
                   : accounts[0].limitedUntil > time(NULL)
                       ? MonoStrf("%s\nAccount: %s (the main account's usage limit was reached; it resets %s)", prompt,
                                  accounts[account].label, ResetText(accounts[0].limitedUntil))
                       : MonoStrf("%s\nAccount: %s", prompt, accounts[account].label);
        free(prompt);
        prompt = more;
    }
    if (!prompt) {
        coord.failed = true;
        MsgSetStatic(&coord.failedLine, "coordinator: not started: out of memory (the requests stay queued)");
        MsgSetStatic(&note, "the coordinator could not start: out of memory; the request stays queued");
        return 1;
    }
    if (AccountsActive()) {
        // requests/.coordinator/account: which account runs and since when (CoordinatorAccount)
        char stamp[32], path[1300];
        FormatStamp(time(NULL), stamp, sizeof(stamp));
        snprintf(path, sizeof(path), "%saccount", coordDir);
        char *line = MonoStrf("%s %s\n", accounts[account].label, stamp);
        if (!line || !WriteText(path, line)) TraceLog(LOG_WARNING, "monolith: cannot write %s", path);
        free(line);
        coord.account = account;
        coord.stuck = false;
    }
    TermWindow t = { 0 };
    char mark[160] = "";
    snprintf(mark, sizeof(mark), "%s", coord.term.mark);
    bool launched = Launch(title, mark, prompt, CoordinatorModel(), lock, account, &t);
    free(prompt);
    if (!launched) {
        coord.failed = true;
        MsgSetf(&coord.failedLine, "coordinator: not started: %s (the requests stay queued)", MS_LastError());
        MsgSetf(&note, "the coordinator could not start: %s; the request stays queued", MS_LastError());
        TraceLog(LOG_WARNING, "monolith: coordinator not started: %s", MS_LastError());
        return 1;
    }
    t.launched = true;
    coord.term = t;
    MsgSetStatic(&note, "starting the request coordinator in a new terminal");
    return 0;
}

// The bundle in q->dir is complete: queue it and make sure a coordinator runs.
// 0: queued, even if the coordinator couldn't start (note: "<what> queued [n] ..."); 1: not
// queued (err; logged)
static unsigned char QueueBundle(OpenRequest *q, const char *what, const char *model)
{
    q->queue = true;
    if (!WriteState(q->dir, "queued")) {
        MS_SetError("cannot write %sstate (disk full?)", q->dir);
        TraceLog(LOG_WARNING, "monolith: %s", MS_LastError());
        return 1;
    }
    snprintf(q->state, sizeof(q->state), "queued");
    TraceLog(LOG_INFO, "monolith: request %s queued", q->id);
    StartCoordinator();             // (its few words are in the note, quoted below)
    if (model) MsgSetf(&note, "%s queued [%d] (%s): %s (%s)", what, q->number, model, q->id, MsgText(&note));
    else MsgSetf(&note, "%s queued [%d]: %s (%s)", what, q->number, q->id, MsgText(&note));
    return 0;
}

// CTRL+K n on a queued / running request (LauncherCloseNumber, the same values):
// 0: cancelled / cancel already asked (note); 1: waiting for the number again (note);
// 3: the cancel file could not be written (err)
static unsigned char CancelRequest(OpenRequest *q)
{
    if (q->cancelAsked) {
        MsgSetf(&note, "%s: cancel already asked, waiting for the coordinator", q->slug);
        return 0;
    }
    ReadState(q);
    bool queued = strcmp(q->state, "queued") == 0;
    if (!queued && !(confirmSeq == q->seq && clockTime <= confirmUntil)) {
        confirmSeq = q->seq;
        confirmUntil = clockTime + CONFIRM_TIME;
        MsgSetf(&note, "press %d again to cancel running request %s", q->number == 10 ? 0 : q->number, q->slug);
        return 1;
    }
    if (confirmSeq == q->seq) confirmSeq = 0;
    char path[1400], stamp[32], line[64];
    Stamp(stamp, sizeof(stamp));
    snprintf(line, sizeof(line), "%s\n", stamp);
    snprintf(path, sizeof(path), "%scancel", q->dir);
    if (!WriteText(path, line)) {
        MS_SetError("cannot write %s", path);
        return 3;
    }
    q->cancelAsked = true;
    if (queued && !CoordinatorAlive() && !CoordinatorStarting()) {
        // Nobody else can: finish it here (result.md first, the HUD reads it on "cancelled")
        snprintf(path, sizeof(path), "%sresult.md", q->dir);
        WriteText(path, "Cancelled by the developer before it started\n\nNothing was changed.\n");
        WriteState(q->dir, "cancelled");
        MsgSetf(&note, "cancelled %s", q->slug);
    } else MsgSetf(&note, "cancelling %s (the coordinator %s)", q->slug, queued ? "skips it" : "stops its subagent and reports what changed");
    TraceLog(LOG_INFO, "monolith: %s", MsgText(&note));
    return 0;
}

// 0: closed, or told how (note; logged); 1: requests still open, press again (note);
// 2: no coordinator (note, a literal)
unsigned char LauncherCloseCoordinator(void)
{
    InitPaths();
    if (!QueueMode()) { MsgSetStatic(&note, "no coordinator (one terminal per request: MONOLITH_LAUNCH=per-request)"); return 2; }
    bool alive = CoordinatorAlive();
    if (!alive && !(coord.term.launched && !coord.term.exited)) {
        MsgSetStatic(&note, "no coordinator running");
        return 2;
    }
    int open = OpenQueueRequests();
    bool confirmed = coord.confirmUntil > 0.0 && clockTime <= coord.confirmUntil;
    if (open && !confirmed) {
        coord.confirmUntil = clockTime + CONFIRM_TIME;
        MsgSetf(&note, "%d request%s queued or running: CTRL+SHIFT+K again closes the coordinator anyway (the next one takes them up)",
                open, open == 1 ? "" : "s");
        return 1;
    }
    coord.confirmUntil = 0.0;
    CloseOutcome o = CloseTerm(&coord.term, "the coordinator");
    if (o == CLOSED_WINDOW) MsgSetStatic(&note, "closed the coordinator");
    else if (alive) MsgSetStatic(&note, "the coordinator runs, but its window can't be closed from here (not started by this editor run, or no i3 / sway): close it by hand");
    else MsgSetStatic(&note, "the coordinator's window is already gone");
    coord.alive = -1;               // test the lock again at the next poll
    TraceLog(LOG_INFO, "monolith: %s", MsgText(&note));
    return 0;
}

// #endregion

// ======================================================================================
// #region Classifying (the AI classifier's runs, docs/request-queue.md "Models")
// ======================================================================================
// A request without an override is computed and its images written at submit time, then waits
// here while its classifier runs: request.md, request.json and state are written only once the
// classifier has answered (or failed), so the coordinator never sees an unclassified bundle.
// LauncherUpdate polls every run once per frame (ClassifierPoll: waitpid WNOHANG, never a wait).

// A request whose classifier runs
typedef struct {
    long seq;                   // its OpenRequest (seq)
    Classifier run;
    int account;                // the account it runs on (accounts[]; region "Accounts")
    ModelChoice model;          // the overrides' findings; the tier once the run is done
    BundleText text;            // the bundle without its model, rendered at submit time
} Pending;

static Pending *pending;        // heap; the order doesn't matter (a finished one is swapped out)
static int pendingCount, pendingCap;

static OpenRequest *RequestBySeq(long seq)
{
    for (int i = 0; i < reqCount; i++) if (reqs[i].used && reqs[i].seq == seq) return &reqs[i];
    return NULL;
}

static int PendingOf(const OpenRequest *q)
{
    for (int i = 0; i < pendingCount; i++) if (pending[i].seq == q->seq) return i;
    return -1;
}

// Frees pending entry i and moves the last one into its place
static void DropPending(int i)
{
    ClassifierFree(&pending[i].run);
    ModelChoiceFree(&pending[i].model);
    FreeBundleText(&pending[i].text);
    pending[i] = pending[--pendingCount];
}

static unsigned char FinishBundle(OpenRequest *q, const BundleText *t, const ModelChoice *m);

// Pending entry i's model is final: write and queue (or send) its bundle, keep the outcome as the
// event note, drop the entry
static void FinishPending(int i)
{
    Pending *p = &pending[i];
    OpenRequest *q = RequestBySeq(p->seq);
    if (q) {
        q->classifying = false;
        unsigned char r = FinishBundle(q, &p->text, &p->model);
        MsgSetf(&eventNote, "%s", r == 0 ? MsgText(&note) : MS_LastError());     // 0: queued / sent
        eventWarn = r != 0;
        eventFresh = true;
    }
    DropPending(i);
}

// From LauncherUpdate, every call: the runs that ended since the last one
static void PollClassifiers(void)
{
    for (int i = 0; i < pendingCount; ) {
        if (ClassifierPoll(&pending[i].run) == 0) { i++; continue; }     // 0: still running
        if (ClassifierFallback(&pending[i].run, &pending[i].account) == 0) { i++; continue; }    // 0: again, on the next account
        ModelFromClassifier(&pending[i].model, &pending[i].run);
        ModelAccount(&pending[i].model, pending[i].account);
        FinishPending(i);       // (the last entry moves into i)
    }
}

bool LauncherClassifying(void) { return pendingCount > 0; }

// Quitting: every classifier still running is stopped and its bundle queued on the default tier
static void FlushPending(void)
{
    while (pendingCount > 0) {
        ClassifierKill(&pending[0].run, "editor quit while classifying");
        ModelFromClassifier(&pending[0].model, &pending[0].run);
        ModelAccount(&pending[0].model, pending[0].account);
        FinishPending(0);
    }
    free(pending);
    pending = NULL;
    pendingCap = 0;
}

// CTRL+K n on a request still classifying (LauncherCloseNumber): its classifier is killed and the
// request dropped like a queued one no coordinator has seen: the bundle is written (default tier,
// "cancelled while classifying"), then cancel, result.md and state = cancelled. 0: cancelled (note)
static unsigned char CancelClassifying(OpenRequest *q)
{
    int i = PendingOf(q);
    q->classifying = false;
    q->queue = true;            // (LauncherUpdate reads its state from now on: "cancelled")
    q->cancelAsked = true;
    if (i >= 0) {
        Pending *p = &pending[i];
        ClassifierKill(&p->run, "cancelled while classifying");
        ModelFromClassifier(&p->model, &p->run);
        ModelAccount(&p->model, p->account);
        if (!WriteBundleFiles(q->dir, q->slug, &p->text, &p->model))
            TraceLog(LOG_WARNING, "monolith: cannot write the request bundle %s (disk full?)", q->dir);
        DropPending(i);
    }
    // result.md and the final state first, then cancel: a watcher (request-queue wait) never sees a
    // cancel on a bundle that has no final state yet
    char path[1400], stamp[32], line[64];
    snprintf(path, sizeof(path), "%sresult.md", q->dir);
    WriteText(path, "Cancelled by the developer before it started (while its model was being chosen)\n\nNothing was changed.\n");
    WriteState(q->dir, "cancelled");
    Stamp(stamp, sizeof(stamp));
    snprintf(line, sizeof(line), "%s\n", stamp);
    snprintf(path, sizeof(path), "%scancel", q->dir);
    WriteText(path, line);
    MsgSetf(&note, "cancelled %s (it was still classifying)", q->slug);
    TraceLog(LOG_INFO, "monolith: %s", MsgText(&note));
    return 0;
}

const char *LauncherEventNote(bool *warning)
{
    if (!eventFresh) return NULL;
    eventFresh = false;
    if (warning) *warning = eventWarn;
    return MsgText(&eventNote);
}

void LauncherClassify(const ModelQuery *q, ModelChoice *out)
{
    InitPaths();
    if (LauncherChooseModel(q, out) == 0) return;       // 0: an override decided
    // The classifier's three files go into a temporary folder, removed afterwards
    // (in the project's scratch folder, src/scratch.h)
    char *tmpl = MonoScratchTemp("monolith-classify");
    if (!tmpl) {
        int e = errno;
        char *want = MonoScratchWanted();
        char *why = MonoStrf("AI classifier failed (no temporary folder in the scratch folder %s: %s)",
                             want ? want : "$MONOLITH_TMP / ~/tmp-work", strerror(e));
        ModelWithout(out, "failed", why ? why : "AI classifier failed (no temporary folder)");
        free(why);
        free(want);
        return;
    }
    char *real = realpath(tmpl, NULL);      // (absolute: the classifier may run in another folder)
    char *dir = real ? MonoStrf("%s/", real) : NULL;
    free(real);
    Classifier c = { 0 };
    int account = 0;
    if (dir && StartClassifier(&c, out, q, dir, &account) == 0) {     // 0: running
        do ClassifierWait(&c); while (ClassifierFallback(&c, &account) == 0);   // (again on the next account after a limit)
        ModelFromClassifier(out, &c);
        ModelAccount(out, account);
    } else if (!dir) ModelWithout(out, "failed", "AI classifier failed (out of memory)");
    ClassifierFree(&c);
    static const char *const FILES[] = { "classifier-input.txt", "classifier.json", "classifier.log", "classifier-schema.json" };
    for (int k = 0; k < 4; k++) {
        char *f = MonoStrf("%s/%s", tmpl, FILES[k]);
        if (f) unlink(f);
        free(f);
    }
    for (int i = 0; i < accountCount; i++) {        // (a limited run's answer, ClassifierFallback)
        char *f = MonoStrf("%s/classifier-%s-limit.json", tmpl, accounts[i].label);
        if (f) unlink(f);
        free(f);
    }
    rmdir(tmpl);
    free(dir);
    free(tmpl);
}

// #endregion

// ======================================================================================
// #region Submit
// ======================================================================================

// The prompt on a per-request terminal's command line: a fixed text naming the bundle, never
// user text
static void RequestPrompt(const char *id, char *out, int outSize)
{
    snprintf(out, outSize, "Map edit request: read requests/%s/request.md and carry it out.", id);
}

// Who chose the model, after the queued / sent note: " (AI: <reason>)", " (AI classifier failed
// (...))", " (classifier off ...)"; nothing for an override (the note names the model)
static void NoteModel(const ModelChoice *m)
{
    if (!m->classifier || strcmp(m->classifier, "override") == 0) return;
    bool other = m->classifierAccount[0] && strcmp(m->classifierAccount, "main") != 0;
    if (strcmp(m->classifier, "ai") == 0 && other) MsgAppendf(&note, " (AI on %s: %s)", m->classifierAccount, MsgText(&m->reason));
    else if (strcmp(m->classifier, "ai") == 0) MsgAppendf(&note, " (AI: %s)", MsgText(&m->reason));
    else MsgAppendf(&note, " (%s)", MsgText(&m->reason));
}

// A request whose terminal didn't open: the command that runs it, in the log
static void LogByHand(const ModelChoice *m, const char *prompt)
{
    if (!m->program->runner) {
        TraceLog(LOG_WARNING, "monolith: run it by hand: cd '%s' && claude --model %s \"%s\"", rootDir, m->name, prompt);
        return;
    }
    AiArgs a = { 0 };
    MonoMsg line = { 0 };
    AiInteractiveArgs(m->program, &a, m->program->command, m->name, prompt);
    for (size_t i = 0; i < a.count; i++) {
        char word[600];         // (fixed flags, the model's name and RequestPrompt's text)
        ShellQuote(a.items[i], word, sizeof(word));
        MsgAppendf(&line, " %s", word);
    }
    TraceLog(LOG_WARNING, "monolith: run it by hand: cd '%s' &&%s", rootDir, MsgText(&line));
    MsgFree(&line);
    AiArgsFree(&a);
}

// The bundle's model is known: writes request.md and request.json, then queues the bundle
// (coordinator mode) or opens its terminal (per-request mode).
// 0: queued / sent (note); 1: not (err, logged)
static unsigned char FinishBundle(OpenRequest *q, const BundleText *t, const ModelChoice *m)
{
    TraceLog(LOG_INFO, "monolith: request %s: model %s (%s tier, classifier %s: %s)", q->id, ModelChoiceName(m), MsgNameOr(ModelTierName(m->tier)),
             m->classifier ? m->classifier : "?", MsgText(&m->reason));
    if (!WriteBundleFiles(q->dir, q->slug, t, m)) {
        MS_SetError("cannot write the request bundle %s (disk full?)", q->dir);
        TraceLog(LOG_WARNING, "monolith: %s", MS_LastError());
        q->closed = true;           // off the list: nothing will ever run it
        return 1;
    }
    // Coordinator mode: queued even when the coordinator can't start (the next one takes
    // it), so the prompt box closes; a second Enter would only queue it twice
    if (QueueMode()) {
        if (QueueBundle(q, "request", ModelChoiceName(m)) != 0) return 1;     // (err; logged)
    } else {
        char title[300], mark[160], prompt[300];
        RequestTitle(q->id, q->slug, title, sizeof(title));
        snprintf(mark, sizeof(mark), "_monolith_%s", q->id);
        RequestPrompt(q->id, prompt, sizeof(prompt));
        q->term.launched = Launch(title, mark, prompt, m->addFlag ? m->name : NULL, NULL, AccountChoose(), &q->term);
        if (!q->term.launched) {
            MS_SetError("launch failed: %s. Bundle kept: %s", MS_LastError(), q->dir);
            TraceLog(LOG_WARNING, "monolith: %s", MS_LastError());
            LogByHand(m, prompt);
            return 1;
        }
        MsgSetf(&note, "request sent (%s): %s (%s opens in a new terminal)", ModelChoiceName(m), q->id, m->program->title);
    }
    NoteModel(m);
    if (m->droppedModelArg) MsgAppendf(&note, "; a --model without a name in MONOLITH_CLAUDE_ARGS was ignored");
    return 0;
}

void LauncherSetFromChat(bool fromChat) { chatSubmit = fromChat; }

// 0: queued / sent / classifying (note); 1: not sent (err, logged where the old message was)
unsigned char LauncherSubmit(const DesignRequest *req, Image view, Image marked, Image sketch)
{
    if (MS_CompiledSource(scene, NULL) != MS_SOURCE_TEXT) {
        MS_SetError("%s is a compiled map: requests change the map's text (load its .map)", scene->path);
        return 1;
    }
    InitPaths();
    if (!AiCurrent()) {
        TraceLog(LOG_WARNING, "monolith: %s", UnknownProgram());
        return 1;
    }
    launcherActive = true;
    Bundle *Bp = calloc(1, sizeof(Bundle));
    if (!Bp) { MS_SetError("out of memory"); return 1; }
    unsigned char result = 1;
    BundleText text = { 0 };
    Classifier run = { 0 };
#define B (*Bp)

    // Folder name: local time stamp + slug, made unique if a request with the same
    // name was submitted within the same second
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char stamp[32] = "0000-00-00_000000";
    if (tm) {
        strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H%M%S", tm);
        strftime(B.created, sizeof(B.created), "%Y-%m-%d %H:%M:%S", tm);
    }
    // The overrides first: they decide the prompt written to the bundle (an @token is stripped)
    ModelQuery mq = { .prompt = req->prompt, .boxes = scene->boxCount, .models = scene->modelCount, .brief = scene->brief[0] != 0,
                      .selected = req->selectedCount, .regions = req->regionCount, .volumes = req->volumeCount,
                      .sketches = req->sketchCount, .snips = SnipCount(req),
                      .hit = req->hit.obj.kind != MS_OBJ_NONE };
    ModelChoice model;
    unsigned char decided = LauncherChooseModel(&mq, &model);     // 0: an override decided
    B.userPrompt = req->prompt + model.promptSkip;
    B.fromChat = chatSubmit;
    B.afterOlder = model.afterOlder;
    MakeSlug(B.userPrompt, B.slug, sizeof(B.slug));

    MakeDirectory(requestsDir);     // raylib: recursive, fine if it exists
    char dir[1300];
    bool made = false;
    for (int n = 1; n < 100 && !made; n++) {
        if (n == 1) snprintf(B.id, sizeof(B.id), "%s_%s", stamp, B.slug);
        else snprintf(B.id, sizeof(B.id), "%s_%s-%d", stamp, B.slug, n);
        snprintf(dir, sizeof(dir), "%s%s", requestsDir, B.id);
        if (MakeDir(dir) == 0) made = true;
        else if (errno != EEXIST) break;
    }
    if (!made) {
        MS_SetError("cannot create a request folder in %s: %s", requestsDir, strerror(errno));
        TraceLog(LOG_WARNING, "monolith: %s", MS_LastError());
        goto done;
    }
    strcat(dir, "/");

    if (!BuildBundle(&B, req) || !RenderBundleText(&B, &text)) {
        MS_SetError("out of memory (bundle %s not written)", dir);
        goto done;
    }

    bool ok = true;
    char path[1400];
    snprintf(path, sizeof(path), "%sview.png", dir);
    if (view.data) ok &= PngWrite(view, path);
    snprintf(path, sizeof(path), "%sview-marked.png", dir);
    if (marked.data) ok &= PngWrite(marked, path);
    snprintf(path, sizeof(path), "%ssketch.png", dir);
    if (sketch.data && req->sketchCount > 0) ok &= PngWrite(sketch, path);
    // 3D snips: snip-<n>-<side>.png (rendered by the caller into the volume's images)
    for (int i = 0; i < req->volumeCount; i++)
        for (int k = 0; req->volumes[i].snip && k < SNIP_VIEW_COUNT; k++) {
            if (!req->volumes[i].images[k].data) continue;
            snprintf(path, sizeof(path), "%ssnip-%d-%s.png", dir, i + 1, req->volumes[i].views[k].side);
            ok &= PngWrite(req->volumes[i].images[k], path);
        }
    // One crop per region, from view.png's pixels
    for (int i = 0; i < req->regionCount && view.data; i++) {
        Rectangle r = req->regions[i].rect;
        float x0 = Clamp(r.x, 0.0f, (float)view.width), y0 = Clamp(r.y, 0.0f, (float)view.height);
        float x1 = Clamp(r.x + r.width, 0.0f, (float)view.width), y1 = Clamp(r.y + r.height, 0.0f, (float)view.height);
        if (x1 - x0 < 1.0f || y1 - y0 < 1.0f) continue;
        Image crop = ImageFromImage(view, (Rectangle){ x0, y0, x1 - x0, y1 - y0 });
        snprintf(path, sizeof(path), "%sregion-%d.png", dir, i + 1);
        ok &= PngWrite(crop, path);
        UnloadImage(crop);
    }
    if (!ok) {
        MS_SetError("cannot write the request bundle %s (disk full?)", dir);
        TraceLog(LOG_WARNING, "monolith: %s", MS_LastError());
        goto done;
    }

    OpenRequest *q = NewSlot();
    if (!q) { MS_SetError("out of memory. Bundle kept: %s", dir); goto done; }
    snprintf(q->id, sizeof(q->id), "%s", B.id);
    snprintf(q->slug, sizeof(q->slug), "%s", B.slug);
    snprintf(q->dir, sizeof(q->dir), "%s", dir);
    snprintf(q->map, sizeof(q->map), "%s", B.mapPath);
    q->submitTime = clockTime;
    q->eye = req->eye;
    q->yaw = req->yaw;
    q->pitch = req->pitch;
    q->hasView = true;

    // No override: the AI classifier decides, and LauncherUpdate finishes the bundle when it has
    mq.package = BaseName(B.package);
    int account = 0;
    if (decided == 1 && StartClassifier(&run, &model, &mq, dir, &account) == 0) {     // 0: running
        Pending *p = MS_PUSH(pending, pendingCount, pendingCap);
        if (p) {
            *p = (Pending){ .seq = q->seq, .run = run, .account = account, .model = model, .text = text };
            memset(&run, 0, sizeof(run));       // (now the entry's)
            memset(&model, 0, sizeof(model));
            memset(&text, 0, sizeof(text));
            q->classifying = true;
            MsgSetf(&note, "request classifying [%d]: %s", q->number, B.id);
            TraceLog(LOG_INFO, "monolith: request %s classifying", B.id);
            result = 0;
            goto done;
        }
        ClassifierKill(&run, "AI classifier failed (out of memory)");
        ModelFromClassifier(&model, &run);
    }
    result = FinishBundle(q, &text, &model);
done:
#undef B
    ClassifierFree(&run);
    ModelChoiceFree(&model);
    FreeBundleText(&text);
    FreeBundle(Bp);
    return result;
}

int LauncherOpenOnMap(const char *mapPath, int *newest)
{
    char abs[1024];
    AbsPath(mapPath, abs, sizeof(abs));
    int count = 0;
    long seq = -1;
    *newest = 0;
    for (int i = 0; i < reqCount; i++) {
        const OpenRequest *q = &reqs[i];
        if (!Listed(q) || q->done || strcmp(q->map, abs) != 0) continue;
        count++;
        if (q->seq > seq) { seq = q->seq; *newest = q->number; }
    }
    return count;
}

void LauncherScrubEnv(void)
{
    unsetenv("MONOLITH_ALLOW_WINDOW");
}

// #endregion
