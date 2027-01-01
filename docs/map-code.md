# Map code

The short page: [docs-simple/map-code.md](../docs-simple/map-code.md).

A map package can carry C code of its own: behaviour (doors, platforms, triggers) and effects (rain, snow, heat haze). The same code runs without edits in the exported viewer, in a game on the scene runtime, and in the editor. The rain of two maps is made this way (§10); a small game with a gate and a lift is `examples/09_map_code`.

Two folders are called `runtime/`. In this document **the package's `runtime/`** is `maps/<name>/runtime/` (a map's own code), and **the scene runtime** is the repo's `runtime/monolith_scene.c/.h`.

## 1. The files

| File | What |
|---|---|
| `maps/<name>/runtime/map.c` | the entry point, and the only file that is compiled |
| `maps/<name>/runtime/*.c`, `*.h` | further files, included by `map.c` (`#include "rain.c"`) |
| `maps/<name>/runtime/<ident>_ids.h` | generated: the map's special ids (§8) |
| `maps/<name>/shaders/*.glsl` | shaders the code loads |

**One compiled file per map.** Everything in it is `static`, so two maps that both have a `rain.c` with a `RainDraw` link into one game. Every build (export, game, editor) has one file to compile.

A package without `runtime/map.c` loads, draws and exports without one. `--new-map` writes a small commented file that does nothing yet.

**What map code may include:** `monolith_scene.h`, raylib (with raymath and rlgl), R3D, libc, and files of its own folder. It is checked without `MONOLITH_EDITOR`, so it can't use an editor-only function.

## 2. The interface

It is the section "Map code" of `runtime/monolith_scene.h`.

