// 06_doors -- movable objects: a game swings a door about its hinge
//
// A map says where an object or a group turns (its pivot: `pivot edge -x -z`, the hinge of a door)
// and which single lines move on their own (`movable`). The game turns them with one call: a
// `movable` line's copy is a movable unit from the load (MS_FindEntity + MS_FindMovable, then
// MS_SetMovablePose), and any group is turned as one unit about the group's pivot (MS_FindGroupById,
// then MS_SetGroupPose; its unit is made the first time, a one-time stall). Drawing, shadows, colliders,
// MS_Raycast and the objects' records follow the pose. Built like an exported game: the runtime without
// its editor parts. See README.md.
//
//   doors [package] [--angle <deg>] [--rest <frames>] [--view <n>] [--check]
//     package          default: scene/ next to the executable (the doors of monolith's tests/pivots)
//     --angle <deg>    both doors held open at this angle (toward the viewer) instead of swinging; for
//                      the first --rest frames (default 10) they stand closed, so their shadows are
//                      drawn there first (--rest 0: open from the first frame)
//     --view <n>       start at viewpoint n (1-based)
//     --check          the self-check (printed): every object of the door group turned about the group's
//                      pivot, the door's hinge, a ray through the doorway, making the group's unit, the
//                      static caches not drawn again by a pose, the lamps' shadow maps left alone while the
//                      camera looks away and right in the first frame it looks back; exit status 1 when one fails
//   Interactive: right mouse + WASD/QE fly, LEFT/RIGHT viewpoints.

#include "monolith_scene.h"
#include <raymath.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SINGLE_DOOR_KEY 21      // the single-line door: `id 21 block ... pivot edge -x -z movable`
#define DOOR_GROUP_ID   40      // the door group: `id 40 group "door: east" pivot 5.5 0 -4`
#define REST_FRAMES     10      // --angle: frames with the doors closed before they open (--rest)
#define TOLERANCE       1e-4f

// ======================================================================================
// The self-check (--check)
// ======================================================================================

static int failures;

static void Check(bool ok, const char *what)
{
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

// The door's rotation for an opening angle: about the vertical, toward the viewer (+z)
static Quaternion DoorRotation(float deg)
{
    return QuaternionFromAxisAngle((Vector3){ 0, 1, 0 }, -deg * DEG2RAD);
}

// A posed point as the runtime defines a pose: turned by q about the pivot
static Vector3 Turned(Vector3 p, Vector3 pivot, Quaternion q)
{
    return Vector3Add(pivot, Vector3RotateByQuaternion(Vector3Subtract(p, pivot), q));
}

// The same rotation (q and -q are one)
static bool SameRotation(Quaternion a, Quaternion b)
{
    float d = fabsf(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
    return fabsf(d - 1.0f) < TOLERANCE;
}

// --- Allocations during a pose: counted through the sanitizers' malloc hooks (the lsan / asan builds
// of the examples have them; a plain build has none, and says so). Only the calling thread counts, so
// driver threads that allocate meanwhile don't.
#if defined(__linux__)
extern int __sanitizer_install_malloc_and_free_hooks(void (*m)(const volatile void *, size_t),
                                                     void (*f)(const volatile void *)) __attribute__((weak));
static _Thread_local bool counting;
static long allocations;
static void CountMalloc(const volatile void *p, size_t size) { (void)p; (void)size; if (counting) allocations++; }
static void CountFree(const volatile void *p) { (void)p; }
static bool CountInstall(void)
{
    static bool installed;
    if (!installed && __sanitizer_install_malloc_and_free_hooks)
        installed = __sanitizer_install_malloc_and_free_hooks(CountMalloc, CountFree) != 0;
    return installed;
}
#else
static bool counting;
static long allocations;
static bool CountInstall(void) { return false; }
#endif

// Rest copies of the door group's objects (taken before its first pose) and the checks of a pose
typedef struct {
    int count;
    int *entity;
    MS_Transform *xf;
    Quaternion *modelRotation;  // models: their rotation at rest
} Snapshot;

static bool SnapshotTake(Snapshot *s, const MS_Scene *scene, int group)
{
    int n = 0;
    const int *list = MS_GroupEntities(scene, group, &n);
    *s = (Snapshot){ .count = n, .entity = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1)),
                     .xf = malloc(sizeof(MS_Transform) * (size_t)(n > 0 ? n : 1)),
                     .modelRotation = malloc(sizeof(Quaternion) * (size_t)(n > 0 ? n : 1)) };
    if (!s->entity || !s->xf || !s->modelRotation) return false;
    for (int k = 0; k < n; k++) {
        s->entity[k] = list[k];
        s->xf[k] = scene->entityTransforms[list[k]];
        MS_ObjRef o = scene->entityObjects[list[k]];
        s->modelRotation[k] = o.kind == MS_OBJ_MODEL ? scene->models[o.index].rotation : QuaternionIdentity();
    }
    return true;
}

