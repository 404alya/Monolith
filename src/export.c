// Export: one map as a self-contained folder that builds and runs on its own (--export, the
// editor key F9): the package with its compiled map, the scene runtime, R3D, nob.c / build.sh,
// viewer.c, page.html, README.md and licences; or only some parts of it (map, runtime, viewer, r3d, licences),
// to several folders in one command, optionally over what a folder already holds (overwrite).
//
// The runtime is copied with every `#ifdef MONOLITH_EDITOR` block dropped (StripEditor); nothing
// partial, for the whole command: every source of every export is checked first, each is written as
// <dir>.partial (a map compiled and loaded again), and only then moved into place; an overwrite
// moves the old paths to <dir>.replaced-<stamp>/ and puts them back if anything fails.
// Reference: docs/code/export.md

#ifndef _WIN32
#   define _XOPEN_SOURCE 700           // lstat
#endif

#include "export.h"
#include "mapids.h"
#include "packtextures.h"
#include "dirscan.h"
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#   include <direct.h>
#   define RemoveDir _rmdir
#else
#   include <unistd.h>
#   define RemoveDir rmdir
#endif

#ifndef PROJECT_PATH
#   define PROJECT_PATH ""
#endif
#ifndef R3D_SOURCE_PATH
#   define R3D_SOURCE_PATH ""
#endif

// ======================================================================================
// #region Plan: every file of the export, before anything is written
// ======================================================================================

typedef struct {
    char *from;             // source file (NULL: generated, see data)
    char *to;               // path inside the export folder, '/'-separated
    // Path relative to the map package root (e.g. "models/crate.glb"), NULL for files from
    // elsewhere (R3D, prebuilt, generated). Finds sidecars and licence texts to copy along,
    // and counts the file's bytes as the package's in the size report.
    char *pkgPath;
    char *data;             // generated content (from == NULL)
    size_t size;
    bool exec;              // build.sh
    unsigned char part;     // the part it belongs to (PART_*: the file and byte counts per part)
} PlanItem;

// The parts as indices (bit i of an ExportPart set is PART i); README.md is a part of its own, written
// only by the full export
enum { PART_MAP, PART_RUNTIME, PART_VIEWER, PART_R3D, PART_LICENCES, PART_README, PART_INDEX_COUNT };
_Static_assert((int)PART_README == (int)EXPORT_PART_COUNT, "one index per ExportPart bit, then README.md");

typedef struct {
    PlanItem *items;
    int count, cap;
    int errors;
    unsigned char part;     // the part the files added now belong to (PART_*)
} Plan;

static void FreePlan(Plan *P)
{
    for (int i = 0; i < P->count; i++) {
        free(P->items[i].from);
        free(P->items[i].to);
        free(P->items[i].pkgPath);
        free(P->items[i].data);
    }
    free(P->items);
    memset(P, 0, sizeof(*P));
}

// FileExists of a printf-made path (no length limit: TextFormat's 1 KB would cut a long path
// and test another file); false when out of memory
static bool FileExistsf(const char *fmt, ...) MSG_PRINTF(1, 2);
static bool FileExistsf(const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    char *path = MonoStrv(fmt, arg_ptr);
    va_end(arg_ptr);
    bool found = path && FileExists(path);
    free(path);
    return found;
}

static PlanItem *FindTo(const Plan *P, const char *to)
{
    for (int i = 0; i < P->count; i++) if (strcmp(P->items[i].to, to) == 0) return &P->items[i];
    return NULL;
}

// Adds a file to copy (once per destination). pkgPath: its path inside the map package, or NULL.
static void AddCopy(Plan *P, const char *from, const char *to, const char *pkgPath)
{
    if (FindTo(P, to)) return;
    char *f = MS_StrDup(from), *t = MS_StrDup(to), *r = pkgPath ? MS_StrDup(pkgPath) : NULL;
    PlanItem *it = f && t && (r || !pkgPath) ? MS_PUSH(P->items, P->count, P->cap) : NULL;
    if (!it) { free(f); free(t); free(r); fprintf(stderr, "monolith: export: out of memory\n"); P->errors++; return; }
    it->from = f;
    it->to = t;
    it->pkgPath = r;
    it->part = P->part;
}

// Adds a generated file (takes ownership of data)
static void AddData(Plan *P, const char *to, char *data, bool exec)
{
    char *t = data ? MS_StrDup(to) : NULL;
    PlanItem *it = t ? MS_PUSH(P->items, P->count, P->cap) : NULL;
    if (!it) { free(t); free(data); fprintf(stderr, "monolith: export: out of memory (%s)\n", to); P->errors++; return; }
    it->to = t;
    it->data = data;
    it->size = strlen(data);
    it->exec = exec;
    it->part = P->part;
}

// A file of the map package: <root><rel> -> <name>/<dstRel>
static void AddPkg(Plan *P, const char *root, const char *name, const char *rel, const char *dstRel)
{
    if (!dstRel) dstRel = rel;
    char *from = MonoStrf("%s%s", root, rel), *to = MonoStrf("%s/%s", name, dstRel);
    if (from && to) AddCopy(P, from, to, dstRel);
    else { fprintf(stderr, "monolith: export: out of memory\n"); P->errors++; }
    free(from);
    free(to);
}

// AddCopy from a printf-made source path (heap: no length limit)
static void AddCopyf(Plan *P, const char *to, const char *fromFmt, ...) MSG_PRINTF(3, 4);
static void AddCopyf(Plan *P, const char *to, const char *fromFmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fromFmt);
    char *from = MonoStrv(fromFmt, arg_ptr);
    va_end(arg_ptr);
    if (from) AddCopy(P, from, to, NULL);
    else { fprintf(stderr, "monolith: export: out of memory\n"); P->errors++; }
    free(from);
}

// A file written into the export by other means than the plan (the compiled map): listed so that
// RemoveWritten removes it again
static void AddWritten(Plan *P, const char *to)
{
    char *t = MS_StrDup(to);
    PlanItem *it = t ? MS_PUSH(P->items, P->count, P->cap) : NULL;
    if (!it) { free(t); fprintf(stderr, "monolith: export: out of memory\n"); P->errors++; return; }
    it->to = t;
    it->part = P->part;
}

static bool IsPkgCopied(const Plan *P, const char *rel)
{
    for (int i = 0; i < P->count; i++) if (P->items[i].pkgPath && strcmp(P->items[i].pkgPath, rel) == 0) return true;
    return false;
}

// Files of the source package that the export didn't copy (DirScan callback)
typedef struct {
    const Plan *P;
    const char *mapPath;
    int skipped;
} UnusedScan;

static void UnusedFile(const char *path, const char *rel, void *user)
{
    UnusedScan *u = user;
    if (strcmp(path, u->mapPath) == 0 || IsPkgCopied(u->P, rel)) return;
    printf("monolith: export: not referenced, not copied: %s\n", path);
    u->skipped++;
}

// A path written inside a package file (a .gltf uri, an .mtl map): stays inside the package?
static bool SafeRelative(const char *p)
{
    if (!p[0] || p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':')) return false;
    for (const char *c = p; *c; ) {
        const char *e = c;
        while (*e && *e != '/' && *e != '\\') e++;
        if (e - c == 2 && c[0] == '.' && c[1] == '.') return false;
        c = *e ? e + 1 : e;
    }
    return true;
}

// "dir/of/model/" + "name" -> package-relative path (models may live in subfolders)
static void JoinRel(const char *modelRel, const char *ref, char *out, int outSize)
{
    const char *slash = strrchr(modelRel, '/');
    int dirLen = slash ? (int)(slash - modelRel + 1) : 0;
    snprintf(out, outSize, "%.*s%s", dirLen, modelRel, ref);
}

// Files a model file refers to by itself: .gltf "uri"s (buffers, images; not data: URIs),
// .obj mtllib -> .mtl -> map_* textures. .glb / .fbx with embedded data need nothing.
static void AddModelParts(Plan *P, const char *root, const char *name, const char *rel)
{
    const char *ext = GetFileExtension(rel);
    if (!ext) return;
    char full[MS_PATH_MAX * 2];
    snprintf(full, sizeof(full), "%s%s", root, rel);
    char *text = FileExists(full) ? LoadFileText(full) : NULL;
    if (!text) return;      // (a missing model file is reported with the other missing files)
    char ref[MS_PATH_MAX], joined[MS_PATH_MAX * 2];
    if (TextIsEqual(ext, ".gltf")) {
        for (char *p = strstr(text, "\"uri\""); p; p = strstr(p + 5, "\"uri\"")) {
            char *q = strchr(p + 5, '"');
            if (!q) break;
            char *e = strchr(q + 1, '"');
            if (!e) break;
            int len = (int)(e - q - 1);
            if (len <= 0 || len >= (int)sizeof(ref)) continue;
            memcpy(ref, q + 1, len);
            ref[len] = 0;
            if (strncmp(ref, "data:", 5) == 0) continue;
            // %20 is the only escape seen in practice; anything else is copied as written
            for (char *s = strstr(ref, "%20"); s; s = strstr(s, "%20")) { *s = ' '; memmove(s + 1, s + 3, strlen(s + 3) + 1); }
            if (!SafeRelative(ref)) { fprintf(stderr, "monolith: export: %s refers to %s outside its folder\n", rel, ref); P->errors++; continue; }
            JoinRel(rel, ref, joined, sizeof(joined));
            AddPkg(P, root, name, joined, NULL);
        }
    } else if (TextIsEqual(ext, ".obj") || TextIsEqual(ext, ".mtl")) {
        bool obj = TextIsEqual(ext, ".obj");
        for (char *line = text; line && *line; ) {
            char *next = strchr(line, '\n');
            if (next) *next++ = 0;
            while (*line == ' ' || *line == '\t') line++;
            bool isRef = obj ? strncmp(line, "mtllib ", 7) == 0
                             : (strncmp(line, "map_", 4) == 0 || strncmp(line, "bump ", 5) == 0 || strncmp(line, "norm ", 5) == 0);
            if (isRef) {
                // the file name is the last word (options like -bm 1.0 come first)
                char *end = line + strlen(line);
                while (end > line && isspace((unsigned char)end[-1])) *--end = 0;
                char *w = end;
                while (w > line && !isspace((unsigned char)w[-1])) w--;
                if (*w && SafeRelative(w)) {
                    JoinRel(rel, w, joined, sizeof(joined));
                    AddPkg(P, root, name, joined, NULL);
                    // (a library that is an .obj again would be followed without end)
                    const char *ext = strrchr(joined, '.');
                    if (obj && !(ext && strcmp(ext, ".obj") == 0)) AddModelParts(P, root, name, joined);
                } else if (*w) { fprintf(stderr, "monolith: export: %s refers to %s outside its folder\n", rel, w); P->errors++; }
            }
            line = next;
        }
    }
    UnloadFileText(text);
}

static bool IsModelFile(const char *rel)
{
    static const char *const EXT[] = { ".glb", ".gltf", ".obj", ".fbx", ".dae", ".ply", ".stl", ".3ds", ".blend", ".x" };
    const char *ext = GetFileExtension(rel);
    for (int i = 0; ext && i < (int)(sizeof(EXT) / sizeof(EXT[0])); i++) if (TextIsEqual(ext, EXT[i])) return true;
    return false;
}

// #endregion

// ======================================================================================
// #region R3D tree: only what a build needs
// ======================================================================================

// Top-level entries of the R3D tree that a build uses (CMakeLists.txt and what it includes,
// the embedded shaders and lookup tables with their scripts, the vendored dependencies)
static const char *const R3D_KEEP[] = {
    "CMakeLists.txt", "LICENSE", "README.md",
    "cmake", "include", "src", "shaders", "assets", "scripts", "external",
};
// Below those: what the configured build never reads (tests, samples, tools, docs; draco
// only with ASSIMP_BUILD_DRACO, googletest only with ASSIMP_BUILD_TESTS; raylib's examples
// only with BUILD_EXAMPLES). Names starting with '.' (.git, .github, ...) are skipped anywhere.
static const char *const R3D_SKIP[] = {
    "external/assimp/test", "external/assimp/samples", "external/assimp/doc", "external/assimp/port",
    "external/assimp/fuzz", "external/assimp/tools", "external/assimp/scripts",
    "external/assimp/contrib/googletest", "external/assimp/contrib/draco",
    "external/raylib/examples", "external/raylib/projects", "external/raylib/parser", "external/raylib/logo",
};

typedef struct {
    Plan *P;
    int files;
    long newest[3];         // newest source file per prebuilt library group (LIB_R3D, LIB_RAYLIB, LIB_ASSIMP)
} R3DScan;

enum { LIB_R3D, LIB_RAYLIB, LIB_ASSIMP };

static bool R3DWanted(const char *rel)
{
    bool top = false;
    for (int i = 0; i < (int)(sizeof(R3D_KEEP) / sizeof(R3D_KEEP[0])) && !top; i++) {
        size_t n = strlen(R3D_KEEP[i]);
        top = strncmp(rel, R3D_KEEP[i], n) == 0 && (rel[n] == 0 || rel[n] == '/');
    }
    if (!top) return false;
    for (int i = 0; i < (int)(sizeof(R3D_SKIP) / sizeof(R3D_SKIP[0])); i++) {
        size_t n = strlen(R3D_SKIP[i]);
        if (strncmp(rel, R3D_SKIP[i], n) == 0 && rel[n] == '/') return false;
    }
    for (const char *c = rel; *c; ) {               // no component starting with '.'
        if (*c == '.') return false;
        const char *slash = strchr(c, '/');
        if (!slash) break;
        c = slash + 1;
    }
    return true;
}

static void R3DFile(const char *path, const char *rel, void *user)
{
    R3DScan *r = user;
    if (!R3DWanted(rel)) return;
    char *to = MonoStrf("r3d/%s", rel);
    if (to) AddCopy(r->P, path, to, NULL);
    else r->P->errors++;
    free(to);
    r->files++;
    // Sources of the prebuilt libraries (docs and licences don't count)
    if (strcmp(rel, "README.md") == 0 || strcmp(rel, "LICENSE") == 0) return;
    int group = strncmp(rel, "external/raylib/", 16) == 0 ? LIB_RAYLIB : strncmp(rel, "external/assimp/", 16) == 0 ? LIB_ASSIMP : LIB_R3D;
    long m = GetFileModTime(path);
    if (m > r->newest[group]) r->newest[group] = m;
}

