// --walk-to, the search: A* over the places a player can stand, found while it goes (a cell's floors are asked
// from the scene's colliders when the search gets there, several per column), so a short way never looks at the
// rest of the map. A move between two cells that isn't plain flat ground is made by PlayerStep itself. The way
// found is then walked as a whole; a place where that gets stuck is closed and the search goes on.
// Reference: docs/code/walkroute.md

#include "walksearch.h"

#define SEARCH_PLACES   24000000    // most places looked at (about 1.3 GB): then the search gives up
#define SEARCH_TRIES    50          // most ways walked
#define SEARCH_PROGRESS 500000      // a line on stderr every so many places
#define SEARCH_WEIGHT   1.2f        // of the distance still to go: a little longer ways, far fewer places
#define NEAR_WEIGHT     6.0f        // ... once there is no way: straight for the target's surroundings
#define SEARCH_JUMP     0.84f       // the highest floor a jump reaches (JUMP_SPEED in steps of WALK_DT)
#define SAME_FLOOR      0.02f       // two floors of a column nearer than this are one place
#define BACK_AFTER      200000      // places looked at before the search asks whether the target can be entered at all
#define BACK_MOST       100000      // places looked at for that, from the target backwards (6 250 m2 on a 0.25 m grid)
#define BACK_NEAR       500000      // more places looked at once it can't: for where the player gets nearest
#define DOORS_MOST      32          // movable units taken out of the way to see whether they are the reason

enum { MOVE_UNKNOWN = -2, MOVE_NONE = -1 };

// A place to stand: a cell of the grid and the floor there
typedef struct {
    int cx, cz;
    float y;                    // the feet
    float cost;                 // from the start; INFINITY: not reached (yet)
    int from;                   // the place before it, -1: a start
    int next[4];                // the places the moves +x -x +z -z lead to (MOVE_*), asked once
    int chain;                  // the next place in the hash chain, -1: the last
    bool done;
    bool noEnd;                 // the walk from here to the target got stuck
} Place;

typedef struct { float key; int place; } HeapEntry;

// A column of the grid whose floors are all known from `low` up (the search backwards)
typedef struct {
    int cx, cz;
    float low;
    int chain;                  // the next column in the hash chain, -1: the last
} Column;

typedef struct Search Search;
struct Search {
    float grid, ox, oz;         // the cells' centres: ox + cx * grid
    bool jump;
    int limit;                  // most places
    float weight;               // of the distance still to go (SEARCH_WEIGHT, NEAR_WEIGHT)
    Place *places;
    int count, cap;
    int *hash;                  // per slot the first place, -1: none
    int slots;
    HeapEntry *heap;
    int heapCount, heapCap;
    int *doors;                 // the movable units that stopped a move
    int doorCount, doorCap;
    Column *columns;            // (a search backwards only)
    int columnCount, columnCap;
    int *columnHash;            // BACK_SLOTS chains
    Search *back;               // from the target backwards, once it was asked: every place that leads to it, or
    bool backAsked, enclosed;   //   BACK_MOST of them; enclosed: every one, and the start is none of them
    bool memory;                // out of memory
};

static const int MOVE_X[4] = { 1, -1, 0, 0 }, MOVE_Z[4] = { 0, 0, 1, -1 };

// ======================================================================================
// #region Places
// ======================================================================================

static Vector3 PlaceFeet(const Search *s, int p)
{
    return (Vector3){ s->ox + (float)s->places[p].cx * s->grid, s->places[p].y, s->oz + (float)s->places[p].cz * s->grid };
}

static unsigned int Slot(const Search *s, int cx, int cz)
{
    unsigned int h = (unsigned int)cx * 73856093u ^ (unsigned int)cz * 19349663u;
    h ^= h >> 15;
    return h & (unsigned int)(s->slots - 1);
}