static void SnapshotFree(Snapshot *s)
{
    free(s->entity);
    free(s->xf);
    free(s->modelRotation);
    *s = (Snapshot){ 0 };
}

// Every object of the group turned about the group's pivot by q: its position (a box's centre, a model's
// position, a light's position) and its rotation (a box's axes, a model's rotation), printed
static void CheckGroupPose(const MS_Scene *scene, int group, const Snapshot *rest, Quaternion q)
{
    Vector3 pivot = MS_GroupPivot(scene, group);
    Matrix r = QuaternionToMatrix(q);
    for (int k = 0; k < rest->count; k++) {
        int e = rest->entity[k];
        MS_ObjRef o = scene->entityObjects[e];
        Vector3 want = Turned(rest->xf[k].position, pivot, q), got = scene->entityTransforms[e].position;
        bool ok = Vector3Distance(want, got) < TOLERANCE;
        const char *kind = o.kind == MS_OBJ_BOX ? "box" : o.kind == MS_OBJ_MODEL ? "model" : o.kind == MS_OBJ_LIGHT ? "light"
                         : o.kind == MS_OBJ_SHAPE ? "shape" : o.kind == MS_OBJ_FOG_BANK ? "fog bank" : "barrier";
        if (o.kind == MS_OBJ_BOX && scene->boxTurned && scene->boxTurned[o.index] >= 0) {
            // its own axes: the rotation's columns (the box was axis-aligned at rest)
            const MS_TurnedBox *t = &scene->turnedBoxes[scene->boxTurned[o.index]];
            Vector3 col[3] = { { r.m0, r.m1, r.m2 }, { r.m4, r.m5, r.m6 }, { r.m8, r.m9, r.m10 } };
            for (int a = 0; a < 3; a++) ok = ok && Vector3Distance(t->axis[a], col[a]) < TOLERANCE;
        } else if (o.kind == MS_OBJ_MODEL) {
            ok = ok && SameRotation(scene->models[o.index].rotation, QuaternionMultiply(q, rest->modelRotation[k]));
        }
        Check(ok, TextFormat("group %s (entity %d) at %.4f %.4f %.4f, turned about the pivot: %.4f %.4f %.4f", kind, e,
                             got.x, got.y, got.z, want.x, want.y, want.z));
    }
}

// The door's turned box: its corners on the hinge side (own -x -z, both ends) lie on the hinge
static void CheckHinge(const MS_Scene *scene, int door)
{
    if (scene->entityObjects[door].kind != MS_OBJ_BOX) { Check(false, "the door is a box"); return; }
    int box = scene->entityObjects[door].index;
    Vector3 hinge = scene->entityPivots[door].point;
    if (!scene->boxTurned || scene->boxTurned[box] < 0) {
        const BoundingBox *b = &scene->boxes[box];
        bool ok = fabsf(b->min.x - hinge.x) < TOLERANCE && fabsf(b->min.z - hinge.z) < TOLERANCE;
        Check(ok, TextFormat("door at rest: its -x -z edge %.4f %.4f on the hinge %.4f %.4f", b->min.x, b->min.z, hinge.x, hinge.z));
        return;
    }
    const MS_TurnedBox *t = &scene->turnedBoxes[scene->boxTurned[box]];
    for (int y = -1; y <= 1; y += 2) {
        Vector3 c = t->center;
        float s[3] = { -0.5f, 0.5f * (float)y, -0.5f };
        for (int a = 0; a < 3; a++) c = Vector3Add(c, Vector3Scale(t->axis[a], s[a] * Vector3ToFloatV(t->size).v[a]));
        bool ok = fabsf(c.x - hinge.x) < TOLERANCE && fabsf(c.z - hinge.z) < TOLERANCE;
        Check(ok, TextFormat("door's turned corner (-x %sy -z) %.5f %.5f %.5f on the hinge line x %.5f z %.5f", y < 0 ? "-" : "+",
                             c.x, c.y, c.z, hinge.x, hinge.z));
    }
}