// The static libraries monolith's build.sh made from this R3D tree (<r3d>/build-linux/lib,
// <r3d>/build-mingw/lib, <r3d>/build-web/lib, <r3d>/build-android/lib), as prebuilt/<target>/lib/ of the export, so the package's build.sh
// can skip the R3D build. A target is left out (with a message) when its libraries are
// missing or not a static Release build, or when the last build of that folder (build.sh
// appends cmake --build's output to monolith-build.log) failed or ran before the newest
// source file changed; the package then builds that target from source. (Not the libraries'
// own times: a change that recompiles nothing, e.g. an umbrella header, leaves them as they are.)
static const char *const PREBUILT_LIBS[] = { "libr3d.a", "libraylib.a", "libassimp.a", "libzlibstatic.a" };
enum { PREBUILT_LIB_COUNT = 4 };    // the libraries alone; some come with the version of what built them

// The targets with prebuilt libraries: the build folder in the R3D tree, the folder in prebuilt/, the
// name in messages, the command that builds them
typedef struct {
    const char *buildDir, *target, *label, *again;
    const char *version;        // the file that names the compiler kit's version, NULL: none
} PrebuiltTarget;
static const PrebuiltTarget PREBUILT_TARGETS[] = {
    { "build-linux", "linux", "Linux", "./build.sh", NULL },
    { "build-mingw", "win", "Windows", "./build.sh --win", NULL },
    { "build-web", "web", "web", "./build.sh --web", "emscripten-version.txt" },
    { "build-android", "android", "Android", "./build.sh --android", "ndk-version.txt" },
};
enum { PREBUILT_LINUX, PREBUILT_WIN, PREBUILT_WEB, PREBUILT_ANDROID, PREBUILT_TARGET_COUNT };
_Static_assert(sizeof(PREBUILT_TARGETS) / sizeof(PREBUILT_TARGETS[0]) == PREBUILT_TARGET_COUNT, "one entry per target");

// The files of a target in prebuilt/<target>/lib/
static int PrebuiltFiles(int target)
{
    return PREBUILT_LIB_COUNT + (PREBUILT_TARGETS[target].version != NULL);
}

static const char *PrebuiltFile(int target, int i)
{
    return i < PREBUILT_LIB_COUNT ? PREBUILT_LIBS[i] : PREBUILT_TARGETS[target].version;
}

// The targets whose libraries were added, "Linux, Windows" (heap; "" for none, NULL when out of memory)
static char *PrebuiltNames(const bool prebuilt[PREBUILT_TARGET_COUNT])
{
    char *out = MS_StrDup("");
    for (int t = 0; t < PREBUILT_TARGET_COUNT && out; t++) {
        if (!prebuilt[t]) continue;
        char *more = MonoStrf("%s%s%s", out, out[0] ? ", " : "", PREBUILT_TARGETS[t].label);
        free(out);
        out = more;
    }
    return out;
}

// True when added; false with the reason in *why (MsgFree it)
static bool AddPrebuilt(Plan *P, const char *r3d, const R3DScan *rs, int t, MonoMsg *why)
{
    const char *buildDir = PREBUILT_TARGETS[t].buildDir, *target = PREBUILT_TARGETS[t].target;
    const char *again = PREBUILT_TARGETS[t].again;
    int files = PrebuiltFiles(t);
    char *argsPath = MonoStrf("%s%s/monolith-configure.args", r3d, buildDir);
    char *args = argsPath ? LoadFileText(argsPath) : NULL;
    free(argsPath);
    bool release = args && strstr(args, "-DCMAKE_BUILD_TYPE=Release\n") && strstr(args, "-DBUILD_SHARED_LIBS=OFF");
    if (args) UnloadFileText(args);
    if (!release) {
        MsgSetf(why, "%s%s is not monolith's static Release build (run %s)", r3d, buildDir, again);
        return false;
    }
    for (int i = 0; i < files; i++) {
        char *lib = MonoStrf("%s%s/lib/%s", r3d, buildDir, PrebuiltFile(t, i));
        bool found = lib && FileExists(lib);
        if (!found) MsgSetf(why, "%s is missing (run %s)", lib ? lib : "a prebuilt library (out of memory)", again);
        free(lib);
        if (!found) return false;
    }
    long newest = rs->newest[LIB_R3D];
    if (rs->newest[LIB_RAYLIB] > newest) newest = rs->newest[LIB_RAYLIB];
    if (rs->newest[LIB_ASSIMP] > newest) newest = rs->newest[LIB_ASSIMP];
    // The last build succeeded when the log's last non-empty line is cmake's "Built target ..."
    char *log = MonoStrf("%s%s/monolith-build.log", r3d, buildDir);
    char *text = log && FileExists(log) ? LoadFileText(log) : NULL;
    bool built = false;
    if (text) {
        size_t n = strlen(text);
        while (n > 0 && (text[n - 1] == '\n' || text[n - 1] == '\r')) text[--n] = 0;
        const char *line = strrchr(text, '\n');
        built = strstr(line ? line + 1 : text, "Built target") != NULL;
        UnloadFileText(text);
    }
    bool fresh = built && GetFileModTime(log) >= newest;
    if (!fresh) MsgSetf(why, "the last build in %s%s %s (run %s)", r3d, buildDir,
                        built ? "ran before its newest source file changed" : "did not finish", again);
    free(log);
    if (!fresh) return false;
    for (int i = 0; i < files; i++) {
        char *from = MonoStrf("%s%s/lib/%s", r3d, buildDir, PrebuiltFile(t, i)), *to = MonoStrf("prebuilt/%s/lib/%s", target, PrebuiltFile(t, i));
        if (from && to) AddCopy(P, from, to, NULL);
        else P->errors++;
        free(from);
        free(to);
    }
    return true;
}

// #endregion

// ======================================================================================
// #region Runtime without the editor parts
// ======================================================================================

// The directive of a preprocessor line ("ifdef", "endif", ...) and its argument, or 0
static int Directive(const char *line, const char *end, const char **word, const char **arg)
{
    const char *c = line;
    while (c < end && (*c == ' ' || *c == '\t')) c++;
    if (c >= end || *c != '#') return 0;
    c++;
    while (c < end && (*c == ' ' || *c == '\t')) c++;
    *word = c;
    while (c < end && isalpha((unsigned char)*c)) c++;
    int n = (int)(c - *word);
    while (c < end && (*c == ' ' || *c == '\t')) c++;
    *arg = c;
    return n;
}

static bool IsEditorArg(const char *arg, const char *end)
{
    size_t n = strlen("MONOLITH_EDITOR");
    if ((size_t)(end - arg) < n || strncmp(arg, "MONOLITH_EDITOR", n) != 0) return false;
    const char *c = arg + n;
    while (c < end && (*c == ' ' || *c == '\t')) c++;
    return c == end || (c + 1 < end && c[0] == '/' && (c[1] == '/' || c[1] == '*'));
}

static bool IsBlank(const char *line, const char *end)
{
    for (const char *c = line; c < end; c++) if (!isspace((unsigned char)*c)) return false;
    return true;
}

// `text` without its MONOLITH_EDITOR blocks: `#ifdef MONOLITH_EDITOR` blocks dropped,
// `#ifndef MONOLITH_EDITOR` blocks kept, either one's `#else` part the other way round, the
// directives themselves removed; a blank line left doubled by a dropped block goes too.
// Nested #if blocks inside are followed; an editor block inside an editor block, or any
// other mention of MONOLITH_EDITOR left over, is an error (malloc'd result; NULL, the reason in
// MS_LastError()).
static char *StripEditor(const char *text, const char *what)
{
    size_t len = strlen(text);
    char *out = malloc(len + 1);
    if (!out) { MS_SetError("out of memory"); return NULL; }
    size_t o = 0;
    int inBlock = 0;        // 0 = outside, else the #if depth inside the editor block (1 = its own level)
    bool keep = true;       // inside a block: are its lines kept?
    bool dropped = false;   // a block was just dropped (for the blank-line rule)
    int lineNo = 0;
    for (const char *line = text; *line; ) {
        const char *end = strchr(line, '\n');
        const char *next = end ? end + 1 : line + strlen(line);
        if (!end) end = next;
        lineNo++;
        const char *word, *arg;
        int wl = Directive(line, end, &word, &arg);
        bool isIf = wl >= 2 && strncmp(word, "if", 2) == 0;
        bool emit = true;
        bool editorIf = (wl == 5 && strncmp(word, "ifdef", 5) == 0 && IsEditorArg(arg, end)) ||
                        (wl == 6 && strncmp(word, "ifndef", 6) == 0 && IsEditorArg(arg, end));
        if (editorIf) {
            if (inBlock) { MS_SetError("%s:%d: MONOLITH_EDITOR block inside another one", what, lineNo); free(out); return NULL; }
            inBlock = 1;
            keep = wl == 6;         // #ifndef: kept
            emit = false;
        } else if (inBlock && isIf) {
            inBlock++;
        } else if (inBlock == 1 && wl == 4 && strncmp(word, "else", 4) == 0) {
            keep = !keep;
            emit = false;
        } else if (inBlock == 1 && wl == 4 && strncmp(word, "elif", 4) == 0) {
            MS_SetError("%s:%d: #elif in a MONOLITH_EDITOR block", what, lineNo);
            free(out);
            return NULL;
        } else if (inBlock && wl == 5 && strncmp(word, "endif", 5) == 0) {
            if (--inBlock == 0) { emit = false; dropped = !keep || dropped; keep = true; }
        }
        if (inBlock && !keep) { emit = false; dropped = true; }
        if (emit) {
            // A dropped block between two blank lines leaves one of them
            bool blank = IsBlank(line, end);
            bool prevBlank = o == 0 || (o >= 2 && out[o - 1] == '\n' && out[o - 2] == '\n') || (o == 1 && out[0] == '\n');
            if (!(dropped && blank && prevBlank)) {
                memcpy(out + o, line, next - line);
                o += next - line;
            }
            dropped = false;
        }
        line = next;
    }
    out[o] = 0;
    if (inBlock) { MS_SetError("%s: unterminated MONOLITH_EDITOR block", what); free(out); return NULL; }
    if (strstr(out, "MONOLITH_EDITOR")) {
        MS_SetError("%s: MONOLITH_EDITOR is still mentioned after removing its blocks", what);
        free(out);
        return NULL;
    }
    return out;
}

// nob.h's licence as LICENSES/nob.txt (malloc'd; NULL when nob.h can't be read or has no licence
// block): nob.h has no licence file of its own, its text sits in the comment at the end of the
// header ("This software is available under 2 licenses": MIT or public domain), indented by three
// spaces. That block, unindented, under a line naming the library.
static char *NobLicence(const char *nobPath)
{
    char *t = FileExists(nobPath) ? LoadFileText(nobPath) : NULL;
    if (!t) return NULL;
    const char *from = strstr(t, "This software is available under 2 licenses");
    const char *to = from ? strstr(from, "*/") : NULL;
    // back from the marker to the start of its line (the indentation is dropped below)
    while (from && from > t && from[-1] != '\n') from--;
    static const char head[] = "nob.h by Alexey Kutepov (https://github.com/tsoding/nob.h), used by nob.c:\n\n";
    char *out = from && to ? malloc(sizeof(head) + (size_t)(to - from) + 1) : NULL;
    if (out) {
        char *o = out + sizeof(head) - 1;
        memcpy(out, head, sizeof(head) - 1);
        for (const char *line = from; line < to; ) {
            const char *end = memchr(line, '\n', (size_t)(to - line));
            end = end ? end + 1 : to;
            const char *p = line;
            for (int k = 0; k < 3 && p < end && *p == ' '; k++) p++;    // the comment's indentation
            memcpy(o, p, (size_t)(end - p));
            o += end - p;
            line = end;
        }
        *o = 0;
    }
    UnloadFileText(t);
    return out;
}

// A text file with every "@MAP@" replaced by the map's name (malloc'd)
static char *LoadTemplate(const char *path, const char *name)
{
    char *t = FileExists(path) ? LoadFileText(path) : NULL;
    if (!t) return NULL;
    size_t nameLen = strlen(name), count = 0;
    for (const char *p = strstr(t, "@MAP@"); p; p = strstr(p + 5, "@MAP@")) count++;
    char *out = malloc(strlen(t) + count * nameLen + 1);
    if (out) {
        char *o = out;
        for (const char *p = t; *p; ) {
            if (strncmp(p, "@MAP@", 5) == 0) { memcpy(o, name, nameLen); o += nameLen; p += 5; }
            else *o++ = *p++;
        }
        *o = 0;
    }
    UnloadFileText(t);
    return out;
}

// #endregion

// ======================================================================================
// #region README.md
// ======================================================================================

// The table of ASSETS.md (its lines starting with '|'), if it has any data rows
static void WriteAssets(FILE *f, const char *assetsPath)
{
    char *text = FileExists(assetsPath) ? LoadFileText(assetsPath) : NULL;
    int rows = 0;
    for (const char *p = text; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : p + strlen(p))
        if (*p == '|') rows++;
    // header + separator only: no assets
    for (char *line = rows > 2 ? text : NULL; line && *line; ) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (line[0] == '|') fprintf(f, "%s\n", line);
        line = next;
    }
    if (text) UnloadFileText(text);
    if (rows <= 2) fprintf(f, "No external assets: everything in this package was made for it.\n");
    fprintf(f, "\n");
}

