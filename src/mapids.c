// The id header of a map's code: see mapids.h. The macros come from the map text's groups with an id and
// its `macro` keys; the file is generated, so it is never read back.
// Reference: docs/map-code.md 8

#include "mapids.h"
#include "msg.h"
#include <raylib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int id;
    char *name;                 // GRP_… / LINE_… with the package's hash
    const char *what;           // the group's name, or the kind of the line's object
    bool group;
    int file, line;
} IdMacro;

typedef struct {
    IdMacro *v;
    int count, cap;
} IdMacros;

static bool IsAlnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

char *MapIdent(const char *package)
{
    char *s = MS_StrDup(package);
    for (char *c = s; c && *c; c++) if (!IsAlnum(*c)) *c = '_';
    return s;
}

unsigned int MapIdHash(const char *package)
{
    unsigned int h = 2166136261u;
    for (const char *c = package; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
    return (h ^ (h >> 16)) & 0xffffu;
}

// `name` as a macro's: letters in capitals, digits, every run of anything else one '_', none at the ends.
// Heap; "" when nothing is left
static char *MacroName(const char *name)
{
    char *out = malloc(strlen(name) + 1);
    if (!out) return NULL;
    size_t n = 0;
    for (const char *c = name; *c; c++) {
        if (IsAlnum(*c)) out[n++] = *c >= 'a' && *c <= 'z' ? (char)(*c - 'a' + 'A') : *c;
        else if (n > 0 && out[n - 1] != '_') out[n++] = '_';
    }
    while (n > 0 && out[n - 1] == '_') n--;
    out[n] = 0;
    return out;
}

static void MacrosFree(IdMacros *M)
{
    for (int i = 0; i < M->count; i++) free(M->v[i].name);
    free(M->v);
    *M = (IdMacros){ 0 };
}

static int CompareMacros(const void *a, const void *b)
{
    const IdMacro *x = a, *y = b;
    return x->id < y->id ? -1 : x->id > y->id;
}

// The word for what object line `id` makes
static const char *LineKind(const MS_Scene *s, int id)
{
    for (int e = 0; e < s->entityCount; e++) {
        if (s->entityIds[e].stmt != (unsigned int)id) continue;
        switch (s->entityObjects[e].kind) {
            case MS_OBJ_BOX: return "box";
            case MS_OBJ_MODEL: return "model";
            case MS_OBJ_LIGHT: return "light";
            case MS_OBJ_BARRIER: return "barrier";
            case MS_OBJ_SHAPE: return "shape";
            case MS_OBJ_FOG_BANK: return "fog bank";
            case MS_OBJ_PROBE: return "probe";
            default: return "line";
        }
    }
    return "line";
}

static bool AddMacro(IdMacros *M, IdMacro m)
{
    IdMacro *slot = m.name ? MS_PUSH(M->v, M->count, M->cap) : NULL;
    if (!slot) { free(m.name); return MS_SetError("out of memory"); }
    *slot = m;
    return true;
}

static const char *FileOf(const MS_Scene *s, int file)
{
    const MS_MapFile *f = MS_MapFileAt(s, file);
    return f ? f->fullPath : s->path;
}

// Every special id with its macro, by id. False with the reason in MS_LastError()
static bool Collect(const MS_Scene *s, unsigned int hash, IdMacros *M)
{
    int keyCount;
    const MS_IdMacro *keys = MS_IdMacros(s, &keyCount);
    for (int g = 0; g < s->groupRecordCount; g++) {
        const MS_Group *G = &s->groupRecords[g];
        if (!G->id) continue;
        const char *given = NULL;
        for (int k = 0; k < keyCount && !given; k++) if (keys[k].group >= 0 && keys[k].id == G->id) given = keys[k].name;
        char *name = MacroName(given ? given : G->name);
        if (!name) return MS_SetError("out of memory");
        if (!name[0]) {
            free(name);
            return MS_SetError("%s:%d: group \"%s\" has no letter or digit to name its id by: add macro NAME to the group line",
                               FileOf(s, G->file), G->line, G->name);
        }
        IdMacro m = { .id = G->id, .name = MonoStrf("GRP_%s_%04X", name, hash), .what = G->name, .group = true,
                      .file = G->file, .line = G->line };
        free(name);
        if (!AddMacro(M, m)) return false;
    }
    for (int k = 0; k < keyCount; k++) {
        if (keys[k].group >= 0) continue;
        if (!AddMacro(M, (IdMacro){ .id = keys[k].id, .name = MonoStrf("LINE_%s_%04X", keys[k].name, hash),
                                    .what = LineKind(s, keys[k].id), .file = keys[k].file, .line = keys[k].line })) return false;
    }
    for (int i = 0; i < M->count; i++)
        for (int k = 0; k < i; k++)
            if (strcmp(M->v[i].name, M->v[k].name) == 0)
                return MS_SetError("%s:%d: the id's macro %s is also that of %s:%d: give one of them another name with macro NAME",
                                   FileOf(s, M->v[i].file), M->v[i].line, M->v[i].name, FileOf(s, M->v[k].file), M->v[k].line);
    if (M->count > 1) qsort(M->v, (size_t)M->count, sizeof(*M->v), CompareMacros);
    return true;
}

// The packages next to this one (<folder>/<name>/<name>.map): none may have its identifier or its hash
static bool CheckNeighbours(const MS_Scene *s, const char *package, const char *ident, unsigned int hash)
{
    char *own = MS_StrDup(GetDirectoryPath(s->path));
    char *parent = own ? MonoStrf("%s/..", own) : NULL;
    bool ok = parent != NULL;
    if (!ok) MS_SetError("out of memory");
    FilePathList list = ok && strcmp(GetFileName(own), package) == 0 ? LoadDirectoryFiles(parent) : (FilePathList){ 0 };
    for (unsigned int i = 0; i < list.count && ok; i++) {
        const char *name = GetFileName(list.paths[i]);
        if (strcmp(name, package) == 0 || !DirectoryExists(list.paths[i])) continue;
        char *map = MonoStrf("%s/%s.map", list.paths[i], name), *other = MapIdent(name);
        ok = map && other;
        if (!ok) MS_SetError("out of memory");
        else if (FileExists(map) && (strcmp(other, ident) == 0 || MapIdHash(name) == hash))
            ok = MS_SetError("packages %s and %s get the same %s in map code: rename one of them", package, name,
                             strcmp(other, ident) == 0 ? "identifier" : "id code");
        free(map);
        free(other);
    }
    if (list.paths) UnloadDirectoryFiles(list);
    free(own);
    free(parent);
    return ok;
}

// Appends printf output to the heap string *s (NULL: it ran out of memory, and stays so)
static void Append(char **s, char *more)
{
    char *joined = *s && more ? MonoStrf("%s%s", *s, more) : NULL;
    free(*s);
    free(more);
    *s = joined;
}

// The header's text with these macros
static char *Text(const char *package, const char *ident, unsigned int hash, const IdMacros *M)
{
    size_t width = 0;
    for (int i = 0; i < M->count; i++) if (strlen(M->v[i].name) > width) width = strlen(M->v[i].name);
    char *t = MonoStrf("// %s_ids.h: generated by monolith from the map, don't edit. %04X = %s\n"
                       "#ifndef MAP_IDS_%s\n#define MAP_IDS_%s\n\n", ident, hash, package, ident, ident);
    for (int i = 0; i < M->count; i++) {
        const IdMacro *m = &M->v[i];
        const char *q = m->group ? "\"" : "";
        Append(&t, MonoStrf("#define %-*s %10d   // %s%s%s\n", (int)width, m->name, m->id, q, m->what, q));
    }
    Append(&t, MonoStrf("%s#endif\n", M->count ? "\n" : ""));
    return t;
}

static unsigned char BuildText(const MS_Scene *s, bool evenEmpty, char **text)
{
    *text = NULL;
    char *package = MS_StrDup(GetFileNameWithoutExt(s->path));
    char *ident = package ? MapIdent(package) : NULL;
    unsigned int hash = package ? MapIdHash(package) : 0;
    IdMacros M = { 0 };
    unsigned char r = 2;
    if (!ident) MS_SetError("out of memory");
    else if (Collect(s, hash, &M)) {
        if (M.count == 0 && !evenEmpty) r = 1;
        else if (CheckNeighbours(s, package, ident, hash)) {
            *text = Text(package, ident, hash, &M);
            if (*text) r = 0;
            else MS_SetError("out of memory");
        }
    }
    MacrosFree(&M);
    free(package);
    free(ident);
    return r;
}

unsigned char MapIdsText(const MS_Scene *s, char **text) { return BuildText(s, false, text); }

char *MapIdsPath(const MS_Scene *s)
{
    char *ident = MapIdent(GetFileNameWithoutExt(s->path));
    char *path = ident ? MonoStrf("%sruntime/%s_ids.h", s->root, ident) : NULL;
    free(ident);
    return path;
}

unsigned char MapIdsWrite(const MS_Scene *s)
{
    if (MS_CompiledSource(s, NULL) != MS_SOURCE_TEXT) return 1;     // (a compiled map has no `macro` keys)
    char *path = MapIdsPath(s), *text = NULL, *temp = path ? MonoStrf("%s.tmp", path) : NULL;
    if (!temp) { free(path); MS_SetError("out of memory"); return 2; }
    unsigned char r = BuildText(s, FileExists(path), &text);
    if (r == 0) {
        char *old = FileExists(path) ? LoadFileText(path) : NULL;
        if (old && strcmp(old, text) == 0) r = 1;
        UnloadFileText(old);
    }
    if (r == 0) {
        // (in one step: a compiler running meanwhile reads the old file or the new one)
        MakeDirectory(GetDirectoryPath(path));
        FILE *f = fopen(temp, "wb");
        bool ok = f && fputs(text, f) >= 0;
        if (f && fclose(f) != 0) ok = false;
#ifdef _WIN32
        if (ok) remove(path);
#endif
        if (!ok || rename(temp, path) != 0) { MS_SetError("cannot write %s", path); r = 2; }
    }
    free(text);
    free(temp);
    free(path);
    return r;
}