static int FindPlace(const Search *s, int cx, int cz, float y, float within)
{
    if (!s->slots) return -1;
    for (int p = s->hash[Slot(s, cx, cz)]; p >= 0; p = s->places[p].chain)
        if (s->places[p].cx == cx && s->places[p].cz == cz && fabsf(s->places[p].y - y) <= within) return p;
    return -1;
}

// The place at this cell and floor, made when it is new. -1: out of memory
static int PlaceAt(Search *s, int cx, int cz, float y)
{
    int p = FindPlace(s, cx, cz, y, SAME_FLOOR);
    if (p >= 0) return p;
    if (s->count >= s->slots / 2) {
        int slots = s->slots ? s->slots * 2 : 1 << 14;
        int *hash = malloc(sizeof(int) * (size_t)slots);
        if (!hash) { s->memory = true; return -1; }
        free(s->hash);
        s->hash = hash;
        s->slots = slots;
        for (int i = 0; i < slots; i++) hash[i] = -1;
        for (int i = 0; i < s->count; i++) {
            unsigned int h = Slot(s, s->places[i].cx, s->places[i].cz);
            s->places[i].chain = hash[h];
            hash[h] = i;
        }
    }
    Place *n = MS_PUSH(s->places, s->count, s->cap);
    if (!n) { s->memory = true; return -1; }
    unsigned int h = Slot(s, cx, cz);
    *n = (Place){ .cx = cx, .cz = cz, .y = y, .cost = INFINITY, .from = -1, .chain = s->hash[h],
                  .next = { MOVE_UNKNOWN, MOVE_UNKNOWN, MOVE_UNKNOWN, MOVE_UNKNOWN } };
    s->hash[h] = s->count - 1;
    return s->count - 1;
}

static void SearchFree(Search *s)
{
    if (s->back) { SearchFree(s->back); free(s->back); }
    free(s->columns);
    free(s->columnHash);
    free(s->places);
    free(s->hash);
    free(s->heap);
    free(s->doors);
    *s = (Search){ 0 };
}

// #endregion

// ======================================================================================
// #region Moves
// ======================================================================================

static BoundingBox Join(BoundingBox a, BoundingBox b)
{
    return (BoundingBox){ Vector3Min(a.min, b.min), Vector3Max(a.max, b.max) };
}

// Remembers a movable unit that was in the way
static void Door(Search *s, int movable)
{
    for (int i = 0; i < s->doorCount; i++) if (s->doors[i] == movable) return;
    int *d = MS_PUSH(s->doors, s->doorCount, s->doorCap);
    if (d) *d = movable; else s->memory = true;
}

// A move that failed at this collider (always false)
static bool Blocked(Search *s, int collider)
{
    int m = WalkMovable(collider);
    if (m >= 0) Door(s, m);
    return false;
}

