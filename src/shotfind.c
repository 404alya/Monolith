// Finds a camera with a clear view of a place or an object.
// Reference: docs/code/shotfind.md

#include "shotfind.h"
#include "designer.h"
#include "spectator.h"
#include "workers.h"
#include "mapedit.h"
#include <math.h>

#define EYE_ROOM        0.15f   // m free around the eye on every side
#define EYE_NEAREST     0.8f    // m from the eye to the middle of the target, at least
#define FRAME_USED      0.92f   // of the picture's half width and height the target may fill
#define PLACE_RADIUS    1.6f    // a point is looked at as if this were its size, m
#define WHOLE_RADIUS    12.0f   // a larger object is looked at in one spot, not as a whole
#define SHARE_LEAST     0.3f    // of the target's open surface facing the eye that must be in view
#define COPIES_TRIED    24      // of a repeat line, until one has a clear view
#define OBJECTS_SAMPLED 40      // of a copy with more pieces (stairs)
#define EXPOSED_ROOM    0.12f   // m free in front of a surface point, or it can't be seen

// A point that should be seen
typedef struct {
    Vector3 p, n;               // n: out of the surface (zero: a point in the air, seen from anywhere)
} Sample;

typedef struct {
    Sample *samples;
    int count, cap;
    Vector3 aim;                // where the camera looks
    float radius;
} Target;

// The places tried around a target: every distance x elevation x azimuth
static const float DISTANCES[] = { 1.0f, 1.35f, 0.75f, 1.8f, 0.55f, 2.6f, 0.4f };
static const float DISTANCE_WORTH[] = { 1.0f, 0.97f, 0.92f, 0.85f, 0.75f, 0.65f, 0.55f };
static const float ELEVATIONS[] = { 20.0f, 35.0f, 8.0f, 55.0f, 78.0f, -12.0f, -40.0f };
static const float ELEVATION_WORTH[] = { 1.0f, 0.98f, 0.93f, 0.85f, 0.7f, 0.55f, 0.35f };
#define AZIMUTHS 16
#define COUNT_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))

typedef struct {
    ShotPlace place;
    float score;                // 0: no clear view from here
    int blocked;                // sample points something else hides
} Candidate;

typedef struct {
    const Target *target;
    float aspect;
    Candidate *candidates;
} Search;

Camera3D ShotPlaceCamera(const ShotPlace *place, Camera3D like)
{
    // (the same steps as a list line's numbers go through: shotlist.c)
    like.position = (Vector3){ (float)place->eye[0], (float)place->eye[1], (float)place->eye[2] };
    like.target = Vector3Add(like.position, LookDir((float)(place->yaw * DEG2RAD), (float)(place->pitch * DEG2RAD)));
    like.projection = CAMERA_PERSPECTIVE;
    return like;
}

char *ShotObjectLabel(MS_ObjRef obj)
{
    static const char *const KIND[] = { "nothing", "box", "model", "light", "barrier", "shape", "fog bank", "probe" };
    const MS_Ref *r = MS_ObjectRef(scene, obj);
    if (!r) return MonoStrf("nothing");
    const MS_MapFile *f = MS_MapFileAt(scene, r->file);
    return MonoStrf("%s:%d (%s, group \"%s\", material \"%s\")", f ? f->path : "?", r->line, KIND[obj.kind],
                    r->group >= 0 ? scene->groups[r->group] : "", DesignerMaterialLabel(obj));
}

static ShotPlace PlaceAt(Vector3 eye, Vector3 aim)
{
    ShotPlace s;
    const float e[3] = { eye.x, eye.y, eye.z };
    for (int k = 0; k < 3; k++) s.eye[k] = round((double)e[k] * 100.0) / 100.0 + 0.0;     // (+ 0.0: no "-0")
    Vector3 from = { (float)s.eye[0], (float)s.eye[1], (float)s.eye[2] };
    float yaw, pitch;
    LookAngles(from, aim, &yaw, &pitch);
    s.yaw = round((double)yaw * RAD2DEG * 10.0) / 10.0 + 0.0;
    s.pitch = round((double)pitch * RAD2DEG * 10.0) / 10.0 + 0.0;
    return s;
}