// README.md as a malloc'd string (NULL on failure). ident: the map's C identifier when it has code of its own, else NULL
static char *MakeReadme(const MS_Scene *s, const char *name, const char *ident, const char *assetsPath, int pkgFiles,
                        const bool prebuilt[PREBUILT_TARGET_COUNT], bool texturePack)
{
    char *buf = NULL;
    size_t size = 0;
    FILE *f = tmpfile();                // (open_memstream is not on Windows)
    if (!f) return NULL;
    char when[32] = "";
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (tm) strftime(when, sizeof(when), "%Y-%m-%d %H:%M", tm);
    // What a build does about the libraries: "Build and run"
    char *targets = PrebuiltNames(prebuilt);
    char *libraries = targets && targets[0]
        ? MonoStrf("Prebuilt R3D, raylib and assimp libraries are included for %s (`prebuilt/`, built by monolith "
                   "from `r3d/`), so the build only compiles the viewer and the scene runtime and links them: "
                   "seconds. If linking against them fails (a compiler or C library older than the one they were "
                   "built with; for the web another Emscripten version, for Android another NDK release), `build.sh` says so and builds R3D, raylib "
                   "and assimp from `r3d/` instead (a few minutes, once); `./build.sh --from-source` always does. "
                   "The Linux and Windows libraries have R3D's GPU pass profiler compiled in (monolith uses it for "
                   "benchmarks): it stays off unless a program calls `R3D_SetProfilerEnabled`, and never changes "
                   "the image.\n\n",
                   targets)
        : MS_StrDup("The first build compiles R3D, raylib and assimp from `r3d/` as static libraries (a few minutes), later "
                    "builds only what changed.\n\n");

    fprintf(f, "# %s: a monolith map for raylib + R3D\n\n", name);
    fprintf(f, "Exported from the monolith map designer on %s: map format %d, %d boxes, %d models, %d materials, "
               "%d lights besides the sun, %d viewpoints, %d package files. Everything needed to build and run it is in "
               "this folder.\n\n",
            when, s->formatVersion, s->boxCount, s->modelCount, s->materialCount, s->lightCount, s->viewpointCount, pkgFiles);
    fprintf(f,
        "| Path | What |\n|---|---|\n"
        "| `%s/` | The map package: `%s.mapb` (the compiled map: what the program loads), `%s.map` (its source "
        "text: geometry, materials, lights, sky, fog, post-processing; see \"The compiled map\"), "
        "`MAP.md` (its design brief), `ASSETS.md` (sources and licences of external files) and every file the map uses. "
        "All paths inside are relative to this folder, so it can live anywhere. |\n"
        "| `monolith_scene.h`, `monolith_scene.c` | The scene runtime: loads and draws the package, and answers "
        "collision and ray queries against it. C11, depends only on raylib (raymath, rlgl) and R3D. monolith draws "
        "its maps with the same code. |\n"
        "| `monolith_lod.h`, `monolith_lod.c` | Automatic mesh levels of detail for the runtime. C11, libc and "
        "libm only. |\n"
        "| `monolith_occlusion.h`, `monolith_occlusion.c` | Finds what stands completely behind large boxes, for the "
        "runtime. C11, libc and libm only. |\n"
        "| `monolith_texpack.h`, `monolith_texpack.c` | Reads a texture pack (`<map>.mapt`), for the runtime. C11 and the "
        "system's file calls only. |\n"
        "| `monolith_texstream.h`, `monolith_texstream.c` | Which levels of its textures a scene needs from where the "
        "camera is, for the runtime. C11, libc and libm only. |\n"
        "| `viewer.c` | A plain example program: opens a window, loads the package, flies the camera and switches "
        "between the map's viewpoints. |\n"
        "| `page.html` | The web page around the viewer (`./build.sh --web`). |\n"
        "| `android.h`, `android.c` | What an Android app needs around the viewer (`./build.sh --android`): its files, "
        "messages on the screen, pause and return. |\n"
        "| `touch.h`, `touch.c` | Touch controls for phones, in the app and in the web page: a stick, looking around, buttons. |\n"
        "| `WebApp.java` | The app around the web page (`./build.sh --android-web`). |\n"
        "| `build.sh` | Builds the viewer with the bundled R3D in one step (Linux; `--win` for Windows, `--web` for "
        "the browser, `--android` and `--android-web` for phones). |\n"
        "| `nob.c`, `nob.h` | The build itself: `build.sh` compiles `nob.c` (a C program written on the single-header "
        "library `nob.h`) into `build/nob` and runs it. |\n"
        "| `r3d/` | The renderer monolith uses, MR3D (a modified R3D, https://github.com/404alya/MR3D), with the raylib and "
        "assimp it is built with (`r3d/external/`). Only what a build needs. |\n"
        "| `prebuilt/` | R3D, raylib and assimp as static libraries, built by monolith from `r3d/` "
        "(`prebuilt/<linux|win|web|android>/lib/`; the targets are listed under \"Build and run\"). |\n"
        "| `cmake/` | The MinGW-w64 toolchain file for `./build.sh --win`. |\n"
        "| `LICENSES/` | Licence texts of monolith, R3D, raylib, assimp, uthash and nob.h. |\n\n",
        name, name, name);
    if (texturePack)
        fprintf(f, "`%s/%s.mapt` is the map's texture pack: its textures as the graphics card stores them, for a faster load. It is "
                   "optional: without it, and for an image changed since, the program loads the images, with the same picture. "
                   "The web and Android builds leave it out.\n\n", name, name);

    fprintf(f,
        "## Build and run\n\n"
        "```sh\n"
        "./build.sh                # Linux x86_64   -> build/linux/viewer\n"
        "./build.sh --win          # Windows x86_64 -> build/win/viewer.exe (MinGW-w64 cross-compiler)\n"
        "./build.sh --web          # a web page     -> build/web/ (Emscripten; see \"In a browser\")\n"
        "./build.sh --android      # an Android app -> build/android/%s.apk (Android's SDK and NDK; see \"On Android\")\n"
        "./build.sh --android-web  # the web page as an app -> build/android-web/%s.apk (Emscripten, Android's SDK)\n"
        "build/linux/viewer        # opens %s (or: build/linux/viewer path/to/another/package)\n"
        "```\n\n"
        "The viewer's window is single-sampled: a 4x multisampled window is presented black on some drivers "
        "(Intel HD Graphics Gen11 on Windows), and R3D anti-aliases its own image (FXAA), so MSAA on the "
        "window would only smooth the text drawn on top. If the window stays black or misbehaves on some GPU "
        "or driver, the viewer's switches change one window setting each and write what they did to the log: "
        "`--msaa` (a 4x multisampled window; black on that driver), `--no-msaa` (the single-sampled "
        "default), `--vsync`, `--fps <n>` (frame cap, 0: none), `--finish` (`glFinish` before each swap) and "
        "`--gl-debug` (the driver's GL debug output, and a GL error check every 10 s). The list is at the "
        "top of `viewer.c`.\n\n"
        "%s"
        "The map package is copied next to the program, so `build/linux/` (or `build/win/`) can be moved as it is. "
        "The build defines `MS_PATCHED_R3D` because the R3D in `r3d/` is monolith's patched copy.\n\n"
        "Needs a C compiler (and the C++ runtime assimp uses) and on Linux the OpenGL / X11 libraries. Building R3D "
        "from source also needs cmake 3.22 or newer, python3 (R3D turns its shaders into C headers while building), "
        "a C++ compiler, and on Linux the X11 / OpenGL development headers raylib uses (Debian / Ubuntu: `libx11-dev "
        "libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl1-mesa-dev`; Fedora: `libX11-devel libXrandr-devel "
        "libXinerama-devel libXcursor-devel libXi-devel mesa-libGL-devel`; Arch: `libx11 libxrandr libxinerama "
        "libxcursor libxi mesa`). `--win` needs the `x86_64-w64-mingw32-gcc` / `-g++` cross-compilers (Debian / Ubuntu: "
        "`mingw-w64`; Arch: `mingw-w64-gcc`).\n\n"
        "In the viewer: hold the right mouse button to look around, `W` `A` `S` `D` to move, `E` / `Q` up and down, "
        "`SHIFT` faster, `LEFT` / `RIGHT` for the map's viewpoints (their names are shown at the top; `--view <n>` "
        "starts at viewpoint n). `--quality potato|low|medium|high|ultra` applies a quality preset (below); without it the map "
        "is drawn as written.\n\n", name, name, name,
        libraries ? libraries : "");
    free(libraries);
    free(targets);

    fprintf(f,
        "### In a browser\n\n"
        "`./build.sh --web` writes `build/web/`: the same viewer as a web page, for browsers with WebGL 2 on a "
        "computer with a graphics card (tested in Firefox and Brave, which is Chromium; Safari is untested). It needs Emscripten (`emcc`), found on `PATH` or "
        "through `$EMSDK`:\n\n"
        "```sh\n"
        "git clone https://github.com/emscripten-core/emsdk ~/emsdk              # once\n"
        "cd ~/emsdk && ./emsdk install latest && ./emsdk activate latest         # once\n"
        ". ~/emsdk/emsdk_env.sh                                                  # in every new shell\n"
        "./build.sh --web                                                        # in this folder\n"
        "python3 -m http.server 8000 --bind 127.0.0.1 --directory build/web      # try it: http://localhost:8000/\n"
        "```\n\n"
        "The page can't be opened as a file from the disk (`file://`): a browser doesn't let it load the map that way. "
        "**To publish it**, copy the whole `build/web/` folder to any static web host (GitHub Pages, itch.io, your own "
        "server); it needs no special HTTP headers and loads nothing from other servers:\n\n"
        "| File | What |\n|---|---|\n"
        "| `index.html`, `index.js`, `index.wasm` | The page and the program |\n"
        "| `index.data` | The map package as the program reads it: the compiled map, textures, models and shaders, without "
        "the map's source text and notes |\n"
        "| `LICENSES/` | Every licence text, and `LICENSES/%s/ASSETS.md` with the sources and credits of the map's "
        "files. The page doesn't show them: keep the folder next to it, and credit CC-BY files where your visitors see "
        "it |\n\n"
        "Let the server compress `.wasm`, `.js` and `.data` (gzip or Brotli) if it can. All files must come from the same "
        "build; after a new build copy all of them.\n\n"
        "The viewer's switches are parameters of the page's address: `?view=2` starts at viewpoint 2, `?variation=<n or "
        "name>` in a variation, `?quality=low` (`medium`, `high`, `ultra`) with a quality preset, for slower computers; "
        "several are joined with `&`: `?view=2&quality=medium`. The keys are the same; the right mouse button looks "
        "around. If the browser can't run it, the page says what is missing.\n\n"
        "**On a phone** the page shows touch controls (the left thumb moves, the right one looks around) and starts with the "
        "phone's preset `low`; the names of `quality` mean the phone's presets there. `desktop-<preset>` and `phone-<preset>` "
        "name one or the other anywhere, `map` is the map as written, and `phone=1` or `phone=0` says what the device is if "
        "the page is wrong about it.\n\n"
        "**Your own program in a browser.** The runtime and R3D build with Emscripten for a program with its own `main` "
        "too. Compile every C file with `emcc` and link with `em++` (assimp is C++), all of it with the Emscripten "
        "version the libraries were built with (`prebuilt/web/lib/emscripten-version.txt`):\n\n"
        "```sh\n"
        "F=\"-O2 -fwasm-exceptions\"                # the libraries are built so: needed in every compile and the link\n"
        "for c in main monolith_scene monolith_lod monolith_occlusion monolith_texpack monolith_texstream; do\n"
        "  emcc -std=gnu11 $F -DMS_PATCHED_R3D -I. -Ir3d/include -Ir3d/external/raylib/src -c $c.c -o $c.o\n"
        "done\n"
        "em++ $F main.o monolith_scene.o monolith_lod.o monolith_occlusion.o monolith_texpack.o monolith_texstream.o -o game.html -Lprebuilt/web/lib -lr3d -lraylib -lassimp -lzlibstatic \\\n"
        "  -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sUSE_GLFW=3 -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=4GB \\\n"
        "  -sSTACK_SIZE=1MB --preload-file %s --exclude-file '*.map' --exclude-file '*.mapt' --exclude-file '*.md'\n"
        "```\n\n"
        "No `-pthread`. A browser calls your frame function instead of your program looping: `emscripten_set_main_loop` in "
        "place of `while (!WindowShouldClose())`, as `viewer.c` does under `#ifdef __EMSCRIPTEN__`. `--preload-file` "
        "puts files where `MS_Load` finds them. Without the prebuilt libraries, build R3D with CMake (`emcmake cmake -S "
        "r3d -B build-web`) and the options `nob.c` lists in `BuildWeb`.\n\n", name, name);

    fprintf(f,
        "### On Android\n\n"
        "`./build.sh --android` writes `build/android/%s.apk`: the same viewer as an app for 64-bit ARM phones and tablets "
        "with Android 8 or newer and OpenGL ES 3.0. It is native code, without a browser and without Java code of its own "
        "(tested on one phone, a Mali-G52 with Android 15). It needs Android's NDK (release 27), its SDK (build tools and a "
        "platform, 35 or newer) and a JDK (17 or newer), found through `$ANDROID_NDK_HOME`, `$ANDROID_HOME` and "
        "`$JAVA_HOME`; what is missing is named. With USB debugging on in the phone's developer options:\n\n"
        "```sh\n"
        "./build.sh --android                                     # in this folder\n"
        "adb install -r build/android/%s.apk\n"
        "```\n\n"
        "| Option | What |\n|---|---|\n"
        "| `--package <id>` | The app's identity (default: `monolith.map.<name>`). Your own for an app you give away: "
        "`com.example.game` |\n"
        "| `--label <text>`, `--icon <png>` | Name and icon on the phone |\n"
        "| `--version <n>` | A whole number, higher for every release |\n"
        "| `--quality <preset>` | What the app starts with: `potato`, `low` (the default), `medium`, `high` or `ultra`. These are "
        "presets for phones (`MS_QualityPresetMobile`): lighter than the computer's of the same name, and all but `ultra` "
        "draw at a lower resolution and scale up |\n\n"
        "The left thumb moves, the right one looks around; the buttons go up, down, to the next viewpoint and to the next "
        "variation. A gamepad or a keyboard works too. BACK leaves the app.\n\n"
        "**Signing.** Without a key of your own the app is signed with this computer's debug key, which is enough to try "
        "it. To give it away, make a key once (`keytool -genkeypair -keystore my.keystore -alias game -keyalg RSA -validity "
        "10000`), keep it, and name it in the environment: `ANDROID_KEYSTORE`, `ANDROID_KEYSTORE_PASS`, "
        "`ANDROID_KEY_ALIAS`, `ANDROID_KEY_PASS`. A phone takes an update only with the same key. The licence texts are in "
        "the app and in `build/android/LICENSES/`: credit CC-BY files where your players see it.\n\n"
        "**Your own program on Android.** Put your code in place of `viewer.c`, or add its files to the list in "
        "`BuildAndroid` (`nob.c`), and keep `android.c`: the example at the top of `android.h` shows the calls in their "
        "order. An ordinary `main` with `while (!WindowShouldClose())` works; the app's files are unpacked at the first start, "
        "so `fopen` and `MS_Load` find them as on a computer. `touch.h` is optional.\n\n"
        "**The web page as an app.** `./build.sh --android-web` writes `build/android-web/%s.apk`: it builds the web page "
        "(above) and packs it, unchanged, into an app that shows it full screen in Android's own web view. One APK runs on "
        "phones with any processor, it is smaller, and it needs no NDK; without Emscripten it packs a `build/web/` that is "
        "already there. It is slower than the native app (on that Mali-G52 about 15 frames per second at the default "
        "`low`, where the native app has 22) and takes longer to start, so prefer `--android` where it runs. It needs Android 8 or newer and "
        "Android System WebView 95 or newer, which Google Play keeps up to date; the app has no permissions and loads nothing "
        "from the network. The options and the signing are the same; the package is `monolith.map.<name>.web` by default, so "
        "both apps can be installed at once.\n\n", name, name, name);

    if (MS_VariationCount(s) > 1) {     // a map with variations: the viewer's key and the calls
        fprintf(f, "**Variations.** The map has %d variations, other looks of the same level, all in the compiled map:",
                MS_VariationCount(s));
        for (int v = 0; v < MS_VariationCount(s); v++)
            fprintf(f, "%s %d `%s`%s", v ? "," : "", v, MS_VariationName(s, v), v ? "" : " (the map as written)");
        fprintf(f, ". `V` in the viewer shows the next one (its name is shown at the top), `--variation <n|name>` "
                   "starts in one (the viewer builds a variation at its first switch: a short pause the first time). In your own "
                   "program: `MS_LoadOptions.variation` to start in one (by default every variation is built at the "
                   "load, so every switch is instant; `.variationBuild = MS_VARIATIONS_ON_SWITCH` saves the memory), `MS_SetVariation(scene, v)` between frames, then `MS_ApplyEnvironment(scene)` "
                   "(and your quality preset and overrides) as after the load; `MS_SetGroupVariation` / "
                   "`MS_SetEntityVariation` show one group or object in another variation, `MS_EntityPresent` says "
                   "whether an object is there in the variation it is shown in. Collision and ray queries follow the "
                   "variation shown. The calls are documented in `monolith_scene.h` (\"Variations\").\n\n");
    }

    fprintf(f,
        "## The compiled map\n\n"
        "`%s/%s.mapb` is `%s.map` compiled by monolith: the same scene, already parsed, stored as fixed-size binary "
        "records (map format %d). The scene runtime reads only the compiled file (it has no text parser) and checks "
        "it completely before using it; `%s.map` is here as the source and is never read by the program. To change "
        "the map, edit `%s.map` (in monolith, or by hand: the format is described in monolith's `docs/map-format.md`) "
        "and compile it again with monolith, from this folder:\n\n"
        "```sh\n"
        "monolith --map %s --compile %s/%s.mapb\n"
        "```\n\n"
        "A compiled map from an older or newer monolith is refused with a message to compile it again.\n\n",
        name, name, name, s->formatVersion, name, name, name, name, name);
    if (MS_MapFileCount(s) > 1) {       // a map with imports: the parts are source too, flattened into the .mapb
        fprintf(f, "`%s.map` imports %d more map-text files, which are part of its source (edit them like it):", name,
                MS_MapFileCount(s) - 1);
        for (int i = 1; i < MS_MapFileCount(s); i++) fprintf(f, "%s `%s/%s`", i > 1 ? "," : "", name, MS_MapFileAt(s, i)->path);
        fprintf(f, ". They are compiled into the same `%s.mapb`, which holds the whole map: the program never reads "
                   "them either, and there is no compiled file per part.\n\n", name);
    }

    fprintf(f,
        "## Use the map in your own program\n\n"
        "Add `monolith_scene.c`, `monolith_lod.c`, `monolith_occlusion.c`, `monolith_texpack.c` and `monolith_texstream.c` to your sources, this folder to the include path and ship the `%s/` folder with the "
        "program (`MS_Load` on the folder opens its `.mapb`; the `.map` can stay behind). The scene only renders and "
        "answers queries: the window, the main loop, the camera, the player and the physics stay yours.\n\n"
        "```c\n"
        "#include \"monolith_scene.h\"\n\n"
        "InitWindow(1280, 720, \"game\");\n"
        "// The sun's shadow map size is an R3D init hint: read the package first, upload it after R3D_Init\n"
        "MS_Scene *scene = MS_Load(\"%s\", &(MS_LoadOptions){ .noGpu = true });\n"
        "if (!scene) { puts(MS_LastError()); return 1; }\n"
        "MS_SetInitHints(scene);\n"
        "R3D_Init(GetScreenWidth(), GetScreenHeight());\n"
        "R3D_SetAntiAliasingMode(R3D_ANTI_ALIASING_MODE_FXAA);   // what monolith uses\n"
        "MS_InitRenderer();          // GL state the scene needs (depth clamp), see \"Sun shadow\" below\n\n"
        "if (!MS_Upload(scene, NULL)) { puts(MS_LastError()); return 1; }   // (or MS_Load without noGpu, in one step)\n"
        "MS_ApplyEnvironment(scene);         // sky, ambient light, fog, SSAO/SSIL, bloom, tonemap ...\n\n"
        "while (!WindowShouldClose()) {\n"
        "    // ... your input, physics and camera ...\n"
        "    BeginDrawing();\n"
        "        MS_Draw(scene, camera, (RenderTexture){ 0 });   // one whole R3D frame\n"
        "    EndDrawing();\n"
        "}\n"
        "MS_Unload(scene);\n"
        "R3D_Close();\n"
        "CloseWindow();\n"
        "```\n\n"
        "**Inside your own R3D frame** (your objects and lights together with the scene):\n\n"
        "```c\n"
        "MS_FitClipPlanes(scene, camera);    // the far plane reaches the whole map (R3D_Begin reads it)\n"
        "R3D_Begin(camera);\n"
        "    MS_PushLights(scene, camera, (float)GetScreenWidth() / GetScreenHeight());   // sun + the map's lights\n"
        "    MS_DrawGeometry(scene);\n"
        "    R3D_PushLight(myLamp);                      // your own lights and draws as before\n"
        "    R3D_DrawMesh(playerMesh, playerMaterial, playerPos, 1.0f);\n"
        "R3D_End();\n"
        "```\n\n", name, name);
    if (ident) fprintf(f,
        "**The map's own code:** `%s/runtime/map.c` is this map's code: what moves in it, its effects, its text. The viewer runs it. In your program, "
        "compile that one file with your sources (it includes the others in its folder), once per map, and:\n\n"
        "```c\n"
        "const MS_MapCode *MS_MapCode_%s(void);      // MS_MAP_CODE(%s, ...) in map.c defines it\n\n"
        "MS_AttachMapCode(scene, MS_MapCode_%s());   // after MS_Upload; MS_Unload shuts it down\n\n"
        "// every frame\n"
        "MS_UpdateMapCode(scene, GetFrameTime());      // before R3D_Begin / MS_Draw: its steps and input\n"
        "MS_Draw(scene, camera, (RenderTexture){ 0 });  // draws its effects too\n"
        "MS_DrawMapCode2D(scene);                      // after it: its text\n"
        "```\n\n"
        "Without the attach call the map is drawn without its code. Inside your own R3D frame `MS_DrawGeometry` adds the "
        "effects; call `MS_EndFrame(scene)` after `R3D_End()`. A game with a fixed loop of its own drives the steps itself: "
        "`MS_StepMapCode` and `MS_FrameMapCode` in `monolith_scene.h`.\n\n", name, ident, ident, ident);
    fprintf(f,
        "The scene sets R3D's environment (`MS_ApplyEnvironment`); change fields of `R3D_GetEnvironment()` after it "
        "if your game needs other settings. **Map data for your game**: `scene->spawnFeet` / `spawnYawDeg` (the "
        "player start), `scene->viewpoints` (named cameras), `scene->colliders` (world AABBs of the boxes and the "
        "models' colliders, for your physics; a turned box's entry is its bounds, the exact test is `MS_Collides`; the boxes of a `collide off` material "
        "(`scene->materials[scene->boxRefs[i].material].noCollide`) are listed but never block; the shapes, `shape` "
        "lines, follow the models' colliders from `scene->shapeColliderFirst`, each as its box; the map's invisible "
        "walls, `barrier` lines, come last, from `scene->barrierColliderFirst`: they block but are never drawn), "
        "`scene->barriers` (those walls: world bounds, a turned one's exact shape in `shape`), `scene->shapes` (the "
        "drawn primitives: kind, world bounds, the box they fill in `shape`; `MS_ShapeKindName`), "
        "`scene->fogBanks` (the `fogbank` lines: patches of mist, no colliders), "
        "`scene->probes` (the `probe` lines: reflection probes, no colliders), "
        "`scene->turnedBoxes` / `scene->boxTurned` (boxes written with `rot`: centre, size along their own axes, "
        "rotation and axes; `boxTurned[i]` is box i's index in `turnedBoxes`, -1 for an axis-aligned box, and the "
        "array is NULL when no box is turned), `scene->bounds`. **Queries**: `MS_Collides(scene, box)` (strict "
        "overlap of an AABB with any collider, a turned box or barrier as its turned shape), `MS_ColliderTop` / "
        "`MS_ColliderBottom` (a collider's surface over a footprint, for standing on a slope), "
        "`MS_Raycast(scene, origin, dir, maxDist)` (boxes, turned boxes included, shape and model triangles; it passes "
        "through barriers, `MS_RaycastBarriers` finds them), "
        "`MS_ObjectRef` / `MS_ObjectBounds` for what a ray hit. `MS_InitRenderer` calls `glEnable` from libGL / "
        "opengl32, so link against it (as every raylib program does).\n\n");

    fprintf(f,
        "### Building it into your project\n\n"
        "With this folder's R3D (recommended: the full look, see \"Patched vs. upstream R3D\"), e.g. in CMake with "
        "this folder copied to `external/monolith/` of your project:\n\n"
        "```cmake\n"
        "set(R3D_RAYLIB_VENDORED ON CACHE BOOL \"\")             # raylib and assimp from r3d/external\n"
        "set(R3D_ASSIMP_VENDORED ON CACHE BOOL \"\")\n"
        "set(ASSIMP_BUILD_ZLIB ON CACHE BOOL \"\")\n"
        "set(R3D_BUILD_EXAMPLES OFF CACHE BOOL \"\")\n"
        "add_subdirectory(external/monolith/r3d)\n"
        "add_executable(game main.c external/monolith/monolith_scene.c external/monolith/monolith_lod.c\n"
        "               external/monolith/monolith_occlusion.c external/monolith/monolith_texpack.c external/monolith/monolith_texstream.c)\n"
        "target_include_directories(game PRIVATE external/monolith)\n"
        "target_compile_definitions(game PRIVATE MS_PATCHED_R3D)  # this R3D is the patched one\n"
        "target_link_libraries(game PRIVATE r3d raylib)\n"
        "```\n\n"
        "or, from this folder, against the prebuilt static libraries (`prebuilt/linux/lib`; after a build from "
        "source: `build/r3d-linux/lib`):\n\n"
        "```sh\n"
        "cc -std=c11 -O2 -DMS_PATCHED_R3D -I. -Ir3d/include -Ir3d/external/raylib/src main.c monolith_scene.c monolith_lod.c monolith_occlusion.c monolith_texpack.c monolith_texstream.c -o game \\\n"
        "   -Lprebuilt/linux/lib -lr3d -lraylib -lassimp -lzlibstatic -lstdc++ -lGL -lm -lpthread -ldl\n"
        "# Windows (MinGW-w64, prebuilt/win/lib): ... -lr3d -lraylib -lassimp -lzlibstatic -lstdc++ "
        "-lopengl32 -lgdi32 -lwinmm -lshell32 -static\n"
        "```\n\n"
        "**With your own R3D** (https://github.com/Bigfoot71/r3d) instead: the same lines against your R3D tree and its "
        "build folder, **without** `MS_PATCHED_R3D` (the runtime then uses upstream R3D's APIs only; the image "
        "differences are listed below). Define `MS_PATCHED_R3D` only when building against the R3D in `r3d/`. "
        "(`-lzlibstatic` only if your R3D bundles zlib, `ASSIMP_BUILD_ZLIB=ON`; a shared R3D build needs just "
        "`-lr3d -lraylib`.)\n\n");

    fprintf(f,
        "## Patched vs. upstream R3D\n\n"
        "The R3D in `r3d/` is MR3D, monolith's modified R3D (https://github.com/404alya/MR3D: its commits say what "
        "changed and why). The runtime compiles against both:\n\n"
        "| | `-DMS_PATCHED_R3D` (`r3d/`) | upstream R3D |\n|---|---|---|\n"
        "| Sun shadow | static world-fixed shadow tiles, one pair per cascade (`env shadow.cascades`, default 4), drawn once per map load (`R3D_PushLightFixedShadow`, patches 7, 41) | "
        "R3D's camera-fitted map, re-rendered when it no longer covers the view (`R3D_PushLightEx`) |\n"
        "| Depth pre-pass | on (`MS_RenderSettings.depthPrepass`, patch 6): expensive surface shaders run once per pixel | "
        "not available: same image, more GPU time with overdraw |\n"
        "| Level of detail (`MS_RenderSettings.lodPixels`) | far merged box meshes leave out boxes too small to be seen; "
        "the shadows are cast by the full geometry (patch 30) | the full geometry is always drawn (the image of `lodPixels` 0) |\n"
        "| Draws behind walls (`MS_RenderSettings.occlusion`) | what stands completely behind the map's large boxes isn't drawn for the camera | "
        "always drawn: same image |\n"
        "| Fog cache (`fogCacheVoxel`) | optional baked fog sun visibility (patch 8) | not available (off) |\n"
        "| Occlusion volume (`aoVolumeVoxel`) | optional baked world-space AO for the ambient light (patch 11) | not available (off) |\n"
        "| Sky light (`env skyLight.*`) | the ambient light dimmed where little sky is seen, a volume baked at load (patch 52) | not available (the ambient light is the same everywhere) |\n"
        "| Post passes | bloom composite folded into tonemapping, FXAA writes the final target, depth pyramid only as deep as used (patch 10) | same image, ~0.25 ms more GPU |\n\n"
        "What that means for the image, honestly:\n\n"
        "- **Same image:** patches 2, 3, 6 and 10 skip work whose result is discarded (0 pixels differ).\n"
        "- **Slightly different:** patch 7 vs. the camera-fitted map: a few hundred pixels per 26 test shots differ "
        "by more than 2/255 (16-bit depth rounding). Patch 9 (fog march): rounding level, a handful of pixels > 2/255.\n"
        "- **Visibly different when the camera turns:** patch 4. Upstream fades the volumetric-fog shadow, the fog's "
        "transmittance, the distance fog and the sun-shadow fade by *view depth*, so the same spot looks different at "
        "the centre and at the edge of the screen (fog thinner toward the edges, a sunlit opening that glows in the "
        "centre and dims at the edge). With upstream R3D expect ~0.3%% of pixels to differ by more than 8/255 from "
        "monolith, up to ~70/255 in fog-heavy views at the screen edge.\n"
        "- **Broken on AMD / Intel GPUs:** patch 1. Upstream's volumetric fog shaders fail to compile on strict GLSL "
        "drivers (a uniform member named `length`); NVIDIA accepts them. Upstream builds lose volumetric fog there "
        "unless that bug is fixed upstream.\n"
        "- Later patches (light clip boxes, the volumetric fog distance fade and fade-in) are ignored by upstream R3D: "
        "maps that use them look different there.\n\n");

    fprintf(f,
        "## Graphics quality presets\n\n"
        "`MS_QualityPreset(MS_QUALITY_POTATO / LOW / MEDIUM / HIGH / ULTRA)` gives an `MS_Quality` (render scale and upscale "
        "filter, anti-aliasing, sun shadow size / range / softness / mode, AO mode and the baked occlusion volume, "
        "SSAO/SSIL samples and radius, volumetric fog step / length / cache, distance fog, bloom, SSR/SSGI, exposure "
        "and colour trims, depth pre-pass). Every value is relative to the map, so ultra renders exactly what the map "
        "describes and an effect the map turns off stays off. `MS_QualityPresetMobile(level)` has lighter presets of the "
        "same names for phones and tablets. Apply it with `MS_ApplyQuality(scene, &q)` right after "
        "every `MS_ApplyEnvironment(scene)`, then `MS_ApplyRenderResolution(scene, w, h)`; `q.shadowSize`, "
        "`q.shadowCascades` and `q.shadowTaps` are R3D init hints, so put them into the load options with "
        "`MS_QualityLoadOptions(&q, &opt)` for the peek load before `R3D_Init` and for the real load. Lower presets need the patched R3D for the baked parts (fog cache, occlusion volume); with "
        "upstream R3D they fall back to the plain passes.\n\n");

    fprintf(f,
        "## Sun shadow and depth clamp\n\n"
        "R3D's sun shadow map has a limited depth range toward the sun; tall casters far away get clipped and their "
        "shadows pop as the camera turns. `MS_InitRenderer()` (call it once after `R3D_Init`) enables `GL_DEPTH_CLAMP` (R3D never "
        "changes that state), which flattens such casters onto the near plane instead, as monolith does. Without it "
        "such shadows can pop; the side effect is that geometry closer than the 1 cm near plane is clamped rather than cut away.\n\n");

    fprintf(f,
        "## Licences and attribution\n\n"
        "- R3D: zlib licence, `LICENSES/r3d.txt` (`r3d/LICENSE`)\n"
        "- raylib: zlib licence, `LICENSES/raylib.txt` (`r3d/external/raylib/LICENSE`); its own bundled libraries "
        "(GLFW, stb, miniaudio, ...) carry their licences in their sources under `r3d/external/raylib/src/external/`\n"
        "- assimp: BSD 3-clause licence, `LICENSES/assimp.txt` (`r3d/external/assimp/LICENSE`); its bundled libraries "
        "(zlib, pugixml, rapidjson, ...) carry theirs under `r3d/external/assimp/contrib/`\n"
        "- uthash: BSD licence, `LICENSES/uthash.txt`; tinycthread (zlib licence) and the glad loader carry theirs in "
        "their sources under `r3d/external/`\n"
        "- nob.h: MIT licence or public domain (Unlicense), `LICENSES/nob.txt` (the licence text at the end of `nob.h`)\n"
        "- The scene runtime (`monolith_scene.h/.c`, `monolith_lod.h/.c`, `monolith_occlusion.h/.c`, `monolith_texpack.h/.c`, `monolith_texstream.h/.c`), `viewer.c`, `page.html`, `build.sh` and `nob.c` are part of monolith: MIT licence, `LICENSES/monolith.txt`\n\n"
        "The map's own files, from `%s/ASSETS.md` (the package's record of every external file; keep it with the "
        "package and credit CC-BY assets as listed):\n\n", name);
    WriteAssets(f, assetsPath);

    bool ok = !ferror(f) && fseek(f, 0, SEEK_END) == 0;
    long n = ok ? ftell(f) : -1;
    if (n >= 0 && fseek(f, 0, SEEK_SET) == 0 && (buf = malloc((size_t)n + 1))) {
        size = fread(buf, 1, (size_t)n, f);
        buf[size] = 0;
        if (size != (size_t)n) { free(buf); buf = NULL; }
    }
    if (fclose(f) != 0) fprintf(stderr, "monolith: export: closing the temporary file: %s\n", strerror(errno));
    return buf;
}

