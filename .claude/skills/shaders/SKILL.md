---
name: shaders
description: Any GLSL in monolith — which kinds of shader exist (R3D's engine shaders in submodules/mr3d/shaders, map surface shaders, the editor's raylib shader), how each is built, injected with defines and compiled, how to validate them with glslangValidator (check_surface_shader.py, check_r3d_shaders.py), compile cost and variants, uniform/UBO rules, and how to verify a shader change (pixel-identical shots, per-pass GPU cost). Use before changing or adding any shader, when a shader fails to compile on some GPU, or when a shader's cost or look is in question.
---

# Shaders

## 1. The kinds of shader

| Kind | Where | Built and compiled | Rules |
|---|---|---|---|
| **R3D engine shaders** (G-buffer, lights, SSAO/SSIL, fog, post) | `submodules/mr3d/shaders/` (`scene/`, `deferred/`, `prepare/`, `post/`, `blit/`, `generic/`; shared code in `include/`) | Embedded at build time (CMake `embed_shaders`; `scripts/glsl_processor.py` resolves `#include <…>` from `include/` and minifies). `src/modules/r3d_shader.c` adds `#define` lines after `#version` per program and variant, and compiles them at init or on first use. **A change needs a rebuild** (`./build.sh`), not a hot reload | the `engine-code` skill; every change is a normal change in MR3D; pixel-identical or a trade-off the developer approves |
| **Surface shaders** (a material's `shader` key) | `maps/<name>/shaders/*.glsl`, also `tests/models/shaders/`, `examples/*/scene/shaders/` | R3D's parser (`src/common/r3d_rshade.h`) moves the uniforms into a block, turns `varying` into `out`/`in`, and puts the shared code plus `vertex()` / `fragment()` into the templates `include/user/scene.vert` / `scene.frag` of each program (geometry, pre-pass, shadow, forward, probe). The runtime compiles each file once and gives every material an alias of it. Hot-reloaded | the `surface-shaders` skill (rules and the per-pixel cost budget) |
| **Editor shader** | `COMPOSITE_FS` in `src/main.c` (frame reuse: the cached colour and depth composited under the HUD) | a C string loaded with raylib's `LoadShaderFromMemory` | the `engine-code` skill |

R3D's sky shaders (`R3D_LoadSkyShader`) aren't used by monolith. **Screen shaders** are: those of a map's own code (`maps/<name>/shaders/`, loaded with `MS_GetScreenShader`, added to a frame with `MS_AddScreenShader`, hot-reloaded; `docs/map-code.md` §6; rain is the example), and night vision (`NV_SHADER` in `src/vision.c`, loaded with `R3D_LoadScreenShaderFromMemory`, POST stage, in the chain only during the main view's render; [docs/code/vision.md](../../../docs/code/vision.md)). R3D puts a screen shader's code where `post/screen.frag` says `#define R3D_NO_USER_FRAGMENT`; check one with `check_r3d_shaders.py --screen src/vision.c:NV_SHADER` (and `--es`), or `--screen maps/<name>/shaders/<file>.glsl`. Don't use the built-in `ASPECT` there: R3D's template defines it as `uFrame.aspect`, which its frame block doesn't have, so any shader that uses it fails to compile (write `RESOLUTION.x / RESOLUTION.y`). The SMAA and FXAA headers in `shaders/external/` are third-party code: don't edit them.

## 2. Validate every changed shader

`AGENTS.md`: shaders pass `glslangValidator`. NVIDIA accepts GLSL that AMD and Intel reject, so a shader that renders here can still fail on another GPU. Use the two checkers in this folder; both exit 1 on a failure and print the errors with the source's line numbers.

```bash
python3 -I .claude/skills/shaders/check_surface_shader.py maps/<name>/shaders/*.glsl   # surface shaders
python3 -I .claude/skills/shaders/check_r3d_shaders.py                                  # all of R3D (or: deferred/lighting.frag …)
python3 -I .claude/skills/shaders/check_r3d_shaders.py --screen src/vision.c:NV_SHADER   # a screen shader's code (.glsl, or a C string array)
# both again with --es: GLSL ES 3.00, what a web export compiles (§5)
```

