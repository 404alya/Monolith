# vision.c: the flashlight and night vision

Two viewing aids for looking around dark maps in the editor (`src/vision.c`, `vision.h`). They
belong to the viewer, as the 1–6 effect toggles and the F4 buffer views do: no map line, no
runtime or export code, no settings-file key and nothing in a request bundle knows about them.
Both are off at start.

| Aid | Key | Flag | What it does |
|---|---|---|---|
| Flashlight | **L** | `--flashlight` | A small warm spot light from the camera, pointing where it looks, with its own shadow map |
| Night vision | **SHIFT+L** | `--night-vision` | A green, monochrome view: the light amplified, plus a faint fill so unlit places show their shapes |

**Off changes nothing.** With both off the module pushes no light, sets no screen shader and
loads no R3D object (the shadow map and the shader are loaded the first time an aid is turned
on), so every map renders exactly as without it and its box list is untouched.

## Design

### The flashlight

An `R3D_LIGHT_SPOT` built each frame from the camera: its position is the eye moved
`VISION_FLASH_RIGHT` to the right and `VISION_FLASH_DOWN` down (so the hot spot isn't exactly the
crosshair), its direction the camera's forward. It is pushed by `VisionPushLights` inside the R3D
frame, after `MS_PushLights` (`DrawScene` in `main.c`), with `R3D_PushLightEx` and a spot shadow map
of its own (`R3D_LoadShadowMap(R3D_LIGHT_SPOT)`, R3D's spot size hint, as the maps' spot lights use
it), so it doesn't light the room behind a wall. `fogEnergy` is 0: no beam in volumetric fog.

The shadow map is drawn again only when the camera (bytewise) or the scene's `version` changed
since the last push, or after the map was loaded again (`VisionSceneChanged`, called from
`ApplyEnvironment`, which every reload and restart runs). A still camera never redraws it; frame
reuse covers the still frames anyway.

### Night vision

An R3D screen shader made from memory (`R3D_LoadScreenShaderFromMemory`, source:
`VisionShaderSource()`), in the **POST** stage, added to each frame with `MS_AddScreenShader`, after those of the map's own code: it runs after bloom, on scene-referred HDR colour,
before R3D's output pass (exposure, tonemapping, gamma). So the gain amplifies light before the
tonemapper compresses it, as a real image intensifier would, instead of stretching 8-bit display
values. (The SCENE stage would feed bloom with the amplified image; OUTPUT and FINAL get LDR
colour.) Per pixel it:

1. takes the luminance of the colour and multiplies it by `VISION_NV_GAIN`;
2. adds the fill: for a surface (linear depth below R3D's clear value, 65504), `VISION_NV_FILL` ×
   (0.35 + 0.65 × how much it faces the camera, from `uNormalTex`) × a fade to nothing at
   `VISION_NV_FILL_RANGE` metres (from `uDepthTex`); the sky gets none;
3. writes that luminance in the green tint (`VISION_NV_TINT_*`) and darkens the edges
   (`VISION_NV_VIGNETTE`).

No grain, no flicker and no `TIME` / `FRAME_INDEX`: the image depends only on the frame, so frame
reuse and shots stay exact. A POST-stage shader turns off R3D's fused bloom composite (patch 10;
bloom then costs its own composite pass) while night vision is on.

### Where each call goes (`main.c`)

| Call | Where |
|---|---|
| `VisionInit` | with the other state, before the flags are read (`--flashlight`, `--night-vision` set the two bools) |
| `VisionLoad` | after the first `MS_Load` (R3D is up), and in `RestartRenderer` after `R3D_Init` / `MS_Load` |
| `VisionUnload` | in `RestartRenderer` before `R3D_Close`, and before the final `R3D_Close` |
| `VisionSceneChanged` | in `ApplyEnvironment` (every load, hot reload, restart and toggle runs it) |
| `VisionApply` + `VisionPushLights` | in `DrawScene`, which takes the `Vision` to draw with: the main view's frames pass it, request images (`Submit`), 3D snips and the eyedropper's scripted read pass `NULL` (the map as it is) |
| `VisionKeyFill` | in `MakeFrameKey`: a new field `vision` of `FrameKey` |
| keys | next to the 1–6 toggles |

### How it fits with the rest

- **The 1–6 toggles** are independent: night vision amplifies whatever the toggles leave (sun off
  and night vision is a quick look at a sunlit map's shapes).
- **F4 buffer views:** night vision is not drawn while a buffer view is shown (`VisionApply` clears
  the chain when `R3D_GetOutputMode()` isn't the scene), so the buffers stay exact, and it comes
  back with the scene view. The flashlight is a light, so the lighting buffers show it.
- **Draw mode** has the same camera as spectator mode, so both aids keep working there; their keys
  don't (draw mode's **L** is its line tool). Neither do they in **edit mode** (its **L** turns the
  gizmo's axes, also with SHIFT), in snip mode's pen (**L**: the line pen), while typing, in a panel,
  or during a grab / rotate / scale.
- **Request images and snips** are rendered without either aid: a request shows the map as it is.
- **The view-only build** has both (they edit nothing).
- **Hot reload and renderer restart** keep both on: `RestartRenderer` unloads the R3D objects before
  `R3D_Close` and loads them again after; a reload redraws the flashlight's shadow.

## Defaults

Constants at the top of `vision.h`; each is the developer's to tune from the on / off shots.

| Constant | Value | Why |
|---|---|---|
| `VISION_FLASH_RANGE` | 11 m | "a few metres": a room, not the far end of a hall |
| `VISION_FLASH_INNER` / `OUTER` | 12° / 22° | a small cone: a spot on what you look at, not the whole view |
| `VISION_FLASH_ENERGY` | 2.5 | the range of the maps' own lamps (1.5–3): reads in a dark room, doesn't wash out a lit one |
| `VISION_FLASH_COLOR_*` | 255 236 212 | warm white |
| `VISION_FLASH_RIGHT` / `DOWN` | 0.15 / 0.12 m | the hot spot slightly off the crosshair |
| `VISION_FLASH_FOG` | 0 | no beam in volumetric fog (and no fog cost); one constant to change for a beam |
| `VISION_NV_GAIN` | 12 | about 3.5 stops |
| `VISION_NV_FILL` / `FILL_RANGE` | 0.10 / 25 m | shapes visible in a place no light reaches, fading with distance |
| `VISION_NV_TINT_*` | 0.25 1.0 0.30 | phosphor green |
| `VISION_NV_VIGNETTE` | 0.35 | edges slightly darker |