// #endregion

// ======================================================================================
// #region Writing, cleanup
// ======================================================================================

static bool WriteFileBytes(const char *path, const void *data, size_t size, bool exec)
{
    char *dir = MS_StrDup(GetDirectoryPath(path));
    if (dir && dir[0] && !DirectoryExists(dir)) MakeDirectory(dir);
    free(dir);
    FILE *out = fopen(path, "wb");
    if (!out) { fprintf(stderr, "monolith: export: cannot write %s\n", path); return false; }
    bool ok = fwrite(data, 1, size, out) == size;
    ok &= fclose(out) == 0;
#ifndef _WIN32
    if (ok && exec) chmod(path, 0755);
#else
    (void)exec;
#endif
    if (!ok) fprintf(stderr, "monolith: export: error writing %s\n", path);
    return ok;
}

static bool CopyFileTo(const char *from, const char *to)
{
    char *dir = MS_StrDup(GetDirectoryPath(to));
    if (dir && dir[0] && !DirectoryExists(dir)) MakeDirectory(dir);
    free(dir);
    FILE *in = fopen(from, "rb");
    if (!in) { fprintf(stderr, "monolith: export: cannot read %s\n", from); return false; }
    FILE *out = fopen(to, "wb");
    if (!out) {
        fprintf(stderr, "monolith: export: cannot write %s\n", to);
        if (fclose(in) != 0) fprintf(stderr, "monolith: export: closing %s: %s\n", from, strerror(errno));
        return false;
    }
    char buf[65536];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) ok &= fwrite(buf, 1, n, out) == n;
    ok &= !ferror(in);
    if (fclose(in) != 0) fprintf(stderr, "monolith: export: closing %s: %s\n", from, strerror(errno));
    ok &= fclose(out) == 0;
    if (!ok) fprintf(stderr, "monolith: export: error copying %s to %s\n", from, to);
    return ok;
}

