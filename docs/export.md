# Export

Short version for people: [docs-simple/export.md](../docs-simple/export.md).

How to use a monolith map in your own raylib + R3D program. Code: `src/export.c`, `runtime/export/`; [architecture.md](architecture.md) §4.3.

The exported code is what ships in a game, so it is held to the same rules as the editor: plain C11 on raylib + R3D; the runtime without its `#ifdef MONOLITH_EDITOR` blocks (`./build.sh test export_strip` checks that no parser is left); no fixed-size buffers for content; failure as a return value with the reason in `MS_LastError()`, no message buffers; zero compiler warnings (`-Wall -Wextra`); zero leaks (`build/tools/leakcheck` runs the examples, built with the runtime as an export has it); per-frame paths that don't allocate; and caches and quality presets whose cost is measured (`.claude/skills/benchmarking/measurements.md`; an export's own frame time: `build/tools/bench-export-ab`). It builds for Linux and Windows x86_64 (MinGW-w64), for the browser ([In a browser](#in-a-browser)) and as an Android app ([On Android](#on-android)). Windows builds are compile-checked, not run by any test; other platforms are untested. The editor that writes the export is Linux + i3 only ([architecture.md](architecture.md) §2).

`monolith --export <dir> [--map <path>]` (only some parts of it: [Exporting only a part](#exporting-only-a-part)), or **F9** in the editor (the open map, into `export/<map>-<stamp>/`), writes one map as a self-contained folder: someone extracts it on a clean machine, runs `./build.sh` (Linux), `./build.sh --win` (MinGW-w64), `./build.sh --web` (Emscripten) or `./build.sh --android` (Android's SDK and NDK), and gets a viewer that draws the map exactly as monolith does, with the map's viewpoints. Layout:

| Path | What |
|---|---|
| `<name>/` | the map package: `<name>.mapb` (the compiled map, [compiled-map.md](compiled-map.md): what the viewer and the runtime load), `<name>.map` (its source, byte for byte; never read by the program, kept so the map can be edited and compiled again; its `note` lines, editor-only text, stay in it as written, while the `.mapb`, the runtime and the built program have no note and no note code: [map-format.md](map-format.md) §2.11) and the map-text files it imports at their package paths (source too: the `.mapb` holds the whole map, there is no compiled file per part), `MAP.md`, `ASSETS.md`, every file the map references, sidecars, licence files next to them, the files model files refer to (`.gltf` URIs, `.obj` → `.mtl` → maps), and the paint layer's files: each painted material's atlas (`textures/paint/*.png`) and each painted model's unwrap sidecar (`models/*.paintuv`) ([painting.md](painting.md) §4.6; the exported runtime draws paint like the editor, and a game can paint at run time with it: `MS_LoadOptions.runtimePaint` and `MS_PaintAt` / `MS_PaintHit`, [painting.md](painting.md) §19, nothing of it written back to these files). Unreferenced files are listed, not copied. Shapes (`shape` lines: cube, sphere, cylinder, cone, capsule, plane) need no file: the runtime generates their meshes itself, with the same fixed segment counts as the editor. |
| `<name>/runtime/` | the map's own code, when it has some: every `.c` and `.h` with a fresh id header, plus every package file the code names in a string ([map-code.md](map-code.md) §7). The build compiles `map.c` with the viewer; the source isn't copied next to the program |
| `monolith_scene.h/.c` | the scene runtime **without its `#ifdef MONOLITH_EDITOR` blocks**: no text parser (it reads only the compiled map), no compiler, hot reload, source lines, writers or editor toggles; loading, drawing, quality presets, spawn / viewpoints / colliders and the queries stay. `./build.sh test export_strip` checks that no parser is left |
| `monolith_lod.h/.c` | automatic mesh levels of detail ([code/monolith_lod.md](code/monolith_lod.md)); libc and libm only |
| `monolith_occlusion.h/.c` | finds what stands completely behind large boxes ([code/monolith_occlusion.md](code/monolith_occlusion.md)); libc and libm only |
| `monolith_texpack.h/.c` | reads a texture pack ([code/monolith_texpack.md](code/monolith_texpack.md)); libc and the system's file calls only |
| `monolith_texstream.h/.c` | which levels of its textures a scene needs ([code/monolith_texstream.md](code/monolith_texstream.md)); libc only |
| `viewer.c`, `android.h/.c`, `touch.h/.c`, `WebApp.java`, `page.html`, `nob.c` from `runtime/export/` with `@MAP@` = the map's name; `build.sh` (the launcher: compiles `nob.c` into `build/nob` and runs it); `nob.h` from `src/vendor/nob/` | a plain example program (window, fly camera, viewpoint names on screen, `--view <n>`; on a map with variations **V** shows the next one, its name on screen, and `--variation <n|name>` starts in one; the viewer builds each variation at its first switch, a short pause the first time, to keep its memory and load time down; a map without variations shows no line and V does nothing; `--quality potato\|low\|medium\|high\|ultra` applies a quality preset, by default the map is drawn as written), its Android parts (the app's side and the touch controls), the web page around it and the one-step build (R3D + raylib + assimp as static libraries via CMake, `-DMS_PATCHED_R3D`) |
| `r3d/` | MR3D, the modified R3D monolith builds with (`submodules/mr3d` or its `R3D_DIR`), with the vendored raylib, assimp, glad, tinycthread, uthash; only what a build reads (`R3D_KEEP` / `R3D_SKIP` in `src/export.c`; no `.git*`, build folders, examples, docs, tests): ~33 MB |
| `prebuilt/<linux\|win\|web\|android>/lib/` | `libr3d.a`, `libraylib.a`, `libassimp.a`, `libzlibstatic.a` exactly as monolith's `build.sh` built them from that tree (R3D's GPU profiler compiled in, off at run time): `build.sh` only compiles the viewer and runtime and links (~2 s); if that link fails (an older toolchain or glibc than the machine that built them; for example gcc 16 / glibc 2.44) it builds from `r3d/`, as `--from-source` always does. A target is left out, with the reason in the log, when its libraries are missing, not a static Release build, or its last build (`monolith-build.log`) failed or ran before the newest R3D / raylib / assimp source changed: run `./build.sh` / `./build.sh --win` / `./build.sh --web` / `./build.sh --android` before exporting. The web libraries come with `emscripten-version.txt`, the Emscripten version that built them, and have no GPU profiler. The Android libraries come with `ndk-version.txt`, the NDK that built them; its major release must be the one that links them. ~26 MB for Linux and Windows, ~9 MB for the web |
| `cmake/`, `LICENSES/`, `README.md` | the MinGW toolchain file; the licence texts of monolith (MIT, for the runtime, `viewer.c`, `page.html`, `build.sh` and `nob.c`), R3D, raylib, assimp, uthash and nob.h (`LICENSES/nob.txt`); the README (bundled build first, using the scene in another program, own R3D as the alternative, patched vs. upstream R3D, quality presets, depth clamp, licences + the `ASSETS.md` table) |

Nothing partial: every source is checked first (a referenced file that is missing fails the export and nothing is written), then the folder is written as `<dir>.partial`, the copied `.map` compiled there (`MS_Compile`), the compiled map loaded again and the folder renamed. Exporting a compiled map (`--map x.mapb`) exports its source `.map` instead, which must be next to it and unchanged since it was compiled, parts included (a stale one is refused, naming the file that changed). R3D and the runtime read nothing else at run time (R3D's shaders and lookup tables are compiled in). The export needs the repo (a copied build folder can't export). Keep packages exportable: package-relative paths only, every file recorded in `ASSETS.md`.

An exported package is self-contained: it ships its own runtime together with the compiled map that runtime reads, so it keeps working as it is when monolith's map format changes later, and it is never migrated. Only the editor reads the `.map` text, and only in the current format: an older map can't be exported until it is migrated (`/migrate-map <package>` in Claude Code, [map-format.md](map-format.md) §1.3). To bring an export up to date, migrate the map in the repo and export it again; don't copy a new runtime or a new `.mapb` into an old export (a runtime reads only compiled maps of its own version and map format, [compiled-map.md](compiled-map.md)).

Build needs on the target machine (not bundled): with the prebuilt libraries a C compiler, the C++ runtime and on Linux libGL / X11; from source also cmake ≥ 3.22, python3 (R3D's shader embedding), a C++ compiler and on Linux the X11 / GL development headers (listed in the README); `--win` the MinGW-w64 cross-compilers; `--web` Emscripten (with the prebuilt libraries the same version that built them, else cmake and python3 too); `--android` the Android SDK and NDK and a Java development kit ([android-export.md](android-export.md) §1).

## With a texture pack

`--export <dir> --texture-pack` adds `<name>/<name>.mapt`: the map's textures as the graphics card stores them ([code/monolith_texpack.md](code/monolith_texpack.md)). The program finds it beside the `.mapb` by itself and loads several times faster, with the same picture. It is written from the exported package, in a hidden window, before the folder is put in place; if that fails, nothing is written.

- **It is large:** 1 byte per texel and a third more for the mip levels, which can be more than the images.
- **The images stay in the export:** an entry counts only while its image is there with the size it had. A GPU without BC7 loads them, and so does a program that sets `MS_LoadOptions.noTexturePack`.
- **The web and Android builds leave it out:** browsers and phones have no BC7.
- **Without the flag** nothing about an export changes.

## In a browser

`./build.sh --web` in the export writes `build/web/`: the viewer as a web page on WebGL 2 ([web-export.md](web-export.md): how R3D runs there, the browser features it needs, its limits). Any static web server can serve the folder, without special headers; nothing is loaded from other servers.

| File | What |
|---|---|
| `index.html` | `page.html` with the map's name, the sizes of the downloads and a number made from their content, which is part of every address so that a browser never mixes two builds |
| `index.js`, `index.wasm` | the viewer, the runtime, R3D, raylib and assimp |
| `index.data` | the map package as the program reads it: the `.mapb`, textures, models, shaders. Left out: map-text files (`.map`), `.md` files, licence texts, hidden files |
| `LICENSES/` | the export's licence texts, Emscripten's and musl's, and `LICENSES/<name>/`: the map's `ASSETS.md` and licence texts. Whoever hosts the page keeps them next to it and shows the credits of CC-BY files |

**Emscripten** (`emcc`) is found on `PATH`, else through `$EMSDK`; without it the build says how to install it. The prebuilt libraries are used only when its version is the one in `prebuilt/web/lib/emscripten-version.txt`; otherwise, or with `--from-source`, R3D, raylib and assimp are built from `r3d/` into `build/r3d-web-<version>/`.

**Try it:** `python3 -m http.server 8000 --bind 127.0.0.1 --directory build/web`, then open <http://localhost:8000/>. Opened as a file (`file://`) the page only says that it needs a web server.

**The page.** It shows the map's name and the download's progress, then "Preparing the map", then the viewer with the desktop's keys. `?view=<n>`, `?variation=<n or name>` and `?quality=potato|low|medium|high|ultra` are the desktop viewer's switches; a bad value ends in a message naming the valid ones. The canvas has the page's size in the screen's own pixels; a new size is taken 0.15 s after it stops changing, until then the last picture is stretched. Browser shortcuts (Ctrl, Alt or Cmd held) don't move the camera, the context menu is off over the map, and keys and buttons are released when the page loses the focus. When something is missing or goes wrong the page says what, in plain words: no web server, no WebAssembly exceptions, no WebGL 2 or `EXT_color_buffer_float`, a file that didn't arrive whole, not enough memory, graphics stopped by the browser, a shader the driver refuses, any unexpected error.

In Firefox, SHIFT held while the right button is pressed opens the browser's menu, whatever the page asks: press the button first, then SHIFT.

**Check it without opening a browser:** `build/tools/web-shot <export>/build/web --all --out <folder>` renders every viewpoint of every variation ([code/web-shot.md](code/web-shot.md)).

**Your own program** builds for the browser the same way: the flags and a `main` without its own loop are in the export's README ("In a browser").

## On Android

`./build.sh --android` in the export writes `build/android/<name>.apk` and `build/android/LICENSES/`: the viewer as an app for 64-bit ARM phones with Android 8.0 or newer and OpenGL ES 3.0, with touch controls and the map inside. How it is built, signed and run, and its limits: [android-export.md](android-export.md).

```sh
export ANDROID_HOME=<the SDK's folder> JAVA_HOME=<a JDK>
./build.sh --android [--package <id>] [--label <text>] [--icon <png>] [--version <n>] [--quality <preset>]
adb install -r build/android/<name>.apk      # a phone with USB debugging on
```

Without `ANDROID_KEYSTORE` the app is signed with the debug key: for trying out, not for a store.

**The web page as an app:** `./build.sh --android-web`, with the same options and signing, writes `build/android-web/<name>.apk`: the web page of `--web` in an app of its own. It needs Emscripten (or a finished `build/web/`) and the Android SDK, but no NDK, and runs on phones with any processor; it is slower than the native app. Which app for what: [android-web-export.md](android-web-export.md).

**Check it on a phone:** `build/tools/phone-shot <export>/build/android/<name>.apk --all --out <folder>` renders every viewpoint of every variation on a phone connected by USB ([code/phone-shot.md](code/phone-shot.md)).

## Exporting only a part

The full folder is right for a first hand-off. To update a game that already has its own build, its R3D or its runtime, export only the part it needs, straight into the folder it belongs in:

```sh
monolith --export game/src --export-only runtime                         # monolith_scene.h/.c, monolith_lod.h/.c, monolith_occlusion.h/.c, monolith_texpack.h/.c, monolith_texstream.h/.c
monolith --map maps/<name> --export game/assets --export-only map        # game/assets/<name>/ (.mapb, .map, assets)
monolith --map maps/<name> --export game/src --export-only runtime --export-overwrite \
                           --export game/assets --export-only map --export-overwrite
```

| Part | Writes into `<dir>` |
|---|---|
| `map` | `<name>/`, exactly as the full export has it: the compiled `<name>.mapb` (compiled and loaded again), `<name>.map` and its imported parts, `MAP.md`, `ASSETS.md`, every referenced file, sidecars, licence files, model parts, paint atlases and `.paintuv` files |
| `runtime` | `monolith_scene.h`, `monolith_scene.c` without their editor parts, `monolith_lod.h`, `monolith_lod.c`, `monolith_occlusion.h`, `monolith_occlusion.c`, `monolith_texpack.h`, `monolith_texpack.c`, `monolith_texstream.h`, `monolith_texstream.c`. Needs no map: `--map` is not read |
| `viewer` | `viewer.c`, `android.h/.c`, `touch.h/.c`, `WebApp.java`, `page.html`, `build.sh`, `nob.c`, `nob.h`, `cmake/` (the viewer and its build, written for the map's name) |
| `r3d` | `r3d/` and `prebuilt/` (the patched R3D and its prebuilt libraries) |
| `licences` | `LICENSES/`: monolith (MIT: the runtime, viewer and build), R3D, raylib, assimp, uthash, nob.h |

`--export-only` takes a comma list (`runtime,map`) and applies to the `--export` before it; an `--export` without it is a full export, and naming all five parts is the full export too (only it has a `README.md`). Every file of a part is byte for byte what the full export writes.

**Several exports in one command.** `--export` can be given several times, each with its own `--export-only` and `--export-overwrite`; `--map` is one for the whole command. The command is all or nothing: every export is checked and written as its `<dir>.partial` first (each map part compiled and loaded again there), and only when all of them succeeded are they moved into place. Two exports that would write the same path (the same folder with overlapping parts, or one folder inside another) are refused before anything is written.

**Overwrite.** Without `--export-overwrite` a folder that isn't empty is refused. With it, the export writes into the folder and replaces only the paths it writes; the game's other files are never touched. The map package, `r3d/` and `prebuilt/` are replaced as whole folders (a file the map no longer uses doesn't stay behind); every other file on its own (`LICENSES/` and `cmake/` may hold a game's own files). The old paths are moved, not deleted, to `<dir>.replaced-<YYYY-MM-DD_HHMMSS>/` next to the folder, at the same relative paths; the result line names it, so you can trash it once the new files work. If anything fails while moving, every old path is put back and the new ones are removed.

**Keep the runtime and the map from the same monolith.** A runtime reads only compiled maps of its own compiled-map version and map format (`MS_FORMAT_VERSION`, [compiled-map.md](compiled-map.md)): when you update one, export the other from the same monolith too, or check that neither version changed. A `.mapb` from another monolith is refused when loaded, with a message to compile it again. The runtime needs the R3D it was exported with to look the same: build it with `-DMS_PATCHED_R3D` only against the patched R3D (the `r3d` part, or a full export's `r3d/`); against upstream R3D, without it (see the README of a full export, "Patched vs. upstream R3D").

## Using the scene in your own program

The exported `viewer.c` is the complete example. Ship the package folder with your program: `MS_Load` on the folder opens its `<name>.mapb` (the `.map` can stay behind; after changing it, compile again with `monolith --map <name> --compile <name>/<name>.mapb`). The call order: `InitWindow`; `R3D_Init`; `MS_InitRenderer`; `MS_Load`; `MS_ApplyEnvironment` (+ `MS_ApplyQuality` for a quality preset) + `MS_ApplyRenderResolution`; per frame `MS_Draw` (or `MS_PushLights` + `MS_DrawGeometry` inside your own `R3D_Begin` … `R3D_End`); `MS_Unload` before `R3D_Close`, `MS_ClearError` at exit. A failed `MS_Load` returns NULL with the reason in `MS_LastError()` (`file: message`, no length limit; valid until the next `MS_*` call). Collision and picking: `MS_Collides`, `MS_Raycast`. `scene->colliders` are world AABBs: for a box written with `rot` (a turned box, listed in `scene->turnedBoxes`, found through `scene->boxTurned[i]`, which is NULL when no box is turned) the entry is its bounds, and `MS_Collides` / `MS_Raycast` test its turned shape; `MS_ColliderTop` / `MS_ColliderBottom` give a collider's surface over a footprint (standing on a slope). The API is documented in `monolith_scene.h`; the examples in `examples/` (in this repo) show a minimal program, adding a scene to an existing project, and live editing.

**Turning a door** (doors, gates, lids, platforms: `docs/movable-objects.md`; `examples/06_doors`). The map says where an object turns (`pivot edge -x -z`, its hinge) and which single lines move on their own (`movable`); every group can be turned. Find the object by the id the map gives it and pose it relative to where the map places it, turned about its pivot, then moved:

```c
// a `movable` line (`id 21 block ... pivot edge -x -z movable`): its unit exists from the load
int door = MS_FindMovable(scene, MS_FindEntity(scene, (MS_EntityId){ 21, 0 }));
// a group by its id (`id 40 group "door: east" pivot 5.5 0 -4`): its unit is made when it is first turned,
// a one-time stall (a few ms on a large map); take it at a level start with MS_MakeGroupMovable
int gate = MS_FindGroupById(scene, 40);
MS_MakeGroupMovable(scene, gate);
// every frame, outside R3D_Begin .. R3D_End (as MS_Load):
Quaternion q = QuaternionFromAxisAngle((Vector3){ 0, 1, 0 }, -openDeg * DEG2RAD);
MS_SetMovablePose(scene, door, q, (Vector3){ 0 });
MS_SetGroupPose(scene, gate, q, (Vector3){ 0 });
```

Drawing, shadows, `MS_Collides` / `MS_FirstCollision`, `MS_Raycast`, the objects' records (`boxes[]`, `turnedBoxes`, `models[]`, `lights[]`, `entityTransforms`) and a group's lights follow the pose; a pose allocates nothing. `scene->movables` may move when a group's unit is made (read it again after `MS_MakeGroupMovable`). While a unit moves, the shadow maps it reaches draw it again each frame over their cached static depth (`MS_GetCacheStats` counts them; one more shadow layer per map a unit reaches); a unit that stays where it is costs nothing.

**The map's own code** ([map-code.md](map-code.md); `examples/09_map_code`). Compile the package's `runtime/map.c` with your sources, once per map, then attach it after the upload and call it twice a frame:

```c
const MS_MapCode *MS_MapCode_harbour(void);     // MS_MAP_CODE(harbour, ...) in map.c defines it
MS_AttachMapCode(scene, MS_MapCode_harbour());  // once; MS_Unload shuts it down
MS_UpdateMapCode(scene, GetFrameTime());        // every frame, before R3D_Begin / MS_Draw
MS_DrawMapCode2D(scene);                        // every frame, after it
```

Without the attach call the map draws without its code (no rain, for example). In your own R3D frame also call `MS_EndFrame(scene)` after `R3D_End`.

**Variations** (a winter, a night of the same level: [variations.md](variations.md); `examples/07_variations`). A map with `variation` lines ships every variation in its `.mapb`, and the export copies every file any of them uses (a model only a variant names, a texture only an `in "<v>" material` line or a swap target uses). Every variation is built at the load (`MS_VARIATIONS_PREBUILD`), so a map switch only shows another built one:

```c
MS_Scene *scene = MS_Load("<name>", &(MS_LoadOptions){ .variation = 1 });   // start in winter
// between frames (outside R3D_Begin .. R3D_End):
MS_SetVariation(scene, MS_FindVariation(scene, "night"));
MS_ApplyEnvironment(scene);                  // + MS_ApplyQuality and your overrides, as after the load
MS_SetGroupVariation(scene, MS_FindGroup(scene, "camp"), 1);              // one group in winter (a rebuild)
MS_SetEntityVariation(scene, MS_FindEntity(scene, (MS_EntityId){ 41, 0 }), MS_VARIATION_FOLLOW);
bool there = MS_EntityPresent(scene, entity);    // false while `only` / `except` leaves it out
```

Drawing, shadows, `MS_Collides`, `MS_Raycast` and the records follow the variation shown; entity numbers and ids stay the same in every variation. The exported viewer's **V** and `--variation` do the first two calls.

GL errors: the runtime logs the window framebuffer's sample count and any GL error after `MS_InitRenderer` and after the first frames of each load; `MS_LogGLErrors` checks at any other point and `MS_BeginGLDebugOutput(glfwGetProcAddress)` puts the driver's GL debug messages into the log (opt-in; [code/monolith_scene.md](code/monolith_scene.md), "GL errors and debug output"). The exported viewer opens a single-sampled window: a 4x multisampled window is presented black on some drivers (Intel HD Graphics Gen11 on Windows, 2026-11-21), and R3D anti-aliases its own image (FXAA), so MSAA on the window would only smooth the text drawn on top. Your own program on the runtime should do the same (no `FLAG_MSAA_4X_HINT`). The viewer has window switches for a GPU or driver that misbehaves (`--msaa` for the 4x multisampled window, `--no-msaa`, `--vsync`, `--fps <n>`, `--finish`, `--gl-debug`: the top of `viewer.c`, [troubleshooting.md](troubleshooting.md)).