// A ray through the doorway (at the hinge's height, 0.3 m from the hinge side) and a small box in it
static void CheckDoorway(const MS_Scene *scene, int door, bool open, const char *what)
{
    if (scene->entityObjects[door].kind != MS_OBJ_BOX) { Check(false, "the door is a box"); return; }
    int box = scene->entityObjects[door].index;
    Vector3 hinge = scene->entityPivots[door].point;
    Vector3 origin = { hinge.x + 0.8f, hinge.y, hinge.z + 6.0f };
    MS_Hit h = MS_Raycast(scene, origin, (Vector3){ 0, 0, -1 }, 20.0f);
    bool hitsDoor = h.obj.kind == MS_OBJ_BOX && h.obj.index == box;
    Check(hitsDoor != open, TextFormat("%s: a ray through the doorway %s the door (hit %s %d at %.3f m)", what,
                                       hitsDoor ? "hits" : "misses", h.obj.kind == MS_OBJ_NONE ? "nothing" : "object", h.obj.index, h.dist));
    BoundingBox probe = { { hinge.x + 0.75f, 0.5f, hinge.z - 0.02f }, { hinge.x + 0.85f, 0.6f, hinge.z + 0.12f } };
    int c = MS_FirstCollision(scene, probe);
    Check((c == box) != open, TextFormat("%s: a box in the doorway %s the door (collider %d)", what, c == box ? "collides with" : "doesn't collide with", c));
}

// The checks that need no frame: lookups, a unit refused, the door group's unit made, poses at 0 and 90
// degrees (records, hinge, ray), the allocations of a pose. Leaves both doors at rest.
static void CheckScene(MS_Scene *scene, int door, int doorUnit, int group)
{
    printf("check: lookups\n");
    Check(group >= 0, TextFormat("MS_FindGroupById(%d): group %d \"%s\"", DOOR_GROUP_ID, group, group >= 0 ? scene->groupRecords[group].name : ""));
    if (doorUnit < 0) printf("  skip  no single-line door %d:0 with a unit in this map\n", SINGLE_DOOR_KEY);
    else Check(scene->movables[doorUnit].group < 0, TextFormat("door %d:0: entity %d, unit %d", SINGLE_DOOR_KEY, door, doorUnit));
    if (group < 0) return;
    Check(MS_GroupMovable(scene, group) < 0, "the door group has no unit before it is first turned");

    // A group holding a `movable` line can't be turned as a group
    int single = door >= 0 ? MS_ObjectRef(scene, scene->entityObjects[door])->group : -1;
    int singleRec = single >= 0 ? scene->groupRecordOf[single] : -1;
    if (singleRec >= 0) {
        bool ok = MS_SetGroupPose(scene, singleRec, DoorRotation(30.0f), Vector3Zero());
        Check(!ok && MS_LastError()[0], TextFormat("MS_SetGroupPose on \"%s\" refused: %s", scene->groupRecords[singleRec].name, MS_LastError()));
    }

    // The door group: its unit made by the first MS_SetGroupPose (the stall), then turned
    Snapshot rest;
    if (!SnapshotTake(&rest, scene, group)) { Check(false, "out of memory"); return; }
    MS_CacheStats before = MS_GetCacheStats(scene);
    Quaternion q90 = DoorRotation(90.0f);
    bool ok = MS_SetGroupPose(scene, group, q90, Vector3Zero());
    MS_CacheStats after = MS_GetCacheStats(scene);
    Check(ok && MS_GroupMovable(scene, group) >= 0 && after.movableUnitsMade == before.movableUnitsMade + 1,
          TextFormat("MS_SetGroupPose made the door group's unit %d in %.2f ms (the stall)", MS_GroupMovable(scene, group),
                     after.movableMakeMs - before.movableMakeMs));
    printf("check: the door group at 90 degrees\n");
    CheckGroupPose(scene, group, &rest, q90);
    MS_SetGroupPose(scene, group, QuaternionIdentity(), Vector3Zero());
    printf("check: the door group back at rest\n");
    CheckGroupPose(scene, group, &rest, QuaternionIdentity());
    SnapshotFree(&rest);

    if (doorUnit >= 0) {
        printf("check: the single-line door\n");
        CheckHinge(scene, door);
        CheckDoorway(scene, door, false, "closed");
        MS_SetMovablePose(scene, doorUnit, DoorRotation(45.0f), Vector3Zero());
        CheckHinge(scene, door);
        MS_SetMovablePose(scene, doorUnit, q90, Vector3Zero());
        CheckHinge(scene, door);
        CheckDoorway(scene, door, true, "open 90");
        MS_SetMovablePose(scene, doorUnit, QuaternionIdentity(), Vector3Zero());
    }

    // A pose allocates nothing (counted under a sanitizer)
    if (CountInstall()) {
        allocations = 0;
        counting = true;
        for (int k = 0; k < 100; k++) {
            float deg = (float)(k % 90);
            if (doorUnit >= 0) MS_SetMovablePose(scene, doorUnit, DoorRotation(deg), Vector3Zero());
            MS_SetGroupPose(scene, group, DoorRotation(deg), (Vector3){ 0.0f, 0.001f * (float)k, 0.0f });
        }
        counting = false;
        Check(allocations == 0, TextFormat("200 poses allocated %ld times", allocations));
        if (doorUnit >= 0) MS_SetMovablePose(scene, doorUnit, QuaternionIdentity(), Vector3Zero());
        MS_SetGroupPose(scene, group, QuaternionIdentity(), Vector3Zero());
    } else printf("  skip  allocations of a pose: no sanitizer malloc hooks in this build (the lsan build counts them)\n");
}