static int CompareLongerFirst(const void *a, const void *b)
{
    size_t la = strlen(*(char *const *)a), lb = strlen(*(char *const *)b);
    return la < lb ? 1 : la > lb ? -1 : strcmp(*(char *const *)a, *(char *const *)b);
}

// Removes what the plan wrote into `root` (its files, then the folders they made, deepest
// first, then root): only paths of this export, never anything else. False if something
// is left.
static bool RemoveWritten(const char *root, const Plan *P)
{
    bool ok = true;
    char **dirs = NULL;
    int dirCount = 0, dirCap = 0;
    for (int i = 0; i < P->count; i++) {
        char *path = MonoStrf("%s/%s", root, P->items[i].to);
        if (path && FileExists(path) && remove(path) != 0) ok = false;
        free(path);
        // every parent folder of the file inside root
        char *rel = MS_StrDup(P->items[i].to);
        for (char *slash = rel ? strrchr(rel, '/') : NULL; slash; slash = strrchr(rel, '/')) {
            *slash = 0;
            bool seen = false;
            for (int k = 0; k < dirCount && !seen; k++) seen = strcmp(dirs[k], rel) == 0;
            if (seen) break;
            char *copy = MS_StrDup(rel);
            char **slot = copy ? MS_PUSH(dirs, dirCount, dirCap) : NULL;
            if (!slot) { free(copy); ok = false; break; }
            *slot = copy;
        }
        free(rel);
    }
    if (dirCount) qsort(dirs, dirCount, sizeof(*dirs), CompareLongerFirst);
    for (int k = 0; k < dirCount; k++) {
        char *path = MonoStrf("%s/%s", root, dirs[k]);
        if (path && DirectoryExists(path) && RemoveDir(path) != 0) ok = false;
        free(path);
        free(dirs[k]);
    }
    free(dirs);
    if (DirectoryExists(root) && RemoveDir(root) != 0) ok = false;
    return ok;
}

// #endregion

// ======================================================================================
// #region Folders, the note, a compiled map's source
// ======================================================================================

static bool DirIsEmptyOrMissing(const char *dir)
{
    if (!DirectoryExists(dir)) return !FileExists(dir);
    FilePathList l = LoadDirectoryFilesEx(dir, NULL, false);
    bool empty = l.count == 0;
    UnloadDirectoryFiles(l);
    return empty;
}

static long long FileBytes(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long long)st.st_size : 0;
}

// The export's note (ExportNote): the success sentence of the last export
static MonoMsg note;

const char *ExportNote(void)
{
    return MsgText(&note);
}

void ExportShutdown(void)
{
    MsgFree(&note);
}

// A map-text file of a compiled map against what it was compiled from (MS_MapFile: size, FNV-1a 64):
// 0 the same, 1 changed, 2 not there
static unsigned char MapFileState(const MS_MapFile *F)
{
    FILE *f = fopen(F->fullPath, "rb");
    if (!f) return 2;
    unsigned long long h = 14695981039346656037ULL;     // FNV-1a 64 of the whole file
    long long n = 0;
    unsigned char buf[65536];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
        for (size_t i = 0; i < got; i++) h = (h ^ buf[i]) * 1099511628211ULL;
        n += (long long)got;
    }
    fclose(f);
    return h == F->hash && n == F->size ? 0 : 1;
}

// The map-text file that makes a compiled map stale (the first one that changed) or missing (the
// first one that is gone), so the message names a part when it is a part; `fallback` (the main
// file) when none is found
static const char *SourceFileFor(const MS_Scene *s, MS_SourceState state, const char *fallback)
{
    unsigned char want = state == MS_SOURCE_STALE ? 1 : 2;
    for (int i = 0; i < MS_MapFileCount(s); i++) {
        const MS_MapFile *F = MS_MapFileAt(s, i);
        if (F && MapFileState(F) == want) return F->fullPath;
    }
    return fallback;
}

// #endregion

// ======================================================================================
// #region Parts, jobs: one export of a command, from its plan to its place
// ======================================================================================

// The names of the parts, in ExportPart bit order (--export-only)
static const char *const PART_NAMES[] = { "map", "runtime", "viewer", "r3d", "licences" };
_Static_assert(sizeof(PART_NAMES) / sizeof(PART_NAMES[0]) == EXPORT_PART_COUNT, "one name per ExportPart bit");

bool ExportNeedsMap(unsigned parts)
{
    return (parts & (EXPORT_PART_MAP | EXPORT_PART_VIEWER)) != 0;
}

// 0: read; 1: unknown or empty name (MS_LastError: the sentence with the valid names)
unsigned char ExportParseParts(const char *list, unsigned *parts)
{
    unsigned bits = 0;
    for (const char *p = list;;) {
        const char *comma = strchr(p, ',');
        size_t n = comma ? (size_t)(comma - p) : strlen(p);
        int found = -1;
        for (int i = 0; i < EXPORT_PART_COUNT && found < 0; i++)
            if (strlen(PART_NAMES[i]) == n && strncmp(p, PART_NAMES[i], n) == 0) found = i;
        if (found < 0 && n == 8 && strncmp(p, "licenses", 8) == 0) found = PART_LICENCES;   // (the folder's spelling)
        if (found < 0) {
            MS_SetError("unknown export part '%.*s' (the parts: map, runtime, viewer, r3d, licences; several as a comma "
                        "list, e.g. runtime,map)", (int)n, p);
            return 1;
        }
        bits |= 1u << found;
        if (!comma) break;
        p = comma + 1;
    }
    *parts = bits;
    return 0;
}

// One export of the command while ExportScene runs: its folders, its plan, what it wrote and moved
typedef struct {
    const ExportTarget *t;
    char *outDir;           // t->dir without trailing separators
    char *abs;              // outDir absolute, '/'-separated, without "." / ".." (the overlap check)
    char *staging;          // <outDir>.partial (+ "-<n>" for the n-th export of the command into that folder)
    char *replaced;         // <outDir>.replaced-<stamp> (+ "-<n>"): where an overwrite moves the old paths
    Plan P;
    char name[MS_PATH_MAX]; // the package's name ("" without a map)
    int pkgFiles;           // files of the map part, the compiled map included
    int r3dFiles;           // R3D source files (the prebuilt libraries are counted apart)
    bool prebuilt[PREBUILT_TARGET_COUNT];   // prebuilt libraries added (PREBUILT_LINUX ...)
    bool code;                  // the package has code of its own (runtime/map.c)
    bool ownFolder;         // the map is its package folder's own map (unused files are listed)
    int files[PART_INDEX_COUNT];
    long long bytes[PART_INDEX_COUNT];

    // Overwrite: the paths it replaces, relative to outDir (a top-level path, or each file under a
    // folder a game shares with others: LICENSES/, cmake/), and per path what was done (bit 1: the old
    // one moved to `replaced`, bit 2: the new one moved into place); the folders made while moving
    char **units;
    int unitCount, unitCap;
    unsigned char *state;
    char **made;
    int madeCount, madeCap;

    bool staged;            // <staging> holds this export's files
    bool placed;            // without overwrite: <staging> renamed to outDir
    bool hadEmptyDir;       // without overwrite: outDir existed (empty) and was removed for that rename
    bool anyMoved;          // an old path went to <replaced>
} Job;