- **`check_surface_shader.py`** rebuilds what R3D's parser makes of the file: the vertex stage, the fragment stage and the fragment stage with `DEPTH` defined (the depth / pre-pass variant). Each gets stub declarations of its stage's built-ins, typed as in R3D's templates (`TANGENT` is `vec4` in `vertex()`, `vec3` in `fragment()`). It catches syntax and type errors, built-ins used in the wrong stage, code that breaks only under `#ifdef DEPTH`, and built-in names such as `noise3`.
- **`check_r3d_shaders.py`** resolves includes with R3D's own `glsl_processor.py` and compiles each shader once per define set R3D uses for it (`QUALITY_PRESET` 0–3, the scene programs' stage defines, the UBO limits from `CMakeLists.txt`). If `r3d_shader.c` gains a define or a variant, update its `VARIANTS` table.
- **The editor's shader:** extract the string and run `glslangValidator -S frag` on it.
- **Pitfall:** `glslangValidator -D…` only works together with `-l` (linking). Without it the tool prints a usage error that isn't an `ERROR:` line. The checkers put `#define` lines into the source instead, as R3D does, and treat any non-zero exit as a failure.
- **Portability rules:** no names of GLSL built-ins (`noise1`–`noise4`, `length`, `distance`, …) for functions, variables or block members (R3D patch 1 renamed a `length` member). Details: `.claude/skills/lighting-fog-shadows/r3d-pitfalls.md` §4.

- **After an edit in `submodules/mr3d/shaders/include/`** touch the `.frag` / `.vert` files that use it: the build only follows the shader file itself and would keep the old text.

## 3. Uniforms, blocks and variants

- **std140 blocks are matched to their C mirror by layout, not by name.** A member renamed or added in `shaders/include/ubo/*.glsl` needs the same change in the C struct (`src/modules/r3d_shader.h`) in the same position.
- **Defines switch code paths:** R3D compiles a template several times with different defines (`MAX_LIGHTS_FORWARD` switches `ubo/light.glsl` from the single light to the forward light array; `DEPTH`, `GEOMETRY_PREPASS`, `PROBE`, … select the scene program). A change under one `#if` must be checked in every variant: `check_r3d_shaders.py` does that.
- **Surface-shader uniforms are per frame:** the last value set in a frame wins (`r3d-pitfalls.md` §4).
- **Compile cost:** variants are compiled on first use, so a new variant shows up as a slower first frame (`monolith_scene: first frames after the load a + b ms`). NVIDIA's shader disk cache hides most of it: measure with `__GL_SHADER_DISK_CACHE=0` (the `benchmarking` skill, CPU profiling). Each surface shader file is compiled once per load, whatever the number of materials using it.

## 4. Verifying a shader change

- **The look:** engine shader changes keep every map in `maps/` pixel-identical (`--shot` diffs of every viewpoint, yaw sweeps, `--reload-test`; the `engine-code` skill §3) or are presented as a trade-off with before/after shots. Nothing cached may depend on the view (`r3d-pitfalls.md` §6): check by turning the camera (yaw sweep), not only by moving it.
- **Isolating an effect:** `--off <digits>` turns off volumetric fog, fog, SSAO, SSIL, bloom or the sun; for a surface shader, force `ALBEDO` to a constant in a scratch copy of the package to see which stage of the shader makes a pixel dark (the `lighting-fog-shadows` skill).
- **The cost:** the frame is fill-bound, so per-pixel work in full-screen passes and in large materials is what counts. Read the bench report's per-pass GPU table before and after (`--bench --headless`, interleaved A/B pairs, the `benchmarking` skill). For single draws, the `benchmarking` skill's nsys section. An example of what one heavy shader costs: the `surface-shaders` skill, §2.
- **Both platforms:** `./build.sh` and `./build.sh --win` with zero warnings after an R3D shader change; the Windows build runs the same GLSL on the host driver under wine, so it doesn't replace `glslangValidator` for AMD / Intel.
- **No leak check for map-only shader edits** (the `leak-check` skill); R3D and editor shaders are code: `build/tools/leakcheck`.