// Whether the player gets from `feet` to the cell beside it; *y: the feet on the floor there
static bool Move(Search *s, Vector3 feet, int dir, float *y)
{
    Vector3 next = { feet.x + (float)MOVE_X[dir] * s->grid, feet.y, feet.z + (float)MOVE_Z[dir] * s->grid };
    int hit = MS_FirstCollision(scene, Join(WalkBody(feet), WalkBody(next)));
    if (hit >= 0) {
        // Not flat. Whatever step up it takes, the body fills this part there: a wall is out at once
        BoundingBox all = WalkBody(next);
        all.min.y = feet.y + (s->jump ? SEARCH_JUMP : STEP_HEIGHT) + 0.01f;
        int wall = MS_FirstCollision(scene, all);
        if (wall >= 0) return Blocked(s, wall);

        // The player's own steps from here to there, at walking speed
        Player p = { .feet = feet, .grounded = true };
        Vector3 wish = { (float)MOVE_X[dir], 0.0f, (float)MOVE_Z[dir] };
        p.vel = Vector3Scale(wish, WALK_SPEED);
        const int steps = (int)(s->grid / (WALK_SPEED * WALK_DT) * 1.5f) + 3;
        bool there = false;
        for (int i = 0; i < steps && !there; i++) {
            PlayerStep(&p, wish, false, false, WALK_DT);
            there = (p.feet.x - next.x) * wish.x + (p.feet.z - next.z) * wish.z >= 0.0f;
        }
        next.y = p.feet.y;
        if (there && WalkOverlap(next) >= 0) next.y += 0.01f;   // (a slope: a little higher than where it stopped)
        there = there && WalkOverlap(next) < 0;
        if (!there && s->jump) {
            // Up a jump: room over the head here, and the body free over there
            next.y = feet.y;
            for (int c; (c = WalkOverlap(next)) >= 0; ) {
                float top = MS_ColliderTop(scene, c, WalkBody(next), NULL);
                if (!(top > next.y) || top - feet.y > SEARCH_JUMP) return Blocked(s, c);
                next.y = top + 0.001f;
            }
            Vector3 up = { feet.x, next.y, feet.z };
            there = MS_FirstCollision(scene, Join(WalkBody(up), WalkBody(next))) < 0 && WalkOverlap(up) < 0;
        }
        if (!there) return Blocked(s, hit);
    }
    float floor;
    if (!WalkFloor(next, next.y - scene->bounds.min.y + 1.0f, &floor, NULL)) return false;
    *y = floor + 0.001f;
    return true;
}

// The place a move leads to (MOVE_NONE), asked from the scene the first time only
static int Next(Search *s, int p, int dir)
{
    int n = s->places[p].next[dir];
    if (n != MOVE_UNKNOWN) return n;
    float y;
    n = MOVE_NONE;
    if (Move(s, PlaceFeet(s, p), dir, &y)) n = PlaceAt(s, s->places[p].cx + MOVE_X[dir], s->places[p].cz + MOVE_Z[dir], y);
    s->places[p].next[dir] = n;
    // (flat ground: the way back asks the same boxes; dir ^ 1 is the opposite one)
    if (n >= 0 && s->places[n].y == s->places[p].y && s->places[n].next[dir ^ 1] == MOVE_UNKNOWN) s->places[n].next[dir ^ 1] = p;
    return n;
}

// Whether the target can be walked to straight from this place (its own cell or one beside it)
static bool AtTarget(const Search *s, Vector3 feet, Vector3 to)
{
    return fabsf(to.x - feet.x) <= s->grid && fabsf(to.z - feet.z) <= s->grid && fabsf(to.y - feet.y) <= STEP_HEIGHT;
}

// #endregion

// ======================================================================================
// #region Backwards from the target
// ======================================================================================

#define BACK_SLOTS 16384

// Makes the places of a column with a floor at `low` or higher (once per column and height)
static void ColumnFloors(Search *b, int cx, int cz, float low)
{
    unsigned int h = ((unsigned int)cx * 73856093u ^ (unsigned int)cz * 19349663u) % BACK_SLOTS;
    int i = b->columnHash[h];
    while (i >= 0 && (b->columns[i].cx != cx || b->columns[i].cz != cz)) i = b->columns[i].chain;
    if (i >= 0 && b->columns[i].low <= low) return;
    if (i >= 0) b->columns[i].low = low;
    else {
        Column *c = MS_PUSH(b->columns, b->columnCount, b->columnCap);
        if (!c) { b->memory = true; return; }
        *c = (Column){ cx, cz, low, b->columnHash[h] };
        b->columnHash[h] = b->columnCount - 1;
    }
    float roof = scene->bounds.max.y + 1.0f;
    for (int k = 0; k < scene->barrierCount; k++) roof = fmaxf(roof, scene->barriers[k].box.max.y + 1.0f);
    Vector3 feet = { b->ox + (float)cx * b->grid, low, b->oz + (float)cz * b->grid };
    while (feet.y < roof && !b->memory) {
        // Up to where the body is free, and there is a floor under it
        for (int c; (c = WalkOverlap(feet)) >= 0; ) {
            float top = MS_ColliderTop(scene, c, WalkBody(feet), NULL);
            feet.y = fmaxf(top, feet.y) + 0.001f;
        }
        float y;
        if (WalkFloor(feet, 0.01f, &y, NULL)) PlaceAt(b, cx, cz, y + 0.001f);
        // On to the next thing over it
        BoundingBox column = WalkBody(feet);
        column.max.y = roof;
        bool over = false;
        for (int c; (c = MS_FirstCollision(scene, column)) >= 0; ) {
            float bottom = MS_ColliderBottom(scene, c, column);
            if (!(bottom < column.max.y)) break;    // (the same one again, touching by a rounding)
            over = true;
            column.max.y = fmaxf(bottom, feet.y + 0.001f);
            if (bottom <= feet.y + 0.001f) break;
        }
        if (!over) return;
        feet.y = column.max.y;
    }
}

