# `runtime/export/nob.c`

The build program of an exported folder ([export.md](export.md)). `--export` copies it into every export as `nob.c`, with the map's name filled in (`MAP_NAME`). This page is part of the monolith repository only; it is not copied into exports.

`./build.sh` compiles it into `build/nob` (when that is missing or older than `nob.c` or `nob.h`) and runs it with its own arguments; `build/nob` run directly rebuilds itself the same way. It is written on nob.h (next to it in the export: a single-header C library by Alexey Kutepov, MIT licence or public domain, `LICENSES/nob.txt`), which runs the commands.

## Usage

| Command | Builds |
|---|---|
| `./build.sh` | Linux x86_64 → `build/linux/viewer` |
| `./build.sh --win` | Windows x86_64 with MinGW-w64 (the cross-compiler `x86_64-w64-mingw32-gcc`, e.g. from Linux) → `build/win/viewer.exe` |
| `./build.sh --web` | The browser, with Emscripten → `build/web/` (`index.html`, `.js`, `.wasm`, `.data`, `LICENSES/`): [The web build](#the-web-build) |
| `./build.sh --android` | An Android app for 64-bit ARM, with Android's SDK and NDK → `build/android/<map>.apk` and `LICENSES/`: [The Android build](#the-android-build) |
| `./build.sh --android-web` | The web page as an Android app, with Android's SDK (no NDK) and Emscripten → `build/android-web/<map>.apk` and `LICENSES/`: [The web page as an app](#the-web-page-as-an-app) |
| `./build.sh [--win \| --web \| --android \| --android-web] --from-source` | Builds R3D, raylib and assimp from `r3d/` even when `prebuilt/` has them |

With `--android` and `--android-web` only:

| Argument | Meaning |
|---|---|
| `--package <id>` | The app's name for Android (default `monolith.map.<map>`, with `--android-web` `monolith.map.<map>.web`) |
| `--label <text>` | The name under the icon (default: the map's name as words) |
| `--icon <png>` | The icon (default: one written as XML) |
| `--version <n>` | `versionCode` and `versionName`, a whole number from 1 on (default 1) |
| `--quality <preset>` | The preset the app starts with: `potato`, `low` (default), `medium`, `high`, `ultra`; compiled into `viewer.c` as `PHONE_QUALITY`; with `--android-web` an entry of the manifest that the app passes to the page |

Any other argument, two targets at once, one of these five without an Android target, or a bad `--package`, `--version` or `--quality` exits 2.

## R3D, raylib and assimp

- When the folder has them for the target, the static libraries in `prebuilt/<linux|win|web|android>/lib/` (built by monolith from `r3d/`) are used, so only the viewer and the scene runtime are compiled.
- If linking against them fails (a compiler or C library older than the one they were built with), or with `--from-source`, they are built from `r3d/` with CMake into `build/r3d-linux/` (or `build/r3d-mingw/`): a few minutes the first time; later runs only rebuild what changed. Delete those folders to force a fresh configure.

**The map's own code:** when `<name>/runtime/map.c` is there it is compiled with the viewer (`-Wall -Wextra -Wno-unused-parameter`), for every target, and `viewer.c` gets its entry point through a define. When its `MS_MAP_CODE(...)` line names another package (after a rename), the build says what to write there. No `.c` or `.h` file goes next to the program.

The map package is copied next to the program, so `build/linux/` (or `build/win/`) can be moved anywhere as it is.

## The web build

`BuildWeb`, in this order:

1. **Emscripten's folder** (`EmscriptenDir`): the first `emcc` on `PATH` (links resolved), else `$EMSDK/upstream/emscripten`. `emcc -dumpversion` gives its version; without a working one the build explains how to install it and exits 1.
2. **Compile** `viewer.c`, `touch.c`, `monolith_scene.c`, `monolith_lod.c`, `monolith_occlusion.c` and the map's code into `build/web-obj/` with the flags of the other targets plus `-std=gnu11` (`EM_JS`) and `-fwasm-exceptions`.
3. **The package** (`PackPackage`): every file the program reads becomes one `--preload-file <file>@/<map>/<path>` argument, in name order. Map text (`.map`), `.md` files and hidden files stay out. Licence texts (by the same name rule as the export) and `ASSETS.md` go to `build/web/LICENSES/<map>/`; the export's `LICENSES/`, Emscripten's licence and musl's go to `build/web/LICENSES/`.
4. **Link** with `em++` (the flags and why: `BuildWeb`, [web-export.md](../web-export.md) §5) against `prebuilt/web/lib/` when `emscripten-version.txt` there is this Emscripten's version; else, after a failed link, or with `--from-source`, against a CMake build of `r3d/` in `build/r3d-web-<version>/`.
5. **The page** (`WritePage`): `page.html` as `index.html`, with the byte sizes of `index.wasm` and `index.data` (the page checks them) and a hash of the built files, which the page adds to their addresses.

## The Android build

`BuildAndroid`, in this order ([android-export.md](../android-export.md) §3 to §7 for the why):

1. **The tools** (`FindAndroidTools`): the NDK (`$ANDROID_NDK_HOME`, else the newest in `$ANDROID_HOME/ndk`; r27 or newer), the build tools (35 or newer) and the platform (35 or newer) of the SDK, a JDK's `jar`, `javac` and `keytool` (`$JAVA_HOME/bin`, else `PATH`). Every missing one is named, then exit 1.
2. **Compile** `viewer.c`, `android.c`, `touch.c`, `monolith_scene.c`, `monolith_lod.c`, `monolith_occlusion.c`, `monolith_texpack.c`, `monolith_texstream.c` and the map's code into `build/android-obj/` for `aarch64-linux-android26`, with `-std=gnu11 -fPIC`.
3. **Link** `libviewer.so` with `clang++` against `prebuilt/android/lib/` when `ndk-version.txt` there has this NDK's major release; else, after a failed link, or with `--from-source`, against a CMake build of `r3d/` in `build/r3d-android-<version>/`.
4. **Licences** into `build/android/LICENSES/`: the export's, the NDK's, the glue's, the map's.
5. **The manifest and the icon** (`WriteManifest`), **the assets** (`PackAssets`: `PackPackage`'s files, `files.txt`, the licences).
6. **The APK:** `CompileJava` (`javac`, `jar`, `d8`) for one empty class (`classes.dex`: Firebase Test Lab refuses an APK without it), then `PackApk`: `aapt2 compile` and `link`, `jar` for the class, the assets and the library (stored), `zipalign -P 16`, `apksigner` (`SignApk`) → `build/android/<map>.apk`.

The work folder is `build/android-obj/work/`, emptied by every build.

## The web page as an app

`BuildAndroidWeb`, in this order ([android-web-export.md](../android-web-export.md) for the why):

1. **The tools** (`FindAndroidTools`): as above, without the NDK.
2. **The page:** `BuildWeb`, as `--web`. Without Emscripten a complete `build/web/` that is already there is packed as it is, and the build says so.
3. **Licences** into `build/android-web/LICENSES/` and the APK: those of `build/web/LICENSES/`.
4. **The manifest and the icon** (`WriteManifest`): the same as the native app's, but for the activity (`monolith.WebApp`), the start preset, and two entries that keep Android's web view offline (no usage statistics, no Safe Browsing).
5. **The APK:** `CompileJava` for `WebApp.java`, then `PackApk` without a library → `build/android-web/<map>.apk`. The page's four files are in `assets/web/`.

The work folder is `build/android-web-obj/work/`, emptied by every build.

## Needs

- A C compiler and the C++ runtime (assimp is C++); on Linux the OpenGL / X11 libraries.
- Building from source also needs cmake (3.22 or newer), python3 (R3D turns its shaders into C headers at build time), a C++ compiler and, on Linux, the X11 / OpenGL development headers raylib needs:

| Distribution | Packages |
|---|---|
| Debian / Ubuntu | `libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl1-mesa-dev` |
| Fedora | `libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel mesa-libGL-devel` |
| Arch | `libx11 libxrandr libxinerama libxcursor libxi mesa` |

- `--web`: Emscripten; building from source also cmake and python3.
- `--android-web`: the Android SDK, a JDK, and Emscripten or a finished `build/web/`.
- `--android`: the Android SDK and NDK and a JDK; building from source also cmake and python3. No C compiler of the machine is used for the app itself.

## Environment

`CC`: the Linux C compiler (default `cc`); it also compiles this program. `--win` always uses `x86_64-w64-mingw32-gcc`, `--web` Emscripten's `emcc` / `em++`, `--android` the NDK's `clang`.

`EMSDK`: the emsdk folder, where `emcc` is looked for when it isn't on `PATH` (`. <emsdk>/emsdk_env.sh` sets both).

For `--android` and `--android-web`:

| Variable | Meaning |
|---|---|
| `ANDROID_HOME`, else `ANDROID_SDK_ROOT` | the SDK's folder |
| `ANDROID_NDK_HOME` | the NDK's folder (`--android` only) |
| `JAVA_HOME` | the JDK |
| `ANDROID_KEYSTORE`, `ANDROID_KEYSTORE_PASS`, `ANDROID_KEY_ALIAS`, `ANDROID_KEY_PASS` | your own signing key ([android-export.md](../android-export.md) §6). Without `ANDROID_KEYSTORE`: the debug key `$HOME/.android/debug.keystore`, made when missing |

## Output

- The progress lines (`linking against ...`, `configuring R3D ...`, `building R3D ...`, `built: ...`) on stdout.
- The compiler's own messages as it prints them.
- A failed CMake step prints its log: the configure log whole, the last 50 lines of the build log.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | built |
| 1 | a step failed |
| 2 | usage |
