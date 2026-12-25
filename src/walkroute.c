// --walk-to, the walk: PlayerStep driven toward one point after the other with a player's own input (a
// direction, or none to stop), and what is in the way where it gets no further. Everything here asks the
// same collision functions as the player, so there is no second set of rules for what can be walked.
// The search for a way is walksearch.c, the pictures walkshots.c.
// Reference: docs/code/walkroute.md

#include "walkroute.h"
#include "walksearch.h"

#define WALK_REACHED    0.02f   // this near a point counts as there
#define WALK_REACHED_ON 0.04f   // ... when the last taps don't bring it nearer
#define WALK_STILL      0.01f   // less way than this in WALK_STILL_STEPS steps: stuck
#define WALK_STILL_STEPS 30
#define WALK_FLOOR_NEAR 1.0f    // a given point may be this far above its floor
#define WALK_STEP_MOST  1.0f    // an obstacle up to this height is called a step, a higher one a wall
#define WALK_WALL_SEEN  3.0f    // how high a wall is measured
#define WALK_PROBE      0.06f   // how far ahead of the stuck player the obstacle is looked for (a step is 0.053)

// ======================================================================================
// #region Places
// ======================================================================================

BoundingBox WalkBody(Vector3 feet)
{
    return (BoundingBox){
        { feet.x - PLAYER_RADIUS, feet.y, feet.z - PLAYER_RADIUS },
        { feet.x + PLAYER_RADIUS, feet.y + PLAYER_HEIGHT, feet.z + PLAYER_RADIUS },
    };
}

int WalkOverlap(Vector3 feet)
{
    return MS_FirstCollision(scene, WalkBody(feet));
}

// The highest y at which something fills the footprint within [lo, hi]: the box below the last found top is
// left out and the rest asked again, until nothing is left. False: nothing there
static bool HighestTop(Vector3 feet, float lo, float hi, float *y, int *collider)
{
    BoundingBox probe = WalkBody(feet);
    probe.min.y = lo;
    probe.max.y = hi;
    bool found = false;
    for (;;) {
        int c = MS_FirstCollision(scene, probe);
        if (c < 0) return found;
        float top = MS_ColliderTop(scene, c, probe, NULL);
        // (a hair at a turned box's edge may overlap without a top above the probe's bottom)
        if (!(top > probe.min.y)) top = nextafterf(probe.min.y, INFINITY) + 1e-4f;
        found = true;
        *y = fminf(top, hi);
        if (collider) *collider = c;
        if (top >= hi) return true;
        probe.min.y = top;
    }
}

bool WalkFloor(Vector3 feet, float depth, float *y, int *collider)
{
    // (nearest first: a small box asks far fewer objects than the whole column)
    float hi = feet.y;
    for (float span = 0.5f; ; span *= 2.0f) {
        float lo = fmaxf(hi - span, feet.y - depth);
        if (HighestTop(feet, lo, hi, y, collider)) return true;
        if (lo <= feet.y - depth) return false;
        hi = lo;
    }
}

// Nothing collides below this y (scene->bounds leaves the barriers out)
static float LowestCollider(void)
{
    float y = scene->bounds.min.y;
    for (int b = 0; b < scene->barrierCount; b++) y = fminf(y, scene->barriers[b].box.min.y);
    return y;
}

unsigned char WalkStand(Vector3 point, float maxDrop, Vector3 *feet, int *collider)
{
    *feet = point;
    *collider = -1;
    // Feet a little under a floor (a rounded number, a point on a step's edge) stand on it
    for (int c; (c = WalkOverlap(*feet)) >= 0; ) {
        float top = MS_ColliderTop(scene, c, WalkBody(*feet), NULL);
        *collider = c;
        if (!(top > feet->y) || top > point.y + STEP_HEIGHT) { *feet = point; return 1; }
        feet->y = top + 0.001f;
    }
    float y;
    if (scene->colliderCount == 0 || !WalkFloor(*feet, fmaxf(feet->y - LowestCollider(), 0.0f) + 1.0f, &y, collider)) return 2;
    float drop = feet->y - y;
    feet->y = y + 0.001f;       // (a hair above, as after a step up: the first step lands on it)
    return drop > maxDrop ? 3 : 0;
}

