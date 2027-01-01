# Android export

How an exported map runs as a native Android app (the web page as an app, slower but for more phones: [android-web-export.md](android-web-export.md)): the design, the build and its limits. The short build steps: [export.md](export.md#on-android). The test tool: [code/phone-shot.md](code/phone-shot.md). R3D's side: the MR3D commits "Run on WebGL 2", "Run on Android phones with four render targets" and "Run on Android as a native app".

`./build.sh --android` in the export writes `build/android/<map>.apk`: the exported viewer as an app for 64-bit ARM phones, drawing with **OpenGL ES 3.0**, with the map inside it.

## 1. What it needs

| To | Needs |
|---|---|
| Build | the Android NDK, r27 or newer; the Android SDK's build tools, 35 or newer; the SDK's platform 35 or newer; a Java development kit (17 or newer) with `jar`, `javac` and `keytool` |
| Build from source (`--from-source`, or no usable prebuilt libraries) | also cmake (3.22 or newer) and python3 |
| Run | a phone or tablet with a 64-bit ARM processor (`arm64-v8a`), Android 8.0 or newer, OpenGL ES 3.0 and `EXT_color_buffer_float` |

The export's build finds the tools through the environment:

| Variable | Meaning |
|---|---|
| `ANDROID_HOME` (else `ANDROID_SDK_ROOT`) | the SDK's folder. The newest build tools and platform in it are taken |
| `ANDROID_NDK_HOME` | the NDK's folder. Without it: the newest one in `$ANDROID_HOME/ndk` |
| `JAVA_HOME` | the JDK. Without it `jar`, `javac` and `keytool` are taken from `PATH` |

A missing tool stops the build with a message that names it. Android Studio installs them all (Settings, Android SDK: a platform, the build tools, "NDK (Side by side)"); it brings a JDK in its `jbr/` folder. The JDK's version isn't checked by the build.

`./build.sh --android` in the monolith repository builds only the libraries an export ships (R3D, raylib and assimp, into `submodules/mr3d/build-android/lib`). It needs the NDK alone. The editor has no Android build.

## 2. One set of sources, two switches

A browser and a phone both draw with OpenGL ES 3.0 and take the same path through R3D ([web-export.md](web-export.md) §2 and §3).

| Where | Switch | Meaning |
|---|---|---|
| C in R3D | `R3D_GLES`, defined by `external/gles/glad.h` | what OpenGL ES 3.0 lacks: the browser and Android |
| C in R3D | `R3D_WEB`, defined by the same header under Emscripten | only what a browser adds: its own header, the names of its extensions |
| C in the runtime | `MS_GLES`, set by `__EMSCRIPTEN__` or `__ANDROID__` | OpenGL ES 3.0 |
| C in the viewer | `__ANDROID__` | the app |
| GLSL | `GL_ES` | GLSL ES defines it |

Android differs from the browser in these places:

| Place | On Android |
|---|---|
| Dual-source blending (fog in one pass) | the extension is `GL_EXT_blend_func_extended` |
| Buffers | OpenGL ES can map them; a browser can't |
| Cube map arrays | OpenGL ES 3.2 has them, so there R3D uses them (shaders as GLSL ES 3.20). On ES 3.0 and 3.1 the browser's way: a 2D array, and the face chosen in the shader |
| The sun shadow's min/max test | left out: the same picture, faster on the phone (§14) |
| The ambient pass | programs without what a frame has switched off (screen-space occlusion, the baked occlusion volume) |
| Clearing the G-buffer | each target right before it is first drawn into, so that a GPU that works in tiles doesn't store and reload it (also in a browser with four render targets) |
| R3D's GPU profiler | compiled into the prebuilt libraries, off until `--time` turns it on. It needs `GL_EXT_disjoint_timer_query`. Libraries built from source by the export have no profiler |

What a phone's driver lacks has the same answer as in a browser: two rounds for the G-buffer on a GPU with four render targets, 32-bit floats without `EXT_texture_norm16`, two fog passes without dual-source blending, the clamped depth written by the shadow shader without `EXT_depth_clamp`. Textures aren't compressed at load: OpenGL ES 3.0 has no BC7.

raylib is built with `PLATFORM=Android` and `OPENGL_VERSION="ES 3.0"`, with changes of ours (in MR3D):

| Change | Why |
|---|---|
| An OpenGL ES 3 context (it asked for ES 2) | R3D needs ES 3.0 |
| `InitWindow` returns when the graphics device can't be made; `IsWindowReady` is false | it waited for ever |
| The context stays current on a surface of one pixel when the window goes away | loading can go on in the background |
| `glDrawBuffers`, not the extension's `glDrawBuffersEXT` | Android's library doesn't have it |
| `fopen`: an absolute path is a file; a relative one is read from the working folder first, then from the APK | the unpacked map is read like any folder |
| 64 small batch buffers instead of one (as for the web) | phones wait when a buffer is written again while a draw still uses it |

## 3. The build, step by step

`./build.sh --android [--from-source] [--package <id>] [--label <text>] [--icon <png>] [--version <n>] [--quality <preset>]`

1. **Tools.** The NDK, the build tools, the platform and the JDK are looked for (§1). `--package`, `--version` and `--quality` are checked (a wrong one exits 2), `--icon` must be a file.
2. **Folders.** `build/android/LICENSES/` and `build/android-obj/work/` are emptied.
3. **Compile** `viewer.c`, `android.c`, `touch.c`, `monolith_scene.c`, `monolith_lod.c`, `monolith_occlusion.c`, `monolith_texpack.c`, `monolith_texstream.c` and the map's `runtime/map.c` (when it has one) with the NDK's `aarch64-linux-android26-clang`: the flags of the other targets plus `-std=gnu11 -fPIC`.
4. **Link** one shared library, `libviewer.so`, with `clang++` (assimp is C++; its C++ library is linked inside). Against `prebuilt/android/lib/` when `ndk-version.txt` there names the same major release as this NDK; otherwise, after a failed link, or with `--from-source`, against a CMake build of `r3d/` in `build/r3d-android-<version>/`.
5. **Licences.** The export's `LICENSES/`, the NDK's notice (`android-ndk.txt`), the glue's (`native_app_glue.txt`) and the map's go to `build/android/LICENSES/`, and into the APK.
6. **Manifest and icon** are written into the work folder (§4).
7. **Assets.** The map's files are copied to `assets/files/`, with their list `assets/files.txt` (§7).
8. **The APK.** `aapt2` makes it from the manifest and the resources, `javac` and the build tools' `d8` make `classes.dex` from one empty class (§4, `hasCode`), `jar` adds it, the assets (compressed) and the library (stored as it is), `zipalign` aligns it (`-P 16`).
9. **Sign** with `apksigner` (§6).

Then `adb install -r build/android/<map>.apk` installs it on a phone with USB debugging on.

## 4. The APK

| In the manifest | Value | Why |
|---|---|---|
| `minSdkVersion` | **26** (Android 8.0) | from here on icons have one format (adaptive, drawn from XML: no pictures in five sizes), and the libraries are built for it |
| `targetSdkVersion` | **35** | what Google Play asks of new apps |
| `uses-feature` | OpenGL ES 3.0 required; a touchscreen not required | |
| Permissions | **none** | the app uses no network and no files but its own |
| `hasCode` | `true` | The app is **C alone**; its `classes.dex` holds one empty class that nothing uses, because Firebase Test Lab refuses an APK without one ("One of your APKs that should contain code has none"). Android's `NativeActivity` loads `libviewer.so`. The few things that only Java has (the window's bars, the camera hole, the start arguments) are called from C through JNI |
| `extractNativeLibs` | `false` | the library is mapped into memory straight from the APK |
| `debuggable` | `true` with the debug key, `false` with a key of your own | |
| `allowBackup` | `false` | |
| `isGame`, `appCategory` | a game | |
| Activity | `sensorLandscape`, `singleTask`, not resizeable, a full-screen theme with a black background | landscape either way up |
| Display cutout | `shortEdges` (Android 9 and later) | the picture goes under the camera hole |

