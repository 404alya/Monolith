# The web export as an Android app

`./build.sh --android-web` in an export writes `build/android-web/<map>.apk`: an app that holds the finished web export (`build/web/`, [web-export.md](web-export.md)) and shows it full screen in Android's WebView. The native app is [android-export.md](android-export.md).

**Which app for what:**

| | `--android` (native) | `--android-web` (this page) |
|---|---|---|
| Speed | the faster one | slower (§8) |
| Phones | 64-bit ARM, Android 8.0 or newer, OpenGL ES 3.0 | any processor, 32-bit too; Android 8.0 or newer with an up-to-date Android System WebView |
| Needs to build | Android's SDK and NDK, a JDK | Android's SDK, a JDK, Emscripten (or a finished `build/web/`) |
| Size of the APK | larger | smaller |
| Default package | `monolith.map.<map>` | `monolith.map.<map>.web`: both fit on one phone |
| The map's own program | your own C `main` | your own C `main`, in the browser's way (a frame function) |

Take the native app where it runs. This one is for the phones it doesn't run on, for a computer without the NDK, and for showing exactly what the web page shows.

## 1. The parts

| Part | Does |
|---|---|
| `build/web/` | the page and the program, the same files that go on a web server |
| `WebApp.java` | one activity with one WebView: gives the page its files, its start arguments and a way to log; everything Android itself wants of an app |
| `nob.c`, `BuildAndroidWeb` | builds `build/web/` first, then packs and signs |

The page works without the app. It finds the app by the object `MonolithApp`, which only the app's WebView has, and has one place that asks for it (`app` in `page.html`).

## 2. The page and the app

**The app to the page: the address, nothing else.** The app loads `https://appassets.androidplatform.net/index.html?...`. That domain is reserved by Google for files inside an app and answers nobody on the internet. The start arguments (the text extra `args`, as in the native app) become URL parameters:

| Start argument | URL parameter |
|---|---|
| `--view`, `--variation`, `--quality` | the same names. Without `--quality` the app sends the preset it was built with |
| `--shot <frames>` | `shot=1&frames=<n>` |
| `--size <w> <h>` | `width`, `height` |
| `--effect-time <s>` | `time` |
| a Game Loop start (Firebase Test Lab) | `tour=1` |

Any other argument ends the app with a message, as in the native app.

**The page to the app** (`MonolithApp`, a JavaScript interface):

| Call | Meaning |
|---|---|
| `log(level, line)` | a line for the app's log, level `info`, `warn` or `error` |
| `insets()` | what the camera hole takes away, `"left,top,right,bottom"` in the screen's pixels |
| `ready()` | the first frame is on the screen |
| `failed(text)` | the page shows this message in place of the map |
| `picture(name, data)` | shot mode: a PNG, base64 |
| `done()` | shot mode or the tour is over |

**Pause and resume** need no call: the WebView is paused with the activity, and the page hears of it as of a tab that is hidden. **BACK** ends the app; the page isn't asked.

## 3. Safety

- The app has no permissions, so Android gives it no network.
- The WebView gets an answer only for `index.html`, `index.js`, `index.wasm` and `index.data` of that one address, from the APK. Every other request is answered with 404 and an error in the log, and no navigation leaves the page. So no other page can ever reach `MonolithApp`.
- Access to files and content providers is off in the WebView. `picture` writes only names made of letters, digits, `-` and `.`, into the app's own folder, and only in shot mode.

## 4. Touch in the page

`touch.c` is the native app's. It wants events, because on a slow phone a tap begins and ends between two frames, so the page collects them:

- A listener for `pointerdown`, `pointermove`, `pointerup` and `pointercancel` puts what a finger does (`pointerType` `touch`) into a list, in the canvas's pixels. `viewer.c` empties the list at the start of each frame (`PageNextTouch`) and calls `TouchEvent`.
- The browser's older touch events are stopped before Emscripten's GLFW hears of them, and their default action is prevented. So a finger is never also a mouse.
- **The controls are shown** on a phone from the start, on any other device from the first touch, until the mouse or the keyboard is used. With a mouse and a keyboard everything is as it was.
- A CSS pixel is Android's dp, so the controls' unit is the canvas's pixels per CSS pixel. The margins are `env(safe-area-inset-*)` in a browser and `insets()` in the app.

## 5. Quality

A phone is a device whose main pointer is a finger that can't hover (`(hover: none) and (pointer: coarse)`), or the app. `phone=1` or `phone=0` in the address decides it by hand.

| `quality=` | On a phone | Elsewhere |
|---|---|---|
| none | the phone preset `low` | the map as written |
| `potato` ... `ultra` | the phone's preset | the computer's preset |
| `phone-<preset>`, `desktop-<preset>` | that one | that one |
| `map` | the map as written | the map as written |

Where a phone preset only stretches its picture linearly (up to `medium`), the canvas gets fewer pixels and the page's style stretches it (`PageSetScale`), as the native app does with its window. In shot mode the canvas keeps the size asked for.

