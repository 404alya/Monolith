// Which levels of its textures a scene needs: from who uses them and where the camera is. No OpenGL, no scene types and
// no files: it only decides. monolith_scene.c (region "Texture streaming") loads and drops what TXS_Next says.
//
// A texture's level 0 is the largest. `first` is the largest level it has in memory: it has first .. levels - 1.
#ifndef MONOLITH_TEXSTREAM_H
#define MONOLITH_TEXSTREAM_H

#include <stdbool.h>
#include "raylib.h"

#define TXS_AHEAD       8.0f        // m: levels are loaded for a camera this much nearer than it is
#define TXS_SMALL       64          // px: levels of this size and smaller always stay
#define TXS_SLICE       2048        // users looked at per call

// One use of a texture: everything in these bounds draws it with at least `density` texels (of level 0) per metre.
// 0 or less: not known, or somewhere none at all: level 0 is wanted at any distance
typedef struct { BoundingBox bounds; float density; int texture; } TXS_User;

typedef struct {
    int width, height, levels;
    int top;                        // the smallest picture it can start at: `first` is 0 .. top
    int first;                      // what it has (or is on its way: TXS_Next)
    int whole;                      // how many users need all of it at any time
    bool stuck;                     // couldn't be read: left as it is
    float level, distance;          // wanted: the level as a number (INFINITY: no user); from the user that wants it most
    bool ahead;
    float nextLevel, nextDistance;  // the same, of the round under way
    bool nextAhead;
} TXS_Texture;

typedef struct {
    Vector3 position, forward;
    float pixels;                   // per metre at 1 m, where a pixel covers the least (a corner of the picture)
    bool flat;                      // an orthographic picture: `pixels` at every distance
} TXS_Camera;

typedef struct { int texture, first; } TXS_Change;      // the texture is to start at `first`

typedef struct {
    TXS_Texture *textures;
    int textureCount, textureCap;
    TXS_User *users;
    int userCount, userCap;
    int at;                         // the next user to look at
    int *order;                     // the textures, the most urgent first
    int orderCap;
    double held;                    // bytes of what the textures have
    double limit;                   // bytes (INFINITY: none)
    float bias;                     // added to every wanted level to keep the limit
    bool looked;                    // a round is complete: `level` is known
} TXS_Stream;

void TXS_Free(TXS_Stream *s);

// The largest level a texture can start at, 0 when it can only be whole: of TXS_SMALL and smaller, but only as far as
// every halving down to it is exact (else its levels wouldn't be those of the whole texture)
int TXS_Top(int width, int height, int levels);

// Adds a texture that has the levels from `first` on. Its index, -1 when out of memory
int TXS_AddTexture(TXS_Stream *s, int width, int height, int levels, int first);
bool TXS_AddUser(TXS_Stream *s, int texture, BoundingBox bounds, float density);
// by: 1 for a user more that needs all of it at any time, -1 for one less
void TXS_KeepWhole(TXS_Stream *s, int texture, int by);

// Looks at the next TXS_SLICE users (all: at every one of them, from the start). True when a round is complete: what is
// wanted is up to date
bool TXS_Look(TXS_Stream *s, const TXS_Camera *camera, bool all);

// The next texture to load or drop levels of, which from now on counts as done; false: nothing to do. Loads come
// first, the most urgent one first, unless they need room. drops: false: only loads that need no room
bool TXS_Next(TXS_Stream *s, bool drops, TXS_Change *change);

// The change didn't happen: the texture has the levels from `first` on, and is left as it is
void TXS_Failed(TXS_Stream *s, int texture, int first);

// How many textures miss a level they want
int TXS_Pending(const TXS_Stream *s);

// The bytes of a texture that starts at `first`
double TXS_Bytes(const TXS_Texture *t, int first);

#endif