**16 KB pages.** Phones with 16 KB memory pages load nothing that is laid out for 4 KB. The library is linked with `-Wl,-z,max-page-size=16384` and the APK aligned with `zipalign -P 16`.

The APK holds code for `arm64-v8a` only.

## 5. Name, label, icon, version

| Switch | Default | Rules |
|---|---|---|
| `--package <id>` | `monolith.map.<map>`: the map's name in small letters, other characters as `_`, `m` in front when it doesn't start with a letter | two or more parts joined by dots, each a letter first, then letters, digits and `_` |
| `--label <text>` | the map's name as words: `_` and `-` as spaces, a capital first | the name under the icon |
| `--icon <png>` | three blocks on a dark ground, written as XML | copied as `mipmap-xxxhdpi/icon.png` |
| `--version <n>` | 1 | a whole number from 1 on; it is both `versionCode` and `versionName`. Higher for every release |
| `--quality <preset>` | `low` | the preset the app starts with (§8): `potato`, `low`, `medium`, `high`, `ultra` |

The package name is the app's identity on a phone and in a store. Choose your own before you publish: `phone-shot` starts only `monolith.map.*` apps.

## 6. Signing

| Case | Key |
|---|---|
| Default | the **debug key** `~/.android/debug.keystore`, which Android's tools on a computer share. It is made when there is none |
| Your own | only through environment variables |