// Every place that leads to the target, nearest moves first: a place beside a known one counts when a move goes
// from it to that one. Sets s->back; s->enclosed when that ends before BACK_MOST without meeting a start
static void AskBack(Search *s, Vector3 from, Vector3 to)
{
    s->backAsked = true;
    Search *b = s->back = calloc(1, sizeof(*b));
    if (!b) { s->memory = true; return; }
    *b = (Search){ .grid = s->grid, .ox = s->ox, .oz = s->oz, .jump = s->jump, .columnHash = malloc(sizeof(int) * BACK_SLOTS) };
    int *queue = NULL, count = 0, cap = 0, *side = NULL, sideCount = 0, sideCap = 0;
    if (!b->columnHash) { s->memory = true; return; }
    for (int i = 0; i < BACK_SLOTS; i++) b->columnHash[i] = -1;

    // The places a walk to the target can end from (as Find: AtTarget)
    const float climb = s->jump ? SEARCH_JUMP : STEP_HEIGHT;
    int tx = (int)floorf((to.x - b->ox) / b->grid), tz = (int)floorf((to.z - b->oz) / b->grid);
    for (int x = tx - 1; x <= tx + 2; x++) for (int z = tz - 1; z <= tz + 2; z++) ColumnFloors(b, x, z, to.y - climb);
    for (int p = 0; p < b->count; p++)
        if (AtTarget(b, PlaceFeet(b, p), to)) {
            int *q = MS_PUSH(queue, count, cap);
            if (q) { *q = p; b->places[p].cost = 0.0f; } else b->memory = true;
        }
    bool met = false;
    for (int i = 0; i < count && count < BACK_MOST && !met && !b->memory; i++) {
        int q = queue[i];
        Vector3 f = PlaceFeet(b, q);
        met = AtTarget(b, f, from);
        for (int d = 0; d < 4; d++) {
            Next(b, q, d);          // (for the doors it meets)
            int cx = b->places[q].cx - MOVE_X[d], cz = b->places[q].cz - MOVE_Z[d];
            ColumnFloors(b, cx, cz, f.y - climb - 0.01f);
            // (listed first: a move asked may make a place, which changes the hash chains)
            sideCount = 0;
            for (int p = b->memory ? -1 : b->hash[Slot(b, cx, cz)]; p >= 0; p = b->places[p].chain) {
                if (b->places[p].cx != cx || b->places[p].cz != cz || b->places[p].cost == 0.0f || b->places[p].y < f.y - climb - 0.01f) continue;
                int *k = MS_PUSH(side, sideCount, sideCap);
                if (k) *k = p; else b->memory = true;
            }
            for (int k = 0; k < sideCount; k++) {
                if (Next(b, side[k], d) != q) continue;
                int *n = MS_PUSH(queue, count, cap);
                if (n) { *n = side[k]; b->places[side[k]].cost = 0.0f; } else b->memory = true;
            }
        }
    }
    free(side);
    free(queue);
    s->memory = s->memory || b->memory;
    s->enclosed = !met && count < BACK_MOST && !s->memory;
    for (int i = 0; i < b->doorCount; i++) Door(s, b->doors[i]);
}

