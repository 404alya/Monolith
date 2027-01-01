// The texture pack, <name>.mapt: a map's textures as the graphics card takes them (BC7, every mip level), so that a
// load only reads and uploads them. This file knows the format and reads it, checked.
// Plain C11 on libc and the system's file calls (no raylib, no R3D, no OpenGL), no global state.
// Reference: monolith's docs/code/monolith_texpack.md (in the monolith repository, not part of an export).
#ifndef MONOLITH_TEXPACK_H
#define MONOLITH_TEXPACK_H

#include <stdbool.h>
#include <stddef.h>

#define TPK_VERSION      1
#define TPK_LEVELS_MAX   16          // of a texture of 32768 px, the largest side

// One texture. Level 0 is the largest; the file holds a texture's levels in one piece, the smallest first
typedef struct {
    const char *key;                // what it is: a package path, or a model's texture (monolith_scene.c, "Texture pack")
    bool isColor;                   // sRGB. One key can be in the pack twice, as colour and as data
    bool solid;                     // every texel is opaque (false also where that isn't known)
    int width, height, levels;
    int format;                     // the pixel format of the image it was made from (the caller's number)
    unsigned long long sourceSize, sourceHash;  // of the files it was made from
    unsigned long long offset[TPK_LEVELS_MAX];   // per level: where it is in the file
} TPK_Entry;

// An open pack; { 0 }: none
typedef struct {
    TPK_Entry *entries;              // in the order they were written
    int count;
    unsigned long long size;        // of the file
    int *order;                     // the entries by key
    char *index;                    // the keys' memory
    void *file;
} TPK_Pack;

// Opens a pack and checks all of its index. NULL when it is open, else what is wrong with it (a constant text; *pack is
// then { 0 }). The file stays open until TPK_Close
const char *TPK_Open(TPK_Pack *pack, const char *path);
void TPK_Close(TPK_Pack *pack);

// The entry with this key, -1: none
int TPK_Find(const TPK_Pack *pack, const char *key, bool isColor);

// The bytes of one level, and of the levels first .. last (first <= last: `last` is the smaller picture)
size_t TPK_LevelSize(int width, int height, int level);
size_t TPK_RangeSize(const TPK_Entry *e, int first, int last);

// Reads the levels first .. last of an entry into `out`, of TPK_RangeSize bytes, with one read. Level l then begins at
// offset[l] - offset[last]. From any thread. False when the file can't be read (what is in `out` then is undefined)
bool TPK_Read(const TPK_Pack *pack, int entry, int first, int last, void *out);

#ifdef MONOLITH_EDITOR
// Writes a pack: Begin, Add for each texture, End. It is written as <path>.partial and gets its name at the end, so a pack
// that is there is replaced as a whole or not at all. Each returns NULL or what went wrong (a constant text); after an
// error only End is left to call
typedef struct {
    void *file;
    char *path, *partial;
    TPK_Entry *entries;              // (their keys: owned)
    int count, capacity;
    unsigned long long at;          // bytes written
    const char *error;
} TPK_Writer;

const char *TPK_WriteBegin(TPK_Writer *w, const char *path);

// Whether this texture is written already
bool TPK_WriteHas(const TPK_Writer *w, const char *key, bool isColor);

// data: the levels in one piece, the smallest first (TPK_RangeSize(e, 0, e->levels - 1) bytes). e->offset isn't read
const char *TPK_WriteAdd(TPK_Writer *w, const TPK_Entry *e, const void *data);

// keep: the pack is finished and named; else, and after an error, nothing is left of it. Frees the writer
const char *TPK_WriteEnd(TPK_Writer *w, bool keep);
#endif

#endif