// #endregion

// ======================================================================================
// #region What is in the way
// ======================================================================================

// The width of the opening ahead at body height, measured across the walk from the player's middle.
// 0: something stands in the middle too
static float OpeningWidth(Vector3 feet, int axis, float sign)
{
    BoundingBox b = { { 0, feet.y + STEP_HEIGHT + 0.05f, 0 }, { 0, feet.y + PLAYER_HEIGHT - 0.05f, 0 } };
    float ahead = (axis == 0 ? feet.x : feet.z) + sign * PLAYER_RADIUS, mid = axis == 0 ? feet.z : feet.x;
    float *along0 = axis == 0 ? &b.min.x : &b.min.z, *along1 = axis == 0 ? &b.max.x : &b.max.z;
    float *side0 = axis == 0 ? &b.min.z : &b.min.x, *side1 = axis == 0 ? &b.max.z : &b.max.x;
    *along0 = fminf(ahead, ahead + sign * 0.1f);
    *along1 = fmaxf(ahead, ahead + sign * 0.1f);
    *side0 = mid - 0.01f;
    *side1 = mid + 0.01f;
    if (MS_Collides(scene, b)) return 0.0f;
    float width = 0.0f;
    for (int s = 0; s < 2; s++) {
        float free = 0.01f, hit = 2.0f * PLAYER_RADIUS;
        for (int i = 0; i < 16; i++) {
            float d = (free + hit) * 0.5f;
            *side0 = s == 0 ? mid - d : mid - 0.01f;
            *side1 = s == 0 ? mid + 0.01f : mid + d;
            if (MS_Collides(scene, b)) hit = d; else free = d;
        }
        width += free;
    }
    return width;
}

// What stops the player at `feet` from walking on toward `target`
static WalkBlock Obstacle(Vector3 feet, Vector3 target)
{
    WalkBlock b = { WALK_BLOCK_WALL, 0.0f, -1 };
    float d[2] = { target.x - feet.x, target.z - feet.z };
    // The walk moves along x, then z: the longer of the two ways that is blocked
    int first = fabsf(d[0]) >= fabsf(d[1]) ? 0 : 1, hit = -1, axis = 0;
    Vector3 next = feet;
    for (int k = 0; k < 2 && hit < 0; k++) {
        axis = k == 0 ? first : 1 - first;
        if (fabsf(d[axis]) < 1e-3f) continue;
        next = feet;
        if (axis == 0) next.x += copysignf(WALK_PROBE, d[0]); else next.z += copysignf(WALK_PROBE, d[1]);
        hit = WalkOverlap(next);
    }
    if (hit < 0) return b;
    b.collider = hit;

    // The solid part that begins at the feet: how high it goes
    float y = feet.y;
    int foot = -1;              // what stands at the feet: a wall's name (a step's: what makes its top)
    bool steep = false;
    while (y < feet.y + WALK_WALL_SEEN) {
        BoundingBox low = WalkBody(next);
        low.min.y = y;
        low.max.y = y + 0.05f;
        int c = MS_FirstCollision(scene, low);
        if (c < 0) break;
        bool walkable;
        float top = MS_ColliderTop(scene, c, low, &walkable);
        if (!(top > y + 1e-4f)) break;
        steep = steep || !walkable;
        b.collider = c;
        if (foot < 0) foot = c;
        y = top;
    }
    float height = y - feet.y;
    if (height > WALK_STEP_MOST) {
        float width = OpeningWidth(feet, axis == 0 ? 0 : 2, copysignf(1.0f, d[axis]));
        if (width > 0.0f && width < 2.0f * PLAYER_RADIUS) return (WalkBlock){ WALK_BLOCK_GAP, width, foot };
        b.collider = foot;
        b.size = height < WALK_WALL_SEEN ? height : 0.0f;
        return b;
    }
    if (height > STEP_HEIGHT) return (WalkBlock){ steep ? WALK_BLOCK_STEEP : WALK_BLOCK_STEP, height, b.collider };

    // Low enough (or nothing at the feet): the lowest thing over it
    BoundingBox body = WalkBody((Vector3){ next.x, y + 0.001f, next.z });
    int over = -1;
    for (int c; (c = MS_FirstCollision(scene, body)) >= 0; ) {
        float bottom = MS_ColliderBottom(scene, c, body);
        over = c;
        if (!(bottom < body.max.y)) break;      // (the same one again, touching by a rounding)
        body.max.y = fmaxf(bottom, body.min.y);
        if (bottom <= body.min.y) break;
    }
    if (over >= 0) return (WalkBlock){ WALK_BLOCK_HEADROOM, fmaxf(body.max.y - y, 0.0f), over };
    return (WalkBlock){ steep ? WALK_BLOCK_STEEP : WALK_BLOCK_STEP, height, b.collider };
}

