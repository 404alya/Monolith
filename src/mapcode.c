// A map's own code in the editor: trust, build, load, swap (mapcode.h).
// Invariants: nothing of a package is compiled or run before its hash is in the accepted list; the library is
// closed only after the scene let go of the code (MS_DetachMapCode or MS_Unload); a failed build changes
// nothing but the note.
// Reference: docs/code/mapcode.md
#ifndef _XOPEN_SOURCE
#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700          // realpath, fork, kill
#endif
#include "mapcode.h"
#include "common.h"
#include "mapids.h"
#include "settings.h"

static struct {
    bool off, canAccept;
    double effectTime;
    const MS_MapCode *code;     // attached to the scene, NULL: none
    MonoMsg note;
    bool waits;                 // the note: files that aren't accepted
} M;

bool MapCodeLoaded(void) { return M.code != NULL; }
const char *MapCodeNote(void) { return M.note.text ? M.note.text : ""; }
bool MapCodeWaits(void) { return M.waits; }

void MapCodeSetup(bool off, double effectTime, bool canAccept)
{
    M.off = off;
    M.effectTime = effectTime;
    M.canAccept = canAccept;
}

void MapCodeClock(MS_Scene *s, bool hold)
{
    MS_SetEffectTime(s, hold && M.effectTime < 0.0 ? 0.0 : M.effectTime);
}

// The scene gets M.code. False: it refused, the note says why
static bool Attach(MS_Scene *s)
{
    MapCodeClock(s, false);
    if (MS_AttachMapCode(s, M.code)) return true;
    MsgSetf(&M.note, "%s", MS_LastError());
    TraceLog(LOG_WARNING, "monolith: %s", M.note.text);
    M.code = NULL;
    return false;
}

void MapCodeRestart(MS_Scene *s)
{
    if (M.code) Attach(s);
}

#if MONOLITH_EDITING

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HASH_TEXT  65           // a SHA-256 in hex
#define LOOK_EVERY 0.5f         // s between two looks at the package's files

// (a leak report needs the library's symbols at exit, so the leak check's builds keep it open)
#if defined(__SANITIZE_ADDRESS__)
#   define KEEP_LIBRARIES 1
#elif defined(__has_feature)
#   if __has_feature(address_sanitizer) || __has_feature(leak_sanitizer)
#       define KEEP_LIBRARIES 1
#   endif
#endif

// The files of a package's runtime/ folder but the id header, which monolith writes itself
typedef struct {
    char **names;               // sorted; files whose name starts with '.' aren't read
    int count, cap;
    bool hasMain;               // map.c is there
    char hash[HASH_TEXT];              // of names and contents
} Sources;

static struct {
    char *package, *ident;      // the map file's name, and as an identifier
    char *dir;                  // <package>/runtime, absolute
    void *lib;                  // what M.code lives in
    char key[HASH_TEXT];               // of the library loaded: sources, id header, headers, flags
    Sources src;                // as they were last read
    unsigned int seen;          // the folder as of the last look (names, sizes, times)
    bool look;                  // compare at the next poll, whatever `seen` says
    float wait;                 // s until the next look
    bool acceptChanges;         // SHIFT+F8

    // the compiler that runs: pid 0 none; stage 0 the check without MONOLITH_EDITOR, 1 the library
    pid_t pid;
    int stage;
    double started;
    char buildKey[HASH_TEXT], buildHash[HASH_TEXT];
    char *out, *log;            // the library's final path and the compiler's output; <out>.<pid>.* while it runs
} L;

static void Note(bool waits, const char *text)
{
    M.waits = waits;
    if (M.note.text && strcmp(M.note.text, text) == 0) return;
    MsgSetf(&M.note, "%s", text);
    TraceLog(LOG_WARNING, "monolith: map code %s: %s", L.package ? L.package : "", text);
}

static void NoteClear(void)
{
    M.waits = false;
    MsgFree(&M.note);
}

// --- The package's files

static void SourcesFree(Sources *f)
{
    for (int i = 0; i < f->count; i++) free(f->names[i]);
    free(f->names);
    *f = (Sources){ 0 };
}