// --- The lamps out of view: a lamp whose range the camera can't see draws no shadow map for a door that
// moves, and its shadow is right in the first frame that sees it again

#define AWAY_STEPS 5            // frames the doors take from one pose to the other

// Where both doors stand
typedef struct {
    float door, group;          // their opening angles
    Vector3 shift;              // the single-line door, moved by this too
} DoorsPose;

static void DoorsSet(MS_Scene *scene, int doorUnit, int group, DoorsPose p)
{
    MS_SetMovablePose(scene, doorUnit, DoorRotation(p.door), p.shift);
    MS_SetGroupPose(scene, group, DoorRotation(p.group), Vector3Zero());
}

// The picture after the doors went from one pose to the other: `away`: while the camera looked the other way
// (then *draws is the number of lamp shadow maps drawn meanwhile), else in its view. *statics: lamp maps drawn
// again from the static casters alone, the first frame back in view included (never needed: a lamp that moved is
// drawn once, from every caster)
static Image DoorsPicture(MS_Scene *scene, RenderTexture target, int doorUnit, int group, DoorsPose from, DoorsPose to,
                          bool away, int *draws, int *statics)
{
    Camera3D look = { .position = { 3.0f, 3.0f, 7.0f }, .target = { 3.0f, 1.0f, -4.0f }, .up = { 0, 1, 0 },
                      .fovy = 70.0f, .projection = CAMERA_PERSPECTIVE };
    Camera3D meanwhile = look;
    if (away) meanwhile.target = (Vector3){ 3.0f, 3.0f, 20.0f };

    DoorsSet(scene, doorUnit, group, from);
    for (int k = 0; k < 2; k++) MS_Draw(scene, look, target);
    MS_CacheStats before = MS_GetCacheStats(scene);
    for (int k = 1; k <= AWAY_STEPS; k++) {
        float f = (float)k / AWAY_STEPS;
        DoorsSet(scene, doorUnit, group, (DoorsPose){ Lerp(from.door, to.door, f), Lerp(from.group, to.group, f),
                                                      Vector3Lerp(from.shift, to.shift, f) });
        MS_Draw(scene, meanwhile, target);
    }
    MS_CacheStats after = MS_GetCacheStats(scene);
    *draws = after.movableLightDraws - before.movableLightDraws + after.lightShadowRenders - before.lightShadowRenders;
    MS_Draw(scene, look, target);
    *statics += MS_GetCacheStats(scene).lightShadowRenders - before.lightShadowRenders;
    Image img = LoadImageFromTexture(target.texture);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
    return img;
}

// The pixels two pictures differ in
static int PixelsChanged(Image a, Image b)
{
    if (!a.data || !b.data || a.width != b.width || a.height != b.height) return -1;
    const unsigned char *x = a.data, *y = b.data;
    int n = 0;
    for (int i = 0; i < a.width * a.height; i++) n += memcmp(x + 3 * i, y + 3 * i, 3) != 0;
    return n;
}