```c
// ======================================================================================
// Map code (monolith's docs/map-code.md)
// ======================================================================================

#define MS_MAP_CODE_VERSION 1       // of this section; code built for another one is refused

// A map's own code. Any function may be NULL. `state` is what init stored.
typedef struct {
    int version;                    // MS_MAP_CODE_VERSION (MS_MAP_CODE fills it in)
    const char *name;               // the package's name as an identifier (MS_MAP_CODE fills it in)

    // Once, after the upload. False: the map runs without its code (free what you made first)
    bool (*init)(MS_Scene *scene, void **state);
    // After init, and after every real change of the scene: a reload, an edit, a variation switch. Not
    // for a pose. Bake again here. Don't pose objects here
    void (*changed)(MS_Scene *scene, void *state);
    // Behaviour: 0..n times a frame, `step` always the same. Never read key presses here
    void (*fixed_update)(MS_Scene *scene, void *state, float step);
    // Once a frame, outside R3D_Begin .. R3D_End: input, and poses for this picture only
    void (*update)(MS_Scene *scene, void *state, float dt, float alpha);
    // Inside every R3D frame that draws the scene: effects. `time`: the effect clock, in seconds
    void (*draw3d)(MS_Scene *scene, void *state, double time);
    // After R3D_End: text, HUD
    void (*draw2d)(MS_Scene *scene, void *state);
    // True while the picture moves although camera and scene stand still. NULL: never
    bool (*animated)(const MS_Scene *scene, void *state);
    // Once, before the scene is freed (R3D and the window are still there)
    void (*shutdown)(MS_Scene *scene, void *state);
} MS_MapCode;

// Defines a map's entry point, MS_MapCode_<ident>(). <ident>: the package's name with '_' for every
// character that is not a letter, digit or '_' (voxel-test: voxel_test)
//     MS_MAP_CODE(voxel_test, .init = Init, .draw3d = Draw);
#define MS_MAP_CODE(ident, ...) \
    const MS_MapCode *MS_MapCode_##ident(void); \
    const MS_MapCode *MS_MapCode_##ident(void) \
    { \
        static const MS_MapCode code = { .version = MS_MAP_CODE_VERSION, .name = #ident, __VA_ARGS__ }; \
        return &code; \
    } \
    _Static_assert(MS_MAP_CODE_VERSION == 1, "map code interface")

// --- For the program

// Gives the scene its map's code: init, then changed. After MS_Upload. False: the reason in
// MS_LastError(), and the scene draws without code. MS_Unload calls shutdown; MS_DetachMapCode earlier
bool MS_AttachMapCode(MS_Scene *scene, const MS_MapCode *code);
void MS_DetachMapCode(MS_Scene *scene);

// Once a frame, before R3D_Begin / MS_Draw. dt: the frame's time. Runs the steps that are due, then update
void MS_UpdateMapCode(MS_Scene *scene, float dt);
// For a game with a fixed loop of its own, in place of MS_UpdateMapCode: MS_StepMapCode once per step
// of the game, then MS_FrameMapCode once a frame (alpha 0..1: how far it is past the last step)
void MS_StepMapCode(MS_Scene *scene);
void MS_FrameMapCode(MS_Scene *scene, float dt, float alpha);
// The step in seconds (default 1/60) and the most steps in one MS_UpdateMapCode (default 5)
void MS_SetMapCodeStep(MS_Scene *scene, float step, int maxSteps);

// After R3D_End, where the program draws its own text
void MS_DrawMapCode2D(MS_Scene *scene);

// Pause: no steps, no update, and the effect clock stands. Going on drops the time in between
void MS_PauseMapCode(MS_Scene *scene, bool paused);
// The effect clock: >= 0 holds it at that time (repeatable pictures), below 0 lets it run again
void MS_SetEffectTime(MS_Scene *scene, double seconds);
double MS_EffectTime(const MS_Scene *scene);
// The picture moves while the camera stands still (a program that reuses its last picture asks this)
bool MS_MapCodeAnimated(const MS_Scene *scene);

// After R3D_End, for a program with its own R3D frame: takes the frame's screen shaders out of R3D, so
// other R3D renders don't get them. MS_Draw does it itself
void MS_EndFrame(MS_Scene *scene);

// --- For effects (map code, and the program's own)

// A screen shader of the package ("shaders/haze.glsl"), loaded at the first call and kept. The scene
// owns it: don't unload it. NULL when it doesn't load (logged once). Ask for it every frame: after a
// reload it is a new one
R3D_ScreenShader *MS_GetScreenShader(MS_Scene *scene, const char *path);
// Adds a screen shader to a stage for this R3D frame only, after those already added. In draw3d, or in the
// program before MS_DrawGeometry. False (logged once) when the stage has R3D's most (4)
bool MS_AddScreenShader(MS_Scene *scene, R3D_ScreenShaderStage stage, R3D_ScreenShader *shader);
// Sets a uniform on every material drawn with this surface shader file ("shaders/water.glsl"); value as for
// R3D_SetSurfaceShaderUniform. False when no material of the variation shown uses the file
bool MS_SetMaterialShaderUniform(MS_Scene *scene, const char *path, const char *name, const void *value);
// The environment as the map writes it for the variation shown: before quality settings and fog zones,
// which change R3D_GetEnvironment()
const R3D_Environment *MS_GetMapEnvironment(const MS_Scene *scene);

// What covers the ground: per cell the height of the highest solid along a slanted fall. Solids are boxes,
// turned boxes and shapes that are present and don't move; models are not. Coordinates are sheared:
// q = (x + lean.x * y, z + lean.y * y) is the same for every point of one fall, so "is this point in the
// open" is one lookup: y >= height at q
typedef struct {
    Vector2 lean;                   // horizontal shift per metre of height; 0 0: straight down
    float cell;                     // m, 0 = 0.25; larger when the map needs more than maxCells
    int maxCells;                   // most cells along a side, 0 = 4096
    float margin;                   // m around the region, 0 = 2
    bool hasRegion;                 // false: the sky light's region if the map sets one, else its content
    BoundingBox region;
} MS_CoverOptions;
typedef struct {
    Texture2D texture;              // R16F, one texel per cell, point filter; -1000: nothing there
    Vector2 origin;                 // q of the first cell's corner
    int width, height;              // cells
    float cell;                     // m
} MS_CoverMap;
// Bakes into *map (zeroed, or an earlier bake, which is replaced). False when out of memory (logged)
bool MS_BakeCoverMap(const MS_Scene *scene, const MS_CoverOptions *options, MS_CoverMap *map);
void MS_FreeCoverMap(MS_CoverMap *map);
```

**Effect detail:** the player's quality setting for effects, 1 to 3 (presets potato and low 1, medium 2, high and ultra 3). Map code reads `MS_GetRenderSettings(scene).effectDetail` and decides what a lower step leaves out.

## 3. Who calls what