static int CompareNames(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static bool IsIdHeader(const char *name)
{
    size_t n = strlen(L.ident);
    return strncmp(name, L.ident, n) == 0 && strcmp(name + n, "_ids.h") == 0;
}

// The names in runtime/, sorted. False: no such folder
static bool ListSources(Sources *f)
{
    *f = (Sources){ 0 };
    if (!DirectoryExists(L.dir)) return false;
    FilePathList list = LoadDirectoryFiles(L.dir);
    for (unsigned int i = 0; i < list.count; i++) {
        const char *name = GetFileName(list.paths[i]);
        if (name[0] == '.' || IsIdHeader(name) || !IsPathFile(list.paths[i])) continue;
        char *copy = MS_StrDup(name);
        char **slot = copy ? MS_PUSH(f->names, f->count, f->cap) : NULL;
        if (!slot) { free(copy); break; }
        *slot = copy;
        if (strcmp(name, "map.c") == 0) f->hasMain = true;
    }
    UnloadDirectoryFiles(list);
    if (f->count > 1) qsort(f->names, (size_t)f->count, sizeof(char *), CompareNames);
    return true;
}

// A growing buffer that is hashed at the end
typedef struct { unsigned char *data; int count, cap; bool failed; } Bytes;

static void Put(Bytes *b, const void *data, size_t n)
{
    if (b->failed || n > (size_t)(INT_MAX - b->count) || !MS_RESERVE(b->data, b->cap, b->count + (int)n)) { b->failed = true; return; }
    if (n) memcpy(b->data + b->count, data, n);
    b->count += (int)n;
}

// Name, size and contents, so no two sets of files give the same bytes
static void PutFile(Bytes *b, const char *path, const char *name)
{
    int size = 0;
    unsigned char *data = FileExists(path) ? LoadFileData(path, &size) : NULL;    // (a map without ids has no header)
    char head[32];
    snprintf(head, sizeof(head), "%d", data ? size : -1);
    Put(b, name, strlen(name) + 1);
    Put(b, head, strlen(head) + 1);
    if (data) Put(b, data, (size_t)size);
    UnloadFileData(data);
}

// SHA-256 (FIPS 180-4) of n bytes. (raylib's ComputeSHA1 keeps 8 bits of the length: no hash to trust)
static void Sha256(const unsigned char *data, size_t n, uint32_t h[8])
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    static const uint32_t H0[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    memcpy(h, H0, sizeof(H0));
#define ROR(x, k) (((x) >> (k)) | ((x) << (32 - (k))))
    const size_t blocks = (n + 8) / 64 + 1;     // (a 1 bit, zeros, and the length in bits as 64 bits)
    for (size_t b = 0; b < blocks; b++) {
        unsigned char m[64] = { 0 };
        const size_t at = b * 64;
        if (at < n) memcpy(m, data + at, n - at < 64 ? n - at : 64);
        if (at <= n && n < at + 64) m[n - at] = 0x80;
        if (b == blocks - 1) for (int i = 0; i < 8; i++) m[63 - i] = (unsigned char)(((uint64_t)n * 8) >> (8 * i));
        uint32_t w[64], v[8];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)m[4 * i] << 24 | (uint32_t)m[4 * i + 1] << 16 | (uint32_t)m[4 * i + 2] << 8 | m[4 * i + 3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + (ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
                   (ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10));
        memcpy(v, h, sizeof(v));
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = v[7] + (ROR(v[4], 6) ^ ROR(v[4], 11) ^ ROR(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
            uint32_t t2 = (ROR(v[0], 2) ^ ROR(v[0], 13) ^ ROR(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            memmove(v + 1, v, 7 * sizeof(v[0]));
            v[4] += t1;
            v[0] = t1 + t2;
        }
        for (int i = 0; i < 8; i++) h[i] += v[i];
    }
#undef ROR
}

// The hash as text, and the buffer freed. False: out of memory
static bool HashEnd(Bytes *b, char out[HASH_TEXT])
{
    bool ok = !b->failed;
    if (ok) {
        uint32_t h[8];
        Sha256(b->data, (size_t)b->count, h);
        for (int i = 0; i < 8; i++) snprintf(out + 8 * i, 9, "%08x", (unsigned int)h[i]);
    } else out[0] = '\0';
    free(b->data);
    *b = (Bytes){ 0 };
    return ok;
}

static bool ReadSources(Sources *f)
{
    if (!ListSources(f)) return false;
    Bytes b = { 0 };
    for (int i = 0; i < f->count; i++) {
        char *path = MonoStrf("%s/%s", L.dir, f->names[i]);
        if (path) PutFile(&b, path, f->names[i]);
        else b.failed = true;
        free(path);
    }
    if (f->count == 0) Put(&b, "", 1);
    return HashEnd(&b, f->hash);
}

// The folder's state in a number: every file's name, size and time, the id header's too
static unsigned int FolderState(void)
{
    unsigned int h = 2166136261u;
    if (!DirectoryExists(L.dir)) return h;
    FilePathList list = LoadDirectoryFiles(L.dir);
    unsigned int sum = 0;       // (the folder's order isn't sorted)
    for (unsigned int i = 0; i < list.count; i++) {
        struct stat st;
        const char *name = GetFileName(list.paths[i]);
        if (name[0] == '.' || stat(list.paths[i], &st) != 0) continue;
        unsigned int f = 2166136261u;
        for (const char *c = name; *c; c++) f = (f ^ (unsigned char)*c) * 16777619u;
        const long long parts[3] = { (long long)st.st_size, (long long)st.st_mtim.tv_sec, (long long)st.st_mtim.tv_nsec };
        for (int k = 0; k < 3; k++)
            for (int s = 0; s < 64; s += 8) f = (f ^ (unsigned char)(parts[k] >> s)) * 16777619u;
        sum += f;
    }
    UnloadDirectoryFiles(list);
    return h ^ sum;
}

// --- What the developer accepted: a line per accepted state, "<hash> <package> <date>"

static char *AcceptedPath(void)
{
    const char *test = getenv("MONOLITH_ACCEPTED_MAP_CODE");    // (the tests' own list)
    if (test && test[0]) return MS_StrDup(test);
    return MonoStrf("%s/accepted-map-code", GetDirectoryPath(GfxDefaultPath()));
}

static bool Accepted(const char *hash)
{
    char *path = AcceptedPath();
    char *text = path && FileExists(path) ? LoadFileText(path) : NULL;
    char *want = MonoStrf("%s %s ", hash, L.package);
    bool found = false;
    for (const char *line = text; line && want && !found; line = strchr(line, '\n')) {
        if (*line == '\n') line++;
        found = strncmp(line, want, strlen(want)) == 0;
        if (!*line) break;
    }
    free(want);
    UnloadFileText(text);
    free(path);
    return found;
}

// False: MS_LastError()
static bool Accept(const char *hash)
{
    if (Accepted(hash)) return true;
    char *path = AcceptedPath();
    if (!path) return MS_SetError("out of memory");
    char *folder = MS_StrDup(GetDirectoryPath(path));
    if (folder && folder[0] && !DirectoryExists(folder)) MakeDirectory(folder);
    free(folder);
    char date[32] = "";
    time_t now = time(NULL);
    const struct tm *tm = localtime(&now);
    if (tm) strftime(date, sizeof(date), "%Y-%m-%d", tm);
    FILE *f = fopen(path, "ab");
    bool ok = f && fprintf(f, "%s %s %s\n", hash, L.package, date) > 0;
    if (f && fclose(f) != 0) ok = false;
    if (!ok) MS_SetError("cannot write %s", path);
    free(path);
    return ok;
}

// --- The build

// The folders whose headers map code may use: the scene runtime, R3D, R3D's generated config, raylib
#define INCLUDE_COUNT 4
static const char *IncludeDir(int i)
{
    static const char *const DIRS[INCLUDE_COUNT] = {
        PROJECT_PATH "runtime", R3D_SOURCE_PATH "include", R3D_BUILD_PATH "generated/include",
        R3D_BUILD_PATH "external/raylib/raylib/include",
    };
    return DIRS[i];
}

static bool HaveHeaders(void)
{
    for (int i = 0; i < INCLUDE_COUNT; i++) if (!DirectoryExists(IncludeDir(i))) return false;
    return true;
}

static const char *const FLAGS[] = {    // (as an export's build program compiles it)
    "-std=c11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-O2", "-fPIC", "-DMS_PATCHED_R3D",
};
#define FLAG_COUNT ((int)(sizeof(FLAGS) / sizeof(FLAGS[0])))

// The structs map code and this program share, for a copy of the program that has no headers to compare
static const char *Layout(void)
{
    return TextFormat("%d-%d-%d-%d-%d", MS_MAP_CODE_VERSION, (int)sizeof(MS_Scene), (int)sizeof(MS_RenderSettings),
                      (int)sizeof(MS_LoadOptions), (int)sizeof(R3D_Environment));
}

// Whether $PATH has the program
static bool OnPath(const char *program)
{
    if (strchr(program, '/')) return access(program, X_OK) == 0;
    const char *p = getenv("PATH");
    while (p && *p) {
        size_t n = strcspn(p, ":");
        char full[MS_PATH_MAX];
        if (snprintf(full, sizeof(full), "%.*s/%s", (int)n, p, program) < (int)sizeof(full) && access(full, X_OK) == 0) return true;
        p += n;
        if (*p) p++;
    }
    return false;
}

static const char *Compiler(void)
{
    const char *cc = getenv("CC");
    if (cc && cc[0]) return cc;
    static const char *const TRY[] = { "clang", "gcc", "cc" };
    for (int i = 0; i < 3; i++) if (OnPath(TRY[i])) return TRY[i];
    return NULL;
}

// What the library depends on, as a hash: the sources, the id header, every header it may use, the compiler
// and its flags. False: out of memory
static bool BuildKey(char out[HASH_TEXT])
{
    Bytes b = { 0 };
    Put(&b, L.src.hash, sizeof(L.src.hash));
    char *ids = MonoStrf("%s/%s_ids.h", L.dir, L.ident);
    if (!ids) return false;
    PutFile(&b, ids, "ids");
    free(ids);
    for (int d = 0; d < INCLUDE_COUNT; d++) {
        FilePathList list = LoadDirectoryFilesEx(IncludeDir(d), ".h", true);
        if (list.count > 1) qsort(list.paths, list.count, sizeof(char *), CompareNames);
        for (unsigned int i = 0; i < list.count; i++) PutFile(&b, list.paths[i], list.paths[i]);
        UnloadDirectoryFiles(list);
    }
    const char *cc = Compiler();
    if (cc) Put(&b, cc, strlen(cc) + 1);
    for (int i = 0; i < FLAG_COUNT; i++) Put(&b, FLAGS[i], strlen(FLAGS[i]) + 1);
    return HashEnd(&b, out);
}

// The id header holds nothing but macros. It isn't part of the accepted hash, as monolith writes it, so a file
// with anything else in it is refused
static bool HeaderIsPlain(const char *text)
{
    for (const char *line = text; *line; ) {
        size_t n = strcspn(line, "\n");
        const char *end = line + n;
        while (end > line && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) end--;
        if (end > line && (end[-1] == '\\' || (end - line >= 3 && strncmp(end - 3, "\?\?/", 3) == 0))) return false;
        bool ok = end == line || strncmp(line, "//", 2) == 0 || strncmp(line, "#ifndef MAP_IDS_", 16) == 0 ||
                  strncmp(line, "#define MAP_IDS_", 16) == 0 || strncmp(line, "#endif", 6) == 0;
        if (!ok && (strncmp(line, "#define GRP_", 12) == 0 || strncmp(line, "#define LINE_", 13) == 0)) {
            const char *p = line + 8;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            while (*p == ' ') p++;
            const char *digits = p;
            while (isdigit((unsigned char)*p)) p++;
            ok = p > digits;
            while (*p == ' ') p++;
            ok = ok && (p >= end || strncmp(p, "//", 2) == 0);
        }
        if (!ok) return false;
        line += n;
        if (*line) line++;
    }
    return true;
}

static void Remove(const char *path) { if (path) unlink(path); }

// The files a compiler run writes before the library has its final name
static char *TempPath(const char *extension) { return MonoStrf("%s.%d.%s", L.out, (int)getpid(), extension); }

// The first error of a compiler's output (else its first line), without the package's path; free it
static char *FirstError(const char *log)
{
    char *text = log && FileExists(log) ? LoadFileText(log) : NULL;
    if (!text || !text[0]) { UnloadFileText(text); return MS_StrDup("the compiler failed without a message"); }
    char *hit = strstr(text, "error:");
    if (!hit) hit = strstr(text, "undefined");
    char *line = hit ? hit : text;
    while (line > text && line[-1] != '\n') line--;
    line[strcspn(line, "\n")] = '\0';
    size_t n = strlen(L.dir);
    if (strncmp(line, L.dir, n) == 0 && line[n] == '/') line += n + 1;
    char *out = MS_StrDup(line);
    UnloadFileText(text);
    return out;
}

static void BuildEnd(void)
{
    char *so = TempPath("so"), *dep = TempPath("d");
    Remove(so);
    Remove(dep);
    Remove(L.log);
    free(so);
    free(dep);
    free(L.log);
    free(L.out);
    L.log = L.out = NULL;
    L.pid = 0;
}

static void BuildCancel(void)
{
    if (!L.pid) return;
    kill(L.pid, SIGKILL);
    while (waitpid(L.pid, NULL, 0) < 0 && errno == EINTR) {}
    BuildEnd();
}

// Starts the compiler for L.stage. False: the note says why
static bool StartCompiler(void)
{
    const char *argv[FLAG_COUNT + INCLUDE_COUNT + 16];
    char *includes[INCLUDE_COUNT] = { 0 };
    char *source = MonoStrf("%s/map.c", L.dir), *so = TempPath("so"), *dep = TempPath("d");
    bool ok = source && so && dep && L.log;
    int n = 0;
    argv[n++] = Compiler();
    for (int i = 0; i < FLAG_COUNT; i++) argv[n++] = FLAGS[i];
    for (int i = 0; i < INCLUDE_COUNT; i++) {
        includes[i] = MonoStrf("-I%s", IncludeDir(i));
        ok = ok && includes[i];
        argv[n++] = includes[i];
    }
    if (L.stage == 0) argv[n++] = "-fsyntax-only";
    else {
        // (the editor's MS_Scene and settings have fields more than a game's)
        argv[n++] = "-DMONOLITH_EDITOR";
        argv[n++] = "-shared";
        argv[n++] = "-MMD";
        argv[n++] = "-MF";
        argv[n++] = dep;
        argv[n++] = "-o";
        argv[n++] = so;
    }
    argv[n++] = source;
    if (L.stage == 1) argv[n++] = "-lm";
    argv[n] = NULL;
    pid_t pid = -1;
    int fd = ok ? open(L.log, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
    if (fd >= 0) pid = fork();
    if (pid == 0) {
        dup2(fd, 1);
        dup2(fd, 2);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (fd >= 0) close(fd);
    for (int i = 0; i < INCLUDE_COUNT; i++) free(includes[i]);
    free(source);
    free(so);
    free(dep);
    if (pid < 0) {
        char *text = MonoStrf("cannot start the compiler (%s)", ok ? strerror(errno) : "out of memory");
        Note(false, text ? text : "out of memory");
        free(text);
        return false;
    }
    L.pid = pid;
    return true;
}

// Whether `path` is in folder `dir` or below it
static bool Below(const char *path, const char *dir)
{
    char a[PATH_MAX], b[PATH_MAX];
    if (!realpath(path, a) || !realpath(dir, b)) return false;
    size_t n = strlen(b);
    return strncmp(a, b, n) == 0 && a[n] == '/';
}

// The compiler's list of included files (a make rule): every one must be covered by the accepted hash, the id
// header, or one of ours. NULL: they are; else the first that isn't (free it)
static char *ForeignInclude(const char *dep)
{
    char *text = FileExists(dep) ? LoadFileText(dep) : NULL;
    char *p = text ? strstr(text, ": ") : NULL;
    if (!p) { UnloadFileText(text); return MS_StrDup("(the compiler's list of files is missing)"); }
    char *bad = NULL;
    char *name = malloc(strlen(p) + 1);
    for (p++; name && !bad; ) {
        while (*p == ' ' || *p == '\n' || *p == '\r' || (*p == '\\' && (p[1] == '\n' || p[1] == '\r'))) p++;
        if (!*p) break;
        size_t n = 0;
        while (*p && *p != ' ' && *p != '\n' && !(*p == '\\' && p[1] == '\n')) {
            if ((*p == '\\' && (p[1] == ' ' || p[1] == '#')) || (*p == '$' && p[1] == '$')) p++;
            name[n++] = *p++;
        }
        name[n] = '\0';
        char folder[PATH_MAX], own[PATH_MAX];
        const char *base = GetFileName(name);
        bool ok = false;
        if (realpath(GetDirectoryPath(name), folder) && realpath(L.dir, own) && strcmp(folder, own) == 0) {
            ok = IsIdHeader(base);
            for (int i = 0; i < L.src.count && !ok; i++) ok = strcmp(L.src.names[i], base) == 0;
        }
        for (int i = 0; i < INCLUDE_COUNT && !ok; i++) ok = Below(name, IncludeDir(i));
        if (!ok) bad = MS_StrDup(name);
    }
    free(name);
    UnloadFileText(text);
    return bad;
}

// --- Loading

static void CloseLibrary(void **lib)
{
#ifndef KEEP_LIBRARIES
    if (*lib) dlclose(*lib);
#endif
    *lib = NULL;
}

// The library at `path` replaces the code attached. False: the note says why, and the old code stays, unless
// the new one's init refused
static bool LoadLibraryFile(MS_Scene *s, const char *path, const char *key)
{
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        const char *why = dlerror();
        const char *symbol = why ? strstr(why, "undefined symbol: ") : NULL;
        char *text = MonoStrf("it doesn't load: %s", symbol ? symbol : why ? why : "(no reason given)");
        Note(false, text ? text : "out of memory");
        free(text);
        return false;
    }
    char *entry = MonoStrf("MS_MapCode_%s", L.ident);
    const MS_MapCode *(*get)(void) = NULL;
    // (dlsym gives an object pointer: copied into the function pointer, not stored through a void **)
    void *sym = entry ? dlsym(lib, entry) : NULL;
    _Static_assert(sizeof(get) == sizeof(sym), "function and object pointers of one size");
    memcpy(&get, &sym, sizeof(get));
    free(entry);
    if (!get) {
        char *text = MonoStrf("runtime/map.c has no MS_MAP_CODE(%s, ...)", L.ident);
        Note(false, text ? text : "out of memory");
        free(text);
        dlclose(lib);
        return false;
    }
    MS_DetachMapCode(s);
    CloseLibrary(&L.lib);
    L.lib = lib;
    M.code = get();
    snprintf(L.key, sizeof(L.key), "%s", key);
    NoteClear();
    return Attach(s);
}

static char *LibraryFolder(void) { return MonoStrf("%smap-code", GetApplicationDirectory()); }

// <ident>.built: which library the sources gave, for a copy of the program without headers and compiler
static char *BuiltPath(void) { return MonoStrf("%smap-code/%s.built", GetApplicationDirectory(), L.ident); }

static void WriteBuilt(const char *hash, const char *out)
{
    char *path = BuiltPath();
    FILE *f = path ? fopen(path, "wb") : NULL;
    if (f) {
        fprintf(f, "%s %s %s\n", hash, GetFileName(out), Layout());
        fclose(f);
    }
    free(path);
}

// A library built earlier from these sources for this program (free the path), NULL: none
static char *FindBuilt(void)
{
    char *path = BuiltPath(), *out = NULL;
    char *text = path && FileExists(path) ? LoadFileText(path) : NULL;
    char hash[HASH_TEXT], name[256], layout[64];
    if (text && sscanf(text, "%64s %255s %63s", hash, name, layout) == 3 && strcmp(hash, L.src.hash) == 0 &&
        strcmp(layout, Layout()) == 0 && !strchr(name, '/'))
        out = MonoStrf("%smap-code/%s", GetApplicationDirectory(), name);
    if (out && !FileExists(out)) { free(out); out = NULL; }
    UnloadFileText(text);
    free(path);
    return out;
}

// The compiler ended with this status: the next stage, or the finished library. 0: still running; 1: attached;
// 2: failed (the note)
static unsigned char BuildNext(MS_Scene *s, int status)
{
    L.pid = 0;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        char *why = WIFEXITED(status) && WEXITSTATUS(status) == 127 ? MS_StrDup("cannot run the compiler") : FirstError(L.log);
        char *log = L.log && FileExists(L.log) ? LoadFileText(L.log) : NULL;
        if (log && log[0]) TraceLog(LOG_WARNING, "monolith: map code %s: the compiler says:\n%s", L.package, log);
        UnloadFileText(log);
        Note(false, why ? why : "out of memory");
        free(why);
        BuildEnd();
        return 2;
    }
    char *warnings = FileExists(L.log) && GetFileLength(L.log) > 0 ? LoadFileText(L.log) : NULL;
    if (L.stage == 0 && warnings && warnings[0])
        TraceLog(LOG_WARNING, "monolith: map code %s: compiler warnings:\n%s", L.package, warnings);
    UnloadFileText(warnings);
    if (L.stage == 0) {
        L.stage = 1;
        if (StartCompiler()) return 0;
        BuildEnd();
        return 2;
    }
    char *so = TempPath("so"), *dep = TempPath("d");
    char *foreign = dep ? ForeignInclude(dep) : MS_StrDup("(out of memory)");
    unsigned char r = 2;
    if (foreign) {
        char *text = MonoStrf("refused: it includes %s, which is no file of runtime/, the scene runtime, R3D or raylib", foreign);
        Note(false, text ? text : "out of memory");
        free(text);
    } else if (!so || rename(so, L.out) != 0) Note(false, "the built library can't be moved into place");
    else {
        TraceLog(LOG_INFO, "monolith: map code %s: built in %.1f s", L.package, GetTime() - L.started);
        WriteBuilt(L.buildHash, L.out);
        r = LoadLibraryFile(s, L.out, L.buildKey) ? 1 : 2;
    }
    free(foreign);
    free(so);
    free(dep);
    BuildEnd();
    return r;
}

// The package's files compared with what is loaded: loads or builds what they give now. As MapCodeOpen, and
// 3: the compiler runs
static unsigned char Consider(MS_Scene *s)
{
    BuildCancel();
    SourcesFree(&L.src);
    bool read = ReadSources(&L.src);
    if (!read || !L.src.hasMain) {      // (no code, or no longer)
        if (M.code) MS_DetachMapCode(s);
        M.code = NULL;
        CloseLibrary(&L.lib);
        L.key[0] = '\0';
        NoteClear();
        return 1;
    }
    if (L.acceptChanges && !Accept(L.src.hash)) TraceLog(LOG_WARNING, "monolith: map code: %s", MS_LastError());
    if (!Accepted(L.src.hash)) {
        Note(true, M.code ? "changed files in runtime/ wait to be accepted" : "the code in runtime/ isn't accepted: the map runs without it");
        return 2;
    }
    if (!HaveHeaders() || !Compiler()) {
        char *built = FindBuilt();
        bool ok = false;
        if (built) ok = LoadLibraryFile(s, built, L.src.hash);
        else Note(false, HaveHeaders() ? "no C compiler (clang, gcc or cc) to build it with" : "no headers to build it with (this is a copy of monolith without its repository)");
        free(built);
        return ok ? 0 : 2;
    }
    if (MapIdsWrite(s) == 2) {
        char *text = MonoStrf("the id header: %s", MS_LastError());
        Note(false, text ? text : "out of memory");
        free(text);
        return 2;
    }
    char *ids = MapIdsPath(s);
    char *header = ids && FileExists(ids) ? LoadFileText(ids) : NULL;
    bool plain = !header || HeaderIsPlain(header);
    UnloadFileText(header);
    free(ids);
    if (!plain) {
        Note(false, "refused: the id header holds more than macros (delete it, monolith writes it again)");
        return 2;
    }
    char key[HASH_TEXT];
    if (!BuildKey(key)) { Note(false, "out of memory"); return 2; }
    if (M.code && strcmp(key, L.key) == 0) { NoteClear(); return 0; }
    char *folder = LibraryFolder();
    if (folder && !DirectoryExists(folder)) MakeDirectory(folder);
    L.out = folder ? MonoStrf("%s/%s-%.16s.so", folder, L.ident, key) : NULL;
    free(folder);
    if (!L.out) { Note(false, "out of memory"); return 2; }
    if (FileExists(L.out)) {
        WriteBuilt(L.src.hash, L.out);
        bool ok = LoadLibraryFile(s, L.out, key);
        free(L.out);
        L.out = NULL;
        return ok ? 0 : 2;
    }
    snprintf(L.buildKey, sizeof(L.buildKey), "%s", key);
    snprintf(L.buildHash, sizeof(L.buildHash), "%s", L.src.hash);
    L.log = TempPath("log");
    L.stage = 0;
    L.started = GetTime();
    if (StartCompiler()) return 3;
    BuildEnd();
    return 2;
}

// The package of scene s, unless it is the one already open
static bool SetPackage(const MS_Scene *s)
{
    char root[PATH_MAX];
    char *dir = realpath(s->root[0] ? s->root : ".", root) ? MonoStrf("%s/runtime", root) : NULL;
    if (!dir) return false;
    if (L.dir && strcmp(L.dir, dir) == 0) { free(dir); return true; }
    MapCodeClose();
    L.dir = dir;
    L.package = MS_StrDup(GetFileNameWithoutExt(s->path));
    L.ident = L.package ? MapIdent(L.package) : NULL;
    return L.ident != NULL;
}

unsigned char MapCodeOpen(MS_Scene *s)
{
    MapCodeClock(s, false);     // (fog banks drift on it on any map)
    if (M.off) return 1;
    bool same = L.dir && M.code;
    if (!SetPackage(s)) return 1;
    if (same && M.code) return Attach(s) ? 0 : 2;       // (a renderer restart: the same code, a new scene)
    L.seen = FolderState();
    unsigned char r = Consider(s);
    while (r == 3) {
        int status = 0;
        pid_t done;
        do done = waitpid(L.pid, &status, 0); while (done < 0 && errno == EINTR);
        unsigned char next = BuildNext(s, done < 0 ? 1 << 8 : status);
        r = next == 0 ? 3 : next == 1 ? 0 : 2;
    }
    return r;
}

void MapCodeMapChanged(void) { L.look = true; }

unsigned char MapCodePoll(MS_Scene *s, float dt)
{
    if (M.off || !L.dir) return 0;
    if (L.pid) {
        int status = 0;
        pid_t done = waitpid(L.pid, &status, WNOHANG);
        if (done != 0) {
            unsigned char r = BuildNext(s, done < 0 ? 1 << 8 : status);
            if (r != 0) return r;
        }
    }
    L.wait -= dt;
    if (L.wait > 0.0f && !L.look) return 0;
    L.wait = LOOK_EVERY;
    unsigned int now = FolderState();
    if (now == L.seen && !L.look) return 0;
    L.seen = now;
    L.look = false;
    const MS_MapCode *before = M.code;
    void *lib = L.lib;
    char *note = MS_StrDup(MapCodeNote());
    unsigned char r = Consider(s);
    bool newNote = !note || strcmp(note, MapCodeNote()) != 0;
    free(note);
    if (r == 0 && M.code && (before != M.code || lib != L.lib)) return 1;
    return r == 2 && newNote ? 2 : 0;
}

unsigned char MapCodeAccept(const MS_Scene *s, bool changes)
{
    (void)s;
    if (!L.dir || M.off || !L.src.hasMain || (!M.waits && !changes)) return 1;
    if (!M.canAccept) { MS_SetError("map code can't be accepted from an AI agent's shell"); return 2; }
    // (what is accepted is what the note was about: files that changed since are read again by the next poll)
    if (!Accept(L.src.hash)) return 2;
    if (changes) L.acceptChanges = true;
    L.look = true;
    return 0;
}

int MapCodeAcceptPrint(const MS_Scene *s)
{
    if (!M.canAccept) {
        fprintf(stderr, "monolith: --accept-map-code: map code can't be accepted from an AI agent's shell\n");
        return 1;
    }
    if (!SetPackage(s) || !ReadSources(&L.src) || !L.src.hasMain) {
        printf("monolith: %s has no map code (runtime/map.c)\n", s->path);
        MapCodeClose();
        return 0;
    }
    printf("monolith: the code of %s:\n", L.package);
    for (int i = 0; i < L.src.count; i++) printf("  %s/%s\n", L.dir, L.src.names[i]);
    bool known = Accepted(L.src.hash);
    bool ok = known || Accept(L.src.hash);
    if (ok) printf("hash %s: %s\n", L.src.hash, known ? "accepted before" : "accepted: monolith builds and runs it");
    else fprintf(stderr, "monolith: --accept-map-code: %s\n", MS_LastError());
    MapCodeClose();
    return ok ? 0 : 1;
}

void MapCodeClose(void)
{
    BuildCancel();
    CloseLibrary(&L.lib);
    SourcesFree(&L.src);
    free(L.package);
    free(L.ident);
    free(L.dir);
    memset(&L, 0, sizeof(L));
    M.code = NULL;
    NoteClear();
}

#else

// The view-only build: the code of the packages that were in maps/ when it was built, by the map's name
// (a file the build program writes; the last entry's name is NULL)
typedef struct { const char *package; const MS_MapCode *(*code)(void); } BuiltIn;
extern const BuiltIn MAP_CODE_BUILT_IN[];

unsigned char MapCodeOpen(MS_Scene *s)
{
    MapCodeClock(s, false);     // (fog banks drift on it on any map)
    M.code = NULL;
    MsgFree(&M.note);
    if (M.off) return 1;
    const char *name = GetFileNameWithoutExt(s->path);
    for (int i = 0; MAP_CODE_BUILT_IN[i].package; i++) {
        if (strcmp(MAP_CODE_BUILT_IN[i].package, name) != 0) continue;
        M.code = MAP_CODE_BUILT_IN[i].code();
        return Attach(s) ? 0 : 2;
    }
    if (!FileExists(TextFormat("%sruntime/map.c", s->root))) return 1;
    MsgSetStatic(&M.note, "this map's code isn't in this build of monolith: the map runs without it");
    TraceLog(LOG_WARNING, "monolith: %s", M.note.text);
    return 2;
}

unsigned char MapCodePoll(MS_Scene *s, float dt) { (void)s; (void)dt; return 0; }
void MapCodeMapChanged(void) {}
unsigned char MapCodeAccept(const MS_Scene *s, bool changes) { (void)s; (void)changes; return 1; }

int MapCodeAcceptPrint(const MS_Scene *s)
{
    (void)s;
    fprintf(stderr, "monolith: --accept-map-code: %s\n", MSG_VIEW_ONLY);
    return 1;
}

void MapCodeClose(void)
{
    M.code = NULL;
    MsgFree(&M.note);
}

#endif