int WalkMovable(int c)
{
    if (c < 0 || scene->movableCount == 0) return -1;
    MS_ObjRef o = { MS_OBJ_NONE, 0 };
    if (c < scene->boxCount) o = (MS_ObjRef){ MS_OBJ_BOX, c };
    else if (c >= scene->barrierColliderFirst) o = (MS_ObjRef){ MS_OBJ_BARRIER, c - scene->barrierColliderFirst };
    else if (c >= scene->shapeColliderFirst) o = (MS_ObjRef){ MS_OBJ_SHAPE, c - scene->shapeColliderFirst };
    else for (int m = 0; m < scene->modelCount && o.kind == MS_OBJ_NONE; m++)
        if (c >= scene->models[m].colliderFirst && c < scene->models[m].colliderFirst + scene->models[m].colliderCount)
            o = (MS_ObjRef){ MS_OBJ_MODEL, m };
    int e = MS_ObjectEntity(scene, o);
    return e >= 0 ? scene->entityMovables[e] : -1;
}

char *WalkObjectText(int c)
{
    if (c < 0) return MonoStrf("nothing that collides");
    const MS_Ref *r = NULL;
    const char *kind = "box";
    if (c < scene->boxCount) r = &scene->boxRefs[c];
    else if (c >= scene->barrierColliderFirst) { r = &scene->barriers[c - scene->barrierColliderFirst].ref; kind = "barrier"; }
    else if (c >= scene->shapeColliderFirst) { r = &scene->shapes[c - scene->shapeColliderFirst].ref; kind = "shape"; }
    else {
        kind = "model";
        for (int m = 0; m < scene->modelCount && !r; m++)
            if (c >= scene->models[m].colliderFirst && c < scene->models[m].colliderFirst + scene->models[m].colliderCount)
                r = &scene->models[m].ref;
    }
    if (!r) return MonoStrf("collider %d", c);
    const MS_MapFile *f = MS_MapFileAt(scene, r->file);
    const char *group = r->group >= 0 && r->group < scene->groupCount ? scene->groups[r->group] : NULL;
    return MonoStrf("%s:%d (%s, copy %d%s%s%s%s)", f ? f->path : "map", r->line, kind, r->copy,
                    group ? ", group \"" : "", group ? group : "", group ? "\"" : "", WalkMovable(c) >= 0 ? ", movable" : "");
}

char *WalkBlockText(const WalkBlock *b)
{
    switch (b->kind) {
    case WALK_BLOCK_WALL:
        return b->size > 0.0f ? MonoStrf("wall (%.2f m high)", b->size) : MonoStrf("wall (over %g m high)", WALK_WALL_SEEN);
    case WALK_BLOCK_STEP:
        // (under the limit: several objects in one step, which the player's step up doesn't take)
        return b->size > STEP_HEIGHT ? MonoStrf("step too high (%.2f m, the player takes %.2f m)", b->size, STEP_HEIGHT)
                                     : MonoStrf("step of %.2f m that the player's step up doesn't take (several objects in one step)", b->size);
    case WALK_BLOCK_STEEP: return MonoStrf("too steep (over %g degrees)", MS_WALKABLE_SLOPE_DEG);
    case WALK_BLOCK_HEADROOM: return MonoStrf("headroom too low (%.2f m, the player needs more than %.2f m)", b->size, PLAYER_HEIGHT);
    case WALK_BLOCK_GAP: return MonoStrf("opening too narrow (%.2f m, the player is %.2f m wide)", b->size, 2.0f * PLAYER_RADIUS);
    case WALK_BLOCK_DROP:
        return b->size > 0.0f ? MonoStrf("a drop (%.2f m)", b->size) : MonoStrf("a drop with no floor below");
    case WALK_BLOCK_LEVEL:
        return MonoStrf("the point is on another floor, %.2f m %s here", fabsf(b->size), b->size > 0.0f ? "above" : "below");
    case WALK_BLOCK_NONE:
    case WALK_BLOCK_COUNT: break;
    }
    return MonoStrf("nothing");
}