// What hides p from the eye (kind MS_OBJ_NONE: nothing)
static MS_ObjRef Blocker(Vector3 eye, Vector3 p)
{
    Vector3 to = Vector3Subtract(p, eye);
    float length = Vector3Length(to), reach = length - (0.01f + 0.002f * length);
    if (reach <= 0.0f) return (MS_ObjRef){ MS_OBJ_NONE, -1 };
    return MS_Raycast(scene, eye, Vector3Scale(to, 1.0f / length), reach).obj;
}

static bool EyeFree(Vector3 eye)
{
    const Vector3 room = { EYE_ROOM, EYE_ROOM, EYE_ROOM };
    return !MS_Collides(scene, (BoundingBox){ Vector3Subtract(eye, room), Vector3Add(eye, room) });
}

// The view of the target from one place
static void Rate(Candidate *c, const Target *t, float aspect, float worth)
{
    const Camera3D cam = ShotPlaceCamera(&c->place, (Camera3D){ .up = { 0, 1, 0 }, .fovy = 70.0f });
    const Vector3 eye = cam.position;
    c->score = 0.0f;
    c->blocked = 0;
    if (!EyeFree(eye)) return;
    const Vector3 fwd = Vector3Normalize(Vector3Subtract(cam.target, eye));
    const Vector3 right = Vector3Normalize(Vector3CrossProduct(fwd, cam.up)), up = Vector3CrossProduct(right, fwd);
    const float tanY = tanf(0.5f * cam.fovy * DEG2RAD), tanX = tanY * aspect;

    // Share: of the points that face the eye, how many are in the picture and in view. Turned: how much
    // of all their surface looks at the eye (a tile from low down shows little of itself)
    int facing = 0, seen = 0;
    float turned = 0.0f;
    for (int i = 0; i < t->count; i++) {
        const Sample *s = &t->samples[i];
        Vector3 v = Vector3Subtract(s->p, eye);
        float length = Vector3Length(v), cosine = 1.0f;
        if (Vector3LengthSqr(s->n) > 0.0f) {
            cosine = length > 0.0f ? -Vector3DotProduct(s->n, v) / length : 0.0f;
            if (cosine <= 0.05f) continue;
        }
        facing++;
        float depth = Vector3DotProduct(v, fwd);
        if (depth <= 0.0f || fabsf(Vector3DotProduct(v, right)) > FRAME_USED * tanX * depth ||
            fabsf(Vector3DotProduct(v, up)) > FRAME_USED * tanY * depth) continue;
        if (Blocker(eye, s->p).kind != MS_OBJ_NONE) {
            c->blocked++;
            continue;
        }
        seen++;
        turned += cosine;
    }
    if (facing == 0 || seen < (facing < 3 ? facing : 3)) return;
    float share = (float)seen / (float)facing;
    if (share < SHARE_LEAST) return;

    // Something right in front of the lens fills the picture, though the target is in view
    int near = 0, rays = 0;
    float reach = 0.3f * Vector3Distance(eye, t->aim);
    for (int y = -2; y <= 2; y++)
        for (int x = -2; x <= 2; x++, rays++) {
            Vector3 d = Vector3Add(fwd, Vector3Add(Vector3Scale(right, 0.45f * (float)x * tanX), Vector3Scale(up, 0.45f * (float)y * tanY)));
            near += MS_Raycast(scene, eye, Vector3Normalize(d), reach).obj.kind != MS_OBJ_NONE;
        }
    float open = 1.0f - 0.9f * (float)near / (float)rays;
    c->score = share * (0.4f + 0.6f * fminf(1.0f, 2.0f * turned / (float)t->count)) * open * worth;
}

