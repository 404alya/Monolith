// vision -- the editor's viewing aids for dark maps: a flashlight (L) and night vision (SHIFT+L).
// Neither is part of the map, the runtime or an export; with both off nothing here reaches R3D.
// Reference: docs/code/vision.md
#include "vision.h"
#include <raymath.h>
#include <string.h>

// The night-vision screen shader (R3D's screen-shader language: docs/shaders/screen_shader.md of
// R3D). POST stage: scene-referred HDR colour after bloom, before the output conversion.
//   luminance x gain, + a fill for surfaces (facing the camera, near), in the green tint, vignette.
// Linear depth 65504 is R3D's clear value (the sky, nothing drawn): no fill there.
static const char NV_SHADER[] =
    "uniform float uGain;\n"            // light multiplier
    "uniform float uFill;\n"            // fill at the eye for a surface facing the camera
    "uniform float uFillRange;\n"       // metres: the fill fades to nothing here
    "uniform float uVignette;\n"        // how much darker the corners are
    "uniform vec3 uTint;\n"             // luminance 1 maps to this colour
    "\n"
    "void fragment() {\n"
    "    vec3 c = FetchColor(PIXCOORD).rgb;\n"
    "    float lum = dot(c, vec3(0.2126, 0.7152, 0.0722)) * uGain;\n"
    "    float z = FetchDepth(PIXCOORD);\n"
    "    if (z < 60000.0) {\n"
    "        vec3 p = FetchPosition(PIXCOORD);\n"
    "        vec3 n = FetchNormal(PIXCOORD);\n"
    "        float d = length(p);\n"
    "        float facing = d > 0.0 ? max(dot(n, -p / d), 0.0) : 1.0;\n"
    "        float fade = 1.0 - smoothstep(0.0, uFillRange, d);\n"
    "        lum += uFill * (0.35 + 0.65 * facing) * fade;\n"
    "    }\n"
    "    vec2 q = TEXCOORD - vec2(0.5);\n"
    "    q.x *= RESOLUTION.x / RESOLUTION.y;\n"   // (not ASPECT: R3D's screen.frag reads uFrame.aspect, which doesn't exist)
    "    float vig = 1.0 - uVignette * smoothstep(0.35, 1.0, length(q));\n"
    "    COLOR = vec4(uTint * (lum * vig), 1.0);\n"
    "}\n";

const char *VisionShaderSource(void) { return NV_SHADER; }

void VisionInit(Vision *v)
{
    memset(v, 0, sizeof(*v));
    v->flashRange = VISION_FLASH_RANGE;
    v->flashInner = VISION_FLASH_INNER;
    v->flashOuter = VISION_FLASH_OUTER;
    v->flashEnergy = VISION_FLASH_ENERGY;
    v->flashFog = VISION_FLASH_FOG;
    v->flashColor = (Color){ VISION_FLASH_COLOR_R, VISION_FLASH_COLOR_G, VISION_FLASH_COLOR_B, 255 };
    v->flashRight = VISION_FLASH_RIGHT;
    v->flashDown = VISION_FLASH_DOWN;
    v->nvGain = VISION_NV_GAIN;
    v->nvFill = VISION_NV_FILL;
    v->nvFillRange = VISION_NV_FILL_RANGE;
    v->nvVignette = VISION_NV_VIGNETTE;
    v->nvTint = (Vector3){ VISION_NV_TINT_R, VISION_NV_TINT_G, VISION_NV_TINT_B };
}

// The flashlight's shadow map, the first time it is needed. False: R3D refused (flashlight off)
static bool LoadFlashShadow(Vision *v)
{
    if (v->shadowLoaded) return true;
    v->shadow = R3D_LoadShadowMap(R3D_LIGHT_SPOT);
    if (!R3D_IsShadowMapValid(v->shadow)) {
        TraceLog(LOG_WARNING, "monolith: flashlight: no spot shadow map; flashlight off");
        v->flashlight = false;
        return false;
    }
    v->shadowLoaded = true;
    v->pushed = false;
    return true;
}

