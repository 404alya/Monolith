// phone's own code: the mill turns (behaviour, fixed steps), water, reeds and fireflies move (effects, the effect
// clock). Nothing here reads the wall clock or a random number: the same steps and clock give the same picture.

#include "monolith_scene.h"
#include <raymath.h>
#include <math.h>
#include <stdlib.h>
#include "phone_ids.h"

#define MILL_SPEED  24.0f       // degrees a second

typedef struct { float angle; } Phone;

static bool Init(MS_Scene *scene, void **state)
{
    Phone *p = calloc(1, sizeof(Phone));
    if (!p) return false;
    *state = p;
    // (a group becomes movable at its first pose, a short stall: taken here, while the map loads)
    MS_MakeGroupMovable(scene, MS_FindGroupById(scene, GRP_MILL_6699));
    return true;
}

static void Step(MS_Scene *scene, void *state, float step)
{
    Phone *p = state;
    p->angle = fmodf(p->angle + MILL_SPEED * step, 360.0f);
    int mill = MS_FindGroupById(scene, GRP_MILL_6699);
    if (mill >= 0)
        MS_SetGroupPose(scene, mill, QuaternionFromAxisAngle((Vector3){ 0, 0, 1 }, p->angle * DEG2RAD), Vector3Zero());
}

static void Draw(MS_Scene *scene, void *state, double time)
{
    float t = (float)fmod(time, 3600.0);
    MS_SetMaterialShaderUniform(scene, "shaders/water.glsl", "u_time", &t);
    MS_SetMaterialShaderUniform(scene, "shaders/reeds.glsl", "u_time", &t);
    if (MS_GetVariation(scene) != 1) return;                // 1: "night"
    R3D_ScreenShader *shader = MS_GetScreenShader(scene, "shaders/fireflies.glsl");
    if (!shader) return;
    R3D_SetScreenShaderUniform(shader, "u_time", &t);
    MS_AddScreenShader(scene, R3D_SCREEN_SHADER_STAGE_SCENE, shader);
}

static bool Animated(const MS_Scene *scene, void *state) { return true; }

static void Shutdown(MS_Scene *scene, void *state) { free(state); }

MS_MAP_CODE(phone, .init = Init, .fixed_update = Step, .draw3d = Draw, .animated = Animated, .shutdown = Shutdown);
