# Web export

How an exported map runs in a browser: the design, its limits and what was measured (2026-12-12). How to build and host the page: [export.md](export.md). The test tool: [code/web-shot.md](code/web-shot.md). R3D's side: the MR3D commit "Run on WebGL 2".

An exported map runs in a browser on **WebGL 2** (OpenGL ES 3.0 through Emscripten): `./build.sh --web` in the export writes `build/web/` (`index.html`, `.js`, `.wasm`, `.data`), which any static web server can serve without special headers.

## 1. One set of sources, two switches

| Where | Switch | Why this one |
|---|---|---|
| C in R3D, what OpenGL ES 3.0 lacks | `R3D_GLES`, defined by `external/gles/glad.h` | That header replaces desktop `glad.h` in an Emscripten or Android build, so every file that uses OpenGL has it. No flag to pass, nothing to mismatch. The Android app takes the same path ([android-export.md](android-export.md)) |
| C in R3D, what only a browser adds | `R3D_WEB`, defined by the same header under Emscripten | Its own header and the names of its extensions |
| C in the runtime, what OpenGL ES 3.0 lacks | `R3D_GLES` | Set by `__EMSCRIPTEN__` or `__ANDROID__` |
| C in the runtime and the viewer, what belongs to the page | `__EMSCRIPTEN__` | The compiler defines it |
| GLSL | `GL_ES` | GLSL ES defines it |

- **`external/gles/glad.h`** includes `<GLES3/gl3.h>` and adds what shared code names beyond it: unused enums, and 1D textures and cube map arrays mapped to 2D textures and 2D arrays inside the GL calls. A desktop call without an equivalent is left out, so using one is a compile error.
- **`shaders/generic/es_prelude.glsl`** replaces the line `#version 330 core` of every shader, at the one place R3D compiles shaders (`compile_shader`): version, precisions, `noperspective` defined to nothing (it is used only on full-screen triangles, where it changes nothing). Map surface shaders and the runtime's built-in shader strings go through the same place.
- **`shaders/include/lib/cube_array.glsl`**: cube map arrays (§3).

`check_r3d_shaders.py --es` compiles every shader and variant this way with `glslangValidator`, and fails one that uses more than 16 samplers (§2).

## 2. What WebGL 2 lacks, and the answer

| Problem | Answer |
|---|---|
| GLSL 3.30 against ES 3.00 | The prelude; explicit int-to-float conversions in 6 shaders (the desktop image stays identical) |
| Map surface shaders, the runtime's shader strings | No shader of a map in `maps/`, the tests or the examples needed a change. `check_surface_shader.py --es` checks them; one that fails anyway ends in the page's message |
| Cube map arrays | 2D arrays, six layers per cube, edges filtered in the shader (§3) |
| 32 texture units, 16 per fragment shader | A fixed table gives each sampler a unit from 1 to 31 (`WEB_SAMPLER_UNITS`); samplers no program uses together share one. Most in one fragment shader: 16 (`ambient.frag`, none to spare), 13 (15 with fog banks) plus the material's own in `forward.frag` (§6). One more and the program doesn't link on a Mac, so nothing is drawn there (R3D patch 66); GPUs that take 32 don't notice, so `check_r3d_shaders.py --es` and `web-shot` count them |
| Six render targets at once in the G-buffer; WebGL 2 promises four, and many Android phones have no more | There the G-buffer is filled in two rounds: four targets, then the other two for the fragments the first round left visible (R3D patch 67). A GPU with six or more does it in one, as the desktop |
| `const float X[n] = float[n](...)` doesn't compile on some Mali phones | `vec4` instead (patch 67) |
| `glGetError` waits for the GPU | Not asked after an instance upload; the browser's console has the errors |
| `GL_RGB16F` can't be rendered to | `GL_RGBA16F`; the alpha is never read |
| Render targets that build their own smaller levels | `glTexStorage2D`: ES accepts a level of a `glTexImage2D` texture only inside the sampled range. A resize makes new textures and framebuffers |
| No base vertex | The mesh's vertex offset is added to its indices at upload. No cost per draw |
| No buffer mapping | Instances are written to a heap copy and uploaded at the unmap |
| No `textureGather` | `shadow_minmax.frag`'s texel loop (the pass runs only when a shadow map changes). FXAA here doesn't use gather |
| 1D textures (bone matrices) | A 2D texture of height 1 |
| No texture swizzle; `GL_SRGB8` can't make its smaller levels | 8-bit images with one to three channels become RGBA at load |
| No mask per target (decals) | One mask for all targets: no other target's alpha is used |
| No depth copy with `glCopyTexSubImage3D` | A blit, when a shadow array grows |
| No 64-bit timer queries | The GPU profiler isn't compiled in |
| Uniform blocks | Buffers rounded up to 16 bytes, and every block gets its slot after linking: ES keeps a declared block active even when unused |
| Unsigned bone indices | Declared `uvec4` in ES; WebGL compares the types |
| No threads | The texture importer loads the images itself when no thread starts; the hidden-face pass already did |
| C++ exceptions (assimp) | `-fwasm-exceptions` (§5) |

