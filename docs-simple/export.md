# Export and your own program

How to turn a map into a self-contained folder that builds on its own, how to update only part of a game's files, what a compiled map is, and how to load a map in your own raylib + R3D program.

## Exporting a map

Press **F9** in the editor (the open map goes to `export/<map>-<stamp>/`), or run it without a window:

```sh
./build/linux/monolith --map maps/<name> --export /path/to/out
```

Before your first export, run `./build.sh` (and `./build.sh --win` for Windows, `./build.sh --web` for the browser, `./build.sh --android` for phones) in the repo, so the prebuilt libraries the export ships are current; a target whose libraries are missing or stale is left out. The export checks every file the map uses first. A missing file stops it and nothing is written. The folder is only put in place when it is complete. The export needs the repo, so a copied build folder can't export. The editor that writes it runs on Linux only; the view-only build refuses F9. An older map must be migrated first (`/migrate-map <package>` in Claude Code).

| In the folder | What |
|---|---|
| `<name>/` | the map package: `<name>.mapb` (the compiled map the program loads), `<name>.map` (its source, never read by the program; its `note` lines stay in it, but never reach the `.mapb` or the program), `MAP.md`, `ASSETS.md`, every texture, model and shader it uses, with their licence files |
| `<name>/runtime/` | the map's own code, if it has some; the build compiles it into the viewer |
| `monolith_scene.h`, `monolith_scene.c` | the scene runtime, without the map text parser: it reads only compiled maps |
| `viewer.c` | a small example program: window, fly camera, the map's viewpoint names on screen; on a map with variations, V shows the next one (its name on screen; a short pause the first time each one is shown) and `--variation <n|name>` starts in one; `--quality low` (`medium`, `high`, `ultra`) applies a quality preset |
| `page.html` | the web page around the viewer |
| the Android and touch files | what the viewer needs to run as an app on a phone |
| `build.sh`, `nob.c`, `nob.h`, `cmake/` | the one-step build |
| `r3d/`, `prebuilt/` | the patched R3D the map was made with, and its libraries already built |
| `LICENSES/`, `README.md` | licence texts, and a README with the build steps |

### Faster loading: a texture pack

Add `--texture-pack` to the command and the export also gets `<name>/<name>.mapt`: the map's textures, ready for the graphics card. The program finds it by itself and loads much faster; the picture is the same. The file can be larger than the images, which must stay in the folder. Browsers and phones can't use it, so their builds leave it out.

```sh
./build/linux/monolith --map maps/<name> --export /path/to/out --texture-pack
```

For a map you work on, `--pack-textures maps/<name>/<name>.mapt --map maps/<name>` writes the same file. When you change a texture afterwards, that one is loaded from its image until you write the pack again.

## Building the export

Copy the folder to the machine that will build it (or stay on this one), go into it and build:

```sh
cd export/<map>-<stamp>     # or the folder you gave --export
./build.sh                  # Linux   -> build/linux/viewer
./build.sh --win            # Windows -> build/win/viewer.exe, cross-compiled with MinGW-w64
                            #   (Arch: mingw-w64-gcc, Debian / Ubuntu: gcc-mingw-w64)
./build.sh --web            # browser -> build/web/, with Emscripten (see below)
./build.sh --android        # phone   -> build/android/<map>.apk (see below)
./build.sh --android-web    # phone   -> build/android-web/<map>.apk, the web page as an app (see below)
./build/linux/viewer        # run it
```

The result is a viewer that draws the map as monolith does; the map package is copied next to the program, so `build/linux/` (or `build/win/`) can be moved anywhere as it is. With the prebuilt libraries you need only a C compiler, the C++ runtime and (on Linux) libGL and X11, and the link takes seconds. If the prebuilt libraries don't link on your system, `build.sh` builds R3D from source; that needs cmake 3.22 or newer, python3, a C++ compiler and the X11 and GL development headers. Windows builds are only compile-checked, not run by tests.

### In a browser

`./build.sh --web` makes a web page of the map. It needs Emscripten; install it once:

```sh
git clone https://github.com/emscripten-core/emsdk ~/emsdk
cd ~/emsdk && ./emsdk install latest && ./emsdk activate latest
```

Then, in the export's folder:

```sh
. ~/emsdk/emsdk_env.sh      # once in every new shell
./build.sh --web
python3 -m http.server 8000 --bind 127.0.0.1 --directory build/web
```

Open <http://localhost:8000/> to try it. (Opening `index.html` as a file doesn't work; the page tells you so.) To publish it, copy the whole `build/web/` folder to any web host. Keep its `LICENSES/` folder, and credit the files that ask for it (listed in `LICENSES/<name>/ASSETS.md`).

On a phone the page has touch controls (left thumb moves, right thumb looks around) and starts with lighter graphics; `?quality=map` shows the full look.

The keys are the same as on the desktop. Add to the address to start elsewhere: `?view=2`, `?variation=winter`, `?quality=medium` (for slower computers), or several: `?view=2&quality=medium`. The browser needs WebGL 2, as current browsers have (tested in Firefox and Brave); if something is missing, the page says what.

### As an Android app

`./build.sh --android` makes an app of the map, for phones and tablets with a 64-bit ARM processor, Android 8.0 or newer and OpenGL ES 3.0. It needs the Android SDK (a platform and the build tools, both 35 or newer), the NDK (r27 or newer) and a Java development kit (17 or newer). Android Studio installs them all.

```sh
export ANDROID_HOME=<the SDK's folder> JAVA_HOME=<a JDK>
./build.sh --android
adb install -r build/android/<map>.apk     # a phone with USB debugging on
```