// Leaves both doors at rest
static void CheckOutOfView(MS_Scene *scene, int doorUnit, int group)
{
    static const struct { const char *what; DoorsPose from, to; } CASES[] = {
        // (the lamp of the door group, 44, is within reach of the single-line door only when that is shifted)
        { "a door comes into a lamp's range", { 0, 30, { 0, 0, 0 } }, { 20, 30, { 3, 0, 1 } } },
        { "a door moves in the range of a lamp that stands", { 0, 0, { 0, 0, 0 } }, { 70, 0, { 0, 0, 0 } } },
        { "a lamp moves with its door", { 0, 0, { 0, 0, 0 } }, { 0, 70, { 0, 0, 0 } } },
        { "a lamp and another door in its range move", { 0, 0, { 3, 0, 1 } }, { 50, 70, { 3.5f, 0, 1.5f } } },
        { "a door leaves the range", { 20, 30, { 3, 0, 1 } }, { 20, 30, { -20, 0, 1 } } },
        { "a lamp moves with its door, the other door leaves", { 0, 0, { 3, 0, 1 } }, { 0, 70, { -20, 0, 1 } } },
    };
    printf("check: the lamps' shadows while the camera looks away\n");
    RenderTexture target = LoadRenderTexture(GetScreenWidth(), GetScreenHeight());
    for (int c = 0; c < (int)(sizeof(CASES) / sizeof(CASES[0])); c++) {
        // (looking away first: it also meets a lamp that has no map for the doors yet)
        int hidden = 0, seen = 0, statics = 0;
        Image away = DoorsPicture(scene, target, doorUnit, group, CASES[c].from, CASES[c].to, true, &hidden, &statics);
        Image watched = DoorsPicture(scene, target, doorUnit, group, CASES[c].from, CASES[c].to, false, &seen, &statics);
        int changed = PixelsChanged(away, watched);
        Check(hidden == 0 && seen > 0 && statics == 0,
              TextFormat("%s: %d lamp shadow maps drawn out of view (in view: %d), %d static ones again", CASES[c].what, hidden, seen, statics));
        Check(changed == 0, TextFormat("%s: back in view, %d pixels differ from the run that never looked away", CASES[c].what, changed));
        UnloadImage(away);
        UnloadImage(watched);
    }
    UnloadRenderTexture(target);
    DoorsSet(scene, doorUnit, group, (DoorsPose){ 0 });
}

// ======================================================================================
// The example
// ======================================================================================

static Camera3D ViewpointCamera(const MS_Scene *s, int i)
{
    return (Camera3D){ .position = s->viewpoints[i].eye, .target = s->viewpoints[i].target, .up = { 0, 1, 0 },
                       .fovy = 70.0f, .projection = CAMERA_PERSPECTIVE };
}

