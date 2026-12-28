// 07_variations -- one level in several looks: a game switches the map, a group and one object
//
// A map may declare variations (`variation 1 "winter"`): other looks of the same level, written next
// to the lines they change (`in "winter" env ...`, `variant "winter" ...`, `only` / `except`). Every
// variation is built when the map loads, so switching the map's variation at run time only shows
// another built one (MS_SetVariation, then MS_ApplyEnvironment as after the load). A group or one
// object can be shown in another variation than the map (MS_SetGroupVariation, MS_SetEntityVariation:
// a one-time rebuild of what they touch). Drawing, shadows, colliders, MS_Raycast and the objects'
// records follow; an object that a variation leaves out keeps its entity, MS_EntityPresent says
// whether it is there. Built like an exported game: the runtime without its editor parts. See README.md.
//
//   variations [package] [--variation <n|name>] [--camp <n|name>] [--tent <n|name>] [--cycle <s>]
//              [--view <n>] [--check]
//     package            default: scene/ next to the executable (monolith's tests/variations: summer,
//                        winter, thaw inside winter, night)
//     --variation <v>    the map's variation at the start (default 1, "winter"): number or name
//     --camp <v>         the group "camp" shown in variation v from the start (default: follows the map)
//     --tent <v>         the tent (the box with `id 41`) shown in variation v from the start
//     --cycle <s>        switch the map to its next variation every s seconds (default: only by key)
//     --view <n>         start at viewpoint n (1-based)
//     --check            the self-check (printed): every map variation's presence and collision
//                        against what the map says, the camp group and the tent in winter while the
//                        map is in summer, a map switch with the tent's own variation kept; exit
//                        status 1 when one fails
//   Interactive: V the map's next variation, G the camp's, T the tent's (each cycles through the
//   variations and back to following the map); right mouse + WASD/QE fly, LEFT/RIGHT viewpoints.

#include "monolith_scene.h"
#include <raymath.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define START_VARIATION 1   // the map starts in winter (`variation 1 "winter"`)
#define TENT_KEY        41  // the tent: `id 41 box 8.2 0.4 0.2 10.8 2 2.8 rot 0 0 5 variant "winter" "thaw" ...`
#define NIGHT_LAMP_KEY  30  // `id 30 only "night" light point 2 2.5 -3 ...`
#define CAMP_GROUP      "camp"

// ======================================================================================
// What the game asks the scene: presence of a few objects, collision at a few places
// ======================================================================================

// Objects without an `id`, found by a point inside their bounds (an absent object keeps its records:
// MS_ObjectBounds still says where it would be)
static int EntityAt(const MS_Scene *scene, MS_ObjKind kind, Vector3 p)
{
    for (int e = 0; e < scene->entityCount; e++) {
        MS_ObjRef o = scene->entityObjects[e];
        if (o.kind != kind) continue;
        BoundingBox b = MS_ObjectBounds(scene, o);
        if (p.x >= b.min.x && p.x <= b.max.x && p.y >= b.min.y && p.y <= b.max.y && p.z >= b.min.z && p.z <= b.max.z)
            return e;
    }
    return -1;
}

typedef struct {
    int rock, stool, drift, lamp, tent;     // entities (-1: not in this map)
    int camp;                               // the group "camp" (-1: none)
} Things;

static Things FindThings(const MS_Scene *scene)
{
    return (Things){
        .rock  = EntityAt(scene, MS_OBJ_MODEL, (Vector3){ -2.0f, 0.1f, 8.0f }),   // except "winter" model rock
        .stool = EntityAt(scene, MS_OBJ_BOX, (Vector3){ 12.3f, 0.25f, 1.3f }),    // except "winter" block (camp)
        .drift = EntityAt(scene, MS_OBJ_SHAPE, (Vector3){ 2.5f, 0.0f, 6.0f }),    // only "winter" snow drift
        .lamp  = MS_FindEntity(scene, (MS_EntityId){ NIGHT_LAMP_KEY, 0 }),
        .tent  = MS_FindEntity(scene, (MS_EntityId){ TENT_KEY, 0 }),
        .camp  = MS_FindGroup(scene, CAMP_GROUP),
    };
}