The map is inside the app; it asks for no permissions. On the phone, the left thumb moves, the right one looks around, the arrows at the top change the viewpoint (and a button below them the variation), the arrows at the right go up and down. A gamepad or a keyboard works too. BACK closes the app.

| Option | Meaning |
|---|---|
| `--package <id>` | the app's identity, like `com.example.game` (default `monolith.map.<map>`) |
| `--label <text>` | the name under the icon |
| `--icon <png>` | your own icon |
| `--version <n>` | a whole number, higher for every release |
| `--quality <preset>` | how the app looks at the start: `potato`, `low` (default), `medium`, `high`, `ultra`. They are lighter than the computer's presets, and all but `ultra` draw at a lower resolution |

The app is signed with a debug key: good for trying it out, not for a store. For your own key set `ANDROID_KEYSTORE`, `ANDROID_KEYSTORE_PASS` and, when needed, `ANDROID_KEY_ALIAS` and `ANDROID_KEY_PASS` before building. Keep the key safe and out of your project. Keep `build/android/LICENSES/`, and credit the files that ask for it.

### The web page as an Android app

`./build.sh --android-web` puts the web page into an app. Use it when the normal Android app doesn't run on a phone, or when you don't want to install the NDK. It needs Emscripten and the Android SDK, and takes the same options.

| | `--android` | `--android-web` |
|---|---|---|
| Speed | faster | slower, and a longer start |
| Phones | 64-bit ARM | any processor, with an up-to-date Android System WebView |
| Size | larger | smaller |

Both apps can be on one phone.

An export keeps working when monolith changes later. To update it, export the map again; don't copy a new runtime or `.mapb` into an old export.

## Exporting only a part

To update a game that already has its own build, write only what it needs, straight into its folders:

```sh
monolith --export game/src --export-only runtime
monolith --map maps/<name> --export game/assets --export-only map
```

| Part | Writes |
|---|---|
| `map` | `<name>/`: the compiled map, source, assets |
| `runtime` | `monolith_scene.h`, `monolith_scene.c` (needs no map) |
| `viewer` | `viewer.c`, its web page and its build files |
| `r3d` | `r3d/` and `prebuilt/` |
| `licences` | `LICENSES/` |

`--export-only` takes a comma list (`runtime,map`). `--export` can be given several times in one command (each with its own `--export-only`); the command is all or nothing. A folder that isn't empty is refused unless you add `--export-overwrite`: then only the paths the export writes are replaced, and the old ones are moved (not deleted) to `<dir>.replaced-<date>_<time>/` next to it, so you can trash that folder once the new files work.

Keep the runtime and the map from the same monolith: a runtime reads only compiled maps of its own version. Build against the patched R3D with `-DMS_PATCHED_R3D`; against upstream R3D, without it (the export's README explains).

## Compiled maps

The editor works on the map text (`<name>.map`). Programs that only play a map load a **compiled map** instead: `<name>.mapb`, a binary file with the scene already parsed. A game build of the runtime has no text parser and can't read a `.map`.

```sh
./build/linux/monolith --map maps/<name> --compile maps/<name>/<name>.mapb
```

The export compiles for you. Compile again whenever the map text changes, and whenever monolith's compiled-map version changes: a `.mapb` from another monolith is refused with a message to compile it again. A failed compile leaves no half file. In the editor a compiled map loads for viewing, but edits and requests need the text. Keep the `.mapb` next to its package (paths inside are package-relative); packages made with `--new-map` already ignore it in git.

## Using a map in your own program

The exported `viewer.c` is the complete example; [examples](../examples/README.md) has more (a small game, live editing, entities, doors, variations). Copy `monolith_scene.h/.c`, `monolith_lod.h/.c`, `monolith_occlusion.h/.c`, `monolith_texpack.h/.c`, `monolith_texstream.h/.c` and the package folder into your project and call, in this order:

1. `InitWindow`, `R3D_Init`, then `MS_InitRenderer`.
2. `MS_Load(path, NULL)` with the package folder (it opens the `.mapb`).
3. `MS_ApplyEnvironment(scene)`, optionally `MS_ApplyQuality`, then `MS_ApplyRenderResolution(scene, w, h)`.
4. Every frame: `MS_Draw`, or `MS_PushLights` and `MS_DrawGeometry` inside your own `R3D_Begin` and `R3D_End`.
5. At exit: `MS_Unload` before `R3D_Close`, then `MS_ClearError`.

If the map has [code of its own](map-code.md), compile its `runtime/map.c` with your sources, call `MS_AttachMapCode` after the load, and `MS_UpdateMapCode` and `MS_DrawMapCode2D` every frame. Without them the map draws without its effects.

A failed `MS_Load` returns NULL and `MS_LastError()` says why (`file: message`). Other calls you will use:

| Call | For |
|---|---|
| `MS_Collides(scene, box)` | does a box hit a collider? (walls, floors) |
| `MS_Raycast(scene, origin, dir, maxDist)` | what a ray hits |
| `MS_FindEntity`, `MS_FindMovable`, `MS_FindGroupById` | find an object by the id the map gives it |
| `MS_SetMovablePose`, `MS_SetGroupPose` | turn a door or gate about its hinge, every frame |

Use a single-sampled window (no `FLAG_MSAA_4X_HINT`): R3D smooths the image itself, and a 4x multisampled window shows black on some drivers. The header `runtime/monolith_scene.h` documents every call. Doors and other movable objects: [movable objects](movable-objects.md).

Full reference: [docs/export.md](../docs/export.md), [docs/web-export.md](../docs/web-export.md), [docs/android-export.md](../docs/android-export.md), [docs/compiled-map.md](../docs/compiled-map.md)