// #endregion

// ======================================================================================
// #region The walk
// ======================================================================================

// Whether a fall from `ledge` to `feet` only skipped steps: the floors between are a step or less apart (walking
// down stairs the player comes off the ground and lands some steps further down)
static bool OverSteps(Vector3 ledge, Vector3 feet)
{
    float way = hypotf(feet.x - ledge.x, feet.z - ledge.z), last = ledge.y;
    int n = (int)ceilf(way / 0.05f);
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, y;
        Vector3 p = { ledge.x + (feet.x - ledge.x) * t, last + 0.001f, ledge.z + (feet.z - ledge.z) * t };
        if (!WalkFloor(p, STEP_HEIGHT + 0.01f, &y, NULL)) return false;
        last = y;
    }
    return last - feet.y <= STEP_HEIGHT;
}

// One step of the walk: counted, traced, falls noted
static void Step(Walker *w, Vector3 wish, bool jump)
{
    Vector3 before = w->p.feet;
    bool ground = w->p.grounded;
    PlayerStep(&w->p, wish, false, jump, WALK_DT);
    w->length += hypotf(w->p.feet.x - before.x, w->p.feet.z - before.z);
    w->seconds += WALK_DT;
    if (ground && !w->p.grounded) w->ledge = before;
    if (!ground && w->p.grounded && w->ledge.y - w->p.feet.y > STEP_HEIGHT && !OverSteps(w->ledge, w->p.feet)) {
        w->legDrop = w->ledge.y - w->p.feet.y;
        if (w->r) {
            w->r->drops++;
            if (w->legDrop > w->r->dropMost) { w->r->dropMost = w->legDrop; w->r->dropAt = w->ledge; }
        }
    }
    if (w->r) {
        Vector3 *t = MS_PUSH(w->r->trace, w->r->traceCount, w->r->traceCap);
        if (t) *t = w->p.feet;
    }
}