| Variable | Meaning |
|---|---|
| `ANDROID_KEYSTORE` | the keystore file |
| `ANDROID_KEYSTORE_PASS` | its password (required with `ANDROID_KEYSTORE`) |
| `ANDROID_KEY_ALIAS` | the key's name, when the store needs it |
| `ANDROID_KEY_PASS` | the key's own password, when it has one |

`apksigner` reads the passwords from the environment itself, so they show in no list of processes. A key of your own is never copied into the repository, the export or the APK's folder. Keep it safe: an app signed with another key can't replace one that is installed.

An app signed with the debug key is for trying out, not for a store.

## 7. Files and unpacking

The program opens files by path, and an APK's assets are no folder. So the app unpacks the map once into its own data folder and works there.

| In `assets/` | What |
|---|---|
| `files/<map>/...` | the map's files as the program reads them |
| `files.txt` | a number made from the files' names, sizes and content (FNV-1a), the bytes of all of them, then a line `<bytes> <path>` for each |
| `LICENSES/` | the licence texts |

**Left out**, as for the web: map text (`.map`), `.md` files, hidden files, the map's `runtime/` code (compiled in) and licence texts. The licence texts and `ASSETS.md` are in `LICENSES/<map>/` instead. Whoever passes the app on shows the credits of CC-BY files.

At a start:

1. `<data>/files.done` holds the number of the build whose files are unpacked. The same number: the app goes to `<data>/files` and loads.
2. Another number, or none (a first start, an update, an unpacking that was cut off): `files.done` and `files/` are removed, the free space is checked (the files and 16 MB), every file is unpacked and its size checked. A progress bar shows it.
3. `files.done` is written last, after the files are on the disk.

The working folder is `<data>/files`, so `MS_Load("<map>", ...)` finds the map as on the desktop. The map is then on the phone twice: in the APK and unpacked.

## 8. The viewer on a phone

The app takes the whole screen, with the status and navigation bars hidden (a swipe from the edge shows them for a moment), and keeps the screen on. It shows no frame rate and no help text.

**Touch.** Several fingers at once.

| Where | Does |
|---|---|
| Left 45 % of the screen | a stick appears where the thumb lands. Full speed at its ring (52 dp), fast from 1.7 times that far |
| The rest | drag to look around |
| Top, `<` name `>` | the previous or next viewpoint |
| Below it (a map with variations) | the variation's name; tap for the next one |
| Right edge, two arrows | up and down, while held |