// Small probe boxes: where a player would bump into something in one variation and not in another
static const BoundingBox PROBE_POND = { { -2.0f, 0.5f, -14.0f }, { -1.9f, 0.6f, -13.9f } };   // the pond's barrier (1 m, 0.1 m in winter)
static const BoundingBox PROBE_STOOL = { { 12.25f, 0.2f, 1.25f }, { 12.35f, 0.3f, 1.35f } };  // the camp's stool (not in winter)
static const BoundingBox PROBE_TENT = { { 9.45f, 2.1f, 1.45f }, { 9.55f, 2.15f, 1.55f } };    // above the summer tent, inside the winter one

static const char *VariationLabel(const MS_Scene *scene, int v)
{
    return v == MS_VARIATION_FOLLOW ? "follows" : MS_VariationName(scene, v);
}

// The variation a command-line argument names (a number or a name), -2 with a message for none
static int ParseVariation(const MS_Scene *scene, const char *arg)
{
    char *end = NULL;
    long n = strtol(arg, &end, 10);
    int v = end != arg && *end == 0 ? (n >= 0 && n < MS_VariationCount(scene) ? (int)n : -1) : MS_FindVariation(scene, arg);
    if (v < 0) fprintf(stderr, "no variation \"%s\" in this map (0 to %d)\n", arg, MS_VariationCount(scene) - 1);
    return v < 0 ? -2 : v;
}

// The next choice for a group or an entity: follow the map, then each variation in turn
static int NextChoice(const MS_Scene *scene, int v)
{
    return v + 1 < MS_VariationCount(scene) ? v + 1 : MS_VARIATION_FOLLOW;
}

// ======================================================================================
// The self-check (--check)
// ======================================================================================

static int failures;

