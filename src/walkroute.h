// --walk-to: can the player walk from here to there? The walk is the real one (PlayerStep, player.c)
// in fixed time steps, without input or a window
// Reference: docs/code/walkroute.md

#ifndef WALKROUTE_H
#define WALKROUTE_H

#include "player.h"

#define WALK_DT 0.016666667f    // one step of the walk: 60 a second

// What stopped the walk
typedef enum {
    WALK_BLOCK_NONE = 0,
    WALK_BLOCK_WALL,            // size: its height above the feet (0: more than WALK_WALL_SEEN)
    WALK_BLOCK_STEP,            // size: the step's height
    WALK_BLOCK_STEEP,           // a turned face steeper than the player walks up
    WALK_BLOCK_HEADROOM,        // size: the free height
    WALK_BLOCK_GAP,             // size: the opening's width
    WALK_BLOCK_DROP,            // size: how far the player fell (0: no floor at all below)
    WALK_BLOCK_LEVEL,           // under or over the point; size: how much higher the point is
    WALK_BLOCK_COUNT
} WalkBlockKind;

typedef struct {
    WalkBlockKind kind;
    float size;                 // m, by kind
    int collider;               // index into scene->colliders, -1: none
} WalkBlock;

// What the walk is asked for (feet positions)
typedef struct {
    bool on, fromSet, straight, jump;
    Vector3 from, to;
    Vector3 *via;               // --walk-via, in order (heap)
    int viaCount, viaCap;
    float grid;                 // the search's cell, m
    float every;                // a picture every so many metres
} WalkArgs;

// A walk along points, up to its end or to where it got stuck
typedef struct {
    bool arrived;
    Vector3 at;                 // the feet at the end; a fatal drop: the edge it fell from
    Vector3 toward;             // where it was walking to
    int point;                  // the point it was walking to (1-based), and how far it still was
    float left;
    WalkBlock block;
    float length, seconds;      // walked (horizontal), taken
    int drops;                  // falls of more than a step
    float dropMost;
    Vector3 dropAt;             // the highest one's edge
    Vector3 *trace;             // the feet after every step (heap)
    int traceCount, traceCap;
} WalkResult;

// The player on the way along one walk
typedef struct {
    Player p;
    bool jump;                  // may jump
    WalkResult *r;              // counts and trace go here; NULL: a trial
    float length, seconds;
    float legDrop;              // the leg's last fall of more than a step, 0: none
    Vector3 ledge;              // where it started
} Walker;

// Where a player who is meant to be at `point` stands: *feet. `maxDrop`: how far the floor may lie below.
// 0: ok; 1: inside something (*collider); 2: no floor below; 3: the floor is further down (*feet: there)
unsigned char WalkStand(Vector3 point, float maxDrop, Vector3 *feet, int *collider);
// The highest floor under the footprint within `depth` below the feet: true, *y and *collider (may be NULL)
bool WalkFloor(Vector3 feet, float depth, float *y, int *collider);
// Walks straight to `target` (its feet on its floor) and stops there. 0: arrived; 1: stuck (*block)
unsigned char WalkLeg(Walker *w, Vector3 target, WalkBlock *block);
// Walks from `from` along the points, all of them standing places (WalkStand). 0: arrived; 1: stuck; 2: out of memory
unsigned char WalkPoints(Vector3 from, const Vector3 *points, int count, bool jump, WalkResult *r);
void WalkResultFree(WalkResult *r);

// The player's box at `feet`; the first collider it overlaps, -1: none
BoundingBox WalkBody(Vector3 feet);
int WalkOverlap(Vector3 feet);
// The movable unit a collider belongs to, -1: none
int WalkMovable(int collider);
// "parts/a.map:12 (box, group "x")" and "wall", "step too high (0.46 m)" (heap; NULL: out of memory)
char *WalkObjectText(int collider);
char *WalkBlockText(const WalkBlock *b);

// --walk-to as a whole: checks the points, walks (or searches, walksearch.c), prints the result.
// 0: arrived; 1: not arrived; 2: it could not be tried, the reason in MS_LastError()
unsigned char WalkRun(const WalkArgs *a, WalkResult *r);

#endif
