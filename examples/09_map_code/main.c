// 09_map_code -- a game that runs a map's own code
//
// A package can hold C code (gate/runtime/map.c): what moves in the map, its effects, its text. The game
// compiles that file with its own, gives it to the scene with one call, and calls it at two places a frame.
// The same file runs in monolith's editor and in an exported viewer. See README.md and docs/map-code.md.
//
//   map_code [package] [--view <n>] [--time <s>] [--own-steps] [--check]
//     package          default: gate/ next to the executable
//     --view <n>       start at viewpoint n (1-based)
//     --time <s>       the effects' clock stands at this time (repeatable pictures)
//     --own-steps      the game drives the steps itself, as one with a fixed loop of its own does
//     --check          the self-check (printed): the same steps and poses at any frame rate, a long stall,
//                      a game that drives the steps itself, pause; exit status 1 when one fails
//   Interactive: E turns the gate, right mouse + WASD/QE fly, LEFT/RIGHT viewpoints, V variation, P pause.

#include "monolith_scene.h"
#include "gate/runtime/gate_ids.h"
#include <raymath.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The entry point MS_MAP_CODE(gate, ...) defines in gate/runtime/map.c
const MS_MapCode *MS_MapCode_gate(void);

// ======================================================================================
// The self-check (--check)
// ======================================================================================

static int failures;