// #endregion

// ======================================================================================
// #region The search
// ======================================================================================

// Smaller key first, then the older place: the same search every time
static bool Before(HeapEntry a, HeapEntry b)
{
    return a.key < b.key || (a.key == b.key && a.place < b.place);
}

static void HeapPush(Search *s, float key, int place)
{
    HeapEntry e = { key, place };
    const HeapEntry *room = MS_PUSH(s->heap, s->heapCount, s->heapCap);
    if (!room) { s->memory = true; return; }
    int i = s->heapCount - 1;
    for (; i > 0 && Before(e, s->heap[(i - 1) / 2]); i = (i - 1) / 2) s->heap[i] = s->heap[(i - 1) / 2];
    s->heap[i] = e;
}

static int HeapPop(Search *s)
{
    int place = s->heap[0].place;
    HeapEntry e = s->heap[--s->heapCount];
    int i = 0;
    for (int c; (c = 2 * i + 1) < s->heapCount; i = c) {
        if (c + 1 < s->heapCount && Before(s->heap[c + 1], s->heap[c])) c++;
        if (!Before(s->heap[c], e)) break;
        s->heap[i] = s->heap[c];
    }
    if (s->heapCount > 0) s->heap[i] = e;
    return place;
}

// The least it can still cost from `feet`: along the grid, and up no steeper than a step per cell
static float Remaining(const Search *s, Vector3 feet, Vector3 to)
{
    float flat = fabsf(to.x - feet.x) + fabsf(to.z - feet.z);
    return s->weight * fmaxf(flat, fmaxf(to.y - feet.y, 0.0f) * s->grid / STEP_HEIGHT);
}

static void Reach(Search *s, int p, int from, float cost, Vector3 to)
{
    Place *P = &s->places[p];
    if (cost >= P->cost) return;
    P->cost = cost;
    P->from = from;
    P->done = false;
    HeapPush(s, cost + Remaining(s, PlaceFeet(s, p), to), p);
}

// From the start's cells to the target (moves asked before are kept). The place beside the target, -1: none.
// *full: it gave up at the limit
static int Find(Search *s, const int *starts, const bool *closed, int startCount, Vector3 from, Vector3 to, bool *full)
{
    for (int i = 0; i < s->count; i++) { s->places[i].cost = INFINITY; s->places[i].from = -1; s->places[i].done = false; }
    s->heapCount = 0;
    for (int i = 0; i < startCount; i++) {
        Vector3 f = PlaceFeet(s, starts[i]);
        if (!closed[i]) Reach(s, starts[i], -1, hypotf(f.x - from.x, f.z - from.z), to);
    }
    while (s->heapCount > 0 && !s->memory) {
        int p = HeapPop(s);
        if (s->places[p].done) continue;
        s->places[p].done = true;
        if (AtTarget(s, PlaceFeet(s, p), to) && !s->places[p].noEnd) return p;
        for (int d = 0; d < 4; d++) {
            int before = s->count, n = Next(s, p, d);
            if (n < 0) continue;
            if (s->count > before && s->count % SEARCH_PROGRESS == 0) fprintf(stderr, "walk-to: searching: %d places looked at\n", s->count);
            // A drop costs more than its way: stairs are taken where there are any
            float fall = s->places[p].y - s->places[n].y, rise = -fall;
            Reach(s, n, p, s->places[p].cost + s->grid + (fall > STEP_HEIGHT ? 2.0f + 2.0f * fall : rise > STEP_HEIGHT ? 1.0f : 0.0f), to);
        }
        // Long on the way: can the target be entered at all? If not, a little more, to see where it comes nearest
        if (s->count >= BACK_AFTER && !s->backAsked) {
            AskBack(s, from, to);
            if (s->enclosed) {
                s->limit = s->count + BACK_NEAR;
                s->weight = NEAR_WEIGHT;
                int n = s->heapCount;       // (the places waiting, in the new order)
                HeapEntry *old = s->heap;
                s->heap = NULL;
                s->heapCount = s->heapCap = 0;
                for (int i = 0; i < n; i++)
                    if (!s->places[old[i].place].done)
                        HeapPush(s, s->places[old[i].place].cost + Remaining(s, PlaceFeet(s, old[i].place), to), old[i].place);
                free(old);
            }
        }
        if (s->count >= s->limit) { *full = true; return -1; }
    }
    return -1;
}