static void FreeJob(Job *J)
{
    free(J->outDir);
    free(J->abs);
    free(J->staging);
    free(J->replaced);
    FreePlan(&J->P);
    for (int i = 0; i < J->unitCount; i++) free(J->units[i]);
    free(J->units);
    free(J->state);
    for (int i = 0; i < J->madeCount; i++) free(J->made[i]);
    free(J->made);
}

// `path` as an absolute, '/'-separated path without "." and ".." components or doubled separators
// (lexical: symlinks are not followed); heap, NULL when out of memory
static char *AbsPath(const char *path)
{
    bool absolute = path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
    char *joined = absolute ? MS_StrDup(path) : MonoStrf("%s/%s", GetWorkingDirectory(), path);
    char *out = joined ? malloc(strlen(joined) + 2) : NULL;
    if (!out) { free(joined); return NULL; }
    for (char *c = joined; *c; c++) if (*c == '\\') *c = '/';
    size_t o = 0;
    const char *p = joined;
    if (p[0] && p[1] == ':') { out[o++] = p[0]; out[o++] = p[1]; p += 2; }     // a drive letter stays
    size_t rootLen = o;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = strchr(p, '/');
        if (!e) e = p + strlen(p);
        size_t n = (size_t)(e - p);
        if (n == 2 && p[0] == '.' && p[1] == '.') {         // back to the parent's end
            while (o > rootLen && out[o - 1] != '/') o--;
            if (o > rootLen) o--;
        } else if (!(n == 1 && p[0] == '.')) {
            out[o++] = '/';
            memcpy(out + o, p, n);
            o += n;
        }
        p = e;
    }
    if (o == rootLen) out[o++] = '/';
    out[o] = 0;
    free(joined);
    return out;
}

// Two absolute paths (AbsPath) are the same, or one is inside the other
static bool PathsMeet(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la > lb) { const char *t = a; a = b; b = t; size_t tl = la; la = lb; lb = tl; }
    return strncmp(a, b, la) == 0 && (b[la] == 0 || b[la] == '/' || (la > 0 && a[la - 1] == '/'));
}

// Something (a file, a folder, a link, even a dangling one) is at `path`
static bool PathExists(const char *path)
{
    struct stat st;
#ifdef _WIN32
    return stat(path, &st) == 0;
#else
    return lstat(path, &st) == 0;
#endif
}