unsigned char WalkLeg(Walker *w, Vector3 target, WalkBlock *block)
{
    // Letting go of the key at speed v, the player still glides v * GLIDE (PlayerStep: the speed falls by
    // the factor KEEP a step on the ground). One step's tap of the key from a stand moves WALK_SPEED * WALK_DT
    // in all, and a lighter one (a stick) that part of it
    const float keep = expf(-10.0f * WALK_DT), glide = WALK_DT * keep / (1.0f - keep), tap = WALK_SPEED * WALK_DT;
    const float bottom = LowestCollider() - 20.0f;
    Vector3 mark = w->p.feet;
    int still = 0, taps = 0, jumps = 0;
    const long most = 1200 + (long)(hypotf(target.x - mark.x, target.z - mark.z) / tap * 4.0f);
    w->legDrop = 0.0f;
    w->ledge = w->p.feet;
    *block = (WalkBlock){ WALK_BLOCK_NONE, 0.0f, -1 };

    bool there = false, lost = false;
    for (long i = 0; i < most && !there && !lost; i++) {
        float dx = target.x - w->p.feet.x, dz = target.z - w->p.feet.z, dist = hypotf(dx, dz);
        float speed = hypotf(w->p.vel.x, w->p.vel.z);
        Vector3 wish = { 0 };
        bool jump = false, stands = w->p.grounded && speed < 1e-2f;
        if (stands && (dist <= WALK_REACHED || (dist <= WALK_REACHED_ON && taps > 3))) { there = true; break; }
        if (dist > tap) {
            if (dist > speed * glide) wish = (Vector3){ dx / dist, 0.0f, dz / dist };
        } else if (stands) {
            wish = (Vector3){ dx / tap, 0.0f, dz / tap };
            taps++;
        }
        bool pressed = wish.x != 0.0f || wish.z != 0.0f;

        // Jumps, when allowed: over what stops the walk, and off an edge to a point that isn't lower
        if (w->jump && w->p.grounded && pressed && dist > tap) {
            Vector3 ahead = { w->p.feet.x + wish.x * 2.0f * tap, w->p.feet.y, w->p.feet.z + wish.z * 2.0f * tap };
            float y;
            if (still >= 6 && jumps < 3) { jump = true; jumps++; }
            else if (target.y > w->p.feet.y - STEP_HEIGHT && WalkOverlap(ahead) < 0 && !WalkFloor(ahead, STEP_HEIGHT + 0.01f, &y, NULL))
                jump = true;
        }
        Step(w, wish, jump);
        lost = w->p.feet.y < bottom;

        // Stuck: hardly any way for a while (not while falling, and not while waiting to come to a stand)
        if (Vector3Distance(w->p.feet, mark) > WALK_STILL) {
            mark = w->p.feet;
            still = 0;
            if (hypotf(target.x - mark.x, target.z - mark.z) < dist - WALK_STILL) jumps = 0;
        } else if (++still >= WALK_STILL_STEPS) break;
    }

    float up = target.y - w->p.feet.y;
    if (there && fabsf(up) <= STEP_HEIGHT) return 0;
    if (lost) {
        *block = (WalkBlock){ WALK_BLOCK_DROP, 0.0f, -1 };
        w->p.feet = w->ledge;
    } else if (w->legDrop > 0.0f && up > STEP_HEIGHT) {
        // It fell on the way and the point is up there: the edge is the place to look at
        *block = (WalkBlock){ WALK_BLOCK_DROP, w->legDrop, -1 };
        w->p.feet = w->ledge;
    } else if (there) {
        *block = (WalkBlock){ WALK_BLOCK_LEVEL, up, -1 };
    } else *block = Obstacle(w->p.feet, target);
    return 1;
}

unsigned char WalkPoints(Vector3 from, const Vector3 *points, int count, bool jump, WalkResult *r)
{
    WalkResultFree(r);
    Walker w = { .p = { .feet = from, .grounded = true }, .jump = jump, .r = r };
    r->arrived = true;
    for (int i = 0; i < count && r->arrived; i++) {
        r->point = i + 1;
        r->arrived = WalkLeg(&w, points[i], &r->block) == 0;
    }
    r->at = w.p.feet;
    r->toward = count > 0 ? points[r->point - 1] : from;
    r->left = count > 0 ? Vector3Distance(w.p.feet, points[r->point - 1]) : 0.0f;
    r->length = w.length;
    r->seconds = w.seconds;
    if (r->traceCount == 0 && w.seconds > 0.0f) { MS_SetError("out of memory (the walk)"); return 2; }
    return r->arrived ? 0 : 1;
}

void WalkResultFree(WalkResult *r)
{
    free(r->trace);
    *r = (WalkResult){ 0 };
}

// #endregion

// ======================================================================================
// #region --walk-to
// ======================================================================================

// The free standing place nearest to `point` on its floor, within half a metre. False: none
static bool FreePlaceNear(Vector3 point, Vector3 *feet)
{
    float best = INFINITY;
    for (int i = -10; i <= 10; i++)
        for (int k = -10; k <= 10; k++) {
            Vector3 p = { point.x + 0.05f * (float)i, point.y, point.z + 0.05f * (float)k }, f;
            int c;
            float d = hypotf(p.x - point.x, p.z - point.z);
            if (d >= best || WalkStand(p, WALK_FLOOR_NEAR, &f, &c) != 0) continue;
            best = d;
            *feet = f;
        }
    return best < INFINITY;
}