// The cells round `feet` a player standing there can begin from
static int Starts(Search *s, Vector3 feet, int out[4])
{
    int n = 0, cx = (int)floorf((feet.x - s->ox) / s->grid), cz = (int)floorf((feet.z - s->oz) / s->grid);
    for (int i = 0; i < 4; i++) {
        Vector3 f = { s->ox + (float)(cx + (i & 1)) * s->grid, feet.y, s->oz + (float)(cz + (i >> 1)) * s->grid }, stand;
        int c;
        if (WalkStand(f, STEP_HEIGHT, &stand, &c) != 0 || fabsf(stand.y - feet.y) > STEP_HEIGHT) continue;
        int p = PlaceAt(s, cx + (i & 1), cz + (i >> 1), stand.y);
        if (p >= 0) out[n++] = p;
    }
    return n;
}

// #endregion

// ======================================================================================
// #region Walking what was found
// ======================================================================================

// Tries the leg to `target` from where the walker stands, on a copy; kept when it arrives without a fall the way
// didn't have
static bool TryLeg(Walker *w, Vector3 target, bool mayFall)
{
    Walker t = *w;
    WalkBlock b;
    if (WalkLeg(&t, target, &b) != 0 || (t.legDrop > 0.0f && !mayFall)) return false;
    *w = t;
    return true;
}

// Walks the way that ends at place `end`, each leg as long as the walk takes it. 0: `found` holds its points;
// 1: stuck between two cells, that move is closed (a start: closed[]); 2: stuck before the target, `end` is
// no end any more; 3: out of memory
static unsigned char WalkWay(Search *s, int end, const int *starts, bool *closed, int startCount, Vector3 from, Vector3 to,
                             WalkFound *found)
{
    int n = 0;
    for (int p = end; p >= 0; p = s->places[p].from) n++;
    int *way = malloc(sizeof(int) * (size_t)n);
    if (!way) return 3;
    for (int p = end, i = n; p >= 0; p = s->places[p].from) way[--i] = p;

    found->count = 0;
    Walker w = { .p = { .feet = from, .grounded = true }, .jump = s->jump };
    unsigned char status = 0;
    // `at`: the way's place the walker stands at (-1: the start); index n is the target
    for (int at = -1; at < n && status == 0; ) {
        // The furthest place a single leg gets to: twice as far while it works, then halves
        int good = at;
        Walker best = w;
        bool longer = true;
        for (int step = 1; step > 0 && good < n; ) {
            int next = good + step < n ? good + step : n;
            bool fall = false;
            for (int k = at < 0 ? 0 : at; k + 1 < n && k < next; k++)
                fall = fall || s->places[way[k]].y - s->places[way[k + 1]].y > STEP_HEIGHT;
            Walker t = w;
            if (TryLeg(&t, next == n ? to : PlaceFeet(s, way[next]), fall)) { good = next; best = t; }
            else longer = false;
            step = longer ? step * 2 : step / 2;
        }
        if (good == at) {
            // Not even the next cell: this move isn't one
            if (at + 1 == n) { s->places[end].noEnd = true; status = 2; }
            else if (at < 0) {
                for (int k = 0; k < startCount; k++) if (starts[k] == way[0]) closed[k] = true;
                status = 1;
            } else {
                for (int d = 0; d < 4; d++) if (s->places[way[at]].next[d] == way[at + 1]) s->places[way[at]].next[d] = MOVE_NONE;
                status = 1;
            }
            break;
        }
        w = best;
        at = good;
        Vector3 *pt = MS_PUSH(found->points, found->count, found->cap);
        if (!pt) { status = 3; break; }
        *pt = at == n ? to : PlaceFeet(s, way[at]);
    }
    free(way);
    return status;
}

