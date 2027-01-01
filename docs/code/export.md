# `src/export.c`

Exports one map as a self-contained folder that builds and runs on its own. For the user's side see [export.md](../export.md); for where it fits in the program, [architecture.md](../architecture.md) "Export, examples".

Two ways in, both writing the same folder:

- `--export <dir> [--map <path>]` (no window), repeatable, each with its own `--export-only <parts>` and `--export-overwrite` ([Parts](#parts), [Several exports, overwrite](#several-exports-overwrite));
- the editor key **F9**: the open map, into `export/<map>-<stamp>/` (always one full export).

The interface (`export.h`): `ExportScene(scene, targets, count, console)` takes the scene (NULL when no target needs it, `ExportNeedsMap`) and a list of `ExportTarget { dir, parts, overwrite }`; `parts` are `ExportPart` bits (`EXPORT_PART_MAP | EXPORT_PART_RUNTIME | …`, `EXPORT_PART_ALL` for the full export), parsed from a comma list by `ExportParseParts`. It returns 0 (exported, `ExportNote()`), 1 (nothing written; every old file where it was) or 2 (a move into place failed and some old path could not be put back; `MS_LastError()` names where each one is).

## What it writes

| Path | Contents |
|---|---|
| `<dir>/README.md` | Build steps, how to use the scene in another raylib + R3D program (bundled or own R3D), quality presets, licences; for a map with variations a paragraph naming them, the viewer's V and `--variation`, and the calls. |
| `<dir>/build.sh` | The one-step build of the viewer: Linux, `--win` for MinGW-w64, `--web` for Emscripten, `--android` for an Android app, `--android-web` for the web page as one. Only a launcher (= `runtime/export/build.sh`): it compiles `nob.c` into `build/nob` and runs it. |
| `<dir>/nob.c` | The viewer's build program (= `runtime/export/nob.c` with the map's name filled in), written on nob.h ([nob-export.md](nob-export.md)). |
| `<dir>/nob.h` | nob.h (= `src/vendor/nob/nob.h`); its licence in `LICENSES/nob.txt`. |
| `<dir>/viewer.c` | A plain example program: window, fly camera, the map's viewpoints (= `runtime/export/viewer.c` with the map's name); `--view <n>` starts at viewpoint n, `--quality potato\|low\|medium\|high\|ultra` applies `MS_QualityPreset` after every `MS_ApplyEnvironment` (its shadow map size, sun cascades and shadow taps through `MS_QualityLoadOptions`; without the switch no preset is applied). On a map with variations ([variations.md](../variations.md)) **V** shows the next one (`MS_SetVariation`, then `MS_ApplyEnvironment` as after the load) and its name is drawn under the viewpoint line; `--variation <n|name>` starts in one (resolved on the `noGpu` peek: a number in range or `MS_FindVariation`, then `MS_LoadOptions.variation`; an unknown one exits before the window). A map without variations shows no line and V does nothing. The window is single-sampled by default (a 4x multisampled one is presented black on Intel HD Graphics Gen11 on Windows, 2026-11-21; R3D does its own FXAA). Window switches for a misbehaving GPU or driver: `--msaa` (the 4x multisampled window; black on that driver) / `--no-msaa` (the default), `--vsync`, `--fps <n>` (default 144, 0 none), `--finish` (`glFinish` before each swap), `--gl-debug` (`MS_BeginGLDebugOutput` with `glfwGetProcAddress`, and `MS_LogGLErrors` with the frame count every 10 s); it logs its settings (`viewer: window: …`) and the GL errors after `InitWindow`. The README lists them. In a web build (`__EMSCRIPTEN__`) the same file draws into `page.html`: see [The web viewer](#the-web-viewer). |
| `<dir>/android.h/.c`, `<dir>/touch.h/.c` | What the viewer needs of Android (its files, start arguments, screen, end) and the touch controls, which the web page has too (= the files of `runtime/export/`; [android-export.md](../android-export.md)). |
| `<dir>/WebApp.java` | The app around the web page, for `--android-web` (= `runtime/export/WebApp.java`; [android-web-export.md](../android-web-export.md)). |
| `<dir>/page.html` | The page of the web build (= `runtime/export/page.html` with the map's name); `nob.c` fills in the rest and writes it as `build/web/index.html`. |
| `<dir>/monolith_scene.h/.c` | The scene runtime without the editor parts (see [The runtime without its editor parts](#the-runtime-without-its-editor-parts)). |
| `<dir>/<name>/` | The map package: `<name>.mapb` (the compiled map the program loads, [compiled-map.md](../compiled-map.md)), `<name>.map` (its source text, byte for byte; the program never reads it), `MAP.md`, `ASSETS.md` and every file the map references (shaders, textures, panoramas, models), plus provenance sidecars (`<file>.asset.md`), licence files in the same folders and the files a model file refers to (`.gltf`: buffers and images; `.obj`: `.mtl` and its texture maps). Only what the map references is copied, so a package's `gen/` (scripts) and `brief/` (the brief's topic files) never are. |
| `<dir>/<name>/runtime/` | The map's own code (`PlanMapCode`): its `.c` and `.h` files, the id header made fresh from the map, and every existing package file named by a string literal in them (comments left out). A literal that starts with `shaders/`, `textures/` or `models/` and names no file fails the export with `file:line`. |
| `<dir>/r3d/` | MR3D, the modified R3D monolith builds with (`submodules/mr3d`, or the `R3D_DIR` it was built with), with its vendored raylib, assimp, glad, tinycthread and uthash: only what a build needs (`R3D_KEEP` / `R3D_SKIP` in `export.c`: no `.git*`, build folders, examples, docs or test data). |
| `<dir>/prebuilt/<linux\|win\|web\|android>/lib/` | `libr3d.a`, `libraylib.a`, `libassimp.a`, `libzlibstatic.a` as monolith's `build.sh` made them from that tree, for the web also `emscripten-version.txt`, for Android `ndk-version.txt` (`PREBUILT_TARGETS`, `AddPrebuilt`: only current static Release builds; a target without them builds from source). |
| `<dir>/cmake/mingw-w64-x86_64.cmake` | The toolchain file `build.sh --win` uses. |
| `<dir>/LICENSES/` | The licence texts of monolith (MIT), R3D, raylib, assimp, uthash and nob.h (`nob.txt`: the licence block at the end of nob.h, `NobLicence`). |

## The web viewer

`viewer.c` has one `Frame()`: the loop in `main()` calls it on the desktop, the browser in a page (`emscripten_set_main_loop_arg`, after `main()` has returned; the state is a static `Viewer`). Under `#ifdef __EMSCRIPTEN__`:

- **The page decides when to start.** `page.html` checks the browser, downloads `index.wasm` and `index.data` itself (progress, whole files only), loads `index.js` and calls `main()` with the URL's parameters as `--view`, `--variation`, `--quality`. `main()` returning 1 puts its last stderr line on the page; messages write a switch as `view=` there (`SWITCH`).
- **What C asks the page** goes through the `Page…` functions (`EM_JS`, `Module.page` in `page.html`): the canvas's size and pixel ratio, whether the page has stopped the viewer, the first frame, the shot mode, whether it runs on a phone, what the fingers did.
- **Size.** raylib's web platform would take the page's size in CSS pixels on every resize event of a resizable window, so the window isn't resizable for raylib and `FollowPage` sets the size (`SetWindowSize`, `MS_ApplyRenderResolution`) once it has been the same for 0.15 s. The page's style stretches the canvas until then.
- **Input.** raylib gets it from Emscripten's GLFW; the page adds what that lacks: pointer capture (a button released outside the window), the release of buttons when the focus is lost (GLFW releases only keys), no context menu, browser shortcuts kept from the camera.
- **The WebGL context** is made by the page, before the download, as its check; Emscripten then gets the same one.
- **Errors.** `printed()` in the page reads the program's log: a shader that failed (R3D's own, or one with a map's surface shader in it), an incomplete framebuffer or `GL_OUT_OF_MEMORY` ends in a message instead of a wrong or black picture.

The shot mode (`shot=1`) and its messages: [web-shot.md](web-shot.md).

## Parts

Every plan item carries its part (`PlanItem.part`, set from `Plan.part` while that part is planned), so a part export writes exactly the full export's files of those parts, byte for byte, and the counts and sizes are kept per part.

| Part (`--export-only`) | Bit | Paths | Needs |
|---|---|---|---|
| `map` | `EXPORT_PART_MAP` | `<name>/` (package, compiled map; the unused files are listed) | the scene; compiled and loaded again in `.partial` |
| `runtime` | `EXPORT_PART_RUNTIME` | `monolith_scene.h`, `monolith_scene.c` | the repo; no map (`main.c` loads none) |
| `viewer` | `EXPORT_PART_VIEWER` | `viewer.c`, `android.h/.c`, `touch.h/.c`, `WebApp.java`, `page.html`, `build.sh`, `nob.c`, `nob.h`, `cmake/mingw-w64-x86_64.cmake` | the repo, the scene (the templates get the map's name) |
| `r3d` | `EXPORT_PART_R3D` | `r3d/`, `prebuilt/<linux\|win\|web>/lib/` | the R3D tree |
| `licences` (or `licenses`) | `EXPORT_PART_LICENCES` | `LICENSES/` (all six texts) | the repo, the R3D tree |
| (README) | only `EXPORT_PART_ALL` | `README.md` | the scene |

A map-only export needs no repo (the "needs the monolith repo" check runs only for the other parts). The full export's log line and note are the old ones; a part export's note is `exported <dir> (map: 9 files, 0.0 MB; runtime: 2 files, 0.4 MB)` (`PartsSummary`), and a command of several exports prints each export's sentence and then `exported <n> folders: <dir>, …`.

## The runtime without its editor parts

The runtime is copied without its editor parts (`StripEditor`):

- every `#ifdef MONOLITH_EDITOR` block is dropped;
- every `#ifndef MONOLITH_EDITOR` block is kept, without its directives.

So the exported files have no `MONOLITH_EDITOR` left in them; anything else fails the export.

R3D and the runtime load nothing from disk at run time besides the map package: R3D's shaders and lookup tables are compiled into the library, and raylib's default font too.

## Paths

The loader only accepts package-relative paths (no absolute paths, no `..`), so the map file is copied byte for byte and every path in it stays valid. The map file is renamed to `<name>.map` only so that the folder loads by its name. Files of the source package that nothing refers to are not copied; the export lists them.

**A map with imports** ([map-format.md](../map-format.md) §2.10): the files it imports are dependencies of the scene (`MS_Dependency`), so the copy loop copies each at its package path (`parts/lake.map` stays `parts/lake.map`; import paths are package-relative, so the renamed main file still finds them). They ship as source only, like the `.map`: step 3 below compiles the whole map, parts included, into the one `<name>.mapb`, and there is never a `.mapb` per part. The README lists them under "The compiled map". The compiled map's dependency list (`CM_DEPS`) names the parts too; the exported runtime only checks those paths and loads nothing from them.

## Nothing partial

For the whole command (`Export`, one `Job` per target):

1. Every folder is checked (`CheckJobFolder`): without overwrite it must be empty or missing; `.partial` (and with overwrite `.replaced-<stamp>`) must not exist. A second export into the same folder gets `.partial-2` / `.replaced-<stamp>-2`.
2. Every source of every export is checked before anything is written (`PlanJob`): a referenced file that is missing fails the command with the list of missing files.
3. Two exports must not write the same path: each one's paths (without overwrite its folder; with overwrite the paths it replaces) and its `.partial` / `.replaced` folders are compared as absolute paths (lexically, `AbsPath`); equal paths, or one inside the other, refuse the command.
4. Each export is written as its `.partial` (`WriteJob`); a map part's map is compiled there (`MS_Compile`) and the compiled map loaded again (no GPU) and compared.
5. Only when every `.partial` is written are they moved into place, in order (`PlaceJob`): without overwrite the `.partial` is renamed to `<dir>` (an empty `<dir>` removed first); with overwrite, per replaced path (`Job.units`): the old path, if there is one, is renamed into `<dir>.replaced-<stamp>/` at the same relative path, then the new one from `.partial` into `<dir>`. Missing folders on the way are made and recorded (`MakeParents`).
6. If a move fails, `UnplaceJob` undoes every export moved so far, last first: the new paths back into their `.partial`, the old ones back where they were, the folders it made removed (only if empty). Nothing is ever deleted outside `.partial`: the old files are only renamed.
7. Every `.partial` that is left is removed (`RemoveWritten`: only the paths of the plan, then its folders); after an overwrite that leaves only empty folders.

If writing, compiling, the check or a move fails, nothing of the command stays: every `.partial` is removed again and every old file is back in place (or, exit 2, the message names each one that is not).

### Overwrite: what is replaced

| Written path | Replaced as |
|---|---|
| `<name>/`, `r3d/`, `prebuilt/` | the whole folder (nothing old stays inside) |
| every other file (`monolith_scene.h/.c`, `viewer.c`, `page.html`, `build.sh`, `nob.c`, `nob.h`, `README.md`, `LICENSES/<file>`, `cmake/<file>`) | that file alone: a game's own files in `LICENSES/` or `cmake/` stay |

The `.replaced-<stamp>/` folder is made only when something was there to move, and the note names it. The program never deletes it.

A compiled map exports from its source text, which must be next to it and unchanged since it was compiled: every map-text file it lists (`MS_MapFileCount` / `MS_MapFileAt`: main file and parts) must be there with the size and FNV-1a 64 it was compiled from. The refusal names the file: the first one that changed (stale), else the first one that is gone (missing), so a changed or moved part is named, not the main file.

## Sources

The export reads from the repo: `PROJECT_PATH` (`runtime/`, `cmake/`) and `R3D_SOURCE_PATH`, the R3D tree `build.sh` built against. Without the repo (a copied build folder) the export fails with a message.