static void RateOne(void *ctx, int i)
{
    const Search *s = ctx;
    const int a = i % AZIMUTHS, e = i / AZIMUTHS % COUNT_OF(ELEVATIONS), d = i / AZIMUTHS / COUNT_OF(ELEVATIONS);
    const Target *t = s->target;
    float half = atanf(FRAME_USED * tanf(35.0f * DEG2RAD) * fminf(1.0f, s->aspect));
    float distance = fmaxf(EYE_NEAREST, DISTANCES[d] * t->radius / sinf(half));
    float az = (float)a * 2.0f * PI / AZIMUTHS, el = ELEVATIONS[e] * DEG2RAD;
    Vector3 from = { cosf(el) * sinf(az), sinf(el), cosf(el) * cosf(az) };
    Candidate *c = &s->candidates[i];
    c->place = PlaceAt(Vector3Add(t->aim, Vector3Scale(from, distance)), t->aim);
    Rate(c, t, s->aspect, DISTANCE_WORTH[d] * ELEVATION_WORTH[e]);
}

// The error "no clear view": names what hides most of the target's points from the places tried
static void SetBlocked(const Target *t, const Candidate *candidates, int count)
{
    typedef struct { MS_ObjRef obj; int points; } Tally;
    Tally *tally = NULL, *most = NULL;
    int tallies = 0, cap = 0;
    for (int i = 0; i < count; i++) {
        if (candidates[i].blocked == 0) continue;
        Vector3 eye = ShotPlaceCamera(&candidates[i].place, (Camera3D){ 0 }).position;
        for (int k = 0; k < t->count; k++) {
            MS_ObjRef by = Blocker(eye, t->samples[k].p);
            if (by.kind == MS_OBJ_NONE) continue;
            int at = 0;
            while (at < tallies && !ObjEqual(tally[at].obj, by)) at++;
            if (at == tallies) {
                Tally *slot = MS_PUSH(tally, tallies, cap);
                if (!slot) break;
                *slot = (Tally){ by, 0 };
            }
            tally[at].points++;
        }
    }
    for (int k = 0; k < tallies; k++)
        if (!most || tally[k].points > most->points) most = &tally[k];
    char *label = most ? ShotObjectLabel(most->obj) : NULL;
    if (label) MS_SetError("no clear view: %s is in the way", label);
    else MS_SetError("no clear view: no free place around it");
    free(label);
    free(tally);
}

// The best place for a target. 0: found; 1: none (MS_LastError())
static unsigned char Find(const Target *t, float aspect, ShotPlace *out)
{
    const int count = AZIMUTHS * COUNT_OF(ELEVATIONS) * COUNT_OF(DISTANCES);
    Search s = { .target = t, .aspect = aspect, .candidates = calloc((size_t)count, sizeof(Candidate)) };
    if (!s.candidates) {
        MS_SetError("out of memory (the search for a camera)");
        return 1;
    }
    WorkersRun(count, RateOne, &s);
    int best = 0;       // (the first of equal ones, so the choice never depends on the threads)
    for (int i = 1; i < count; i++)
        if (s.candidates[i].score > s.candidates[best].score) best = i;
    unsigned char status = s.candidates[best].score > 0.0f ? 0 : 1;
    if (status == 0) *out = s.candidates[best].place;
    else SetBlocked(t, s.candidates, count);
    free(s.candidates);
    return status;
}

static bool AddSample(Target *t, Vector3 p, Vector3 n)
{
    Sample *s = MS_PUSH(t->samples, t->count, t->cap);
    if (s) *s = (Sample){ p, n };
    return s != NULL;
}

// Whether p is inside a box, at least `deep` m under its surface
static bool InBox(int i, Vector3 p, float deep)
{
    BoundingBox b = scene->boxes[i];
    if (p.x - b.min.x < deep || b.max.x - p.x < deep || p.y - b.min.y < deep || b.max.y - p.y < deep || p.z - b.min.z < deep ||
        b.max.z - p.z < deep || !MS_EntityPresent(scene, scene->boxEntities[i])) return false;
    if (!scene->boxTurned || scene->boxTurned[i] < 0) return true;
    const MS_TurnedBox *t = &scene->turnedBoxes[scene->boxTurned[i]];
    Vector3 d = Vector3Subtract(p, t->center);
    return fabsf(Vector3DotProduct(d, t->axis[0])) < 0.5f * t->size.x - deep && fabsf(Vector3DotProduct(d, t->axis[1])) < 0.5f * t->size.y - deep &&
           fabsf(Vector3DotProduct(d, t->axis[2])) < 0.5f * t->size.z - deep;
}

