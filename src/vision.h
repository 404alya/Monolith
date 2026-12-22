// vision -- the editor's viewing aids for dark maps: a flashlight and night vision
//
// Both belong to the viewer, the way the 1-6 effect toggles and the F4 buffer views do: they are
// not part of the map, the runtime, an export, the settings file or a request bundle, and both
// are off at start. With both off nothing of this module reaches R3D (no light, no screen shader,
// no shadow map, no GPU object loaded), so every map renders exactly as without it.
//   - Flashlight (L, --flashlight): a small warm spot light from the camera, pointing where the
//     camera looks, with its own spot shadow map so it doesn't light the room behind a wall.
//     The shadow map is drawn again only on frames the camera (or the scene) changed.
//   - Night vision (SHIFT+L, --night-vision): an R3D screen shader in the POST stage (HDR,
//     before the output conversion) that amplifies the light there is, adds a faint fill from
//     the depth and normal buffers so unlit places still show their shapes, maps the result to
//     one luminance in a green phosphor tint and darkens the edges. No grain or flicker: the
//     image depends only on the frame, so frame reuse and shots stay exact.
// Reference: docs/code/vision.md
#ifndef MONOLITH_VISION_H
#define MONOLITH_VISION_H

#include <r3d/r3d.h>
#include <stdbool.h>

// #region Defaults (the developer's to tune: docs/code/vision.md, "Defaults")

// Flashlight: a small cone that lights a dark room within a few metres without washing out a lit one
#define VISION_FLASH_RANGE      11.0f   // metres: the light ends here (R3D's range)
#define VISION_FLASH_INNER      12.0f   // degrees: full brightness inside this half-angle
#define VISION_FLASH_OUTER      22.0f   // degrees: fades to nothing at this half-angle
#define VISION_FLASH_ENERGY     2.5f    // R3D energy, in the range of the maps' own lamps (1.5 - 3)
#define VISION_FLASH_COLOR_R    255     // warm white
#define VISION_FLASH_COLOR_G    236
#define VISION_FLASH_COLOR_B    212
#define VISION_FLASH_RIGHT      0.15f   // metres right of the eye (the hot spot isn't on the crosshair)
#define VISION_FLASH_DOWN       0.12f   // metres below the eye
#define VISION_FLASH_FOG        0.0f    // fogEnergy: no beam in volumetric fog (no extra fog cost)

// Night vision: amplify, fill, tint, vignette
#define VISION_NV_GAIN          12.0f   // light multiplier (about 3.5 stops) before the output conversion
#define VISION_NV_FILL          0.10f  // HDR fill added to a surface facing the camera at the eye
#define VISION_NV_FILL_RANGE    25.0f   // metres: the fill fades to nothing at this distance
#define VISION_NV_TINT_R        0.25f   // the phosphor green (linear; luminance 1 maps to this)
#define VISION_NV_TINT_G        1.0f
#define VISION_NV_TINT_B        0.30f
#define VISION_NV_VIGNETTE      0.35f   // how much darker the corners are (0: none)

// #endregion

// The aids' state and their parameters (VisionInit sets the defaults above), and the R3D objects
// they need, loaded the first time an aid is turned on (VisionUnload frees them; VisionLoad loads
// them again after R3D_Init for an aid that is on)
typedef struct {
    bool flashlight, nightVision;   // the keys / flags; both false at start

    // Flashlight parameters
    float flashRange, flashInner, flashOuter, flashEnergy, flashFog;
    Color flashColor;
    float flashRight, flashDown;    // the light's offset from the eye, metres

    // Night vision parameters (the shader's uniforms)
    float nvGain, nvFill, nvFillRange, nvVignette;
    Vector3 nvTint;

    // R3D objects and their bookkeeping (not parameters: never in the frame key)
    R3D_ShadowMap shadow;           // the flashlight's spot shadow map (valid once loaded)
    bool shadowLoaded;
    R3D_ScreenShader *shader;       // night vision (NULL until first needed)
    bool chainSet;                  // the POST stage holds the shader now
    bool pushed;                    // the flashlight was pushed at least once since the map was loaded
    Camera3D lastCamera;            // the camera and scene version the shadow map was drawn for
    unsigned int lastVersion;
} Vision;

// The parts of the state that change the image, for the frame-reuse key (main.c FrameKey).
// Filled completely (padding too) by VisionKeyFill: all zero while both aids are off.
typedef struct {
    bool flashlight, nightVision;
    float flash[7];         // range, inner, outer, energy, fog, right, down (zero while off)
    unsigned char flashColor[4];
    float nv[7];            // gain, fill, fillRange, vignette, tint r g b (zero while off)
} VisionKey;

// Both off, the default parameters; no R3D object
void VisionInit(Vision *v);

// After R3D_Init (the start, and every RestartRenderer): loads what an aid that is on needs and sets
// the screen-shader chain (VisionApply). Returns false (and turns that aid off) if R3D refused an
// object; why is in the log.
bool VisionLoad(Vision *v);

// Before R3D_Close (every RestartRenderer, and at exit): clears the chain, frees the shader and the
// shadow map. The state (on / off, parameters) stays.
void VisionUnload(Vision *v);

// Call after the map is loaded again (hot reload, restart): the flashlight's shadow is drawn anew
void VisionSceneChanged(Vision *v);

// Sets the POST stage's chain to the night-vision shader while it is on and `bufferView` is false
// (an F4 buffer view stays exact), and clears it otherwise. Loads the shader the first time. Cheap
// when nothing changed: call it before every R3D frame. `on` false: the chain cleared whatever the
// state (renders that must show the map as it is: request images, snips).
void VisionApply(Vision *v, bool on, bool bufferView);

// Inside the R3D frame (R3D_Begin .. R3D_End), after MS_PushLights: pushes the flashlight while it is
// on, at the camera, with its shadow map drawn again when the camera or `sceneVersion` changed
// since the last push. Nothing while it is off.
void VisionPushLights(Vision *v, Camera3D camera, unsigned int sceneVersion);

// The frame-reuse key's part (every byte set)
void VisionKeyFill(const Vision *v, VisionKey *k);

// The night-vision shader's source (for the shader checks: build/tools or glslangValidator)
const char *VisionShaderSource(void);

#endif