raylib is built with `PLATFORM=Web` and `OPENGL_VERSION="ES 3.0"`, as gnu11. One local change (R3D patch 39, `rlgl.h`): its default vertex shader computes in `highp`. With raylib's `mediump`, which some GPUs run in 16 bits, lines and shapes drawn with raylib away from the map's origin were bent or vanished. And 64 small batch buffers instead of one (patch 67, `cmake/ParseConfigHeader.cmake`): phones wait when a buffer is written again while a draw still uses it.

## 3. Cube map arrays: 2D arrays with seamless edges

Omni shadows (4 size tiers), irradiance and prefilter maps. Chosen: **a 2D array with six layers per cube**, the face chosen in the shader. Color lookups near a face's edge read the neighbouring face's texels, as the hardware does. Compared on three metal spheres of roughness 0.15, 0.6 and 1 (1600 × 900, against the desktop):

| | Pixels changed | by more than 2/255 |
|---|---|---|
| Edges clamped | 62 827 (cube faces show on the rough spheres) | 717 |
| **Edges filtered in the shader** | 4 430 | 6 |

It needs as many samplers as the desktop, and probes keep working. Separate cube maps would need one sampler per cube. Omni shadows clamp at the edge (half a texel of the shadow map, less than the spread of its 8 taps).

## 4. Extensions

| Extension | Used for | Without it |
|---|---|---|
| `EXT_color_buffer_float` | every lighting target | **The page's plain message**: the map can't be drawn |
| `EXT_texture_norm16` | normals in 2 × 16 bits | 2 × 32-bit float: the same image, more memory. Tested |
| `WEBGL_blend_func_extended` | fog in one pass | Two passes. Tested |
| `EXT_depth_clamp` | sun shadows of tall casters | The shadow shader writes the clamped depth itself. Tested |
| `OES_texture_float_linear`, `EXT_float_blend` | not needed by a map without decals | |
| `EXT_texture_filter_anisotropic` | sharper textures at low angles | Off, as R3D does on the desktop |

No WebGL 2 at all is the page's plain message too. "Tested" means the same view rendered with the extension hidden from the page. Firefox 156 has neither `EXT_texture_norm16` nor `WEBGL_blend_func_extended`, so it uses those two fallbacks.

## 5. Flags that must match

The libraries (`prebuilt/web/lib/`) and the program are built with the **same Emscripten version** and:

| Flag | Compile | Link |
|---|---|---|
| `-fwasm-exceptions` | libraries and program | yes |
| no `-pthread` | libraries and program | yes |
| `-DMS_PATCHED_R3D` | program | |
| `-sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sUSE_GLFW=3` | | yes |
| `-sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=1MB` | | yes |

The exported viewer adds `-sINVOKE_RUN=0`, `callMain`, `-sENVIRONMENT=web` and `INCOMING_MODULE_JS_API`, because its page downloads the files itself and then starts `main`; a game with another page doesn't need them.

Link with `em++` (assimp is C++). A game with its own `main` uses the same list.

**Files** reach the page as one `.data` file made by `--preload-file <package>@/<name>`, so `MS_Load` is unchanged. What the program never reads stays out of it (the `.map` source and its parts, `.md` files); the licence texts go into `LICENSES/` next to the page.

## 6. Known limits