**The two steps in R3D** (no min/max test for the sun's shadow, ambient programs without what is off) depend on the same answer: the program tells R3D before `R3D_Init` that it draws on a phone (`R3D_HINT_PHONE_GPU`).

## 6. The app on Android

| | |
|---|---|
| Android | `minSdkVersion` 26, `targetSdkVersion` 35, as the native app |
| Android System WebView | version 95 or newer (WebAssembly's exception handling); the page checks for itself what it needs. Google Play keeps it up to date |
| Permissions | none. Android gives such an app no network, and the WebView answers the page's requests from the APK all the same |
| Processor | any: the APK holds no machine code |
| Screen | landscape, both ways round; no bars; the picture goes under the camera hole; the screen stays on |
| In the background | the WebView is paused (`onPause`): no frame is drawn. Coming back, the picture goes on where it was |
| BACK | ends the app |
| WebView missing, switched off, too old, or stopped by the system | a plain sentence on the screen that says what to do |
| Firebase Test Lab | a Game Loop start shows every viewpoint of every variation for three seconds and ends. Any error on the way ends the app as a crash, because only a crash fails such a test |

`WebApp.java` uses nothing but Android itself: no androidx, no Gradle. Google's helper for files inside an app (`WebViewAssetLoader`) is in androidx, so the few lines it takes are written out.

**Kept shadows are drawn twice.** While shaders are still being compiled, the WebView loses some of what is drawn, and reports no error. It showed in the first frames after an install, when the phone has no compiled shaders yet. Most of a picture is drawn again in the next frame, but shadow maps are drawn once and kept: a dark patch near the camera, or trees without a shadow, stayed until the app was started again. The native app on the same phone doesn't have this.
The cause inside the WebView is not known. Waiting for the GPU after every pass, linking every program twice and binding a texture to every empty unit didn't help, and making the compiling slow in a computer's browser didn't show it. So on a phone the page has everything that is kept drawn a second time after two frames, also after a switch to another variation (`MS_DrawKeptAgain`): the shadow maps of the sun and the lights, the fog's cache, the sky's light and the reflection probes. The loading screen stays until then.

## 7. What the WebView refuses

The WebView checks a page's drawing with an older part of Chromium than the browsers do (`Renderer: WebKit WebGL`, not ANGLE). It refuses two things that OpenGL ES, and WebGL in the browsers, allow:

| Refused | Where R3D does it |
|---|---|
| a draw that reads one level of a texture and draws into another level of it | the depth pyramid, downsampling of normals and radiance, bloom, SSR |
| a framebuffer with a level below its texture's `GL_TEXTURE_BASE_LEVEL` ("incomplete") | the same passes, when they start the next frame |

Without an answer to both, `tests/phone` logs 38 errors on the test phone and its pictures are wrong.

R3D tries the second when it starts, and takes the answer for both: the WebView is the only one known to refuse either. Where it is refused, those passes read a copy of the level; elsewhere (the browsers, the native app, the desktop) nothing changes.

The WebView also logs up to 256 lines "there is no texture bound to the unit 6" at a start. They are warnings; the pictures are right all the same (§8).

## 8. Results

One phone was tested: realme RMX3710, Mali-G52 MC2, Android 15, WebView 159 (2026-12-31). **No other phone was tried**, none with a Qualcomm GPU and none with 32 bits.

**Pictures.** The app on its first start after an install (`phone-shot --all`) against the same page in a computer's browser as a phone (`web-shot`, `phone=1`, RTX 4050), both 1600 x 900, the map as written. Pixels that differ, per picture; no picture had an error:

| Package | Pictures | More than 2 | More than 16 | Largest |
|---|---:|---:|---:|---:|
| `tests/phone`, day and night | 18 | 768 – 23 743 | 9 – 462 | 72 |
| `tests/shapes` | 7 | 401 – 838 | 0 – 9 | 31 |
| `tests/models` | 2 | 7 527 – 10 020 | 2 – 11 | 34 |
| `tests/variations`, 4 variations | 15 of 16 | 98 – 4 254 | 0 – 14 | 30 |
| `pine_forest`, 3 variations | 15 | 3 – 3 457 | 0 – 107 | 76 |
| `voxel-test` | 4 of 6 | 1 082 – 8 906 | 117 – 1 203 | 97 |
| **`tests/variations` "night", view 1** | 1 | 5 688 | 1 616 | 24 |
| **`voxel-test`, views 4 and 5** | 2 | 110 445, 245 884 | 66 106, 102 996 | 59, 91 |

Between 31 and 77 % of a picture's pixels differ at all, nearly all of them by 1 or 2: the phone rounds differently. What is left beyond that has the causes the native app has too (`docs/android-export.md` §13): single pixels at edges and in reflections, and the pictures in bold, where a light's `clip` box ends in the plane of a wall or a floor.

**Speed and memory.** `tests/phone`, viewpoint 1, 2400 x 1080, below 36 °C, the running app, native app / this one:

| Preset | Frames a second | Memory, MB | Start to the first picture, s |
|---|---:|---:|---:|
| `potato` | 29.1 / 16.2 | 851 / 783 | 2.2 / 15.2 |
| `low` (the default) | 22.7, 21.5 / 15.3, 15.0 | 875, 868 / 811, 809 | 3.2, 2.2 / 13.2, 13.2 |
| `medium` | 15.0 / 9.3 | 878 / 923 | 4.2 / 17.2 |
| `high` | 8.2 / 4.5 | 1152 / 1179 | 5.2 / 21.2 |
| `ultra` | 3.3 / 2.1 | 1346 / 1403 | 6.2 / 23.2 |

The page reaches 55 to 70 % of the native app's frames and takes about five times as long to start, nearly all of it for compiling shaders. The very first start after an install takes longer still.

**Twenty times** to the home screen and back: the same process, no error, memory steady.

**Size of the APK, MB:** `tests/phone` 1.8 (native 6.9), `pine_forest` 3.3 (8.4), `monolith` 40.4 (45.5).

**The largest maps:** `monolith` and `hysteria` (204 124 boxes) load without errors. `liminal_voxel` (559 432 boxes) doesn't crash, but took 231 s to its first picture: too large for this kind of app.