// A given point's standing place; `name` for the message. False: there is none (the last error says why)
static bool GivenPoint(const char *name, Vector3 point, float maxDrop, Vector3 *feet)
{
    int c;
    unsigned char s = WalkStand(point, maxDrop, feet, &c);
    if (s == 0) return true;
    char *object = WalkObjectText(c);
    const char *what = object ? object : "?";
    if (s == 1) {
        MS_SetError("%s (%.3f %.3f %.3f) is inside something: %s", name, point.x, point.y, point.z, what);
        Vector3 near = point;
        if (FreePlaceNear(point, &near)) MS_AppendError("; the nearest free place is %.3f %.3f %.3f", near.x, near.y, near.z);
    } else if (s == 2) MS_SetError("%s (%.3f %.3f %.3f) is above no floor", name, point.x, point.y, point.z);
    else MS_SetError("%s (%.3f %.3f %.3f) is %.2f m above its floor (feet, not eyes): the floor is at y %.3f, %s", name,
                     point.x, point.y, point.z, point.y - feet->y, feet->y, what);
    free(object);
    return false;
}

// The result in words
static void Print(const WalkResult *r, int count)
{
    if (r->drops > 0)
        printf("walk-to: %d drop%s of more than a step, the highest %.2f m at %.3f %.3f %.3f (no way back there)\n", r->drops,
               r->drops == 1 ? "" : "s", r->dropMost, r->dropAt.x, r->dropAt.y, r->dropAt.z);
    if (r->arrived) {
        printf("walk-to: arrived: %.2f m in %.1f s, %d point%s\n", r->length, r->seconds, count, count == 1 ? "" : "s");
        return;
    }
    char *kind = WalkBlockText(&r->block), *object = WalkObjectText(r->block.collider);
    printf("walk-to: stuck at %.3f %.3f %.3f, %.2f m before point %d of %d (after %.2f m): %s%s%s\n", r->at.x, r->at.y, r->at.z,
           r->left, r->point, count, r->length, kind ? kind : "?", r->block.collider >= 0 ? ": " : "",
           r->block.collider >= 0 && object ? object : "");
    free(kind);
    free(object);
}

unsigned char WalkRun(const WalkArgs *a, WalkResult *r)
{
    WalkResultFree(r);
    int count = a->viaCount + 1;
    Vector3 from, *points = malloc(sizeof(*points) * (size_t)count);
    if (!points) { MS_SetError("out of memory (the walk's points)"); return 2; }

    // Every point first: a wrong one is named before anything is walked
    bool ok = a->fromSet ? GivenPoint("--walk-from", a->from, WALK_FLOOR_NEAR, &from)
                         : GivenPoint("the map's spawn", scene->spawnFeet, INFINITY, &from);
    for (int i = 0; i < a->viaCount && ok; i++) {
        char *name = MonoStrf("--walk-via %d", i + 1);
        ok = GivenPoint(name ? name : "--walk-via", a->via[i], WALK_FLOOR_NEAR, &points[i]);
        free(name);
    }
    ok = ok && GivenPoint("--walk-to", a->to, WALK_FLOOR_NEAR, &points[count - 1]);

    unsigned char status = 2;
    if (ok && (a->straight || a->viaCount > 0)) {
        status = WalkPoints(from, points, count, a->jump, r);
        if (status != 2) Print(r, count);
    } else if (ok) {
        WalkFound found = { 0 };
        status = WalkSearch(from, points[0], a->grid, a->jump, &found, r);
        if (status == 0) {
            printf("walk-to: way found, the same again: --walk-from %.3f %.3f %.3f", from.x, from.y, from.z);
            for (int i = 0; i + 1 < found.count; i++)
                printf(" --walk-via %.3f %.3f %.3f", found.points[i].x, found.points[i].y, found.points[i].z);
            printf(" --walk-to %.3f %.3f %.3f%s%s\n", points[0].x, points[0].y, points[0].z, found.count == 1 ? " --walk-straight" : "",
                   a->jump ? " --walk-jump" : "");
            Print(r, found.count);
        }
        free(found.points);
    }
    fflush(stdout);
    free(points);
    return status;
}

// #endregion