## 5. The web and Android: GLSL ES

Web exports run the same shader sources on WebGL 2 (R3D patch 38, `docs/web-export.md`): R3D swaps the `#version 330 core` line for `shaders/generic/es_prelude.glsl`. Every changed shader passes **both** checkers' modes, plain and `--es`.

- **No implicit conversions:** `2.0 * x`, `clamp(x, 0.0, 1.0)`, `float(i)`, `vec4(0.0)`; ES has none between int, uint and float. Written out, the desktop image stays the same (prove it with shots).
- **Not in ES:** 1D samplers, `samplerCubeArray` (use `CubeArray` and its lookups from `lib/cube_array.glsl`), `textureGather`, `#extension` after the first statement. Code for one side only goes under `#ifdef GL_ES` / `#ifndef GL_ES`, never into a second file.
- **At most 16 samplers in a fragment shader** (a Mac's limit; GPUs that take 32 draw on without a word). `check_r3d_shaders.py --es` and `web-shot` count them and fail above it. `deferred/ambient.frag` has 16: a new one there needs another one gone (R3D patch 66 put two volumes into one texture). A new sampler in R3D also needs a unit in `WEB_SAMPLER_UNITS` (`r3d_shader.c`), one that no other sampler of the same program has.
- **At most 4 render targets at once, and no `float[n](...)` arrays:** many Android phones have no more targets, and some Mali compilers refuse the arrays (`vec4` works; int and vec2 arrays do too). R3D patch 67; the desktop shows neither.
- **A phone with OpenGL ES 3.2 compiles the same sources as `#version 320 es`** (R3D patch 68), with real cube map arrays: `lib/cube_array.glsl` tests `__VERSION__`. `check_r3d_shaders.py --es` checks both versions.
- **Qualcomm's compiler (Adreno, seen on a Pixel 5 with Android 11) refuses four valid things,** and nothing on this machine or a Mali phone does; both checkers look for them: a macro without parameters (`#define X()`: write a function, or a name without `()`), a text that ends right after `#endif` (`glsl_processor.py` ends every shader with a line end), and any output above location 0 while `GL_EXT_blend_func_extended` is on (`compile_shader()` turns it on only for a shader that tests `R3D_DUAL_SOURCE`), and a whole struct copied out of an array in a uniform block (`Light light = uLights[i]`: it fails at the link with "Unknown named pointer type"; `forward.frag` copies the members).
- **What Qualcomm's driver takes and gets wrong** (same phone, no error anywhere): a function given a whole light out of a uniform block (`f(uLight, ...)`) reads everything after the first `vec3` from the wrong place; use `LIGHT_PARAM` / `LIGHT_ARG` (`ubo/light.glsl`; the checker looks for it). Not a function that returns a `Light` either: a Mali phone's compiler crashes on it. Two more are worked around in C for every Adreno (`external/gles/glad.h`): ambient light from cube map arrays is black (`r3d_gles_cube_arrays` 0: 2D arrays, GLSL ES 3.00), and a blit into a layer of a depth array lands in layer 0 (`r3d_gles_layer_blits` 0: `prepare/depth_copy.frag`).
- **A Mali GPU pays for what a shader could do, not only for what it does:** branches on a uniform that are never taken, and an early-out that saves texture reads on the desktop, both cost time there (patch 68: `R3D_NO_SUN_MINMAX`, the programs `R3D_AMBIENT_*`). Something a frame often has switched off gets a program without it.
- **WebGL checks every draw:** a declared uniform block needs a buffer of its full size even if unused, attribute and output types must match, and a texture can't be read at a level that is being written. The errors are only in the browser's console; `build/tools/web-shot` prints them and exits 1.