// The night-vision shader and its uniforms, the first time it is needed. False: it didn't compile
static bool LoadNvShader(Vision *v)
{
    if (v->shader) return true;
    v->shader = R3D_LoadScreenShaderFromMemory(NV_SHADER);
    if (!v->shader) {
        TraceLog(LOG_WARNING, "monolith: night vision: the screen shader didn't load; night vision off");
        v->nightVision = false;
        return false;
    }
    R3D_SetScreenShaderUniform(v->shader, "uGain", &v->nvGain);
    R3D_SetScreenShaderUniform(v->shader, "uFill", &v->nvFill);
    R3D_SetScreenShaderUniform(v->shader, "uFillRange", &v->nvFillRange);
    R3D_SetScreenShaderUniform(v->shader, "uVignette", &v->nvVignette);
    R3D_SetScreenShaderUniform(v->shader, "uTint", &v->nvTint);
    return true;
}

bool VisionLoad(Vision *v)
{
    bool ok = true;
    if (v->flashlight) ok = LoadFlashShadow(v) && ok;
    if (v->nightVision) ok = LoadNvShader(v) && ok;
    v->chainSet = false;        // (a new R3D has an empty chain)
    v->pushed = false;
    return ok;
}

void VisionUnload(Vision *v)
{
    if (v->chainSet) R3D_SetScreenShaderChain(R3D_SCREEN_SHADER_STAGE_POST, NULL, 0);
    v->chainSet = false;
    if (v->shader) R3D_UnloadScreenShader(v->shader);
    v->shader = NULL;
    if (v->shadowLoaded) R3D_UnloadShadowMap(v->shadow);
    v->shadowLoaded = false;
    v->pushed = false;
}

void VisionSceneChanged(Vision *v) { v->pushed = false; }

void VisionApply(Vision *v, bool on, bool bufferView)
{
    bool want = on && v->nightVision && !bufferView && LoadNvShader(v);
    if (want == v->chainSet) return;
    if (want) R3D_SetScreenShaderChain(R3D_SCREEN_SHADER_STAGE_POST, &v->shader, 1);
    else R3D_SetScreenShaderChain(R3D_SCREEN_SHADER_STAGE_POST, NULL, 0);
    v->chainSet = want;
}

void VisionPushLights(Vision *v, Camera3D camera, unsigned int sceneVersion)
{
    if (!v->flashlight || !LoadFlashShadow(v)) return;
    Vector3 forward = Vector3Normalize(Vector3Subtract(camera.target, camera.position));
    Vector3 right = Vector3Normalize(Vector3CrossProduct(forward, camera.up));
    Vector3 up = Vector3CrossProduct(right, forward);
    Vector3 pos = Vector3Add(camera.position, Vector3Add(Vector3Scale(right, v->flashRight), Vector3Scale(up, -v->flashDown)));

    R3D_Light L = R3D_CreateSpotLight(pos, forward, v->flashRange, v->flashColor, v->flashEnergy);
    L.innerCutOff = v->flashInner;
    L.outerCutOff = v->flashOuter;
    L.fogEnergy = v->flashFog;

    // The shadow map again only when what it sees may have changed (bytewise: a false "changed" only
    // costs one draw)
    bool update = !v->pushed || sceneVersion != v->lastVersion || memcmp(&camera, &v->lastCamera, sizeof(camera)) != 0;
    R3D_PushLightEx(L, v->shadow, update);
    v->pushed = true;
    v->lastCamera = camera;
    v->lastVersion = sceneVersion;
}

void VisionKeyFill(const Vision *v, VisionKey *k)
{
    memset(k, 0, sizeof(*k));
    k->flashlight = v->flashlight;
    k->nightVision = v->nightVision;
    if (v->flashlight) {
        float f[7] = { v->flashRange, v->flashInner, v->flashOuter, v->flashEnergy, v->flashFog, v->flashRight, v->flashDown };
        memcpy(k->flash, f, sizeof(f));
        k->flashColor[0] = v->flashColor.r;
        k->flashColor[1] = v->flashColor.g;
        k->flashColor[2] = v->flashColor.b;
        k->flashColor[3] = v->flashColor.a;
    }
    if (v->nightVision) {
        float n[7] = { v->nvGain, v->nvFill, v->nvFillRange, v->nvVignette, v->nvTint.x, v->nvTint.y, v->nvTint.z };
        memcpy(k->nv, n, sizeof(n));
    }
}