static void Check(bool ok, const char *what)
{
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

// Code that counts its calls and moves the lift in a way any missed or doubled step shows
typedef struct {
    int steps, updates, changes;
    float height;               // the lift's, after the last step
    bool inBetween;             // a step saw another pose than the last step's
    float nudge;                // set by the check: `update` lifts the platform this much for one picture
} Probe;

static Probe probe;

static int LiftUnit(const MS_Scene *scene)
{
    return MS_FindMovable(scene, MS_FindEntity(scene, (MS_EntityId){ LINE_LIFT_FD72, 0 }));
}

// (0 on a map without the lift: the check below says so)
static float LiftHeight(const MS_Scene *scene)
{
    int unit = LiftUnit(scene);
    return unit >= 0 ? scene->movables[unit].translation.y : 0.0f;
}

static bool ProbeInit(MS_Scene *scene, void **state)
{
    (void)scene;
    probe = (Probe){ 0 };
    *state = &probe;
    return true;
}

static void ProbeChanged(MS_Scene *scene, void *state)
{
    (void)scene;
    ((Probe *)state)->changes++;
}

static void ProbeStep(MS_Scene *scene, void *state, float step)
{
    Probe *p = state;
    if (p->steps > 0 && LiftHeight(scene) != p->height) p->inBetween = true;
    p->steps++;
    p->height = p->height * 0.99f + step * (float)(p->steps % 7);
    MS_SetMovablePose(scene, LiftUnit(scene), QuaternionIdentity(), (Vector3){ 0, p->height, 0 });
}

static void ProbeUpdate(MS_Scene *scene, void *state, float dt, float alpha)
{
    (void)dt;
    (void)alpha;
    Probe *p = state;
    p->updates++;
    if (p->nudge > 0.0f)
        MS_SetMovablePose(scene, LiftUnit(scene), QuaternionIdentity(), (Vector3){ 0, LiftHeight(scene) + p->nudge, 0 });
}

MS_MAP_CODE(probe, .init = ProbeInit, .changed = ProbeChanged, .fixed_update = ProbeStep, .update = ProbeUpdate);

// Attaches the probe and runs `seconds` of it in frames of dt (0: frames of uneven lengths)
static void Run(MS_Scene *scene, float seconds, float dt)
{
    static const float UNEVEN[] = { 0.004f, 0.021f, 0.011f, 0.034f, 0.0165f, 0.0061f, 0.05f };
    MS_AttachMapCode(scene, MS_MapCode_probe());
    double left = seconds;
    for (int i = 0; left > 1e-6; i++) {
        double d = dt > 0.0f ? dt : UNEVEN[i % 7];
        if (d > left) d = left;
        MS_UpdateMapCode(scene, (float)d);
        left -= d;
    }
}

static void CheckCode(MS_Scene *scene)
{
    printf("check: ids\n");
    int gate = MS_FindGroupById(scene, GRP_GATE_FD72);
    Check(gate >= 0 && strcmp(scene->groupRecords[gate].name, "gate") == 0, "GRP_GATE_FD72 finds the group \"gate\"");
    Check(LiftUnit(scene) >= 0, "LINE_LIFT_FD72 finds the lift's line, which is movable");

    printf("check: the same steps at any frame rate\n");
    static const struct { const char *name; float dt; } RATES[] = {
        { "30 fps", 1.0f / 30 }, { "60 fps", 1.0f / 60 }, { "144 fps", 1.0f / 144 }, { "uneven frames", 0.0f }, { "1000 fps", 0.001f },
    };
    float height = 0.0f;
    for (int i = 0; i < 5; i++) {
        Run(scene, 10.0f, RATES[i].dt);
        if (i == 0) height = probe.height;
        Check(probe.steps == 600 && probe.height == height && !probe.inBetween,
              TextFormat("10 s at %s: %d steps, the lift at %.6f, %s", RATES[i].name, probe.steps, probe.height,
                         probe.inBetween ? "a step saw a pose between two steps" : "every step saw the last step's pose"));
    }

    printf("check: a stall, a pause\n");
    MS_UpdateMapCode(scene, 3.0f);
    Check(probe.steps == 605, TextFormat("a frame of 3 s: %d steps (at most 5)", probe.steps - 600));
    MS_UpdateMapCode(scene, 0.0f);
    Check(probe.steps == 605, "the rest of its time is dropped");
    int updates = probe.updates;
    MS_PauseMapCode(scene, true);
    double clock = MS_EffectTime(scene);
    MS_UpdateMapCode(scene, 0.5f);
    WaitTime(0.02);
    Check(probe.steps == 605 && probe.updates == updates && MS_EffectTime(scene) == clock, "paused: no step, no update, the clock stands");
    MS_PauseMapCode(scene, false);
    Check(MS_EffectTime(scene) - clock < 0.01, "going on: the clock goes on from there");
    MS_SetEffectTime(scene, 12.5);
    Check(MS_EffectTime(scene) == 12.5, "the clock held at 12.5 s");
    MS_SetEffectTime(scene, -1.0);

    printf("check: poses between two steps\n");
    Run(scene, 2.0f, 1.0f / 60);
    float before = probe.height;
    MS_UpdateMapCode(scene, 1.0f / 60 + 1.0f / 120);
    float half = LiftHeight(scene), expect = before + (probe.height - before) * 0.5f;
    Check(fabsf(half - expect) < 1e-3f, TextFormat("half a step on: %.5f, half way from %.5f to %.5f", half, before, probe.height));
    probe.nudge = 1.0f;
    MS_UpdateMapCode(scene, 0.0f);
    Check(fabsf(LiftHeight(scene) - half - 1.0f) < 1e-3f, "a pose of `update` is drawn");
    probe.nudge = 0.0f;
    MS_UpdateMapCode(scene, 1.0f / 60);
    Check(!probe.inBetween, "and is gone before the next step");
    MS_SetMovablePose(scene, LiftUnit(scene), QuaternionIdentity(), (Vector3){ 0, 5, 0 });
    MS_UpdateMapCode(scene, 0.0f);
    Check(LiftHeight(scene) == 5.0f, "a pose the game sets counts at once");

    printf("check: a game that drives the steps itself\n");
    MS_AttachMapCode(scene, MS_MapCode_probe());
    for (int i = 0; i < 600; i++) {
        MS_StepMapCode(scene);
        if (i % 3 == 0) MS_FrameMapCode(scene, 0.05f, 0.4f);
    }
    MS_UpdateMapCode(scene, 1.0f);
    Check(probe.steps == 600 && probe.height == height && !probe.inBetween && probe.updates == 200,
          TextFormat("600 steps, 200 frames: %d steps, %d updates, the lift at %.6f", probe.steps, probe.updates, probe.height));

    printf("check: changes of the scene\n");
    Run(scene, 1.0f, 1.0f / 60);
    Check(probe.changes == 1, TextFormat("60 steps that move the lift: `changed` called %d time(s), after init", probe.changes));
    for (int v = 1; v >= 0; v--) {
        int changes = probe.changes;
        MS_SetVariation(scene, v);
        MS_UpdateMapCode(scene, 0.0f);
        Check(probe.changes == changes + 1, TextFormat("variation %d: `changed` called %d time(s)", v, probe.changes - changes));
    }
    float at = probe.height;
    MS_UpdateMapCode(scene, 1.0f / 60);
    Check(!probe.inBetween || at != probe.height, "the steps go on after it");

    MS_DetachMapCode(scene);
    Check(!MS_MapCodeAnimated(scene), "detached");
    MS_SetMovablePose(scene, LiftUnit(scene), QuaternionIdentity(), Vector3Zero());
}

// ======================================================================================

static Camera3D ViewpointCamera(const MS_Scene *scene, int view)
{
    const MS_Viewpoint *v = &scene->viewpoints[view];
    return (Camera3D){ .position = v->eye, .target = v->target, .up = { 0, 1, 0 }, .fovy = 70.0f, .projection = CAMERA_PERSPECTIVE };
}

int main(int argc, char **argv)
{
    const char *package = NULL;
    int view = 0;
    double held = -1.0;
    bool check = false, ownSteps = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--view") == 0 && i + 1 < argc) view = atoi(argv[++i]) - 1;
        else if (strcmp(argv[i], "--time") == 0 && i + 1 < argc) held = atof(argv[++i]);
        else if (strcmp(argv[i], "--own-steps") == 0) ownSteps = true;
        else if (strcmp(argv[i], "--check") == 0) check = true;
        else package = argv[i];
    }
    if (!package) package = TextFormat("%sgate", GetApplicationDirectory());

    MS_Scene *scene = MS_Load(package, &(MS_LoadOptions){ .noGpu = true });
    if (!scene) { fprintf(stderr, "%s\n", MS_LastError()); MS_ClearError(); return 1; }
    // No FLAG_MSAA_4X_HINT: some drivers present a 4x multisampled window black (Intel Gen11, Windows)
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(1280, 720, "map code");
    SetTargetFPS(60);
    MS_SetInitHints(scene);
    R3D_Init(GetScreenWidth(), GetScreenHeight());
    R3D_SetAntiAliasingMode(R3D_ANTI_ALIASING_MODE_FXAA);
    MS_InitRenderer();
    if (!MS_Upload(scene, NULL)) { fprintf(stderr, "%s\n", MS_LastError()); MS_Unload(scene); MS_ClearError(); return 1; }
    MS_ApplyEnvironment(scene);

    if (check) CheckCode(scene);

    // The map's code: from here on the scene calls it, and MS_Unload ends it
    if (!MS_AttachMapCode(scene, MS_MapCode_gate())) fprintf(stderr, "%s\n", MS_LastError());
    MS_SetEffectTime(scene, held);

    if (view < 0 || view >= scene->viewpointCount) view = 0;
    Camera3D camera = ViewpointCamera(scene, view);
    bool paused = false;
    const float step = 1.0f / 60.0f;
    float sum = 0.0f;                       // --own-steps: the game's time for its next step
    while (!WindowShouldClose()) {
        float dt = GetFrameTime();
        int turn = IsKeyPressed(KEY_RIGHT) - IsKeyPressed(KEY_LEFT);
        if (turn) {
            view = (view + turn + scene->viewpointCount) % scene->viewpointCount;
            camera = ViewpointCamera(scene, view);
        }
        if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) UpdateCamera(&camera, CAMERA_FREE);
        if (IsKeyPressed(KEY_V) && MS_SetVariation(scene, (MS_GetVariation(scene) + 1) % MS_VariationCount(scene)))
            MS_ApplyEnvironment(scene);
        if (IsKeyPressed(KEY_P)) { paused = !paused; MS_PauseMapCode(scene, paused); }
        if (IsWindowResized()) MS_ApplyRenderResolution(scene, GetScreenWidth(), GetScreenHeight());

        // Once a frame, before the scene is drawn: the map's steps that are due, then its update
        if (!ownSteps) MS_UpdateMapCode(scene, dt);
        else {
            // (a game with a fixed loop: its own physics would run in here too)
            sum = fminf(sum + dt, 5.0f * step);
            for (; sum >= step; sum -= step) MS_StepMapCode(scene);
            MS_FrameMapCode(scene, dt, sum / step);
        }

        BeginDrawing();
            ClearBackground(BLACK);
            MS_Draw(scene, camera, (RenderTexture){ 0 });
            MS_DrawMapCode2D(scene);        // the map's own text
            DrawText("RMB+WASD fly  |  LEFT/RIGHT viewpoints  |  V variation  |  P pause", 12, 10, 18, RAYWHITE);
        EndDrawing();
    }

    if (check) printf("check: %s (%d failed)\n", failures ? "FAILED" : "passed", failures);
    MS_Unload(scene);
    MS_ClearError();
    R3D_Close();
    CloseWindow();
    return check && failures ? 1 : 0;
}