static int MakeDir(const char *path)
{
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

// Makes the missing folders above `path`, one level at a time, and records each in J->made (so a
// rollback removes exactly those). False (errno set) when one can't be made.
static bool MakeParents(Job *J, const char *path)
{
    char *p = MS_StrDup(path);
    if (!p) { errno = ENOMEM; return false; }
    bool ok = true;
    for (char *c = p + 1; *c && ok; c++) {
        if (*c != '/' && *c != '\\') continue;
        char sep = *c;
        *c = 0;
        if (!(c > p && c[-1] == ':') && !PathExists(p)) {
            char *copy = MS_StrDup(p);
            char **slot = copy ? MS_PUSH(J->made, J->madeCount, J->madeCap) : NULL;
            if (!slot) { free(copy); errno = ENOMEM; ok = false; }
            else if (MakeDir(p) != 0) { free(copy); J->madeCount--; ok = false; }
            else *slot = copy;
        }
        *c = sep;
    }
    free(p);
    return ok;
}

// The paths an overwrite replaces (Job.units), from the plan: the map package, r3d/ and prebuilt/
// as whole folders (so nothing old stays inside them), every other file on its own (LICENSES/ and
// cmake/ may hold a game's own files)
static bool PlanUnits(Job *J)
{
    for (int i = 0; i < J->P.count; i++) {
        const char *to = J->P.items[i].to;
        const char *slash = strchr(to, '/');
        size_t n = strlen(to);
        if (slash) {
            size_t top = (size_t)(slash - to);
            bool whole = (J->name[0] && strlen(J->name) == top && strncmp(to, J->name, top) == 0) ||
                         (top == 3 && strncmp(to, "r3d", 3) == 0) || (top == 8 && strncmp(to, "prebuilt", 8) == 0);
            if (whole) n = top;
        }
        bool seen = false;
        for (int k = 0; k < J->unitCount && !seen; k++) seen = strlen(J->units[k]) == n && strncmp(J->units[k], to, n) == 0;
        if (seen) continue;
        char *unit = MS_StrNDup(to, n);
        char **slot = unit ? MS_PUSH(J->units, J->unitCount, J->unitCap) : NULL;
        if (!slot) { free(unit); return false; }
        *slot = unit;
    }
    J->state = calloc((size_t)J->unitCount + 1, 1);
    return J->state != NULL;
}

// The package name: the map file's name, so <dir>/<name>/<name>.map loads by folder
static void PackageName(const MS_Scene *s, char *name, size_t size)
{
    snprintf(name, size, "%s", GetFileNameWithoutExt(s->path));
    for (char *c = name; *c; c++) if (!(isalnum((unsigned char)*c) || *c == '-' || *c == '_')) *c = '_';
}

// The folder checks of one export, before anything is planned: 0 fine; 1 refused (MS_LastError: the
// whole "export: ..." sentence). jobs[0 .. index) are checked already (an export into the same folder
// as an earlier one gets its own .partial / .replaced names).
static unsigned char CheckJobFolder(Job *jobs, int index, const char *stamp)
{
    Job *J = &jobs[index];
    J->outDir = MS_StrDup(J->t->dir);
    if (!J->outDir) { MS_SetError("export: out of memory; nothing written"); return 1; }
    size_t ol = strlen(J->outDir);
    while (ol > 1 && (J->outDir[ol - 1] == '/' || J->outDir[ol - 1] == '\\')) J->outDir[--ol] = 0;
    if (!ol) { MS_SetError("export: empty folder name"); return 1; }
    if (ol >= MS_PATH_MAX) { MS_SetError("export: the folder name %s is too long; nothing written", J->outDir); return 1; }
    if (!J->t->overwrite && !DirIsEmptyOrMissing(J->outDir)) {
        if (DirectoryExists(J->outDir))
            MS_SetError("export: %s exists and is not empty (nothing written; --export-overwrite writes into it, replacing "
                        "only the paths the export writes)", J->outDir);
        else MS_SetError("export: %s is a file, not a folder (nothing written)", J->outDir);
        return 1;
    }
    if (J->t->overwrite && FileExists(J->outDir) && !DirectoryExists(J->outDir)) {
        MS_SetError("export: %s is a file, not a folder (nothing written)", J->outDir);
        return 1;
    }
    J->abs = AbsPath(J->outDir);
    if (!J->abs) { MS_SetError("export: out of memory; nothing written"); return 1; }
    int same = 0;           // earlier exports of the command into the same folder
    for (int k = 0; k < index; k++) same += strcmp(jobs[k].abs, J->abs) == 0;
    char suffix[16] = "";
    if (same) snprintf(suffix, sizeof(suffix), "-%d", same + 1);
    J->staging = MonoStrf("%s.partial%s", J->outDir, suffix);
    J->replaced = MonoStrf("%s.replaced-%s%s", J->outDir, stamp, suffix);
    if (!J->staging || !J->replaced) { MS_SetError("export: out of memory; nothing written"); return 1; }
    if (PathExists(J->staging)) {
        MS_SetError("export: %s is left from an earlier export: move it away first (nothing written)", J->staging);
        return 1;
    }
    if (J->t->overwrite && PathExists(J->replaced)) {
        MS_SetError("export: %s already exists: move it away first (nothing written)", J->replaced);
        return 1;
    }
    return 0;
}

// #region The map's code (docs/map-code.md 7)

// What a scan of the package's runtime/ folder works on
typedef struct {
    Plan *P;
    const char *root, *name;
    bool code;                  // runtime/map.c is there
    char *error;                // the first name of a missing file, as a sentence (heap)
} CodeScan;

// One string literal of a code file: a file of the package it names is exported (with a model's parts); one
// in a folder of assets that isn't there is an error. A path with a % is put together when the code runs: only
// what can be known here is checked
static void CodeLiteral(CodeScan *C, const char *file, int line, const char *s)
{
    if (!s[0] || s[0] == '/' || strstr(s, "..") || strchr(s, '%') || strchr(s, '\\')) return;
    char *full = MonoStrf("%s%s", C->root, s);
    if (!full) { C->P->errors++; return; }
    if (IsPathFile(full)) {
        AddPkg(C->P, C->root, C->name, s, NULL);
        if (IsModelFile(s)) AddModelParts(C->P, C->root, C->name, s);
    } else if (!DirectoryExists(full) && (strncmp(s, "shaders/", 8) == 0 || strncmp(s, "textures/", 9) == 0 || strncmp(s, "models/", 7) == 0)) {
        fprintf(stderr, "monolith: export: %s:%d: the package has no file %s\n", file, line, s);
        if (!C->error) C->error = MonoStrf("%s:%d: the package has no file %s", file, line, s);
        C->P->errors++;
    }
    free(full);
}

// The string literals of a C text, comments, character literals and #include lines left out
static void CodeLiterals(CodeScan *C, const char *file, const char *text)
{
    char *lit = malloc(strlen(text) + 1);
    if (!lit) { C->P->errors++; return; }
    int line = 1;
    bool start = true, include = false;     // (nothing but blanks on the line yet; an #include line)
    for (const char *p = text; *p; ) {
        if (*p == '\n') { line++; start = true; include = false; p++; continue; }
        if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        if (p[0] == '/' && p[1] == '*') {
            for (p += 2; *p && !(p[0] == '*' && p[1] == '/'); p++) line += *p == '\n';
            if (*p) p += 2;
            continue;
        }
        if (start && *p == '#') {
            const char *q = p + 1;
            while (*q == ' ' || *q == '\t') q++;
            include = strncmp(q, "include", 7) == 0;
        }
        if (*p != ' ' && *p != '\t') start = false;
        if (*p != '"' && *p != '\'') { p++; continue; }
        char quote = *p++;
        size_t n = 0;
        while (*p && *p != quote && *p != '\n') {
            if (*p == '\\' && p[1]) lit[n++] = *p++;
            line += *p == '\n';
            lit[n++] = *p++;
        }
        lit[n] = 0;
        if (*p == quote) p++;
        if (quote == '"' && !include) CodeLiteral(C, file, line, lit);
    }
    free(lit);
}

// A file of runtime/ (DirScan callback): every .c and .h goes along, but the generated id header, which is
// written anew (PlanMapCode)
static void CodeFile(const char *path, const char *rel, void *user)
{
    CodeScan *C = user;
    size_t n = strlen(rel);
    if (rel[0] == '.' || n < 3 || rel[n - 2] != '.' || (rel[n - 1] != 'c' && rel[n - 1] != 'h')) return;
    if (n > 6 && strcmp(rel + n - 6, "_ids.h") == 0) return;
    if (strcmp(rel, "map.c") == 0) C->code = true;
    char *pkg = MonoStrf("runtime/%s", rel), *text = LoadFileText(path);
    if (pkg && text) {
        AddPkg(C->P, C->root, C->name, pkg, NULL);
        CodeLiterals(C, path, text);
    } else C->P->errors++;
    UnloadFileText(text);
    free(pkg);
}

// The package's code and every file it names. True, with *code whether there is any; false with the reason
static bool PlanMapCode(Plan *P, const char *root, const char *name, bool *code)
{
    CodeScan C = { .P = P, .root = root, .name = name };
    char *dir = MonoStrf("%sruntime", root);
    DirScanStats st;
    if (dir && DirectoryExists(dir)) DirScan(dir, true, CodeFile, &C, &st);
    if (!dir) P->errors++;
    free(dir);
    *code = C.code;
    if (C.error) MS_SetError("%s", C.error);
    bool ok = !C.error;
    free(C.error);
    return ok;
}

// The id header, from the map as it is exported. A map without code of its own is exported without one when
// its names clash (nothing reads it); with code that is an error
static bool PlanIds(Plan *P, const MS_Scene *s, const char *name, bool code)
{
    char *text;
    unsigned char r = MapIdsText(s, &text);
    if (r == 1) return true;
    if (r == 2) {
        if (code) return false;
        fprintf(stderr, "monolith: export: no id header: %s\n", MS_LastError());
        return true;
    }
    char *ident = MapIdent(name), *to = ident ? MonoStrf("%s/runtime/%s_ids.h", name, ident) : NULL;
    if (to) AddData(P, to, text, false);
    else { free(text); P->errors++; }
    free(ident);
    free(to);
    return true;
}

// #endregion

// Plans every file of one export (J->P), by its parts. True when every source is there; false with
// the whole "export: ...; nothing written" sentence in MS_LastError(). s: NULL when no part needs the
// map; rt / r3d: the repo and the R3D tree ("" when no part reads them).
static bool PlanJob(Job *J, const MS_Scene *s, const char *rt, const char *r3d)
{
    unsigned parts = J->t->parts;
    Plan *P = &J->P;
    bool failed = false;        // the first reason not to write anything is in MS_LastError()

    // --- The map package (the map file renamed to <name>.map, every referenced file + model parts).
    // The dependencies include the files the map imports (docs/map-format.md 2.10): they are copied at
    // their package paths as source, like the .map, and compiled into the one <name>.mapb when written
    if (s) PackageName(s, J->name, sizeof(J->name));
    const char *name = J->name;
    const char *root = s ? s->root : "";
    if (parts & EXPORT_PART_MAP) {
        P->part = PART_MAP;
        size_t rootLen = strlen(root);
        char mapRel[MS_PATH_MAX + 8];
        snprintf(mapRel, sizeof(mapRel), "%s.map", name);
        AddPkg(P, "", name, s->path, mapRel);
        for (int i = 1; i < MS_DependencyCount(s); i++) {
            const char *dep = MS_Dependency(s, i);
            if (strncmp(dep, root, rootLen) != 0) {
                fprintf(stderr, "monolith: export: %s is outside the package %s\n", dep, root);
                P->errors++;
                continue;
            }
            const char *rel = dep + rootLen;
            AddPkg(P, root, name, rel, NULL);
            if (IsModelFile(rel)) AddModelParts(P, root, name, rel);
        }
        if (!PlanMapCode(P, root, name, &J->code)) failed = true;
        // Provenance and licence files next to what was copied: the <file>.asset.md sidecar of
        // every copied file (models and textures have them), and licence texts in the same folders
        // (e.g. models/kenney-License.txt), so the export carries the records ASSETS.md cites
        for (int k = 0, n = P->count; k < n; k++) {
            const char *rel = P->items[k].pkgPath;
            char side[MS_PATH_MAX + 16];
            snprintf(side, sizeof(side), "%s.asset.md", rel);
            if (FileExistsf("%s%s", root, side)) AddPkg(P, root, name, side, NULL);
        }
        for (int k = 0, n = P->count; k < n; k++) {
            char dirRel[MS_PATH_MAX];
            snprintf(dirRel, sizeof(dirRel), "%s", P->items[k].pkgPath);
            char *slash = strrchr(dirRel, '/');
            if (!slash) continue;               // package root: only MAP.md / ASSETS.md, below
            *slash = 0;
            char *dirPath = MonoStrf("%s%s", root, dirRel);
            if (!dirPath) { fprintf(stderr, "monolith: export: out of memory\n"); P->errors++; continue; }
            FilePathList files = LoadDirectoryFiles(dirPath);
            free(dirPath);
            for (unsigned int i = 0; i < files.count; i++) {
                const char *base = GetFileName(files.paths[i]);
                char lower[256];
                int j = 0;
                for (; base[j] && j < (int)sizeof(lower) - 1; j++) lower[j] = (char)tolower((unsigned char)base[j]);
                lower[j] = 0;
                if (IsPathFile(files.paths[i]) && (strstr(lower, "license") || strstr(lower, "licence") || strstr(lower, "copying"))) {
                    char *rel = MonoStrf("%s/%s", dirRel, base);
                    if (rel) AddPkg(P, root, name, rel, NULL);
                    else { fprintf(stderr, "monolith: export: out of memory\n"); P->errors++; }
                    free(rel);
                }
            }
            UnloadDirectoryFiles(files);
        }
        // Docs of the package (each one that exists next to the map)
        J->ownFolder = strcmp(GetFileNameWithoutExt(s->path), GetFileName(GetDirectoryPath(s->path))) == 0;
        static const char *const DOCS[] = { "MAP.md", "ASSETS.md" };
        for (int i = 0; i < 2; i++)
            if (FileExistsf("%s%s", root, DOCS[i])) AddPkg(P, root, name, DOCS[i], NULL);
        if (!failed && !PlanIds(P, s, name, J->code)) failed = true;
        // (+ the compiled map and the texture pack, made after writing the package)
        J->pkgFiles = P->count + 1 + (J->t->texturePack ? 1 : 0);
    }

    // --- The runtime without its editor parts
    if (parts & EXPORT_PART_RUNTIME) {
        P->part = PART_RUNTIME;
        static const char *const RT[] = { "monolith_scene.h", "monolith_scene.c", "monolith_lod.h", "monolith_lod.c",
                                          "monolith_occlusion.h", "monolith_occlusion.c", "monolith_texpack.h",
                                          "monolith_texpack.c", "monolith_texstream.h", "monolith_texstream.c" };
        for (size_t i = 0; i < sizeof(RT) / sizeof(RT[0]) && !failed; i++) {
            char *textPath = MonoStrf("%sruntime/%s", rt, RT[i]);
            char *text = textPath ? LoadFileText(textPath) : NULL;
            free(textPath);
            char *clean = text ? StripEditor(text, RT[i]) : NULL;     // (NULL: it says why)
            if (!text) MS_SetError("cannot read %sruntime/%s", rt, RT[i]);
            failed = !clean;
            if (text) UnloadFileText(text);
            if (clean) AddData(P, RT[i], clean, false);
        }
    }

    // --- viewer.c, its Android parts, page.html (the web build's page), build.sh (the launcher) and nob.c (the build program) from
    // the templates, nob.h, which nob.c is written on, and the MinGW toolchain file
    if (parts & EXPORT_PART_VIEWER) {
        P->part = PART_VIEWER;
        static const char *const TEMPLATES[] = { "viewer.c", "android.h", "android.c", "touch.h", "touch.c", "WebApp.java", "page.html", "build.sh", "nob.c" };
        for (int i = 0; i < (int)(sizeof(TEMPLATES) / sizeof(TEMPLATES[0])) && !failed; i++) {
            char *path = MonoStrf("%sruntime/export/%s", rt, TEMPLATES[i]);
            char *text = path ? LoadTemplate(path, name) : NULL;
            free(path);
            if (text) AddData(P, TEMPLATES[i], text, strcmp(TEMPLATES[i], "build.sh") == 0);
            else {
                MS_SetError("cannot read %sruntime/export/%s", rt, TEMPLATES[i]);
                failed = true;
            }
        }
        AddCopyf(P, "nob.h", "%ssrc/vendor/nob/nob.h", rt);
        AddCopyf(P, "cmake/mingw-w64-x86_64.cmake", "%scmake/mingw-w64-x86_64.cmake", rt);
    }

    // --- R3D and its dependencies (the tree, then the prebuilt libraries below: they need its newest times)
    R3DScan rs = { .P = P };
    if (parts & EXPORT_PART_R3D) {
        P->part = PART_R3D;
        DirScanStats st;
        if (!DirScan(r3d, true, R3DFile, &rs, &st) || st.stopped || st.linksSkipped) {
            if (!failed) MS_SetError("cannot list the R3D tree %s completely (symlinked folders or too many entries)", r3d);
            failed = true;
        }
        J->r3dFiles = rs.files;
    }

    // --- The licences of everything an export can carry
    if (parts & EXPORT_PART_LICENCES) {
        P->part = PART_LICENCES;
        char *nobHPath = MonoStrf("%ssrc/vendor/nob/nob.h", rt);
        char *nobLicence = nobHPath ? NobLicence(nobHPath) : NULL;
        free(nobHPath);
        if (!failed && !nobLicence) {
            MS_SetError("cannot read the licence at the end of %ssrc/vendor/nob/nob.h", rt);
            failed = true;
        }
        static const char *const LIC[][2] = {
            { "LICENSE", "LICENSES/r3d.txt" }, { "external/raylib/LICENSE", "LICENSES/raylib.txt" },
            { "external/assimp/LICENSE", "LICENSES/assimp.txt" }, { "external/uthash/LICENSE", "LICENSES/uthash.txt" },
        };
        for (int i = 0; i < 4; i++) AddCopyf(P, LIC[i][1], "%s%s", r3d, LIC[i][0]);
        AddCopyf(P, "LICENSES/monolith.txt", "%sLICENSE", rt);    // the runtime, viewer.c, build.sh, nob.c
        AddData(P, "LICENSES/nob.txt", nobLicence, false);
    }

    // Prebuilt R3D, raylib and assimp for each target monolith has built
    if (parts & EXPORT_PART_R3D) {
        P->part = PART_R3D;
        for (int t = 0; t < PREBUILT_TARGET_COUNT; t++) {
            MonoMsg skipped = { 0 };
            J->prebuilt[t] = AddPrebuilt(P, r3d, &rs, t, &skipped);
            if (!J->prebuilt[t]) printf("monolith: export: no prebuilt %s libraries: %s; the package builds them from source\n",
                                        PREBUILT_TARGETS[t].label, MsgText(&skipped));
            MsgFree(&skipped);
        }
    }

    // README.md: only the full export (it describes the whole folder)
    if (parts == EXPORT_PART_ALL) {
        P->part = PART_README;
        char assets[MS_PATH_MAX + 16];
        snprintf(assets, sizeof(assets), "%sASSETS.md", root);
        char code[MS_PATH_MAX + 16];
        snprintf(code, sizeof(code), "%sruntime/map.c", root);
        char *ident = FileExists(code) ? MapIdent(name) : NULL;
        AddData(P, "README.md", MakeReadme(s, name, ident, assets, J->pkgFiles, J->prebuilt, J->t->texturePack), false);
        free(ident);
    }

    // --- Every source must exist before anything is written
    int missing = 0;
    for (int i = 0; i < P->count; i++) {
        if (!P->items[i].from || FileExists(P->items[i].from)) continue;
        fprintf(stderr, "monolith: export: missing: %s%s\n", P->items[i].from, P->items[i].pkgPath ? " (referenced by the map)" : "");
        if (!missing && !failed) {
            MS_SetError("%s is missing", P->items[i].from);
            failed = true;
        }
        missing++;
    }
    if (failed || P->errors) {
        if (missing > 1) MS_AppendError(" (and %d more, see the log)", missing - 1);
        MS_SetError("export: %s%s; nothing written", failed ? MS_LastError() : "errors while collecting the files (see the log)",
                    failed && P->errors > 1 ? " (more errors in the log)" : "");
        return false;
    }
    if (J->t->overwrite && !PlanUnits(J)) {
        MS_SetError("export: out of memory; nothing written");
        return false;
    }
    return true;
}

// Writes <staging>: every file of the plan, then for the map part the compiled map, compiled from the
// copied text, loaded again and compared with the scene. True when written and checked; false with the
// whole "export: ...; nothing written" sentence in MS_LastError() (what was written stays for
// RemoveWritten).
static bool WriteJob(Job *J, const MS_Scene *s)
{
    Plan *P = &J->P;
    bool ok = true;
    J->staged = true;
    for (int i = 0; i < P->count && ok; i++) {
        const PlanItem *it = &P->items[i];
        char *to = MonoStrf("%s/%s", J->staging, it->to);
        ok = to && (it->from ? CopyFileTo(it->from, to) : WriteFileBytes(to, it->data, it->size, it->exec));
#ifndef _WIN32
        if (ok && it->from && it->exec) chmod(to, 0755);
#endif
        long long b = ok ? (it->from ? FileBytes(it->from) : (long long)it->size) : 0;
        J->bytes[it->part] += b;
        J->files[it->part]++;
        free(to);
    }
    if (!ok) return MS_SetError("export: writing %s failed (see the log); nothing written", J->staging);
    if (!(J->t->parts & EXPORT_PART_MAP)) return true;

    // The compiled map, from the copied text: what the exported program loads
    const char *name = J->name;
    char *mapText = MonoStrf("%s/%s/%s.map", J->staging, name, name);
    char *compiledTo = MonoStrf("%s/%s.mapb", name, name);
    char *compiled = compiledTo ? MonoStrf("%s/%s", J->staging, compiledTo) : NULL;
    if (!mapText || !compiledTo || !compiled) {
        ok = false;
        MS_SetError("export: out of memory; nothing written");
    }
    if (ok) {
        P->part = PART_MAP;
        AddWritten(P, compiledTo);
        J->files[PART_MAP]++;
        if (!MS_Compile(mapText, compiled)) {
            ok = false;
            MS_SetError("export: the map does not compile: %s; nothing written", MS_LastError());
        }
        J->bytes[PART_MAP] += FileBytes(compiled);
    }
    if (ok) {
        MS_Scene *check = MS_Load(compiled, &(MS_LoadOptions){ .noGpu = true });
        if (!check) {
            ok = false;
            MS_SetError("export: the exported package does not load: %s; nothing written", MS_LastError());
        } else {
            if (check->boxCount != s->boxCount || check->modelCount != s->modelCount || check->entityCount != s->entityCount) {
                ok = false;
                MS_SetError("export: the exported package has a different object count; nothing written");
            }
            MS_Unload(check);
        }
    }
    // The texture pack, from the package as it was written
    if (ok && J->t->texturePack) {
        char *packTo = MonoStrf("%s/%s.mapt", name, name), *pack = packTo ? MonoStrf("%s/%s", J->staging, packTo) : NULL;
        MS_PackStats st;
        if (!pack) ok = MS_SetError("export: out of memory; nothing written");
        else {
            AddWritten(P, packTo);
            ok = PackTextures(compiled, pack, &st);
            if (!ok) MS_SetError("export: the texture pack: %s; nothing written", MS_LastError());
        }
        if (ok) {
            J->files[PART_MAP]++;
            J->bytes[PART_MAP] += st.bytes;
            printf("monolith: export: texture pack %s: %d textures, %.1f MB\n", packTo, st.textures, (double)st.bytes / 1e6);
        }
        free(packTo);
        free(pack);
    }
    free(mapText);
    free(compiledTo);
    free(compiled);
    return ok;
}

// Moves a written export into place. Without overwrite: <staging> is renamed to outDir (an empty
// outDir is removed first). With overwrite: per unit, the old path (if any) goes to <replaced>, then
// the new one into outDir. True when done; false with the reason (no "nothing written" yet: the
// caller knows whether the rollback worked) in MS_LastError(); what was done is recorded for UnplaceJob.
static bool PlaceJob(Job *J)
{
    if (!J->t->overwrite) {
        if (DirectoryExists(J->outDir)) {       // (empty: checked before)
            if (RemoveDir(J->outDir) != 0) return MS_SetError("export: cannot replace the empty folder %s: %s", J->outDir, strerror(errno));
            J->hadEmptyDir = true;
        }
        if (rename(J->staging, J->outDir) != 0)
            return MS_SetError("export: cannot rename %s to %s: %s", J->staging, J->outDir, strerror(errno));
        J->placed = true;
        return true;
    }
    bool ok = true;
    for (int k = 0; k < J->unitCount && ok; k++) {
        char *dst = MonoStrf("%s/%s", J->outDir, J->units[k]), *src = MonoStrf("%s/%s", J->staging, J->units[k]);
        char *old = MonoStrf("%s/%s", J->replaced, J->units[k]);
        if (!dst || !src || !old) ok = MS_SetError("export: out of memory");
        if (ok && PathExists(dst)) {
            if (!MakeParents(J, old) || rename(dst, old) != 0)
                ok = MS_SetError("export: cannot move %s to %s: %s", dst, old, strerror(errno));
            else { J->state[k] |= 1; J->anyMoved = true; }
        }
        if (ok) {
            if (!MakeParents(J, dst) || rename(src, dst) != 0)
                ok = MS_SetError("export: cannot move %s to %s: %s", src, dst, strerror(errno));
            else J->state[k] |= 2;
        }
        free(dst);
        free(src);
        free(old);
    }
    return ok;
}

// Undoes PlaceJob: the new paths back into <staging>, the old ones back where they were, the folders
// it made removed. True when everything is back; false with each path that is not appended to
// MS_LastError().
static bool UnplaceJob(Job *J)
{
    bool ok = true;
    if (!J->t->overwrite) {
        if (J->placed) {
            if (rename(J->outDir, J->staging) != 0) {
                ok = false;
                MS_AppendError(" (%s could not be moved back to %s: %s)", J->outDir, J->staging, strerror(errno));
            } else J->placed = false;
        }
        if (J->hadEmptyDir && !J->placed && !PathExists(J->outDir)) MakeDir(J->outDir);
        return ok;
    }
    for (int k = J->unitCount - 1; k >= 0; k--) {
        if (!J->state[k]) continue;
        char *dst = MonoStrf("%s/%s", J->outDir, J->units[k]), *src = MonoStrf("%s/%s", J->staging, J->units[k]);
        char *old = MonoStrf("%s/%s", J->replaced, J->units[k]);
        bool back = dst && src && old;
        if (back && (J->state[k] & 2) && rename(dst, src) != 0) {
            back = false;
            MS_AppendError(" (the new %s could not be moved back: %s; the old one is in %s)", dst, strerror(errno), old);
        }
        if (back && (J->state[k] & 1) && rename(old, dst) != 0) {
            back = false;
            MS_AppendError(" (the old %s could not be put back: %s; it is in %s)", dst, strerror(errno), old);
        }
        if (!dst || !src || !old) MS_AppendError(" (out of memory putting back %s)", J->units[k]);
        if (back) J->state[k] = 0;
        else ok = false;
        free(dst);
        free(src);
        free(old);
    }
    // The folders made while moving, deepest (latest) first; a folder still holding something stays
    for (int i = J->madeCount - 1; i >= 0; i--) RemoveDir(J->made[i]);
    return ok;
}

// The file and size report of a part, "runtime: 2 files, 0.4 MB" (heap; NULL when out of memory)
static char *PartsSummary(const Job *J)
{
    static const char *const LABEL[PART_INDEX_COUNT] = { "map", "runtime", "viewer", "r3d", "licences", "README" };
    char *out = MS_StrDup("");
    for (int i = 0; i < PART_INDEX_COUNT && out; i++) {
        if (!J->files[i]) continue;
        char *more = MonoStrf("%s%s%s: %d file%s, %.1f MB", out, out[0] ? "; " : "", LABEL[i], J->files[i],
                              J->files[i] == 1 ? "" : "s", J->bytes[i] / 1e6);
        free(out);
        out = more;
    }
    return out;
}

// After the export is in place: the unused files of the package, the size report line, and the
// export's own sentence into `note` (the full export's as before)
static void ReportJob(Job *J, const MS_Scene *s)
{
    // Files of the source package nothing refers to (only for a real package folder)
    if ((J->t->parts & EXPORT_PART_MAP) && J->ownFolder && DirectoryExists(s->root)) {
        UnusedScan u = { .P = &J->P, .mapPath = s->path };
        DirScanStats ust;
        DirScan(s->root, true, UnusedFile, &u, &ust);    // (dirscan.c: no symlinked folders, no path limit)
        if (u.skipped) printf("monolith: export: %d file(s) of %s are not used by the map\n", u.skipped, s->root);
        if (ust.linksSkipped) printf("monolith: export: %d symlinked folder(s) in %s not listed\n", ust.linksSkipped, s->root);
        if (ust.stopped) printf("monolith: export: listing of %s stopped after %d entries or %d folder levels\n", s->root,
                                DIRSCAN_MAX_ENTRIES, DIRSCAN_MAX_DEPTH);
    }
    long long total = 0;
    for (int i = 0; i < PART_INDEX_COUNT; i++) total += J->bytes[i];
    char *replacedNote = J->anyMoved ? MonoStrf("; the replaced files are in %s: trash it when they are not needed", J->replaced) : MS_StrDup("");
    if (J->t->parts == EXPORT_PART_ALL) {
        int libFiles = 0;
        for (int t = 0; t < PREBUILT_TARGET_COUNT; t++) if (J->prebuilt[t]) libFiles += PrebuiltFiles(t);
        char *names = PrebuiltNames(J->prebuilt);
        long long bytesOther = J->bytes[PART_RUNTIME] + J->bytes[PART_VIEWER] + J->bytes[PART_LICENCES] + J->bytes[PART_README];
        printf("monolith: export: %s: map package %d files (%.1f MB), R3D + raylib + assimp %d source files + %d prebuilt "
               "libraries (%.1f MB), runtime, viewer, build, README and licences %d files (%.1f MB)\n", J->outDir, J->pkgFiles,
               J->bytes[PART_MAP] / 1e6, J->r3dFiles, libFiles, J->bytes[PART_R3D] / 1e6, J->P.count - J->pkgFiles - J->r3dFiles - libFiles,
               bytesOther / 1e6);
        MsgSetf(&note, "exported %s (%d files, %.0f MB; prebuilt libraries: %s%s): build it with ./build.sh in that folder",
                J->outDir, J->P.count, total / 1e6,
                names && names[0] ? names : "none", replacedNote ? replacedNote : "");
        free(names);
    } else {
        char *parts = PartsSummary(J);
        MsgSetf(&note, "exported %s (%s%s)", J->outDir, parts ? parts : "", replacedNote ? replacedNote : "");
        free(parts);
    }
    free(replacedNote);
}

// #endregion

// ======================================================================================
// #region Export
// ======================================================================================

// The command's exports, all or nothing: 0 exported (note); 1 nothing written; 2 some old files could
// not be put back (MS_LastError: the whole "export: ..." sentence). Prints the result lines of each
// export when there are several; the caller prints the command's.
static unsigned char Export(const MS_Scene *s, const ExportTarget *targets, int count)
{
    if (count < 1) { MS_SetError("export: nothing to export"); return 1; }
    bool needsMap = false, needsRepo = false;
    for (int i = 0; i < count; i++) {
        if (!targets[i].parts || (targets[i].parts & ~(unsigned)EXPORT_PART_ALL)) {
            MS_SetError("export: %s: no valid parts; nothing written", targets[i].dir);
            return 1;
        }
        needsMap |= ExportNeedsMap(targets[i].parts);
        needsRepo |= (targets[i].parts & ~(unsigned)EXPORT_PART_MAP) != 0;
    }
    if (needsMap && !s) { MS_SetError("export: the map and viewer parts need a map; nothing written"); return 1; }
    if (!needsMap) s = NULL;

    // A compiled map: the export ships its text and compiles that, so the text must be current
    if (s) {
        const char *source;
        MS_SourceState state = MS_CompiledSource(s, &source);
        if (state != MS_SOURCE_TEXT) {
            if (state != MS_SOURCE_CURRENT) {
                const char *file = SourceFileFor(s, state, source);
                if (state == MS_SOURCE_STALE)
                    MS_SetError("export: %s was compiled from an older %s: export the .map (or compile it again); nothing written",
                                s->path, file);
                else
                    MS_SetError("export: %s is a compiled map and its source %s is not next to it: the export needs the map's text; "
                                "nothing written", s->path, file);
                return 1;
            }
            MS_Scene *text = MS_Load(source, &(MS_LoadOptions){ .noGpu = true });
            if (!text) {
                MS_SetError("export: %s; nothing written", MS_LastError());
                return 1;
            }
            unsigned char r = Export(text, targets, count);
            MS_Unload(text);            // (leaves the last error as it is)
            return r;
        }
    }

    Job *jobs = calloc((size_t)count, sizeof(*jobs));
    if (!jobs) { MS_SetError("export: out of memory; nothing written"); return 1; }
    for (int i = 0; i < count; i++) jobs[i].t = &targets[i];
    unsigned char r = 1;
    int staged = 0, placed = 0;
    char rt[MS_PATH_MAX] = "", r3d[MS_PATH_MAX] = "";      // the repo and the R3D tree (when a part reads them)

    // --- Every folder, then every source (the repo, the R3D tree), then every plan, then the overlaps
    char stamp[32] = "0000-00-00_000000";
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (tm) strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H%M%S", tm);
    for (int i = 0; i < count; i++) if (CheckJobFolder(jobs, i, stamp) != 0) goto done;

    // Sources: the repo's runtime and templates, the R3D tree monolith was built with
    if (needsRepo) {
        snprintf(rt, sizeof(rt), "%s", PROJECT_PATH);
        if (R3D_SOURCE_PATH[0]) snprintf(r3d, sizeof(r3d), "%s", R3D_SOURCE_PATH);
        else snprintf(r3d, sizeof(r3d), "%ssubmodules/mr3d/", PROJECT_PATH);
        if (!rt[0] || !FileExistsf("%sruntime/monolith_scene.c", rt) || !FileExistsf("%sCMakeLists.txt", r3d)) {
            MS_SetError("export: needs the monolith repo (runtime/, cmake/ and the R3D source %s): run it from "
                        "the repo's build (nothing written)", r3d[0] ? r3d : "submodules/mr3d/");
            goto done;
        }
    }
    for (int i = 0; i < count; i++) if (!PlanJob(&jobs[i], s, rt, r3d)) goto done;

    // Two exports must not write the same path: each one's paths (its folder, or with overwrite the
    // paths it replaces) and its .partial / .replaced folders, against the other's
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            const Job *A = &jobs[i], *B = &jobs[j];
            int na = A->t->overwrite ? A->unitCount + 2 : 2, nb = B->t->overwrite ? B->unitCount + 2 : 2;
            for (int a = 0; a < na; a++) {
                for (int b = 0; b < nb; b++) {
                    const Job *X[2] = { A, B };
                    int idx[2] = { a, b };
                    char *path[2];
                    for (int k = 0; k < 2; k++) {
                        const Job *J = X[k];
                        int at = idx[k];
                        const char *rel = at == 0 ? J->staging : at == 1 ? (J->t->overwrite ? J->replaced : J->outDir) : NULL;
                        char *joined = rel ? MS_StrDup(rel) : MonoStrf("%s/%s", J->outDir, J->units[at - 2]);
                        path[k] = joined ? AbsPath(joined) : NULL;
                        free(joined);
                    }
                    bool meet = path[0] && path[1] && PathsMeet(path[0], path[1]);
                    if (!path[0] || !path[1]) MS_SetError("export: out of memory; nothing written");
                    else if (meet)
                        MS_SetError("export: --export %s and --export %s would both write %s (give each path to one export: "
                                    "one --export with --export-only a,b, or --export-overwrite on both for different parts "
                                    "of one folder); nothing written", A->outDir, B->outDir,
                                    strlen(path[0]) >= strlen(path[1]) ? path[0] : path[1]);
                    bool stop = !path[0] || !path[1] || meet;
                    free(path[0]);
                    free(path[1]);
                    if (stop) goto done;
                }
            }
        }
    }

    // --- Write every <dir>.partial (a map part compiled and loaded again there)
    for (; staged < count; staged++) if (!WriteJob(&jobs[staged], s)) { staged++; goto done; }

    // --- Move them into place, in order; a failure puts back everything moved so far
    for (; placed < count; placed++) {
        if (!PlaceJob(&jobs[placed])) {
            bool back = true;
            for (int i = placed; i >= 0; i--) back &= UnplaceJob(&jobs[i]);
            r = back ? 1 : 2;
            if (back) MS_AppendError("; nothing written%s", count > 1 || jobs[placed].t->overwrite ? " (every old file is back in place)" : "");
            else MS_SetError("%s; the export failed and the paths above could not be put back", MS_LastError());
            placed = 0;
            goto done;
        }
    }
    r = 0;

