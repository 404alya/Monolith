// The gate map's own code: the gate opens and closes, the lift goes up and down, a band of light crosses the
// picture. The same file runs in a game, in an exported viewer and in the editor.
//
// Init          once: make the state
// Step          behaviour, in steps of the same length whatever the frame rate
// Update        once a frame: input
// Draw          effects, inside the frame that draws the scene
// DrawText2D    text on top of it

#include "monolith_scene.h"
#include <raymath.h>
#include <math.h>
#include <stdlib.h>
#include "gate_ids.h"

#define OPEN_DEG     100.0f     // how far the gate opens
#define TURN_SPEED   80.0f      // degrees a second
#define WAIT         1.5f       // seconds it stays open or closed
#define LIFT_HEIGHT  1.8f       // metres
#define LIFT_PERIOD  6.0f       // seconds up and down again
#define SIGNAL       0.25f      // strength of the band of light

typedef struct {
    float angle, wait;          // the gate: degrees, seconds until it turns again
    bool opening;
    bool use;                   // E was pressed: seen by the next step
    float lift;                 // seconds into the lift's round
} Gate;

static bool Init(MS_Scene *scene, void **state)
{
    Gate *g = calloc(1, sizeof(Gate));
    if (!g) return false;
    g->wait = WAIT;
    *state = g;
    // (the gate's group becomes movable at its first pose, a short stall: taken here, while the map loads)
    MS_MakeGroupMovable(scene, MS_FindGroupById(scene, GRP_GATE_FD72));
    return true;
}

static void Step(MS_Scene *scene, void *state, float step)
{
    Gate *g = state;

    // The gate: waits, then turns to the other side; E turns it at once
    g->wait -= step;
    if (g->use || g->wait <= 0.0f) {
        g->opening = !g->opening;
        g->wait = WAIT + OPEN_DEG / TURN_SPEED;
        g->use = false;
    }
    g->angle = Clamp(g->angle + (g->opening ? TURN_SPEED : -TURN_SPEED) * step, 0.0f, OPEN_DEG);
    int gate = MS_FindGroupById(scene, GRP_GATE_FD72);
    if (gate >= 0)
        MS_SetGroupPose(scene, gate, QuaternionFromAxisAngle((Vector3){ 0, 1, 0 }, g->angle * DEG2RAD), Vector3Zero());

    // The lift
    g->lift = fmodf(g->lift + step, LIFT_PERIOD);
    int lift = MS_FindMovable(scene, MS_FindEntity(scene, (MS_EntityId){ LINE_LIFT_FD72, 0 }));
    float up = 0.5f - 0.5f * cosf(g->lift / LIFT_PERIOD * 2.0f * PI);
    if (lift >= 0) MS_SetMovablePose(scene, lift, QuaternionIdentity(), (Vector3){ 0, up * LIFT_HEIGHT, 0 });
}

// A key press lasts a whole frame, in which there may be two steps or none: it is kept for the next step
static void Update(MS_Scene *scene, void *state, float dt, float alpha)
{
    Gate *g = state;
    if (IsKeyPressed(KEY_E)) g->use = true;
}

static void Draw(MS_Scene *scene, void *state, double time)
{
    R3D_ScreenShader *shader = MS_GetScreenShader(scene, "shaders/signal.glsl");
    if (!shader || MS_GetRenderSettings(scene).effectDetail < 2) return;
    float t = (float)fmod(time, 3600.0), strength = SIGNAL;
    R3D_SetScreenShaderUniform(shader, "u_time", &t);
    R3D_SetScreenShaderUniform(shader, "u_strength", &strength);
    MS_AddScreenShader(scene, R3D_SCREEN_SHADER_STAGE_SCENE, shader);
}

static void DrawText2D(MS_Scene *scene, void *state)
{
    DrawText("E: the gate", 12, GetScreenHeight() - 30, 18, RAYWHITE);
}

static bool Animated(const MS_Scene *scene, void *state) { return true; }

static void Shutdown(MS_Scene *scene, void *state) { free(state); }

MS_MAP_CODE(gate, .init = Init, .fixed_update = Step, .update = Update, .draw3d = Draw, .draw2d = DrawText2D,
            .animated = Animated, .shutdown = Shutdown);