// #endregion

// ======================================================================================
// #region The search as a whole
// ======================================================================================

// Searches and walks until a way holds. 0: found, walked in *r; 1: none; 2: failed (MS_LastError()).
// *why: what ended a search without a way (a literal)
static unsigned char SearchAndWalk(Search *s, Vector3 from, Vector3 to, WalkFound *found, WalkResult *r, const char **why)
{
    int starts[4];
    bool closed[4] = { false };
    int n = Starts(s, from, starts);
    if (n == 0 && !s->memory) {
        // (a narrow place between the grid's cells: a grid through the start itself)
        s->ox = from.x;
        s->oz = from.z;
        n = Starts(s, from, starts);
    }
    *why = "every place the player gets to was looked at";
    for (int tries = 0; ; tries++) {
        if (tries == SEARCH_TRIES) { *why = "the walk got stuck on every way tried"; return 1; }
        bool full = false;
        int end = Find(s, starts, closed, n, from, to, &full);
        if (s->memory) break;
        if ((full || end < 0) && s->enclosed) { *why = "nothing leads into the place round the target"; return 1; }
        if (full) { *why = "the search stopped at its limit"; return 1; }
        if (end < 0) return 1;
        unsigned char w = WalkWay(s, end, starts, closed, n, from, to, found);
        if (w == 3) break;
        if (w != 0) continue;
        unsigned char walked = WalkPoints(from, found->points, found->count, s->jump, r);
        if (walked != 1) return walked;
        s->places[end].noEnd = true;    // (the legs hold one by one, so the whole does; a way out if not)
    }
    MS_SetError("out of memory (the search for a way)");
    return 2;
}

// The reached place of this column nearest to height y, -1: none
static int ReachedNear(const Search *s, int cx, int cz, float y)
{
    int best = -1;
    if (!s->slots) return -1;
    for (int p = s->hash[Slot(s, cx, cz)]; p >= 0; p = s->places[p].chain)
        if (s->places[p].cx == cx && s->places[p].cz == cz && s->places[p].cost < INFINITY &&
            (best < 0 || fabsf(s->places[p].y - y) < fabsf(s->places[best].y - y))) best = p;
    return best;
}

// Where the reached places come nearest to the target: to the places that lead to it, else to itself. *at: the
// reached place, *toward: the other side. False: nothing was reached
static bool Nearest(const Search *s, Vector3 to, Vector3 *at, Vector3 *toward)
{
    const Search *b = s->back;
    float best = 4.0f;
    for (int ring = 0; b && (float)ring * s->grid < best; ring++)
        for (int i = 0; i < b->count; i++) {
            if (b->places[i].cost != 0.0f) continue;
            for (int x = -ring; x <= ring; x++)
                for (int z = -ring; z <= ring; z += abs(x) == ring || ring == 0 ? 1 : 2 * ring) {
                    int p = ReachedNear(s, b->places[i].cx + x, b->places[i].cz + z, b->places[i].y);
                    if (p < 0) continue;
                    float d = Vector3Distance(PlaceFeet(s, p), PlaceFeet(b, i));
                    if (d < best) { best = d; *at = PlaceFeet(s, p); *toward = PlaceFeet(b, i); }
                }
        }
    if (best < 4.0f) return true;

    best = INFINITY;
    for (int p = 0; p < s->count; p++) {
        float d = s->places[p].cost < INFINITY ? Vector3Distance(PlaceFeet(s, p), to) : INFINITY;
        if (d < best) { best = d; *at = PlaceFeet(s, p); *toward = to; }
    }
    return best < INFINITY;
}