int main(int argc, char **argv)
{
    const char *package = NULL;
    float angle = -1.0f;        // < 0: swing
    int view = 0, rest = REST_FRAMES;
    bool check = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--angle") == 0 && i + 1 < argc) angle = fmaxf(0.0f, strtof(argv[++i], NULL));
        else if (strcmp(argv[i], "--view") == 0 && i + 1 < argc) view = atoi(argv[++i]) - 1;
        else if (strcmp(argv[i], "--rest") == 0 && i + 1 < argc) rest = abs(atoi(argv[++i]));
        else if (strcmp(argv[i], "--check") == 0) check = true;
        else if (argv[i][0] != '-') package = argv[i];
    }
    if (!package) package = TextFormat("%sscene", GetApplicationDirectory());

    MS_Scene *peek = MS_Load(package, &(MS_LoadOptions){ .noGpu = true });
    if (!peek) { fprintf(stderr, "%s\n", MS_LastError()); MS_ClearError(); return 1; }
    // No FLAG_MSAA_4X_HINT: some drivers present a 4x multisampled window black (Intel Gen11, Windows)
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(1280, 720, "doors");
    SetTargetFPS(60);
    MS_SetInitHints(peek);
    MS_Unload(peek);
    R3D_Init(GetScreenWidth(), GetScreenHeight());
    R3D_SetAntiAliasingMode(R3D_ANTI_ALIASING_MODE_FXAA);
    MS_InitRenderer();

    MS_Scene *scene = MS_Load(package, NULL);
    if (!scene) { fprintf(stderr, "%s\n", MS_LastError()); MS_ClearError(); return 1; }
    MS_ApplyEnvironment(scene);

    // The doors, by the ids the map gives them: the single-line door's unit (a `movable` line's copy has
    // one from the load) and the door group (its unit is made when it is first turned)
    int door = MS_FindEntity(scene, (MS_EntityId){ SINGLE_DOOR_KEY, 0 });
    int doorUnit = MS_FindMovable(scene, door);
    int group = MS_FindGroupById(scene, DOOR_GROUP_ID);
    printf("door %d:0: unit %d; group id %d: \"%s\"\n", SINGLE_DOOR_KEY, doorUnit, DOOR_GROUP_ID,
           group >= 0 ? scene->groupRecords[group].name : "(none)");
    if (check) CheckScene(scene, door, doorUnit, group);
    // (a game would take the group's stall at a level start: MS_MakeGroupMovable)
    if (group >= 0 && MS_MakeGroupMovable(scene, group) < 0) printf("the door group can't turn: %s\n", MS_LastError());
    if (check && doorUnit >= 0 && group >= 0) CheckOutOfView(scene, doorUnit, group);

    if (view < 0 || view >= scene->viewpointCount) view = 0;
    Camera3D camera = ViewpointCamera(scene, view);
    float time = 0.0f;
    int frame = 0;
    MS_CacheStats atPose = { 0 };
    while (!WindowShouldClose()) {
        float dt = GetFrameTime();
        time += dt;

        // The doors' opening angle: held (--angle; closed for the first frames), else a gentle swing
        float deg = angle >= 0.0f ? (frame < rest ? 0.0f : angle) : 45.0f - 45.0f * cosf(time * 0.8f);
        Quaternion q = DoorRotation(deg);
        if (check && frame == rest) atPose = MS_GetCacheStats(scene);
        if (doorUnit >= 0) MS_SetMovablePose(scene, doorUnit, q, Vector3Zero());
        if (group >= 0) MS_SetGroupPose(scene, group, q, Vector3Zero());
        if (check && frame == rest + REST_FRAMES) {
            // Ten frames after the doors opened: no static cache was drawn again for it, only the shadow
            // maps their moves reached
            MS_CacheStats now = MS_GetCacheStats(scene);
            printf("check: the caches after the doors opened (%.0f degrees)\n", angle);
            Check(now.sunTileRenders == atPose.sunTileRenders && now.lightShadowRenders == atPose.lightShadowRenders &&
                  now.fogCacheBakes == atPose.fogCacheBakes && now.aoBakes == atPose.aoBakes,
                  TextFormat("static caches drawn: sun tiles %d -> %d, light shadows %d -> %d, fog cache %d -> %d, AO %d -> %d",
                             atPose.sunTileRenders, now.sunTileRenders, atPose.lightShadowRenders, now.lightShadowRenders,
                             atPose.fogCacheBakes, now.fogCacheBakes, atPose.aoBakes, now.aoBakes));
            Check(angle <= 0.0f || now.movableShadowDraws > atPose.movableShadowDraws,
                  TextFormat("shadow maps drawn for the moved doors: %d -> %d", atPose.movableShadowDraws, now.movableShadowDraws));
            if (doorUnit >= 0) CheckHinge(scene, door);
        }
        frame++;

        int step = IsKeyPressed(KEY_RIGHT) - IsKeyPressed(KEY_LEFT);
        if (step) {
            view = (view + step + scene->viewpointCount) % scene->viewpointCount;
            camera = ViewpointCamera(scene, view);
        }
        if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) UpdateCamera(&camera, CAMERA_FREE);
        if (IsWindowResized()) MS_ApplyRenderResolution(scene, GetScreenWidth(), GetScreenHeight());

        BeginDrawing();
            ClearBackground(BLACK);
            MS_Draw(scene, camera, (RenderTexture){ 0 });
            DrawText("RMB+WASD fly  |  LEFT/RIGHT viewpoints", 12, 10, 18, RAYWHITE);
        EndDrawing();
    }

    if (check) printf("check: %s (%d failed)\n", failures ? "FAILED" : "passed", failures);
    MS_Unload(scene);
    MS_ClearError();
    R3D_Close();
    CloseWindow();
    return check && failures ? 1 : 0;
}