done:
    // Remove what was written and not placed (after a failure: every .partial; after success: an
    // overwrite's .partial, now only empty folders)
    for (int i = 0; i < staged; i++) {
        if (jobs[i].placed) continue;
        if (jobs[i].staged && !RemoveWritten(jobs[i].staging, &jobs[i].P)) {
            if (r != 0) MS_AppendError(" (%s could not be removed completely)", jobs[i].staging);
            else printf("monolith: export: %s could not be removed completely\n", jobs[i].staging);
        }
    }
    if (r == 0) {
        for (int i = 0; i < count; i++) {
            ReportJob(&jobs[i], s);
            if (count > 1) printf("monolith: %s\n", MsgText(&note));
        }
        if (count > 1) {
            char *list = MS_StrDup("");
            for (int i = 0; i < count && list; i++) {
                char *more = MonoStrf("%s%s%s", list, i ? ", " : "", jobs[i].outDir);
                free(list);
                list = more;
            }
            MsgSetf(&note, "exported %d folders: %s", count, list ? list : "(out of memory)");
            free(list);
        }
    }
    for (int i = 0; i < count; i++) FreeJob(&jobs[i]);
    free(jobs);
    return r;
}

// 0: exported (note); 1: nothing written (err); 2: old files not all put back (err). Prints its own
// result line (see export.h)
unsigned char ExportScene(const MS_Scene *s, const ExportTarget *targets, int count, bool console)
{
    unsigned char r = Export(s, targets, count);
    const char *text = r == 0 ? MsgText(&note) : MS_LastError();
    if (console) fprintf(r == 0 ? stdout : stderr, "monolith: %s\n", text);
    else TraceLog(r == 0 ? LOG_INFO : LOG_WARNING, "monolith: %s", text);
    return r;
}

// Heap path (free it); NULL when out of memory. root is path scratch (repo root or exe dir)
char *ExportDefaultDir(const MS_Scene *s)
{
    char root[1024];
    if (PROJECT_PATH[0] && DirectoryExists(PROJECT_PATH)) snprintf(root, sizeof(root), "%s", PROJECT_PATH);
    else snprintf(root, sizeof(root), "%s", GetApplicationDirectory());
    char stamp[32] = "0000-00-00_000000";
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (tm) strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H%M%S", tm);
    return MonoStrf("%sexport/%s-%s", root, GetFileNameWithoutExt(s->path), stamp);
}

// #endregion