// The movable units that stopped the search, out of the way: is there a way then? True: *r holds the walk along
// it with everything in place again, so it is stuck at the unit in the way
static bool DoorInTheWay(const Search *s, Vector3 from, Vector3 to, WalkFound *found, WalkResult *r)
{
    int n = s->doorCount < DOORS_MOST ? s->doorCount : DOORS_MOST;
    MS_Movable rest[DOORS_MOST];
    for (int i = 0; i < n; i++) {
        rest[i] = scene->movables[s->doors[i]];
        MS_SetMovablePose(scene, s->doors[i], rest[i].rotation, Vector3Add(rest[i].translation, (Vector3){ 0, 10000.0f, 0 }));
    }
    Search open = { .grid = s->grid, .ox = s->ox, .oz = s->oz, .jump = s->jump, .limit = SEARCH_PLACES, .weight = SEARCH_WEIGHT };
    const char *why;
    bool way = SearchAndWalk(&open, from, to, found, r, &why) == 0;
    SearchFree(&open);
    for (int i = 0; i < n; i++) MS_SetMovablePose(scene, s->doors[i], rest[i].rotation, rest[i].translation);
    return way && WalkPoints(from, found->points, found->count, s->jump, r) == 1 && WalkMovable(r->block.collider) >= 0;
}

unsigned char WalkSearch(Vector3 from, Vector3 to, float grid, bool jump, WalkFound *found, WalkResult *r)
{
    // (the middles of the grid's cells: an opening on whole cells has a middle there)
    Search s = { .grid = grid, .ox = grid * 0.5f, .oz = grid * 0.5f, .jump = jump, .limit = SEARCH_PLACES, .weight = SEARCH_WEIGHT };
    const char *why;
    unsigned char status = SearchAndWalk(&s, from, to, found, r, &why);
    if (status == 1) {
        printf("walk-to: no way found: %s (%d places on a %g m grid; no proof that there is none)\n", why, s.count, grid);
        Vector3 at = from, toward = to;
        if (!s.backAsked) AskBack(&s, from, to);
        if (s.doorCount > 0 && DoorInTheWay(&s, from, to, found, r)) {
            char *kind = WalkBlockText(&r->block), *object = WalkObjectText(r->block.collider);
            printf("walk-to: a movable object is in the way at %.3f %.3f %.3f: %s: %s; with it moved away there is a way\n",
                   r->at.x, r->at.y, r->at.z, kind ? kind : "?", object ? object : "?");
            free(kind);
            free(object);
        } else if (Nearest(&s, to, &at, &toward)) {
            WalkResultFree(r);
            Walker w = { .p = { .feet = at, .grounded = true }, .jump = jump };
            WalkBlock b;
            unsigned char stuck = WalkLeg(&w, toward, &b);
            char *kind = WalkBlockText(&b), *object = WalkObjectText(b.collider);
            printf("walk-to: nearest place reached: %.3f %.3f %.3f, %.2f m from the target\n", at.x, at.y, at.z, Vector3Distance(at, to));
            if (stuck) printf("walk-to: from there toward %.3f %.3f %.3f: %s%s%s\n", toward.x, toward.y, toward.z, kind ? kind : "?",
                              b.collider >= 0 ? ": " : "", b.collider >= 0 && object ? object : "");
            free(kind);
            free(object);
            r->at = stuck ? w.p.feet : at;
            r->toward = toward;
            r->block = b;
            r->left = Vector3Distance(r->at, to);
        } else {
            WalkResultFree(r);
            r->at = from;
            r->toward = to;
            printf("walk-to: the player doesn't get away from %.3f %.3f %.3f\n", from.x, from.y, from.z);
        }
    }
    SearchFree(&s);
    return status;
}

// #endregion