- A **blended** material with 4 samplers of its own needs 17 in one fragment shader; WebGL 2 guarantees 16. Where the browser offers no more, that material's variant computes the small BRDF table instead of reading it (at most 13/255 on a test material). No map in `maps/` has one.
- A canvas is never drawn smaller than 64 × 64 (R3D's image levels).
- Tested on one machine (§9), and `tests/phone` once on an Android phone (Mali-G52, Brave 159, 2026-12-30: no error, the picture the app of [android-export.md](android-export.md) draws). Windows, macOS, other GPUs and Safari are not tested; the limits of a Mac (16 textures) and of a phone (4 render targets) were imitated in the browser here.
- On a phone without `EXT_depth_clamp` the shadow pass writes `gl_FragDepth`, which is slow on its GPU. Moving the corners in the vertex shader instead is fast and wrong: large casters across a cascade's near plane lose their shadow (R3D patch 67).
- The sun's shadow map size is limited by the GPU's texture size (WebGL 2 guarantees only 2048; desktop GPUs have 16384 or more).

## 7. On a phone

The page takes a device for a phone when its main pointer is a finger that can't hover (`(hover: none) and (pointer: coarse)`); `phone=1` or `phone=0` in the address decides it by hand.

- **It starts with the phone preset `low`** (`MS_QualityPresetMobile`), not with the map as written. A page published before 2026-12-31 looks different on phones once it is built again: lower resolution, no fog. `quality=map` shows the map as written.
- **Touch controls**, those of the Android app: the left thumb moves, the right one looks around. A computer with a touch screen gets them from the first touch until the mouse or a movement key is used.
- The presets' names, what each means, how fingers reach the program and what R3D does differently: [android-web-export.md](android-web-export.md) §4 and §5. On a computer the pictures are the same as before, pixel for pixel.

## 8. The page's shot mode and `web-shot`

`build/tools/web-shot <export>/build/web --view <n> --out <png>` serves the folder on 127.0.0.1, starts a browser headless with a fresh profile under the scratch folder (`~/tmp-work`), and exits 1 on a timeout, an error in the page or a rejected WebGL call. No other program or command starts a browser.

| URL parameter | Meaning |
|---|---|
| `view`, `variation`, `quality` | As the desktop viewer's switches. Without `quality` the map is drawn as written (on a phone: §7). In shot mode `view=all` and `variation=all` go through all of them |
| `time` | The clock of the map code's effects stands at this many seconds. In shot mode it stands at 0 without it. |
| `shot=1` | Shot mode: draw 30 frames (`frames=<n>`: n) at `width` × `height`, send the canvas, stop. The map's own code is not updated, so that a map with moving parts gives the same picture every time (as `monolith --shot`) |
| `without=EXT_a,EXT_b` | Shot mode only: hide these extensions from the page (tests the fallbacks) |

In shot mode, and only there, the page posts to its own server: `_shot/log` and `_shot/error` (one line each; an error fails the run), `_shot/frame?variation=<v>&view=<n>` (the canvas as PNG), `_shot/done`. The WebGL renderer's name is in the log, so a software renderer is noticed.

## 9. Results (2026-12-12)

RTX 4050 Laptop GPU, driver 615.71.09, Linux, 1600 × 900, `ultra`. Every viewpoint in every variation, each in a page of its own, against the desktop shot: **92 pictures, no WebGL or shader error.** The worst picture of each package, of 1 440 000 pixels, in Brave 153 (Chromium, ANGLE on OpenGL ES):

| Package | Pictures | Pixels changed | by more than 2/255 | Largest difference | Download, uncompressed |
|---|---|---|---|---|---|
| `hysteria` | 5 | 4452 | 282 | 37/255 | 18 MB |
| `hysteria-whitespace` | 24 | 1892 | 5 | 21/255 | 5.1 MB |
| `monolith` | 14 | 6021 | 156 | 32/255 | 45 MB |
| `pine_forest` | 15 | 8717 | 13 | 17/255 | 5.7 MB |
| `voxel-test` | 6 | 5698 | 33 | 24/255 | 4.4 MB |
| `tests/models` | 2 | 4838 | 19 | 11/255 |  |
| `tests/variations` | 16 | 4961 | 2 | 11/255 |  |
| `tests/shapes` | 7 | 1629 | 4 | 9/255 |  |
| `tests/rotated` | 3 | 1011 | 1 | 5/255 |  |

Firefox 156, viewpoint 1 of the five maps: 19 199 to 39 788 pixels changed, at most 182 by more than 2/255 (it lacks two extensions, §4).

The differences are scattered single pixels, and lines where two surfaces touch. 3.7 MB of each download is the program; a web server that compresses makes it smaller. Frame times, loading and memory: `.claude/skills/benchmarking/measurements.md`, "Web export".

**Comparing pictures:** start each view in a page of its own. `web-shot --all` moves one page from view to view, and then up to a quarter of the pixels differ slightly from a fresh start, on the desktop just the same (probably the sun's shadow tiles, which are kept as long as the camera stays inside them).