| Function | Called by | When |
|---|---|---|
| `init` | `MS_AttachMapCode` | once |
| `changed` | the scene runtime | right after `init`; later before the next step, `update` or `draw3d` that follows a real change |
| `fixed_update` | `MS_UpdateMapCode` or `MS_StepMapCode` | 0..n times a frame |
| `update` | `MS_UpdateMapCode` or `MS_FrameMapCode` | once a frame |
| `draw3d` | `MS_DrawGeometry`, at its end | in every R3D frame that draws the scene |
| `draw2d` | `MS_DrawMapCode2D` | once a frame |
| `shutdown` | `MS_DetachMapCode`, `MS_Unload` | once |

A program with `MS_Draw`:

```c
MS_AttachMapCode(scene, MS_MapCode_harbour());      // after MS_Upload
while (!WindowShouldClose()) {
    MS_UpdateMapCode(scene, GetFrameTime());
    BeginDrawing();
        MS_Draw(scene, camera, (RenderTexture){ 0 });
        MS_DrawMapCode2D(scene);
    EndDrawing();
}
MS_Unload(scene);
```

With its own R3D frame, the same calls, and one more after `R3D_End`:

```c
    MS_UpdateMapCode(scene, GetFrameTime());
    MS_FitClipPlanes(scene, camera);
    R3D_Begin(camera);
        MS_PushLights(scene, camera, aspect);
        MS_DrawGeometry(scene);                     // draw3d runs in here
        // the game's own draws
    R3D_End();
    MS_EndFrame(scene);
    MS_DrawMapCode2D(scene);
```