static void Check(bool ok, const char *what)
{
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

static void CheckPresent(const MS_Scene *scene, int entity, bool want, const char *what)
{
    if (entity < 0) { Check(false, TextFormat("%s: not found in this map", what)); return; }
    bool got = MS_EntityPresent(scene, entity);
    Check(got == want, TextFormat("%s %s (entity %d)", what, got ? "present" : "absent", entity));
}

static void CheckCollides(const MS_Scene *scene, BoundingBox probe, bool want, const char *what)
{
    bool got = MS_Collides(scene, probe);
    Check(got == want, TextFormat("%s: %s", what, got ? "collides" : "free"));
}

// What tests/variations says about each object, per variation (0 summer, 1 winter, 2 thaw in winter,
// 3 night): the rock and the stool are `except "winter"` (so not in the thaw either), the snow drift
// `only "winter"`, the lamp `only "night"`; winter lowers the pond's barrier to 0.1 m and grows the tent
// and puts a snow roof on it
static void CheckMapVariation(const MS_Scene *scene, const Things *t, int v)
{
    bool winter = v == 1 || v == 2;
    printf("check: the map in variation %d \"%s\"\n", v, MS_VariationName(scene, v));
    Check(MS_GetVariation(scene) == v, TextFormat("MS_GetVariation: %d", MS_GetVariation(scene)));
    CheckPresent(scene, t->rock, !winter, "the rock (except \"winter\")");
    CheckPresent(scene, t->stool, !winter, "the stool (except \"winter\")");
    CheckPresent(scene, t->drift, winter, "the snow drift (only \"winter\")");
    CheckPresent(scene, t->lamp, v == 3, "the lamp 30:0 (only \"night\")");
    CheckPresent(scene, t->tent, true, "the tent 41:0");
    CheckCollides(scene, PROBE_POND, !winter, "a box at 0.5 m over the pond (its barrier)");
    CheckCollides(scene, PROBE_STOOL, !winter, "a box in the stool");
    CheckCollides(scene, PROBE_TENT, winter, "a box above the summer tent's roof");
}

// Every check needs no frame; the scene is left in the variation it started in, the group and the tent
// following the map
static void CheckScene(MS_Scene *scene, const Things *t, int start)
{
    printf("check: lookups\n");
    Check(MS_VariationCount(scene) == 4, TextFormat("MS_VariationCount: %d", MS_VariationCount(scene)));
    int thawParent = MS_VariationCount(scene) > 2 ? scene->variations[2].parent : -1;      // (another map may have fewer)
    Check(MS_FindVariation(scene, "thaw") == 2 && thawParent == 1,
          TextFormat("\"thaw\" is variation %d, inside %d", MS_FindVariation(scene, "thaw"), thawParent));
    Check(t->camp >= 0 && t->tent >= 0 && t->rock >= 0 && t->stool >= 0 && t->drift >= 0 && t->lamp >= 0,
          TextFormat("found: group camp %d, tent %d, rock %d, stool %d, drift %d, lamp %d", t->camp, t->tent, t->rock,
                     t->stool, t->drift, t->lamp));
    if (failures) return;
    Check(!MS_SetVariation(scene, 7) && MS_LastError()[0], TextFormat("MS_SetVariation(7) refused: %s", MS_LastError()));

    // The map's variations: each one built at the load, so a switch only publishes it
    for (int k = 0; k < MS_VariationCount(scene); k++) {
        int v = (start + 1 + k) % MS_VariationCount(scene);     // ends in the starting one
        MS_CacheStats before = MS_GetCacheStats(scene);
        bool ok = MS_SetVariation(scene, v);
        MS_CacheStats after = MS_GetCacheStats(scene);
        Check(ok && after.variationSwitches == before.variationSwitches + 1 && after.variationRebuilds == before.variationRebuilds,
              TextFormat("MS_SetVariation(%d): a prebuilt switch in %.3f ms (nothing rebuilt)", v,
                         after.variationSwitchMs - before.variationSwitchMs));
        CheckMapVariation(scene, t, v);
    }

    // The map in summer, the camp in winter: its stool gone, its tent grown with a snow roof; the rest
    // of the map stays in summer
    MS_SetVariation(scene, 0);
    printf("check: the map in summer, the group \"camp\" in winter\n");
    MS_CacheStats before = MS_GetCacheStats(scene);
    bool ok = MS_SetGroupVariation(scene, t->camp, 1);
    MS_CacheStats after = MS_GetCacheStats(scene);
    Check(ok && MS_GetGroupVariation(scene, t->camp) == 1 && after.variationRebuilds == before.variationRebuilds + 1,
          TextFormat("MS_SetGroupVariation: rebuilt in %.2f ms", after.variationRebuildMs - before.variationRebuildMs));
    Check(MS_EntityVariation(scene, t->tent) == 1 && MS_EntityVariation(scene, t->rock) == 0,
          TextFormat("shown in: the tent %d (its group's), the rock %d (the map's)", MS_EntityVariation(scene, t->tent),
                     MS_EntityVariation(scene, t->rock)));
    CheckPresent(scene, t->stool, false, "the stool");
    CheckPresent(scene, t->rock, true, "the rock (not in the group)");
    CheckCollides(scene, PROBE_STOOL, false, "a box in the stool");
    CheckCollides(scene, PROBE_TENT, true, "a box above the summer tent's roof");
    CheckCollides(scene, PROBE_POND, true, "a box at 0.5 m over the pond");
    MS_SetGroupVariation(scene, t->camp, MS_VARIATION_FOLLOW);
    Check(MS_GetGroupVariation(scene, t->camp) == MS_VARIATION_FOLLOW && MS_EntityPresent(scene, t->stool),
          "the camp follows the map again: the stool is back");

    // One object: the tent in winter (taller), everything else in summer (no snow roof, the stool there)
    printf("check: the map in summer, the tent in winter\n");
    before = MS_GetCacheStats(scene);
    ok = MS_SetEntityVariation(scene, t->tent, 1);
    after = MS_GetCacheStats(scene);
    Check(ok && MS_GetEntityVariation(scene, t->tent) == 1 && after.variationRebuilds == before.variationRebuilds + 1,
          TextFormat("MS_SetEntityVariation: rebuilt in %.2f ms", after.variationRebuildMs - before.variationRebuildMs));
    CheckPresent(scene, t->stool, true, "the stool (follows the map)");
    CheckCollides(scene, PROBE_TENT, true, "a box above the summer tent's roof (inside the winter tent)");
    CheckCollides(scene, PROBE_STOOL, true, "a box in the stool");

    // A map switch keeps the tent's own variation
    printf("check: the map to night, the tent still in winter\n");
    MS_SetVariation(scene, 3);
    Check(MS_GetVariation(scene) == 3 && MS_EntityVariation(scene, t->tent) == 1,
          TextFormat("the map in %d, the tent shown in %d", MS_GetVariation(scene), MS_EntityVariation(scene, t->tent)));
    CheckPresent(scene, t->lamp, true, "the lamp 30:0");
    CheckCollides(scene, PROBE_TENT, true, "a box above the summer tent's roof");
    MS_SetEntityVariation(scene, t->tent, MS_VARIATION_FOLLOW);
    CheckCollides(scene, PROBE_TENT, false, "the tent follows the map again: a box above its roof");

    MS_SetVariation(scene, start);
    Check(MS_GetVariation(scene) == start, TextFormat("back in the starting variation %d", start));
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
    const char *package = NULL, *variationArg = NULL, *campArg = NULL, *tentArg = NULL;
    float cycle = 0.0f;         // seconds between map switches, 0: only by key
    int view = 0;
    bool check = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--variation") == 0 && i + 1 < argc) variationArg = argv[++i];
        else if (strcmp(argv[i], "--camp") == 0 && i + 1 < argc) campArg = argv[++i];
        else if (strcmp(argv[i], "--tent") == 0 && i + 1 < argc) tentArg = argv[++i];
        else if (strcmp(argv[i], "--cycle") == 0 && i + 1 < argc) cycle = strtof(argv[++i], NULL);
        else if (strcmp(argv[i], "--view") == 0 && i + 1 < argc) view = atoi(argv[++i]) - 1;
        else if (strcmp(argv[i], "--check") == 0) check = true;
        else if (argv[i][0] != '-') package = argv[i];
    }
    if (!package) package = TextFormat("%sscene", GetApplicationDirectory());

    // The peek (no GPU) gives the shadow map size before R3D_Init, and the variations' names
    MS_Scene *peek = MS_Load(package, &(MS_LoadOptions){ .noGpu = true });
    if (!peek) { fprintf(stderr, "%s\n", MS_LastError()); MS_ClearError(); return 1; }
    int start = variationArg ? ParseVariation(peek, variationArg) : START_VARIATION;
    int camp = campArg ? ParseVariation(peek, campArg) : MS_VARIATION_FOLLOW;
    int tent = tentArg ? ParseVariation(peek, tentArg) : MS_VARIATION_FOLLOW;
    if (start < 0 || camp < -1 || tent < -1) { MS_Unload(peek); MS_ClearError(); return 1; }

    // No FLAG_MSAA_4X_HINT: some drivers present a 4x multisampled window black (Intel Gen11, Windows)
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(1280, 720, "variations");
    SetTargetFPS(60);
    MS_SetInitHints(peek);
    MS_Unload(peek);
    R3D_Init(GetScreenWidth(), GetScreenHeight());
    R3D_SetAntiAliasingMode(R3D_ANTI_ALIASING_MODE_FXAA);
    MS_InitRenderer();

    // Every variation is built here (MS_VARIATIONS_PREBUILD, the default): a later map switch draws at once
    MS_Scene *scene = MS_Load(package, &(MS_LoadOptions){ .variation = start });
    if (!scene) { fprintf(stderr, "%s\n", MS_LastError()); MS_ClearError(); return 1; }
    MS_ApplyEnvironment(scene);

    Things things = FindThings(scene);
    printf("variations: %d, the map in %d \"%s\"; group \"%s\" %d, tent %d:0 entity %d\n", MS_VariationCount(scene),
           start, MS_VariationName(scene, start), CAMP_GROUP, things.camp, TENT_KEY, things.tent);
    if (check) CheckScene(scene, &things, start);
    if (things.camp >= 0 && camp != MS_VARIATION_FOLLOW && !MS_SetGroupVariation(scene, things.camp, camp))
        printf("the camp's variation: %s\n", MS_LastError());
    if (things.tent >= 0 && tent != MS_VARIATION_FOLLOW && !MS_SetEntityVariation(scene, things.tent, tent))
        printf("the tent's variation: %s\n", MS_LastError());

    if (view < 0 || view >= scene->viewpointCount) view = 0;
    Camera3D camera = ViewpointCamera(scene, view);
    float sinceSwitch = 0.0f;
    while (!WindowShouldClose()) {
        // The map's next variation: by key, or every --cycle seconds; then its environment, as after the load
        sinceSwitch += GetFrameTime();
        bool timed = cycle > 0.0f && sinceSwitch >= cycle;
        if (IsKeyPressed(KEY_V) || timed) {
            sinceSwitch = timed ? sinceSwitch - cycle : 0.0f;
            if (MS_SetVariation(scene, (MS_GetVariation(scene) + 1) % MS_VariationCount(scene))) MS_ApplyEnvironment(scene);
            else printf("%s\n", MS_LastError());
        }
        // The camp's and the tent's own variation (a one-time rebuild each; the environment stays the map's)
        if (IsKeyPressed(KEY_G) && things.camp >= 0)
            MS_SetGroupVariation(scene, things.camp, NextChoice(scene, MS_GetGroupVariation(scene, things.camp)));
        if (IsKeyPressed(KEY_T) && things.tent >= 0)
            MS_SetEntityVariation(scene, things.tent, NextChoice(scene, MS_GetEntityVariation(scene, things.tent)));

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
            int v = MS_GetVariation(scene);
            DrawText(TextFormat("map: %d %s  |  camp: %s  |  tent: %s (shown in %s)", v, MS_VariationName(scene, v),
                                things.camp >= 0 ? VariationLabel(scene, MS_GetGroupVariation(scene, things.camp)) : "-",
                                things.tent >= 0 ? VariationLabel(scene, MS_GetEntityVariation(scene, things.tent)) : "-",
                                things.tent >= 0 ? MS_VariationName(scene, MS_EntityVariation(scene, things.tent)) : "-"),
                     12, 10, 20, RAYWHITE);
            DrawText(TextFormat("present: rock %s, stool %s, snow drift %s, night lamp %s",
                                MS_EntityPresent(scene, things.rock) ? "yes" : "no", MS_EntityPresent(scene, things.stool) ? "yes" : "no",
                                MS_EntityPresent(scene, things.drift) ? "yes" : "no", MS_EntityPresent(scene, things.lamp) ? "yes" : "no"),
                     12, 36, 18, RAYWHITE);
            DrawText(TextFormat("collides: pond barrier at 0.5 m %s, stool %s, above the summer tent %s",
                                MS_Collides(scene, PROBE_POND) ? "yes" : "no", MS_Collides(scene, PROBE_STOOL) ? "yes" : "no",
                                MS_Collides(scene, PROBE_TENT) ? "yes" : "no"), 12, 60, 18, RAYWHITE);
            DrawText("V map  |  G camp  |  T tent  |  RMB+WASD fly  |  LEFT/RIGHT viewpoints", 12, 84, 18, LIGHTGRAY);
        EndDrawing();
    }

    if (check) printf("check: %s (%d failed)\n", failures ? "FAILED" : "passed", failures);
    MS_Unload(scene);
    MS_ClearError();
    R3D_Close();
    CloseWindow();
    return check && failures ? 1 : 0;
}