int ShotBoxAround(Vector3 p)
{
    int best = -1;
    float least = INFINITY;
    for (int i = 0; i < scene->boxCount; i++) {
        if (!InBox(i, p, 0.02f)) continue;
        Vector3 s = Vector3Subtract(scene->boxes[i].max, scene->boxes[i].min);
        if (s.x * s.y * s.z >= least) continue;
        least = s.x * s.y * s.z;
        best = i;
    }
    return best;
}

// Points of the object's surface that aren't covered: a grid of side x side on each side of its box. A
// model's and a shape's: where a ray from there into it meets it. False: out of memory
static bool SampleObject(Target *t, MS_ObjRef o, int side)
{
    BoundingBox b = MS_ObjectBounds(scene, o);
    MS_TurnedBox box = { .center = Vector3Scale(Vector3Add(b.min, b.max), 0.5f), .size = Vector3Subtract(b.max, b.min),
                         .axis = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
    if (o.kind == MS_OBJ_BOX && scene->boxTurned && scene->boxTurned[o.index] >= 0) box = scene->turnedBoxes[scene->boxTurned[o.index]];
    else if (o.kind == MS_OBJ_SHAPE) box = scene->shapes[o.index].shape;
    // The boxes that touch it: a ray doesn't see the box it starts in, so they are asked one by one
    int *near = NULL, nears = 0, nearCap = 0;
    b = (BoundingBox){ Vector3SubtractValue(b.min, 0.01f), Vector3AddValue(b.max, 0.01f) };
    for (int i = 0; i < scene->boxCount; i++) {
        if ((o.kind == MS_OBJ_BOX && i == o.index) || !CheckCollisionBoxes(b, scene->boxes[i])) continue;
        int *slot = MS_PUSH(near, nears, nearCap);
        if (!slot) {
            free(near);
            return false;
        }
        *slot = i;
    }
    bool ok = true;
    const float half[3] = { 0.5f * box.size.x, 0.5f * box.size.y, 0.5f * box.size.z };
    for (int f = 0; ok && f < 6; f++) {
        const int a = f / 2, u = (a + 1) % 3, v = (a + 2) % 3;
        const Vector3 n = Vector3Scale(box.axis[a], f % 2 ? -1.0f : 1.0f);
        for (int k = 0; ok && k < side * side; k++) {
            float cu = (2.0f * (float)(k % side) + 1.0f) / (float)side - 1.0f, cv = (2.0f * (float)(k / side) + 1.0f) / (float)side - 1.0f;
            Vector3 p = Vector3Add(box.center, Vector3Scale(n, half[a]));
            p = Vector3Add(p, Vector3Add(Vector3Scale(box.axis[u], 0.96f * cu * half[u]), Vector3Scale(box.axis[v], 0.96f * cv * half[v])));
            Vector3 out = n;
            if (o.kind != MS_OBJ_BOX) {
                MS_Hit h;
                Vector3 from = Vector3Add(p, Vector3Scale(n, 0.01f)), in = Vector3Negate(n);
                if (!(o.kind == MS_OBJ_MODEL ? MS_RaycastModel(scene, o.index, from, in, 0.0f, &h)
                                             : MS_RaycastShape(scene, o.index, from, in, 0.0f, &h))) continue;
                p = h.point;
                out = h.normal;
            }
            Vector3 off = Vector3Add(p, Vector3Scale(out, 0.004f));
            bool covered = MS_Raycast(scene, off, out, EXPOSED_ROOM).obj.kind != MS_OBJ_NONE;
            for (int m = 0; !covered && m < nears; m++) covered = InBox(near[m], off, 0.001f);
            if (!covered) ok = AddSample(t, p, out);
        }
    }
    free(near);
    return ok;
}

// A place as a target: the point and a few around it that nothing separates from it
static bool TargetPoint(Target *t, Vector3 p, Vector3 n)
{
    static const Vector3 AROUND[] = { { 0.5f, 0, 0 }, { -0.5f, 0, 0 }, { 0, 0, 0.5f }, { 0, 0, -0.5f }, { 0, 0.5f, 0 }, { 0, -0.5f, 0 } };
    t->count = 0;
    t->aim = p;
    t->radius = PLACE_RADIUS;
    Vector3 off = Vector3Add(p, Vector3Scale(n, 0.02f));
    if (!AddSample(t, off, n)) return false;
    for (int k = 0; k < COUNT_OF(AROUND); k++) {
        if (Vector3DotProduct(AROUND[k], n) < -0.1f) continue;      // (into the surface)
        Vector3 q = Vector3Add(off, AROUND[k]);
        if (Blocker(off, q).kind == MS_OBJ_NONE && !AddSample(t, q, (Vector3){ 0 })) return false;
    }
    return true;
}

// Which open spot of a large object is looked at first: the nearest to its middle, undersides last (a
// floor's is seen from under the map)
static float SpotRank(const Sample *s, Vector3 middle)
{
    return Vector3DistanceSqr(s->p, middle) + (s->n.y < -0.7f ? 1e9f : 0.0f);
}

// The best place for a set of objects seen as one. 0: found; 1: none (MS_LastError())
static unsigned char FindObjects(const MS_ObjRef *objs, int count, float aspect, ShotPlace *out)
{
    Target t = { 0 }, spot = { 0 };
    int used = count < OBJECTS_SAMPLED ? count : OBJECTS_SAMPLED, side = used == 1 ? 5 : used <= 4 ? 3 : used <= 12 ? 2 : 1;
    bool ok = true;
    BoundingBox all = MS_ObjectBounds(scene, objs[0]);
    for (int i = 1; i < count; i++) {
        BoundingBox b = MS_ObjectBounds(scene, objs[i]);
        all = (BoundingBox){ Vector3Min(all.min, b.min), Vector3Max(all.max, b.max) };
    }
    for (int i = 0; ok && i < used; i++) ok = SampleObject(&t, objs[(size_t)i * (size_t)count / (size_t)used], side);
    t.aim = Vector3Scale(Vector3Add(all.min, all.max), 0.5f);
    t.radius = fmaxf(0.05f, 0.5f * Vector3Distance(all.min, all.max));

    unsigned char status = 1;
    if (!ok) MS_SetError("out of memory (the search for a camera)");
    else if (t.count == 0) {
        // Every side is covered: by what lies on its top, or else beside it
        MS_Hit h = MS_Raycast(scene, t.aim, (Vector3){ 0, 1, 0 }, 0.0f);
        char *label = h.obj.kind != MS_OBJ_NONE ? ShotObjectLabel(h.obj) : NULL;
        MS_SetError("no clear view: it is covered on every side%s%s", label ? ", above it lies " : "", label ? label : "");
        free(label);
    } else {
        // As a whole; one too large for that, or hidden as a whole, in the open spot nearest to its middle (SpotRank)
        if (t.radius <= WHOLE_RADIUS) status = Find(&t, aspect, out);
        for (int tries = 0; status != 0 && t.radius > 2.0f * PLACE_RADIUS && tries < 6 && t.count > 0; tries++) {
            int at = 0;
            for (int i = 1; i < t.count; i++)
                if (SpotRank(&t.samples[i], t.aim) < SpotRank(&t.samples[at], t.aim)) at = i;
            Sample s = t.samples[at];
            t.samples[at] = t.samples[--t.count];
            if (!TargetPoint(&spot, s.p, s.n)) {
                MS_SetError("out of memory (the search for a camera)");
                break;
            }
            status = Find(&spot, aspect, out);
        }
    }
    free(t.samples);
    free(spot.samples);
    return status;
}

unsigned char ShotFindPoint(Vector3 p, float aspect, ShotPlace *out)
{
    int box = ShotBoxAround(p);
    if (box >= 0) return FindObjects(&(MS_ObjRef){ MS_OBJ_BOX, box }, 1, aspect, out);
    Target t = { 0 };
    unsigned char status = 1;
    if (TargetPoint(&t, p, (Vector3){ 0 })) status = Find(&t, aspect, out);
    else MS_SetError("out of memory (the search for a camera)");
    free(t.samples);
    return status;
}

unsigned char ShotFindSide(Vector3 p, float distance, float azimuth, float aspect, ShotPlace *out)
{
    static const float NEARER[] = { 1.0f, 0.8f, 0.64f, 0.5f, 0.4f, 0.3f };
    static const float UP[] = { 20.0f, 35.0f, 8.0f, 52.0f };
    Target t = { 0 };
    Candidate tried[COUNT_OF(NEARER) * COUNT_OF(UP)] = { 0 };
    // (inside a box: its middle can't be seen, so what counts is the surface)
    int box = ShotBoxAround(p), found = -1;
    bool ok = TargetPoint(&t, p, (Vector3){ 0 });
    if (ok && box >= 0) {
        t.count = 0;
        ok = SampleObject(&t, (MS_ObjRef){ MS_OBJ_BOX, box }, 3);
    }
    const float az = azimuth * DEG2RAD;
    for (int i = 0; ok && found < 0 && i < COUNT_OF(tried); i++) {
        float el = UP[i % COUNT_OF(UP)] * DEG2RAD, d = distance * NEARER[i / COUNT_OF(UP)];
        Vector3 from = { cosf(el) * sinf(az), sinf(el), cosf(el) * cosf(az) };
        tried[i].place = PlaceAt(Vector3Add(p, Vector3Scale(from, d)), p);
        Rate(&tried[i], &t, aspect, 1.0f);
        if (tried[i].score > 0.0f) found = i;
    }
    if (found >= 0) *out = tried[found].place;
    else if (ok) SetBlocked(&t, tried, COUNT_OF(tried));
    else MS_SetError("out of memory (the search for a camera)");
    free(t.samples);
    return found >= 0 ? 0 : 1;
}

unsigned char ShotFindLine(int file, int line, int copy, float aspect, ShotPlace *out, int *copyUsed)
{
    MS_ObjRef *objs = NULL, *one = NULL;
    int count = 0, cap = 0, oneCap = 0, last = -1, lights = 0, banks = 0, probes = 0, barriers = 0;
    unsigned char status = 0;
    for (int e = 0; status == 0 && e < scene->entityCount; e++) {
        MS_ObjRef o = scene->entityObjects[e];
        const MS_Ref *r = MS_ObjectRef(scene, o);
        if (!r || r->line != line || r->file != file || !MS_EntityPresent(scene, e)) continue;
        lights += o.kind == MS_OBJ_LIGHT;
        banks += o.kind == MS_OBJ_FOG_BANK;
        probes += o.kind == MS_OBJ_PROBE;
        barriers += o.kind == MS_OBJ_BARRIER;
        if (EditKindNoSurface(o.kind) || o.kind == MS_OBJ_BARRIER) continue;
        if (r->copy > last) last = r->copy;
        MS_ObjRef *slot = MS_PUSH(objs, count, cap);
        if (slot) *slot = o;
        else status = 1;
    }
    if (status == 0 && !MS_RESERVE(one, oneCap, count + 1)) status = 1;
    if (status != 0) MS_SetError("out of memory (the search for a camera)");
    else if (count == 0) {
        MS_SetError(lights ? "the line is a light: look at its place (look-at)" :
                    banks ? "the line is a fog bank, which has no surface: look at its place (look-at)" :
                    probes ? "the line is a probe, which has no surface: look at its place (look-at)" :
                    barriers ? "the line is a barrier, which is invisible: look at its place (look-at)" :
                    "the line makes no object of this map");
        status = 2;
    } else if (copy > last) {
        MS_SetError("the line has no copy %d (the last one is %d)", copy, last);
        status = 2;
    } else {
        status = 1;
        int tried = 0;
        for (int c = copy >= 0 ? copy : 0; status != 0 && tried < COPIES_TRIED && c <= (copy >= 0 ? copy : last); c++) {
            int n = 0;
            for (int i = 0; i < count; i++)
                if (MS_ObjectRef(scene, objs[i])->copy == c) one[n++] = objs[i];
            if (n == 0) continue;
            tried++;
            status = FindObjects(one, n, aspect, out);
            if (status == 0) *copyUsed = last > 0 ? c : -1;
        }
        if (tried == 0) {       // (left out by the variation)
            MS_SetError("the line has no copy %d here", copy);
            status = 2;
        }
    }
    free(objs);
    free(one);
    return status;
}