- **Nothing runs twice.** `draw3d` belongs to the R3D frame: a program that draws the scene twice (a mirror, split screen) gets the effects in both pictures, which is right, because `draw3d` only draws. State moves in `fixed_update` and `update`, which only the once-a-frame calls reach.
- **Nothing is skipped silently.** The game build logs one warning when code with `fixed_update` or `update` has been drawn for 120 frames without `MS_UpdateMapCode`, and likewise for `draw2d`. The editor, which leaves behaviour out on purpose, doesn't.
- **Screen shaders** are collected per stage and handed to R3D once, at the end of `MS_DrawGeometry`. A stage nobody adds to is never touched, so a program's own `R3D_SetScreenShaderChain` there keeps working. In a stage a map adds to, the program uses `MS_AddScreenShader` too; the editor's night vision does.
- **3D snips** (the editor's cut-out pictures) don't call `draw3d`: they show the objects, without effects.

## 4. Time

**Steps.** `MS_UpdateMapCode` adds the frame's time to a sum and runs `fixed_update` once for each whole step in it. A step counts as due from 0.1 ms before its time, so rounding at 30, 60 or 144 frames a second can't move it into the next frame.

- **Limit:** at most 5 steps a frame (83 ms). What is left over after them is dropped, so a long stall slows the world for a moment and never piles up steps. Below 12 frames a second behaviour runs slower than real time.
- **Dropped time:** the sum is also cleared by a pause, a reload and a variation switch.
- **One driver.** The first of `MS_UpdateMapCode` and `MS_StepMapCode` to be called is the driver until the code is detached. The other one then does nothing and logs it once.

**Smooth poses.** The scene runtime does this itself, so map code only writes `fixed_update`:

1. It remembers, for each unit `fixed_update` has posed, the poses of the last two steps.
2. Before `update` it poses those units in between, by `alpha`. A unit whose two poses are equal isn't touched, so a door at rest costs nothing and the last picture can still be reused.
3. Before the next step it puts the last step's poses back. `MS_Collides` and `MS_Raycast` inside `fixed_update` therefore never see an in-between pose.

A pose set in `update` holds for that picture and is taken back before the next step too. A pose the program sets outside map code counts at once and isn't smoothed (a teleport). Units nobody posed through map code are never touched. Collision queries of the program between frames see the drawn poses.

**Input.** `IsKeyPressed` is true for a whole frame. `fixed_update` can run twice in it, or not at all, so it would see one press twice or never. Read keys in `update`, keep them in the state, and clear them in `fixed_update` where they are used:

```c
static void Update(MS_Scene *scene, void *state, float dt, float alpha)
{
    Harbour *h = state;
    if (IsKeyPressed(KEY_E)) h->use = true;
}
static void Step(MS_Scene *scene, void *state, float step)
{
    Harbour *h = state;
    if (h->use) h->opening = !h->opening;
    h->use = false;
    h->angle = Clamp(h->angle + (h->opening ? 90.0f : -90.0f) * step, 0.0f, 90.0f);
    MS_SetGroupPose(scene, MS_FindGroupById(scene, GRP_GATE_1A2B), QuaternionFromAxisAngle((Vector3){ 0, 1, 0 }, h->angle * DEG2RAD), Vector3Zero());
}
```

**The effect clock** is what `draw3d` gets. It is `GetTime()` minus the time spent paused, or the held value. It doesn't count steps, so effects move smoothly at any frame rate, and they run in the editor while behaviour is off. The built-in `TIME` of surface shaders is R3D's and doesn't follow it.

## 5. When `changed` is called

The scene's version also goes up for a pose, so it can't be the trigger. The code gets a version stamp of its own, handled like the static caches' stamps: `UnitsStamp` moves it along for a pose or a newly made unit, and everything else leaves it behind.

| Event | `changed` | State | Steps |
|---|---|---|---|
| a pose, a group made movable | no | kept | go on |
| an edit in the editor, a drag preview | yes | kept | go on |
| a variation switch (map, group or entity) | yes | kept | collected time dropped |
| a reload of the map | yes; the package's screen shaders are loaded anew first | kept, every unit is back at rest | collected time dropped, step poses forgotten |
| the map's code rebuilt (editor) | after `init` | `shutdown`, new `init` | start again |
| the renderer restarted | after `init` | `shutdown`, new `init` | start again |

Indices (groups, entities, units) may differ after `changed`: keep ids, look indices up when you need them (`MS_FindGroupById` is a hash lookup).

**A failing `init`** returns false. `shutdown` isn't called, `MS_AttachMapCode` returns false with `map code <name>: init failed` in `MS_LastError()`, and the map draws without its code. The viewer logs it and goes on. A code whose `version` differs is refused the same way.

A failed reload keeps the old map, and the code notices nothing.

## 6. Effects

**An effect's values are part of its code.** There is no map statement for them. Code that should differ between variations asks `MS_GetVariation(scene)`.

**A shader file** is asked for by its package path, written as one string literal: `MS_GetScreenShader(scene, "shaders/rain.glsl")`. The export finds it that way (§7), and the editor watches it and reloads it when it changes.

**A material or model of the scene that the code draws itself** (with raylib's or R3D's own calls): name it once in `init` with `MS_KeepTexturesWhole(scene, name)`. Texture streaming (`docs/streaming.md`) only knows where the map's own objects show a texture; without the call the code's draws can get a blurred one.

## 7. Exports and games

| Part | What it writes for map code |
|---|---|
| `map` | `<name>/runtime/` (every `.c` and `.h`, with a fresh id header) and every package file the code names |
| `runtime` | the scene runtime with the interface; nothing of any map |
| `viewer` | `viewer.c` and `nob.c`, which look for `<name>/runtime/map.c` when they build |

- **Files the code names:** the export reads the string literals of the package's `runtime/` files (comments left out). A literal that names an existing file of the package is exported. One that starts with `shaders/`, `textures/` or `models/` and names nothing fails the export with `file:line`. It doesn't run the code, so a path put together at run time isn't found.
- **Building:** `nob.c` compiles `<name>/runtime/map.c` when it is there and tells `viewer.c` the entry point with a define. So a `map` part can be exported alone into an older folder, and an export without code builds as today.
- **Warnings:** map code is compiled with `-Wall -Wextra -Wno-unused-parameter`, in the export and in the editor: the functions' parameters are fixed, and few use all of them.
- **Beside the program** (the copied package, `index.data`) go no `.c` and `.h` files, only what the program reads.
- **In a browser and on Android** the map draws with OpenGL ES 3.0 ([web-export.md](web-export.md), [android-export.md](android-export.md)). The code and its shaders must keep to it:

| Rule | Why |
|---|---|
| Shaders compile as GLSL ES 3.00 (`check_surface_shader.py --es`; a number needs its decimal point: `2.0 * x`) | the same on both |
| A shader goes through `MS_GetScreenShader` or the material, not one of GLSL 3.30 loaded with raylib's own calls | only R3D puts in the ES header |
| No desktop OpenGL calls | OpenGL ES 3.0 has no such calls |
| `char` isn't taken to be signed | it is unsigned on 64-bit ARM |
| No `timespec_get` | Android has it only from version 10 on, and the app starts on 8.0 |

- **No touch controls for map code.** The buttons of the apps and of the web page on a phone are the viewer's own, and map code gets none. Code that waits for a key works only with a keyboard or a gamepad. A touch also reads as raylib's left mouse button.
- **A game** compiles `<name>/runtime/map.c` with its own sources, once per map, and calls `MS_AttachMapCode` with that map's `MS_MapCode_<ident>()`.
- **Names:** two packages whose names give the same `<ident>` (`a-b` and `a_b`) can't be in one game: the linker refuses. In `maps/` the id header's check (§8) reports it earlier. After a package is renamed, its `MS_MAP_CODE(...)` line has to be changed; the build's message says to what.

## 8. The id header

`maps/<name>/runtime/<ident>_ids.h`, macros only, C and C++:

```c
// hysteria_whitespace_ids.h: generated by monolith from the map, don't edit. 6760 = hysteria-whitespace
#define GRP_LONELINESS_6760            1   // "LONELINESS"
```

- **Which ids:** every group with an id. A single line with an id only when it has the new key `macro NAME`; `macro` on a group replaces its name, which keeps the macro through a rename. A `macro` without an id is a load error.
- **The name:** `GRP_` or `LINE_`, then the name: ASCII letters in capitals, digits kept, each run of anything else one `_`, none at the ends. Then the map's code: 32-bit FNV-1a of the package name, its halves XORed, as 4 hex digits. (`hysteria-whitespace` gives 6760, checked.)
- **Errors**, naming both lines: the same macro twice; a name with no usable letter (the message suggests `macro`); two packages in `maps/` with the same code or the same `<ident>`. The header then stays as it was, and the map still saves.
- **When it is written:** on the editor's save, before the editor builds the code, by the export, and by `monolith --write-ids [--map <package>]`. Sorted by id, and only when its content changes. A package without special ids gets no header.
- **Requests edit the map text without the editor.** So the request queue runs `--write-ids` when it lands a change, before its commit. That also settles two requests that both changed the header.
- `macro` is an editor-only part of the text, like a line number: the `.mapb` doesn't hold it. A new key needs no new map format.

Today two maps have special groups: `hysteria-whitespace` (ten doors and the lift) and `liminal_voxel` (three `fight: … turning …` groups).

## 9. The editor

**Building.** `map.c` is compiled into `map-code/<ident>-<hash>.so` next to the program (`build/linux/`), with `$CC`, else clang, gcc or cc. The hash covers the sources, the id header, the headers it was built against, the compiler's name and the flags. Two compiler runs (together about half a second):

1. a check without `MONOLITH_EDITOR`, exactly as an export compiles it;
2. the library, with `MONOLITH_EDITOR`. This is needed because the editor's `MS_Scene`, `MS_RenderSettings` and `MS_LoadOptions` have extra fields in the middle: code built without the define would read the wrong fields.

A file in the package's `runtime/` that changes starts a rebuild in the background. While it runs, and if it fails, the old code stays; the HUD and the log show the first compiler error with its file and line.

**One copy of raylib, R3D and the scene runtime.** The library links none of them and takes the editor's. `nob.c` links `libr3d.a` and `libraylib.a` whole and exports a list of names: `MS_*`, `R3D_*`, and raylib's from its headers. Exporting everything (`-rdynamic`) is wrong here: the editor also holds a static C++ runtime, and the graphics driver's libraries could bind to it.

**What runs.** `init`, `changed`, `draw3d` and `draw2d` always; `fixed_update` and `update` only with behaviour turned on.

| Key | Effect |
|---|---|
| **F7** | behaviour on / off. Off loads the map again from its working text (unsaved edits stay), so everything stands where it is written, and the code starts again with `init` |
| **F8** | accepts the package's code as it is now |
| **SHIFT+F8** | accepts it, and every change of it while this editor runs: for writing code, so it doesn't ask at every save |

| Flag | Effect |
|---|---|
| `--effect-time <t>` | holds the effect clock. A `--shot` without it holds 0 |
| `--map-behaviour [steps]` | with `--shot`: runs that many steps (default 60) before the picture. In a window: starts with behaviour on |
| `--no-map-code` | loads no map code |
| `--accept-map-code` | shows the package's files and hash, and accepts them |
| `--write-ids` | writes the id header (§8) |

Dumps, `--compile` and the other modes without a picture never load map code. While `MS_MapCodeAnimated` is true the editor doesn't reuse its last picture. `--bench` runs `draw3d`, since the effects are part of the frame's cost.

**Trust.** Map code is a program: it can do on the computer whatever the person who runs the editor can.

- The editor compiles and runs a package's code only when the SHA-256 of its `runtime/` files (without the id header) is in `~/.config/monolith/accepted-map-code`. Otherwise the map opens without its code, and the HUD and the log say so. Any change of a file, by anyone, asks again.
- An AI agent's shell can't accept: F8 and `--accept-map-code` refuse there.
- The id header isn't part of the hash, because the editor writes it. So a header with anything but its macros and comments is refused.
- The compiler's list of included files is checked: a `map.c` that includes something outside its folder, the scene runtime's, R3D's, raylib's and the system's headers is refused, because the hash wouldn't cover it.
- What the hash does not cover: the package's `.glsl` files (they run on the graphics card only), and files the code opens at run time.
- **For tests,** `MONOLITH_ACCEPTED_MAP_CODE=<file>` names another list (`tests/map-code/accept.py` fills one). Like the other guards it stops mistakes, not an attacker.

**A crash** in map code ends the editor. Before it does, the editor writes the working text of a map with unsaved edits to `~/.config/monolith/unsaved/` and prints the path; the map's own files stay as they were last saved. Start with `--no-map-code` to open the map without the code.

**Without a compiler or the repo:**

- **A copied `build/linux/` folder** on a computer without the repo has no headers to compile with. It uses a library that is already in `map-code/` and accepted there, else it draws without code and says so.
- **The Windows build** (view-only) has no compiler at run time. `./build.sh --win` compiles the code of every package in `maps/` into `monolith.exe`. A map that wasn't there at build time draws without its code, and a line says so.

## 10. A worked example: rain

`maps/liminal_voxel/runtime/` holds a complete effect in three small parts. `maps/neon_district` has the same rain with other values.

**1. The values** stand as constants at the top of `rain.c`. A map with another rain has other constants:

```c
#define RAIN_STRENGTH   0.6f        // 0..1: how many drops fall, and how much they show
#define RAIN_SLANT      7.0f        // degrees from the vertical
#define RAIN_HEADING    60.0f       // the drops drift toward this yaw (0: +Z, 90: +X)
#define RAIN_WETNESS    0.8f        // 0..1: how wet open surfaces are (0: dry)
```

**2. What is baked** is baked in `changed`, which runs after the load and after every edit or variation switch, never for a door that turns. Rain needs to know what lies under a roof: one cover map, along the slanted fall.

```c
static void RainChanged(MS_Scene *scene, Rain *rain)
{
    MS_BakeCoverMap(scene, &(MS_CoverOptions){ .lean = RainShear() }, &rain->cover);
}
```

**3. What is drawn** is one screen shader, `shaders/rain.glsl`, over the lit scene. `draw3d` asks for it, sets its uniforms and adds it to this frame:

```c
static void RainDraw(MS_Scene *scene, Rain *rain, double clock)
{
    R3D_ScreenShader *shader = MS_GetScreenShader(scene, "shaders/rain.glsl");
    if (!shader || !rain->cover.texture.id) return;
    // ... time, strength, wetness, detail, the cover map's place, the fog of MS_GetMapEnvironment ...
    R3D_SetScreenShaderSampler(shader, "u_cover", rain->cover.texture);
    MS_AddScreenShader(scene, R3D_SCREEN_SHADER_STAGE_SCENE, shader);
    // the rings on open water: a uniform of the map's water material
    MS_SetMaterialShaderUniform(scene, "shaders/water.glsl", "u_ms_rain", &water);
}
```

The shader draws streaks in cylindrical layers around the eye (3 to 8 m, 6.5 to 18 m and, from effect detail 2, 15 to 45 m; farther rain only thickens the mist), and tests each pixel of a layer against the scene's depth and the cover map. It also darkens and wets open surfaces, draws slow rings in puddles (within 20 m) and a few splashes (within 10 m), and at effect detail 3 drips from high edges. It costs the same whatever the map's size: no draw calls, no shadows. Models don't cover anything, so a canopy made of models needs a box.

`map.c` ties them together: it keeps a `Rain` in its state, passes `changed` and `draw3d` on, and says with `animated` that the picture moves while the camera stands still (without that the editor would show one frozen picture).

**To give another map this rain:** copy `runtime/rain.c` and `shaders/rain.glsl` into its package, make its `map.c` call them as `liminal_voxel`'s does, and change the four constants. **For another effect** (snow, haze, dust): the same three parts, with a shader of its own.