**Quality.** A phone's GPU has a fraction of a computer's speed and often more pixels to fill, so the app's presets are its own (`MS_QualityPresetMobile`), and it starts with `low`:

| Preset | The computer's preset it is made from | Drawn at | Scaled up |
|---|---|---:|---|
| `potato` | potato | 0.4 | linear |
| `low` (default) | potato | 0.5 | linear |
| `medium` | low: with the volumetric fog and reflection probes | 0.5 | linear |
| `high` | medium, without SSR | 0.67 | bicubic |
| `ultra` | high | 1 | |

Where the picture is only scaled linearly (up to `medium`), the app's window itself has the fewer pixels and the display's hardware scales it (`AndroidWindowSize`): the same picture without a pass over the whole screen. The buttons are drawn at that resolution too.

`desktop-<preset>` is the computer's own, `map` the map as written. The app has no button for the preset: it is chosen at the build or in the start arguments.

A button takes a touch a little around it (5 dp). Speeds are the desktop's: 6 m/s, fast 24 m/s.

**Gamepad:** the left stick moves, the right one looks, the triggers go down and up, the shoulder buttons change the viewpoint, the upper face button the variation, a press on the left stick goes fast.

**Keyboard:** `W A S D`, `E` / `Q`, `SHIFT`, `LEFT` / `RIGHT`, `V`, as on the desktop.

**Mouse:** looking around with the right button doesn't work in the app.

**Camera hole and round corners:** the picture goes under them; the buttons keep clear of the area the system reports (Android 9 and later).

**Start arguments** go to the app as the text extra `args`, separated by `|`:

```sh
adb shell am start -n <package>/android.app.NativeActivity --es args '--view|2|--quality|medium'
```

| Switch | Meaning |
|---|---|
| `--view <n>`, `--variation <n\|name>`, `--render-scale <f>` | as on the desktop ([command-line.md](command-line.md#the-exported-viewer)) |
| `--quality <preset>` | a phone's preset, `desktop-<preset>` or `map` (above) |
| `--gl-debug`, `--finish` | as on the desktop. The other window switches have no effect |
| `--shot <frames>` | shot mode: pictures into the app's folder instead of the flight, then the app closes. `--view all` and `--variation all` go through all of them |
| `--size <w> <h>` | shot mode: the picture's size (default 1600 × 900) |
| `--effect-time <seconds>` | shot mode: where the clock of the map code's effects stands (default 0) |
| `--time <n>` | shot mode: after each picture, time `n` frames, each until the GPU is done, and log mean, median, best and worst; then each pass's GPU time when the profiler works |

[code/phone-shot.md](code/phone-shot.md) drives the shot mode.

## 9. Life cycle

| Event | What happens |
|---|---|
| Start | graphics device; check for `EXT_color_buffer_float`; unpack; load; two frames that compile the shaders; the flight |
| Home, a call, the lock key in the flight | the app waits and draws nothing; it goes on where it was when it has the focus again |
| The same while the map loads | the load goes on, on a surface of one pixel. Unpacking waits until the app is back |
| **BACK** | the app ends |
| The system needs memory | it may stop the app; the next start begins anew |

**The process ends with the app.** Android would keep it and call into the same library again at the next start, with every static variable as it was left. So the viewer finishes the activity, waits for the system to take it down, and ends its process. Nothing is freed one by one.

During the load every line that raylib, R3D or the runtime logs also answers the system's messages, so a long load isn't taken for an app that doesn't respond.

## 10. Messages

The app's log is read with `adb logcat` (tags `viewer` and `raylib`). What stops the app is also shown on the screen, until BACK is pressed.

| Message | Cause |
|---|---|
| This phone's graphics driver has no OpenGL ES 3.0 | no context of that version. Without a window it is only in the log |
| ... can't draw into the image formats this app needs | `EXT_color_buffer_float` is missing |
| Not enough space: the map needs ... MB, ... MB are free. | unpacking |
| ... is missing / is damaged in the app. Install it again. | the APK's files don't match its list |
| This phone can't draw the map: ... | the first error line of the log, for example a shader the driver refuses |
| The loader's `file: message` | the map didn't load |
| The map has no viewpoint "..." or no variation "...". | `--view` / `--variation` |

A wrong `--quality` or an unknown switch is found before the window opens: the app ends, and only the log says why.

**In Firebase Test Lab** (the system setting `firebase.test.lab` is `true`) every message of this table, and any error logged after the load, ends the app with a crash that carries the text. Test Lab fails a run only for a crash: with the message on the screen it would call the run passed.

Use the **Game Loop** test there, not Robo: Robo finds no buttons to press and ends after some 15 seconds, possibly before a slow phone has loaded the map, and still says "Passed". Started as a Game Loop, the app shows every viewpoint of every variation for 3 seconds, logs `viewer: test loop done` and ends. A picture that is wrong without an error passes either way: look at the video.

A log line `viewer: the last start ended while the map was loading: too little memory?` means the system stopped the app during a load.

## 11. A program of your own

The build compiles `viewer.c` with `android.c` and `touch.c`. Your own program takes the viewer's place. It keeps a plain `main()`, which raylib calls on Android, and uses these calls (`android.h`):

```c
int main(void)
{
    AndroidBegin();                          // full screen; answers the system while loading
    InitWindow(0, 0, "game");                // the whole screen
    if (!IsWindowReady() || !AndroidUnpack()) return AndroidFail(AndroidError());
    MS_Scene *scene = MS_Load("<map>", NULL);    // the files are in the working folder now
    // ... R3D_Init, MS_InitRenderer, the load's other calls (export.md)
    AndroidLoaded();                         // the load is over
    // ... the loop; leave it on IsKeyPressed(KEY_BACK)
    AndroidEnd(0);                           // in place of return
}
```

| Call | For |
|---|---|
| `AndroidArguments` | the start arguments, as `argc` / `argv` |
| `AndroidTouch` with the controls of `touch.h` | touches as events, so that a tap shorter than a frame counts |
| `AndroidWindowSize` | the size for `InitWindow` when the program draws at a fraction of the display's resolution |
| `AndroidUnit`, `AndroidInsets` | pixels per dp; what the camera hole takes away |
| `AndroidKeepAwake` | the screen stays on |
| `AndroidLoadBegins` | says whether the last load was cut off |

**Writing files.** Use an absolute path (from `GetAndroidApp()->activity->internalDataPath`). A relative path written through raylib goes to the app's data folder, while a relative path is read from `files/` inside it. `files/` is removed when the app is updated.

The manifest names the library `viewer`; the output's name and the package come from the build's switches.

## 12. Limits

- 64-bit ARM only: no 32-bit phones, no x86 devices.
- One APK per map, with the map inside. No app bundle (`.aab`) is made; Google Play asks for one for new apps.
- The sampler limits of the web export apply ([web-export.md](web-export.md) §6), and so does its note on `EXT_depth_clamp`.
- The sun's shadow map size is limited by the GPU's texture size.
- The app is landscape only. Turned from one landscape side to the other, the buttons move to the new side's margins within a second.
- A mouse can't look around (§8).

## 13. Pictures against the desktop

One phone was tested: realme RMX3710, Mali-G52 MC2, OpenGL ES 3.2, Android 15. `phone-shot --all` against `monolith --shot` (RTX 4050), both 1600 × 900, the map as written, the effect clock at 0, the map's own code running on both sides. Pixels out of 1 440 000 whose largest channel differs by more than 2 and by more than 16 of 255, the range over the pictures of each package:

| Package | Pictures | More than 2 | More than 16 | Largest |
|---|---:|---:|---:|---:|
| `tests/phone`, day and night | 18 | 790 – 23 839 | 10 – 468 | 72 |
| `tests/shapes` | 7 | 622 – 2 145 | 0 – 5 | 30 |
| `tests/models` | 2 | 7 536 – 11 244 | 2 – 12 | 34 |
| `tests/variations`, 4 variations | 15 of 16 | 81 – 4 249 | 0 – 6 | 28 |
| `pine_forest`, 3 variations | 15 | 5 – 20 021 | 0 – 107 | 75 |
| `voxel-test` | 4 of 6 | 1 310 – 14 593 | 119 – 1 224 | 97 |
| **`tests/variations` "night", view 1** | 1 | 6 413 | 1 869 | 24 |
| **`voxel-test`, views 4 and 5** | 2 | 125 200, 258 727 | 75 705, 112 087 | 59, 91 |

About half of all pixels differ by 1: the phone rounds differently. Two runs of one app are identical.

**The three in bold** have one cause, and it is in the maps: a light's `clip` box ends exactly in the plane of a wall or a floor. Whether a pixel of that surface lies inside the box is then decided by the last bit of its position, and the desktop decides it by chance too: the ragged dark wedges on the walls of `voxel-test`'s rooms are there as well, in another shape. With the boxes a little larger (2 cm; 10 cm below the floor in `tests/variations`) the same pictures differ in 42, 21 and 0 pixels by more than 16. **Let a clip box end inside the wall, not on its surface.**

What is left are single pixels: the edges of leaves, reflections in wet ground (SSR marches through the depth buffer), and places where two surfaces lie in the same plane (R3D patch 67).

**A Qualcomm phone** (Pixel 5, Adreno 620, OpenGL ES 3.2, Android 11, in Firebase Test Lab, 2026-12-31) draws all 18 views of `tests/phone` without an error, and they look like the Realme's in the video; its pixels were not compared. Its driver needs three things done another way (`submodules/mr3d/external/gles/glad.h`, `shaders/include/ubo/light.glsl`). At `low` it drew 6 to 22 frames a second while the video was recorded.

## 14. Speed and memory

The phone of §13, its screen at 2400 x 1080, viewpoint 1, 2026-12-30. Frames a second of the running app, as the system's compositor counted them (two rounds):

| Preset | `tests/phone` | `pine_forest` | `monolith` |
|---|---:|---:|---:|
| `potato` | 28.7, 27.9 | 33.2, 28.8 | 24.7, 24.7 |
| `low` (the default) | 21.7, 21.3 | 24.1 (one round) | 18.4, 17.8 |
| `medium` | 15.3, 15.3 | 15.0, 15.0 | 11.5, 11.6 |
| `high` | 8.6, 8.4 | 7.5, 7.4 | 6.4, 6.4 |
| `ultra` | 3.4, 3.5 | 3.9, 3.7 | 3.2, 3.1 |

**This phone doesn't reach 60 frames a second at any preset.** The time follows the number of pixels drawn, but even at a quarter of the resolution (600 x 270) `tests/phone` runs at 42: the renderer's passes over the whole picture take longer than such a frame allows. A faster phone gets further; a map with few lights, no fog banks and no volumetric fog helps on every phone.

**Memory** (the app's whole share, at its peak): 0.5 to 0.9 GB at `low`, 1.4 to 1.95 GB at `ultra` for the three maps above.

**The largest maps**, each opened once, `low` at full resolution: all draw without errors.

| Map | ms a frame | Memory | Load + first frames |
|---|---:|---:|---:|
| `hysteria-whitespace` | 111 | 0.66 GB | |
| `hysteria` | 325 | 1.29 GB | 6.3 + 6.9 s |
| `neon_district` | 758 | 2.6 GB | 8.9 + 4.5 s |
| `liminal_voxel` | 1 434 | 2.1 GB | 13.6 + 31.2 s |

**Leaving and coming back** (home, lock, turning the phone, BACK and a new start) was tried by hand: the picture came back each time, without an OpenGL error, and the memory stayed at about 0.89 GB.
