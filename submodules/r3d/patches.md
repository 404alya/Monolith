# R3D: vendored copy and local patches

This directory is a **copy** of R3D, not a git submodule, so monolith can carry fixes
that upstream doesn't have yet. Every change made here relative to upstream is listed
below. Re-apply them (or check that upstream fixed them) whenever this copy is refreshed.

## Source

| | |
|---|---|
| Upstream | https://github.com/Bigfoot71/r3d |
| Commit | `48ade1127de768a08e7641f6972e67a254469e01` (2026-09-11, "Merge pull request #338 from Bigfoot71/camera-review") |
| `external/raylib` | `c1ab645ca298a2801097931d1079b10ff7eb9df8` (raylib 5.5) |
| `external/assimp` | `cf7b652190827878a4726709f0998ce170e55ce8` |
| Copied | 2026-10-08 from `~/Projects/r3d` (working tree) |

Left out of the copy: `.git/`, the submodules' `.git` pointer files, and the build
directories `build/` and `build-mingw/`. `build.sh` recreates the builds here:
`build-linux/` (Linux) and `build-mingw/` (Windows), both static libraries.

## Changes in the source tree before copying (not made for monolith)

`~/Projects/r3d` had uncommitted local changes, so they are in this copy as well.
They only touch the examples, which monolith doesn't build (`R3D_BUILD_EXAMPLES=OFF`):

- `examples/CMakeLists.txt`: 1 line added (registers the flashlight example)
- `examples/basic.c`: small edits (+9 / −3 lines)
- `examples/flashlight.c`: new file

## Patch 1: volumetric fog shaders fail to compile on AMD / Intel (2026-10-08)

**Symptom.** On Windows with an AMD Radeon RX 9060 XT (and, by the same rule, other non-NVIDIA GPUs), the `vfogTransmittance` and `vfogRadiance`
shaders fail to load:

```
ERROR: 0:27: 'length' : does not operate on this type: layout( column_major std140 offset=176) uniform structure{ ... global float length, ... }
```

**Cause.** The `FX_VFog` uniform block has a member named `length`. Strict GLSL front
ends (AMD and Intel drivers, glslang) parse `uVFog.length` as the array `.length()`
method and reject it. NVIDIA accepts it, so the bug never shows up there. The same
error reproduces on Linux with `glslangValidator`.

**Fix.** Rename the GLSL member and its C mirror (they are matched by std140 layout,
not by name) from `length` to `maxDistance`. R3D's public API is unchanged:
`R3D_Environment.volumetricFog.length` keeps its name.

| File | Change |
|---|---|
| `shaders/include/ubo/fx.glsl` | `float length;` → `float maxDistance;` in `struct FX_VFog` |
| `shaders/deferred/vfog_transmittance.frag` | `uVFog.length` → `uVFog.maxDistance` |
| `shaders/deferred/vfog_radiance.frag` | `uVFog.length` → `uVFog.maxDistance` (1 use, 1 comment) |
| `src/modules/r3d_shader.h` | `uVFog.length` → `uVFog.maxDistance` in `struct r3d_shader_block_fx_vfog` |
| `src/r3d_draw.c` | `block.uVFog.length = …` → `block.uVFog.maxDistance = …` |

**Verified.** All 60 embedded shaders pass `glslangValidator` after the fix (before it,
only these two failed). Rendering on NVIDIA is pixel-identical.

**Upstream.** Not fixed upstream as of the commit above. Worth reporting: it breaks
volumetric fog on every non-NVIDIA desktop driver.

```diff
--- a/shaders/include/ubo/fx.glsl
+++ b/shaders/include/ubo/fx.glsl
@@ -90,7 +90,7 @@
     float anisotropy;
     float emissionEnergy;
     float skyAffect;
-    float length;
+    float maxDistance;
     float stepSize;
     bool enabled;
 };
--- a/shaders/deferred/vfog_transmittance.frag
+++ b/shaders/deferred/vfog_transmittance.frag
@@ -41,7 +41,7 @@
 void main()
 {
     float depth = texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r;
-    float rayDist = min(depth, uVFog.length);
+    float rayDist = min(depth, uVFog.maxDistance);
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -65,7 +65,7 @@
 // Computes the march range [tEnter, tExit] along rayDir (from rayOrigin),
-// clamped to uVFog.length and to the light's range sphere when applicable.
+// clamped to uVFog.maxDistance and to the light's range sphere when applicable.
@@ -110,7 +110,7 @@
     float tEnter, tExit;
-    VFog_GetMarchRange(uView.position, rayDir, uVFog.length, tEnter, tExit);
+    VFog_GetMarchRange(uView.position, rayDir, uVFog.maxDistance, tEnter, tExit);
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -542,7 +542,7 @@
         alignas(4) float emissionEnergy;
         alignas(4) float skyAffect;
-        alignas(4) float length;
+        alignas(4) float maxDistance;
         alignas(4) float stepSize;
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -941,7 +941,7 @@
         block.uVFog.skyAffect         = env->volumetricFog.skyAffect;
-        block.uVFog.length            = env->volumetricFog.length;
+        block.uVFog.maxDistance       = env->volumetricFog.length;
         block.uVFog.stepSize          = env->volumetricFog.stepSize;
```

## Patch 2: volumetric fog does 8-tap shadow PCF it then discards (2026-10-10)

**Symptom.** Frame time grows with camera height: the higher the view, the more of the
screen is sky or geometry > 100 m away. Headless height sweep before the fix (fixed
x/z/yaw, pitch −20°): 5.84 ms at eye y 2 → 9.25 ms at y 60. With volumetric fog off, the
same sweep gets *faster* with height (4.6 → 3.5 ms).

**Cause.** `vfog_radiance.frag` calls `L_SampleShadowDir(uLight, marchPos, depth, …)` on
every march step (up to `length / stepSize` = 120 steps at half resolution), and each
call does the full 8-tap Vogel PCF. `L_SampleShadowDir` then blends the result with
`distFade = smoothstep(range, 0.75 * range, Zvs)`, where `Zvs` is the pixel's view
depth (`depth`, constant along the ray). At `depth >= range` (all sky pixels, which have
`depth = far`, and anything beyond the shadow distance) `distFade` is exactly 0, so
`mix(1.0, shadow, 0.0)` returns 1.0 and all 8 × n taps were thrown away. Those pixels
also march the full fog length, so they were the most expensive ones on screen.

**Fix.** For directional lights, clear `hasShadow` when `depth >= uLight.range`. The
result is bit-identical (the skipped value was weighted by exactly 0); only the wasted
lookups go away.

| File | Change |
|---|---|
| `shaders/deferred/vfog_radiance.frag` | skip the march's shadow lookups for a directional light when `depth >= uLight.range` (+5 lines) |

**Verified.** Passes `glslangValidator`. 25 `--shot` images (all viewpoints, yaw sweeps
at y 1.6 / 60 / 100) are pixel-identical before/after (0 pixels differ at all), Linux
and wine. Headless `--bench`, 3 alternating runs each: All 7.354 → 5.873 ms
(e.g. Tower 8.84 → 4.99 ms, Terrace 7.86 → 5.09 ms); the height sweep above becomes
5.12 ms at y 2 and 6.15 ms at y 60 (4.87 at y 100).

**Upstream.** Not fixed upstream as of the commit above. Note that the fog's shadow fade
uses the *pixel's* depth rather than the march position's, so fog in front of distant
geometry or sky is never shadowed. That's an upstream behaviour quirk, kept as is here.

```diff
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -143,6 +143,11 @@ void main()
     mat2 diskRot = L_ShadowDebandingMatrix(gl_FragCoord.xy);
     bool hasShadow = uLight.shadowLayer >= 0 && uLight.shadowOpacity != 0.0;
 
+    // L_SampleShadowDir fades the shadow out by the pixel's view depth (constant along
+    // the ray) and weights it by exactly 0 at depth >= range, e.g. on sky pixels.
+    // Skip its taps there: same result, no wasted PCF lookups on every march step.
+    if (uLight.type == LIGHT_DIR && depth >= uLight.range) hasShadow = false;
+
     // Precompute inverses used inside the loop
     float invRange = 1.0 / max(uLight.range, 1e-4);
     float invEpsilon = 1.0 / max(uLight.innerCutOff - uLight.outerCutOff, 1e-4);
```

## Patch 3: fog shadow lookups skipped where the 8 PCF taps must agree (2026-10-10)

**Symptom.** After patch 2, steep downward views from height were still the most
expensive: `--pos -52.22 61.62 39.53 --look 140.2 -39.6` (eye y 63, pitch −40°) ran at
~7.1 ms vs. ~5 ms at ground level. With volumetric fog off it ran at ~4.5 ms.

**Cause.** That's real fog work, not waste. Looking down from 63 m, every pixel hits ground
80–100 m away, so every ray marches the full fog length (~120 steps at half resolution)
inside the shadow range. Each step does `L_SampleShadowDir`'s 8 hardware-PCF taps.
Most steps are far from any shadow edge, though, so all 8 taps return the same value
(fully lit or fully shadowed).

**Fix.** Exact shortcut via a min/max depth map:

- A new reduction pass (`pass_scene_shadow_minmax`, shader `shadow_minmax.frag`) builds
  the min/max depth of every 16×16-texel tile of a directional shadow layer
  (8192² → 512² `GL_RG32F`, via a 1024² intermediate). It runs only for layers rendered
  this frame (all layers after a reallocation, or after volumetric fog was off), and
  never while volumetric fog is off. Cost per re-render ~0.35 ms on an RTX 4050 Laptop. Reading raw
  depth needs compare mode off on the shadow array during the pass, so it's switched
  off and back on. Pass 0 uses `textureGather` (`GL_ARB_texture_gather`, `#ifdef`-guarded,
  with a `texelFetch` fallback): it is texel-fetch-rate bound, ~1.5 ms without gather.
- `vfog_radiance.frag` replaces `L_SampleShadowDir` with `VFog_SampleShadowDir`, the same
  code plus a test before the taps. It fetches the 2×2 tiles covering the step's PCF footprint
  (Vogel radius ≤ 1·softness texels + bilinear neighbour + margin). If
  `clamp(ref,0,1) <= min − 2/65535` every tap passes, so `shadow = 1`. If `ref > max + 2/65535`
  every tap fails, so `shadow = 0`. Otherwise, or when the footprint doesn't fit in 2×2 tiles
  (softness > ~5 texels), the original 8 taps run. The fades and the final `mix` are
  unchanged.

Only the fog uses the shortcut. The lighting pass still calls `L_SampleShadowDir`.

| File | Change |
|---|---|
| `shaders/prepare/shadow_minmax.frag` | new: 2-pass min/max reduction (`uPass` 0: shadow layer → 8×8, 1: 2×2 → 16×16 tiles) |
| `shaders/deferred/vfog_radiance.frag` | `uShadowDirMinMaxTex` sampler, `VFog_SampleShadowDir()`, used for `LIGHT_DIR` in the march |
| `CMakeLists.txt` | embed `shadow_minmax.frag` |
| `src/modules/r3d_light.h/.c` | min/max textures + FBO on the directional shadow array (allocated on expand, freed on destroy), accessors, `R3D_SHADOW_MINMAX_TILE` (16) |
| `src/modules/r3d_shader.h/.c` | `prepare.shadowMinMax` program + loader, sampler slot `R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX` (17, a free unit), `uShadowDirMinMaxTex` on `vfogRadiance` |
| `src/r3d_draw.c` | `pass_scene_shadow_minmax()` after `pass_scene_shadows()`; bind the min/max map for the fog pass |

**Pitfall hit while writing it.** `r3d_shader_bind_sampler()` resets the active texture
unit to 0, so the compare-mode restore after the loop must select the shadow map's unit
again, or the shadow map is left in raw-depth mode and every shadow lookup breaks.

**Verified.** All shaders pass `glslangValidator` (and the `texelFetch` fallback too).
On the GPU, the reduction output matched a CPU recomputation exactly (debug readback,
removed). Pixel-identical (0 pixels differ) to patch 2 alone on 32 still shots (all
viewpoints, yaw sweeps at y 1.6 / 60 / 100 and at the view above), 7 shots after 30
frames of turning and flying (shadow re-renders), and 5 shots with fog switched on
mid-flight; Linux and wine.

**Performance** (headless, 1920×1006, vs. patch 2 alone). The view above, still camera:
6.82 → 5.66 ms; spinning: 8.09 → 5.95 ms (3 runs each, noisy). Overview −0.98 ms. Clean
interleaved pairs (6 each, spinning): Canyon −0.07 ms, Hall −0.14 ms. Trade-off: the
cheapest views (eye y 100, mostly beyond the shadow range, so almost nothing to skip)
get +0.11 / +0.16 ms while spinning: the reduction runs on each shadow re-render
(~21% of bench frames) and the tile fetches cost a little where steps fall back.

**Upstream.** Not upstream. A simpler alternative that changes the image: one PCF tap per
step (−1.4 ms at the view above, but visible grain in the hall's light shafts).

```diff
diff --git a/CMakeLists.txt b/CMakeLists.txt
index 9b90da1..62c4e16 100644
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -318,6 +318,7 @@ embed_shaders(${PROJECT_NAME}
     "${R3D_ROOT_PATH}/shaders/prepare/luminance.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/exposure_adapt.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/pyramid.frag"
+    "${R3D_ROOT_PATH}/shaders/prepare/shadow_minmax.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssao.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssil.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssgi.frag"
diff --git a/src/modules/r3d_light.c b/src/modules/r3d_light.c
index e66d7e6..0606638 100644
--- a/src/modules/r3d_light.c
+++ b/src/modules/r3d_light.c
@@ -81,6 +81,9 @@ static void shadow_array_destroy(r3d_light_shadow_array_t* arr)
 {
     if (arr->texture != 0)     glDeleteTextures(1, &arr->texture);
     if (arr->framebuffer != 0) glDeleteFramebuffers(1, &arr->framebuffer);
+    if (arr->minMaxTexture != 0)     glDeleteTextures(1, &arr->minMaxTexture);
+    if (arr->minMaxFramebuffer != 0) glDeleteFramebuffers(1, &arr->minMaxFramebuffer);
+    if (arr->minMaxMidTexture != 0)  glDeleteTextures(1, &arr->minMaxMidTexture);
 
     R3D_LIST_DESTROY(arr->cache);
     R3D_LIST_DESTROY(arr->freeList);
@@ -123,6 +126,34 @@ static bool shadow_array_expand(r3d_light_shadow_array_t* arr, uint32_t growth)
     }
     arr->texture = newTexture;
 
+    // Min/max map (local patch): reallocate with the new layer count; its content is
+    // rebuilt from the copied shadow layers by the next frame's reduction pass
+    if (arr->hasMinMax)
+    {
+        int mmSize = (arr->size + R3D_SHADOW_MINMAX_TILE - 1) / R3D_SHADOW_MINMAX_TILE;
+        if (arr->minMaxTexture == 0) glGenTextures(1, &arr->minMaxTexture);
+        if (arr->minMaxFramebuffer == 0) glGenFramebuffers(1, &arr->minMaxFramebuffer);
+        glBindTexture(GL_TEXTURE_2D_ARRAY, arr->minMaxTexture);
+        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RG32F, mmSize, mmSize, (GLsizei)newLayerCount, 0, GL_RG, GL_FLOAT, NULL);
+        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
+        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
+        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
+        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
+        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
+        arr->minMaxStale = true;
+
+        if (arr->minMaxMidTexture == 0)
+        {
+            int midSize = (arr->size + 7) / 8;
+            glGenTextures(1, &arr->minMaxMidTexture);
+            glBindTexture(GL_TEXTURE_2D, arr->minMaxMidTexture);
+            glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, midSize, midSize, 0, GL_RG, GL_FLOAT, NULL);
+            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
+            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
+            glBindTexture(GL_TEXTURE_2D, 0);
+        }
+    }
+
     // Resize the cache (new entries zero-initialized => valid = false)
     R3D_LIST_RESIZE(arr->cache, newLayerCount);
 
@@ -608,6 +639,7 @@ bool r3d_light_init(void)
     memset(&R3D_MOD_LIGHT, 0, sizeof(R3D_MOD_LIGHT));
 
     R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_DIR]  = shadow_array_create(GL_TEXTURE_2D_ARRAY, R3D_HINT(R3D_HINT_SHADOW_DIR_SIZE), SHADOW_DIR_LAYER_GROWTH);
+    R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_DIR].hasMinMax = true;
     R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_SPOT] = shadow_array_create(GL_TEXTURE_2D_ARRAY, R3D_HINT(R3D_HINT_SHADOW_SPOT_SIZE), SHADOW_SPOT_LAYER_GROWTH);
     R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_OMNI] = shadow_array_create(GL_TEXTURE_CUBE_MAP_ARRAY, R3D_HINT(R3D_HINT_SHADOW_OMNI_SIZE), SHADOW_OMNI_LAYER_GROWTH);
 
@@ -735,6 +767,55 @@ GLuint r3d_light_shadow_map(R3D_LightType type)
     return R3D_MOD_LIGHT.shadowArrays[type].texture;
 }
 
+GLuint r3d_light_shadow_minmax_map(void)
+{
+    return R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_DIR].minMaxTexture;
+}
+
+int r3d_light_shadow_minmax_size(void)
+{
+    int size = R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_DIR].size;
+    return (size + R3D_SHADOW_MINMAX_TILE - 1) / R3D_SHADOW_MINMAX_TILE;
+}
+
+uint32_t r3d_light_shadow_layer_count(R3D_LightType type)
+{
+    return R3D_MOD_LIGHT.shadowArrays[type].layerCount;
+}
+
+void r3d_light_bind_shadow_minmax_fbo(int layer)
+{
+    r3d_light_shadow_array_t* arr = &R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_DIR];
+    int size = r3d_light_shadow_minmax_size();
+
+    glBindFramebuffer(GL_FRAMEBUFFER, arr->minMaxFramebuffer);
+    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, arr->minMaxTexture, 0, layer);
+    glViewport(0, 0, size, size);
+}
+
+void r3d_light_bind_shadow_minmax_mid_fbo(void)
+{
+    r3d_light_shadow_array_t* arr = &R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_DIR];
+    int size = (arr->size + 7) / 8;
+
+    glBindFramebuffer(GL_FRAMEBUFFER, arr->minMaxFramebuffer);
+    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, arr->minMaxMidTexture, 0);
+    glViewport(0, 0, size, size);
+}
+
+GLuint r3d_light_shadow_minmax_mid_map(void)
+{
+    return R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_DIR].minMaxMidTexture;
+}
+
+bool r3d_light_shadow_minmax_take_stale(void)
+{
+    r3d_light_shadow_array_t* arr = &R3D_MOD_LIGHT.shadowArrays[R3D_LIGHT_DIR];
+    bool stale = arr->minMaxStale;
+    arr->minMaxStale = false;
+    return stale;
+}
+
 r3d_light_shadow_cache_t* r3d_light_shadow_cache(R3D_LightType type, int layer)
 {
     R3D_ASSERT(layer >= 0);
diff --git a/src/modules/r3d_light.h b/src/modules/r3d_light.h
index f565e2b..a2208b6 100644
--- a/src/modules/r3d_light.h
+++ b/src/modules/r3d_light.h
@@ -88,6 +88,13 @@ typedef struct {
     uint32_t    layerCount;     // total number of allocated layers (GL side)
     int         size;           // shadow map resolution
     int         growth;         // number of layers added per expand
+    // Min/max depth per R3D_SHADOW_MINMAX_TILE^2 texels, one layer per shadow layer.
+    // Only for directional lights (local patch, see patches.md).
+    bool        hasMinMax;
+    bool        minMaxStale;    // reallocated: every layer must be reduced again
+    GLuint      minMaxFramebuffer;
+    GLuint      minMaxTexture;  // GL_TEXTURE_2D_ARRAY, GL_RG32F
+    GLuint      minMaxMidTexture;   // GL_TEXTURE_2D, GL_RG32F: 8x8 texel step of the reduction
 } r3d_light_shadow_array_t;
 
 // ========================================
@@ -143,6 +150,19 @@ int r3d_light_shadow_map_size(R3D_LightType type);
 /* Get a shadow map array texture ID */
 GLuint r3d_light_shadow_map(R3D_LightType type);
 
+/*
+ * Min/max depth map of the directional shadow layers (local patch, see patches.md).
+ * Tiles are R3D_SHADOW_MINMAX_TILE texels wide (must match shadow_minmax.frag).
+ */
+#define R3D_SHADOW_MINMAX_TILE 16
+GLuint r3d_light_shadow_minmax_map(void);
+int r3d_light_shadow_minmax_size(void);
+uint32_t r3d_light_shadow_layer_count(R3D_LightType type);
+void r3d_light_bind_shadow_minmax_fbo(int layer);
+void r3d_light_bind_shadow_minmax_mid_fbo(void);
+GLuint r3d_light_shadow_minmax_mid_map(void);
+bool r3d_light_shadow_minmax_take_stale(void);
+
 /**/
 r3d_light_shadow_cache_t* r3d_light_shadow_cache(R3D_LightType type, int layer);
 
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index b84db52..ad65ea0 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -27,6 +27,7 @@
 #include <shaders/blur_down.frag.h>
 #include <shaders/blur_up.frag.h>
 #include <shaders/pyramid.frag.h>
+#include <shaders/shadow_minmax.frag.h>
 #include <shaders/ssao.frag.h>
 #include <shaders/ssil.frag.h>
 #include <shaders/ssgi.frag.h>
@@ -391,6 +392,23 @@ bool r3d_shader_load_prepare_pyramid(r3d_shader_custom_t* custom)
     return true;
 }
 
+bool r3d_shader_load_prepare_shadow_minmax(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+
+    DECL_SHADER(r3d_shader_prepare_shadow_minmax_t, prepare, shadowMinMax);
+    LOAD_SHADER(shadowMinMax, SCREEN_VERT, SHADOW_MINMAX_FRAG);
+
+    GET_LOCATION(shadowMinMax, uLayer);
+    GET_LOCATION(shadowMinMax, uPass);
+
+    USE_SHADER(shadowMinMax);
+    SET_SAMPLER(shadowMinMax, uShadowTex, R3D_SHADER_SAMPLER_SHADOW_DIR);
+    SET_SAMPLER(shadowMinMax, uSourceTex, R3D_SHADER_SAMPLER_SOURCE_2D_0);
+
+    return true;
+}
+
 bool r3d_shader_load_prepare_downsample(r3d_shader_custom_t* custom)
 {
     R3D_UNUSED(custom);
@@ -1487,6 +1505,7 @@ bool r3d_shader_load_deferred_vfog_radiance(r3d_shader_custom_t* custom)
     SET_SAMPLER(vfogRadiance, uShadowDirTex, R3D_SHADER_SAMPLER_SHADOW_DIR);
     SET_SAMPLER(vfogRadiance, uShadowSpotTex, R3D_SHADER_SAMPLER_SHADOW_SPOT);
     SET_SAMPLER(vfogRadiance, uShadowOmniTex, R3D_SHADER_SAMPLER_SHADOW_OMNI);
+    SET_SAMPLER(vfogRadiance, uShadowDirMinMaxTex, R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX);
 
     return true;
 }
@@ -1852,6 +1871,7 @@ void r3d_shader_quit(void)
     UNLOAD_SHADER(prepare.blurDown);
     UNLOAD_SHADER(prepare.blurUp);
     UNLOAD_SHADER(prepare.pyramid);
+    UNLOAD_SHADER(prepare.shadowMinMax);
     UNLOAD_SHADER(prepare.downsample);
     UNLOAD_SHADER(prepare.ssao);
     UNLOAD_SHADER(prepare.ssil);
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index 5409db6..f25e95e 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -296,6 +296,9 @@ typedef enum {
     // Scene miscs
     R3D_SHADER_SAMPLER_BONE_MATRICES        = 16,
 
+    // Min/max depth tiles of the directional shadow map (local patch, see patches.md)
+    R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX    = 17,
+
     // Buffers
     R3D_SHADER_SAMPLER_BUFFER_SCENE         = 20,
     R3D_SHADER_SAMPLER_BUFFER_ALBEDO        = 21,
@@ -354,6 +357,7 @@ static const GLenum R3D_MOD_SHADER_SAMPLER_TYPES[R3D_SHADER_SAMPLER_COUNT] =
     [R3D_SHADER_SAMPLER_IBL_PREFILTER]          = GL_TEXTURE_CUBE_MAP_ARRAY,
     [R3D_SHADER_SAMPLER_IBL_BRDF_LUT]           = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BONE_MATRICES]          = GL_TEXTURE_1D,
+    [R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX]      = GL_TEXTURE_2D_ARRAY,
     [R3D_SHADER_SAMPLER_BUFFER_SCENE]           = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_ALBEDO]          = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_NORMAL]          = GL_TEXTURE_2D,
@@ -667,6 +671,14 @@ typedef struct {
     r3d_shader_uniform_sampler_t uDepthTex;
 } r3d_shader_prepare_pyramid_t;
 
+typedef struct {
+    GLuint id;
+    r3d_shader_uniform_sampler_t uShadowTex;
+    r3d_shader_uniform_sampler_t uSourceTex;
+    r3d_shader_uniform_int_t uLayer;
+    r3d_shader_uniform_int_t uPass;
+} r3d_shader_prepare_shadow_minmax_t;
+
 typedef struct {
     GLuint id;
     r3d_shader_uniform_sampler_t uSelectorTex;
@@ -1066,6 +1078,7 @@ typedef struct {
     r3d_shader_uniform_sampler_t uShadowDirTex;
     r3d_shader_uniform_sampler_t uShadowSpotTex;
     r3d_shader_uniform_sampler_t uShadowOmniTex;
+    r3d_shader_uniform_sampler_t uShadowDirMinMaxTex;
 } r3d_shader_deferred_vfog_radiance_t;
 
 typedef struct {
@@ -1229,6 +1242,7 @@ extern struct r3d_mod_shader {
         r3d_shader_prepare_blur_down_t blurDown;
         r3d_shader_prepare_blur_up_t blurUp;
         r3d_shader_prepare_pyramid_t pyramid;
+        r3d_shader_prepare_shadow_minmax_t shadowMinMax;
         r3d_shader_prepare_downsample_t downsample;
         r3d_shader_prepare_ssao_t ssao;
         r3d_shader_prepare_ssil_t ssil;
@@ -1309,6 +1323,7 @@ bool r3d_shader_load_prepare_denoiser_sparse(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_blur_down(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_blur_up(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_pyramid(r3d_shader_custom_t* custom);
+bool r3d_shader_load_prepare_shadow_minmax(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_downsample(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_ssao(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_ssil(r3d_shader_custom_t* custom);
@@ -1382,6 +1397,7 @@ static const struct r3d_shader_loader {
         r3d_shader_loader_func blurDown;
         r3d_shader_loader_func blurUp;
         r3d_shader_loader_func pyramid;
+        r3d_shader_loader_func shadowMinMax;
         r3d_shader_loader_func downsample;
         r3d_shader_loader_func ssao;
         r3d_shader_loader_func ssaoBlur;
@@ -1460,6 +1476,7 @@ static const struct r3d_shader_loader {
         .blurDown = r3d_shader_load_prepare_blur_down,
         .blurUp = r3d_shader_load_prepare_blur_up,
         .pyramid = r3d_shader_load_prepare_pyramid,
+        .shadowMinMax = r3d_shader_load_prepare_shadow_minmax,
         .downsample = r3d_shader_load_prepare_downsample,
         .ssao = r3d_shader_load_prepare_ssao,
         .ssil = r3d_shader_load_prepare_ssil,
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index fe8c25f..4ace8b1 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -73,6 +73,7 @@ static void raster_forward(const r3d_render_call_t* call);
 static void raster_unlit(const r3d_render_call_t* call, bool opaque);
 
 static void pass_scene_shadows(void);
+static void pass_scene_shadow_minmax(void);
 static void pass_scene_probes(void);
 static void pass_scene_geometry(void);
 static void pass_scene_decals(void);
@@ -160,6 +161,8 @@ void R3D_End(void)
         pass_scene_shadows();
     }
 
+    pass_scene_shadow_minmax();
+
     r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_DIR, r3d_light_shadow_map(R3D_LIGHT_DIR));
     r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_SPOT, r3d_light_shadow_map(R3D_LIGHT_SPOT));
     r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_OMNI, r3d_light_shadow_map(R3D_LIGHT_OMNI));
@@ -1646,6 +1649,69 @@ void pass_scene_shadows(void)
     #undef COND
 }
 
+// Local patch (see patches.md): rebuilds the min/max depth tiles of the directional
+// shadow layers rendered this frame (or all of them after a reallocation). The
+// volumetric fog uses them to skip the PCF taps of fully lit / fully shadowed steps.
+void pass_scene_shadow_minmax(void)
+{
+    // Only the volumetric fog reads the tiles: while it's off, just remember that
+    // every layer has to be rebuilt once it comes back on
+    static bool pendingAll = false;
+    bool all = r3d_light_shadow_minmax_take_stale() || pendingAll;
+    uint32_t layerCount = r3d_light_shadow_layer_count(R3D_LIGHT_DIR);
+    if (r3d_light_shadow_minmax_map() == 0 || layerCount == 0) return;
+
+    bool any = all;
+    R3D_LIGHT_FOR_EACH_SHADOW_JOB(job) {
+        if (job->type == R3D_LIGHT_DIR) any = true;
+    }
+    if (!any) return;
+
+    pendingAll = !R3D.environment.volumetricFog.enabled;
+    if (pendingAll) return;
+
+    r3d_driver_disable(GL_STENCIL_TEST);
+    r3d_driver_disable(GL_DEPTH_TEST);
+    r3d_driver_disable(GL_CULL_FACE);
+    r3d_driver_disable(GL_BLEND);
+    r3d_driver_disable(GL_SCISSOR_TEST);
+
+    R3D_SHADER_USE(prepare.shadowMinMax);
+
+    // Read raw depth: the shadow array has compare mode on, which a plain sampler2DArray
+    // must not see (undefined results), so switch it off for this pass only
+    r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_DIR, r3d_light_shadow_map(R3D_LIGHT_DIR));
+    glActiveTexture(GL_TEXTURE0 + R3D_SHADER_SAMPLER_SHADOW_DIR);
+    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_NONE);
+
+    for (int layer = 0; layer < (int)layerCount; layer++)
+    {
+        bool rendered = all;
+        R3D_LIGHT_FOR_EACH_SHADOW_JOB(job) {
+            if (job->type == R3D_LIGHT_DIR && job->shadowLayer == layer) rendered = true;
+        }
+        if (!rendered) continue;
+
+        R3D_SHADER_BIND_SAMPLER(prepare.shadowMinMax, uSourceTex, 0); //< No feedback loop with the mid target
+        r3d_light_bind_shadow_minmax_mid_fbo();
+        R3D_SHADER_SET_INT(prepare.shadowMinMax, uPass, 0);
+        R3D_SHADER_SET_INT(prepare.shadowMinMax, uLayer, layer);
+        R3D_RENDER_SCREEN();
+
+        r3d_light_bind_shadow_minmax_fbo(layer);
+        R3D_SHADER_SET_INT(prepare.shadowMinMax, uPass, 1);
+        R3D_SHADER_BIND_SAMPLER(prepare.shadowMinMax, uSourceTex, r3d_light_shadow_minmax_mid_map());
+        R3D_RENDER_SCREEN();
+    }
+
+    // r3d_shader_bind_sampler() resets the active unit, so select the shadow map again
+    glActiveTexture(GL_TEXTURE0 + R3D_SHADER_SAMPLER_SHADOW_DIR);
+    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
+    glActiveTexture(GL_TEXTURE0);
+
+    r3d_target_invalidate_cache(); //< We bound our own framebuffer
+}
+
 void pass_scene_probes(void)
 {
     #define RASTER_PROBE(opaque)                                    \
@@ -2270,6 +2336,7 @@ void pass_deferred_volumetric_fog(r3d_target_t sceneTarget)
 
     R3D_SHADER_USE(deferred.vfogRadiance);
     R3D_SHADER_BIND_SAMPLER(deferred.vfogRadiance, uDepthTex, r3d_target_get_level(R3D_TARGET_DEPTH, 1));
+    R3D_SHADER_BIND_SAMPLER(deferred.vfogRadiance, uShadowDirMinMaxTex, r3d_light_shadow_minmax_map());
 
     R3D_LIGHT_FOR_EACH_VISIBLE(light)
     {
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -44,6 +44,8 @@
 uniform sampler2DArrayShadow uShadowSpotTex;
 uniform samplerCubeArrayShadow uShadowOmniTex;
 
+uniform sampler2DArray uShadowDirMinMaxTex;     // RG = min/max depth per 16x16 texels (local patch)
+
 // ================================
 // Helper Includes
 // ================================
@@ -64,6 +66,63 @@
     return nom / denom;
 }
 
+// L_SampleShadowDir (NoL = 1) with an exact shortcut (local patch, see patches.md):
+// when the reference depth is in front of (or behind) every texel the 8 PCF taps can
+// touch, each tap returns exactly 1 (or 0), so the taps are skipped. The texels come
+// from the min/max depth tiles of uShadowDirMinMaxTex, 2x2 tiles cover the footprint.
+float VFog_SampleShadowDir(vec3 Pws, float Zvs, mat2 diskRot)
+{
+    vec4 Pls = uLight.viewProj * vec4(Pws, 1.0);
+    vec3 projCoords = Pls.xyz / Pls.w * 0.5 + 0.5;
+    float bias = uLight.shadowDepthBias + uLight.shadowSlopeBias * (1.0 - 1.0);
+    float compareDepth = projCoords.z - bias;
+
+    // Footprint in texels: largest Vogel offset (< 1.0 * softness) plus the bilinear
+    // neighbour, with margin. Clamped like CLAMP_TO_EDGE clamps the taps.
+    const int TILE_SIZE = 16;   // must match R3D_SHADOW_MINMAX_TILE
+    float mapSize = float(textureSize(uShadowDirTex, 0).x);
+    float radius = uLight.shadowSoftness * mapSize + 2.0;
+    vec2 center = projCoords.xy * mapSize - 0.5;
+    ivec2 last = ivec2(textureSize(uShadowDirTex, 0).xy) - 1;
+    ivec2 t0 = clamp(ivec2(floor(center - radius)), ivec2(0), last) / TILE_SIZE;
+    ivec2 t1 = clamp(ivec2(floor(center + radius)) + 1, ivec2(0), last) / TILE_SIZE;
+
+    vec2 a = texelFetch(uShadowDirMinMaxTex, ivec3(t0.x, t0.y, uLight.shadowLayer), 0).rg;
+    vec2 b = texelFetch(uShadowDirMinMaxTex, ivec3(t1.x, t0.y, uLight.shadowLayer), 0).rg;
+    vec2 c = texelFetch(uShadowDirMinMaxTex, ivec3(t0.x, t1.y, uLight.shadowLayer), 0).rg;
+    vec2 d = texelFetch(uShadowDirMinMaxTex, ivec3(t1.x, t1.y, uLight.shadowLayer), 0).rg;
+    float dMin = min(min(a.x, b.x), min(c.x, d.x));
+    float dMax = max(max(a.y, b.y), max(c.y, d.y));
+
+    // The hardware compares clamp(ref, 0, 1) <= stored; keep 2 units of the 16-bit
+    // depth format as margin so rounding of the reference can't flip a tap
+    const float EPS = 2.0 / 65535.0;
+    float ref = clamp(compareDepth, 0.0, 1.0);
+
+    // 2x2 tiles only cover footprints narrower than a tile (softness up to ~5 texels)
+    bool covered = all(lessThanEqual(t1 - t0, ivec2(1)));
+
+    float shadow;
+    if (covered && ref <= dMin - EPS) shadow = 1.0;
+    else if (covered && ref > dMax + EPS) shadow = 0.0;
+    else
+    {
+        shadow = 0.0;
+        for (int i = 0; i < SHADOW_SAMPLES; ++i)
+        {
+            vec2 offset = diskRot * VOGEL_DISK[i] * uLight.shadowSoftness;
+            shadow += texture(uShadowDirTex, vec4(projCoords.xy + offset, uLight.shadowLayer, compareDepth));
+        }
+        shadow /= float(SHADOW_SAMPLES);
+    }
+
+    vec3 distToBorder = min(projCoords, 1.0 - projCoords);
+    float edgeFade = smoothstep(0.0, 0.05, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
+    float distFade = smoothstep(uLight.range, uLight.range * 0.75, Zvs);
+
+    return mix(1.0, shadow, edgeFade * distFade * uLight.shadowOpacity);
+}
+
 // Computes the march range [tEnter, tExit] along rayDir (from rayOrigin),
 // clamped to uVFog.maxDistance and to the light's range sphere when applicable.
 // tEnter/tExit are both 0.0 when the ray never enters the light's range
@@ -166,7 +225,7 @@
         {
             switch (uLight.type)
             {
-            case LIGHT_DIR:  visibility *= L_SampleShadowDir(uLight, marchPos, depth, 1.0, diskRot); break;
+            case LIGHT_DIR:  visibility *= VFog_SampleShadowDir(marchPos, depth, diskRot); break;
             case LIGHT_SPOT: visibility *= L_SampleShadowSpot(uLight, marchPos, 1.0, diskRot); break;
             case LIGHT_OMNI: visibility *= L_SampleShadowOmni(uLight, marchPos, 1.0, diskRot); break;
             }
--- /dev/null
+++ b/shaders/prepare/shadow_minmax.frag
@@ -0,0 +1,74 @@
+/* shadow_minmax.frag -- Min/max depth per tile of a directional shadow map layer
+ *
+ * Local monolith patch (see patches.md). Used by vfog_radiance.frag to skip the
+ * PCF taps of march steps that are fully lit or fully shadowed.
+ * Two passes (one thread per 256 texels is too serial to keep the GPU busy):
+ *   uPass 0: shadow layer -> min/max of 8x8 texels   (uShadowTex -> RG32F, 1/8 size)
+ *   uPass 1: 2x2 of those -> 16x16 tiles            (uSourceTex -> RG32F, 1/16 size)
+ */
+
+#version 330 core
+
+// Pass 0 is bound by the texel fetch rate: gathering 2x2 texels per fetch makes it
+// ~4x faster (8192^2 map: ~0.35 ms instead of ~1.5 ms). Same result either way.
+#extension GL_ARB_texture_gather : enable
+
+uniform sampler2DArray uShadowTex;  // depth values: compare mode is off during this pass
+uniform sampler2D uSourceTex;
+uniform int uLayer;
+uniform int uPass;
+
+out vec2 FragMinMax;
+
+void main()
+{
+    float dMin = 1.0;
+    float dMax = 0.0;
+
+    if (uPass == 0)
+    {
+#ifdef GL_ARB_texture_gather
+        // A sample exactly on the corner between 4 texels gathers those 4 texels
+        vec2 base = floor(gl_FragCoord.xy) * 8.0;
+        vec2 invSize = 1.0 / vec2(textureSize(uShadowTex, 0).xy);
+        for (int y = 0; y < 4; y++)
+        {
+            for (int x = 0; x < 4; x++)
+            {
+                vec2 uv = (base + vec2(2 * x + 1, 2 * y + 1)) * invSize;
+                vec4 d = textureGather(uShadowTex, vec3(uv, float(uLayer)));
+                dMin = min(dMin, min(min(d.x, d.y), min(d.z, d.w)));
+                dMax = max(dMax, max(max(d.x, d.y), max(d.z, d.w)));
+            }
+        }
+#else
+        ivec2 base = ivec2(gl_FragCoord.xy) * 8;
+        ivec2 last = textureSize(uShadowTex, 0).xy - 1;
+        for (int y = 0; y < 8; y++)
+        {
+            for (int x = 0; x < 8; x++)
+            {
+                float d = texelFetch(uShadowTex, ivec3(min(base + ivec2(x, y), last), uLayer), 0).r;
+                dMin = min(dMin, d);
+                dMax = max(dMax, d);
+            }
+        }
+#endif
+    }
+    else
+    {
+        ivec2 base = ivec2(gl_FragCoord.xy) * 2;
+        ivec2 last = textureSize(uSourceTex, 0) - 1;
+        for (int y = 0; y < 2; y++)
+        {
+            for (int x = 0; x < 2; x++)
+            {
+                vec2 mm = texelFetch(uSourceTex, min(base + ivec2(x, y), last), 0).rg;
+                dMin = min(dMin, mm.x);
+                dMax = max(dMax, mm.y);
+            }
+        }
+    }
+
+    FragMinMax = vec2(dMin, dMax);
+}
```

## Patch 4: fog and sun-shadow fades change when the camera only turns (2026-10-10)

**Symptom.** From a fixed eye, merely rotating the camera changes how a given world spot
looks, most visibly the fog: in the hypostyle hall the far opening glows with sunlit fog
while it is in the middle of the screen and goes dim near the screen edge; on the terrace
and in steep downward views the distance fog and the fog's density thin out toward the
screen edges and move with the view.

**Cause.** Four terms used the pixel's **view depth** (distance along the camera's
forward axis) where they mean distance from the eye. For a fixed world point, view depth
= distance · cos(angle off the view axis), so it changes on a pure rotation (at the 16:9
screen corner it is only 0.57 · distance).

| Term | Where (before the patch) | Effect |
|---|---|---|
| Volumetric fog shadow fade | `vfog_radiance.frag`: `VFog_SampleShadowDir(marchPos, depth, …)` → `distFade = smoothstep(range, 0.75·range, depth)`, and patch 2's skip `depth >= range` | Rays whose surface is ≥ `range` *deep* march fully unshadowed fog (the hall's glowing opening); near the edge the same ray is shadowed |
| Volumetric fog transmittance / emission | `vfog_transmittance.frag`: `rayDist = min(depth, maxDistance)` | Fog thinner toward the edges; also inconsistent with the radiance march, which already integrates over distance |
| Distance fog | `fog.frag`: `FogColorAlpha(depth, …)` | EXP2 fog thinner toward the edges |
| Sun shadow fade (surfaces) | `lighting.frag`: `L_SampleShadowDir(uLight, P, depth, …)` | Shadows on surfaces 75–174 m away appear/disappear with the view direction |

The camera-fitted map itself (`light_dir_view_proj`, centre 0.5 · `range` ahead of the
camera) moves with the view direction too, and `edgeFade` fades its outer 5 % (x, y and
depth). With the fades above made distance-based it no longer matters: every on-screen
point within `range` of the eye stays ≥ 0.19 (16:9, 1920×1006 and 21:9; ≥ 0.12 at 1:1) of
the map size from every border (Monte-Carlo over all view directions, sun direction of
monolith), far from the 0.05 fade band, so `edgeFade` is exactly 1 wherever the shadow is
weighted. Texel grid and content are unchanged (radius and snapping are untouched).

**Fix.** Use the distance from the eye in all four places. Volumetric fog keeps upstream's
per-ray behaviour (patch 2 note) but keyed on the distance to the surface behind the march
(`fragDist`, already computed) instead of its view depth, so the fog is a function of the
world position and the view ray only (what a later world-space visibility cache needs).
Looking straight ahead the result is unchanged at the screen centre; off-centre it is
what the centre shows for the same spot. Patch 2's skip becomes `fragDist >= range` (still
exactly the steps weighted by 0, and since `fragDist >= depth` it skips at least as often).
Patch 3 is untouched (its shortcut doesn't involve the fades).

| File | Change |
|---|---|
| `shaders/deferred/vfog_radiance.frag` | `VFog_SampleShadowDir(…, fadeDist, …)` gets `fragDist`; patch 2's skip uses `fragDist` |
| `shaders/deferred/vfog_transmittance.frag` | `rayDist = min(length(V_GetViewPosition(vTexCoord, depth)), maxDistance)`; includes `wrap/view.glsl` |
| `shaders/deferred/fog.frag` | fog factor from the view-space distance (sky test still by depth); includes `wrap/view.glsl` |
| `shaders/deferred/lighting.frag` | `L_SampleShadowDir(…, length(P - uView.position), …)` |

App side, `src/shadow.c` (`SunShadowNeedsUpdate`) replicates the fade: its `distFade` is
now by distance from the eye. Reuse gets slightly more lenient (frustum corners beyond
`range` no longer need coverage); the "same texels where it covers" guarantee is unchanged.

**Still orientation-dependent in R3D (not changed):**
- `scene/forward.frag` (`L_SampleShadowDir(…, vLinearDepth, …)` and `FogColorMix(…, vLinearDepth)`)
  and `scene/unlit.frag` (`FogColorMix`): forward / unlit objects only, which monolith doesn't
  draw. Same fix applies (`length(vPosition - uViewPosition)`; unlit has no camera
  position uniform).
- Screen-space by nature: the fog's half-resolution march jitter and Vogel-disk rotation
  (`M_HashIGN(gl_FragCoord)`), the bilateral upsample (`vfog_compose.frag`, weights by view
  depth), SSAO, SSIL, bloom, FXAA. Measured below; they stay at the reprojection noise level.
- The camera-fitted shadow map still moves with the view (re-render cost, not image): a
  rotation-stable fit (centre on the eye) would let the app never re-render when only turning.

**Verified.**
- `glslangValidator` passes all four shaders (includes resolved with `scripts/glsl_processor.py`).
  `./build.sh` and `./build.sh --win`: zero warnings.
- Rotation invariance, measured: from a fixed eye, shots at yaw ±10/20/30° (and pitch −15/−7/+13°
  in the hall) are reprojected into the reference shot with the pure-rotation homography and
  diffed on the overlap (4× downscaled to drop resampling noise). Mean |Δ| (0–255) / share of
  pixels with |Δ| > 6, averaged over 6–9 angles each, before → after:

  | Location (`--pos`, base `--look`) | all effects | `--off 345` | `--off 1345` (dist. fog only) | `--off 12345` (no fog) |
  |---|---|---|---|---|
  | Hall (−6 −0.02 34, 160 7) | 0.90 / 0.92 % → 0.60 / 0.19 % | 0.89 / 0.87 % → 0.60 / 0.14 % | 1.48 / 3.54 % → 0.65 / 0.22 % | 0.81 / 0.84 % → 0.81 / 0.83 % |
  | Canyon (0 −0.02 88, 180 3) | 0.84 / 1.03 % → 0.68 / 0.68 % | 0.71 / 0.46 % → 0.56 / 0.16 % | 0.73 / 0.64 % → 0.57 / 0.10 % | 0.62 / 0.32 % → 0.62 / 0.30 % |
  | Terrace (8 11.98 −70, 195 10) | 0.69 / 0.04 % → 0.51 / 0.02 % | 0.63 / 0.01 % → 0.50 / 0.01 % | 2.41 / 9.00 % → 0.65 / 0.04 % | 0.82 / 0.52 % → 0.82 / 0.52 % |
  | Steep (−52.22 61.62 39.53, 140 −40) | 0.90 / 0.25 % → 0.41 / 0.00 % | 0.94 / 0.35 % → 0.42 / 0.00 % | 3.66 / 17.4 % → 0.49 / 0.00 % | 3.47 / 10.4 % → 0.83 / 0.54 % |

  Volumetric fog alone (signed difference `--off 345` − `--off 1345`, reprojected): hall
  1.14 / 1.50 % (max 70) → 0.48 / 0.01 %, canyon 0.59 / 0.30 % → 0.37 / 0.02 %, terrace
  2.21 / 7.06 % → 0.52 / 0.00 %, steep 3.47 / 16.1 % → 0.46 / 0.00 %. Per term (fixed one at a
  time): sun shadow fade = the steep `12345` column; distance fog = the `1345` column;
  transmittance = most of the terrace/steep fog error; the shadow fade by view depth = the hall
  and canyon fog error (hall 0.64 % → 0.01 %). Screen-space residual (SSAO / SSIL / bloom, no
  fog): within ±0.5 % of the `12345` noise floor.
- Look vs. before (26 verification shots): 127 534 pixels differ by > 8/255 in total (0.34 %);
  10 images have none. Largest: yaw sweep y 1.6 / yaw 240 (51 221 px, max 74: the opening at the
  right screen edge now glows with sunlit fog as it does at the centre; region 11 % brighter), Stairs view 4
  (37 717 px, max 19: far facade beyond 75 m, slightly brighter: off-centre, shadows now fade and fog thickens by true distance), Tower view 6 (13 152 px, max 28).
  Eye y 100 sweeps: max 6/255.
- Shadow reuse still exact: 7 shots after 30 frames of turning (2–12°/frame, some also moving)
  match `--shadow-always` (≤ 136 pixels > 2/255, max 13: the 16-bit depth-quantisation noise).

```diff
--- a/shaders/deferred/lighting.frag
+++ b/shaders/deferred/lighting.frag
@@ -137,7 +137,9 @@
         mat2 diskRot = L_ShadowDebandingMatrix(gl_FragCoord.xy);
         switch (uLight.type)
         {
-        case LIGHT_DIR:  shadow *= L_SampleShadowDir(uLight, P, depth, NoL, diskRot); break;
+        // Fade by distance from the eye, not view depth: view depth changes when the
+        // camera only turns (local patch 4, see patches.md)
+        case LIGHT_DIR:  shadow *= L_SampleShadowDir(uLight, P, length(P - uView.position), NoL, diskRot); break;
         case LIGHT_SPOT: shadow *= L_SampleShadowSpot(uLight, P, NoL, diskRot); break;
         case LIGHT_OMNI: shadow *= L_SampleShadowOmni(uLight, P, NoL, diskRot); break;
         }
--- a/shaders/deferred/fog.frag
+++ b/shaders/deferred/fog.frag
@@ -10,6 +10,7 @@
 
 #include <ubo/view.glsl>
 #include <wrap/fog.glsl>
+#include <wrap/view.glsl>
 
 noperspective in vec2 vTexCoord;
 uniform sampler2D uDepthTex;
@@ -18,5 +19,9 @@
 void main()
 {
     float depth = texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r;
-    FragColor = FogColorAlpha(depth, uView.far);
+
+    // Fog by distance from the eye, not view depth: view depth changes when the
+    // camera only turns (local patch 4, see patches.md)
+    float dist = length(V_GetViewPosition(vTexCoord, depth));
+    FragColor = vec4(uFog.color.rgb, (depth >= uView.far) ? uFog.skyAffect : FogFactor(dist));
 }
--- a/shaders/deferred/vfog_transmittance.frag
+++ b/shaders/deferred/vfog_transmittance.frag
@@ -15,6 +15,7 @@
 #include <lib/math.glsl>
 #include <ubo/view.glsl>
 #include <ubo/fx.glsl>
+#include <wrap/view.glsl>
 
 // =========================
 // In - Varyings
@@ -41,7 +42,9 @@
 void main()
 {
     float depth = texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r;
-    float rayDist = min(depth, uVFog.maxDistance);
+    // Distance along the view ray, not view depth: view depth changes when the camera
+    // only turns, and the radiance march integrates over distance (local patch 4)
+    float rayDist = min(length(V_GetViewPosition(vTexCoord, depth)), uVFog.maxDistance);
 
     // Analytic transmittance over the full ray distance
     float sigmaT = uVFog.scatteringDensity + uVFog.absortionDensity;
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -70,7 +70,11 @@
 // when the reference depth is in front of (or behind) every texel the 8 PCF taps can
 // touch, each tap returns exactly 1 (or 0), so the taps are skipped. The texels come
 // from the min/max depth tiles of uShadowDirMinMaxTex, 2x2 tiles cover the footprint.
-float VFog_SampleShadowDir(vec3 Pws, float Zvs, mat2 diskRot)
+// fadeDist replaces L_SampleShadowDir's view depth (local patch 4): the distance from
+// the eye to the surface behind the march, so the fade doesn't change when the camera
+// only turns. Within that distance (< range) every step on screen lies well inside the
+// camera-fitted map, so edgeFade is 1 there and doesn't depend on the camera either.
+float VFog_SampleShadowDir(vec3 Pws, float fadeDist, mat2 diskRot)
 {
     vec4 Pls = uLight.viewProj * vec4(Pws, 1.0);
     vec3 projCoords = Pls.xyz / Pls.w * 0.5 + 0.5;
@@ -118,7 +122,7 @@
 
     vec3 distToBorder = min(projCoords, 1.0 - projCoords);
     float edgeFade = smoothstep(0.0, 0.05, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
-    float distFade = smoothstep(uLight.range, uLight.range * 0.75, Zvs);
+    float distFade = smoothstep(uLight.range, uLight.range * 0.75, fadeDist);
 
     return mix(1.0, shadow, edgeFade * distFade * uLight.shadowOpacity);
 }
@@ -202,10 +206,10 @@
     mat2 diskRot = L_ShadowDebandingMatrix(gl_FragCoord.xy);
     bool hasShadow = uLight.shadowLayer >= 0 && uLight.shadowOpacity != 0.0;
 
-    // L_SampleShadowDir fades the shadow out by the pixel's view depth (constant along
-    // the ray) and weights it by exactly 0 at depth >= range, e.g. on sky pixels.
-    // Skip its taps there: same result, no wasted PCF lookups on every march step.
-    if (uLight.type == LIGHT_DIR && depth >= uLight.range) hasShadow = false;
+    // VFog_SampleShadowDir fades the shadow out by the distance to the surface behind the
+    // march (constant along the ray) and weights it by exactly 0 at fragDist >= range,
+    // e.g. on sky pixels. Skip its taps there: same result, no wasted PCF lookups.
+    if (uLight.type == LIGHT_DIR && fragDist >= uLight.range) hasShadow = false;
 
     // Precompute inverses used inside the loop
     float invRange = 1.0 / max(uLight.range, 1e-4);
@@ -225,7 +229,7 @@
         {
             switch (uLight.type)
             {
-            case LIGHT_DIR:  visibility *= VFog_SampleShadowDir(marchPos, depth, diskRot); break;
+            case LIGHT_DIR:  visibility *= VFog_SampleShadowDir(marchPos, fragDist, diskRot); break;
             case LIGHT_SPOT: visibility *= L_SampleShadowSpot(uLight, marchPos, 1.0, diskRot); break;
             case LIGHT_OMNI: visibility *= L_SampleShadowOmni(uLight, marchPos, 1.0, diskRot); break;
             }
```

## Patch 5: per-pass GPU profiler (2026-10-10)

**Symptom.** Not a bug: Phase 3 (render static work once) needs to know where the GPU time
goes before anything gets cached. Until now the only numbers were whole-frame times and
A/B runs with effects switched off, which can't separate e.g. the volumetric fog's march
from its upsample, or show what a shadow re-render costs.

**Cause / approach.** R3D has no timing hooks. `R3D_End()` runs a fixed sequence of
passes, so timer queries around those calls give a complete breakdown.

**Change.** `GL_TIME_ELAPSED` queries around each pass call in `R3D_End()` (the volumetric
fog's three sub-passes are timed separately inside `pass_deferred_volumetric_fog()`), plus
two `GL_TIMESTAMP` queries at the start and end of `R3D_End()` for the whole span.
- Queries sit in a ring of 4 frames. At the start of each `R3D_End()` (and in
  `R3D_PopProfilerFrame()`), finished frames are read back oldest first, only when
  `GL_QUERY_RESULT_AVAILABLE` says their last query is done, so the CPU never waits on the
  GPU. (It would block only if the GPU fell more than 4 frames behind, which the driver's
  frame queue prevents.) Results go into a 16-entry queue for the app.
- `TIME_ELAPSED` queries can't nest, so only top-level pass calls are timed: one query per
  pass per frame. Passes that don't run on a frame report 0, so averages over frames are
  the average cost per frame (e.g. a shadow re-render on 21% of frames shows as 21% of its
  cost). Not timed: the G-buffer clear, screen-shader stages (none in monolith) and the
  gaps between passes. Together they are `total − sum(passes)`, ~0.06 ms here.
- **Compile-time switch:** CMake option `R3D_GPU_PROFILER` (default OFF;
  monolith's `build.sh` turns it ON for Linux and Windows). Without it the `PROF_*` macros
  expand to `((void)0)` and the public functions are stubs (`R3D_IsProfilerAvailable()`
  returns false), so the app code needs no `#ifdef`.
- **Runtime switch:** compiled in, the profiler stays off until
  `R3D_SetProfilerEnabled(true)`. While off, each pass costs one predictable branch and no
  GL calls. Rendering is never touched: no state changes, only query objects.
- API (`include/r3d/r3d_profiler.h`, not included by `r3d.h`): `R3D_IsProfilerAvailable`,
  `R3D_SetProfilerEnabled` (false also deletes the queries; call it before `R3D_Close`),
  `R3D_IsProfilerEnabled`, `R3D_SetProfilerTag` (an int stored with the next frames, so the
  app can map late results to the frame that produced them), `R3D_PopProfilerFrame`,
  `R3D_FlushProfiler` (blocking, once at the end of a measurement),
  `R3D_GetProfilerDroppedCount`, `R3D_GetProfilerPassName`. The GL entry points
  (`glQueryCounter`, `glGetQueryObjectui64v`, ...) come through R3D's glad loader, which is
  why it also builds with MinGW.

| File | Change |
|---|---|
| `include/r3d/r3d_profiler.h` | new: pass enum, `R3D_ProfilerFrame`, API |
| `src/r3d_draw.c` | profiler ring + read-back (`#ifdef R3D_GPU_PROFILER`), `PROF_PASS()`/`PROF_BEGIN`/`PROF_END` around the passes in `R3D_End()` and the 3 vfog sub-passes, API functions (stubs without the define) |
| `CMakeLists.txt` | `option(R3D_GPU_PROFILER ...)` → `target_compile_definitions(r3d PRIVATE R3D_GPU_PROFILER)` |

**Verified.**
- Image: `--shot` sweeps (26 shots: 7 viewpoints, yaw sweeps at y 1.6/60/100, the steep view)
  with the profiler compiled in, compiled in **and enabled** during the shot (temporary
  test build), and both with the unoptimised and the Release R3D: 0 pixels differ from the
  pre-patch baseline in every case.
- Cost: interleaved headless pairs (full 600-frame runs), Release, profiler on vs.
  `--no-profile`: 5.021/5.094/4.972 vs. 4.987/5.158/5.097 ms. No measurable overhead.
  Compiled out vs. compiled in but off (unoptimised R3D, 4 rotated rounds, noisy GPU clock
  states): best runs 5.007 vs. 5.003 ms, i.e. no difference either.
- Sanity: sum of passes + untimed rest = GPU total; GPU total + CPU time ≈ headless frame
  time (headless runs `glFinish` every frame, so CPU and GPU don't overlap). The shadow-map
  row divided by the re-render fraction gives ~1.2 ms per re-render, matching the earlier
  A/B estimate in `.claude/skills/lighting-fog-shadows/r3d-pitfalls.md` §3; min/max reduction ~0.37 ms per re-render
  (§7.3 said ~0.35).
- Builds without warnings with `-Werror` (R3D's own flags) on Linux (unoptimised and
  Release builds) and MinGW; runs under wine too.

**Upstream.** Not upstream; monolith-specific tooling. Worth offering if upstream wants a
profiler, but the pass list would have to follow their `R3D_End()`.

```diff
diff --git a/CMakeLists.txt b/CMakeLists.txt
index 62c4e16..3059644 100644
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -35,6 +35,7 @@ option(R3D_ASSIMP_VENDORED "Use vendored assimp from submodule" OFF)
 option(R3D_SUPPORT_ASSIMP "Build with Assimp importer support" ON)
 option(R3D_BUILD_EXAMPLES "Build the examples" ${R3D_IS_MAIN})
 option(R3D_BUILD_DOCS "Build the doxygen documentation" OFF)
+option(R3D_GPU_PROFILER "Compile in the per-pass GPU timer queries (local patch, see patches.md)" OFF)
 
 # ========================================
 # Output Directories
@@ -427,6 +428,11 @@ if(CMAKE_VERSION VERSION_GREATER 3.12)
     set_property(TARGET ${PROJECT_NAME} PROPERTY C_STANDARD 11)
 endif()
 
+# Local patch (see patches.md): per-pass GPU profiler, see include/r3d/r3d_profiler.h
+if(R3D_GPU_PROFILER)
+    target_compile_definitions(${PROJECT_NAME} PRIVATE R3D_GPU_PROFILER)
+endif()
+
 if(MSVC)
     target_compile_options(${PROJECT_NAME} PRIVATE /experimental:c11atomics)
     target_compile_definitions(${PROJECT_NAME} PRIVATE _CRT_SECURE_NO_WARNINGS)
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index 4ace8b1..cde6150 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -7,9 +7,11 @@
  */
 
 #include <r3d/r3d_draw.h>
+#include <r3d/r3d_profiler.h>
 #include <r3d_config.h>
 #include <raymath.h>
 #include <stddef.h>
+#include <string.h>
 #include <float.h>
 #include <rlgl.h>
 #include <glad.h>
@@ -52,6 +54,155 @@
 #define IS_SHADOW_CAST_ONLY(mode)               \
     ((R3D_SHADOW_CAST_ONLY_MASK & (1 << (mode))) != 0)
 
+// ========================================
+// GPU PROFILER (local patch, see patches.md)
+// ========================================
+
+// Per-pass GL_TIME_ELAPSED queries around the passes of R3D_End(), plus GL_TIMESTAMP
+// queries at its start and end. Each frame records into one slot of a ring; a slot is
+// read back only once its last query is available, and before the ring wraps around,
+// so the CPU doesn't wait on the GPU. Compiled in with -DR3D_GPU_PROFILER; without it
+// PROF_* expand to nothing and the public functions are stubs.
+
+#ifdef R3D_GPU_PROFILER
+
+#define PROF_RING  4    //< frames in flight; drivers queue at most ~3, so a full ring never stalls
+#define PROF_QUEUE 16   //< finished results waiting for R3D_PopProfilerFrame()
+
+typedef struct {
+    GLuint pass[R3D_PROFILER_PASS_COUNT];
+    GLuint tsBegin, tsEnd;
+    bool used[R3D_PROFILER_PASS_COUNT];
+    bool pending;                       //< recorded, not read back yet
+    uint64_t id;
+    int tag;
+} prof_slot_t;
+
+static struct {
+    bool enabled;
+    bool created;
+    bool recording;                     //< inside R3D_End() of a profiled frame
+    int active;                         //< open pass or -1 (TIME_ELAPSED queries can't nest)
+    int slot;                           //< slot of the current / last recorded frame
+    int tag;
+    uint64_t nextId;
+    prof_slot_t slots[PROF_RING];
+    R3D_ProfilerFrame queue[PROF_QUEUE];
+    int queueHead, queueCount, dropped;
+} PROF = { .active = -1, .tag = -1 };
+
+static void prof_read_slot(prof_slot_t* s)
+{
+    R3D_ProfilerFrame f = { .id = s->id, .tag = s->tag };
+
+    GLuint64 t0 = 0, t1 = 0;
+    glGetQueryObjectui64v(s->tsBegin, GL_QUERY_RESULT, &t0);
+    glGetQueryObjectui64v(s->tsEnd, GL_QUERY_RESULT, &t1);
+    f.totalMs = (float)((double)(t1 - t0) * 1e-6);
+
+    for (int i = 0; i < R3D_PROFILER_PASS_COUNT; i++) {
+        if (!s->used[i]) continue;
+        GLuint64 ns = 0;
+        glGetQueryObjectui64v(s->pass[i], GL_QUERY_RESULT, &ns);
+        f.passMs[i] = (float)((double)ns * 1e-6);
+        f.ran[i] = true;
+    }
+    s->pending = false;
+
+    if (PROF.queueCount == PROF_QUEUE) {
+        PROF.queueHead = (PROF.queueHead + 1) % PROF_QUEUE;
+        PROF.queueCount--;
+        PROF.dropped++;
+    }
+    PROF.queue[(PROF.queueHead + PROF.queueCount) % PROF_QUEUE] = f;
+    PROF.queueCount++;
+}
+
+// Reads back finished slots, oldest first; stops at the first unfinished one so results
+// stay in order. Non-blocking unless 'wait' is set.
+static void prof_collect(bool wait)
+{
+    for (int k = 1; k <= PROF_RING; k++) {
+        prof_slot_t* s = &PROF.slots[(PROF.slot + k) % PROF_RING];
+        if (!s->pending) continue;
+        if (!wait) {
+            GLuint available = GL_FALSE;
+            glGetQueryObjectuiv(s->tsEnd, GL_QUERY_RESULT_AVAILABLE, &available);
+            if (!available) break;
+        }
+        prof_read_slot(s);
+    }
+}
+
+static void prof_frame_begin(void)
+{
+    if (!PROF.enabled) return;
+
+    if (!PROF.created) {
+        for (int i = 0; i < PROF_RING; i++) {
+            glGenQueries(R3D_PROFILER_PASS_COUNT, PROF.slots[i].pass);
+            glGenQueries(1, &PROF.slots[i].tsBegin);
+            glGenQueries(1, &PROF.slots[i].tsEnd);
+        }
+        PROF.created = true;
+    }
+
+    prof_collect(false);
+
+    PROF.slot = (PROF.slot + 1) % PROF_RING;
+    prof_slot_t* s = &PROF.slots[PROF.slot];
+    if (s->pending) prof_read_slot(s);  //< ring full: only if the GPU is > PROF_RING frames behind
+
+    memset(s->used, 0, sizeof(s->used));
+    s->id = PROF.nextId++;
+    s->tag = PROF.tag;
+    glQueryCounter(s->tsBegin, GL_TIMESTAMP);
+    PROF.recording = true;
+}
+
+static void prof_frame_end(void)
+{
+    if (!PROF.recording) return;
+    prof_slot_t* s = &PROF.slots[PROF.slot];
+    glQueryCounter(s->tsEnd, GL_TIMESTAMP);
+    s->pending = true;
+    PROF.recording = false;
+}
+
+static void prof_begin(R3D_ProfilerPass pass)
+{
+    if (!PROF.recording) return;
+    prof_slot_t* s = &PROF.slots[PROF.slot];
+    if (PROF.active >= 0 || s->used[pass]) return;  //< no nesting, one query per pass and frame
+    glBeginQuery(GL_TIME_ELAPSED, s->pass[pass]);
+    s->used[pass] = true;
+    PROF.active = (int)pass;
+}
+
+static void prof_end(void)
+{
+    if (PROF.active < 0) return;
+    glEndQuery(GL_TIME_ELAPSED);
+    PROF.active = -1;
+}
+
+#define PROF_FRAME_BEGIN()  prof_frame_begin()
+#define PROF_FRAME_END()    prof_frame_end()
+#define PROF_BEGIN(pass)    prof_begin(pass)
+#define PROF_END()          prof_end()
+
+#else
+
+#define PROF_FRAME_BEGIN()  ((void)0)
+#define PROF_FRAME_END()    ((void)0)
+#define PROF_BEGIN(pass)    ((void)0)
+#define PROF_END()          ((void)0)
+
+#endif // R3D_GPU_PROFILER
+
+// Times one pass call: PROF_PASS(R3D_PROFILER_SSAO, ssaoSource = pass_prepare_ssao());
+#define PROF_PASS(pass, ...) do { PROF_BEGIN(pass); __VA_ARGS__; PROF_END(); } while (0)
+
 // ========================================
 // INTERNAL FUNCTIONS
 // ========================================
@@ -140,6 +291,8 @@ void R3D_BeginPro(R3D_View view)
 
 void R3D_End(void)
 {
+    PROF_FRAME_BEGIN();
+
     r3d_render_prepare_drawing(); // bind global VAO
 
     /* --- Invalidates OpenGL cache and save some infos --- */
@@ -158,10 +311,10 @@ void R3D_End(void)
 
     if (r3d_light_has_shadow_job())
     {
-        pass_scene_shadows();
+        PROF_PASS(R3D_PROFILER_SHADOWS, pass_scene_shadows());
     }
 
-    pass_scene_shadow_minmax();
+    PROF_PASS(R3D_PROFILER_SHADOW_MINMAX, pass_scene_shadow_minmax());
 
     r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_DIR, r3d_light_shadow_map(R3D_LIGHT_DIR));
     r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_SPOT, r3d_light_shadow_map(R3D_LIGHT_SPOT));
@@ -177,7 +330,7 @@ void R3D_End(void)
 
         if (r3d_env_has_any_probe_jobs())
         {
-            pass_scene_probes();
+            PROF_PASS(R3D_PROFILER_PROBES, pass_scene_probes());
         }
     }
 
@@ -210,10 +363,10 @@ void R3D_End(void)
 
     if (r3d_render_has_opaque())
     {
-        pass_scene_geometry();
+        PROF_PASS(R3D_PROFILER_GEOMETRY, pass_scene_geometry());
 
-        if (r3d_render_has_decals()) pass_scene_decals();
-        if (r3d_light_has_visible()) pass_deferred_lights();
+        if (r3d_render_has_decals()) PROF_PASS(R3D_PROFILER_DECALS, pass_scene_decals());
+        if (r3d_light_has_visible()) PROF_PASS(R3D_PROFILER_LIGHTS, pass_deferred_lights());
 
         bool ssao = R3D.environment.ssao.enabled;
         bool ssil = R3D.environment.ssil.enabled;
@@ -224,20 +377,22 @@ void R3D_End(void)
 
         if (ssao || ssil || ssgi || ssr || vfog || dof)
         {
+            PROF_BEGIN(R3D_PROFILER_PYRAMID);
             pass_prepare_pyramid();
 
             if (ssao || ssil || ssgi || ssr) pass_prepare_downsample(R3D_TARGET_NORMAL, 1);
             // skip ssr check for radiance, we re-downsample during ssr for the full ambient reflection
             if (ssil || ssgi) pass_prepare_downsample(R3D_TARGET_RADIANCE, 1);
+            PROF_END();
         }
 
-        if (ssao) ssaoSource = pass_prepare_ssao();
-        if (ssil) ssilSource = pass_prepare_ssil();
-        if (ssgi) ssgiSource = pass_prepare_ssgi();
-        pass_deferred_ambient(ssaoSource, ssilSource, ssgiSource);
+        if (ssao) PROF_PASS(R3D_PROFILER_SSAO, ssaoSource = pass_prepare_ssao());
+        if (ssil) PROF_PASS(R3D_PROFILER_SSIL, ssilSource = pass_prepare_ssil());
+        if (ssgi) PROF_PASS(R3D_PROFILER_SSGI, ssgiSource = pass_prepare_ssgi());
+        PROF_PASS(R3D_PROFILER_AMBIENT, pass_deferred_ambient(ssaoSource, ssilSource, ssgiSource));
 
-        if (ssr) ssrSource = pass_prepare_ssr();
-        pass_deferred_compose(sceneTarget, ssrSource);
+        if (ssr) PROF_PASS(R3D_PROFILER_SSR, ssrSource = pass_prepare_ssr());
+        PROF_PASS(R3D_PROFILER_COMPOSE, pass_deferred_compose(sceneTarget, ssrSource));
     }
     else
     {
@@ -251,11 +406,11 @@ void R3D_End(void)
 
     /* --- Then background/fog and forward rendering --- */
 
-    pass_scene_background(sceneTarget);
+    PROF_PASS(R3D_PROFILER_BACKGROUND, pass_scene_background(sceneTarget));
 
     if (R3D.environment.fog.mode != R3D_FOG_DISABLED)
     {
-        pass_deferred_fog(sceneTarget);
+        PROF_PASS(R3D_PROFILER_FOG, pass_deferred_fog(sceneTarget));
     }
 
     if (R3D.environment.volumetricFog.enabled)
@@ -263,7 +418,7 @@ void R3D_End(void)
         pass_deferred_volumetric_fog(sceneTarget);
     }
 
-    pass_scene_forward(sceneTarget);
+    PROF_PASS(R3D_PROFILER_FORWARD, pass_scene_forward(sceneTarget));
 
     /* --- Applying effects over the scene and final blit --- */
 
@@ -272,31 +427,31 @@ void R3D_End(void)
 
     if (R3D.environment.dof.mode != R3D_DOF_DISABLED)
     {
-        sceneTarget = pass_post_dof(sceneTarget);
+        PROF_PASS(R3D_PROFILER_DOF, sceneTarget = pass_post_dof(sceneTarget));
     }
 
     if (R3D.environment.bloom.mode != R3D_BLOOM_DISABLED)
     {
-        sceneTarget = pass_post_bloom(sceneTarget);
+        PROF_PASS(R3D_PROFILER_BLOOM, sceneTarget = pass_post_bloom(sceneTarget));
     }
 
     if (R3D.environment.autoExposure.enabled)
     {
-        sceneTarget = pass_post_auto_exposure(sceneTarget);
+        PROF_PASS(R3D_PROFILER_AUTO_EXPOSURE, sceneTarget = pass_post_auto_exposure(sceneTarget));
     }
 
     sceneTarget = pass_post_screen(R3D_SCREEN_SHADER_STAGE_POST, sceneTarget);
-    sceneTarget = pass_post_output(sceneTarget);
+    PROF_PASS(R3D_PROFILER_OUTPUT, sceneTarget = pass_post_output(sceneTarget));
 
     sceneTarget = pass_post_screen(R3D_SCREEN_SHADER_STAGE_OUTPUT, sceneTarget);
 
     switch (R3D.aaMode)
     {
     case R3D_ANTI_ALIASING_MODE_FXAA:
-        sceneTarget = pass_post_fxaa(sceneTarget);
+        PROF_PASS(R3D_PROFILER_AA, sceneTarget = pass_post_fxaa(sceneTarget));
         break;
     case R3D_ANTI_ALIASING_MODE_SMAA:
-        sceneTarget = pass_post_smaa(sceneTarget);
+        PROF_PASS(R3D_PROFILER_AA, sceneTarget = pass_post_smaa(sceneTarget));
         break;
     default:
         break;
@@ -304,6 +459,7 @@ void R3D_End(void)
 
     sceneTarget = pass_post_screen(R3D_SCREEN_SHADER_STAGE_FINAL, sceneTarget);
 
+    PROF_BEGIN(R3D_PROFILER_BLIT);
     switch (R3D.outputMode)
     {
     case R3D_OUTPUT_SCENE:    blit_to_screen(r3d_target_swap_scene(sceneTarget)); break;
@@ -319,11 +475,14 @@ void R3D_End(void)
     case R3D_OUTPUT_BLOOM:    visualize_to_screen(R3D_TARGET_BLOOM); break;
     case R3D_OUTPUT_DOF:      visualize_to_screen(R3D_TARGET_DOF_COC); break;
     }
+    PROF_END();
 
     /* --- Reset internal stuff and states changed by R3D --- */
 
     r3d_stack_reset(R3D.stack);
     cleanup_after_render();
+
+    PROF_FRAME_END();
 }
 
 void R3D_BeginCluster(BoundingBox aabb)
@@ -2320,13 +2479,16 @@ void pass_deferred_volumetric_fog(r3d_target_t sceneTarget)
 
     R3D_TARGET_BIND_LOAD(0, false, sceneTarget);
 
+    PROF_BEGIN(R3D_PROFILER_VFOG_TRANSMITTANCE);
     R3D_SHADER_USE(deferred.vfogTransmittance);
     R3D_SHADER_BIND_SAMPLER(deferred.vfogTransmittance, uDepthTex, r3d_target_get_level(R3D_TARGET_DEPTH, 0));
 
     R3D_RENDER_SCREEN();
+    PROF_END();
 
     /* --- Accumulate radiance in half resolution --- */
 
+    PROF_BEGIN(R3D_PROFILER_VFOG_RADIANCE);
     R3D_TARGET_BIND_CLEAR(1, false, R3D_TARGET_VFOG_RAD);
 
     r3d_driver_enable(GL_SCISSOR_TEST);
@@ -2372,9 +2534,11 @@ void pass_deferred_volumetric_fog(r3d_target_t sceneTarget)
 
     r3d_driver_set_scissor(0, 0, R3D_TARGET_SIZE_W, R3D_TARGET_SIZE_H);
     r3d_driver_disable(GL_SCISSOR_TEST);
+    PROF_END();
 
     /* --- Compose radiance to the scene --- */
 
+    PROF_BEGIN(R3D_PROFILER_VFOG_COMPOSE);
     R3D_TARGET_BIND_LOAD(0, false, sceneTarget);
     R3D_SHADER_USE(deferred.vfogCompose);
 
@@ -2385,6 +2549,7 @@ void pass_deferred_volumetric_fog(r3d_target_t sceneTarget)
     R3D_SHADER_BIND_SAMPLER(deferred.vfogCompose, uDepthTex, r3d_target_get_levels(R3D_TARGET_DEPTH, 0, 1));
 
     R3D_RENDER_SCREEN();
+    PROF_END();
 }
 
 void pass_scene_forward(r3d_target_t sceneTarget)
@@ -2988,3 +3153,106 @@ void cleanup_after_render(void)
     }
 #endif
 }
+
+// ========================================
+// GPU PROFILER API (local patch, see patches.md)
+// ========================================
+
+static const char* PROF_PASS_NAMES[R3D_PROFILER_PASS_COUNT] = {
+    [R3D_PROFILER_SHADOWS]            = "shadow maps",
+    [R3D_PROFILER_SHADOW_MINMAX]      = "shadow min/max",
+    [R3D_PROFILER_PROBES]             = "probes",
+    [R3D_PROFILER_GEOMETRY]           = "geometry",
+    [R3D_PROFILER_DECALS]             = "decals",
+    [R3D_PROFILER_LIGHTS]             = "lights",
+    [R3D_PROFILER_PYRAMID]            = "depth pyramid",
+    [R3D_PROFILER_SSAO]               = "SSAO",
+    [R3D_PROFILER_SSIL]               = "SSIL",
+    [R3D_PROFILER_SSGI]               = "SSGI",
+    [R3D_PROFILER_SSR]                = "SSR",
+    [R3D_PROFILER_AMBIENT]            = "ambient",
+    [R3D_PROFILER_COMPOSE]            = "compose",
+    [R3D_PROFILER_BACKGROUND]         = "background",
+    [R3D_PROFILER_FOG]                = "fog",
+    [R3D_PROFILER_VFOG_TRANSMITTANCE] = "vfog transmit",
+    [R3D_PROFILER_VFOG_RADIANCE]      = "vfog radiance",
+    [R3D_PROFILER_VFOG_COMPOSE]       = "vfog upsample",
+    [R3D_PROFILER_FORWARD]            = "forward",
+    [R3D_PROFILER_DOF]                = "DoF",
+    [R3D_PROFILER_BLOOM]              = "bloom",
+    [R3D_PROFILER_AUTO_EXPOSURE]      = "auto exposure",
+    [R3D_PROFILER_OUTPUT]             = "tonemap",
+    [R3D_PROFILER_AA]                 = "FXAA/SMAA",
+    [R3D_PROFILER_BLIT]               = "blit",
+};
+
+const char* R3D_GetProfilerPassName(R3D_ProfilerPass pass)
+{
+    if ((int)pass < 0 || pass >= R3D_PROFILER_PASS_COUNT) return "?";
+    return PROF_PASS_NAMES[pass];
+}
+
+#ifdef R3D_GPU_PROFILER
+
+bool R3D_IsProfilerAvailable(void)
+{
+    return true;
+}
+
+void R3D_SetProfilerEnabled(bool enabled)
+{
+    if (enabled == PROF.enabled) return;
+    if (!enabled && PROF.created) {
+        for (int i = 0; i < PROF_RING; i++) {
+            glDeleteQueries(R3D_PROFILER_PASS_COUNT, PROF.slots[i].pass);
+            glDeleteQueries(1, &PROF.slots[i].tsBegin);
+            glDeleteQueries(1, &PROF.slots[i].tsEnd);
+        }
+        memset(PROF.slots, 0, sizeof(PROF.slots));
+        PROF.created = false;
+        PROF.queueHead = PROF.queueCount = 0;
+    }
+    PROF.enabled = enabled;
+}
+
+bool R3D_IsProfilerEnabled(void)
+{
+    return PROF.enabled;
+}
+
+void R3D_SetProfilerTag(int tag)
+{
+    PROF.tag = tag;
+}
+
+bool R3D_PopProfilerFrame(R3D_ProfilerFrame* frame)
+{
+    if (PROF.enabled) prof_collect(false);
+    if (PROF.queueCount == 0) return false;
+    *frame = PROF.queue[PROF.queueHead];
+    PROF.queueHead = (PROF.queueHead + 1) % PROF_QUEUE;
+    PROF.queueCount--;
+    return true;
+}
+
+void R3D_FlushProfiler(void)
+{
+    if (PROF.enabled && PROF.created) prof_collect(true);
+}
+
+int R3D_GetProfilerDroppedCount(void)
+{
+    return PROF.dropped;
+}
+
+#else
+
+bool R3D_IsProfilerAvailable(void) { return false; }
+void R3D_SetProfilerEnabled(bool enabled) { (void)enabled; }
+bool R3D_IsProfilerEnabled(void) { return false; }
+void R3D_SetProfilerTag(int tag) { (void)tag; }
+bool R3D_PopProfilerFrame(R3D_ProfilerFrame* frame) { (void)frame; return false; }
+void R3D_FlushProfiler(void) { }
+int R3D_GetProfilerDroppedCount(void) { return 0; }
+
+#endif // R3D_GPU_PROFILER
diff --git a/include/r3d/r3d_profiler.h b/include/r3d/r3d_profiler.h
new file mode 100644
index 0000000..41313be
--- /dev/null
+++ b/include/r3d/r3d_profiler.h
@@ -0,0 +1,112 @@
+/* r3d_profiler.h -- R3D GPU pass profiler (local monolith patch, see patches.md).
+ *
+ * Per-pass GPU timings of R3D_End(), measured with GL_TIME_ELAPSED queries plus two
+ * GL_TIMESTAMP queries for the whole R3D_End() span. Queries live in a ring of frames
+ * and are read back a few frames later, only once available, so the CPU never waits
+ * for the GPU (except when the ring is full, which the driver's frame queue prevents).
+ *
+ * The code is compiled in only when R3D is built with -DR3D_GPU_PROFILER=ON. Without it
+ * these functions still exist: R3D_IsProfilerAvailable() returns false and the rest
+ * are no-ops. Even when compiled in, the profiler is off until R3D_SetProfilerEnabled
+ * (true); while off, each pass costs one predictable branch and issues no GL calls.
+ * Rendering itself is never changed by the profiler.
+ */
+
+#ifndef R3D_PROFILER_H
+#define R3D_PROFILER_H
+
+#include "./r3d_platform.h"
+#include <stdbool.h>
+#include <stdint.h>
+
+#ifdef __cplusplus
+extern "C" {
+#endif
+
+/**
+ * @brief The timed passes, in R3D_End() order.
+ */
+typedef enum R3D_ProfilerPass {
+    R3D_PROFILER_SHADOWS,             ///< Shadow map rendering (only on frames that update a map)
+    R3D_PROFILER_SHADOW_MINMAX,       ///< Directional shadow min/max tile reduction (local patch 3)
+    R3D_PROFILER_PROBES,              ///< Environment probe capture
+    R3D_PROFILER_GEOMETRY,            ///< G-buffer fill (opaque geometry, surface shaders)
+    R3D_PROFILER_DECALS,              ///< Deferred decals
+    R3D_PROFILER_LIGHTS,              ///< Deferred direct lighting (incl. shadow PCF)
+    R3D_PROFILER_PYRAMID,             ///< Depth pyramid + normal/radiance downsamples
+    R3D_PROFILER_SSAO,                ///< SSAO (incl. its blur)
+    R3D_PROFILER_SSIL,                ///< SSIL (incl. its blur/history)
+    R3D_PROFILER_SSGI,                ///< SSGI
+    R3D_PROFILER_SSR,                 ///< SSR
+    R3D_PROFILER_AMBIENT,             ///< Deferred ambient / IBL / indirect
+    R3D_PROFILER_COMPOSE,             ///< Deferred compose into the scene target
+    R3D_PROFILER_BACKGROUND,          ///< Sky / background
+    R3D_PROFILER_FOG,                 ///< Distance fog
+    R3D_PROFILER_VFOG_TRANSMITTANCE,  ///< Volumetric fog: transmittance (full res)
+    R3D_PROFILER_VFOG_RADIANCE,       ///< Volumetric fog: radiance march per light (half res)
+    R3D_PROFILER_VFOG_COMPOSE,        ///< Volumetric fog: bilateral upsample + compose
+    R3D_PROFILER_FORWARD,             ///< Forward (unlit / blended) objects
+    R3D_PROFILER_DOF,                 ///< Depth of field
+    R3D_PROFILER_BLOOM,               ///< Bloom
+    R3D_PROFILER_AUTO_EXPOSURE,       ///< Auto exposure
+    R3D_PROFILER_OUTPUT,              ///< Tonemap / color adjustments (post output)
+    R3D_PROFILER_AA,                  ///< FXAA or SMAA
+    R3D_PROFILER_BLIT,                ///< Final blit / visualisation to the screen or target
+    R3D_PROFILER_PASS_COUNT
+} R3D_ProfilerPass;
+
+/**
+ * @brief GPU timings of one R3D_End() call.
+ *
+ * passMs[i] is 0 for passes that didn't run that frame (ran[i] == false), so averaging
+ * passMs over frames gives the average cost per frame. totalMs is the GPU time between
+ * the start and the end of R3D_End(); totalMs - sum(passMs) is the untimed rest
+ * (G-buffer clear, screen shaders, gaps between passes).
+ */
+typedef struct R3D_ProfilerFrame {
+    uint64_t id;                                ///< Sequence number (counts profiled frames)
+    int tag;                                    ///< Value of R3D_SetProfilerTag() at R3D_End()
+    float totalMs;                              ///< Whole R3D_End() span on the GPU
+    float passMs[R3D_PROFILER_PASS_COUNT];      ///< Per pass
+    bool ran[R3D_PROFILER_PASS_COUNT];          ///< Pass ran this frame
+} R3D_ProfilerFrame;
+
+/** @brief True if R3D was built with R3D_GPU_PROFILER. */
+R3DAPI bool R3D_IsProfilerAvailable(void);
+
+/**
+ * @brief Turns timing on or off (default off). Turning it off deletes the GL queries
+ * and drops unread results; call it with false before R3D_Close() to free them.
+ */
+R3DAPI void R3D_SetProfilerEnabled(bool enabled);
+
+/** @brief True while the profiler records. */
+R3DAPI bool R3D_IsProfilerEnabled(void);
+
+/** @brief Tag stored with the frames recorded from now on (e.g. viewpoint/frame index, -1 to ignore). */
+R3DAPI void R3D_SetProfilerTag(int tag);
+
+/**
+ * @brief Takes the oldest finished frame from the result queue (oldest first).
+ * Results arrive 1-3 frames after the R3D_End() that recorded them.
+ * @return false if no finished frame is waiting.
+ */
+R3DAPI bool R3D_PopProfilerFrame(R3D_ProfilerFrame* frame);
+
+/**
+ * @brief Waits for all recorded frames and queues their results (blocks on the GPU).
+ * Use once at the end of a measurement, not per frame.
+ */
+R3DAPI void R3D_FlushProfiler(void);
+
+/** @brief Number of results dropped because the queue was full (not popped in time). */
+R3DAPI int R3D_GetProfilerDroppedCount(void);
+
+/** @brief Short display name of a pass, e.g. "vfog radiance". */
+R3DAPI const char* R3D_GetProfilerPassName(R3D_ProfilerPass pass);
+
+#ifdef __cplusplus
+} // extern "C"
+#endif
+
+#endif // R3D_PROFILER_H
```

## Patch 6: depth pre-pass for the G-buffer pass (2026-10-10)

**Symptom.** The geometry (G-buffer) pass was the largest single GPU pass in monolith's
profile: ~1.07 ms per frame with the bench camera spinning, ~1.45 ms with it still
(headless, 1920×1006, RTX 4050 Laptop), 25–32% of the GPU frame.

**Cause.** The whole map (279 axis-aligned boxes) is one instanced draw of a unit cube with
the procedural concrete surface shader (fbm, formwork, tie holes, streaks; ~7–12 value
noises per pixel). An instanced draw has no front-to-back order, so the expensive shader
ran for every fragment that passed the depth test *at the time*, not just the visible one.
Measured with `GL_SAMPLES_PASSED` queries (temporary instrumentation, 1600×900 shots):

| View | rasterized | shaded (passed GL_LESS) | visible (GL_EQUAL afterwards) | shaded / visible |
|---|---:|---:|---:|---:|
| 1 Canyon | 3.16 M | 1.79 M | 1.43 M | 1.25 |
| 2 Hypostyle hall | 3.85 M | 1.98 M | 1.43 M | 1.39 |
| 3 Above the roof | 4.44 M | 3.20 M | 1.35 M | 2.36 |
| 4 Stairs | 4.98 M | 1.61 M | 1.33 M | 1.21 |
| 5 Terrace | 3.70 M | 2.16 M | 1.35 M | 1.60 |
| 6 Tower | 2.65 M | 1.84 M | 1.11 M | 1.65 |
| 7 Overview | 2.98 M | 2.53 M | 1.30 M | 1.94 |
| steep view | 2.93 M | 2.54 M | 1.41 M | 1.79 |

Upper bound of the shading share, from a temporary trivial surface shader
(`ALBEDO = const`): geometry pass 1.07 → 0.26 ms spinning, 1.40 → 0.34 ms still. So ~75%
of the pass was concrete shading, of which 20–58% was spent on hidden fragments.
R3D had no pre-pass or early-Z option, and two details kept even the existing order from
culling well: the geometry shader always contains `discard` (the alpha test in
`SceneFragment()`, twice) and the pass writes stencil (the material's `REPLACE`), which
together keep the driver from doing early depth/stencil tests reliably.

**Fix.** An opt-in depth pre-pass, `R3D_SetDepthPrepass(true)`:
1. **Pre-pass:** every eligible opaque draw is rendered with colour writes masked and
   `uDepthOnly = true` (the fragment shader returns at once). Depth writes on, stencil
   writes off.
2. **Shading pass:** the same draws again with `GL_EQUAL`, depth writes off. The surface
   shader now runs about once per visible pixel.
3. **Same program in both passes.** Both use a new geometry-program variant
   (`scene.geometryPrepass`: defines `GEOMETRY_PREPASS` + `R3D_NO_ALPHA_TEST`). Its vertex
   shader is the same source with the same defines, so `gl_Position` and the depth are
   bit-identical between the passes and `GL_EQUAL` never misses. The variant has **no
   `discard`** (`ALPHA_TEST()` expands to nothing), so the driver keeps early depth/stencil
   tests in the shading pass even though it writes stencil. (A first version reused the
   regular program with its `discard`: the pass got only ~0.25 ms cheaper instead of ~0.7.)
4. **Coplanar ties keep their winner.** Coplanar faces of different boxes can produce
   bit-identical depths. Upstream (`GL_LESS`) the first one drawn wins; with `GL_EQUAL` all
   of them would pass and the *last* would win. That changed ~11k pixels in the 26 test
   shots (z-fighting speckles on the tower facade and elsewhere). So in the shading pass the
   first passing fragment sets stencil bit `0x80` (`GL_NOTEQUAL` test on that bit, `REPLACE`)
   and later ones at the same pixel fail. One masked `glClearBufferiv(GL_STENCIL)` clears
   the bit after the pass. Result: same winner as before, 0 pixels differ.
5. **Eligibility** (`geometry_call_prepassable()`): `alphaCutoff <= 0` (the variant ignores
   alpha), depth test `LESS`/`LEQUAL`, stencil test `ALWAYS` with `opZFail = KEEP`,
   `opPass` `KEEP` or `REPLACE` and `ref` without bit `0x80`. Other draws go through the
   regular program as before, after the pre-pass. Limitation: while the pre-pass is on,
   stencil bit `0x80` is reserved during the geometry pass.
6. **Driver fix needed for this:** `r3d_driver_set_stencil_func()` cached its compare mask
   in the same pipeline-cache slot as `glStencilMask`'s write mask (`stencilMask`). After
   `glStencilFunc(..., mask 0x80)` the cache believed the write mask was `0x80`, so a later
   `r3d_driver_set_stencil_mask()` with the same value would be skipped while GL still had
   the old write mask. The compare mask now has its own slot (`stencilFuncMask`). Upstream
   never mixes different values there, so nothing changes for the existing passes.

monolith turns it on in `main()` (`scene.concrete.alphaCutoff = 0` (the concrete's alpha
is always 1, so this changes nothing on screen) + `R3D_SetDepthPrepass(true)`); `--no-prepass`
switches it off for A/B tests.

| File | Change |
|---|---|
| `include/r3d/r3d_core.h`, `src/r3d_core.c`, `src/r3d_core_state.h` | `R3D_SetDepthPrepass()` / `R3D_GetDepthPrepass()`, `R3D.depthPrepass` (default off) |
| `src/r3d_draw.c` | `pass_scene_geometry()`: pre-pass loop, then shading loop (`GL_EQUAL` for eligible draws), clears the tie-break bit; `raster_geometry()` takes a mode and uses the variant's program pointer; `geometry_call_prepassable()` |
| `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c` | `scene.geometryPrepass` variant (module + custom programs, loader table, unload/delete), `uDepthOnly` uniform |
| `shaders/scene/geometry.frag` | `uDepthOnly` early return, only in the `GEOMETRY_PREPASS` variant |
| `shaders/include/user/scene.frag` | `ALPHA_TEST()` is empty when `R3D_NO_ALPHA_TEST` is defined |
| `src/modules/r3d_driver.c` | separate cache slot for the stencil compare mask |

**Verified.**
- Image: `$S/shots.sh` (26 shots: 7 viewpoints, yaw sweeps at eye y 1.6/60/100, the steep
  view) with the pre-pass on and with `--no-prepass`: 0 pixels differ from the reference
  (fog-fix build) in both cases. Without the stencil tie-break: 11,355 pixels differed
  (max 32/255), which is how the coplanar-tie issue was found.
- Cost: interleaved headless runs, full 600 frames, 3 rounds each, A = the merged Phase 3
  base build, B1 = this patch (concrete shader unchanged):

  | | geometry pass | GPU total | frame time |
  |---|---:|---:|---:|
  | spinning, A | 1.065 ms | 3.903 ms | 4.785 ms |
  | spinning, B1 | 0.611 ms (−0.454) | 3.401 ms (−0.502) | 4.277 ms (−0.507) |
  | still, A | 1.452 ms | 4.472 ms | 5.356 ms |
  | still, B1 | 0.722 ms (−0.730) | 3.684 ms (−0.788) | 4.561 ms (−0.795) |

  Per run (frame time, ALL): spinning A 4.760/4.800/4.794, B1 4.236/4.307/4.289; still
  A 5.345/5.375/5.349, B1 4.558/4.559/4.566. With the pre-pass the geometry pass costs
  about the same in every view (0.46–0.70 ms) instead of 0.85–1.90 ms.
  The rest of the pass is now mostly the visible pixels' shading: with a trivial surface
  shader it would be ~0.16–0.19 ms.
- All shaders pass `glslangValidator` (geometry vertex shader, base and pre-pass fragment
  variants with and without the concrete user code, the depth variant with it; includes
  resolved with `scripts/glsl_processor.py`). The pre-pass variant contains no `discard`
  after preprocessing; the base variant still has its 2.
- Builds without warnings on Linux (Release) and MinGW.

**Upstream.** Not upstream. A general version would want a per-material opt-in and a
proper tie-break without reserving a stencil bit (e.g. drawing the shading pass in
reverse order); the driver cache fix (step 6) is a real upstream bug worth reporting.

```diff
--- a/include/r3d/r3d_core.h
+++ b/include/r3d/r3d_core.h
@@ -271,6 +271,25 @@
 R3DAPI void R3D_SetOutputMode(R3D_OutputMode mode);
 
 /**
+ * @brief Returns whether the depth pre-pass of the deferred geometry pass is enabled.
+ */
+R3DAPI bool R3D_GetDepthPrepass(void);
+
+/**
+ * @brief Enables or disables a depth-only pre-pass before the deferred geometry pass.
+ *
+ * When enabled, opaque draws whose material has `alphaCutoff <= 0` and a LESS or
+ * LEQUAL depth test are first rendered depth-only, then shaded with an EQUAL depth
+ * test and depth writes off, so the material/surface shader runs about once per
+ * visible pixel instead of once per rasterized (overdrawn) fragment. Worth it when
+ * the surface shader is expensive and the scene has depth complexity; the output is
+ * unchanged (both passes run the same program, so depths match exactly).
+ * Draws with alpha cutoff > 0 are rendered as before (they may discard).
+ * Disabled by default.
+ */
+R3DAPI void R3D_SetDepthPrepass(bool enabled);
+
+/**
  * @brief Sets the default texture filtering mode.
  * 
  * This function defines the default texture filter that will be applied to all subsequently 
--- a/shaders/include/user/scene.frag
+++ b/shaders/include/user/scene.frag
@@ -111,7 +111,12 @@
     //  -> -1.0 : Inverted test for hybrid blended
     //  ->  0.0 : Disables alpha test
 
-#define ALPHA_TEST(alpha) if (cutoffSign * (alpha - alphaCutoff) < 0.0) discard;
+#if defined(R3D_NO_ALPHA_TEST)
+    // Monolith patch: variants for draws that never alpha test contain no `discard`
+#   define ALPHA_TEST(alpha)
+#else
+#   define ALPHA_TEST(alpha) if (cutoffSign * (alpha - alphaCutoff) < 0.0) discard;
+#endif
 
     /* --- Fill input variables --- */
 
--- a/shaders/scene/geometry.frag
+++ b/shaders/scene/geometry.frag
@@ -54,6 +54,15 @@
 uniform float uMetalness;
 uniform float uSpecular;
 
+#if defined(GEOMETRY_PREPASS)
+// Monolith patch (depth pre-pass): this variant is used both for the depth-only
+// pre-pass (uDepthOnly, colour writes masked) and for the shading pass after it,
+// so gl_Position, and thus the depth tested with GL_EQUAL, comes from the same
+// program. It has no alpha test (R3D_NO_ALPHA_TEST): without any `discard` the
+// driver can keep early depth/stencil tests while the shading pass writes stencil.
+uniform bool uDepthOnly;
+#endif
+
 // ================================
 // User Override
 // ================================
@@ -66,6 +75,10 @@
 
 void main()
 {
+#if defined(GEOMETRY_PREPASS)
+    if (uDepthOnly) return;
+#endif
+
     SceneFragment(vTexCoord, vTBN, uAlphaCutoff, 1.0);
 
     mat3 TBN = mat3(TANGENT, BITANGENT, NORMAL);
--- a/src/modules/r3d_driver.c
+++ b/src/modules/r3d_driver.c
@@ -99,7 +99,8 @@
     pipeline_entry_t depthFactor;
     pipeline_entry_t stencilFunc;
     pipeline_entry_t stencilRef;
-    pipeline_entry_t stencilMask;
+    pipeline_entry_t stencilFuncMask;   //< glStencilFunc's compare mask (monolith patch: was shared with the write mask)
+    pipeline_entry_t stencilMask;       //< glStencilMask's write mask
     pipeline_entry_t stencilOpFail;
     pipeline_entry_t stencilOpZFail;
     pipeline_entry_t stencilOpZPass;
@@ -341,10 +342,10 @@
 
 void r3d_driver_set_stencil_func(GLenum func, uint8_t ref, uint8_t mask)
 {
-    if (CHECK_PIPE(stencilFunc, enum, func) || CHECK_PIPE(stencilRef, byte, ref) || CHECK_PIPE(stencilMask, byte, mask))
+    if (CHECK_PIPE(stencilFunc, enum, func) || CHECK_PIPE(stencilRef, byte, ref) || CHECK_PIPE(stencilFuncMask, byte, mask))
     {
         SET_PIPE(stencilFunc, enum, func);
-        SET_PIPE(stencilMask, byte, mask);
+        SET_PIPE(stencilFuncMask, byte, mask);
         SET_PIPE(stencilRef, byte, ref);
         glStencilFunc(func, ref, mask);
     }
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -839,10 +839,12 @@
     return true;
 }
 
-bool r3d_shader_load_scene_geometry(r3d_shader_custom_t* custom)
+// Monolith patch: `prepass` builds the depth pre-pass variant (see geometry.frag).
+// Its vertex shader is the same source with the same defines as the base variant.
+static bool load_scene_geometry(r3d_shader_custom_t* custom, bool prepass)
 {
     const char* VS_DEFINES[] = {"STAGE_VERT", "GEOMETRY"};
-    const char* FS_DEFINES[] = {"STAGE_FRAG", "GEOMETRY"};
+    const char* FS_DEFINES[] = {"STAGE_FRAG", "GEOMETRY", "GEOMETRY_PREPASS", "R3D_NO_ALPHA_TEST"};
 
     const char* userCode = custom ? custom->program->userCode : NULL;
 
@@ -852,11 +854,13 @@
         .vsDefineCount = R3D_ARRAY_SIZE(VS_DEFINES),
         .fsTemplate    = GEOMETRY_FRAG,
         .fsDefines     = FS_DEFINES,
-        .fsDefineCount = R3D_ARRAY_SIZE(FS_DEFINES),
+        .fsDefineCount = prepass ? R3D_ARRAY_SIZE(FS_DEFINES) : 2,
         .userCode      = userCode,
     };
 
-    DECL_SHADER_SELECT(r3d_shader_scene_geometry_t, scene, geometry, custom);
+    r3d_shader_scene_geometry_t* geometry = (custom == NULL)
+        ? (prepass ? &R3D_MOD_SHADER.scene.geometryPrepass : &R3D_MOD_SHADER.scene.geometry)
+        : (prepass ? &custom->program->scene.geometryPrepass : &custom->program->scene.geometry);
     LOAD_SHADER_EX(geometry, desc);
 
     SET_UNIFORM_BUFFER(geometry, FrameBlock, R3D_SHADER_BLOCK_SLOT_FRAME);
@@ -883,6 +887,7 @@
     GET_LOCATION(geometry, uRoughness);
     GET_LOCATION(geometry, uMetalness);
     GET_LOCATION(geometry, uSpecular);
+    GET_LOCATION(geometry, uDepthOnly);
 
     USE_SHADER(geometry);
 
@@ -900,6 +905,16 @@
     return true;
 }
 
+bool r3d_shader_load_scene_geometry(r3d_shader_custom_t* custom)
+{
+    return load_scene_geometry(custom, false);
+}
+
+bool r3d_shader_load_scene_geometry_prepass(r3d_shader_custom_t* custom)
+{
+    return load_scene_geometry(custom, true);
+}
+
 bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom)
 {
     char defNumIlluminationProbes[32] = {0};
@@ -1890,6 +1905,7 @@
     UNLOAD_SHADER(prepare.cubemapProceduralSky);
 
     UNLOAD_SHADER(scene.geometry);
+    UNLOAD_SHADER(scene.geometryPrepass);
     UNLOAD_SHADER(scene.forward);
     UNLOAD_SHADER(scene.unlit);
     UNLOAD_SHADER(scene.background);
@@ -2028,6 +2044,7 @@
     {
         DELETE_PROGRAM(custom->program->prepare.cubemapCustomSky.id);
         DELETE_PROGRAM(custom->program->scene.geometry.id);
+        DELETE_PROGRAM(custom->program->scene.geometryPrepass.id);
         DELETE_PROGRAM(custom->program->scene.forward.id);
         DELETE_PROGRAM(custom->program->scene.unlit.id);
         DELETE_PROGRAM(custom->program->scene.depth.id);
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -844,6 +844,7 @@
     r3d_shader_uniform_float_t uRoughness;
     r3d_shader_uniform_float_t uMetalness;
     r3d_shader_uniform_float_t uSpecular;
+    r3d_shader_uniform_int_t uDepthOnly;
 } r3d_shader_scene_geometry_t;
 
 typedef struct {
@@ -1191,6 +1192,7 @@
         // Must follow the same naming pattern as `r3d_mod_shader`
         struct {
             r3d_shader_scene_geometry_t geometry;
+            r3d_shader_scene_geometry_t geometryPrepass;
             r3d_shader_scene_forward_t forward;
             r3d_shader_scene_unlit_t unlit;
             r3d_shader_scene_depth_t depth;
@@ -1266,6 +1268,7 @@
     // Scene shaders
     struct {
         r3d_shader_scene_geometry_t geometry;
+        r3d_shader_scene_geometry_t geometryPrepass;
         r3d_shader_scene_forward_t forward;
         r3d_shader_scene_unlit_t unlit;
         r3d_shader_scene_background_t background;
@@ -1350,6 +1353,7 @@
 bool r3d_shader_load_prepare_cubemap_procedural_sky(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_cubemap_custom_sky(r3d_shader_custom_t* custom);
 bool r3d_shader_load_scene_geometry(r3d_shader_custom_t* custom);
+bool r3d_shader_load_scene_geometry_prepass(r3d_shader_custom_t* custom);
 bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom);
 bool r3d_shader_load_scene_unlit(r3d_shader_custom_t* custom);
 bool r3d_shader_load_scene_background(r3d_shader_custom_t* custom);
@@ -1423,6 +1427,7 @@
     // Scene shaders
     struct {
         r3d_shader_loader_func geometry;
+        r3d_shader_loader_func geometryPrepass;
         r3d_shader_loader_func forward;
         r3d_shader_loader_func unlit;
         r3d_shader_loader_func background;
@@ -1506,6 +1511,7 @@
 
     .scene = {
         .geometry = r3d_shader_load_scene_geometry,
+        .geometryPrepass = r3d_shader_load_scene_geometry_prepass,
         .forward = r3d_shader_load_scene_forward,
         .unlit = r3d_shader_load_scene_unlit,
         .background = r3d_shader_load_scene_background,
--- a/src/r3d_core.c
+++ b/src/r3d_core.c
@@ -311,6 +311,16 @@
     R3D.outputMode = mode;
 }
 
+bool R3D_GetDepthPrepass(void)
+{
+    return R3D.depthPrepass;
+}
+
+void R3D_SetDepthPrepass(bool enabled)
+{
+    R3D.depthPrepass = enabled;
+}
+
 void R3D_SetTextureFilter(TextureFilter filter)
 {
     R3D.textureFilter = filter;
--- a/src/r3d_core_state.h
+++ b/src/r3d_core_state.h
@@ -68,6 +68,7 @@
     R3D_UpscaleMode upscaleMode;        //< Upscaling mode used during the final blit
     R3D_DownscaleMode downscaleMode;    //< Downscaling mode used during the final blit
     R3D_OutputMode outputMode;          //< Defines which buffer we should output in R3D_End()
+    bool depthPrepass;                  //< Depth-only pre-pass before the geometry pass (monolith patch)
     TextureFilter textureFilter;        //< Default texture filter for model loading
     TextureWrap textureWrap;            //< Default texture wrap for material map loading
     Matrix matCubeViews[6];             //< Pre-computed view matrices for cubemap faces
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -218,7 +218,15 @@
 static void raster_depth_cube(const r3d_render_call_t* call, const Matrix* viewProj, const r3d_light_shadow_job_t* shadowJob);
 static void raster_probe_forward(const r3d_render_call_t* call, const r3d_env_probe_job_t* job, int face, bool opaque);
 static void raster_probe_unlit(const r3d_render_call_t* call, const r3d_env_probe_job_t* job, int face, bool opaque);
-static void raster_geometry(const r3d_render_call_t* call);
+// How a geometry-pass draw is rasterized (monolith patch: depth pre-pass)
+typedef enum {
+    GEOMETRY_RASTER_FULL,       //< Material depth state, full shading (upstream behaviour)
+    GEOMETRY_RASTER_DEPTH_ONLY, //< Pre-pass: depth only, the fragment shader returns at once
+    GEOMETRY_RASTER_EQUAL,      //< After the pre-pass: shade only the fragment that won the depth test
+} geometry_raster_mode_t;
+
+static bool geometry_call_prepassable(const r3d_render_call_t* call);
+static void raster_geometry(const r3d_render_call_t* call, geometry_raster_mode_t mode);
 static void raster_decal(const r3d_render_call_t* call);
 static void raster_forward(const r3d_render_call_t* call);
 static void raster_unlit(const r3d_render_call_t* call, bool opaque);
@@ -1452,7 +1460,27 @@
     }
 }
 
-void raster_geometry(const r3d_render_call_t* call)
+// Stencil bit that marks "this pixel has been shaded" in the GL_EQUAL pass, cleared after it
+#define GEOMETRY_PREPASS_STENCIL_BIT 0x80
+
+bool geometry_call_prepassable(const r3d_render_call_t* call)
+{
+    // A pre-passed draw must produce exactly the depth the shading pass will produce:
+    // no discard (alpha test off) and an ordinary "nearest wins" depth test. The stencil
+    // state must leave the top bit free for the tie-break (see raster_geometry()) and
+    // must not depend on depth-failing fragments, which the EQUAL pass doesn't replay.
+    const R3D_Material* material = &call->mesh.material;
+    R3D_CompareMode depthMode = material->depth.mode;
+    R3D_StencilState stencil = material->stencil;
+    return material->alphaCutoff <= 0.0f
+        && (depthMode == R3D_COMPARE_LESS || depthMode == R3D_COMPARE_LEQUAL)
+        && stencil.mode == R3D_COMPARE_ALWAYS
+        && stencil.opZFail == R3D_STENCIL_KEEP
+        && (stencil.opPass == R3D_STENCIL_KEEP || stencil.opPass == R3D_STENCIL_REPLACE)
+        && (stencil.ref & GEOMETRY_PREPASS_STENCIL_BIT) == 0;
+}
+
+void raster_geometry(const r3d_render_call_t* call, geometry_raster_mode_t mode)
 {
     R3D_ASSERT(call->type == R3D_RENDER_CALL_MESH); //< Paranoid assert, should be fine
 
@@ -1461,58 +1489,70 @@
 
     /* --- Use shader --- */
 
+    // Pre-passed draws use the pre-pass variant in both passes (same vertex transform,
+    // no alpha test); everything else uses the regular geometry program.
     R3D_SurfaceShader* shader = call->mesh.material.shader;
-    R3D_SHADER_USE_SELECT(scene.geometry, shader);
+    r3d_shader_scene_geometry_t* program = NULL;
+    if (mode == GEOMETRY_RASTER_FULL)
+    {
+        R3D_SHADER_USE_SELECT(scene.geometry, shader);
+        program = R3D_SHADER_SELECT(scene.geometry, shader);
+    }
+    else
+    {
+        R3D_SHADER_USE_SELECT(scene.geometryPrepass, shader);
+        program = R3D_SHADER_SELECT(scene.geometryPrepass, shader);
+    }
 
     /* --- Send matrices --- */
 
     Matrix matNormal = r3d_matrix_normal(&group->transform);
 
-    R3D_SHADER_SET_MAT4_SELECT(scene.geometry, shader, uMatModel, group->transform);
-    R3D_SHADER_SET_MAT4_SELECT(scene.geometry, shader, uMatNormal, matNormal);
+    R3D_SHADER__SET_MAT4_IMPL(program, uMatModel, group->transform);
+    R3D_SHADER__SET_MAT4_IMPL(program, uMatNormal, matNormal);
 
     /* --- Send skinning related data --- */
 
     if (group->skinTexture > 0)
     {
-        R3D_SHADER_BIND_SAMPLER_SELECT(scene.geometry, shader, uBoneMatricesTex, group->skinTexture);
-        R3D_SHADER_SET_INT_SELECT(scene.geometry, shader, uSkinning, true);
+        R3D_SHADER__BIND_SAMPLER_IMPL(program, uBoneMatricesTex, group->skinTexture);
+        R3D_SHADER__SET_INT_IMPL(program, uSkinning, true);
     }
     else
     {
-        R3D_SHADER_SET_INT_SELECT(scene.geometry, shader, uSkinning, false);
+        R3D_SHADER__SET_INT_IMPL(program, uSkinning, false);
     }
 
     /* --- Send billboard related data --- */
 
-    R3D_SHADER_SET_INT_SELECT(scene.geometry, shader, uBillboard, material->billboardMode);
+    R3D_SHADER__SET_INT_IMPL(program, uBillboard, material->billboardMode);
 
     /* --- Set factor material maps --- */
 
-    R3D_SHADER_SET_FLOAT_SELECT(scene.geometry, shader, uEmissionEnergy, material->emission.energy);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.geometry, shader, uAlphaCutoff, material->alphaCutoff);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.geometry, shader, uNormalScale, material->normal.scale);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.geometry, shader, uOcclusion, Clamp(material->orm.occlusion, 0.0f, 1.0f));
-    R3D_SHADER_SET_FLOAT_SELECT(scene.geometry, shader, uRoughness, Clamp(material->orm.roughness, 0.0f, 1.0f));
-    R3D_SHADER_SET_FLOAT_SELECT(scene.geometry, shader, uMetalness, Clamp(material->orm.metalness, 0.0f, 1.0f));
-    R3D_SHADER_SET_FLOAT_SELECT(scene.geometry, shader, uSpecular, Clamp(material->orm.specular, 0.0f, 1.0f));
+    R3D_SHADER__SET_FLOAT_IMPL(program, uEmissionEnergy, material->emission.energy);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uAlphaCutoff, material->alphaCutoff);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uNormalScale, material->normal.scale);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uOcclusion, Clamp(material->orm.occlusion, 0.0f, 1.0f));
+    R3D_SHADER__SET_FLOAT_IMPL(program, uRoughness, Clamp(material->orm.roughness, 0.0f, 1.0f));
+    R3D_SHADER__SET_FLOAT_IMPL(program, uMetalness, Clamp(material->orm.metalness, 0.0f, 1.0f));
+    R3D_SHADER__SET_FLOAT_IMPL(program, uSpecular, Clamp(material->orm.specular, 0.0f, 1.0f));
 
     /* --- Set texcoord offset/scale --- */
 
-    R3D_SHADER_SET_VEC2_SELECT(scene.geometry, shader, uTexCoordOffset, material->uvOffset);
-    R3D_SHADER_SET_VEC2_SELECT(scene.geometry, shader, uTexCoordScale, material->uvScale);
+    R3D_SHADER__SET_VEC2_IMPL(program, uTexCoordOffset, material->uvOffset);
+    R3D_SHADER__SET_VEC2_IMPL(program, uTexCoordScale, material->uvScale);
 
     /* --- Set color material maps --- */
 
-    R3D_SHADER_SET_COL4_SELECT(scene.geometry, shader, uAlbedoColor, material->albedo.color);
-    R3D_SHADER_SET_COL3_SELECT(scene.geometry, shader, uEmissionColor, material->emission.color);
+    R3D_SHADER__SET_COL4_IMPL(program, uAlbedoColor, material->albedo.color);
+    R3D_SHADER__SET_COL3_IMPL(program, uEmissionColor, material->emission.color);
 
     /* --- Bind active texture maps --- */
 
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.geometry, shader, uAlbedoMap, R3D_TEXTURE_SELECT(material->albedo.texture.id, WHITE));
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.geometry, shader, uNormalMap, R3D_TEXTURE_SELECT(material->normal.texture.id, NORMAL));
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.geometry, shader, uEmissionMap, R3D_TEXTURE_SELECT(material->emission.texture.id, WHITE));
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.geometry, shader, uOrmMap, R3D_TEXTURE_SELECT(material->orm.texture.id, WHITE));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uAlbedoMap, R3D_TEXTURE_SELECT(material->albedo.texture.id, WHITE));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uNormalMap, R3D_TEXTURE_SELECT(material->normal.texture.id, NORMAL));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uEmissionMap, R3D_TEXTURE_SELECT(material->emission.texture.id, WHITE));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uOrmMap, R3D_TEXTURE_SELECT(material->orm.texture.id, WHITE));
 
     /* --- Applying material parameters that are independent of shaders --- */
 
@@ -1520,16 +1560,49 @@
     r3d_driver_set_depth_state(material->depth);
     r3d_driver_set_stencil_state(material->stencil);
 
+    /* --- Depth pre-pass handling (monolith patch) --- */
+
+    if (mode != GEOMETRY_RASTER_FULL)
+    {
+        R3D_SHADER__SET_INT_IMPL(program, uDepthOnly, mode == GEOMETRY_RASTER_DEPTH_ONLY);
+    }
+
+    if (mode == GEOMETRY_RASTER_DEPTH_ONLY)
+    {
+        // Stencil is written by the shading pass, where only the visible fragment passes
+        r3d_driver_set_stencil_mask(0x00);
+        r3d_driver_set_depth_mask(GL_TRUE);
+    }
+    else if (mode == GEOMETRY_RASTER_EQUAL)
+    {
+        // Coplanar faces can produce bit-identical depths. Without the pre-pass the
+        // first one drawn wins (GL_LESS); with GL_EQUAL all of them would pass and the
+        // last one would win. So the first fragment that passes sets the top stencil bit
+        // and later ones at the same pixel fail the stencil test: same winner as before.
+        uint8_t ref = material->stencil.ref | GEOMETRY_PREPASS_STENCIL_BIT;
+        bool replace = (material->stencil.opPass == R3D_STENCIL_REPLACE);
+        r3d_driver_set_stencil_func(GL_NOTEQUAL, ref, GEOMETRY_PREPASS_STENCIL_BIT);
+        r3d_driver_set_stencil_op(GL_KEEP, GL_KEEP, GL_REPLACE);
+        r3d_driver_set_stencil_mask(replace ? 0xFF : GEOMETRY_PREPASS_STENCIL_BIT);
+        r3d_driver_set_depth_func(GL_EQUAL);
+        r3d_driver_set_depth_mask(GL_FALSE);
+    }
+    else
+    {
+        r3d_driver_set_stencil_mask(0xFF);
+        r3d_driver_set_depth_mask(GL_TRUE);
+    }
+
     /* --- Rendering the object corresponding to the draw call --- */
 
     if (r3d_render_has_instances(group))
     {
-        R3D_SHADER_SET_INT_SELECT(scene.geometry, shader, uInstancing, true);
+        R3D_SHADER__SET_INT_IMPL(program, uInstancing, true);
         r3d_render_draw_instanced(call);
     }
     else
     {
-        R3D_SHADER_SET_INT_SELECT(scene.geometry, shader, uInstancing, false);
+        R3D_SHADER__SET_INT_IMPL(program, uInstancing, false);
         r3d_render_draw(call);
     }
 }
@@ -1999,12 +2072,40 @@
     R3D_TARGET_BIND_LOAD(0, true, R3D_TARGET_GBUFFER);
 
     #define COND (IS_MESH_VISIBLE_CAMERA(call->mesh.instance) && (!call->mesh.material.unlit))
+
+    if (R3D.depthPrepass)
+    {
+        // Monolith patch: depth pre-pass. With one big instanced draw there is no
+        // front-to-back order, so the (expensive) surface shader would otherwise run
+        // for every overdrawn fragment. Lay down the depth first, then shade with
+        // GL_EQUAL so only the visible fragment of each pixel runs the shader.
+        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
+        R3D_RENDER_FOR_EACH(call, COND && geometry_call_prepassable(call), &R3D.viewState.frustum, R3D_RENDER_LIST_OPAQUE_INST, R3D_RENDER_LIST_OPAQUE)
+        {
+            raster_geometry(call, GEOMETRY_RASTER_DEPTH_ONLY);
+        }
+        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
+    }
+
+    bool anyPrepassed = false;
     R3D_RENDER_FOR_EACH(call, COND, &R3D.viewState.frustum, R3D_RENDER_LIST_OPAQUE_INST, R3D_RENDER_LIST_OPAQUE)
     {
-        raster_geometry(call);
+        bool prepassed = R3D.depthPrepass && geometry_call_prepassable(call);
+        raster_geometry(call, prepassed ? GEOMETRY_RASTER_EQUAL : GEOMETRY_RASTER_FULL);
+        anyPrepassed |= prepassed;
     }
     #undef COND
 
+    if (anyPrepassed)
+    {
+        // Clear the tie-break bit again (the clear only touches the bits in the write mask)
+        const GLint zero = 0;
+        r3d_driver_set_stencil_mask(GEOMETRY_PREPASS_STENCIL_BIT);
+        glClearBufferiv(GL_STENCIL, 0, &zero);
+    }
+
+    r3d_driver_set_depth_mask(GL_TRUE);
+    r3d_driver_set_stencil_mask(0xFF);
     r3d_driver_set_depth_offset(0.0f, 0.0f);
     r3d_driver_set_depth_range(0.0f, 1.0f);
 }
```

## Patch 7: caller-fitted (static) directional shadow maps (2026-10-10)

> Patches 7–9 were developed in parallel with patch 6 (depth pre-pass) on a tree with patches 1–5, where they were numbered 6–8; "patch 1–5 build" below means that tree. After merging, the full build's 26 shots equal that tree's exactly (0 pixels differ), so patch 6 doesn't interact with them.

**Goal / symptom.** Sun and geometry are static, so the sun's shadow depth is a pure
function of the map, yet R3D only offers a directional shadow map fitted to the camera
frustum (`light_dir_view_proj`: a sphere 0.5 · `range` ahead of the camera). Its coverage
moves with every step and every turn, so the app had to re-render it (8192²: ~1.2 ms +
0.37 ms min/max per re-render) whenever its cached copy stopped covering the view, and
check that on the CPU every frame (`SunShadowNeedsUpdate()`: ~0.4 ms CPU per frame,
measured below; §7.3 had estimated 0.1 ms).

**Cause.** No way to hand R3D a light-space matrix: the fit is hard-wired in `light_dir_push()`.

**Change.**
- `R3D_PushLightFixedShadow(light, map, lightViewProj, updateShadow)` (public, `r3d_draw.h`):
  like `R3D_PushLightEx()`, but when the map is (re)rendered it uses `lightViewProj`
  instead of the camera fit. Internally `r3d_light_push()` gets an optional
  `const Matrix* fixedViewProj` (NULL = upstream behaviour). The cached matrix is still the
  one the layer was rendered with, so a reused map is always sampled consistently.
- Directional edge fade band 0.05 → 0.01 (`SHADOW_DIR_EDGE_FADE` in `wrap/light.glsl`, also
  used by `VFog_SampleShadowDir`). A world-fixed map loses less of its area to the fade.
  Wherever shadows are weighted (within `range` of the eye) both the camera-fitted map and
  monolith's tiles keep every point far inside the map (patch 4's analysis: ≥ 0.12 of the
  map from every border for the fitted map), so the fade is exactly 1 there and the image
  doesn't change: `--shadow-camera` shots (the old path with this patch) are bit-identical
  to the pre-patch reference (0 pixels differ in all 26 shots).

App side (`src/shadow.c`, `SunShadowTileSelect()`): world-fixed tiles on a light-space grid,
each with exactly the radius, depth window (2·R + 100 m) and texel lattice of R3D's fit for a
70°, 16:9 view (8192 px / 100 m: 3.69 cm texels), chosen by **eye position only**. A tile is
used while everything within `range` of the eye stays inside its fade-free area, so the
shadow equals the camera-fitted one (minus 16-bit depth rounding). Two tiles are cached in
R3D's two directional layers (already allocated, no extra VRAM); the default map's play area
(all 7 viewpoints and verification shots) falls into two cells, so there each tile is drawn
once per map load and never again. Elsewhere a tile is drawn when the eye enters a new cell
(cells ~90 m across the sun direction, ~190 m along it). Tiles key on `world.version`.
**If R3D's fit or fades change, update `FitRadius()` / `TileReach()` / `SHADOW_EDGE_FADE`
in `src/shadow.c`** (and `SunShadowNeedsUpdate()` for `--shadow-camera`).

| File | Change |
|---|---|
| `include/r3d/r3d_draw.h` | `R3D_PushLightFixedShadow()` |
| `src/r3d_draw.c` | its implementation; `r3d_light_push(..., NULL)` in the two existing push functions |
| `src/modules/r3d_light.h/.c` | `fixedViewProj` parameter through `r3d_light_push()` → `light_dir_push()` |
| `shaders/include/wrap/light.glsl` | `SHADOW_DIR_EDGE_FADE` (0.01) in `L_SampleShadowDir` |
| `shaders/deferred/vfog_radiance.frag` | `SHADOW_DIR_EDGE_FADE` in `VFog_SampleShadowDir`, comment |

**Verified.**
- `glslangValidator`: `lighting.frag`, `vfog_radiance.frag` pass (includes resolved with
  `scripts/glsl_processor.py`; `scene/forward.frag` needs R3D's runtime-injected defines and
  surface code, so it can't be checked standalone). `./build.sh`, `./build.sh --win`: no new
  warnings (only the pre-existing raylib/assimp ones in `external/`); wine shot = Linux shot.
- Image vs the patch 1–5 reference (26 shots, 1600×900): 326 pixels differ by > 2/255 in
  total (max 15, mean |Δ| 0.001), 19 285 by ≥ 1: 16-bit depth rounding at shadow edges (the
  depth window starts elsewhere). Crops: no visible change. 8 shots far outside the play
  area (other tiles: near megastructures, on the bridge, 180 m up): ≤ 1 pixel > 2/255 each
  vs `--shadow-camera`. At 1920×1006 the camera-fitted map had 3.88 cm texels (its radius
  grows with the aspect), the tiles 3.69 cm: slightly sharper (Hall 8 710 px > 2/255, max 31,
  in dithered fog/penumbra noise).
- Hot reload (`--reload-test`, a map edited with a high slab over the hall and a canyon
  slit closed): the shot after the reload equals a fresh `--map` shot of the edited map
  bit for bit (0 pixels differ, views 1/2 and an upward view, also with `--shadow-always`).
- Bench (headless 1920×1006, interleaved, 3 pairs of full runs each), vs patch 1–5 build:
  spinning 4.806 → 4.477 ms (−0.33), still 5.164 → 4.992 ms (−0.17); 0 shadow re-renders in
  timed frames. The gain is CPU: "CPU until finish" 0.86 → 0.39 ms (no per-frame coverage
  check); GPU passes read +3–6% across the board (also geometry, which shadows don't
  touch; the same binary with `--shadow-camera` shows it too), most likely the laptop GPU
  clocking lower when it idles less between frames. Note: the patch 1–5 build already
  re-rendered almost never while the bench spins (1 / 4200 frames; patch 4 made the reuse
  check lenient), so the spinning bench no longer shows re-render spikes either way; what
  the tiles remove are the re-renders while *moving* (§7.3: one per 2.5–4.5 m sideways
  and per ~65 m forward, 1.6 ms each) and the per-frame CPU check.

**Upstream.** Not upstream. A general "caller-provided light matrix" hook would be useful
upstream; cascaded shadow maps remain the real long-term feature.

The `r3d_draw.h` declaration and `r3d_draw.c` implementation of `R3D_PushLightFixedShadow()` sit in the same hunks as patch 8's API and are shown in its diff.

```diff
diff --git a/shaders/deferred/vfog_radiance.frag b/shaders/deferred/vfog_radiance.frag
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -73,7 +81,8 @@ float PhaseFunction_Schlick(vec3 w0, vec3 w1)
 // fadeDist replaces L_SampleShadowDir's view depth (local patch 4): the distance from
 // the eye to the surface behind the march, so the fade doesn't change when the camera
 // only turns. Within that distance (< range) every step on screen lies well inside the
-// camera-fitted map, so edgeFade is 1 there and doesn't depend on the camera either.
+// camera-fitted map, and inside monolith's static tiles (patch 7) as well, so edgeFade
+// is 1 there and doesn't depend on the camera either.
 float VFog_SampleShadowDir(vec3 Pws, float fadeDist, mat2 diskRot)
 {
     vec4 Pls = uLight.viewProj * vec4(Pws, 1.0);
diff --git a/shaders/include/wrap/light.glsl b/shaders/include/wrap/light.glsl
--- a/shaders/include/wrap/light.glsl
+++ b/shaders/include/wrap/light.glsl
@@ -32,6 +32,13 @@ vec3 L_Specular(vec3 F0, float roughness, float NoV, float NoL, float NoH, float
 
 #define SHADOW_SAMPLES 8
 
+// Directional shadows fade out over this outer fraction of the map (x, y and depth).
+// Upstream: 0.05. Local patch (see patches.md): 0.01, so a world-fixed map (monolith's
+// static sun tiles) loses less of its area to the fade. Wherever shadows are weighted,
+// both the camera-fitted and the tiled maps keep every point far inside the map, so
+// the fade is exactly 1 there either way and the image doesn't change.
+#define SHADOW_DIR_EDGE_FADE 0.01
+
 const vec2 VOGEL_DISK[8] = vec2[8](
     vec2(0.250000, 0.000000),
     vec2(-0.319290, 0.292496),
@@ -66,7 +73,7 @@ float L_SampleShadowDir(Light light, vec3 Pws, float Zvs, float NoL, mat2 diskRo
     shadow /= float(SHADOW_SAMPLES);
 
     vec3 distToBorder = min(projCoords, 1.0 - projCoords);
-    float edgeFade = smoothstep(0.0, 0.05, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
+    float edgeFade = smoothstep(0.0, SHADOW_DIR_EDGE_FADE, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
     float distFade = smoothstep(light.range, light.range * 0.75, Zvs);
 
     return mix(1.0, shadow, edgeFade * distFade * light.shadowOpacity);
diff --git a/src/modules/r3d_light.c b/src/modules/r3d_light.c
--- a/src/modules/r3d_light.c
+++ b/src/modules/r3d_light.c
@@ -391,7 +392,8 @@ static bool light_volume_screen_ndc(const r3d_light_volume_t* volume, Vector2* m
     return true;
 }
 
-static void light_dir_push(const R3D_Light* light, const R3D_ShadowMap* map, R3D_Camera camera, double aspect, bool updateShadow)
+static void light_dir_push(const R3D_Light* light, const R3D_ShadowMap* map, R3D_Camera camera, double aspect, bool updateShadow,
+                           const Matrix* fixedViewProj)
 {
     r3d_light_data_t data = {
         .volume      = {.center = {0}, .radius = FLT_MAX},
@@ -414,7 +416,8 @@ static void light_dir_push(const R3D_Light* light, const R3D_ShadowMap* map, R3D
 
         if (!cache->rendered || updateShadow)
         {
-            cache->viewProj = light_dir_view_proj(data.direction, data.range, camera, aspect);
+            // Caller-fitted map (local patch, see patches.md): render with the given matrix
+            cache->viewProj = fixedViewProj ? *fixedViewProj : light_dir_view_proj(data.direction, data.range, camera, aspect);
             cache->rendered = true; // Assume it will be rendered in advance
 
             r3d_light_shadow_job_t job = {
@@ -670,7 +677,7 @@ void r3d_light_push(const R3D_Light* light, const R3D_ShadowMap* map, bool updat
     switch (light->type)
     {
     case R3D_LIGHT_DIR:
-        light_dir_push(light, map, R3D.viewState.camera, R3D.viewState.aspect, updateShadow);
+        light_dir_push(light, map, R3D.viewState.camera, R3D.viewState.aspect, updateShadow, fixedViewProj);
         break;
 
     case R3D_LIGHT_SPOT:
diff --git a/src/modules/r3d_light.h b/src/modules/r3d_light.h
--- a/src/modules/r3d_light.h
+++ b/src/modules/r3d_light.h
@@ -117,8 +140,9 @@ bool r3d_light_init(void);
 /* Deinitialize module (called once during R3D_Close) */
 void r3d_light_quit(void);
 
-/**/
-void r3d_light_push(const R3D_Light* light, const R3D_ShadowMap* map, bool updateShadow);
+/* fixedViewProj: directional lights only, caller-fitted shadow matrix (local patch, see
+ * patches.md), NULL = R3D's camera-fitted map */
+void r3d_light_push(const R3D_Light* light, const R3D_ShadowMap* map, bool updateShadow, const Matrix* fixedViewProj);
 
 /**/
 r3d_light_data_t* r3d_light_get(int lightIndex);
```

## Patch 8: baked sun visibility for the volumetric fog (2026-10-10)

**Goal.** With a static sun and static geometry, the shadow visibility the fog march
samples (patches 2–4: up to 120 steps per half-res pixel, each a min/max tile test and, near
edges, 8 PCF taps) is a fixed function of the world position. Bake it once per map load.

**Change.**
- `R3D_BakeFogSunVisibility(map, lightViewProj, region, voxelSize, subsamples)`, called
  between `R3D_Begin()` and `R3D_End()` after the frame's draws: queues a shadow job that
  renders `map`'s layer with `lightViewProj` (must cover `region` in light space; the
  layer keeps that matrix), and after the shadow / min/max passes `pass_scene_fog_sunvol()`
  fills a `GL_R8` 3D texture over `region` (one draw per z slice, `prepare/fog_sunvol.frag`):
  each voxel = mean of `subsamples³` hardware-PCF taps spread evenly through the voxel (a
  box prefilter: slits thinner than a voxel get dimmer instead of aliasing). The bake is
  timed with `glFinish` and logged; `R3D_GetFogSunVisibilityBakeTime()`,
  `R3D_ClearFogSunVisibility()`.
- `vfog_radiance.frag`: `VFog_SunVisibility()` takes one trilinear fetch inside the volume
  (inset by half a voxel) and applies the same `distFade` (by `fragDist`) and opacity; outside
  it falls back to `VFog_SampleShadowDir()` (PCF + patch 3). Applies to directional lights.
- New sampler slot `R3D_SHADER_SAMPLER_FOG_SUNVOL` (18, a free unit).

App side (`src/main.c`, **off by default: `--fog-cache <voxel> <sub>`**, it changes the
image slightly): bakes once per `world.version` into the shadow layer that frame doesn't
sample (that tile slot is then forgotten and redrawn when needed), region
`FOG_CACHE_REGION` = x −70..75, y −1..100, z −150..105 (the default map's play area),
light matrix from `SunShadowBoxMatrix()`.

| File | Change |
|---|---|
| `include/r3d/r3d_draw.h` | `R3D_BakeFogSunVisibility`, `R3D_ClearFogSunVisibility`, `R3D_GetFogSunVisibilityBakeTime` |
| `src/r3d_draw.c` | API, `pass_scene_fog_sunvol()` after the min/max pass, volume uniforms for the fog pass |
| `src/modules/r3d_light.h/.c` | volume state, request (queues the shadow job), texture/FBO allocation, slice binding, freed on quit |
| `src/modules/r3d_shader.h/.c` | `prepare.fogSunVol` program, sampler slot 18, `vfogRadiance` volume uniforms |
| `shaders/prepare/fog_sunvol.frag` | new: bake one slice |
| `shaders/deferred/vfog_radiance.frag` | `VFog_SunVisibility()` and its uniforms |
| `CMakeLists.txt` | embed `fog_sunvol.frag` |

**Verified.** `glslangValidator`: `fog_sunvol.frag`, `vfog_radiance.frag` pass. Linux and
MinGW builds without new warnings; wine shot = Linux shot (0 px differ).

| Voxel / sub | VRAM | Bake (RTX 4050) | 26 shots vs reference: px > 2 / > 8 / max | `vfog radiance` (spin, A → B, on top of patch 9) |
|---|---:|---:|---|---|
| 0.5 m / 2³ | 28.5 MB (290×202×510) | 17–34 ms (+ one shadow render) | 194 398 / 6 254 / 20 | 0.437 → 0.229 ms |
| 0.5 m / 4³ | 28.5 MB | — | 203 095 / 6 459 / 21 | — |
| 0.25 m / 2³ | 228 MB (580×404×1020) | 61 ms | 29 087 / 245 / 16 | (before patch 9: 0.823 → 0.644, vs 0.813 → 0.618 at 0.5 m) |

Differences sit at the edges of the hall's shafts (softer by ~0.5 m) and in the fog's
dither pattern; canyon slit close-ups ≤ 9/255. Crops in the G3 report. Hot reload with
`--fog-cache 0.5 2`: after `--reload-test` the image equals a fresh `--map` shot of the
edited map bit for bit (volume rebaked: 17 ms).

**Upstream.** Not upstream (static-scene specific). A natural extension: cache the integrated
in-scatter too, or bake in light space (2D) per cascade.

```diff
diff --git a/CMakeLists.txt b/CMakeLists.txt
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -320,6 +320,7 @@ embed_shaders(${PROJECT_NAME}
     "${R3D_ROOT_PATH}/shaders/prepare/exposure_adapt.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/pyramid.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/shadow_minmax.frag"
+    "${R3D_ROOT_PATH}/shaders/prepare/fog_sunvol.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssao.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssil.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssgi.frag"
diff --git a/include/r3d/r3d_draw.h b/include/r3d/r3d_draw.h
--- a/include/r3d/r3d_draw.h
+++ b/include/r3d/r3d_draw.h
@@ -154,6 +154,48 @@ R3DAPI void R3D_PushLight(R3D_Light light);
  */
 R3DAPI void R3D_PushLightEx(R3D_Light light, R3D_ShadowMap map, bool updateShadow);
 
+/**
+ * @brief Like R3D_PushLightEx() for a directional light, but the caller fits the shadow map.
+ *
+ * Local monolith patch (see patches.md). R3D normally fits a directional shadow map to
+ * the camera frustum, so its coverage moves whenever the camera moves or turns. Here
+ * the map is rendered with lightViewProj instead (an orthographic light-space matrix,
+ * e.g. a world-fixed tile), and sampled with the matrix it was last rendered with, so
+ * a static scene can render it once and only sample it afterwards.
+ *
+ * The map is rendered when updateShadow is true or when it has never been rendered;
+ * otherwise lightViewProj is ignored. Shadows fade by distance from the eye over
+ * 75..100% of light.range, as usual, and over the outer 1% of the map.
+ * For other light types this is R3D_PushLightEx() (lightViewProj ignored).
+ */
+R3DAPI void R3D_PushLightFixedShadow(R3D_Light light, R3D_ShadowMap map, Matrix lightViewProj, bool updateShadow);
+
+/**
+ * @brief Bakes the sun visibility the volumetric fog samples into a 3D texture.
+ *
+ * Local monolith patch (see patches.md). For a static directional light over static
+ * geometry, the fog march's shadow lookups are a fixed function of the world position.
+ * Call this between R3D_Begin() and R3D_End(), after the frame's draws (they are the
+ * shadow casters): during R3D_End() 'map' is rendered with lightViewProj (which must
+ * cover 'region' in light space), then every voxel of 'region' stores the mean shadow
+ * visibility over subsamples^3 points inside it (GL_R8, trilinear). From then on the
+ * fog's march takes one fetch per step for directional lights inside the region and
+ * falls back to the shadow map outside it. Bias and softness: the map's depthBias;
+ * the PCF softness is replaced by the voxel box filter.
+ *
+ * The baked layer keeps lightViewProj as its matrix (re-render it before using it as a
+ * normal shadow map again). The volume stays until the next bake or
+ * R3D_ClearFogSunVisibility(); re-bake whenever the geometry or the light changes.
+ * VRAM: one byte per voxel.
+ */
+R3DAPI void R3D_BakeFogSunVisibility(R3D_ShadowMap map, Matrix lightViewProj, BoundingBox region, float voxelSize, int subsamples);
+
+/** @brief Drops the baked fog sun visibility: the fog samples the shadow map again everywhere. */
+R3DAPI void R3D_ClearFogSunVisibility(void);
+
+/** @brief GPU time of the last fog sun-visibility bake in ms (0 = none yet), measured with glFinish. */
+R3DAPI float R3D_GetFogSunVisibilityBakeTime(void);
+
 /**
  * @brief Queues a probe to be rendered for the current frame.
  *
diff --git a/shaders/deferred/vfog_radiance.frag b/shaders/deferred/vfog_radiance.frag
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -46,6 +46,14 @@ uniform samplerCubeArrayShadow uShadowOmniTex;
 
 uniform sampler2DArray uShadowDirMinMaxTex;     // RG = min/max depth per 16x16 texels (local patch)
 
+// Baked sun visibility of directional lights (local patch, see patches.md): R = mean
+// shadow visibility per voxel over the box [uFogSunVolMin, uFogSunVolMin + extent]
+uniform sampler3D uFogSunVolTex;
+uniform bool uFogSunVolEnabled;
+uniform vec3 uFogSunVolMin;
+uniform vec3 uFogSunVolInvExtent;   // 1 / extent
+uniform vec3 uFogSunVolHalfTexel;   // half a voxel in texture coordinates
+
 // ================================
 // Helper Includes
 // ================================
@@ -121,12 +130,27 @@ float VFog_SampleShadowDir(vec3 Pws, float fadeDist, mat2 diskRot)
     }
 
     vec3 distToBorder = min(projCoords, 1.0 - projCoords);
-    float edgeFade = smoothstep(0.0, 0.05, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
+    float edgeFade = smoothstep(0.0, SHADOW_DIR_EDGE_FADE, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
     float distFade = smoothstep(uLight.range, uLight.range * 0.75, fadeDist);
 
     return mix(1.0, shadow, edgeFade * distFade * uLight.shadowOpacity);
 }
 
+// Directional shadow visibility at Pws: one trilinear fetch of the baked volume inside
+// it (local patch, see patches.md), else VFog_SampleShadowDir. Same fades as there:
+// distFade by fadeDist; edgeFade is 1 wherever the shadow is weighted (see above).
+float VFog_SunVisibility(vec3 Pws, float fadeDist, mat2 diskRot)
+{
+    vec3 uvw = (Pws - uFogSunVolMin) * uFogSunVolInvExtent;
+    if (uFogSunVolEnabled && all(greaterThanEqual(uvw, uFogSunVolHalfTexel)) && all(lessThanEqual(uvw, 1.0 - uFogSunVolHalfTexel)))
+    {
+        float shadow = texture(uFogSunVolTex, uvw).r;
+        float distFade = smoothstep(uLight.range, uLight.range * 0.75, fadeDist);
+        return mix(1.0, shadow, distFade * uLight.shadowOpacity);
+    }
+    return VFog_SampleShadowDir(Pws, fadeDist, diskRot);
+}
+
 // Computes the march range [tEnter, tExit] along rayDir (from rayOrigin),
 // clamped to uVFog.maxDistance and to the light's range sphere when applicable.
 // tEnter/tExit are both 0.0 when the ray never enters the light's range
@@ -229,7 +288,7 @@ void main()
         {
             switch (uLight.type)
             {
-            case LIGHT_DIR:  visibility *= VFog_SampleShadowDir(marchPos, fragDist, diskRot); break;
+            case LIGHT_DIR:  visibility *= VFog_SunVisibility(marchPos, fragDist, diskRot); break;
             case LIGHT_SPOT: visibility *= L_SampleShadowSpot(uLight, marchPos, 1.0, diskRot); break;
             case LIGHT_OMNI: visibility *= L_SampleShadowOmni(uLight, marchPos, 1.0, diskRot); break;
             }
diff --git a/shaders/prepare/fog_sunvol.frag b/shaders/prepare/fog_sunvol.frag
new file mode 100644
--- /dev/null
+++ b/shaders/prepare/fog_sunvol.frag
@@ -0,0 +1,42 @@
+/* fog_sunvol.frag -- Bakes one slice of the volumetric fog's sun-visibility volume
+ *
+ * Local monolith patch (see patches.md). For a static directional light and static
+ * geometry the shadow visibility the fog march samples is a fixed function of the world
+ * position, so it is baked once into a 3D texture (one voxel per fragment, one draw per
+ * z slice) and vfog_radiance.frag takes one trilinear fetch per step instead of the
+ * shadow-map PCF. Each voxel stores the mean visibility over uSub^3 points spread
+ * evenly through the voxel (a box prefilter, so slits thinner than a voxel come out
+ * dimmer instead of aliasing), each a hardware 2x2 PCF tap of the shadow map.
+ */
+
+#version 330 core
+
+uniform sampler2DArrayShadow uShadowTex;
+uniform mat4 uLightViewProj;    // the matrix the shadow layer was rendered with
+uniform int uLayer;
+uniform vec3 uVolMin;           // world position of the volume's minimum corner
+uniform vec3 uVoxel;            // voxel size per axis (m)
+uniform int uSlice;             // z index of the slice being written
+uniform int uSub;               // subsamples per axis
+uniform float uBias;            // shadow depth bias (as the fog's lookups use it)
+
+out float FragVis;
+
+void main()
+{
+    vec3 corner = uVolMin + vec3(floor(gl_FragCoord.xy), float(uSlice)) * uVoxel;
+    float invSub = 1.0 / float(uSub);
+    float sum = 0.0;
+
+    for (int z = 0; z < uSub; z++)
+    for (int y = 0; y < uSub; y++)
+    for (int x = 0; x < uSub; x++)
+    {
+        vec3 P = corner + (vec3(x, y, z) + 0.5) * invSub * uVoxel;
+        vec4 Pls = uLightViewProj * vec4(P, 1.0);
+        vec3 proj = Pls.xyz / Pls.w * 0.5 + 0.5;
+        sum += texture(uShadowTex, vec4(proj.xy, float(uLayer), proj.z - uBias));
+    }
+
+    FragVis = sum * invSub * invSub * invSub;
+}
diff --git a/src/modules/r3d_light.c b/src/modules/r3d_light.c
--- a/src/modules/r3d_light.c
+++ b/src/modules/r3d_light.c
@@ -16,6 +16,7 @@
 #include <float.h>
 
 #include "../common/r3d_helper.h"
+#include "./r3d_driver.h"
 #include "../r3d_core_state.h"
 
 // ========================================
@@ -656,11 +659,15 @@ void r3d_light_quit(void)
         shadow_array_destroy(&R3D_MOD_LIGHT.shadowArrays[i]);
     }
 
+    r3d_light_fog_sunvol_t* vol = &R3D_MOD_LIGHT.fogSunVol;
+    if (vol->texture != 0)     glDeleteTextures(1, &vol->texture);
+    if (vol->framebuffer != 0) glDeleteFramebuffers(1, &vol->framebuffer);
+
     R3D_LIST_DESTROY(R3D_MOD_LIGHT.listShadowJobs);
     R3D_LIST_DESTROY(R3D_MOD_LIGHT.listLightData);
 }
 
-void r3d_light_push(const R3D_Light* light, const R3D_ShadowMap* map, bool updateShadow)
+void r3d_light_push(const R3D_Light* light, const R3D_ShadowMap* map, bool updateShadow, const Matrix* fixedViewProj)
 {
     if (map && !light_check_shadow_validity(light, map))
     {
@@ -821,3 +828,112 @@ r3d_light_shadow_cache_t* r3d_light_shadow_cache(R3D_LightType type, int layer)
     R3D_ASSERT(layer >= 0);
     return &R3D_LIST_GET(R3D_MOD_LIGHT.shadowArrays[type].cache, r3d_light_shadow_cache_t, layer);
 }
+
+// ========================================
+// FOG SUN-VISIBILITY VOLUME (local patch, see patches.md)
+// ========================================
+
+bool r3d_light_request_fog_sunvol(const R3D_ShadowMap* map, Matrix viewProj, BoundingBox region, float voxelSize, int subsamples)
+{
+    if (map->type != R3D_LIGHT_DIR || !r3d_light_shadow_layer_is_valid(R3D_LIGHT_DIR, (int)map->handle - 1))
+    {
+        R3D_TRACELOG(LOG_WARNING, "Fog sun volume -> needs a valid directional shadow map");
+        return false;
+    }
+
+    Vector3 size = Vector3Subtract(region.max, region.min);
+    if (voxelSize <= 0.0f || size.x <= 0.0f || size.y <= 0.0f || size.z <= 0.0f)
+    {
+        R3D_TRACELOG(LOG_WARNING, "Fog sun volume -> invalid region or voxel size");
+        return false;
+    }
+
+    GLint max3D = 0;
+    glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &max3D);
+
+    r3d_light_fog_sunvol_request_t req = {
+        .pending  = true,
+        .layer    = (int)map->handle - 1,
+        .viewProj = viewProj,
+        .min      = region.min,
+        .sub      = R3D_CLAMP(subsamples, 1, 8),
+        .bias     = map->depthBias,
+    };
+    float axis[3] = { size.x, size.y, size.z };
+    for (int i = 0; i < 3; i++)
+    {
+        req.dims[i] = (int)ceilf(axis[i] / voxelSize);
+        if (req.dims[i] < 2 || req.dims[i] > max3D)
+        {
+            R3D_TRACELOG(LOG_WARNING, "Fog sun volume -> %d voxels on an axis (limit %d)", req.dims[i], max3D);
+            return false;
+        }
+    }
+    req.voxel = (Vector3){ size.x / req.dims[0], size.y / req.dims[1], size.z / req.dims[2] };
+
+    // Render the layer with the bake's matrix this frame; it is then sampled consistently
+    // if the caller keeps pushing it without updates
+    r3d_light_shadow_cache_t* cache = r3d_light_shadow_cache(R3D_LIGHT_DIR, req.layer);
+    cache->viewProj = viewProj;
+    cache->rendered = true;
+
+    r3d_light_shadow_job_t job = {
+        .frustum     = R3D_ComputeFrustum(viewProj),
+        .viewProj    = viewProj,
+        .cullMask    = map->cullMask,
+        .type        = R3D_LIGHT_DIR,
+        .shadowLayer = req.layer,
+    };
+    R3D_LIST_PUSH(R3D_MOD_LIGHT.listShadowJobs, job);
+
+    R3D_MOD_LIGHT.fogSunVol.request = req;
+    return true;
+}
+
+void r3d_light_clear_fog_sunvol(void)
+{
+    R3D_MOD_LIGHT.fogSunVol.valid = false;
+    R3D_MOD_LIGHT.fogSunVol.request.pending = false;
+}
+
+bool r3d_light_prepare_fog_sunvol(void)
+{
+    r3d_light_fog_sunvol_t* vol = &R3D_MOD_LIGHT.fogSunVol;
+    const r3d_light_fog_sunvol_request_t* req = &vol->request;
+
+    if (vol->texture == 0 || memcmp(vol->dims, req->dims, sizeof(vol->dims)) != 0)
+    {
+        if (vol->texture == 0) glGenTextures(1, &vol->texture);
+        if (vol->framebuffer == 0) glGenFramebuffers(1, &vol->framebuffer);
+
+        glBindTexture(GL_TEXTURE_3D, vol->texture);
+        r3d_driver_clear_errors();
+        glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, req->dims[0], req->dims[1], req->dims[2], 0, GL_RED, GL_UNSIGNED_BYTE, NULL);
+        if (r3d_driver_check_error("Fog sun volume -> texture allocation"))
+        {
+            glBindTexture(GL_TEXTURE_3D, 0);
+            memset(vol->dims, 0, sizeof(vol->dims));
+            vol->valid = false;
+            return false;
+        }
+        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
+        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
+        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
+        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
+        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
+        glBindTexture(GL_TEXTURE_3D, 0);
+        memcpy(vol->dims, req->dims, sizeof(vol->dims));
+    }
+
+    vol->min = req->min;
+    vol->extent = (Vector3){ req->voxel.x * req->dims[0], req->voxel.y * req->dims[1], req->voxel.z * req->dims[2] };
+    return true;
+}
+
+void r3d_light_bind_fog_sunvol_slice(int slice)
+{
+    r3d_light_fog_sunvol_t* vol = &R3D_MOD_LIGHT.fogSunVol;
+    glBindFramebuffer(GL_FRAMEBUFFER, vol->framebuffer);
+    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, vol->texture, 0, slice);
+    glViewport(0, 0, vol->dims[0], vol->dims[1]);
+}
diff --git a/src/modules/r3d_light.h b/src/modules/r3d_light.h
--- a/src/modules/r3d_light.h
+++ b/src/modules/r3d_light.h
@@ -97,6 +97,28 @@ typedef struct {
     GLuint      minMaxMidTexture;   // GL_TEXTURE_2D, GL_RG32F: 8x8 texel step of the reduction
 } r3d_light_shadow_array_t;
 
+// Sun-visibility volume of the volumetric fog (local patch, see patches.md)
+typedef struct {
+    bool        pending;        // a bake was requested this frame (its shadow job is queued)
+    int         layer;          // directional shadow layer the bake reads
+    Matrix      viewProj;       // matrix that layer is rendered with
+    Vector3     min;            // world-space minimum corner of the volume
+    Vector3     voxel;          // voxel size per axis
+    int         dims[3];        // voxel counts
+    int         sub;            // subsamples per axis
+    float       bias;           // depth bias of the shadow map
+} r3d_light_fog_sunvol_request_t;
+
+typedef struct {
+    GLuint      texture;        // GL_TEXTURE_3D, GL_R8, 0 = none
+    GLuint      framebuffer;
+    bool        valid;          // baked and usable by the fog
+    int         dims[3];
+    Vector3     min;
+    Vector3     extent;         // dims * voxel
+    r3d_light_fog_sunvol_request_t request;
+} r3d_light_fog_sunvol_t;
+
 // ========================================
 // MODULE STATE
 // ========================================
@@ -105,6 +127,7 @@ extern struct r3d_light {
     r3d_light_shadow_array_t shadowArrays[R3D_LIGHT_TYPE_COUNT];
     r3d_list_t* listShadowJobs;
     r3d_list_t* listLightData;
+    r3d_light_fog_sunvol_t fogSunVol;   // local patch, see patches.md
 } R3D_MOD_LIGHT;
 
 // ========================================
@@ -166,6 +190,18 @@ bool r3d_light_shadow_minmax_take_stale(void);
 /**/
 r3d_light_shadow_cache_t* r3d_light_shadow_cache(R3D_LightType type, int layer);
 
+/*
+ * Sun-visibility volume of the volumetric fog (local patch, see patches.md).
+ * request: queues a shadow job rendering 'map' with 'viewProj' this frame and a bake of
+ * 'region' from it after the shadow passes. Returns false on invalid arguments.
+ */
+bool r3d_light_request_fog_sunvol(const R3D_ShadowMap* map, Matrix viewProj, BoundingBox region, float voxelSize, int subsamples);
+void r3d_light_clear_fog_sunvol(void);
+/* (Re)allocates the 3D texture for the pending request; false if it can't be allocated */
+bool r3d_light_prepare_fog_sunvol(void);
+/* Attaches z slice 'slice' of the volume as the colour target, viewport = one slice */
+void r3d_light_bind_fog_sunvol_slice(int slice);
+
 // ========================================
 // INLINE QUERIES
 // ========================================
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -28,6 +28,7 @@
 #include <shaders/blur_up.frag.h>
 #include <shaders/pyramid.frag.h>
 #include <shaders/shadow_minmax.frag.h>
+#include <shaders/fog_sunvol.frag.h>
 #include <shaders/ssao.frag.h>
 #include <shaders/ssil.frag.h>
 #include <shaders/ssgi.frag.h>
@@ -409,6 +410,27 @@ bool r3d_shader_load_prepare_shadow_minmax(r3d_shader_custom_t* custom)
     return true;
 }
 
+bool r3d_shader_load_prepare_fog_sunvol(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+
+    DECL_SHADER(r3d_shader_prepare_fog_sunvol_t, prepare, fogSunVol);
+    LOAD_SHADER(fogSunVol, SCREEN_VERT, FOG_SUNVOL_FRAG);
+
+    GET_LOCATION(fogSunVol, uLightViewProj);
+    GET_LOCATION(fogSunVol, uLayer);
+    GET_LOCATION(fogSunVol, uVolMin);
+    GET_LOCATION(fogSunVol, uVoxel);
+    GET_LOCATION(fogSunVol, uSlice);
+    GET_LOCATION(fogSunVol, uSub);
+    GET_LOCATION(fogSunVol, uBias);
+
+    USE_SHADER(fogSunVol);
+    SET_SAMPLER(fogSunVol, uShadowTex, R3D_SHADER_SAMPLER_SHADOW_DIR);
+
+    return true;
+}
+
 bool r3d_shader_load_prepare_downsample(r3d_shader_custom_t* custom)
 {
     R3D_UNUSED(custom);
@@ -1506,6 +1528,12 @@ bool r3d_shader_load_deferred_vfog_radiance(r3d_shader_custom_t* custom)
     SET_SAMPLER(vfogRadiance, uShadowSpotTex, R3D_SHADER_SAMPLER_SHADOW_SPOT);
     SET_SAMPLER(vfogRadiance, uShadowOmniTex, R3D_SHADER_SAMPLER_SHADOW_OMNI);
     SET_SAMPLER(vfogRadiance, uShadowDirMinMaxTex, R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX);
+    SET_SAMPLER(vfogRadiance, uFogSunVolTex, R3D_SHADER_SAMPLER_FOG_SUNVOL);
+
+    GET_LOCATION(vfogRadiance, uFogSunVolEnabled);
+    GET_LOCATION(vfogRadiance, uFogSunVolMin);
+    GET_LOCATION(vfogRadiance, uFogSunVolInvExtent);
+    GET_LOCATION(vfogRadiance, uFogSunVolHalfTexel);
 
     return true;
 }
@@ -1872,6 +1900,7 @@ void r3d_shader_quit(void)
     UNLOAD_SHADER(prepare.blurUp);
     UNLOAD_SHADER(prepare.pyramid);
     UNLOAD_SHADER(prepare.shadowMinMax);
+    UNLOAD_SHADER(prepare.fogSunVol);
     UNLOAD_SHADER(prepare.downsample);
     UNLOAD_SHADER(prepare.ssao);
     UNLOAD_SHADER(prepare.ssil);
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -299,6 +299,9 @@ typedef enum {
     // Min/max depth tiles of the directional shadow map (local patch, see patches.md)
     R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX    = 17,
 
+    // Sun-visibility volume of the volumetric fog (local patch, see patches.md)
+    R3D_SHADER_SAMPLER_FOG_SUNVOL           = 18,
+
     // Buffers
     R3D_SHADER_SAMPLER_BUFFER_SCENE         = 20,
     R3D_SHADER_SAMPLER_BUFFER_ALBEDO        = 21,
@@ -358,6 +361,7 @@ static const GLenum R3D_MOD_SHADER_SAMPLER_TYPES[R3D_SHADER_SAMPLER_COUNT] =
     [R3D_SHADER_SAMPLER_IBL_BRDF_LUT]           = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BONE_MATRICES]          = GL_TEXTURE_1D,
     [R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX]      = GL_TEXTURE_2D_ARRAY,
+    [R3D_SHADER_SAMPLER_FOG_SUNVOL]             = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_BUFFER_SCENE]           = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_ALBEDO]          = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_NORMAL]          = GL_TEXTURE_2D,
@@ -679,6 +683,18 @@ typedef struct {
     r3d_shader_uniform_int_t uPass;
 } r3d_shader_prepare_shadow_minmax_t;
 
+typedef struct {
+    GLuint id;
+    r3d_shader_uniform_sampler_t uShadowTex;
+    r3d_shader_uniform_mat4_t uLightViewProj;
+    r3d_shader_uniform_int_t uLayer;
+    r3d_shader_uniform_vec3_t uVolMin;
+    r3d_shader_uniform_vec3_t uVoxel;
+    r3d_shader_uniform_int_t uSlice;
+    r3d_shader_uniform_int_t uSub;
+    r3d_shader_uniform_float_t uBias;
+} r3d_shader_prepare_fog_sunvol_t;
+
 typedef struct {
     GLuint id;
     r3d_shader_uniform_sampler_t uSelectorTex;
@@ -1079,6 +1095,11 @@ typedef struct {
     r3d_shader_uniform_sampler_t uShadowSpotTex;
     r3d_shader_uniform_sampler_t uShadowOmniTex;
     r3d_shader_uniform_sampler_t uShadowDirMinMaxTex;
+    r3d_shader_uniform_sampler_t uFogSunVolTex;
+    r3d_shader_uniform_int_t uFogSunVolEnabled;
+    r3d_shader_uniform_vec3_t uFogSunVolMin;
+    r3d_shader_uniform_vec3_t uFogSunVolInvExtent;
+    r3d_shader_uniform_vec3_t uFogSunVolHalfTexel;
 } r3d_shader_deferred_vfog_radiance_t;
 
 typedef struct {
@@ -1243,6 +1264,7 @@ extern struct r3d_mod_shader {
         r3d_shader_prepare_blur_up_t blurUp;
         r3d_shader_prepare_pyramid_t pyramid;
         r3d_shader_prepare_shadow_minmax_t shadowMinMax;
+        r3d_shader_prepare_fog_sunvol_t fogSunVol;
         r3d_shader_prepare_downsample_t downsample;
         r3d_shader_prepare_ssao_t ssao;
         r3d_shader_prepare_ssil_t ssil;
@@ -1324,6 +1346,7 @@ bool r3d_shader_load_prepare_blur_down(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_blur_up(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_pyramid(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_shadow_minmax(r3d_shader_custom_t* custom);
+bool r3d_shader_load_prepare_fog_sunvol(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_downsample(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_ssao(r3d_shader_custom_t* custom);
 bool r3d_shader_load_prepare_ssil(r3d_shader_custom_t* custom);
@@ -1398,6 +1421,7 @@ static const struct r3d_shader_loader {
         r3d_shader_loader_func blurUp;
         r3d_shader_loader_func pyramid;
         r3d_shader_loader_func shadowMinMax;
+        r3d_shader_loader_func fogSunVol;
         r3d_shader_loader_func downsample;
         r3d_shader_loader_func ssao;
         r3d_shader_loader_func ssaoBlur;
@@ -1477,6 +1501,7 @@ static const struct r3d_shader_loader {
         .blurUp = r3d_shader_load_prepare_blur_up,
         .pyramid = r3d_shader_load_prepare_pyramid,
         .shadowMinMax = r3d_shader_load_prepare_shadow_minmax,
+        .fogSunVol = r3d_shader_load_prepare_fog_sunvol,
         .downsample = r3d_shader_load_prepare_downsample,
         .ssao = r3d_shader_load_prepare_ssao,
         .ssil = r3d_shader_load_prepare_ssil,
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -225,6 +225,7 @@ static void raster_unlit(const r3d_render_call_t* call, bool opaque);
 
 static void pass_scene_shadows(void);
 static void pass_scene_shadow_minmax(void);
+static void pass_scene_fog_sunvol(void);
 static void pass_scene_probes(void);
 static void pass_scene_geometry(void);
 static void pass_scene_decals(void);
@@ -316,6 +317,11 @@ void R3D_End(void)
 
     PROF_PASS(R3D_PROFILER_SHADOW_MINMAX, pass_scene_shadow_minmax());
 
+    if (R3D_MOD_LIGHT.fogSunVol.request.pending)
+    {
+        pass_scene_fog_sunvol();
+    }
+
     r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_DIR, r3d_light_shadow_map(R3D_LIGHT_DIR));
     r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_SPOT, r3d_light_shadow_map(R3D_LIGHT_SPOT));
     r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_OMNI, r3d_light_shadow_map(R3D_LIGHT_OMNI));
@@ -503,12 +509,34 @@ void R3D_EndCluster(void)
 
 void R3D_PushLight(R3D_Light light)
 {
-    r3d_light_push(&light, NULL, false);
+    r3d_light_push(&light, NULL, false, NULL);
 }
 
 void R3D_PushLightEx(R3D_Light light, R3D_ShadowMap map, bool updateShadow)
 {
-    r3d_light_push(&light, &map, updateShadow);
+    r3d_light_push(&light, &map, updateShadow, NULL);
+}
+
+void R3D_PushLightFixedShadow(R3D_Light light, R3D_ShadowMap map, Matrix lightViewProj, bool updateShadow)
+{
+    r3d_light_push(&light, &map, updateShadow, &lightViewProj);
+}
+
+static float fogSunVolBakeMs;   //< local patch, see pass_scene_fog_sunvol()
+
+void R3D_BakeFogSunVisibility(R3D_ShadowMap map, Matrix lightViewProj, BoundingBox region, float voxelSize, int subsamples)
+{
+    r3d_light_request_fog_sunvol(&map, lightViewProj, region, voxelSize, subsamples);
+}
+
+void R3D_ClearFogSunVisibility(void)
+{
+    r3d_light_clear_fog_sunvol();
+}
+
+float R3D_GetFogSunVisibilityBakeTime(void)
+{
+    return fogSunVolBakeMs;
 }
 
 void R3D_PushProbe(R3D_Probe probe, bool updateProbe)
@@ -1871,6 +1899,52 @@ void pass_scene_shadow_minmax(void)
     r3d_target_invalidate_cache(); //< We bound our own framebuffer
 }
 
+// Local patch (see patches.md): bakes the fog's sun-visibility volume from the shadow
+// layer the request rendered this frame (pass_scene_shadows), one draw per z slice.
+// Runs once per bake (map load), so it may block: glFinish around it for the bake time.
+void pass_scene_fog_sunvol(void)
+{
+    r3d_light_fog_sunvol_t* vol = &R3D_MOD_LIGHT.fogSunVol;
+    r3d_light_fog_sunvol_request_t req = vol->request;
+    vol->request.pending = false;
+
+    glFinish();
+    double t0 = GetTime();
+
+    if (!r3d_light_prepare_fog_sunvol()) return;
+
+    r3d_driver_disable(GL_STENCIL_TEST);
+    r3d_driver_disable(GL_DEPTH_TEST);
+    r3d_driver_disable(GL_CULL_FACE);
+    r3d_driver_disable(GL_BLEND);
+    r3d_driver_disable(GL_SCISSOR_TEST);
+
+    R3D_SHADER_USE(prepare.fogSunVol);
+    r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_DIR, r3d_light_shadow_map(R3D_LIGHT_DIR));
+    R3D_SHADER_SET_MAT4(prepare.fogSunVol, uLightViewProj, req.viewProj);
+    R3D_SHADER_SET_INT(prepare.fogSunVol, uLayer, req.layer);
+    R3D_SHADER_SET_VEC3(prepare.fogSunVol, uVolMin, req.min);
+    R3D_SHADER_SET_VEC3(prepare.fogSunVol, uVoxel, req.voxel);
+    R3D_SHADER_SET_INT(prepare.fogSunVol, uSub, req.sub);
+    R3D_SHADER_SET_FLOAT(prepare.fogSunVol, uBias, req.bias);
+
+    for (int z = 0; z < req.dims[2]; z++)
+    {
+        r3d_light_bind_fog_sunvol_slice(z);
+        R3D_SHADER_SET_INT(prepare.fogSunVol, uSlice, z);
+        R3D_RENDER_SCREEN();
+    }
+
+    r3d_target_invalidate_cache(); //< We bound our own framebuffer
+    vol->valid = true;
+
+    glFinish();
+    fogSunVolBakeMs = (float)((GetTime() - t0) * 1000.0);
+    R3D_TRACELOG(LOG_INFO, "Fog sun volume baked: %dx%dx%d voxels (%.2f MB), %.1f ms",
+                 req.dims[0], req.dims[1], req.dims[2],
+                 (double)req.dims[0] * req.dims[1] * req.dims[2] / (1024.0 * 1024.0), fogSunVolBakeMs);
+}
+
 void pass_scene_probes(void)
 {
     #define RASTER_PROBE(opaque)                                    \
@@ -2500,6 +2574,19 @@ void pass_deferred_volumetric_fog(r3d_target_t sceneTarget)
     R3D_SHADER_BIND_SAMPLER(deferred.vfogRadiance, uDepthTex, r3d_target_get_level(R3D_TARGET_DEPTH, 1));
     R3D_SHADER_BIND_SAMPLER(deferred.vfogRadiance, uShadowDirMinMaxTex, r3d_light_shadow_minmax_map());
 
+    // Baked sun visibility (local patch, see pass_scene_fog_sunvol)
+    const r3d_light_fog_sunvol_t* sunVol = &R3D_MOD_LIGHT.fogSunVol;
+    R3D_SHADER_SET_INT(deferred.vfogRadiance, uFogSunVolEnabled, sunVol->valid ? 1 : 0);
+    if (sunVol->valid)
+    {
+        R3D_SHADER_BIND_SAMPLER(deferred.vfogRadiance, uFogSunVolTex, sunVol->texture);
+        R3D_SHADER_SET_VEC3(deferred.vfogRadiance, uFogSunVolMin, sunVol->min);
+        R3D_SHADER_SET_VEC3(deferred.vfogRadiance, uFogSunVolInvExtent,
+            (Vector3){ 1.0f / sunVol->extent.x, 1.0f / sunVol->extent.y, 1.0f / sunVol->extent.z });
+        R3D_SHADER_SET_VEC3(deferred.vfogRadiance, uFogSunVolHalfTexel,
+            (Vector3){ 0.5f / sunVol->dims[0], 0.5f / sunVol->dims[1], 0.5f / sunVol->dims[2] });
+    }
+
     R3D_LIGHT_FOR_EACH_VISIBLE(light)
     {
         if (light->fogEnergy == 0.0f) continue;
```

## Patch 9: directional fog march does per-step work that is constant along the ray (2026-10-10)

**Symptom.** After patches 2–4, `vfog radiance` still cost ~0.8 ms per frame (bench average),
also on views where almost no step needs a shadow lookup.

**Cause.** The march loop is written for all light types: every step computes the light
vector (`length`, a division), the Schlick phase function and the in-scatter product, and
branches on the light type, although for a directional light `L` and so the whole factor
`scatteringDensity · scatteringColor · phase · lightColor` are constant along the ray. Rays
with no shadow weighting (sky, surfaces ≥ `range` away: patch 2 / 4's `hasShadow = false`)
add that constant times the running transmittance, a geometric series.

**Fix.** A `LIGHT_DIR` branch before the generic loop: the factor is computed once; the loop
only fetches the visibility (patch 8 / `VFog_SampleShadowDir`), multiplies and accumulates
in the same order as before. Unshadowed rays use the closed form
`LiDir · T(1 − Tⁿ)/(1 − T) · stepSize` with `n = ceil(rayDist / stepSize)` (the loop's step
count up to rounding of the accumulated `l`; `n` steps of 1 without extinction). Other light
types run the unchanged loop.

| File | Change |
|---|---|
| `shaders/deferred/vfog_radiance.frag` | `LIGHT_DIR` fast path in `main()` (+35 lines) |

**Verified.** `glslangValidator` passes. Not bit-identical (the compiler orders the hoisted
products differently): 26 shots vs before: 8 pixels > 2/255 (max 10), the rest ±1–2 on a few
hundred pixels per image; the closed form adds ≤ 1/255 (0 pixels > 2). Bench (interleaved,
3 pairs, spinning, static tiles, no fog cache): hoisting `vfog radiance` 0.844 → 0.517 ms,
frame −0.33 ms; closed form on top 0.508 → 0.433 ms, frame −0.06 ms.

**Upstream.** Worth offering: generic, exact up to rounding, no API change.

```diff
diff --git a/shaders/deferred/vfog_radiance.frag b/shaders/deferred/vfog_radiance.frag
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -215,6 +239,41 @@ void main()
     float invRange = 1.0 / max(uLight.range, 1e-4);
     float invEpsilon = 1.0 / max(uLight.innerCutOff - uLight.outerCutOff, 1e-4);
 
+    // Directional light (local patch 9, see patches.md): L, and so the phase function and
+    // the whole in-scatter factor, are constant along the ray; only the visibility varies.
+    // Same arithmetic in the same order as the generic loop below, just hoisted.
+    if (uLight.type == LIGHT_DIR)
+    {
+        float phase = PhaseFunction_Schlick(-uLight.direction, fragToCameraNorm);
+        vec3 LiDir = uVFog.scatteringDensity * uVFog.scatteringColor.rgb * phase * lightColor;
+
+        // Unshadowed rays (sky, surfaces >= range away): every step adds LiDir times the
+        // transmittance so far, a geometric series with a closed form. n = the loop's
+        // step count (equal up to float rounding of the accumulated l).
+        if (!hasShadow)
+        {
+            float n = ceil(rayDist / uVFog.stepSize);
+            float series = (transmittanceStep < 0.99999)
+                ? transmittanceStep * (1.0 - pow(transmittanceStep, n)) / (1.0 - transmittanceStep)
+                : n;    // no extinction: n steps of 1
+            radiance = LiDir * series * uVFog.stepSize;
+            rayDist = 0.0;
+        }
+
+        for (float l = 0; l < rayDist; l += uVFog.stepSize)
+        {
+            float visibility = VFog_SunVisibility(marchPos, fragDist, diskRot);
+            vec3 Li = LiDir * visibility;
+
+            transmittance *= transmittanceStep;
+            radiance += Li * transmittance * uVFog.stepSize;
+
+            marchPos += deltaStep;
+        }
+
+        rayDist = 0.0;  // skip the generic loop
+    }
+
     for (float l = 0; l < rayDist; l += uVFog.stepSize)
     {
         // Compute light direction and distance at each march step
```


## Patch 10: post passes that only move pixels around (2026-10-11)

**Symptom.** After the scene is lit, R3D spends ~0.4 ms per frame (1920×1006, bench average)
on passes that compute nothing new: the depth pyramid down to 1×1, a full-resolution bloom
composite pass whose result the tonemap pass reads right back, and a final copy blit after
FXAA. Plus the CPU cost of ~12 extra passes (framebuffer re-attachments, draws).

**Cause.**
1. `pass_prepare_pyramid()` builds every depth mip level, but only SSR reads levels above 1
   (SSAO, SSIL, SSGI, both fogs, DoF and the ambient pass use levels 0 and 1).
2. `pass_post_bloom()` ends with `post/bloom.frag`, which mixes the bloom texture into the
   scene (RGBA16F write + read at full resolution) right before `post/output.frag` reads it.
3. When the internal resolution equals the destination, `blit_to_screen()` is a plain
   `common_copy` of the FXAA result (colour + depth).

**Fix.**
1. Without SSR the pyramid stops at level 1.
2. When nothing runs between bloom and the output pass (no auto exposure, no POST stage
   screen shaders), the bloom chain runs without its composite pass and `output.frag` mixes
   the bloom in (same code). The mixed colour is rounded to a half float the way the RGBA16F
   target stored it (`RoundToHalf`, a bit mask: NVIDIA *truncates* float→half on render
   target writes; measured: with truncation bit-identical, with round-to-nearest-even 5% of
   pixels ±1/255 and FXAA turned a few into up to 12/255). On GPUs that round to nearest the
   difference is one half-float ulp before tonemapping.
3. `final_pass_direct()`: scene output, no FINAL stage screen shaders, viewport at the origin
   and of the internal size → FXAA renders straight into the final target and writes the scene
   depth there (`gl_FragDepth`, as the copy did); `blit_to_screen()` is skipped. FXAA into an
   internal target writes no depth (no depth attachment, depth test off).

| File | Change |
|---|---|
| `src/r3d_draw.c` | `pass_prepare_pyramid(maxLevel)`, `pass_post_bloom(…, apply)`, `pass_post_output(…, bloomFused)`, `final_pass_direct()`, `pass_post_fxaa_to_screen()`, `R3D_End()` wiring |
| `shaders/post/output.frag` | optional bloom composite (`uBloomFused`, `uBloomTex`), `RoundToHalf()` |
| `shaders/post/fxaa.frag` | `uDepthTex`, writes `gl_FragDepth` |
| `src/modules/r3d_shader.[ch]` | the new uniforms / samplers |

**Verified.** Bit-identical: 27 verification shots and the models test map vs. before, 0 pixels
differ at all (`any: 0`). `glslangValidator` passes `output.frag`, `fxaa.frag`. Bench (headless,
1920×1006, spinning, interleaved): depth pyramid 0.156 → 0.062 ms, bloom 0.181 → 0.140 ms,
FXAA + blit 0.152 → 0.100 ms, i.e. −0.19 ms GPU, and ~−0.08 ms CPU per frame.

**Upstream.** 1 and 3 are generic and exact; 2 is exact only where the half rounding matches.

```diff
diff --git a/shaders/post/fxaa.frag b/shaders/post/fxaa.frag
index 1d52160..f81b4c0 100644
--- a/shaders/post/fxaa.frag
+++ b/shaders/post/fxaa.frag
@@ -73,4 +73,5 @@ out vec4 FragColor;
 
 uniform sampler2D uSceneTex;
+uniform sampler2D uDepthTex;    //< monolith patch 10, see main()
 
 // ================================
@@ -110,3 +111,9 @@ void main()
 
     FragColor = vec4(aa.rgb, alpha);
+
+    // Monolith patch 10: when FXAA renders straight into the final target (instead of an
+    // internal scene target followed by a copy blit), it also writes the scene depth there,
+    // as the copy blit did. Into an internal target the depth test is off, so this has no
+    // effect there.
+    gl_FragDepth = texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r;
 }
diff --git a/shaders/post/output.frag b/shaders/post/output.frag
index def70e1..65885ef 100644
--- a/shaders/post/output.frag
+++ b/shaders/post/output.frag
@@ -37,4 +37,22 @@ out vec4 FragColor;
 
 uniform sampler2D uSceneTex;
+uniform sampler2D uBloomTex;    //< monolith patch 10: bloom is applied here when uBloomFused
+uniform bool uBloomFused;
+
+// ================================
+// Monolith patch 10: 16-bit float rounding
+// ================================
+
+// Rounds to a half float the way storing into the RGBA16F scene target did when bloom was
+// composited in its own pass. NVIDIA truncates (rounds toward zero) on float -> half render
+// target writes; measured: with truncation the fused pass is bit-identical there, with
+// round-to-nearest-even 5% of pixels moved by 1/255 (and FXAA turned some into up to 12/255).
+// Other GPUs may round to nearest instead; the difference is then one half-float ulp before
+// tonemapping. Normal half range only: values below the smallest normal half (6.1e-5) keep
+// their extra bits, far below 1/255 after tonemapping.
+vec3 RoundToHalf(vec3 v)
+{
+    return uintBitsToFloat(floatBitsToUint(v) & uvec3(0xFFFFE000u));
+}
 
 // ================================
@@ -218,4 +236,28 @@ void main()
     vec4 color = texelFetch(uSceneTex, ivec2(gl_FragCoord.xy), 0);
 
+    // Monolith patch 10: the bloom composite (post/bloom.frag, same math) folded into this
+    // pass, which saves a full-resolution write + read of the scene. The mixed colour is
+    // rounded to a half float like the scene target stored it (RoundToHalf).
+    if (uBloomFused)
+    {
+        vec3 bloom = texture(uBloomTex, vTexCoord).rgb;
+
+        if (uBloom.mode == BLOOM_MIX)
+        {
+            color.rgb = mix(color.rgb, bloom, uBloom.intensity);
+        }
+        else if (uBloom.mode == BLOOM_ADDITIVE)
+        {
+            color.rgb += bloom * uBloom.intensity;
+        }
+        else if (uBloom.mode == BLOOM_SCREEN)
+        {
+            bloom = clamp(bloom * uBloom.intensity, vec3(0.0), vec3(1.0));
+            color.rgb = max((color.rgb + bloom) - (color.rgb * bloom), vec3(0.0));
+        }
+
+        color.rgb = RoundToHalf(color.rgb);
+    }
+
     color.rgb = Tonemapping(color.rgb, uTonemap.exposure, uTonemap.white);
     color.rgb = Adjustments(color.rgb, uBcs.brightness, uBcs.contrast, uBcs.saturation);
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 0e17e82..44dda52 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -1660,4 +1667,6 @@ bool r3d_shader_load_post_output(r3d_shader_custom_t* custom)
     USE_SHADER(output);
     SET_SAMPLER(output, uSceneTex, R3D_SHADER_SAMPLER_BUFFER_SCENE);
+    SET_SAMPLER(output, uBloomTex, R3D_SHADER_SAMPLER_BUFFER_BLOOM);
+    GET_LOCATION(output, uBloomFused);
 
     return true;
@@ -1687,4 +1696,5 @@ static bool load_post_fxaa(r3d_shader_custom_t* custom, int index)
     USE_SHADER(fxaa);
     SET_SAMPLER(fxaa, uSceneTex, R3D_SHADER_SAMPLER_BUFFER_SCENE);
+    SET_SAMPLER(fxaa, uDepthTex, R3D_SHADER_SAMPLER_BUFFER_DEPTH);
 
     return true;
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index 0d55871..e17518a 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -1138,4 +1148,6 @@ typedef struct {
     GLuint id;
     r3d_shader_uniform_sampler_t uSceneTex;
+    r3d_shader_uniform_sampler_t uBloomTex;     //< monolith patch 10: bloom applied here
+    r3d_shader_uniform_int_t uBloomFused;
 } r3d_shader_post_output_t;
 
@@ -1143,4 +1155,5 @@ typedef struct {
     GLuint id;
     r3d_shader_uniform_sampler_t uSceneTex;
+    r3d_shader_uniform_sampler_t uDepthTex;     //< monolith patch 10: FXAA writes the final target
 } r3d_shader_post_fxaa_t;
 
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index beb67f7..7e2266b 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -239,5 +239,5 @@ static void pass_scene_geometry(void);
 static void pass_scene_decals(void);
 
-static void pass_prepare_pyramid(void);
+static void pass_prepare_pyramid(int maxLevel);
 static void pass_prepare_downsample(r3d_target_t target, int level);
 static r3d_target_t pass_prepare_ssao(void);
@@ -257,9 +257,11 @@ static void pass_scene_background(r3d_target_t sceneTarget);
 static r3d_target_t pass_post_setup(r3d_target_t sceneTarget);
 static r3d_target_t pass_post_dof(r3d_target_t sceneTarget);
-static r3d_target_t pass_post_bloom(r3d_target_t sceneTarget);
+static r3d_target_t pass_post_bloom(r3d_target_t sceneTarget, bool apply);
 static r3d_target_t pass_post_auto_exposure(r3d_target_t sceneTarget);
 static r3d_target_t pass_post_screen(R3D_ScreenShaderStage stage, r3d_target_t sceneTarget);
-static r3d_target_t pass_post_output(r3d_target_t sceneTarget);
+static r3d_target_t pass_post_output(r3d_target_t sceneTarget, bool bloomFused);
 static r3d_target_t pass_post_fxaa(r3d_target_t sceneTarget);
+static bool final_pass_direct(void);
+static void pass_post_fxaa_to_screen(r3d_target_t sceneTarget);
 static r3d_target_t pass_post_smaa(r3d_target_t sceneTarget);
 
@@ -393,5 +395,7 @@ void R3D_End(void)
         {
             PROF_BEGIN(R3D_PROFILER_PYRAMID);
-            pass_prepare_pyramid();
+            // Monolith patch 10: only SSR reads depth levels above 1 (SSAO, SSIL, SSGI, the
+            // fog and DoF use levels 0 and 1), so without SSR the pyramid stops at level 1
+            pass_prepare_pyramid(ssr ? r3d_target_get_max_level(R3D_TARGET_DEPTH) : 1);
 
             if (ssao || ssil || ssgi || ssr) pass_prepare_downsample(R3D_TARGET_NORMAL, 1);
@@ -445,7 +449,16 @@ void R3D_End(void)
     }
 
-    if (R3D.environment.bloom.mode != R3D_BLOOM_DISABLED)
+    // Monolith patch 10: the bloom composite is folded into the output (tonemap) pass when
+    // nothing runs between the two (no auto exposure, no POST stage screen shaders)
+    bool bloomOn = R3D.environment.bloom.mode != R3D_BLOOM_DISABLED;
+    bool bloomFused = bloomOn && !R3D.environment.autoExposure.enabled;
+    for (int i = 0; bloomFused && i < (int)R3D_ARRAY_SIZE(R3D.screenShaders[R3D_SCREEN_SHADER_STAGE_POST]); i++)
     {
-        PROF_PASS(R3D_PROFILER_BLOOM, sceneTarget = pass_post_bloom(sceneTarget));
+        if (R3D.screenShaders[R3D_SCREEN_SHADER_STAGE_POST][i] != NULL) bloomFused = false;
+    }
+
+    if (bloomOn)
+    {
+        PROF_PASS(R3D_PROFILER_BLOOM, sceneTarget = pass_post_bloom(sceneTarget, !bloomFused));
     }
 
@@ -456,12 +469,24 @@ void R3D_End(void)
 
     sceneTarget = pass_post_screen(R3D_SCREEN_SHADER_STAGE_POST, sceneTarget);
-    PROF_PASS(R3D_PROFILER_OUTPUT, sceneTarget = pass_post_output(sceneTarget));
+    PROF_PASS(R3D_PROFILER_OUTPUT, sceneTarget = pass_post_output(sceneTarget, bloomFused));
 
     sceneTarget = pass_post_screen(R3D_SCREEN_SHADER_STAGE_OUTPUT, sceneTarget);
 
+    // Monolith patch 10: FXAA renders straight into the final target when the final blit
+    // would only copy its result (same size, scene output, no FINAL stage screen shaders)
+    bool finalDone = false;
+
     switch (R3D.aaMode)
     {
     case R3D_ANTI_ALIASING_MODE_FXAA:
-        PROF_PASS(R3D_PROFILER_AA, sceneTarget = pass_post_fxaa(sceneTarget));
+        if (final_pass_direct())
+        {
+            PROF_PASS(R3D_PROFILER_AA, pass_post_fxaa_to_screen(sceneTarget));
+            finalDone = true;
+        }
+        else
+        {
+            PROF_PASS(R3D_PROFILER_AA, sceneTarget = pass_post_fxaa(sceneTarget));
+        }
         break;
     case R3D_ANTI_ALIASING_MODE_SMAA:
@@ -477,5 +502,5 @@ void R3D_End(void)
     switch (R3D.outputMode)
     {
-    case R3D_OUTPUT_SCENE:    blit_to_screen(r3d_target_swap_scene(sceneTarget)); break;
+    case R3D_OUTPUT_SCENE:    if (!finalDone) blit_to_screen(r3d_target_swap_scene(sceneTarget)); break;
     case R3D_OUTPUT_ALBEDO:   visualize_to_screen(R3D_TARGET_ALBEDO); break;
     case R3D_OUTPUT_NORMAL:   visualize_to_screen(R3D_TARGET_NORMAL); break;
@@ -2210,5 +2285,5 @@ void pass_scene_decals(void)
 }
 
-void pass_prepare_pyramid(void)
+void pass_prepare_pyramid(int maxLevel)
 {
     r3d_driver_disable(GL_STENCIL_TEST);
@@ -2224,5 +2299,5 @@ void pass_prepare_pyramid(void)
     R3D_SHADER_USE(prepare.pyramid);
 
-    int maxLevel = r3d_target_get_max_level(R3D_TARGET_DEPTH);
+    maxLevel = R3D_MIN(maxLevel, r3d_target_get_max_level(R3D_TARGET_DEPTH));
 
     for (int iDst = 1; iDst <= maxLevel; iDst++)
@@ -2879,5 +2965,5 @@ r3d_target_t pass_post_dof(r3d_target_t sceneTarget)
 }
 
-r3d_target_t pass_post_bloom(r3d_target_t sceneTarget)
+r3d_target_t pass_post_bloom(r3d_target_t sceneTarget, bool apply)
 {
     r3d_target_t sceneSource = r3d_target_swap_scene(sceneTarget);
@@ -2940,4 +3026,7 @@ r3d_target_t pass_post_bloom(r3d_target_t sceneTarget)
     r3d_driver_disable(GL_BLEND);
 
+    // Monolith patch 10: without `apply` the output pass composites the bloom (uBloomFused)
+    if (!apply) return sceneTarget;
+
     /* --- Apply bloom to the scene --- */
 
@@ -3040,5 +3129,5 @@ r3d_target_t pass_post_screen(R3D_ScreenShaderStage stage, r3d_target_t sceneTar
 }
 
-r3d_target_t pass_post_output(r3d_target_t sceneTarget)
+r3d_target_t pass_post_output(r3d_target_t sceneTarget, bool bloomFused)
 {
     R3D_TARGET_BIND_AND_SWAP_SCENE(sceneTarget);
@@ -3046,4 +3135,10 @@ r3d_target_t pass_post_output(r3d_target_t sceneTarget)
 
     R3D_SHADER_BIND_SAMPLER(post.output, uSceneTex, r3d_target_get(sceneTarget));
+    R3D_SHADER_SET_INT(post.output, uBloomFused, bloomFused ? 1 : 0);
+    if (bloomFused)
+    {
+        int minLevel = r3d_target_get_min_level(R3D_TARGET_BLOOM);
+        R3D_SHADER_BIND_SAMPLER(post.output, uBloomTex, r3d_target_get_level(R3D_TARGET_BLOOM, minLevel));
+    }
     R3D_RENDER_SCREEN();
 
@@ -3062,4 +3157,56 @@ r3d_target_t pass_post_fxaa(r3d_target_t sceneTarget)
 }
 
+// Monolith patch 10: whether the last post pass may write the final target itself. That is
+// the case when blit_to_screen() would be a plain copy: scene output, internal resolution ==
+// destination viewport size, viewport at the origin (the copy and FXAA address texels by
+// gl_FragCoord), and no FINAL stage screen shaders after the AA pass.
+bool final_pass_direct(void)
+{
+    if (R3D.outputMode != R3D_OUTPUT_SCENE) return false;
+
+    for (int i = 0; i < (int)R3D_ARRAY_SIZE(R3D.screenShaders[R3D_SCREEN_SHADER_STAGE_FINAL]); i++)
+    {
+        if (R3D.screenShaders[R3D_SCREEN_SHADER_STAGE_FINAL][i] != NULL) return false;
+    }
+
+    Rectangle viewport = R3D.viewState.viewport;
+    int dstX = (int)(viewport.x + 0.5f);
+    int dstY = (int)(viewport.y + 0.5f);
+    int dstW = (int)(viewport.width + 0.5f);
+    int dstH = (int)(viewport.height + 0.5f);
+
+    GLuint dstId = R3D.screen.id;
+    int targetH = dstId ? R3D.screen.texture.height : GetRenderHeight();
+    int glDstY = targetH - dstY - dstH;
+
+    int srcW = 0, srcH = 0;
+    r3d_target_get_resolution(&srcW, &srcH, 0);
+
+    return dstX == 0 && glDstY == 0 && dstW == srcW && dstH == srcH;
+}
+
+// FXAA into the final target, with the scene depth like blit_to_screen()'s copy
+void pass_post_fxaa_to_screen(r3d_target_t sceneTarget)
+{
+    r3d_target_t source = r3d_target_swap_scene(sceneTarget);
+
+    int srcW = 0, srcH = 0;
+    r3d_target_get_resolution(&srcW, &srcH, 0);
+
+    glBindFramebuffer(GL_FRAMEBUFFER, R3D.screen.id);
+    glViewport(0, 0, srcW, srcH);
+
+    r3d_driver_enable(GL_DEPTH_TEST);
+    r3d_driver_disable(GL_BLEND);
+
+    r3d_driver_set_depth_func(GL_ALWAYS);
+    r3d_driver_set_depth_mask(GL_TRUE);
+
+    R3D_SHADER_USE(post.fxaa[R3D.aaPreset]);
+    R3D_SHADER_BIND_SAMPLER(post.fxaa[R3D.aaPreset], uSceneTex, r3d_target_get(source));
+    R3D_SHADER_BIND_SAMPLER(post.fxaa[R3D.aaPreset], uDepthTex, r3d_target_get_depth_buffer());
+    R3D_RENDER_SCREEN();
+}
+
 r3d_target_t pass_post_smaa(r3d_target_t sceneTarget)
 {
```

## Patch 11: baked world-space occlusion for the ambient light (2026-10-11)

**Symptom.** SSAO + SSIL cost ~0.75 ms per frame (plus normal/radiance downsamples) for a
small effect in this scene (.claude/skills/lighting-fog-shadows/r3d-pitfalls.md §5), and being screen-space they change when
the camera only turns and miss off-screen occluders. The scene is static, so its occlusion is a
function of the world position.

**Fix (an option, off unless the app sets a volume).** `R3D_SetWorldOcclusion()` uploads a
caller-built 3D texture (GL_R8, trilinear) holding the signed distance from each voxel centre to
the nearest surface; `R3D_ClearWorldOcclusion()` drops it (also in `R3D_Close`). The ambient
pass multiplies the pixel's ambient occlusion by a distance-field AO estimate: 5 fetches along
the normal at 0.15–3.2 m, occlusion = weighted shortfall of the distance against the height,
times an intensity; it fades to 1 at the volume border. It multiplies with SSAO/SSIL if those
stay on. monolith's runtime builds the volume from the boxes on the CPU (`BakeOcclusionVolume`,
default map: 393×208×413 voxels at 0.5 m, 32 MB, ~60 ms per map load) and the game uses it as
`--ao baked` (SSAO + SSIL off, intensity 0.6).

| File | Change |
|---|---|
| `include/r3d/r3d_draw.h` | `R3D_SetWorldOcclusion()`, `R3D_ClearWorldOcclusion()` |
| `src/r3d_draw.c` | volume state + the two functions; uniforms in `pass_deferred_ambient()` |
| `shaders/deferred/ambient.frag` | `WorldOcclusion()`, applied to `orm.x` |
| `src/modules/r3d_shader.[ch]` | sampler slot 19 (`R3D_SHADER_SAMPLER_WORLD_AO`, 3D), uniforms |
| `src/r3d_core.c` | `R3D_Close()` frees the volume |

**Verified.** Without a volume the image is unchanged (27 shots: 0 pixels differ). With
`--ao baked` vs. the default: mean luminance −0.7/255 over 5 views, 11.7% of pixels > 2/255
(darkening along wall feet and in the canyon corners is crisper and also comes from off-screen
geometry; the faint SSIL bounce is gone). Cost of the AO term: ambient pass +0.03 ms; frame
−0.75 ms GPU vs. SSAO + SSIL. `--reload-test` re-bakes and matches a fresh load.
`glslangValidator` passes `ambient.frag`.

**Upstream.** A generic "static AO volume" API; the bake belongs to the app.

```diff
diff --git a/include/r3d/r3d_draw.h b/include/r3d/r3d_draw.h
index f66e24a..b48ede3 100644
--- a/include/r3d/r3d_draw.h
+++ b/include/r3d/r3d_draw.h
@@ -197,4 +197,23 @@ R3DAPI void R3D_ClearFogSunVisibility(void);
 R3DAPI float R3D_GetFogSunVisibilityBakeTime(void);
 
+/**
+ * @brief Sets a baked world-space occlusion volume for the ambient light.
+ *
+ * Local monolith patch 11 (see patches.md). 'distance' is a w x h x d grid (x fastest, then
+ * y, then z) of one byte per voxel: the signed distance from the voxel centre to the nearest
+ * surface (negative inside geometry), decoded as value / 255 * (maxDistance - minDistance) +
+ * minDistance metres. Voxel (i, j, k) is centred at min + (i + 0.5, j + 0.5, k + 0.5) * voxelSize.
+ * The ambient pass then scales the ambient occlusion of every pixel inside the volume by a
+ * distance-field AO estimate (a few trilinear fetches along the normal, 0.15 to 3.2 m out),
+ * times 'intensity' (1 = full); outside it, and near its border, the factor fades to 1.
+ * It works with or without SSAO/SSIL (it multiplies with them). VRAM: one byte per voxel.
+ * The volume stays until the next call or R3D_ClearWorldOcclusion().
+ */
+R3DAPI void R3D_SetWorldOcclusion(const unsigned char *distance, int w, int h, int d, Vector3 min, float voxelSize,
+                                  float minDistance, float maxDistance, float intensity);
+
+/** @brief Drops the world occlusion volume (and frees its texture). */
+R3DAPI void R3D_ClearWorldOcclusion(void);
+
 /**
  * @brief Queues a probe to be rendered for the current frame.
diff --git a/shaders/deferred/ambient.frag b/shaders/deferred/ambient.frag
index 8d44b80..45604c8 100644
--- a/shaders/deferred/ambient.frag
+++ b/shaders/deferred/ambient.frag
@@ -54,4 +54,12 @@ uniform samplerCubeArray uPrefilterTex;
 uniform sampler2D uBrdfLutTex;
 
+// Local patch 11: baked world-space occlusion (R3D_SetWorldOcclusion)
+uniform sampler3D uWorldAoTex;      //< signed distance to the nearest surface, encoded in [0, 1]
+uniform bool uWorldAoEnabled;
+uniform vec3 uWorldAoMin;           //< volume corner (world)
+uniform vec3 uWorldAoInvExtent;     //< 1 / volume size
+uniform vec2 uWorldAoDecode;        //< distance (m) = value * x + y
+uniform float uWorldAoIntensity;
+
 // ================================
 // Helper Includes
@@ -61,4 +69,36 @@ uniform sampler2D uBrdfLutTex;
 #include <wrap/env.glsl>
 
+// ================================
+// World-space occlusion (local patch 11)
+// ================================
+
+// Distance-field ambient occlusion: how far the surface is from other surfaces at a few
+// heights above it along its normal. A point h metres out from a surface with nothing else
+// near is h from every surface; any nearer surface makes it less, and the shortfall is the
+// occlusion. Static (a function of the world position and normal only), so it never
+// changes when the camera turns, and it sees occluders that are off screen.
+float WorldOcclusion(vec3 P, vec3 N)
+{
+    const float H[5] = float[5](0.15, 0.4, 0.9, 1.8, 3.2);
+
+    vec3 uvw = (P - uWorldAoMin) * uWorldAoInvExtent;
+    vec3 edge = min(uvw, 1.0 - uvw);
+    float inside = clamp(min(edge.x, min(edge.y, edge.z)) * 32.0, 0.0, 1.0);
+    if (inside <= 0.0) return 1.0;
+
+    float occ = 0.0, wsum = 0.0, w = 1.0;
+    for (int i = 0; i < 5; i++)
+    {
+        vec3 q = (P + N * H[i] - uWorldAoMin) * uWorldAoInvExtent;
+        float d = texture(uWorldAoTex, q).r * uWorldAoDecode.x + uWorldAoDecode.y;
+        occ += w * clamp((H[i] - d) / H[i], 0.0, 1.0);
+        wsum += w;
+        w *= 0.75;
+    }
+
+    float ao = clamp(1.0 - uWorldAoIntensity * occ / wsum, 0.0, 1.0);
+    return mix(1.0, ao, inside);
+}
+
 // ================================
 // Main Function
@@ -114,4 +154,9 @@ void main()
     }
 
+    if (uWorldAoEnabled)
+    {
+        orm.x *= WorldOcclusion(P, N);
+    }
+
     vec3 diff = vec3(0.0);
     vec3 spec = vec3(0.0);
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 0e17e82..44dda52 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -1448,4 +1448,11 @@ bool r3d_shader_load_deferred_ambient(r3d_shader_custom_t* custom)
     SET_SAMPLER(ambient, uBrdfLutTex, R3D_SHADER_SAMPLER_IBL_BRDF_LUT);
 
+    SET_SAMPLER(ambient, uWorldAoTex, R3D_SHADER_SAMPLER_WORLD_AO);
+    GET_LOCATION(ambient, uWorldAoEnabled);
+    GET_LOCATION(ambient, uWorldAoMin);
+    GET_LOCATION(ambient, uWorldAoInvExtent);
+    GET_LOCATION(ambient, uWorldAoDecode);
+    GET_LOCATION(ambient, uWorldAoIntensity);
+
     return true;
 }
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index 0d55871..e17518a 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -303,4 +303,7 @@ typedef enum {
     R3D_SHADER_SAMPLER_FOG_SUNVOL           = 18,
 
+    // Baked world-space occlusion volume (local patch 11, see patches.md)
+    R3D_SHADER_SAMPLER_WORLD_AO             = 19,
+
     // Buffers
     R3D_SHADER_SAMPLER_BUFFER_SCENE         = 20,
@@ -363,4 +366,5 @@ static const GLenum R3D_MOD_SHADER_SAMPLER_TYPES[R3D_SHADER_SAMPLER_COUNT] =
     [R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX]      = GL_TEXTURE_2D_ARRAY,
     [R3D_SHADER_SAMPLER_FOG_SUNVOL]             = GL_TEXTURE_3D,
+    [R3D_SHADER_SAMPLER_WORLD_AO]               = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_BUFFER_SCENE]           = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_ALBEDO]          = GL_TEXTURE_2D,
@@ -1057,4 +1061,10 @@ typedef struct {
     r3d_shader_uniform_sampler_t uPrefilterTex;
     r3d_shader_uniform_sampler_t uBrdfLutTex;
+    r3d_shader_uniform_sampler_t uWorldAoTex;       //< local patch 11
+    r3d_shader_uniform_int_t uWorldAoEnabled;
+    r3d_shader_uniform_vec3_t uWorldAoMin;
+    r3d_shader_uniform_vec3_t uWorldAoInvExtent;
+    r3d_shader_uniform_vec2_t uWorldAoDecode;
+    r3d_shader_uniform_float_t uWorldAoIntensity;
 } r3d_shader_deferred_ambient_t;
 
diff --git a/src/r3d_core.c b/src/r3d_core.c
index aa9dd04..5b30ff4 100644
--- a/src/r3d_core.c
+++ b/src/r3d_core.c
@@ -8,4 +8,5 @@
 
 #include <r3d/r3d_core.h>
+#include <r3d/r3d_draw.h>     // R3D_ClearWorldOcclusion (local patch 11)
 #include <raymath.h>
 #include <float.h>
@@ -223,4 +224,5 @@ bool R3D_Init(int resWidth, int resHeight)
 void R3D_Close(void)
 {
+    R3D_ClearWorldOcclusion();  // local patch 11
     r3d_stack_destroy(R3D.stack);
     r3d_texture_quit();
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index beb67f7..7e2266b 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -533,4 +558,54 @@ void R3D_PushLightFixedShadow(R3D_Light light, R3D_ShadowMap map, Matrix lightVi
 static float fogSunVolBakeMs;   //< local patch, see pass_scene_fog_sunvol()
 
+// Local patch 11: baked world-space occlusion volume, see R3D_SetWorldOcclusion()
+static struct {
+    GLuint texture;
+    Vector3 min, invExtent;
+    Vector2 decode;         //< distance = value * x + y (value in [0, 1])
+    float intensity;
+} worldAo;
+
+void R3D_SetWorldOcclusion(const unsigned char *distance, int w, int h, int d, Vector3 min, float voxelSize,
+                           float minDistance, float maxDistance, float intensity)
+{
+    if (!distance || w <= 0 || h <= 0 || d <= 0 || voxelSize <= 0.0f || maxDistance <= minDistance)
+    {
+        R3D_TRACELOG(LOG_WARNING, "R3D_SetWorldOcclusion: invalid volume");
+        R3D_ClearWorldOcclusion();
+        return;
+    }
+
+    if (worldAo.texture == 0) glGenTextures(1, &worldAo.texture);
+
+    glBindTexture(GL_TEXTURE_3D, worldAo.texture);
+    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
+    r3d_driver_clear_errors();
+    glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, w, h, d, 0, GL_RED, GL_UNSIGNED_BYTE, distance);
+    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
+    if (r3d_driver_check_error("World occlusion -> texture upload"))
+    {
+        glBindTexture(GL_TEXTURE_3D, 0);
+        R3D_ClearWorldOcclusion();
+        return;
+    }
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
+    glBindTexture(GL_TEXTURE_3D, 0);
+
+    worldAo.min = min;
+    worldAo.invExtent = (Vector3){ 1.0f / (voxelSize * w), 1.0f / (voxelSize * h), 1.0f / (voxelSize * d) };
+    worldAo.decode = (Vector2){ maxDistance - minDistance, minDistance };
+    worldAo.intensity = intensity;
+}
+
+void R3D_ClearWorldOcclusion(void)
+{
+    if (worldAo.texture != 0) glDeleteTextures(1, &worldAo.texture);
+    memset(&worldAo, 0, sizeof(worldAo));
+}
+
 void R3D_BakeFogSunVisibility(R3D_ShadowMap map, Matrix lightViewProj, BoundingBox region, float voxelSize, int subsamples)
 {
@@ -2597,4 +2672,15 @@ void pass_deferred_ambient(r3d_target_t ssaoSource, r3d_target_t ssilSource, r3d
     R3D_SHADER_BIND_SAMPLER(deferred.ambient, uOrmTex, r3d_target_get_level(R3D_TARGET_ORM, 0));
 
+    // Local patch 11: baked world occlusion
+    R3D_SHADER_SET_INT(deferred.ambient, uWorldAoEnabled, worldAo.texture != 0 ? 1 : 0);
+    if (worldAo.texture != 0)
+    {
+        R3D_SHADER_BIND_SAMPLER(deferred.ambient, uWorldAoTex, worldAo.texture);
+        R3D_SHADER_SET_VEC3(deferred.ambient, uWorldAoMin, worldAo.min);
+        R3D_SHADER_SET_VEC3(deferred.ambient, uWorldAoInvExtent, worldAo.invExtent);
+        R3D_SHADER_SET_VEC2(deferred.ambient, uWorldAoDecode, worldAo.decode);
+        R3D_SHADER_SET_FLOAT(deferred.ambient, uWorldAoIntensity, worldAo.intensity);
+    }
+
     R3D_RENDER_SCREEN();
 }
```

## Patch 12: the model importer leaks uthash's table for every model with textures (2026-10-11)

**Symptom.** LeakSanitizer (`tools/leakcheck.sh`, monolith stream M) reported, for every model
file with at least one texture loaded with `R3D_LoadModel*` / `R3D_LoadMaterials*`: a direct
leak of 64 bytes (uthash's `UT_hash_table`) and an indirect one of 512 bytes (its bucket
array), allocated in `r3d_importer_load_texture_cache` (`maps/pine_forest`: 2 files, 128 + 1024
bytes per load). Every hot reload of such a package leaked it again.

**Cause.** `r3d_importer_load_texture_cache` deduplicates the material textures in a uthash
table whose entries live on R3D's scratch stack (`R3D_STACK_SCOPE`), so nothing frees them,
which is right; but `HASH_ADD` also `malloc`s the table header and the buckets, and the
function returned without `HASH_CLEAR`, so those were lost when the scope ended.

**Fix.** `HASH_CLEAR(hh, hashTable)` once the collection loop is done (the table is not used
after it). `HASH_CLEAR` frees only uthash's own table and buckets, never the entries.

**Files.** `src/importer/r3d_importer_texture.c`.

```diff
@@ -480,6 +480,10 @@ r3d_importer_texture_cache_t* r3d_importer_load_texture_cache(
             }
         }
 
+        // The entries live on the scratch stack, but uthash malloc'd its table and buckets:
+        // free those (HASH_CLEAR frees no entries). Local patch 12, see patches.md.
+        HASH_CLEAR(hh, hashTable);
+
         // Parallel texture loading to RAM
         loader_context_t ctx = {
             .importer = importer,
```

**Verification.** `tools/leakcheck.sh`: the `shot-pine-forest` run went from 2 direct + 2
indirect leaks of ours (1152 bytes) to none; every other run unchanged (zero leaks of ours).
Rendering is unaffected (the table is freed after its last use): `--shot` of
`maps/pine_forest` views 1-3 and of `tests/models` pixel-identical with and without the patch.

## Patch 13: volumetric fog density fade by distance from the eye (2026-10-13)

**Symptom.** Not a bug, a missing control. In `maps/monolith`, looking toward the sun across
the open terrace, the sunlit volumetric fog veiled the apartment tower ~100 m away. Thinning the
fog (`scatteringDensity`, `sun.fogEnergy`) also weakened the light shafts in the hall, which the
developer rejected. And the fog stops hard at `volumetricFog.length` (no fade at the end of the
march).

**Change.** Two new `R3D_VolumetricFog` fields, `fadeStart` and `fadeEnd` (default 0 = off).
With `fadeEnd > 0` the fog density is multiplied by `1 - smoothstep(fadeStart, fadeEnd, t)`,
t = distance from the eye along the view ray (never view depth, .claude/skills/lighting-fog-shadows/r3d-pitfalls.md 6):
- `vfog_radiance.frag`: per step the in-scatter and the step's extinction are scaled by the
  fade; the march stops at `fadeEnd` (the density is 0 beyond it). The directional light's
  closed form for unshadowed rays (patch 9) is skipped when fading (the per-step factors vary).
  Without a fade every path runs the unpatched arithmetic.
- `vfog_transmittance.frag`: the optical depth uses the analytic integral of the fade,
  `a + w (u - u^3 + u^4 / 2)` (u = clamped (d - fadeStart) / w, w = fadeEnd - fadeStart,
  a = min(fadeStart, d)), so transmittance and emission thin out the same way.
- `FX_VFog` / `r3d_shader_block_fx_vfog` get the two floats (std140: C struct padded to 80 bytes),
  `r3d_draw.c` uploads them.

**Build note.** R3D's CMake does not track `#include`s of shaders: after changing
`shaders/include/ubo/fx.glsl`, only the shaders whose own file changed were regenerated, and the
others kept the old FxBlock layout (a nearly black image). Touch every shader source
(`find shaders -type f -exec touch {} +`) after changing a shared include.

**monolith side.** `env volumetricFog.fadeStart` / `fadeEnd` (EnvDef keys, so a map using them
also parses against upstream R3D, where they are ignored); `MS_ApplyEnvironment` sets the fields
under `MS_PATCHED_R3D`. `MS_WriteEnvironment` writes them only when a map sets a fade.

**Files.** `include/r3d/r3d_environment.h`, `shaders/include/ubo/fx.glsl`,
`shaders/deferred/vfog_radiance.frag`, `shaders/deferred/vfog_transmittance.frag`,
`src/modules/r3d_shader.h`, `src/r3d_draw.c`.

```diff
diff --git a/include/r3d/r3d_environment.h b/include/r3d/r3d_environment.h
index 466d1e9..9028b74 100644
--- a/include/r3d/r3d_environment.h
+++ b/include/r3d/r3d_environment.h
@@ -115,6 +115,8 @@
             .skyAffect         = 0.5f,                  \
             .length            = 50.0f,                 \
             .stepSize          = 1.0f,                  \
+            .fadeStart         = 0.0f,                  \
+            .fadeEnd           = 0.0f,                  \
             .enabled           = false,                 \
         },                                              \
         .dof = {                                        \
@@ -313,6 +315,8 @@ typedef struct R3D_VolumetricFog {
     float skyAffect;            ///< Fog influence on the skybox [0-1] (default: 0.5)
     float length;               ///< Maximum fog render distance in world units (default: 50.0)
     float stepSize;             ///< Ray-march step size; smaller = higher quality, lower performance (default: 1.0)
+    float fadeStart;            ///< Distance from the eye where the fog starts thinning out (local patch 13; default: 0.0)
+    float fadeEnd;              ///< Distance where it is gone, smoothstep in between; <= 0 disables the fade (local patch 13; default: 0.0)
     bool enabled;               ///< Enables or disables the volumetric fog (default: false)
 } R3D_VolumetricFog;
 
diff --git a/shaders/deferred/vfog_radiance.frag b/shaders/deferred/vfog_radiance.frag
index d18e236..c97c51f 100644
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -151,6 +151,15 @@ float VFog_SunVisibility(vec3 Pws, float fadeDist, mat2 diskRot)
     return VFog_SampleShadowDir(Pws, fadeDist, diskRot);
 }
 
+// Distance fade of the fog density (local patch 13, see patches.md): 1 up to
+// uVFog.fadeStart from the eye, smoothstep down to 0 at uVFog.fadeEnd. Only called when
+// uVFog.fadeEnd > 0; without a fade the march below runs the unpatched arithmetic.
+float VFog_DensityFade(float t)
+{
+    float u = clamp((t - uVFog.fadeStart) / max(uVFog.fadeEnd - uVFog.fadeStart, 1e-3), 0.0, 1.0);
+    return 1.0 - u * u * (3.0 - 2.0 * u);
+}
+
 // Computes the march range [tEnter, tExit] along rayDir (from rayOrigin),
 // clamped to uVFog.maxDistance and to the light's range sphere when applicable.
 // tEnter/tExit are both 0.0 when the ray never enters the light's range
@@ -221,6 +230,12 @@ void main()
     vec3 radiance = vec3(0.0);
     float transmittance = 1.0;
 
+    // Density fade (local patch 13): t = distance of the march position from the eye.
+    // Past fadeEnd the density is 0, so those steps add nothing: stop the march there.
+    bool fadeOn = uVFog.fadeEnd > 0.0;
+    float tStart = tEnter + uVFog.stepSize * jitter;
+    if (fadeOn) rayDist = min(rayDist, uVFog.fadeEnd - tStart);
+
     // Extinction coefficient and per-step transmittance factor (constant along the ray)
     float sigmaT = uVFog.scatteringDensity + uVFog.absortionDensity;
     float transmittanceStep = exp(-sigmaT * uVFog.stepSize);
@@ -247,10 +262,25 @@ void main()
         float phase = PhaseFunction_Schlick(-uLight.direction, fragToCameraNorm);
         vec3 LiDir = uVFog.scatteringDensity * uVFog.scatteringColor.rgb * phase * lightColor;
 
+        // With a density fade (local patch 13) the per-step factors vary: plain loop.
+        if (fadeOn)
+        {
+            for (float l = 0; l < rayDist; l += uVFog.stepSize)
+            {
+                float visibility = hasShadow ? VFog_SunVisibility(marchPos, fragDist, diskRot) : 1.0;
+                float fade = VFog_DensityFade(tStart + l);
+
+                transmittance *= exp(-sigmaT * uVFog.stepSize * fade);
+                radiance += LiDir * (visibility * fade) * transmittance * uVFog.stepSize;
+
+                marchPos += deltaStep;
+            }
+            rayDist = 0.0;
+        }
         // Unshadowed rays (sky, surfaces >= range away): every step adds LiDir times the
         // transmittance so far, a geometric series with a closed form. n = the loop's
         // step count (equal up to float rounding of the accumulated l).
-        if (!hasShadow)
+        else if (!hasShadow)
         {
             float n = ceil(rayDist / uVFog.stepSize);
             float series = (transmittanceStep < 0.99999)
@@ -313,7 +343,13 @@ void main()
         vec3 Li = uVFog.scatteringDensity * uVFog.scatteringColor.rgb * phase * lightColor * visibility;
 
         // Accumulate transmittance then integrate radiance (order matters)
-        transmittance *= transmittanceStep;
+        if (fadeOn)
+        {
+            float fade = VFog_DensityFade(tStart + l);
+            Li *= fade;
+            transmittance *= exp(-sigmaT * uVFog.stepSize * fade);
+        }
+        else transmittance *= transmittanceStep;
         radiance += Li * transmittance * uVFog.stepSize;
 
         marchPos += deltaStep;
diff --git a/shaders/deferred/vfog_transmittance.frag b/shaders/deferred/vfog_transmittance.frag
index 9413740..7a40855 100644
--- a/shaders/deferred/vfog_transmittance.frag
+++ b/shaders/deferred/vfog_transmittance.frag
@@ -50,6 +50,18 @@ void main()
     float sigmaT = uVFog.scatteringDensity + uVFog.absortionDensity;
     float transmittance = exp(-sigmaT * rayDist);
 
+    // Density fade (local patch 13): the density is 1 - smoothstep(fadeStart, fadeEnd, t),
+    // so the optical depth is sigmaT times its integral over [0, rayDist]. With
+    // s(u) = 3u^2 - 2u^3 and w = fadeEnd - fadeStart: int_0^u s = u^3 - u^4 / 2.
+    if (uVFog.fadeEnd > 0.0)
+    {
+        float a = min(uVFog.fadeStart, rayDist);
+        float w = max(uVFog.fadeEnd - uVFog.fadeStart, 1e-3);
+        float u = clamp((rayDist - uVFog.fadeStart) / w, 0.0, 1.0);
+        float depthInt = a + w * (u - (u * u * u - 0.5 * u * u * u * u));
+        transmittance = exp(-sigmaT * depthInt);
+    }
+
     // Emission fills the volume proportionally to extinction
     float extinction = 1.0 - transmittance;
     vec3 emission = uVFog.emissionColor.rgb * (uVFog.emissionEnergy * extinction);
diff --git a/shaders/include/ubo/fx.glsl b/shaders/include/ubo/fx.glsl
index 898f0be..34c2414 100644
--- a/shaders/include/ubo/fx.glsl
+++ b/shaders/include/ubo/fx.glsl
@@ -93,6 +93,8 @@ struct FX_VFog {
     float maxDistance;
     float stepSize;
     bool enabled;
+    float fadeStart;    // local patch 13: density fades out by distance from the eye
+    float fadeEnd;      // <= 0: no fade
 };
 
 struct FX_Dof {
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index e17518a..cf7ee93 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -557,6 +557,9 @@ typedef struct {
         alignas(4) float maxDistance;
         alignas(4) float stepSize;
         alignas(4) int32_t enabled;
+        alignas(4) float fadeStart;     // local patch 13
+        alignas(4) float fadeEnd;
+        uint8_t _pad[8];                // std140: the struct is padded to 16 bytes
     } uVFog;
 
     struct r3d_shader_block_fx_dof {
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index 7e2266b..31314a5 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -1217,6 +1217,8 @@ void upload_fx_block(void)
         block.uVFog.maxDistance       = env->volumetricFog.length;
         block.uVFog.stepSize          = env->volumetricFog.stepSize;
         block.uVFog.enabled           = env->volumetricFog.enabled;
+        block.uVFog.fadeStart         = env->volumetricFog.fadeStart;   // local patch 13
+        block.uVFog.fadeEnd           = env->volumetricFog.fadeEnd;
     }
 
     if (env->dof.mode != R3D_DOF_DISABLED)
```

**Verification.** All embedded shaders that compile standalone pass `glslangValidator`
(the 5 that do not are templates needing surface-shader injection, unchanged). Without a fade
(old and new binary, same map files): `maps/pine_forest` views 1-3, `tests/models` view 1, the
default map's request view, steep view and `--fog-cache` view identical; default map views
1-7: 5 of 7 identical, views 3 and 5 differ in 2 pixels each (max 6/255, shader codegen
rounding). `--dump-scene-diff` identical for all three packages. `tools/leakcheck.sh`: zero
leaks of ours. Both targets and the examples build without warnings. Performance not benchmarked
(with a fade the sun's march stops at fadeEnd instead of `length`, but sky rays lose the patch 9
closed form).

## Patch 14: hard line in the volumetric fog where the ground crosses 75 % of sun.range (2026-10-13)

**Symptom.** In `maps/monolith`, looking down across open ground from ~14 m up (request
`fog-ends-so-instantly-sharply-as-you-can`), the haze over the ground stopped abruptly: the
ground within ~75 m lay under dark, nearly clear air, and everything beyond it under bright,
beige, sunlit fog, with a hard line between them. The canyon exit and the hall openings glowed
the same way.

**Cause.** The fog's sun shadow is faded by `fadeDist` = the distance from the eye to the
*surface behind the march* (upstream: its view depth; patch 4 made it a distance), constant along
the ray. Rays that end on a surface past 0.75 `range` get an unshadowed sun for **every** step,
even the steps a few metres from the eye that lie in deep shadow. So the whole fog column in
front of far ground or sky switches from shadowed to sunlit over 75-100 m of *surface* distance,
which on screen is a few pixels. Noted as an upstream quirk in patch 2.

**Change.** Only in the density-fade path (patch 13, `fadeEnd > 0`; without a fade every path is
unchanged): the shadow of each step is faded by that step's own distance from the eye `t`
(`VFog_SunVisibility(marchPos, t, …)`), steps at `t >= range` skip the lookup (visibility 1), and
the per-ray skip `fragDist >= range` no longer applies (sky and far rays now take shadow lookups
for their steps closer than `range`). Steps closer than `range` lie inside the fade-free area of
monolith's static tiles (patch 7) and of R3D's camera fit, so edgeFade stays 1, as before.

**Files.** `shaders/deferred/vfog_radiance.frag`.

```diff
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -248,7 +248,9 @@
     // VFog_SampleShadowDir fades the shadow out by the distance to the surface behind the
     // march (constant along the ray) and weights it by exactly 0 at fragDist >= range,
     // e.g. on sky pixels. Skip its taps there: same result, no wasted PCF lookups.
-    if (uLight.type == LIGHT_DIR && fragDist >= uLight.range) hasShadow = false;
+    // With a density fade (local patch 14) the shadow fades by each step's own distance
+    // from the eye instead, so the per-step branch below decides.
+    if (uLight.type == LIGHT_DIR && fragDist >= uLight.range && !fadeOn) hasShadow = false;
 
     // Precompute inverses used inside the loop
     float invRange = 1.0 / max(uLight.range, 1e-4);
@@ -265,10 +267,16 @@
         // With a density fade (local patch 13) the per-step factors vary: plain loop.
         if (fadeOn)
         {
+            // Shadow fade by the step's distance from the eye (local patch 14), not by
+            // fragDist: fragDist is constant along the ray, so all fog in front of a surface
+            // past 0.75 range went fully sunlit at once, a hard line across the haze where
+            // the ground crosses that distance. Steps closer than range lie inside the shadow
+            // map's fade-free area (static tiles and camera fit alike), so edgeFade stays 1.
             for (float l = 0; l < rayDist; l += uVFog.stepSize)
             {
-                float visibility = hasShadow ? VFog_SunVisibility(marchPos, fragDist, diskRot) : 1.0;
-                float fade = VFog_DensityFade(tStart + l);
+                float t = tStart + l;
+                float visibility = (hasShadow && t < uLight.range) ? VFog_SunVisibility(marchPos, t, diskRot) : 1.0;
+                float fade = VFog_DensityFade(t);
 
                 transmittance *= exp(-sigmaT * uVFog.stepSize * fade);
                 radiance += LiDir * (visibility * fade) * transmittance * uVFog.stepSize;
```

**Verification.** `glslangValidator` passes on the preprocessed shader. `maps/pine_forest`
(no fade) views 1-3: 0 pixels differ. `maps/monolith`: the request view loses the line (the fog
over near and far ground matches; the edge left there is the real ground shadow of a
megastructure); views 1-7 vs. before: 1 (Canyon) and 2 (Hypostyle hall) lose the false sunlit glow
at the far end (max 62-64/255), 4-6 slightly less beige haze in front of distant shadowed
buildings, 3 and 7 unchanged (max 6/255). Both targets and the examples build without warnings;
`tools/leakcheck.sh`: zero leaks of ours. **Cost** (headless `--bench`, 3 interleaved A/B pairs,
RTX 4050 laptop): vfog radiance 0.504 / 0.433 / 0.529 → 0.763 / 0.852 / 0.860 ms (+0.34 ms,
Tower +0.8 ms, Overview and Terrace +0.5 ms, Canyon +0.01 ms); frame time +0.3-0.4 ms at matching GPU clocks
(8.11 / 8.03 → 8.37 / 8.42 ms; 4.36 → 4.75 ms in the low-clock pair).

## Patch 15: volumetric fog fade-in near the eye (2026-10-13)

**Symptom.** In `maps/monolith` the apartment tower looked washed out when the player stood in
sunlight and normal when they stood in shadow (request "player location changes how apartment
looks"). Shots from a sunlit and a shaded spot on the terrace, both looking at the same tower
windows (toward the sun): mean grey of the tower 95 (sun) vs 64 (shade); with `--off 1` (no
volumetric fog) 74 vs 73.

**Cause.** Not a bug in the march: the fog around a sunlit eye is lit, and looking toward the
sun (anisotropy 0.4) it scatters strongly into the camera, so it veils the whole frame. Fog
limited to 0-15 m from the eye alone gave 98 in the sunlit shot; fog from 12 m or 20 m onward
gave 78 / 72. Patch 13's fade only thins the far end, and thinning the fog everywhere was
rejected (weaker shafts).

**Change.** A new `R3D_VolumetricFog` field `fadeNear` (default 0 = off). With `fadeNear > 0`
the density is also multiplied by `smoothstep(0, fadeNear, t)` (t = distance from the eye):
- `vfog_radiance.frag`: `VFog_DensityFade` multiplies both ramps; `fadeOn` is true when either
  fade is set (so a fade-in alone takes the per-step path, incl. patch 14's per-step shadow
  fade); the march is still cut at `fadeEnd` only when a fade-out is set.
- `vfog_transmittance.frag`: the optical depth loses `n (v - v^3 + v^4 / 2)` (v = clamped
  d / n). Exact while `fadeNear <= fadeStart` (the ramps don't overlap); monolith clamps
  `fadeNear` to `fadeStart` when a fade-out is set. The patch 13 integral is unchanged.
- `FX_VFog` / `r3d_shader_block_fx_vfog` get the float (C padding 8 -> 4 bytes, still 80),
  `r3d_draw.c` uploads it. Touched every shader source before building (patch 13 build note).

**monolith side.** `env volumetricFog.fadeNear` (EnvDef key, range 0-10000, written by
`MS_WriteEnvironment` only when set), applied under `MS_PATCHED_R3D`. `maps/monolith`:
`fadeStart 10 -> 15`, `fadeNear 15`.

**Files.** `include/r3d/r3d_environment.h`, `shaders/include/ubo/fx.glsl`,
`shaders/deferred/vfog_radiance.frag`, `shaders/deferred/vfog_transmittance.frag`,
`src/modules/r3d_shader.h`, `src/r3d_draw.c`.

```diff
--- a/include/r3d/r3d_environment.h
+++ b/include/r3d/r3d_environment.h
@@ -117,6 +117,7 @@
             .stepSize          = 1.0f,                  \
             .fadeStart         = 0.0f,                  \
             .fadeEnd           = 0.0f,                  \
+            .fadeNear          = 0.0f,                  \
             .enabled           = false,                 \
         },                                              \
         .dof = {                                        \
@@ -317,6 +318,7 @@
     float stepSize;             ///< Ray-march step size; smaller = higher quality, lower performance (default: 1.0)
     float fadeStart;            ///< Distance from the eye where the fog starts thinning out (local patch 13; default: 0.0)
     float fadeEnd;              ///< Distance where it is gone, smoothstep in between; <= 0 disables the fade (local patch 13; default: 0.0)
+    float fadeNear;             ///< Density fades in from 0 at the eye to full at this distance (smoothstep); <= 0: off (local patch 15; default: 0.0)
     bool enabled;               ///< Enables or disables the volumetric fog (default: false)
 } R3D_VolumetricFog;
 
--- a/shaders/include/ubo/fx.glsl
+++ b/shaders/include/ubo/fx.glsl
@@ -95,6 +95,7 @@
     bool enabled;
     float fadeStart;    // local patch 13: density fades out by distance from the eye
     float fadeEnd;      // <= 0: no fade
+    float fadeNear;     // local patch 15: density fades in from 0 at the eye; <= 0: none
 };
 
 struct FX_Dof {
--- a/shaders/deferred/vfog_radiance.frag
+++ b/shaders/deferred/vfog_radiance.frag
@@ -152,12 +152,24 @@
 }
 
 // Distance fade of the fog density (local patch 13, see patches.md): 1 up to
-// uVFog.fadeStart from the eye, smoothstep down to 0 at uVFog.fadeEnd. Only called when
-// uVFog.fadeEnd > 0; without a fade the march below runs the unpatched arithmetic.
+// uVFog.fadeStart from the eye, smoothstep down to 0 at uVFog.fadeEnd. Local patch 15:
+// with uVFog.fadeNear > 0 it also fades in, smoothstep from 0 at the eye to 1 at fadeNear,
+// so the fog around the eye (sunlit or not) doesn't veil the whole view. Only called when
+// a fade is set; without one the march below runs the unpatched arithmetic.
 float VFog_DensityFade(float t)
 {
-    float u = clamp((t - uVFog.fadeStart) / max(uVFog.fadeEnd - uVFog.fadeStart, 1e-3), 0.0, 1.0);
-    return 1.0 - u * u * (3.0 - 2.0 * u);
+    float f = 1.0;
+    if (uVFog.fadeEnd > 0.0)
+    {
+        float u = clamp((t - uVFog.fadeStart) / max(uVFog.fadeEnd - uVFog.fadeStart, 1e-3), 0.0, 1.0);
+        f = 1.0 - u * u * (3.0 - 2.0 * u);
+    }
+    if (uVFog.fadeNear > 0.0)
+    {
+        float v = clamp(t / uVFog.fadeNear, 0.0, 1.0);
+        f *= v * v * (3.0 - 2.0 * v);
+    }
+    return f;
 }
 
 // Computes the march range [tEnter, tExit] along rayDir (from rayOrigin),
@@ -232,9 +244,10 @@
 
     // Density fade (local patch 13): t = distance of the march position from the eye.
     // Past fadeEnd the density is 0, so those steps add nothing: stop the march there.
-    bool fadeOn = uVFog.fadeEnd > 0.0;
+    // A near fade-in alone (local patch 15) takes the same per-step path.
+    bool fadeOn = uVFog.fadeEnd > 0.0 || uVFog.fadeNear > 0.0;
     float tStart = tEnter + uVFog.stepSize * jitter;
-    if (fadeOn) rayDist = min(rayDist, uVFog.fadeEnd - tStart);
+    if (uVFog.fadeEnd > 0.0) rayDist = min(rayDist, uVFog.fadeEnd - tStart);
 
     // Extinction coefficient and per-step transmittance factor (constant along the ray)
     float sigmaT = uVFog.scatteringDensity + uVFog.absortionDensity;
--- a/shaders/deferred/vfog_transmittance.frag
+++ b/shaders/deferred/vfog_transmittance.frag
@@ -53,12 +53,25 @@
     // Density fade (local patch 13): the density is 1 - smoothstep(fadeStart, fadeEnd, t),
     // so the optical depth is sigmaT times its integral over [0, rayDist]. With
     // s(u) = 3u^2 - 2u^3 and w = fadeEnd - fadeStart: int_0^u s = u^3 - u^4 / 2.
-    if (uVFog.fadeEnd > 0.0)
+    // Near fade-in (local patch 15): the density is also multiplied by s(t / fadeNear), which
+    // removes n (v - v^3 + v^4 / 2) of it (v = clamped d / n). Exact while fadeNear <=
+    // fadeStart (the two ramps don't overlap); monolith clamps it to that.
+    if (uVFog.fadeEnd > 0.0 || uVFog.fadeNear > 0.0)
     {
-        float a = min(uVFog.fadeStart, rayDist);
-        float w = max(uVFog.fadeEnd - uVFog.fadeStart, 1e-3);
-        float u = clamp((rayDist - uVFog.fadeStart) / w, 0.0, 1.0);
-        float depthInt = a + w * (u - (u * u * u - 0.5 * u * u * u * u));
+        float depthInt = rayDist;
+        if (uVFog.fadeEnd > 0.0)
+        {
+            float a = min(uVFog.fadeStart, rayDist);
+            float w = max(uVFog.fadeEnd - uVFog.fadeStart, 1e-3);
+            float u = clamp((rayDist - uVFog.fadeStart) / w, 0.0, 1.0);
+            depthInt = a + w * (u - (u * u * u - 0.5 * u * u * u * u));
+        }
+        if (uVFog.fadeNear > 0.0)
+        {
+            float n = uVFog.fadeNear;
+            float v = clamp(rayDist / n, 0.0, 1.0);
+            depthInt = max(depthInt - n * (v - (v * v * v - 0.5 * v * v * v * v)), 0.0);
+        }
         transmittance = exp(-sigmaT * depthInt);
     }
 
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -559,7 +559,8 @@
         alignas(4) int32_t enabled;
         alignas(4) float fadeStart;     // local patch 13
         alignas(4) float fadeEnd;
-        uint8_t _pad[8];                // std140: the struct is padded to 16 bytes
+        alignas(4) float fadeNear;      // local patch 15
+        uint8_t _pad[4];                // std140: the struct is padded to 16 bytes
     } uVFog;
 
     struct r3d_shader_block_fx_dof {
@@ -612,6 +613,8 @@
     alignas(4)  float   shadowFar;
     alignas(4)  int32_t shadowLayer;
     alignas(4)  int32_t type;
+    alignas(16) Vector3 clipMin;    // local patch 16
+    alignas(16) Vector3 clipMax;
 } r3d_shader_block_light_t;
 
 typedef struct {
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -1054,6 +1054,8 @@
         data->shadowFar       = light->shadowFar;
         data->shadowLayer     = shadow ? light->shadowLayer : -1;
         data->type            = light->type;
+        data->clipMin         = light->clipMin;
+        data->clipMax         = light->clipMax;
 
         if (++lights.uNumLights == R3D_HINT(R3D_HINT_FORWARD_LIGHT_PER_MESH))
         {
@@ -1219,6 +1221,7 @@
         block.uVFog.enabled           = env->volumetricFog.enabled;
         block.uVFog.fadeStart         = env->volumetricFog.fadeStart;   // local patch 13
         block.uVFog.fadeEnd           = env->volumetricFog.fadeEnd;
+        block.uVFog.fadeNear          = env->volumetricFog.fadeNear;    // local patch 15
     }
 
     if (env->dof.mode != R3D_DOF_DISABLED)
@@ -2632,6 +2635,8 @@
             .shadowFar       = light->shadowFar,
             .shadowLayer     = light->shadowLayer,
             .type            = light->type,
+            .clipMin         = light->clipMin,
+            .clipMax         = light->clipMax,
         };
         r3d_shader_set_uniform_block(R3D_SHADER_BLOCK_LIGHT, &data, true);
 
@@ -2802,6 +2807,8 @@
             .shadowFar       = light->shadowFar,
             .shadowLayer     = light->shadowLayer,
             .type            = light->type,
+            .clipMin         = light->clipMin,
+            .clipMax         = light->clipMax,
         };
         r3d_shader_set_uniform_block(R3D_SHADER_BLOCK_LIGHT, &data, true);
 
```

**Verification.** Without `fadeNear` (old and new binary, same map files): default map views
1-7, the request view and `maps/pine_forest` view 2 pixel-identical (0 pixels differ).
`vfog_radiance`, `vfog_transmittance`, `vfog_compose` pass `glslangValidator` (includes
resolved with `scripts/glsl_processor.py`). With `fadeNear 15` on the default map: tower from
the sunlit spot 95 -> 75, from the shaded spot 64 -> 66 (no fog: 74 / 73); the request's own
view (eye in a narrow sunlit strip) 108 -> 89 vs 64 -> 67 in shade (no fog 77 / 73: the rest
is sunlit fog 15-50 m away). Hall shafts (views 1, 2) unchanged by eye; view 5 (Terrace) mean
120 -> 106. `--dump-boxes` identical. Both targets and the examples build without warnings;
`tools/leakcheck.sh`: zero leaks of ours. Performance not benchmarked (one smoothstep per
march step, on a path the map already ran).

## Patch 16: per-light clip box (unshadowed lights shine through floors) (2026-10-13)

**Symptom.** In `maps/monolith`'s tower every flat has an unshadowed point or spot light (range
5-9 m). The 0.3 m floor slabs don't stop them: the storey below (and the lobby) got warm pools
on the upper walls and floor from the lamps one floor up. Shadow maps for ~290 omni lights would
take ~100 MB each at the default 2048 px cube size.

**Cause.** R3D's point / spot lights reach every surface inside their range sphere; only a
shadow map occludes them.

**Change.** `R3D_Light` gets `bool clip; Vector3 clipMin, clipMax;` (zero-initialised = off, so
existing callers are unchanged). The light only reaches world points inside the box: deferred
lighting returns 0 outside it, the forward pass skips the light, and the volumetric fog march is
cut to the ray's span inside the box. Lights without a clip carry +-1e30 bounds
(`R3D_LIGHT_NO_CLIP`), which no point fails, and the fog skips the slab test for them.
monolith: `light ... clip x0 y0 z0 x1 y1 z1` in map files (`runtime/monolith_scene.c`, under
`MS_PATCHED_R3D`).

Files: `include/r3d/r3d_lighting.h`, `src/modules/r3d_light.h`, `src/modules/r3d_light.c`,
`src/modules/r3d_shader.h`, `src/r3d_draw.c`, `shaders/include/ubo/light.glsl`,
`shaders/deferred/lighting.frag`, `shaders/scene/forward.frag`, `shaders/deferred/vfog_radiance.frag`.

```diff
--- include/r3d/r3d_lighting.h  (struct R3D_Light)
     R3D_LightType type;     ///< Light type (directional/spot/omni)
+    bool clip;              ///< Light only reaches points inside [clipMin, clipMax] (local patch 16)
+    Vector3 clipMin;        ///< World-space clip box minimum corner (when clip is true)
+    Vector3 clipMax;        ///< World-space clip box maximum corner (when clip is true)
 } R3D_Light;
--- src/modules/r3d_light.h  (r3d_light_data_t)
     R3D_LightType type;
+    Vector3 clipMin, clipMax;   // World-space clip box, +-R3D_LIGHT_NO_CLIP without one (local patch 16)
 } r3d_light_data_t;
+
+// Clip box bound of a light without one (local patch 16): every point is inside
+#define R3D_LIGHT_NO_CLIP 1e30f
--- src/modules/r3d_light.c  (r3d_light_push)
+    // Clip box (local patch 16): set on the entry the type's push adds (none when culled)
+    size_t before = R3D_MOD_LIGHT.listLightData->elemCount;
     switch (light->type)
     ...
     }
+
+    if (R3D_MOD_LIGHT.listLightData->elemCount > before)
+    {
+        r3d_light_data_t* data = r3d_light_get((int)before);
+        bool clip = light->clip;
+        data->clipMin = clip ? light->clipMin : (Vector3){ -R3D_LIGHT_NO_CLIP, -R3D_LIGHT_NO_CLIP, -R3D_LIGHT_NO_CLIP };
+        data->clipMax = clip ? light->clipMax : (Vector3){ R3D_LIGHT_NO_CLIP, R3D_LIGHT_NO_CLIP, R3D_LIGHT_NO_CLIP };
+    }
 }
--- src/modules/r3d_shader.h  (r3d_shader_block_light_t; std140: each vec3 on a 16-byte boundary)
     alignas(4)  int32_t type;
+    alignas(16) Vector3 clipMin;    // local patch 16
+    alignas(16) Vector3 clipMax;
 } r3d_shader_block_light_t;
--- shaders/include/ubo/light.glsl  (struct Light)
     int type;
+    vec3 clipMin;           //< world-space clip box (local patch 16); +-1e30 without one
+    vec3 clipMax;
 };
--- src/r3d_draw.c  (forward light array, deferred lighting pass, volumetric fog pass)
+        data->clipMin         = light->clipMin;
+        data->clipMax         = light->clipMax;
 ...
+            .clipMin         = light->clipMin,      (both designated initialisers)
+            .clipMax         = light->clipMax,
--- shaders/deferred/lighting.frag  (after P is reconstructed)
+    if (any(lessThan(P, uLight.clipMin)) || any(greaterThan(P, uLight.clipMax)))
+    {
+        FragRadiance = vec4(0.0);
+        FragSpecular = vec4(0.0);
+        return;
+    }
--- shaders/scene/forward.frag  (light loop)
         Light light = uLights[i];
+        if (any(lessThan(vPosition, light.clipMin)) || any(greaterThan(vPosition, light.clipMax))) continue;
--- shaders/deferred/vfog_radiance.frag  (end of VFog_GetMarchRange)
+    if (uLight.clipMin.x > -1e29)
+    {
+        vec3 invDir = 1.0 / rayDir;
+        vec3 t0 = (uLight.clipMin - rayOrigin) * invDir;
+        vec3 t1 = (uLight.clipMax - rayOrigin) * invDir;
+        vec3 tMin = min(t0, t1), tMax = max(t0, t1);
+        tEnter = max(tEnter, max(max(tMin.x, tMin.y), tMin.z));
+        tExit = min(tExit, min(min(tMax.x, tMax.y), tMax.z));
+        if (tExit <= tEnter) { tEnter = 0.0; tExit = 0.0; }
+    }
```

**Verification.** Without clip boxes, old vs new binary: `maps/pine_forest` views 2 and 3 and
`tests/models` view 1 pixel-identical (0 pixels differ; pine_forest has a shadowed and several
unshadowed point lights). `maps/monolith` with the 288 tower lights clipped to their storey:
the lobby and storey-1 views lose the warm pools from the lamps one floor up, and each storey
stays lit by its own lights (request `2026-10-13_104917_dark-places-gets-lightning-from-up`,
before/after images). `lighting.frag`, `vfog_radiance.frag`, `forward.frag` pass
`glslangValidator` (includes resolved with `scripts/glsl_processor.py -I shaders/include`,
forward.frag with the runtime `MAX_*` defines). Both targets and the examples build without
warnings; `tools/leakcheck.sh`: zero leaks of ours. Performance not benchmarked (one box test
per light pixel; clipped lights still use their full scissor rect).

## Patch 17: draw order depended on heap addresses, so identical runs rendered differently (2026-10-24)

**Symptom.** The same program rendering the same view of `maps/monolith` produced 2-6 slightly
different images over 6-15 runs (1-550 of 1.44 M pixels, up to 34 levels: isolated pixels at
coplanar faces and in accumulated passes), in monolith's `--shot`, in the examples and in an
exported package. Which images appeared also changed with the build and with the length of a
path argument. Maps with few shader materials (`maps/pine_forest`, `tests/models`) were stable.

**Cause.** `sort_fill_state_data` (`src/modules/r3d_render.c`) puts the material's custom shader
*pointer* into the draw sort key (`state->shader = (uintptr_t)material.shader`), right after the
priority. Heap addresses are not reproducible: the GL driver's threads allocate from the same
heap at timing-dependent moments, and a different build changes the allocation sizes. So the
draws of materials with different surface shaders (monolith: one shader instance per map
material, ~100 on the default map) came in a different order on each run, and with them the
winner at equal depths and the order of accumulated results.

**Change.** Every custom shader instance gets a creation serial (`r3d_shader_custom_t.serial`,
1, 2, ... in `r3d_shader_custom_alloc` and `r3d_shader_custom_clone`), and the sort key is the
serial (0 without a shader, as the NULL pointer was). Loading order is deterministic, so the
draw order is. Draws are still grouped by shader exactly as before; only the order between
shader groups is now fixed (creation order) instead of address order.

Files: `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `src/modules/r3d_render.h`,
`src/modules/r3d_render.c`.

```diff
--- src/modules/r3d_shader.h  (r3d_shader_custom_t)
     bool programOwner;
+    uint32_t serial;    // creation order (1, 2, ...): the draw sort key instead of the address (local patch 17)
 } r3d_shader_custom_t;
--- src/modules/r3d_shader.c
+static uint32_t r3d_shader_custom_serial = 0;
 r3d_shader_custom_t* r3d_shader_custom_alloc(void)
     shader->programOwner = true;
+    shader->serial = ++r3d_shader_custom_serial;
 r3d_shader_custom_t* r3d_shader_custom_clone(r3d_shader_custom_t* custom)
     clone->programOwner = false;
+    clone->serial = ++r3d_shader_custom_serial;
--- src/modules/r3d_render.h  (r3d_render_sort_state_t)
-    uintptr_t shader;       ///< Shader program pointer
+    uintptr_t shader;       ///< Custom shader's creation serial, 0 = none (local patch 17; was its pointer)
--- src/modules/r3d_render.c
+#include "./r3d_shader.h"      // r3d_shader_custom_t (shader_sort_key, local patch 17)
+static inline uintptr_t shader_sort_key(const struct R3D_ShaderCustom* shader)
+{
+    return shader ? (uintptr_t)shader->serial : 0;
+}
-        state->shader       = (uintptr_t)call->mesh.material.shader;
+        state->shader       = shader_sort_key(call->mesh.material.shader);
-        state->shader   = (uintptr_t)call->decal.instance.shader;
+        state->shader   = shader_sort_key(call->decal.instance.shader);
```

**Verification.** Determinism: `maps/monolith`, monolith `--shot` of views 3, 4, 7 15 runs each,
`examples/01_minimal` views 1 and 4 15 runs each, `examples/05_entities` 10 runs on each of the
three maps, a standalone program built against an `--export` of the map (its own R3D copy and
prebuilt libraries) views 4 and 7 10 runs each: one image per view every time (before: 2-6). A
sweep of 53 shots (every viewpoint, yaw 0-300 at two heights, `--reload-test`, all three maps)
run twice: identical. Against the build before the patch: `maps/pine_forest` and `tests/models`
pixel-identical (33 shots); `maps/monolith` 6 of 20 shots identical to one pre-patch run, 3 more
equal to an image the pre-patch build produced in some run, the other 11 differ from every
pre-patch image seen by 2-553 pixels (max 34 levels; the pre-patch build differed from itself by
up to 258 pixels / 21 levels): isolated pixels, invisible at 5x zoom. Both targets and the
examples build without warnings; `tools/leakcheck.sh`: zero leaks of ours.

**If R3D changes the sort:** keep every sort key free of addresses (pointers, `uintptr_t` of
heap objects); GL object ids and creation counters are reproducible.

## Patch 18: misspelled visibility enum (2026-10-25)

**Symptom.** The render module's visibility enum was spelled `R3D_RENDER_VISBILITY_*`, and its
comments were vague about what "visible" is relative to.

**Cause.** A typo upstream.

**Change.** Renamed `R3D_RENDER_VISBILITY_UNKNOWN / _FALSE / _TRUE` to
`R3D_RENDER_VISIBILITY_*` (all 15 uses), and reworded the three comments: the state is per
view (camera, shadow map or probe face) and is reset before each view's cull. A rename only:
the values and the generated code are unchanged. When refreshing from upstream, check whether
upstream fixed the spelling; if not, redo the rename with
`sed -i 's/R3D_RENDER_VISBILITY_/R3D_RENDER_VISIBILITY_/g' src/modules/r3d_render.[ch]`.

Files: `src/modules/r3d_render.h`, `src/modules/r3d_render.c`.

```diff
--- src/modules/r3d_render.h  (r3d_render_visibility_enum_t)
-    R3D_RENDER_VISBILITY_UNKNOWN = -1,    //< Visibility has not been evaluated yet
-    R3D_RENDER_VISBILITY_FALSE = 0,       //< Determined to be not visible (culled)
-    R3D_RENDER_VISBILITY_TRUE = 1,        //< Determined to be visible
+    R3D_RENDER_VISIBILITY_UNKNOWN = -1,   //< Not tested yet for the current view
+    R3D_RENDER_VISIBILITY_FALSE = 0,      //< Outside the view (culled)
+    R3D_RENDER_VISIBILITY_TRUE = 1,       //< Inside the view (drawn)
--- src/modules/r3d_render.c  (12 uses)
-R3D_RENDER_VISBILITY_
+R3D_RENDER_VISIBILITY_
```

**Verification.** No `VISBILITY` left in the tree; both targets build without warnings;
`tools/leakcheck.sh`: zero leaks of ours.

## Patch 19: framebuffer switches and clears that change nothing (2026-10-25)

**Symptom.** In the CPU profile of `maps/monolith` (2026-10-25, machine A) `glBindFramebuffer`
cost 0.13 ms per frame (22 binds; NVIDIA validates the FBO on each bind) and `glClearBuffer*`
0.03 ms (30 calls): 15–22% of the frame's CPU time.

**Cause.** (Found with a scratch build that logged every target bind and clear of one frame.)
1. The screen-space passes that depth-test against the depth pyramid (`pass_prepare_downsample`,
   `pass_prepare_ssao`, `pass_prepare_ssil`: 8 binds per frame at ultra) bind with
   `R3D_TARGET_BIND_CLEAR(level, true, ...)` after turning depth writes off and the stencil
   write mask to 0. `glClearBufferfi(GL_DEPTH_STENCIL)` honours both write masks, so those 8
   depth/stencil clears changed nothing.
2. `pass_prepare_pyramid` clears both colour attachments and the depth of each level that it then
   overwrites completely: a full-screen triangle, depth test `ALWAYS` with depth writes on, no
   blending, no `discard` (`shaders/prepare/pyramid.frag` writes both outputs and `gl_FragDepth`).
   2 colour clears and 1 depth clear per level, all overwritten.
3. The fog passes (`pass_deferred_fog`, the transmittance and compose steps of
   `pass_deferred_volumetric_fog`) bind the scene target *without* the depth attachment: another
   FBO than the one `pass_deferred_compose`, `pass_scene_background` and `pass_scene_forward`
   use around them (the scene target *with* depth). So the frame switched compose / background
   → fog → vfog radiance → fog → forward: 2 switches more than needed.

**Change.**
1. `r3d_target_bind_clear` skips the depth/stencil clear when the driver's cached state is known
   to have depth writes off and a zero stencil write mask (`r3d_driver_depth_stencil_writes_off()`,
   new; it returns false while that state is unknown, e.g. right after
   `r3d_driver_invalidate_cache()`, and the clear then happens as before).
2. The pyramid binds with `R3D_TARGET_BIND_LOAD` instead of `R3D_TARGET_BIND_CLEAR`.
3. The fog passes bind `R3D_TARGET_BIND_LOAD(0, true, sceneTarget)`. Their depth test is off,
   so the attached depth buffer is neither tested nor written, and none of them samples the
   hardware depth texture (they read the `R3D_TARGET_DEPTH` colour target), so attaching it
   makes no feedback loop.

Looked at and not done: the frame-start clear binds an 8-attachment FBO (G-buffer, specular,
scene) only to clear it, 1 switch; clearing the G-buffer through the geometry pass's FBO and the
other two where they are first bound would save it, but moves clears across `R3D_End`'s branches
(no visible lights, no opaque draws, the debug output modes) for one bind. The SSIL denoise
ping-pong (4 binds) and the bloom mip chain (10 re-attachments of one FBO) would need FBOs per
level or shared attachments; whether binding a cached FBO per mip is cheaper on NVIDIA than
re-attaching would have to be measured. `glViewport` (34 per frame) is set on every target bind;
caching it would need every other `glViewport` call in R3D (sky, cubemaps, probes, shadows,
blits) to invalidate the cache, for a cheap call.

Files: `src/modules/r3d_driver.h`, `src/modules/r3d_driver.c` (`r3d_driver_depth_stencil_writes_off`),
`src/modules/r3d_target.c` (`r3d_target_bind_clear`), `src/r3d_draw.c` (`pass_prepare_pyramid`,
`pass_deferred_fog`, `pass_deferred_volumetric_fog`).

```diff
--- src/modules/r3d_driver.c
+bool r3d_driver_depth_stencil_writes_off(void)
+{
+    const pipeline_cache_t* pipe = &R3D_MOD_DRIVER.pipeCache;
+    return pipe->depthMask.known && pipe->depthMask.vbool == GL_FALSE
+        && pipe->stencilMask.known && pipe->stencilMask.vbyte == 0;
+}
--- src/modules/r3d_target.c  (r3d_target_bind_clear; now includes "./r3d_driver.h")
-    if (depth)
+    if (depth && !r3d_driver_depth_stencil_writes_off())
     {
         glClearBufferfi(GL_DEPTH_STENCIL, 0, 1.0f, 0);
     }
--- src/r3d_draw.c
 pass_prepare_pyramid:
-        R3D_TARGET_BIND_CLEAR(iDst, true, R3D_TARGET_DEPTH, R3D_TARGET_SELECTOR);
+        R3D_TARGET_BIND_LOAD(iDst, true, R3D_TARGET_DEPTH, R3D_TARGET_SELECTOR);
 pass_deferred_fog, pass_deferred_volumetric_fog (transmittance and compose):
-    R3D_TARGET_BIND_LOAD(0, false, sceneTarget);
+    R3D_TARGET_BIND_LOAD(0, true, sceneTarget);
```

**Verification.** Call counts per frame (a scratch build that wraps R3D's GL calls and counts them; not kept), on every view counted
of the three maps: `glBindFramebuffer` 22 → 20 (`tests/models`: 20 → 18), `glClearBufferfv`
20 → 18 (19 → 17), `glClearBufferfi` 10 → 1; `glFramebufferTexture2D` (10) and `glViewport` (34)
unchanged. The bind log of one frame after the patch: compose, background, fog and vfog
transmittance on one FBO, vfog radiance, then vfog compose and forward on the first again.
Image: 90 files (every viewpoint of `maps/monolith`, `maps/pine_forest` and `tests/models`, yaw sweeps 0–300 at three heights, `--reload-test` both ways, `--off 16`, the steep view, picks, box / scene / entity dumps) against the build before: 0 differ. Builds
without warnings on Linux and MinGW; `tools/leakcheck.sh`: zero leaks of ours.

**Measured** (machine A of `.claude/skills/benchmarking/measurements.md`, `--bench --headless`, default map, 3 interleaved full pairs, on top of the dropped sort cache described there): *CPU until finish* −0.029 ms per frame (−5 %; pairs −0.016 / −0.023 / −0.049), *CPU in R3D_End* −0.026 ms; frame time −0.037 ms (the frame is GPU-bound). With patch 20, without the sort cache, 4 pairs: −0.025 ms *CPU until finish* for both.

**If R3D changes these passes:** a pass that binds with `BIND_CLEAR` and *wants* its depth
cleared must have depth writes on when it binds (as the frame-start clear does); the pyramid may
only stay without a clear while its draw covers every pixel without blending or `discard`; a
fog pass that turns the depth test on or samples `r3d_target_get_depth_buffer()` must go back to
the scene FBO without depth.

## Patch 20: geometry draws re-uploaded unchanged matrices and toggled depth / stencil state (2026-10-25)

**Symptom.** `raster_geometry` (`src/r3d_draw.c`) cost 0.31 ms of CPU per frame on
`maps/monolith` (CPU profile 2026-10-25, machine A), 0.019 ms of it the model-matrix uniform
alone. Counted per frame (view 2): 874 `glUniformMatrix4fv`, 351 `glDepthFunc`, 345
`glStencilFunc`.

**Cause.**
1. `R3D_SHADER__SET_MAT4_IMPL` uploaded every matrix on every call; unlike the scalar and vector
   setters it kept no copy of the last value. Each geometry draw uploads its model and normal
   matrix, and with the depth pre-pass (patch 6) each pre-passed draw comes twice. monolith's map
   geometry is instanced with the identity as group transform, so nearly all of these were the
   same matrix on the same program.
2. The normal matrix (an inverse transpose) was recomputed for every draw from the same transform.
3. In the pre-pass's shading pass (`GEOMETRY_RASTER_EQUAL`) `raster_geometry` first set the
   material's depth state (`LESS`) and stencil state (`ALWAYS`, ...), then overrode the depth
   function with `GL_EQUAL` and the stencil function with the tie-break test: 2 `glDepthFunc`
   and 2 `glStencilFunc` per draw that only flipped the state back and forth.

**Change.**
1. `r3d_shader_uniform_mat4_t` stores the last uploaded matrix; the setter uploads only when the
   new one differs bit for bit (`memcmp`). The cache starts zeroed with the program struct (GL's
   default uniform value is the zero matrix too), the same discipline as the other uniform
   caches; custom shader clones share the program struct and with it the caches. It applies to
   every matrix uniform in R3D (geometry, forward, unlit, decals, shadow depth, probes, sky):
   the uploaded values are unchanged, only repeats are skipped.
2. `raster_geometry` keeps the last transform and its normal matrix and recomputes only when the
   transform changes (a pure function of the transform, so the result is identical).
3. In `GEOMETRY_RASTER_EQUAL` mode only the material's depth range and offset are set, not its
   depth function or its stencil function and operations, which the code that follows sets
   anyway. The GL state at the draw is the same as before.

Looked at and not done: the pre-pass already draws in the shading pass's order, which the
material sort groups by surface shader (one program per shader), so sorting it "by program"
would drop no program switches; a `GL_LESS` pre-pass leaves the minimum depth whatever the order,
and the shading pass's order (the stencil tie-break of patch 6) is untouched. Each pre-passed
material keeps its own program in the pre-pass (patch 6: the same program in both passes keeps
the depths bit-identical). Leaving the material uniforms and textures out of the pre-pass draws
was tried and removed: a custom `vertex()` may read any material value (`COLOR`, `TEXCOORD`,
`EMISSION`, `MATRIX_NORMAL`; `maps/monolith` has surface shaders with vertex code), so they could
only be skipped for the built-in program, and with the uniform caches that saved 0 calls on every
tested view (the pre-passed draws there all use custom shaders; `maps/pine_forest` has no
pre-passed draws).

Files: `src/modules/r3d_shader.h` (`r3d_shader_uniform_mat4_t`, `R3D_SHADER__SET_MAT4_IMPL`,
`#include <string.h>`), `src/r3d_draw.c` (`raster_geometry`).

```diff
--- src/modules/r3d_shader.h
-typedef struct { int loc; } r3d_shader_uniform_mat4_t;
+typedef struct { Matrix val; int loc; } r3d_shader_uniform_mat4_t;
 #define R3D_SHADER__SET_MAT4_IMPL(target, uniform, value)                       \
 do {                                                                            \
-    glUniformMatrix4fv((target)->uniform.loc, 1, GL_TRUE, (float*)&(value));    \
+    const Matrix* r3d__m = &(value);                                            \
+    if (memcmp(&(target)->uniform.val, r3d__m, sizeof(Matrix)) != 0)            \
+    {                                                                           \
+        (target)->uniform.val = *r3d__m;                                        \
+        glUniformMatrix4fv((target)->uniform.loc, 1, GL_TRUE, (const float*)r3d__m); \
+    }                                                                           \
 } while (0)
--- src/r3d_draw.c  (raster_geometry)
-    Matrix matNormal = r3d_matrix_normal(&group->transform);
+    static Matrix normalFor, matNormal;
+    static bool normalKnown = false;
+    if (!normalKnown || memcmp(&normalFor, &group->transform, sizeof(Matrix)) != 0)
+    {
+        matNormal = r3d_matrix_normal(&group->transform);
+        normalFor = group->transform;
+        normalKnown = true;
+    }
     ...
     r3d_driver_set_cull_mode(material->cullMode);
-    r3d_driver_set_depth_state(material->depth);
-    r3d_driver_set_stencil_state(material->stencil);
+    if (mode == GEOMETRY_RASTER_EQUAL)
+    {
+        r3d_driver_set_depth_range(material->depth.rangeNear, material->depth.rangeFar);
+        r3d_driver_set_depth_offset(material->depth.offsetUnits, material->depth.offsetFactor);
+    }
+    else
+    {
+        r3d_driver_set_depth_state(material->depth);
+        r3d_driver_set_stencil_state(material->stencil);
+    }
```

**Verification.** Call counts per frame with a still camera (a scratch build that wraps R3D's GL calls and counts them; not kept):
`glUniformMatrix4fv` 798–1106 → 0 on the `maps/monolith` views counted (1, 2, 3, 7, the steep
view), 370–376 → 0 on `maps/pine_forest`, 28 → 0 on `tests/models` (a moving camera still uploads
the view-dependent ones: the sky's inverse view and projection, and a shadow map's matrices when
it is redrawn); `glDepthFunc` 321–467 → 13 and `glStencilFunc` 315–461 → 7 on `maps/monolith`
(unchanged on the other maps: no pre-passed draws); `glUseProgram`, draws and texture binds
unchanged. Image: the same 90 files against the build before: 0 differ,
and two runs of the patched build: 0 differ. Builds without warnings on Linux and MinGW;
`tools/leakcheck.sh`: zero leaks of ours.

**Measured** (as for patch 19, 3 interleaved full pairs on top of it): *CPU until finish* −0.027 ms per frame (pairs −0.034 / −0.024 / −0.022), *CPU in R3D_End* −0.028 ms. The profile's driver time under the geometry pass (with the runtime's shader aliases, which share one program per shader file): 0.148 → ~0.05 ms per frame.

**If R3D adds a path that sets a matrix uniform with `glUniformMatrix4fv` directly** (outside
`R3D_SHADER__SET_MAT4_IMPL`), or reloads a program without zeroing its struct, the matrix cache
must be reset there, as the other uniform caches would need.

## Patch 21: the omni shadow array reserved four cube layers for one light (2026-10-26)

**Symptom.** The first shadowed point light allocated 192 MiB of shadow maps: four cube layers
(4 × 6 faces × 2048² × 16-bit depth) while it uses one (48 MiB). Every map in `maps/` has one
shadowed point light, so 144 MiB sat unused.

**Cause.** `shadow_array_acquire_layer` grows an array by `arr->growth` layers when its free
list is empty, and upstream sets `SHADOW_OMNI_LAYER_GROWTH` to 4. For a 2D array (spot) a
layer is one face; for the cube array a layer is six, so the same growth costs six times as
much.

**Change.** Omni growth 4 → 1. Each further shadowed point light now adds one cube layer
(48 MiB at the default 2048) with one `shadow_array_expand` (new texture, copy of the existing
layers, old texture deleted). Monolith acquires all shadow layers at load before anything is
drawn, so the extra expansions happen once per load. A hot reload acquires the new map's layers
before the old map frees its own (`runtime/monolith_scene.c`, the swap at the end of `LoadBytes`),
so after a reload the array holds old + new layers (2 cubes, 96 MiB, for one light) and keeps
that size: arrays never shrink. That is still half of what one light cost before. DIR (growth 2,
used by the two sun tiles) and spot (growth 4, 8 MiB per layer) are unchanged.

Files: `src/modules/r3d_light.c`.

```diff
--- src/modules/r3d_light.c  (constants)
-#define SHADOW_OMNI_LAYER_GROWTH    4
+#define SHADOW_OMNI_LAYER_GROWTH    1   // local patch: one cube layer is 6 faces (48 MiB at 2048), so grow by one
```

**Verification.** Every map in `maps/` against the build before the change: all viewpoints,
`--reload-test` (which takes the expansion path: 1 → 2 cube layers), the yaw sweeps and steep
view from `maps/monolith/MAP.md`, and four yaws next to each map's shadowed point light:
43 files, 0 differ; `--dump-boxes` identical. Linux builds without warnings (the MinGW build was
not run: no cross compiler on that machine); `tools/leakcheck.sh`: zero leaks of ours. VRAM
figures are from the formats and sizes in the code, not measured.

## Patch 22: clip-boxed lights were culled and scissored by their whole sphere (2026-10-26)

**Symptom.** On an Intel HD Graphics 5500 (machine C of `.claude/skills/benchmarking/measurements.md`) the default map ran at ~5 fps looking at the tower from the terrace: the deferred lights pass took ~95 ms of a ~185 ms frame. The ~290 unshadowed flat lights (patch 16 clip boxes, one storey each) cost ~10 ns per pixel of their scissor rects, and those rects added up to ~4.7 screens.

**Cause.** `light_omni_push` / `light_spot_push` cull a light by its range sphere and set the scissor rect to the sphere's projection. The clip box (patch 16) was only tested in the shaders, so every pixel of a 14–16 m sphere's rect ran the lighting shader, although a storey's box is 4 m tall and the shader returns 0 outside it.

**Change.** After the clip box is set on a pushed point or spot light, `light_clip_bounds` intersects the sphere's AABB with the clip box, drops the light when that box is empty or outside the view frustum, and narrows the rect to the box's projected corners (intersected with the sphere's rect, padded by 0.01 NDC because `r3d_light_screen_rect` truncates; unchanged when a corner is behind the camera). The box is kept on the light data (`bounds`, `hasBounds`) for patch 23. Lights without a clip box and directional lights are untouched. The image can't change: outside the box and beyond `range` the deferred lighting, the forward pass and the fog march all give 0 (`r3d-pitfalls.md` notes it).

Files: `src/modules/r3d_light.c`, `src/modules/r3d_light.h`.

```diff
--- src/modules/r3d_light.h  (r3d_light_data_t)
     Vector3 clipMin, clipMax;   // World-space clip box, +-R3D_LIGHT_NO_CLIP without one (local patch 16)
+    BoundingBox bounds;         // Volume inside the clip box, if hasBounds (local patch 22)
+    bool hasBounds;
--- src/modules/r3d_light.c  (new, before r3d_light_push)
+static bool light_clip_bounds(r3d_light_data_t* data)
+{
+    // box = sphere AABB ∩ clip box; false if empty or outside R3D.viewState.frustum
+    // project its 8 corners with R3D.viewState.viewProj (keep the sphere rect if a corner has w <= 1e-4)
+    // minNdc/maxNdc = sphere rect ∩ (corner rect ± 0.01); false if that is empty
+}
--- src/modules/r3d_light.c  (r3d_light_push, after the clip box is set)
+        if (clip && light->type != R3D_LIGHT_DIR && !light_clip_bounds(data))
+        {
+            r3d_light_data_t culled;
+            R3D_LIST_POP(R3D_MOD_LIGHT.listLightData, &culled);
+        }
```

**Verification.** `maps/monolith`, `maps/pine_forest` and `tests/models` against the build before the change: every viewpoint, yaw sweeps (0–300°, pitch 0 and 25) from five positions around and inside the tower (terrace, beside it, inside a storey-1 flat, the lobby, high on the facade), a pine_forest yaw and `--reload-test`: 76 shots, 0 differ. Measured with patch 23 below.

## Patch 23: lights behind walls ran the lighting shader on the wall's pixels (2026-10-26)

**Symptom.** With patch 22 the terrace view of the tower still spent ~63 ms in the lights pass on machine C: from outside, most pixels of a storey light's rect are the facade in front of the room, which the shader rejects only after reading the G-buffer and writing zeros through the additive blend.

**Cause.** `pass_deferred_lights` draws every light as a full-screen quad with depth test `GL_GREATER` against the far plane: it only rejects the sky, not surfaces in front of the light's volume.

**Change.** When the camera is outside a light's patch-22 box (by more than 4 × the near plane, so the near plane can't clip its faces), `light_volume_mark` draws the box (the cube shape, `CUBEMAP_VERT` + `COLOR_FRAG`, new program `deferred.lightVolume`) with both faces, no colour writes and depth test `GL_LEQUAL`, setting stencil bit `GEOMETRY_PREPASS_STENCIL_BIT` (0x80, which the prepass leaves 0 between passes) where a face is not behind the scene: exactly the pixels whose surface is behind the box's front faces. The light's quad then runs with stencil `GL_EQUAL 0x80` and ops `KEEP / ZERO / ZERO` (write mask 0x80), so it shades only those pixels and clears the bit for the next light. Occluded pixels never start the lighting shader (early stencil). The box grows by 5 cm + 0.2 % of its distance so depth precision can't reject a surface lying on a face; the shader still decides exactly. Other lights draw as before (stencil off). The stencil write mask is restored after the pass (new `r3d_driver_get_stencil_mask`). Limitation: a material whose stencil `ref` sets bit 0x80 loses that bit under such a light's box (monolith's materials don't use stencil; the prepass already skips those materials).

Files: `src/r3d_draw.c`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_driver.c`, `src/modules/r3d_driver.h`.

```diff
--- src/r3d_draw.c  (new, before pass_deferred_lights)
+#define LIGHT_VOLUME_BIT GEOMETRY_PREPASS_STENCIL_BIT
+static bool light_volume_mark(const r3d_light_data_t* light)
+{
+    // false without bounds or when the camera is within 4 near planes of the grown box
+    // deferred.lightVolume: uMatProj = proj, uMatView = scale(size) * translate(center) * view
+    // colour mask off; stencil ALWAYS ref/mask 0x80, ops KEEP/KEEP/REPLACE; depth LEQUAL; R3D_RENDER_CUBE()
+    // colour mask on; depth GREATER; stencil EQUAL 0x80, ops KEEP/ZERO/ZERO; back to deferred.lighting
+}
--- src/r3d_draw.c  (pass_deferred_lights)
+    uint8_t stencilMask;
+    bool stencilMaskKnown = r3d_driver_get_stencil_mask(&stencilMask);
 ...
-        // Accumulate this light!
+        // Accumulate this light! (only where its box marked the stencil, local patch 23)
+        if (!light_volume_mark(light)) r3d_driver_disable(GL_STENCIL_TEST);
         R3D_RENDER_SCREEN();
     }
+    r3d_driver_disable(GL_STENCIL_TEST);
+    if (stencilMaskKnown) r3d_driver_set_stencil_mask(stencilMask);
+    else r3d_driver_set_stencil_mask(0xFF);
--- src/modules/r3d_shader.h / .c
+typedef struct { GLuint id; r3d_shader_uniform_mat4_t uMatProj, uMatView; } r3d_shader_deferred_light_volume_t;
+// deferred.lightVolume: struct member, loader-table entry, r3d_shader_load_deferred_light_volume
+// (LOAD_SHADER(lightVolume, CUBEMAP_VERT, COLOR_FRAG), uMatProj, uMatView), UNLOAD_SHADER in r3d_shader_quit
--- src/modules/r3d_driver.h / .c
+bool r3d_driver_get_stencil_mask(uint8_t* mask);   // cached write mask; false when unknown
```

**Verification.** The 76 shots of patch 22 with both patches: 0 differ (the terrace and beside-the-tower views show lit flats through the windows, so the masked path runs; inside a flat it falls back). Linux build and `examples/build.sh` (+ `test`) without warnings; the MinGW build was not run (no cross compiler on machine C). `tools/leakcheck.sh`: zero leaks of ours in all 67 runs (`export-default` / `export-models` exit 1 before and after these patches: `runtime/export/` is missing from the checkout, see `.gitignore`'s `export/`).

**Measured** (machine C, `--bench --headless`, the developer's settings file, a copy of `maps/monolith` with only the Terrace and Tower viewpoints, 100 frames, 3 interleaved rounds of base / patch 22 / patches 22 + 23; medians, paired differences agree within a few ms):

| ms | base | + patch 22 | + patch 23 |
|---|---|---|---|
| lights, still, Terrace | 97.8 | 64.2 | 13.2 |
| lights, still, Tower | 55.9 | 27.1 | 10.1 |
| frame, still, Terrace | 204.9 | 169.1 | 117.8 |
| frame, still, Tower | 150.7 | 120.6 | 104.5 |
| lights, spinning, Terrace / Tower | 44.3 / 27.2 | | 7.8 / 6.6 |
| frame, spinning, Terrace / Tower | 129.0 / 107.1 | | 92.7 / 86.5 |
| CPU until finish, still | 16.1 | 14.8 | 26.6 |

The cost: patch 23 adds ~10 ms of CPU per still frame on machine C (~4 ms spinning) for ~130 extra draws, two program switches and stencil state changes per marked light; the frame stays GPU-bound there. With the tower's lights removed the lights pass is ~5–6 ms, so little is left to gain on the GPU side.

## Patch 24: three full-screen blends for the fogs and a depth copy nobody reads (2026-10-27)

**Symptom.** On an integrated GPU (machine C of `.claude/skills/benchmarking/measurements.md`: HD Graphics 5500, single-channel DDR3) the post-lighting chain is bandwidth-bound: each full-screen pass costs its bytes per pixel at ~10–12 GB/s. Distance fog, vfog transmittance and vfog composition were three passes of ~3.4 ms each at 1920 × 1006, each a read + write of the RGBA16F scene; the FXAA pass that writes the final target (patch 10) also copied the scene depth there, ~1.9 ms with the HiZ resolve the depth texture needs, in frames where nothing reads it.

**Cause.** `pass_deferred_fog`, the transmittance and the composition of `pass_deferred_volumetric_fog` each blend into the scene, one after the other, with nothing in between. `pass_post_fxaa_to_screen` always writes `gl_FragDepth`, like the copy blit it replaced, for applications that draw depth-tested content over the frame afterwards.

**Change.**
1. With the volumetric fog on, `vfog_compose.frag` computes all three terms (the code of `fog.frag` and `vfog_transmittance.frag`, unchanged, plus the upsampled radiance) and blends once with dual-source blending (GL 3.3 core): `FragColor = (fogColor f T + emission + radiance, f)`, `FragFactor = ((1 - f) T, 1 - f)`, blend `GL_ONE, GL_SRC1_COLOR` / `GL_ONE, GL_SRC1_ALPHA`, which is the three blends' result (alpha `f + a (1 - f)` as the fog blend gave). The radiance march now runs before it. Without volumetric fog the distance fog pass runs as before. `vfog_transmittance.frag` and the profiler slot "vfog transmit" are unused; the composition is reported as "fog + vfog compose" (and "fog" reads 0 with the volumetric fog on).
2. `R3D_SetOutputDepth(bool)` / `R3D_GetOutputDepth()` (default true: as before). With false, `pass_post_fxaa_to_screen` disables the depth test, binds the blank texture instead of the depth buffer and `fxaa.frag` (`uWriteDepth`) reads no depth. Only that path honours it; the blit paths still copy depth. monolith passes false when no overlay is drawn over the frame (walk mode, `--bench`, `--shot` without `--shot-hud`), true for the frame-reuse cache and request images.

Files: `shaders/deferred/vfog_compose.frag`, `shaders/post/fxaa.frag`, `src/r3d_draw.c`, `src/r3d_core.c`, `src/r3d_core_state.h`, `include/r3d/r3d_core.h`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`; monolith: `src/main.c` (`DrawScene(…, depth)`).

```diff
--- src/r3d_draw.c  (R3D_End)
-    if (R3D.environment.fog.mode != R3D_FOG_DISABLED) PROF_PASS(R3D_PROFILER_FOG, pass_deferred_fog(sceneTarget));
-    if (R3D.environment.volumetricFog.enabled) pass_deferred_volumetric_fog(sceneTarget);
+    if (R3D.environment.volumetricFog.enabled) pass_deferred_volumetric_fog(sceneTarget);
+    else if (R3D.environment.fog.mode != R3D_FOG_DISABLED) PROF_PASS(R3D_PROFILER_FOG, pass_deferred_fog(sceneTarget));
--- src/r3d_draw.c  (pass_deferred_volumetric_fog)
-    /* --- Apply transmittance --- */  (blend ONE, SRC_ALPHA / ZERO, ONE; deferred.vfogTransmittance; R3D_RENDER_SCREEN)
 ...
-    r3d_driver_set_blend_func_separate(GL_FUNC_ADD, GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
+    r3d_driver_set_blend_func_separate(GL_FUNC_ADD, GL_ONE, GL_SRC1_COLOR, GL_ONE, GL_SRC1_ALPHA);
--- src/r3d_draw.c  (pass_post_fxaa_to_screen)
+    if (R3D.outputDepth) { depth test on, ALWAYS, mask on } else { depth test off }
+    uDepthTex = R3D.outputDepth ? depth buffer : R3D_TEXTURE_BLANK;  uWriteDepth = R3D.outputDepth
--- src/r3d_draw.c  (PROF_PASS_NAMES)
-    [R3D_PROFILER_VFOG_COMPOSE]       = "vfog upsample",
+    [R3D_PROFILER_VFOG_COMPOSE]       = "fog + vfog compose",
--- shaders/deferred/vfog_compose.frag
+    // fog factor f (fog.frag), transmittance T and emission (vfog_transmittance.frag), radiance (as before)
+    layout(location = 0, index = 0) out vec4 FragColor;   layout(location = 0, index = 1) out vec4 FragFactor;
--- shaders/post/fxaa.frag
-    gl_FragDepth = texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r;
+    gl_FragDepth = uWriteDepth ? texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r : gl_FragCoord.z;
--- src/modules/r3d_shader.[ch]
+    vfogCompose: SET_UNIFORM_BUFFER ViewBlock, FxBlock;  fxaa: uWriteDepth (GET_LOCATION)
--- src/r3d_core.c / r3d_core_state.h / include/r3d/r3d_core.h
+    bool outputDepth (true in R3D_Init); R3D_GetOutputDepth / R3D_SetOutputDepth
```

**Verification.** Not pixel-identical (1, rounding level): the three blends rounded the scene to half floats in between, the fused one doesn't. Shots of every viewpoint of both maps against the build before (machine C): 5.2–8.5 % of the pixels differ, all but 11–266 per image by 1/255, the rest by up to 29/255 where FXAA's edge test flips on a single bright pixel. With the volumetric fog off (`--off 1`, distance fog only): 0 pixels differ, which also shows that 2 leaves the colour alone (that shot runs without the depth copy). `--shot-hud --select` draws the depth-tested selection overlay as before. Linux build and `examples/build.sh` (+ `test`) without warnings; MinGW not run (no cross compiler on machine C). `tools/leakcheck.sh`: zero leaks of ours in all 70 runs (`export-default` / `export-models` exit 1 before and after, `runtime/export/` missing from the checkout). `glslangValidator` is not installed on machine C: the shaders were checked by Mesa's compiler only.

**Measured.** Machine C (HD Graphics 5500, Mesa 25.0.7 iris, i5-5300U; the developer's settings file: FXAA, volumetric and distance fog on), `--bench --headless`, 1920 × 1006, 150 frames per view (screening runs), the build before vs this one. Balanced order with a cool-down below 70 °C before every run (after, before, before, after; reports `benchmark/2026-10-27_235953`, `2026-10-28_000244`, `_000545`, `_000834`):

| ms, all views | before (2 runs) | after (2 runs) | change |
|---|---|---|---|
| fog + vfog transmit + vfog upsample | 10.60 / 10.78 | — | |
| fog + vfog compose (fused) | — | 4.91 / 4.76 | **−5.9** |
| FXAA (to the target) | 5.50 / 5.55 | 2.46 / 2.34 | **−3.1** |
| other passes (same code) | | | within ±0.5, except vfog radiance (GPU clock, see below) |
| GPU total | 66.66 / 68.98 | 57.61 / 56.78 | −10.6 |
| frame | 75.40 / 79.33 | 66.57 / 67.71 | **−10.2 (−13%), 13.0 → 14.9 fps** |

The two changed passes save ~9 ms; the rest of the GPU total's −10.6 is the GPU clock (750 MHz median in the "after" runs, 600–650 in the "before" runs, which moves the ALU-bound vfog radiance by ~0.7 ms; the bandwidth-bound passes don't move). A first run of 3 interleaved pairs with the cool-down only before each pair put every "after" run on a hotter chip (CPU throttled from 2.29 to 1.1 GHz, CPU in `R3D_End` +3 ms), frame −8.2 / −4.5 / −4.9 ms with GPU total −11.1 / −8.5 / −8.3: interleave with a cool-down before every run on this machine. With the volumetric fog off (2 alone, 60 frames): FXAA 5.43 → 2.49 ms. At the developer's window size (1366 × 768, 54 % of the pixels) expect about half.

## Patch 25: the sun is a full-screen light pass of its own (2026-10-28)

**Symptom.** On machine C (`.claude/skills/benchmarking/measurements.md`, "Full-screen pass chain on an integrated GPU") the sun's draw in the lights pass costs 5.7 of the pass's 8.1 ms at 1920 × 1006. It reads the G-buffer (depth, normal, albedo, ORM) and blends into RADIANCE and SPECULAR, and the ambient pass right after reads the same G-buffer and blends into the same two targets: on a bandwidth-bound GPU the second read and the extra read-modify-write of two RGBA16F targets are most of the sun's cost.

**Cause.** `pass_deferred_lights` draws every visible light, the directional ones as a full-screen quad, before `pass_deferred_ambient`; both add into the same targets with nothing in between.

**Change.** The first visible directional light ("the sun", `deferred_sun()`) is lit in the ambient pass: `ambient.frag` gets `lighting.frag`'s directional path unchanged (`SunLight`: clip box, `NoL <= 0` early out, its own `NoV`, `L_Diffuse` / `L_Specular`, computed from the ORM before the ambient occlusion terms change `orm.x`) and adds it to its outputs; `pass_deferred_lights` skips that light. Its shadow lookup (`SunShadow`) is `L_SampleShadowDir` with the min/max-tile shortcut of `vfog_radiance.frag` (patch 3): where all 8 PCF taps must return exactly 1 or 0 they are skipped. Other directional lights stay in the lights pass. The light uniform block is filled by one helper now (`upload_light_block`, used by the lights pass, the fog march and the ambient pass).

Files: `shaders/deferred/ambient.frag`, `src/r3d_draw.c`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`.

```diff
--- src/r3d_draw.c
+static void upload_light_block(const r3d_light_data_t* light);   // the r3d_shader_block_light_t fill, was inline twice
+static const r3d_light_data_t* deferred_sun(void);               // first visible R3D_LIGHT_DIR, or NULL
 (pass_deferred_lights)
+    const r3d_light_data_t* sun = deferred_sun();
     R3D_LIGHT_FOR_EACH_VISIBLE(light)
     {
+        if (light == sun) continue;   // lit by the ambient pass (local patch 25)
 (pass_deferred_ambient, before R3D_RENDER_SCREEN)
+    uSunEnabled = sun != NULL; if (sun) { upload_light_block(sun); uSunMinMax = minmax map != 0; bind uShadowDirMinMaxTex }
--- shaders/deferred/ambient.frag
+uniform sampler2DArrayShadow uShadowDirTex; (+ spot / omni for wrap/light.glsl); uniform sampler2DArray uShadowDirMinMaxTex;
+uniform bool uSunEnabled, uSunMinMax;   #include <wrap/light.glsl>
+float SunShadow(...)  // L_SampleShadowDir + min/max shortcut
+void SunLight(...)    // lighting.frag, LIGHT_DIR path
+    if (uSunEnabled) SunLight(P, N, albedo, orm, sunDiff, sunSpec);   // before the AO changes orm
-    FragRadiance = vec4(diff + io.rgb, 1.0);  FragSpecular = vec4(spec, 1.0);
+    FragRadiance = vec4(diff + io.rgb + sunDiff, 1.0);  FragSpecular = vec4(spec + sunSpec, 1.0);
--- src/modules/r3d_shader.[ch]
+    ambient: LightBlock, uShadowDirTex / uShadowSpotTex / uShadowOmniTex / uShadowDirMinMaxTex, uSunEnabled, uSunMinMax
```

**Verification.** Not pixel-identical (rounding level): the sun is added to the ambient term in float and blended once, instead of being blended into the half-float targets on its own. Shots of every viewpoint of both maps against patch 24 (machine C): 0.007–3.8 % of the pixels differ, all but 0–101 per image by 1/255, the rest by up to 12/255 (FXAA edges). With the sun off (`--off 6`): 0 differ. The min/max shortcut alone is exact: a scratch build with it disabled against this one, 4 views of both maps, 0 pixels differ. Linux build and `examples/build.sh` (+ `test`) without warnings; MinGW not run (no cross compiler on machine C); `tools/leakcheck.sh`: zero leaks of ours in all 70 runs (`export-default` / `export-models` exit 1 as before, `runtime/export/` missing from the checkout). `glslangValidator` is not installed on machine C: checked by Mesa's compiler only.

**Measured.** Machine C (HD Graphics 5500, Mesa 25.0.7 iris, i5-5300U; the developer's settings file), `--bench --headless`, 1920 × 1006, 150 frames per view (screening runs), patch 24 vs patch 25, balanced order with a cool-down below 70 °C before every run (after, before, before, after; reports `benchmark/2026-10-28_004035`, `_004325`, `_004609`, `_004848`; GPU 750 MHz median and CPU 2.29 GHz in all four):

| ms, all views | patch 24 (2 runs) | patch 25 (2 runs) | change |
|---|---|---|---|
| lights | 7.91 / 7.79 | 1.65 / 1.73 | −6.16 |
| ambient | 6.62 / 6.62 | 9.22 / 9.26 | +2.62 |
| GPU total | 56.93 / 56.50 | 53.12 / 53.36 | −3.48 |
| frame | 67.71 / 67.15 | 64.04 / 64.45 | **−3.19 (−4.7%), 14.8 → 15.6 fps** |

The other passes moved by less than 0.05 ms. The sun's own work (BRDF, PCF) costs ~2.6 ms inside the ambient pass, against the 6.2 ms its separate pass took; the views where few pixels face the sun gain least (Terrace: lights 8.4 → 4.0, ambient 4.2 → 6.2). At the developer's window (1366 × 768) expect about half.

## Patch 26: the compose pass re-reads what the ambient pass just wrote (2026-10-28)

**Symptom.** On machine C the ambient pass (with patch 25) costs 9.1 ms, of which ~5.2 ms is its G-buffer read and its two RGBA16F writes (measured by switching its parts off, `measurements.md`), and the compose pass right after (5.3 ms) reads those two targets back, with albedo and ORM again, only to add them into the scene.

**Cause.** `pass_deferred_ambient` adds into RADIANCE / SPECULAR so that SSR (`pass_prepare_ssr`) can read the lit radiance before `pass_deferred_compose` mixes the reflection in; without SSR the two passes are one sum split in two.

**Change.** Without SSR, and with the scene as output (the debug outputs show RADIANCE / SPECULAR themselves), `pass_deferred_ambient` gets the scene as `composeTarget`: it binds the scene (with the depth, depth test `GL_GREATER`, no blending, stencil write mask 0, as compose did), reads RADIANCE and SPECULAR (emission and the lights pass) and writes `(radiance + ambient diffuse) + (specular + ambient specular)`, which is `compose.frag`'s output when its SSR texture is the blank one (alpha 0: the mix returns the specular). `pass_deferred_compose` is then skipped; the profiler's "compose" row reads 0 and "ambient" holds both. With SSR on, both passes run as before.

Files: `shaders/deferred/ambient.frag`, `src/r3d_draw.c`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`.

```diff
--- src/r3d_draw.c  (R3D_End)
-        PROF_PASS(R3D_PROFILER_AMBIENT, pass_deferred_ambient(ssaoSource, ssilSource, ssgiSource));
+        bool fuseCompose = !ssr && R3D.outputMode == R3D_OUTPUT_SCENE;
+        PROF_PASS(R3D_PROFILER_AMBIENT, pass_deferred_ambient(ssaoSource, ssilSource, ssgiSource,
+                                                              fuseCompose ? sceneTarget : R3D_TARGET_INVALID));
         if (ssr) PROF_PASS(R3D_PROFILER_SSR, ssrSource = pass_prepare_ssr());
-        PROF_PASS(R3D_PROFILER_COMPOSE, pass_deferred_compose(sceneTarget, ssrSource));
+        if (!fuseCompose) PROF_PASS(R3D_PROFILER_COMPOSE, pass_deferred_compose(sceneTarget, ssrSource));
--- src/r3d_draw.c  (pass_deferred_ambient(…, r3d_target_t composeTarget))
+    compose: blend off, stencil mask 0, R3D_TARGET_BIND_LOAD(0, true, composeTarget), bind uRadianceTex / uSpecularTex
+    else:    blend ONE, ONE into RADIANCE + SPECULAR (as before);  uCompose = compose
--- shaders/deferred/ambient.frag
+uniform sampler2D uRadianceTex, uSpecularTex; uniform bool uCompose;
+    if (uCompose) FragRadiance = vec4((texelFetch(uRadianceTex) + outDiff) + (texelFetch(uSpecularTex) + outSpec), 1.0);
+    else { FragRadiance = vec4(outDiff, 1.0); FragSpecular = vec4(outSpec, 1.0); }
--- src/modules/r3d_shader.[ch]
+    ambient: uRadianceTex (BUFFER_RADIANCE), uSpecularTex (BUFFER_SPECULAR), uCompose
```

**Verification.** Not pixel-identical (rounding level): the ambient terms no longer go through the half-float targets before the sum. Shots of every viewpoint of both maps against patch 25 (machine C): 0.3–5.3 % of the pixels differ, all but 0–140 per image by 1/255, the rest by up to 12/255 (FXAA edges); with `ao = full` (SSAO + SSIL into the fused pass) the same (3.7 / 1.8 %, max 13). With `ssr = on` (the old two passes): 0 pixels differ. `--shot-hud --select` draws the overlay as before (the only large difference is the fps number). Linux build and `examples/build.sh` (+ `test`) without warnings; MinGW not run (no cross compiler on machine C); `tools/leakcheck.sh`: zero leaks of ours in all 70 runs (`export-default` / `export-models` exit 1 as before, `runtime/export/` missing from the checkout). `glslangValidator` is not installed on machine C: checked by Mesa's compiler only.

**Measured.** Machine C (HD Graphics 5500, Mesa 25.0.7 iris, i5-5300U; the developer's settings file, SSR off), `--bench --headless`, 1920 × 1006, 150 frames per view (screening runs), patch 25 vs patch 26, balanced order with a cool-down below 70 °C before every run (after, before, before, after; reports `benchmark/2026-10-28_012306`, `_012542`, `_012818`, `_013050`; GPU 750–800 MHz median and CPU 2.29 GHz in all four):

| ms, all views | patch 25 (2 runs) | patch 26 (2 runs) | change |
|---|---|---|---|
| ambient | 9.33 / 9.29 | 11.24 / 11.32 | +1.97 |
| compose | 5.30 / 5.36 | — | −5.33 |
| GPU total | 53.86 / 54.00 | 50.32 / 50.94 | −3.30 |
| frame | 64.99 / 65.44 | 61.84 / 62.63 | **−2.97 (−4.6%), 15.3 → 16.1 fps** |

The other passes moved by less than 0.15 ms. Less than the ~5 ms estimated from the bytes: reading RADIANCE and SPECULAR back (16 B per pixel) costs ~2 ms inside the fused pass. At the developer's window (1366 × 768) expect about half.

## Patch 27: a caller-set draw sort key for surface shaders (2026-11-04)

**Symptom.** monolith's paint layer (`docs/painting.md`) draws a painted material with a generated paint version of its shader (or of an empty shader when the material has none). With that swap, an alpha-0 paint entry on a Kenney tree's bark in `maps/pine_forest` changed 157 pixels at viewpoint 1 (3–185 per view), all where trunks meet the ground, including unpainted trees; and after four live paint edits on `maps/monolith` view 2 differed by 11 pixels from a fresh load of the same text (weed / ground contact). Nothing of the paint itself showed: the winner of coplanar or equal-depth fragments had changed.

**Cause.** Draws are sorted by priority, then by the custom shader's creation serial (patch 17; 0 without a shader), then by textures and state, and at equal depth the first draw wins. A material without a shader (serial 0) that gets a paint shader moves behind every material without one; a live edit that makes a material's alias again gives it a new, larger serial than a fresh load would.

**Change.** `r3d_shader_custom_t` gains `sortKey`, set to the serial when a shader or alias is made (so nothing changes for a caller that never sets it), and `shader_sort_key()` returns it. A new public function sets it:

Files: `include/r3d/r3d_surface_shader.h`, `src/r3d_surface_shader.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `src/modules/r3d_render.c`.

```diff
--- include/r3d/r3d_surface_shader.h
+R3DAPI void R3D_SetSurfaceShaderSortKey(R3D_SurfaceShader* shader, unsigned int key);
--- src/r3d_surface_shader.c
+void R3D_SetSurfaceShaderSortKey(R3D_SurfaceShader* shader, unsigned int key)
+{
+    if (shader) shader->sortKey = key;  // (local patch 27)
+}
--- src/modules/r3d_shader.h  (r3d_shader_custom_t)
     uint32_t serial;
+    uint32_t sortKey;   // the draw sort key: serial unless R3D_SetSurfaceShaderSortKey set it (local patch 27)
--- src/modules/r3d_shader.c  (r3d_shader_custom_alloc, r3d_shader_custom_clone)
     shader->serial = ++r3d_shader_custom_serial;
+    shader->sortKey = shader->serial;
     clone->serial = ++r3d_shader_custom_serial;
+    clone->sortKey = clone->serial;
--- src/modules/r3d_render.c  (shader_sort_key)
-    return shader ? (uintptr_t)shader->serial : 0;
+    return shader ? (uintptr_t)shader->sortKey : 0;
```

monolith's runtime (`ShaderSortKey` in `runtime/monolith_scene.c`) gives every scene material's alias the key `material index + 1`, and a paint alias of a material without a shader (or of a model slot's own material) the key 0, so the draw order is the unpainted load's whatever is painted and in whatever order live edits made the aliases. Without `MS_PATCHED_R3D` it keeps the earlier workaround (live edits make the later materials' aliases again).

**Verification.** Against the build before the patch (the round's phase-0 base): every map in `maps/` and `tests/models`, `tests/rotated`: `--dump-boxes` identical, 49 shot pairs (every viewpoint, yaw 0–300) 0 pixels. The two repros above: 0 pixels (bark entry at all 5 pine_forest viewpoints; live vs fresh load on monolith view 2). Alpha-0 paint entries on every kind of surface (the verifiers' packages: 7 views; monolith's six shader surfaces: 7 views; pine_forest ground + Kenney tree: 5 views): 0 pixels. `./build.sh`, `--win`, `examples/build.sh` (+ `test`) without warnings; `tools/leakcheck.sh` (+ `--asan`): zero leaks of ours.

## Patch 28: a per-material opt-out of the depth pre-pass (2026-11-05)

**Symptom.** `maps/monolith`'s voxel weeds (`shaders/weed.glsl`, materials `weed dry` / `olive` / `brown` / `moss`) are ~650k triangles a frame with a cheap fragment shader (making the fragment trivial saved nothing). Patch-free R3D with monolith's depth pre-pass (the code in `pass_scene_geometry`) draws every such mesh twice, the depth-only pre-pass and then the GL_EQUAL shading pass, so on an integrated GPU the vertex / triangle cost of the weeds is paid twice for no saved fragment work.

**Cause.** `geometry_call_prepassable()` decides per draw call whether it is pre-passed, from the depth, stencil and alpha-test state of its material only; there is no way to say "this material's shader is cheap, draw it once".

**Change.** `R3D_Material` gains `bool noDepthPrepass` (default false in `R3D_MATERIAL_BASE`; zero-initialised materials, e.g. the importer's, are false too). `geometry_call_prepassable()` returns false when it is set, so the draw takes the path every non-prepassable draw already takes: one `GEOMETRY_RASTER_FULL` draw in the shading pass with the material's own depth test (LESS / LEQUAL) and depth write, and its own stencil state. Pre-passed draws still lay down their depth first, so the opted-out draw is occluded by them through the ordinary depth test (early-Z); an opted-out draw that is nearer than a pre-passed surface makes that surface fail its GL_EQUAL test, as any other nearer draw does. The field is not part of the draw sort key (`sort_fill_state_data()`) and needs no entry there: R3D sorts calls, it never merges them, so two materials that differ only in this field stay two draws, and in the sort they are ordered by priority, shader serial / sort key, textures and state as before.

Files: `include/r3d/r3d_material.h`, `src/r3d_draw.c`.

```diff
--- include/r3d/r3d_material.h  (R3D_MATERIAL_BASE)
         .unlit = false,                                 \
+        .noDepthPrepass = false,                        \
--- include/r3d/r3d_material.h  (R3D_Material)
     bool unlit;                             ///< If true, material does not participate in lighting (default: false)
+    bool noDepthPrepass;                    ///< If true, never drawn in the depth pre-pass: one shading draw, depth-tested normally (default: false) (local patch 28)
--- src/r3d_draw.c  (geometry_call_prepassable)
-    return material->alphaCutoff <= 0.0f
+    // Local patch 28: a material may opt out (cheap shader, many triangles: the pre-pass would
+    // only double its vertex cost); it is then drawn once, as any non-prepassable draw
+    return !material->noDepthPrepass
+        && material->alphaCutoff <= 0.0f
         && (depthMode == R3D_COMPARE_LESS || depthMode == R3D_COMPARE_LEQUAL)
```

monolith's runtime sets the field from the material key `prepass off` (`MaterialDrawMode` in `runtime/monolith_scene.c`, under `MS_PATCHED_R3D`; upstream R3D has no such field and always pre-passes, so the key changes nothing there). Compiled maps store it (`CmMaterial.noPrepass`, `CM_VERSION` 6).

**Look: the winner at equal depth.** Before, coplanar fragments of a pre-passed and a non-prepassed draw were resolved by draw order (stencil tie-break, first drawn wins); an opted-out draw now always loses an exact tie against a pre-passed surface (that surface's depth is already in the buffer and the opted-out draw tests LESS). Only contact pixels change (below).

**Verification.** Against the build before the patch (`build/linux/monolith-base`): `--dump-boxes` of `maps/monolith` and `maps/pine_forest` identical. The code alone (a package without `prepass off`) is pixel-identical in 19 shots (viewpoints 1–7, yaw sweeps 0/60/…/300 at `--pos 8 13.6 -70 --look y -10` and `--pos 20 2 -100 --look y 15`). With the four weed materials `prepass off`: 7 of the 19 shots change, 1–27 pixels each of 1600 × 900 (≤ 3 pixels > 2/255, max 17/255), at weed / rubble / ground contacts. Frame time, machine C (Intel HD 5500, Mesa 25.2.8, i5-5300U; headless at the native 1366 × 768 in a scratch build, the developer's settings with render scale 1; 150-frame screening runs, cool-down below 68 °C before each), 5 interleaved pairs (3 A-first, 2 B-first): frame paired differences +1.21 / −0.48 / −0.51 / −1.13 / −0.36 ms (median −0.48 ms, −1.3 %; the first pair's B ran its non-geometry passes ~3 ms slower, a clock-state flip), geometry pass +0.32 / −0.41 / −0.57 / −0.83 / −0.50 ms (median −0.50 ms, −5 %). Reports `benchmark/2026-11-05_023821` … `_025151` (local).

## Patch 29: sky and IBL cubemaps are rendered with blending left on (2026-11-07)

**Symptom.** Changing the shadow map size in the settings panel (F2) restarts the renderer (`RestartRenderer` in `src/main.c`: `R3D_Close`, `R3D_Init`, the map loaded again). Afterwards the lit scene is gone: shadows show green on the developer's GPU, a flat grey / black frame on machine C (Intel HD 5500, Mesa 25.2.8), and no shadows at all. A start with the same setting is fine. `maps/monolith` broke on every live change (2048, 8192, 16384, every shadow mode); `maps/pine_forest` only with the low preset; at render scale 0.5 the result varied between identical runs.

**Cause.** `R3D_UpdateProceduralSky` / `R3D_UpdateCustomSky` (`src/r3d_sky.c`) and the irradiance / prefilter convolutions (`r3d_pass_prepare_irradiance` / `_prefilter`, `src/common/r3d_pass.c`) disable culling and depth test but never blending, and `r3d_driver_invalidate_cache()` before them only forgets the cached state. raylib leaves `GL_BLEND` on (rlgl's default, and every frame's HUD), so the cubemap faces are written with `src * a + dst * (1 - a)` over a texture allocated with NULL data. In a fresh process that memory is zeroed; after `R3D_Close` the driver hands back the old textures' memory, and float garbage that is NaN stays NaN (`NaN * 0 = NaN`). A NaN in the ambient irradiance makes the ambient pass's output NaN (the sun light is summed in the same pass, so it goes too); a NaN in the sky cubemap reaches the background; bloom and the fog spread the NaN pixels over the frame. G-buffer, SSAO and the shadow maps were identical to a fresh start.

**Change.** Blending off in the four passes.

Files: `src/r3d_sky.c`, `src/common/r3d_pass.c`.

```diff
--- src/r3d_sky.c  (R3D_UpdateProceduralSky, R3D_UpdateCustomSky, both)
     r3d_driver_disable(GL_CULL_FACE);
+    r3d_driver_disable(GL_BLEND);   //< Local patch 29: the target is uninitialised memory (NaN * 0 = NaN)
     r3d_render_prepare_drawing();
--- src/common/r3d_pass.c  (r3d_pass_prepare_irradiance, r3d_pass_prepare_prefilter, both)
     r3d_driver_disable(GL_DEPTH_TEST);
+    r3d_driver_disable(GL_BLEND);   //< Local patch 29: the target is uninitialised memory (NaN * 0 = NaN)
     r3d_driver_disable(GL_CULL_FACE);
```

**Verification.**
Machine C (Intel HD 5500, Mesa 25.2.8). Repro: `--shot` with `--settings-change shadow_size=…` (the panel's live path, a restart at frame 10) against `--settings-set` (a start with the value): before the patch 1,330,000–1,440,000 of 1,440,000 pixels differ (`maps/monolith`: 2048, 8192, 16384, shadow modes tiles / camera / always, preset low; `maps/pine_forest`: preset low; render scale 0.5 on `maps/monolith` broke in 2 of 3 identical runs). Narrowed with R3D's output modes (G-buffer and SSAO identical, radiance black) and a debug ambient shader (irradiance NaN after the restart only). After the patch: `shadow_size` 2048 and 16384, `render_scale=0.5`, preset low with 4096, on both maps, two runs each: 0 pixels against the started-with run. Against the build before the patch: every viewpoint of `maps/monolith` (7) and `maps/pine_forest` (5) 0 pixels, `--dump-boxes` identical. `./build.sh` and `examples/build.sh` without warnings (`./build.sh --win` not run: no mingw-w64 on machine C); `tools/leakcheck.sh`: zero leaks of ours.

## Patch 30: shadow-only meshes are drawn by the camera (2026-11-08)

**Symptom.** A mesh with `shadowCastMode = R3D_SHADOW_CAST_ONLY_*` ("the object only casts shadows", `include/r3d/r3d_mesh.h`) is drawn by the camera like any other mesh. monolith's draw distance (`MS_RenderSettings.detailDistance`, the material key `draw_distance`) submits the draws beyond their distance as shadow-only, so the sun's static tiles and the light shadows, drawn once, keep them; the camera has to skip them.

**Cause.** `src/r3d_draw.c` defines `SHADOW_CAST_ONLY_MASK` and `IS_SHADOW_CAST_ONLY`, but nothing uses the macro, and it names `R3D_SHADOW_CAST_ONLY_MASK`, which doesn't exist (it never compiled). The camera passes (pre-pass, geometry, unlit, forward / blend) test only the layer mask (`IS_MESH_VISIBLE_CAMERA`), the probe captures nothing. The shadow pass already handles the `ONLY_*` modes (`r3d_driver_set_shadow_cast_mode`).

**Change.** `IS_SHADOW_CAST_ONLY` uses the mask that exists; `IS_MESH_VISIBLE_CAMERA` (every camera pass) and the two probe-capture loops leave shadow-only meshes out.

Files: `src/r3d_draw.c`.

```diff
--- src/r3d_draw.c
+// Local patch 30: a SHADOW_CAST_ONLY_* mesh is not drawn by the camera (nor into probes)
 #define IS_MESH_VISIBLE_CAMERA(mesh) \
-    (IS_MESH_VISIBLE((mesh), R3D.viewState.camera.cullMask))
+    (IS_MESH_VISIBLE((mesh), R3D.viewState.camera.cullMask) && !IS_SHADOW_CAST_ONLY((mesh).shadowCastMode))
 ...
 #define IS_SHADOW_CAST_ONLY(mode)               \
-    ((R3D_SHADOW_CAST_ONLY_MASK & (1 << (mode))) != 0)
+    ((SHADOW_CAST_ONLY_MASK & (1 << (mode))) != 0)     //< Local patch 30: was R3D_SHADOW_CAST_ONLY_MASK (undefined)
 ...  (pass_scene_probes, the opaque and the blend loop)
-            R3D_RENDER_FOR_EACH(call, true, frustum, R3D_RENDER_LIST_OPAQUE_INST, R3D_RENDER_LIST_OPAQUE)
+            R3D_RENDER_FOR_EACH(call, !IS_SHADOW_CAST_ONLY(call->mesh.instance.shadowCastMode), frustum, R3D_RENDER_LIST_OPAQUE_INST, R3D_RENDER_LIST_OPAQUE)
-            R3D_RENDER_FOR_EACH(call, true, frustum, R3D_RENDER_LIST_BLEND_INST, R3D_RENDER_LIST_BLEND)
+            R3D_RENDER_FOR_EACH(call, !IS_SHADOW_CAST_ONLY(call->mesh.instance.shadowCastMode), frustum, R3D_RENDER_LIST_BLEND_INST, R3D_RENDER_LIST_BLEND)
```

**Verification.** Nothing in monolith set a shadow-only mode before, so the patch alone changes no image: against the build before it (`detail_distance=0`, the runtime then submits no shadow-only draw), every viewpoint of `maps/monolith` (7) and `maps/pine_forest` (5) 0 pixels of 1600 × 900, `--dump-boxes` and `--dump-scene` identical. With the draw distance on (x1), `maps/monolith` changes 56–1758 pixels per viewpoint (13–227 by more than 2/255, max 36/255): small far objects missing, their shadows in place; `pine_forest` 0 (nothing small enough). A scratch copy of `maps/monolith` with `draw_distance off` on every material: 0 pixels against the build before the patch. With the weeds' `draw_distance` at 0.5 m they vanish from a terrace view and their shadows stay on the facade foot. Frame time on machine C (Intel HD 5500, Mesa 25.2.8, i5-5300U; headless 1920 × 1006, ultra, full runs, 3 interleaved pairs, cool-down before every run): frame median +0.06 ms (noise), geometry pass median −0.34 ms (−2.5 %); `.claude/skills/benchmarking/measurements.md`, "Draw distance of small objects". `./build.sh`, `examples/build.sh` (and `test`) without warnings, the runtime also without `MS_PATCHED_R3D` and without `MONOLITH_EDITOR`; `./build.sh --win` not run (no mingw-w64 on machine C); `tools/leakcheck.sh`: zero leaks of ours.

## Patch 31: the lights pass shades every pixel of a light's screen rect (2026-11-15)

**Symptom.** On an integrated GPU the deferred lights pass dominates maps with many point lights: `maps/voxel-test` (28 point lights, ~20 visible) at low, 1366 × 768, took 20 ms of a 64 ms GPU frame spinning and 32 ms on a still camera (machine C of `.claude/skills/benchmarking/measurements.md`, "voxel-test at low").

**Cause.** `pass_deferred_lights` draws one full-screen quad per light, scissored to the screen rect of its range sphere. Every pixel of the rect runs `lighting.frag` in full (depth, normal, albedo and ORM reads, the BRDF) and blends into two RGB16F targets, also where the surface lies outside the sphere: the attenuation, which is 0 there, came last, and the early-outs (clip box, back-facing) wrote 0, which still blends. A lamp near the camera covers the whole screen, while most of its rect (the facades behind it) is outside its range. Shared-memory GPUs pay for the reads and the blend's read-modify-write per light and pixel.

**Change.** `lighting.frag` is compiled twice. The `LIGHT_DISCARD` variant (`deferred.lightingDiscard`) computes P from the depth alone and discards: outside the clip box, at or beyond the range (`Ldist / range >= 1`, the attenuation's own expression, so exactly the pixels whose attenuation is `pow(0, falloff)` = 0; only with `falloff > 0` and not for directional lights), outside a spot light's outer cone (the cone factor's own argument `(theta − outer) / (inner − outer) <= 0`, where `smoothstep(0, 1, x)` is exactly 0; a NaN argument is not discarded; added 2026-11-16, L is now computed before the normal in both variants) and back-facing, reading the normal only after the range and cone tests. Adding 0 and writing nothing give the same RGB16F value, so the image is unchanged. A light whose clip box marked the stencil (patch 23) keeps the plain program (`deferred.lighting`, the shader as before, no `discard` in it): its quad clears the mark's stencil bit, which a discarded fragment wouldn't, and a program that can discard loses the early stencil test (first version, one program with a `uDiscard` uniform: on `maps/monolith`, 290 of 291 lights clip-boxed, the lights pass got +0.65 ms, +32 %, although no fragment discarded there).

Files: `shaders/deferred/lighting.frag`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `src/r3d_draw.c`.

```diff
--- shaders/deferred/lighting.frag
+#ifdef LIGHT_DISCARD
+#   define UNLIT() discard
+#else
+#   define UNLIT() { FragRadiance = vec4(0.0); FragSpecular = vec4(0.0); return; }
+#endif
 ...
     float depth = texelFetch(uDepthTex, pixCoord, 0).r;
+#ifndef LIGHT_DISCARD
     vec3 N = V_GetWorldNormal(uNormalTex, pixCoord);
+#endif
     vec3 P = V_GetWorldPosition(vTexCoord, depth);
-    if (any(lessThan(P, uLight.clipMin)) || any(greaterThan(P, uLight.clipMax)))
-    { FragRadiance = vec4(0.0); FragSpecular = vec4(0.0); return; }
+    if (any(lessThan(P, uLight.clipMin)) || any(greaterThan(P, uLight.clipMax))) UNLIT();
     vec3 Ldelta = uLight.position - P;
     float Ldist = length(Ldelta);
+    vec3 L = (uLight.type == LIGHT_DIR) ? -uLight.direction : Ldelta / max(Ldist, 1e-4);   (moved up)
+#ifdef LIGHT_DISCARD
+    if (uLight.type != LIGHT_DIR && uLight.falloff > 0.0 && Ldist / uLight.range >= 1.0) discard;
+    if (uLight.type == LIGHT_SPOT &&
+        (dot(L, -uLight.direction) - uLight.outerCutOff) / (uLight.innerCutOff - uLight.outerCutOff) <= 0.0) discard;
+    vec3 N = V_GetWorldNormal(uNormalTex, pixCoord);
+#endif
-    vec3 L = (uLight.type == LIGHT_DIR) ? -uLight.direction : Ldelta / max(Ldist, 1e-4);
 ...
-    if (NoL <= 0.0) { FragRadiance = vec4(0.0); FragSpecular = vec4(0.0); return; }
+    if (NoL <= 0.0) UNLIT();
--- src/modules/r3d_shader.h
+        r3d_shader_deferred_lighting_t lightingDiscard;     //< local patch 31: LIGHT_DISCARD variant
+        r3d_shader_loader_func lightingDiscard;   (+ .lightingDiscard = r3d_shader_load_deferred_lighting_discard)
--- src/modules/r3d_shader.c
+static void lighting_setup(r3d_shader_deferred_lighting_t* lighting)   (the blocks and samplers, shared)
+bool r3d_shader_load_deferred_lighting_discard(...)   (LOAD_SHADER_EX with fsDefines {"LIGHT_DISCARD"})
+    UNLOAD_SHADER(deferred.lightingDiscard);
--- src/r3d_draw.c   (pass_deferred_lights)
-        if (!light_volume_mark(light)) r3d_driver_disable(GL_STENCIL_TEST);
+        if (!light_volume_mark(light)) {
+            r3d_driver_disable(GL_STENCIL_TEST);
+            R3D_SHADER_USE(deferred.lightingDiscard);
+        }
         R3D_RENDER_SCREEN();
```

**Verification.** Against the build before it: 91 shots pixel-identical (every viewpoint of `maps/monolith`, `maps/pine_forest` and `maps/voxel-test` at ultra, high, medium and low, yaw sweeps in `voxel-test` and on the `monolith` terrace, `tests/models`, a `--reload-test`). Machine C (Intel HD 5500, Mesa 25.2.8, i5-5300U), headless 1366 × 768, `preset = low` + `render_scale = 1`, 2 interleaved pairs each: `maps/voxel-test` still at viewpoints 1, 3, 4 (100 frames): lights 30.0 → 14.2 ms (**−15.8 ms, −53 %**), frame 77.7 → 62.3 ms (**−15.4 ms, −20 %**); `maps/monolith` spinning, all 7 viewpoints (150 frames): lights 1.81 → 1.88 ms (+0.08 ms; pairs +0.06 / +0.10), GPU total +0.06 ms, frame −0.01 ms: no measurable change. The first version (one program) had cost the developer's GTX 1660 Ti ~3 % on `maps/monolith`. Machine B (GTX 1660 Ti, NVIDIA 615.71.09, i5-10400F), headless 1920 × 1006, ultra, full runs, 3 interleaved pairs each: two programs against the build before patch 31, `maps/monolith` lights 0.091 → 0.090 ms (the regression gone), `maps/voxel-test` lights 0.510 → 0.382 ms (−25 %; frame times too noisy that session to quote). Spot cone test (2026-11-16) against the two-program build: 0 pixels changed on every viewpoint of the three maps and of a scratch copy of `maps/monolith` with the spot lights' `clip` removed (162 unmarked spots, 7 viewpoints + yaw sweeps 0–300° at three positions); on that copy lights 0.112 → 0.096 ms (pairs −0.014 / −0.016 / −0.018, −14 %; Terrace 0.28 → 0.23), on `maps/monolith` unchanged (its spots are all marked and use the plain program). `./build.sh --win` not run on machine B either (no mingw-w64). **Rejected:** the same discard on the volumetric fog's per-light early-out (`vfog_radiance.frag`, rays that miss the sphere): pixel-identical but vfog radiance +0.9 ms (2 pairs), frame +1.3 ms. `./build.sh` and `./build.sh examples` without warnings; `./build.sh --win` not run (no mingw-w64 on machine C); `glslangValidator` not installed there (Mesa compiles both variants at load); `build/tools/leakcheck`: OK, zero leaks of ours (160 runs).

## Patch 32: SSAO and SSIL read their far taps from the depth pyramid (2026-11-22)

**Symptom.** SSIL grows much faster than the pixel count. Machine B (GTX 1660 Ti, NVIDIA 620.70.06, i5-10400F), headless, ultra, 5-minute runs: at 3840 × 2012 (a scratch build standing in for render scale 2.0, which R3D doesn't offer) against 1920 × 1006, 4× the pixels, SSIL took 7.4× as long on `maps/voxel-test` (1.32 → 9.79 ms) and 6.4× on `maps/monolith` (0.85 → 5.45 ms; close views 8×: Canyon 1.70 → 13.58 ms, far views ~4.5×: Tower 0.33 → 1.48 ms); SSAO 4.3–4.8×. Scratch copies of `voxel-test` split it: with 1 sample SSIL scaled 4.2× (0.48 → 2.00 ms: the denoiser and the centre reads, linear), each further tap cost 0.054 ms at 1× and 0.517 ms at 2× (2.4× per pixel); `ssil.radius 1` still scaled 6.2×.

**Cause.** Both shaders are "adapted from" Scalable Ambient Obscurance but read every tap with `texelFetch(…, 0)` from the half-resolution level. The screen radius `projScale * radius / depth` has no bound (at 2 m and radius 5 it is ~900 px at 1×, ~1800 px at 2×), and the spiral's spin is a per-pixel hash, so the 32 lanes of a warp read 32 scattered texels per tap: no texture-cache reuse, and at 2× the depth (3.9 MB) and radiance (~15 MB) levels no longer fit the 1.5 MB L2 either. SAO's own answer, the part that makes it "scalable", was left out: a tap `ssR` pixels away reads the depth mip `log2(ssR) − LOG_MAX_OFFSET`, so neighbouring lanes stay a few texels apart at any radius and resolution. Patch 10 had also stopped the pyramid at level 1 without SSR, and the radiance had only levels 0 and 1.

**Change.** Each tap reads depth (SSIL also radiance) from level `TapMip(ssR)` = `clamp(exponent(ssR) − 3, 0, 5)` above the bound base level 1 (`AO_LOG_MAX_OFFSET` 3 as in SAO, `AO_MAX_MIP` 5 = `R3D_TARGET_AO_MIPS`); taps under 16 px read level 1 exactly as before. The exponent is taken from the float's bits (`floatBitsToInt`, GLSL 3.30: exact on every GPU; `findMSB` needs 4.00). The view position keeps the tap's own screen point (SAO's choice), only its depth comes from the coarse level. The pyramid's min-depth selector (`pyramid.frag`, `pass_prepare_downsample`) makes the radiance levels pick the same texel as the depth levels. Without SSR the pyramid now goes up to level 1 + `R3D_TARGET_AO_MIPS` when SSAO or SSIL run (levels 0–1 otherwise, as before), and with SSIL the radiance is downsampled to the same level. The radiance target gets those levels and a mipmap min filter: with `GL_NEAREST` only the base level is complete and `texelFetch` above it is undefined. Presets without SSAO and SSIL (low, medium, high) are unchanged.

Files: `shaders/prepare/ssao.frag`, `shaders/prepare/ssil.frag`, `src/modules/r3d_target.h`, `src/modules/r3d_target.c`, `src/r3d_draw.c`.

```diff
--- shaders/prepare/ssao.frag, ssil.frag
+#define AO_MAX_MIP 5
+#define AO_LOG_MAX_OFFSET 3
+int TapMip(float ssR)
+{
+    int exponent = ((floatBitsToInt(max(ssR, 1.0)) >> 23) & 0xff) - 127;
+    return clamp(exponent - AO_LOG_MAX_OFFSET, 0, AO_MAX_MIP);
+}
 ...
-        float sampleDepth = texelFetch(uDepthTex, pixelOffset, 0).r;
+        int mip = TapMip(ssRadius * rNorm);
+        ivec2 mipCoord = min(pixelOffset >> mip, textureSize(uDepthTex, mip) - 1);
+        float sampleDepth = texelFetch(uDepthTex, mipCoord, mip).r;
         vec3 samplePos = V_GetViewPosition((vec2(pixelOffset) + 0.5) * depthTexInv, sampleDepth);
 (ssil.frag)
-        giSum += texelFetch(uRadianceTex, pixelOffset, 0).rgb * w;
+        giSum += texelFetch(uRadianceTex, mipCoord, mip).rgb * w;
--- src/modules/r3d_target.h
+#define R3D_TARGET_AO_MIPS 5
--- src/modules/r3d_target.c
-    [R3D_TARGET_RADIANCE]    = { FORMAT_RGB16F,     1, GL_NEAREST,                GL_NEAREST, 2, {0} },
+    [R3D_TARGET_RADIANCE]    = { FORMAT_RGB16F,     1, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 2 + R3D_TARGET_AO_MIPS, {0} },
--- src/r3d_draw.c   (R3D_End, pass_prepare_ssao, pass_prepare_ssil)
-            pass_prepare_pyramid(ssr ? r3d_target_get_max_level(R3D_TARGET_DEPTH) : 1);
+            int aoTop = (ssao || ssil) ? 1 + R3D_TARGET_AO_MIPS : 1;
+            pass_prepare_pyramid(ssr ? r3d_target_get_max_level(R3D_TARGET_DEPTH) : aoTop);
-            if (ssil || ssgi) pass_prepare_downsample(R3D_TARGET_RADIANCE, 1);
+            int radianceTop = ssil ? 1 + R3D_TARGET_AO_MIPS : 1;
+            if (ssil || ssgi) for (level = 1 .. radianceTop) pass_prepare_downsample(R3D_TARGET_RADIANCE, level);
-    ... uDepthTex, r3d_target_get_level(R3D_TARGET_DEPTH, 1));
+    ... uDepthTex, r3d_target_get_levels(R3D_TARGET_DEPTH, 1, 1 + R3D_TARGET_AO_MIPS));   (SSAO and SSIL; SSIL's radiance likewise)
```

**Verification.** The look changes slightly, as a trade-off the developer accepted in advance, to be judged on these shots (2026-11-22): every viewpoint of the three maps at ultra, 1600 × 900, against the build before: mean difference 0.001–0.23 / 255, largest 22 / 255 (`voxel-test` Diner), 0.3–40 % of the pixels touched (the 40 % is `monolith` Canyon, max 13 / 255): the wide-scale indirect light on floors and walls, invisible side by side. Machine B, headless, ultra, screening runs (300 frames, every viewpoint), 3 interleaved pairs each, averages of the pairs (A → B):

| | SSIL | SSAO | depth pyramid (+ radiance levels) | GPU total | frame |
|---|---:|---:|---:|---:|---:|
| `voxel-test` 1920 × 1006 | 1.261 → 0.717 (−43 %) | 0.327 → 0.337 | 0.199 → 0.261 | 5.905 → 5.434 (−0.47 ms, −8 %) | −0.44 ms |
| `voxel-test` 3840 × 2012 | 9.689 → 2.847 (−71 %) | 1.636 → 1.333 (−19 %) | 0.548 → 0.654 | 26.80 → 19.84 (−6.96 ms, −26 %) | −6.93 ms |
| `monolith` 1920 × 1006 | 0.846 → 0.586 (−31 %) | 0.242 → 0.264 | 0.083 → 0.197 | 4.047 → 3.887 (−0.16 ms, −4 %) | −0.08 ms (noise) |
| `monolith` 3840 × 2012 | 5.445 → 2.243 (−59 %) | 1.047 → 1.034 | 0.283 → 0.464 | 17.08 → 14.07 (−3.01 ms, −18 %) | −3.00 ms |

Paired GPU-total differences: `voxel-test` 1× −0.52 / −0.42 / −0.47, 2× −6.43 / −7.29 / −7.16; `monolith` 1× −0.14 / −0.11 / −0.23, 2× −2.85 / −2.71 / −3.48. The pyramid's extra cost is the five small levels' draws (and five radiance downsamples): `monolith` has no SSR, so its depth levels 2–6 are new too. SSAO reads only the depth (1 MB at 1×, inside L2): no gain at 1×. These are screening runs, not full runs: the gains are clear well beyond the noise at 2×, but the 1× rows (above all `monolith`'s frame −0.08 ms) are still to be confirmed with full runs. Low, medium and high run neither SSAO nor SSIL, so the pyramid and the radiance downsample take the same path as before; that is read from the code, not shown with shots. `./build.sh` without warnings; `./build.sh --win` not run (no mingw-w64 on machine B); `check_r3d_shaders.py prepare/ssao.frag prepare/ssil.frag`: ok; `build/tools/leakcheck`: OK, zero leaks of ours (machine B, 2026-11-26).

## Patch 33: the volumetric fog marches a spot light's whole range sphere (2026-11-23)

**Symptom.** On a map with large spot lights that have `fogEnergy > 0` (four floodlights, range 150, outer cone 36°, `fogEnergy 0.05`), the volumetric fog's radiance pass was the largest GPU cost: 62 ms of a 147 ms GPU frame averaged over 7 viewpoints, 89–100 ms at the viewpoints inside the lights' spheres (machine C of `.claude/skills/benchmarking/measurements.md`: Intel HD 5500, Mesa 25.2.8, headless 1920 × 1006, ultra). Setting the spots' `fogEnergy 0` took that pass from 67 to 25 ms.

**Cause.** `vfog_radiance.frag` bounds the march of a point or spot light by its range sphere (`VFog_GetMarchRange`) and runs the full step (light vector, range attenuation `pow`, cone `smoothstep`, Schlick phase, in-scatter) on every step of it. For a spot light the cone factor is exactly 0 outside the outer cone, so most steps of a ray that only grazes or misses the cone add nothing, at full price.

**Change.** In the generic march loop, a spot light's step first tests the outer cone, widened by 1e-3 in cosine (`-dot(Ldelta, direction) < (outerCutOff − 1e-3) · Ldist`). A step that fails it only advances the transmittance, by the same expression as the full step (`transmittanceStep`, or the fade's `exp(…)` with a density fade), and the march position; the full step is unchanged. Rounding of the test can't skip a lit step: the full code's cone factor is `smoothstep(0, 1, (theta − outer) · invEpsilon)`, exactly 0 for `theta ≤ outer`, and a skipped step has `theta < outer − 1e-3`. The widened cone is convex (only used for `outer − 1e-3 > 0`, half angle < 90°), so a ray is inside it on one interval: after its first step outside following a step inside, the loop ends (the remaining steps would add exactly 0). Point and directional lights and spots wider than ~90° run as before.

Files: `shaders/deferred/vfog_radiance.frag`.

```diff
--- shaders/deferred/vfog_radiance.frag   (main, before the generic march loop)
+    float spotCullCos = uLight.outerCutOff - 1e-3;
+    bool spotCull = uLight.type == LIGHT_SPOT && spotCullCos > 0.0;
+    bool inSpot = false;
+
     for (float l = 0; l < rayDist; l += uVFog.stepSize)
     {
         vec3 Ldelta = uLight.position - marchPos;
         float Ldist = length(Ldelta);
+
+        if (spotCull && -dot(Ldelta, uLight.direction) < spotCullCos * Ldist)
+        {
+            if (inSpot) break;
+            if (fadeOn) transmittance *= exp(-sigmaT * uVFog.stepSize * VFog_DensityFade(tStart + l));
+            else transmittance *= transmittanceStep;
+            marchPos += deltaStep;
+            continue;
+        }
+        inSpot = true;
+
         float invLdist = 1.0 / max(Ldist, 1e-4);
```

**Verification.** Against the build before it, `--shot` 1600 × 900: every viewpoint (7) of the map with the fogged spots, its yaw sweep 0–300° from viewpoint 1, viewpoints 1/3/5/6 at `preset = low` and `medium` (fog step ×2, fog cache), a `--reload-test` and a `--paint-script` stroke: 0 pixels changed. The other maps' spot lights all have `fogEnergy 0` (skipped before the march, `r3d_draw.c`), so their fog runs no new code. Machine C, 4 viewpoints spinning, 100 frames, 2 interleaved pairs, together with the runtime's automatic depth pre-pass for plain materials (which doesn't touch the fog): vfog radiance 66.8 → 57.9 ms (−8.9 ms, −13 %; Start −17, Garage −16, Kop end ≈ 0, where most steps are inside a cone, Road −4). `./build.sh` and `./build.sh examples` (and `test`) without warnings; `./build.sh --win` not run (no mingw-w64 on machine C); `glslangValidator` not installed there (Mesa compiles the shader at load).

## Patch 34: every shadowed point light takes a 2048 px cube (2026-11-27)

**Symptom.** A map with many shadowed point lights runs out of VRAM: each takes a full 6 × 2048² DEPTH16 cube, 48 MiB, whatever its range. A request asking for `shadow on` on the 64 room lamps of `maps/hysteria` (four houses, each lamp clipped to its room, reach ~3–8 m) would have needed ~3 GiB; measured on machine B (GTX 1660 Ti 6 GB, driver 620.70.06) with all 64 plus the existing shadowed light: +4.3 GiB of VRAM for a `--shot` (+0.75 GiB without them).

**Cause.** R3D has one omni cube array, sized by `R3D_HINT_SHADOW_OMNI_SIZE` for every light; a 5 m room lamp gets the texel density a 170 m light needs.

**Change.** Four omni cube arrays (size tiers): tier 0 is the existing array (the hint's size), tiers 1–3 are the hint >> 1, >> 2, >> 3, created empty (texture 0) and grown only when a layer is acquired, like tier 0 (growth 1, patch 21).
- API: `R3D_LoadShadowMapSized(type, size)` picks the omni tier nearest to `size` (in log2; clamped), `R3D_LoadShadowMap` is `…Sized(type, 0)` (tier 0, as before), `R3D_GetShadowMapSize(map)`. The handle keeps the tier in its high 16 bits (`R3D_SHADOW_HANDLE_TIER` / `_LAYER`), so tier 0 handles are the old values.
- Module: `r3d_light_acquire / release / bind_shadow_fbo / shadow_layer_is_valid / shadow_cache` take the tier (`light_array(type, tier)`; every non-omni caller passes 0); the omni push carries the tier in its shadow jobs and light data, and divides the softness by the tier's size (the softness is in texels).
- Shaders: `Light` gets `int shadowTier` after `type` (std140: fills the padding before `clipMin`; the C block `r3d_shader_block_light_t` matches). The per-light passes (lighting, volumetric fog radiance) keep sampling `uShadowOmniTex`: `upload_light_block` binds the light's tier to unit 12 for a shadowed omni light (the sampler binding is cached, so lights of one tier don't rebind) and `upload_light_block_done()` puts tier 0 back after each loop. The forward shaders (forward, probe forward) loop over their lights in one draw, so they get `uShadowOmniTex1..3` on the free units 5–7 (`R3D_SHADER_SAMPLER_SHADOW_OMNI_1..3`, bound with the other shadow maps each frame) and `L_ShadowOmniTap` picks the sampler by `light.shadowTier` (`wrap/light.glsl`, only under `MAX_LIGHTS_FORWARD`; elsewhere a macro for the old `texture()` call).

Files: `include/r3d/r3d_lighting.h`, `src/r3d_lighting.c`, `src/modules/r3d_light.h`, `src/modules/r3d_light.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `src/r3d_draw.c`, `shaders/include/ubo/light.glsl`, `shaders/include/wrap/light.glsl`, `shaders/scene/forward.frag`.

```diff
--- src/modules/r3d_light.h
+#define R3D_SHADOW_OMNI_TIERS 4
+#define R3D_SHADOW_HANDLE_LAYER(h)  ((int)((h) & 0xFFFFu) - 1)
+#define R3D_SHADOW_HANDLE_TIER(h)   ((int)((h) >> 16))
     r3d_light_shadow_array_t shadowArrays[R3D_LIGHT_TYPE_COUNT];
+    r3d_light_shadow_array_t omniTiers[R3D_SHADOW_OMNI_TIERS - 1];
-int r3d_light_acquire_shadow_layer(R3D_LightType type);
+int r3d_light_acquire_shadow_layer(R3D_LightType type, int tier);
     (likewise release / bind_shadow_fbo / shadow_layer_is_valid / shadow_cache)
+int r3d_light_omni_tier_for_size(int size);
+int r3d_light_omni_tier_size(int tier);
+GLuint r3d_light_omni_tier_map(int tier);
--- src/r3d_lighting.c
+R3D_ShadowMap R3D_LoadShadowMapSized(R3D_LightType type, int size)
+    int tier = (type == R3D_LIGHT_OMNI && size > 0) ? r3d_light_omni_tier_for_size(size) : 0;
+    shadowMap.handle = ((uint32_t)tier << 16) | (uint32_t)(1 + layer);
--- src/r3d_draw.c   upload_light_block
+    if (light->type == R3D_LIGHT_OMNI && light->shadowLayer >= 0)
+        r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_SHADOW_OMNI, r3d_light_omni_tier_map(light->shadowTier));
--- shaders/include/wrap/light.glsl   L_SampleShadowOmni
-        shadow += texture(uShadowOmniTex, vec4(OBN * vec3(diskOffset.xy, 1.0), light.shadowLayer), compareDepth);
+        shadow += L_ShadowOmniTap(light.shadowTier, vec4(OBN * vec3(diskOffset.xy, 1.0), light.shadowLayer), compareDepth);
```

The runtime chooses the sizes (`OmniShadowSizes` in `runtime/monolith_scene.c`, under `MS_PATCHED_R3D`): full size while every shadowed point light's full cube fits in 512 MiB, else ~2 cm per texel at the light's reach (range, or the clip box's farthest corner), halving the largest while over the budget; a live edit keeps a light's map only when its size is unchanged.

**Verification.** Against the build before it (machine B, `--shot` 1600 × 900): every viewpoint of every map in `maps/` (22 shots; the maps have at most 2 shadowed point lights, so all stay full size) and a `--reload-test` of the two maps with shadowed point lights: 0 pixels changed; `--dump-boxes` identical for all 4 maps. A scratch copy of `maps/hysteria` with `shadow on` on its 64 room lamps: 65 lights sized into 312 MiB; VRAM +1.15 GiB instead of +4.3 GiB with the old build; the house-door and house-inside shots differ from the old build's full-size cubes by 1–2 pixels (`compare -fuzz 2%`). `check_r3d_shaders.py` on forward, lighting, vfog_radiance and ambient: ok. `./build.sh` and `./build.sh examples` without warnings; the runtime without `MS_PATCHED_R3D` and without `MONOLITH_EDITOR` compiles without warnings; leakcheck OK. Not verified: `./build.sh --win` (no mingw-w64 on machine B); the forward pass's tier samplers with a blended material lit by a smaller-tier light (no map has one; the shader compiles and the binding path is the same as tier 0's). Known limit, unchanged: the arrays never shrink, and a hot reload holds old and new layers (new before old).

## Patch 35: a moving caster redraws every static caster of the shadow maps it reaches (2026-12-05)

**Symptom.** monolith's movable objects (a door turned by game code, `docs/movable-objects.md`) must cast shadows that follow them every frame, but every shadow map they reach is cached from the static scene (sun tiles drawn once per load, point / spot maps once). Without this patch the runtime had to draw those maps again in full on every frame a door moved: on machine A a copy of `maps/monolith` with 20 swinging door groups went from 6.75 to 16.19 ms a frame (+9.4 ms, full runs; shadow maps 7.2 ms + min/max 1.2 ms per frame).

**Cause.** A shadow job always starts with `glClear(GL_DEPTH_BUFFER_BIT)` and draws every caster of its map's `cullMask` (`pass_scene_shadows`), and a light samples one map: there is no way to put a few dynamic casters on top of a cached static depth.

**Change.** An overlay map: a shadow job may start from a copy of another layer of the same array (`r3d_light_shadow_job_t.baseLayer`, 1 + the layer; 0 = clear as before). `pass_scene_shadows` then blits that layer's depth (`r3d_light_copy_shadow_layer`: a second, depth-only read FBO per array, `copyFramebuffer`, `glReadBuffer(GL_NONE)`, `glBlitFramebuffer` NEAREST) instead of clearing, and draws the job's casters on top.
- API: `R3D_PushLightShadowOver(light, map, base, baseViewProj, updateBase)` (`r3d_light_push_over`): the base's jobs are pushed first, without light data, only when it was never rendered or `updateBase` (from base's own `cullMask`; a directional light with `baseViewProj` as `R3D_PushLightFixedShadow`, NULL = R3D's fit), then the overlay's jobs every call (with `baseLayer`, map's `cullMask`, the base's matrix: directional lights get the base cache's `viewProj`, spot and omni lights compute the same one from the light), and the light data samples the overlay. A pair of other types, tiers or an invalid map falls back to `r3d_light_push` with the base. Implemented with two module flags read by the three per-type push functions (`pushJobsOnly`: jobs, no light data; `pushOverBase`: the jobs' `baseLayer`), so the push code itself is unchanged.
- A directional array grows by one layer after its first growth (2 layers as before), so an overlay of an 8192 px sun costs one 128 MB layer, not two.

Files: `include/r3d/r3d_draw.h`, `src/r3d_draw.c`, `src/modules/r3d_light.h`, `src/modules/r3d_light.c`. No shader changed.

```diff
--- src/modules/r3d_light.h   r3d_light_shadow_job_t / r3d_light_shadow_array_t
+    int           baseLayer;    // local patch 35: 1 + the layer whose depth this job starts from; 0 = clear
+    GLuint      copyFramebuffer;    // local patch 35: reads a base layer for an overlay job
+void r3d_light_push_over(const R3D_Light* light, const R3D_ShadowMap* map, const R3D_ShadowMap* base, bool updateBase, const Matrix* fixedViewProj);
+void r3d_light_copy_shadow_layer(R3D_LightType type, int tier, int srcLayer, int face);
--- src/r3d_draw.c   pass_scene_shadows
         r3d_light_bind_shadow_fbo(job->type, job->shadowTier, job->shadowLayer, job->layerFace);
-        glClear(GL_DEPTH_BUFFER_BIT);
+        if (job->baseLayer > 0) r3d_light_copy_shadow_layer(job->type, job->shadowTier, job->baseLayer - 1, job->layerFace);
+        else glClear(GL_DEPTH_BUFFER_BIT);
+void R3D_PushLightShadowOver(R3D_Light light, R3D_ShadowMap map, R3D_ShadowMap base, const Matrix *baseViewProj, bool updateBase)
+    r3d_light_push_over(&light, &map, &base, updateBase, baseViewProj);
--- src/modules/r3d_light.c
+static bool pushJobsOnly;     (light_dir_push / light_spot_push / light_omni_push: no light data while set)
+static int pushOverBase;      (their jobs: .baseLayer = pushOverBase)
+void r3d_light_push_over(...)  base jobs (pushJobsOnly), then the overlay with the base's matrix (pushOverBase)
+void r3d_light_copy_shadow_layer(...)  glBlitFramebuffer(GL_DEPTH_BUFFER_BIT) from the base layer's face
   shadow_array_acquire_layer: a directional array (hasMinMax) grows by 1 after its first growth
```

The runtime (`runtime/monolith_scene.c`, `SunPushUnits` / `LightPushUnits`, only with `MS_PATCHED_R3D`): with movable units the static maps take `cullMask = R3D_LAYER_01` and the units draw on `R3D_LAYER_02`; a map a unit stands in is pushed with this call (the overlay redrawn when a unit in it moved, the base was drawn or it was last drawn over another tile; else sampled as it is), every other map exactly as before. Overlay maps are loaded when a unit first reaches a map.

**Verification** (machine A, RTX 4050 Laptop, driver 615.71.09). Correctness: `examples/06_doors` shots at 0 / 45 / 90 degrees are pixel-identical to the full-redraw build's (0 px each), the doors opened after 10 closed frames equal the doors open from the first frame (0 px: nothing left at the rest place), its `--check` passes at each angle with no static map drawn again after a pose (sun tiles 1 → 1, light shadows 1 → 1). Every map in `maps/` (no units, so the old path): full `refs.sh` shots and dumps ALL-IDENTICAL against the baseline; screening benches unchanged. Performance (full interleaved pair on the large-map copy with 20 swinging door groups, this session's clock state): full redraw 10.28 ms, overlay 10.06 ms (still: 4.12); one sun-only door: 7.69 → 6.81 ms (still 4.15). The overlay's own floor is a full-layer depth blit plus the full-layer min/max reduction (sun: shadow maps 1.35 + min/max 0.89 ms vs 2.71 + 0.35 for the redraw), and a lamp that moves with its door still needs its static map drawn again every frame, plus the overlay. VRAM: one 8192² DEPTH16 layer (128 MiB) for the sun overlay and one cube per reached shadowed point light (48 MiB at 2048 px); measured peak +405 MiB on the large-map copy (`nvidia-smi`, including the transient copy while the directional array grows from 2 to 3 layers). `./build.sh`, `--win`, the examples (and `--win`, `test`, `lsan`) without warnings. Not done: a scissored overlay (copying and drawing only the light-space rectangle the moved casters cover, and reducing only those min/max tiles), which is where the remaining cost is.

### Patch 35, extension: a scissored overlay (2026-12-06)

**Symptom.** With the overlay as above, a swinging door still cost nearly what a full redraw did (machine A, large-map copy, 20 swinging door groups: 10.06 ms vs 10.28, still 4.12): every overlay draw copied the whole 8192² layer and rebuilt all of its min/max tiles.

**Cause.** The overlay job copied and redrew the whole layer, although only the texels under the casters that moved (where they were and where they are) change; the rest of the overlay still holds the other movable casters as they stand.

**Change.**
- `r3d_light_shadow_job_t.rect[4]` (texels x, y, w, h; w 0 = the whole layer). `R3D_PushLightShadowOverRect(light, map, base, baseViewProj, updateBase, rect)` (`r3d_light_push_over` with a `Rectangle *rect`, uv 0..1 of the map from its lower left corner): for a directional light whose base is not drawn this frame and whose overlay was drawn before, the overlay job gets that rect in texels (a texel of margin, clamped; an empty rect samples the overlay as it is, without a job); any other case, other light types and `R3D_PushLightShadowOver` keep w 0.
- `pass_scene_shadows`: an overlay job with a rect blits only that rect (`r3d_light_copy_shadow_layer(…, rect)`) and draws its casters with the scissor test on that rect (off again after the job; the pass now turns the scissor test off at its start, which it already was in practice: `glClear` relies on it).
- `pass_scene_shadow_minmax`: a layer whose jobs this frame are all rect overlay jobs rebuilds only the whole min/max tiles their rects touch (scissor on both passes: tiles in the second, 2 first-pass texels per tile and axis in the first; the shader is unchanged: each output texel reads only its own 8×8 / 2×2 inputs).

Files: `include/r3d/r3d_draw.h`, `src/r3d_draw.c`, `src/modules/r3d_light.h`, `src/modules/r3d_light.c`. No shader changed.

```diff
--- src/modules/r3d_light.h
+    int           rect[4];      // overlay jobs: the texels x, y, w, h it redraws; w 0 = all
-void r3d_light_push_over(..., const Matrix* fixedViewProj);
+void r3d_light_push_over(..., const Matrix* fixedViewProj, const Rectangle* rect);
-void r3d_light_copy_shadow_layer(R3D_LightType type, int tier, int srcLayer, int face);
+void r3d_light_copy_shadow_layer(R3D_LightType type, int tier, int srcLayer, int face, const int rect[4]);
--- src/modules/r3d_light.c   r3d_light_push_over
+  bool baseDrawn = (base jobs were added this call);
+  if (rect && light->type == R3D_LIGHT_DIR && !baseDrawn && over->rendered) {
+    texel rect = floor/ceil(rect * size) -/+ 1, clamped; empty: r3d_light_push(light, map, false, &baseViewProj); return;
+    pushOverRect = that rect;      (light_dir_push: .rect = pushOverRect)
+  }
--- src/r3d_draw.c   pass_scene_shadows
+        bool scissor = job->baseLayer > 0 && job->rect[2] > 0;
+        if (scissor) { r3d_driver_enable(GL_SCISSOR_TEST); r3d_driver_set_scissor(rect); }
         ... the job's casters ...
+        if (scissor) r3d_driver_disable(GL_SCISSOR_TEST);
--- src/r3d_draw.c   pass_scene_shadow_minmax: per layer, the union of its rect jobs' rects in whole tiles, scissored
+R3DAPI void R3D_PushLightShadowOverRect(R3D_Light light, R3D_ShadowMap map, R3D_ShadowMap base, const Matrix *baseViewProj, bool updateBase, Rectangle rect);
```

The runtime passes the light-space box of the units that moved since the last frame (bounds before and after, `UnitsMovedRect`) for the sun; point and spot overlays stay whole (a cube would need a rectangle per face; its layers are small). A lamp that moves with its own unit skips the overlay in the runtime (its map is drawn again anyway: once from every caster).

**Verification** (machine A). The shots stay those of a full redraw: `examples/06_doors` at 0 / 45 / 90 degrees 0 px against the full-redraw build, `--rest 10` vs `--rest 0` 0 px, `--check` at each angle (no static map drawn again after a pose); doors swinging every frame (`monolith --swing 37`, the doors scene views 1 and 2 and the large-map copy views 1 and 2): 0 px against the full-redraw build and against the first overlay build; a scratch program in which a door group's shadowed lamp moves and then stands while another movable door swings in its range: 0 px against the full-redraw build. Every map in `maps/`: full `refs.sh` shots and dumps ALL-IDENTICAL. Benches (screening, 150 frames, interleaved): 20 swinging door groups 9.88 ms full redraw, 9.90 first overlay, **6.59** scissored (still 3.82); one sun-lit door 7.10 full redraw vs **3.91** (still 3.82); a door with a shadowed lamp 8.40 vs 5.19. Full pair on the final build: still 3.834, swinging 6.612 ms. `./build.sh`, `--win`, examples (and `--win`, `test`, `lsan`) without warnings.

## Patch 36: unused shadow samplers are bound to texture 0 (2026-12-09)

**Symptom.** On a map without spot or point lights, every frame draws with texture 0 on the spot and omni shadow samplers (`sampler2DArrayShadow` / `samplerCubeArrayShadow`), and on the samplers of the smaller omni cube tiers of patch 34 while no light uses them; a map without a sun has the same problem on the directional one. That is undefined behaviour in GL. NVIDIA reports it with `--gl-debug` (id 131222: "The current GL state uses a sampler (0) that has depth comparisons disabled, with a texture object (0) with a non-depth format, by a shader that samples it with a shadow sampler. This will result in undefined behavior."). A stricter driver (Intel / Mesa) may render it wrong or slowly. Nothing samples these units without a light of that type, so the image itself is not wrong on NVIDIA.

**Cause.** A shadow array creates its texture only when its first layer is acquired (`shadow_array_expand`), and until then `r3d_light_shadow_map()` / `r3d_light_omni_tier_map()` return 0. `R3D_End` binds what they return on every shadow sampler unit (`r3d_draw.c`, after the shadow passes), and so does `upload_light_block_done` (the omni unit).

**Change.** The light module keeps one 1×1 depth fallback texture per shadow target, made in `r3d_light_init` and freed in `r3d_light_quit`: a 1-layer `GL_TEXTURE_2D_ARRAY` and a 1-cube (6-face) `GL_TEXTURE_CUBE_MAP_ARRAY`, `GL_DEPTH_COMPONENT16` at 1.0 (the far plane: lit), with the arrays' own parameters and compare mode (`shadow_array_allocate_texture`). `r3d_light_shadow_map()` and `r3d_light_omni_tier_map()` return the array's texture, or the fallback of its target while it has none (`shadow_array_sample_texture`). Every bind site of a shadow array goes through these two functions, so none had to change; the min/max pass still returns early on `r3d_light_shadow_minmax_map() == 0` (a plain `sampler2DArray`, which is defined on texture 0), and the passes that change the directional array's compare mode run only when it has layers. Cost: two textures of 2 and 12 bytes.

Files: `src/modules/r3d_light.h`, `src/modules/r3d_light.c`. No shader changed, no API changed.

```diff
--- src/modules/r3d_light.h   struct r3d_light
+    GLuint fallback2DArray;             // local patch 36: 1x1x1 depth array, bound while an array has no texture
+    GLuint fallbackCubeArray;           // local patch 36: 1-layer depth cube array, likewise
--- src/modules/r3d_light.c
+static GLuint shadow_fallback_create(GLenum target)   glGenTextures + shadow_array_allocate_texture(tex, target, 1, 1)
+                                                     + glTexSubImage3D of 1 or 6 texels at 0xFFFF
+static GLuint shadow_array_sample_texture(const r3d_light_shadow_array_t *arr)
+  return arr->texture != 0 ? arr->texture : (cube array ? fallbackCubeArray : fallback2DArray);
   r3d_light_init:  fallback2DArray = shadow_fallback_create(GL_TEXTURE_2D_ARRAY);
                    fallbackCubeArray = shadow_fallback_create(GL_TEXTURE_CUBE_MAP_ARRAY);
   r3d_light_quit:  glDeleteTextures(1, &fallback2DArray); glDeleteTextures(1, &fallbackCubeArray);
 GLuint r3d_light_shadow_map(R3D_LightType type) {
-  return R3D_MOD_LIGHT.shadowArrays[type].texture;
+  return shadow_array_sample_texture(&R3D_MOD_LIGHT.shadowArrays[type]);
 GLuint r3d_light_omni_tier_map(int tier) {
-  return light_array(R3D_LIGHT_OMNI, R3D_CLAMP(tier, 0, R3D_SHADOW_OMNI_TIERS - 1))->texture;
+  return shadow_array_sample_texture(light_array(R3D_LIGHT_OMNI, R3D_CLAMP(tier, 0, R3D_SHADOW_OMNI_TIERS - 1)));
```

**Verification** (machine A, RTX 4050 Laptop, driver 615.71.09). The exports of `maps/hysteria` (no point or spot lights in the map) and `maps/voxel-test` (point lights, no spots), with `viewer.c` built with `tests/examples/harness.h` and run with `--shot … --gl-debug`: id 131222 three times each (the log's limit per id) before, none after. Every map in `maps/` and `tests/models` (every viewpoint, yaw sweeps 0/60/…/300 at viewpoint 1's eye, at 1.6 / 60 / 100 m on `maps/monolith`, its steep view, a `--reload-test`), against a fresh build of the starting tree: 83 shots and 6 box lists ALL-IDENTICAL. `./build.sh`, `--win`, `examples` without warnings; `build/tools/leakcheck` clean.

## Patch 37: a custom shader's program is deleted three times (2026-12-09)

**Symptom.** With `--gl-debug`, every unload of a surface shader (`MS_Unload`, a reload) logs two `GL_INVALID_VALUE` "Handle does not refer to a shader or program object." Without debug output a `--reload-test` of every map with surface shaders logged `GL error in the load and the first frames: GL_INVALID_VALUE` (the old map's shaders are freed during the reload).

**Cause.** `r3d_shader_custom_program_t` holds a union of three views: `prepare.cubemapCustomSky` (sky shaders), `scene.*` (surface shaders: geometry, prepass, forward, … decal) and `post.screen` (screen shaders). `r3d_shader_custom_free` deleted the id of every member of every view. The three views all start with an id at offset 0 (`prepare.cubemapCustomSky.id`, `scene.geometry.id`, `post.screen.id`), so that program was deleted three times, which is two errors. Sky and screen shaders hit the same problem. **Foreign ids: no.** A sky shader's struct is 140 bytes and a screen shader's 16, both inside `scene.geometry` (288 bytes), and every other `scene.*.id` is at offset 288 or above (`offsetof` on this tree: 288, 576, 916, 1136, 1416, 1720, 2272, 2696). The shader is zero-allocated, so those fields hold 0 and are skipped; the uniform locations of the smaller views lie only under `scene.geometry`'s own non-id fields. Between the three deletes nothing creates a program, so the repeated name cannot belong to another one. `tests/unit/r3d_shader_free_test.c` confirms it on a live context: before this patch, each kind's unload raises `GL_INVALID_VALUE` but removes exactly its own programs, and no program of the other shaders dies.

**Change.** `r3d_shader_custom_t.kind` (`r3d_shader_custom_kind_t`: `R3D_SHADER_CUSTOM_SURFACE` / `_SKY` / `_SCREEN`) records which view the shader fills. `r3d_shader_custom_alloc(kind)` takes it (the three loaders pass theirs), the clone copies it, and the free deletes only that view's programs, each once (the existing `DELETE_PROGRAM` skips ids that are 0). Aliases (`programOwner == false`) still delete nothing. The alloc also returns NULL before it writes to a failed allocation (the loaders already check for NULL).

Files: `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `src/r3d_surface_shader.c`, `src/r3d_sky_shader.c`, `src/r3d_screen_shader.c`. No shader changed, no API changed.

```diff
--- src/modules/r3d_shader.h
+typedef enum { R3D_SHADER_CUSTOM_SURFACE = 1, R3D_SHADER_CUSTOM_SKY, R3D_SHADER_CUSTOM_SCREEN } r3d_shader_custom_kind_t;
 typedef struct R3D_ShaderCustom {
   r3d_shader_custom_program_t *program;
   r3d_shader_custom_data_t data;
+  r3d_shader_custom_kind_t kind; // local patch 37
-r3d_shader_custom_t *r3d_shader_custom_alloc(void);
+r3d_shader_custom_t *r3d_shader_custom_alloc(r3d_shader_custom_kind_t kind);
--- src/modules/r3d_shader.c
   r3d_shader_custom_alloc:  if (shader == NULL) return NULL;  shader->kind = kind;
   r3d_shader_custom_clone:  clone->kind = custom->kind;
   r3d_shader_custom_free (programOwner):
-        DELETE_PROGRAM(prepare.cubemapCustomSky.id); DELETE_PROGRAM(scene.geometry.id); … DELETE_PROGRAM(post.screen.id);
+        switch (custom->kind) {
+        case R3D_SHADER_CUSTOM_SURFACE: DELETE_PROGRAM(scene.geometry.id) … DELETE_PROGRAM(scene.decal.id); break;
+        case R3D_SHADER_CUSTOM_SKY:     DELETE_PROGRAM(prepare.cubemapCustomSky.id); break;
+        case R3D_SHADER_CUSTOM_SCREEN:  DELETE_PROGRAM(post.screen.id); break;
+        }
--- src/r3d_surface_shader.c / r3d_sky_shader.c / r3d_screen_shader.c
-    … = r3d_shader_custom_alloc();
+    … = r3d_shader_custom_alloc(R3D_SHADER_CUSTOM_SURFACE / _SKY / _SCREEN);
```

**Verification** (machine A). The same two harness-built exports with `--gl-debug`: `GL_INVALID_VALUE` (id 1281) at unload three times (the per-id limit) on `maps/hysteria` and twice on `maps/voxel-test` before, none after. The `--reload-test` shots of the five maps with surface shaders no longer log `GL_INVALID_VALUE`. `./build.sh test r3d_shader_free` (no map uses a sky or screen shader): a surface, a sky and a screen shader, each with an alias and with one shader of every kind alive as witnesses; it checks the set of live program names (`glIsProgram`, with no program current) and `glGetError`. It passes after the patch and fails on the tree before it with `GL_INVALID_VALUE` for all three kinds. Every map in `maps/` and `tests/models`: 83 shots and 6 box lists ALL-IDENTICAL against the starting tree. `./build.sh`, `--win`, `examples` without warnings; `build/tools/leakcheck` clean.

## Patch 38: R3D runs on WebGL 2 (2026-12-12)

**Why.** A web export ([docs/web-export.md](../../docs/web-export.md) in monolith's repository) draws a map in the browser. WebGL 2 is OpenGL ES 3.0 with GLSL ES 3.00; R3D was written for desktop OpenGL 3.3 and a few extensions. Nothing changes on the desktop: the image is pixel-identical, and the code that runs every frame (`r3d_draw.c`, `r3d_render.c`, `r3d_light.c`, ...) compiles to the same instructions as before; only load-time and creation code differs (`r3d_mesh.c`, `r3d_shader.c`, `r3d_target.c`, `r3d_importer_texture.c`).

**Switch.** None to set. `external/gles/glad.h` (new) replaces `external/glad/glad.h` when the compiler is Emscripten and defines `R3D_WEB`; GLSL ES defines `GL_ES`.

| What WebGL 2 lacks | Change | Files |
|---|---|---|
| Desktop OpenGL's header, 1D textures, cube map arrays as targets, `glDepthRange`, `glDrawBuffer` | `external/gles/glad.h`: `<GLES3/gl3.h>`, the missing enums, and the few calls mapped (1D to 2D, cube array to 2D array with 6 layers per cube) | `external/gles/glad.h`, `CMakeLists.txt` |
| `#version 330 core` | `compile_shader` replaces that line with `shaders/generic/es_prelude.glsl` (version, precisions, `noperspective` as nothing), plus `R3D_DUAL_SOURCE` / `R3D_NO_DEPTH_CLAMP` by extension | `r3d_shader.c`, `es_prelude.glsl` |
| Implicit int-to-float conversions | Written out (`0` to `0.0`, `2*x` to `2.0*x`, `float(...)`): the same values | `vfog_radiance`, `bloom_down`, `denoiser_sparse`, `smaa_blending_weigths`, `ssao`, `ssil` |
| `samplerCubeArray` | `lib/cube_array.glsl`: `CubeArray` types and lookups, the built-ins on the desktop; in ES the face is chosen in the shader and color lookups filter across face edges as a seamless cube map (exact, corners included) | `cube_array.glsl`, `ibl.glsl`, `light.glsl`, `ambient`, `lighting`, `vfog_radiance`, `forward` |
| More than 32 texture units | `r3d_shader_sampler_unit()`: the sampler's number on the desktop, a table (`WEB_SAMPLER_UNITS`) in a web build; bindings are then cached per unit and target | `r3d_shader.c/.h`, `r3d_draw.c` |
| More than 16 textures in a fragment shader (a blended material with 4 samplers) | Only if the browser has fewer units than the variant needs: the BRDF table is computed (`R3D_NO_BRDF_LUT`, Karis' fit; at most 13/255 on the test material) | `env.glsl`, `r3d_shader.c` |
| Rendering to `GL_RGB16F` | `R3D_RENDER_RGB16F` = `GL_RGBA16F` | `r3d_helper.h`, `r3d_env.c`, `r3d_cubemap.c`, `r3d_target.c` |
| 16-bit normals without `EXT_texture_norm16` | `GL_RG32F` | `r3d_target.c` |
| Rendering to a level outside the sampled range | `glTexStorage2D` for the targets; a resize makes new textures and framebuffers | `r3d_target.c` |
| Attachments of different sizes in the completeness check | Checked at the first level all targets of the framebuffer have (on the desktop too; the first real bind attaches again) | `r3d_target.c` |
| Base vertex | `r3d_render_upload_elements` takes the mesh's first vertex and adds it to the indices in a web build | `r3d_render.c/.h`, `r3d_mesh.c` |
| Draws with a freed instance buffer still enabled | Instance attributes are switched off before a draw without instances | `r3d_render.c` |
| Copies between an index buffer and another kind | A grown index buffer is bound as one first | `r3d_render.c` |
| `glMapBufferRange` | `web_map_buffer` / `web_unmap_buffer`: a heap copy, uploaded at the unmap | `r3d_instance.c` |
| Texture swizzle; smaller levels of `GL_SRGB8` | Gray, gray + alpha and RGB images are stored as RGBA | `r3d_image.c` |
| `glColorMaski` | One mask for all decal targets (no other has an alpha in use) | `r3d_draw.c` |
| Filtering a depth texture without compare mode | Nearest filter during the min/max pass; `textureGather` only outside ES | `r3d_draw.c`, `shadow_minmax.frag` |
| Dual-source blending without `WEBGL_blend_func_extended` | `vfog_compose` draws twice (scene × factor, then + light) | `r3d_draw.c`, `vfog_compose.frag`, `r3d_shader.c/.h` |
| `GL_DEPTH_CLAMP` without `EXT_depth_clamp` | `scene.vert` passes the true depth on, `depth.frag` writes it clamped (orthographic maps) | `scene.vert`, `depth.frag` |
| Depth copies with `glCopyTexSubImage3D` | A blit when a shadow array grows | `r3d_light.c` |
| Unused uniform blocks (active in ES), blocks without a buffer, buffers below std140's size | Every block gets its slot after linking; buffers are bound at init and rounded up to 16 bytes | `r3d_shader.c` |
| Unsigned bytes into a signed attribute | Bone indices are `uvec4` in ES | `scene.vert` |
| Threads | The texture importer waits only for threads that started, and loads the images itself when none did (on the desktop too: before, a failed `thrd_create` hung it) | `r3d_importer_texture.c`, `r3d_helper.c` |
| Polygon offset for points and lines, 64-bit timer queries | Left out | `r3d_driver.c` |

`CMakeLists.txt` compiles C as gnu11 under Emscripten (`EM_ASM` in raylib, `fseeko` in assimp's unzip).

**Keep web code inside `#ifdef R3D_WEB`.** A first version shared a few harmless-looking lines with the desktop (a flag in the fog pass, a field in a shader struct, the buffer rounding) and measured +0.04 ms of CPU in `R3D_End` in every one of six pairs.

**If this copy of R3D is refreshed:** a new sampler needs a row in `WEB_SAMPLER_UNITS` (no two samplers of one program on one unit), a new uniform block a row in `link_shader`'s list, a new render target a renderable format in `target_format`, and shared GLSL no implicit conversions: `check_r3d_shaders.py --es` finds those.

**Verification.** (machine A, RTX 4050 Laptop, driver 615.71.09) `check_r3d_shaders.py` and `--es`: every shader and variant. Desktop: every map in `maps/` and the four test packages, every viewpoint and variation, yaw sweeps, a `--reload-test`: 130 shots and 16 box lists ALL-IDENTICAL; frame time equal within noise (`measurements.md`, "Web export"). Browser (Brave 153, headless, 1600 × 900, against the desktop shot): no WebGL error on any map in `maps/`; pictures differ in scattered pixels (numbers: `docs/web-export.md`). With each optional extension hidden, and all three: at most 17/255. A program of its own with decals, an illumination probe, a skinned model, custom sky and screen shaders and SMAA: at most 1/255.

## Patch 39: raylib's default shader and batch setup in the browser (2026-12-12)

**Symptom.** (1) In a web build, what a program draws with raylib's own 3D functions (`DrawCubeWires`, `DrawSphereWires`, ...) is bent, shifted or gone, the more the farther from the origin: a game's door outline disappeared. (2) Every `rlLoadRenderBatch` logs two WebGL errors per buffer in Chromium (`INVALID_VALUE: enableVertexAttribArray` / `vertexAttribPointer: index out of range`).

**Cause.** Both in the vendored raylib, `external/raylib/src/rlgl.h`. (1) `rlLoadShaderDefault`'s OpenGL ES vertex shaders use `precision mediump float`, 16 bits on NVIDIA: positions a few hundred metres out are rounded to 25 cm. (2) `rlLoadRenderBatch` sets up the normal attribute at the location the current shader gives it, and the default shader has none: -1.

**Change.** `precision highp float` in both ES vertex shaders (every ES device has it in the vertex stage; the fragment shaders keep `mediump`: a 4096-pixel-wide texture drawn 1:1 is exact). `rlBatchVertexAttribute` skips locations below 0, for all four attributes. On the desktop the second change only drops a call that failed with `GL_INVALID_VALUE`; the desktop shader is another one.

**Verification** (machine A). A page with a cube, its outline and a wire sphere at (331, 12, -418), text, the wide texture and an extra batch of 3 buffers, against the same program on the desktop: before, 15 007 pixels changed and 6 errors in Brave; after, 0 pixels and none, also in Firefox. Desktop: every map in `maps/` and the test packages, 130 shots and 16 box lists identical. `./build.sh`, `--win`, `--web`, `examples` without warnings of ours; `build/tools/leakcheck` clean.

## Patch 40: the min/max tiles are rebuilt without the fog (2026-12-12)

**Symptom.** With the volumetric fog off (`env volumetricFog.enabled off`, `--off 1`, the low quality presets) the sun disappeared from every surface: the whole sunlit ground was in shadow (hysteria-whitespace `--off 1` differed from the fog-on shot in 9.7 % of the pixels, the ground dark; a scratch ground-plane map in 11.9 %).

**Cause.** `pass_scene_shadow_minmax` returned early with the fog off (`pendingAll = !volumetricFog.enabled`), because only the fog used the tiles; since patch 25 `deferred/ambient.frag` (the sun) reads them whenever the texture exists (`uSunMinMax`), so it read a never-written RG32F texture (zeros: dMin = dMax = 0, `ref > dMax + EPS` => "fully shadowed" for every 16x16-texel block). Proof: a scratch build with `uSunMinMax` forced to 0 gives the correct sun with the fog off (hysteria-whitespace view 1: 4 912 px differ from the fog-on shot, the fog itself; the fixed build: 4 912 px as well); the unmodified base with the fog off differs in 139 198 px. Also `r3d_light_shadow_minmax_take_stale()` was called before the early return on "no map / no layer" and could lose the flag.

**Change.** `pass_scene_shadow_minmax` has no fog gate: the tiles are rebuilt whenever a directional layer was rendered or the array was reallocated; `take_stale` is taken only after the "no map / no layer" return.

Files: `src/r3d_draw.c`.

```diff
--- src/r3d_draw.c  pass_scene_shadow_minmax
-    static bool pendingAll = false;
-    bool all = r3d_light_shadow_minmax_take_stale() || pendingAll;
-    uint32_t layerCount = ...; if (map == 0 || layerCount == 0) return;
-    pendingAll = !R3D.environment.volumetricFog.enabled; if (pendingAll) return;
+    uint32_t layerCount = ...; if (map == 0 || layerCount == 0) return;
+    bool all = r3d_light_shadow_minmax_take_stale();
```

**History.** The first version of this patch (2026-12-12) also replaced the sun's 8-tap Vogel filter with a deterministic one (a tent / fixed 8-tap pattern, softness capped at 3 texels) against the soft-edge stripes. That part was reverted the same day (the developer's decision): the cap changed the look of every map and the stripes have another cause, the texel size of one sun map over the whole range (patch 41). The sun filter is the original again.

**Build pitfall found on the way.** A change only in an `include/*.glsl` file is not picked up by the build (the embed step tracks the shaders, not their includes): `touch` the includers (`grep -rl "wrap/light.glsl\|ubo/light.glsl" shaders`) and rebuild.

**Verification** (machine: Intel i5-10400F desktop, GeForce GTX 1660 Ti, driver 620.85.02). The build with only this fix against the true HEAD build (778c2bb), shots of every viewpoint of every map in `maps/`: fog on 26 of 26 shots 0 px different; fog off 26 of 26 differ (97 to 174 744 px) and show the sun coming back (before the fix every map lost it with the fog off). `--dump-boxes` identical. Not measured: the Windows build (no MinGW on this machine).


## Patch 41: cascaded sun shadow maps in the memory of one map (2026-12-12)

**Symptom.** Soft sun-shadow edges near the camera showed diagonal stripes about one shadow texel wide (hysteria-whitespace at `shadow.size 4096`, `sun.softness 4`, `--pos -5 0 4 --look 45 -55`; the map had worked around it with `shadow.size 8192`, 4x the memory).

**Cause.** One orthographic sun map covers about 3 x `sun.range` around the eye: 7.4 cm texels at 4096 / range 100. `sun.softness` is a radius in texels, and 8 Vogel taps over more than about 2 texels drag the texel staircase across the penumbra. The texels near the eye are far coarser than the eye needs and the texels far away are wasted. (A filter change, patch 40's first version, hid the stripes only by capping the softness: reverted.)

**Change.** The sun has C cascades (`R3D_HINT_SHADOW_DIR_CASCADES`, default 1 = the old code, bit for bit; monolith sets it from `env shadow.cascades`, default 4):
- Layout: the directional array has 2C layers (two tile slots per cascade) of side M = round16(N / sqrt(C)) (`shadow_dir_layer_size()` in `r3d_light.c`), so 2 C M^2 = 2 N^2: the memory of the two N x N layers of before. The sun's softness and texel size use M.
- Push: `R3D_SetPushCascade(k, endDist)` (one-shot: cleared after every public push) before the push of cascade k; cascade 0 pushes the light, k >= 1 records its tile in slot k of the same light (`light_dir_record_cascade`; a call that does not match the last light is ignored with a warning). The app decides the tiles (the runtime's `SunShadowTileSelect` per cascade), so static tiles (patch 7), overlays (patch 35), fades (patch 4) and the min/max tiles (per layer) work unchanged.
- UBO: `Light` gains `shadowCascades`, `cascadeViewProj[3]`, `cascadeLayer`, `cascadeEnd`, `cascadeDepthBias`, `cascadeSlopeBias` (208 -> 464 B; the forward array is 14 852 B, `_Static_assert` under 16 KB in `r3d_shader.h`); `light_block_cascades()` fills them at both block sites (nothing when cascadeCount <= 1).
- Shader: one shared `L_SampleShadowDir(light, Pws, fadeDist, eyeDist, NoL, diskRot)` in `include/wrap/light.glsl` replaces the copies in `ambient.frag` and `vfog_radiance.frag` (net -138 lines); with `shadowCascades <= 1` the arithmetic is the old one. The cascade is picked by the eye distance of the sample (spherical shells: yaw invariant, nothing moves when the camera turns); in the outer 15 % of a cascade (`SHADOW_CASCADE_BAND`) 4 even Vogel taps from cascade k and 4 odd taps from k+1 are mixed with a smoothstep, so there are never more than 8 `texture()` fetches per pixel; the min/max early-out of the layer is skipped in the band. The fog march defines `L_SUN_CASCADE_BLEND false` (no band: it cost the march 13 % and changed ~3 pixels of 1.44 M). The cascade matrices, layers, ends and biases are selected by constant indices (dynamic UBO-array indexing cost the fog march +0.1 ms).
- The app's side (`runtime/monolith_scene.c`): ends `range * 1.8^(k+1-C)`, reach `(0.45 - 0.2 end / range) end`, tile radius `(end + reach) / (1 - 2 * 0.01)`, depth window radius + 50, per-cascade bias scale `(R_k / R_ref)(N / M)(W_ref / W_k)`. At C = 4, range 100, N = 4096 (M = 2048): texels 2.4 / 4.3 / 7.4 / 12.5 cm (the map before: 7.4 cm everywhere; at N = 8192: 1.2 .. 6.3 cm against 3.7 cm).

Files: `include/r3d/r3d_core.h`, `include/r3d/r3d_draw.h`, `include/r3d/r3d_lighting.h` (docs), `src/r3d_core.c`, `src/r3d_draw.c`, `src/modules/r3d_light.c`, `src/modules/r3d_light.h`, `src/modules/r3d_shader.h`, `shaders/include/ubo/light.glsl`, `shaders/include/wrap/light.glsl`, `shaders/deferred/ambient.frag`, `shaders/deferred/vfog_radiance.frag`, `shaders/deferred/lighting.frag`, `shaders/scene/forward.frag`. The diff (`git diff -- submodules/r3d`) is the record; its API and shader surface:

```diff
+ R3D_HINT_SHADOW_DIR_CASCADES                       // r3d_core.h, default 1, clamped 1..R3D_LIGHT_CASCADE_MAX (4)
+ void R3D_SetPushCascade(int cascade, float endDist);   // r3d_draw.h, one-shot
+ r3d_light_data_t: pushCascade, pushCascadeEnd, cascadeEntry, per-light cascadeCount / cascadeEnd[] / cascadeViewProj[] / cascadeLayer[]
+ int shadow_dir_layer_size(void)                   // nearest 16 of N / sqrt(C), >= 16
--- ubo/light.glsl   Light { ...; int shadowTier; +int shadowCascades; mat4 viewProj... clipMax; +mat4 cascadeViewProj[3]; +ivec4 cascadeLayer; +vec4 cascadeEnd, cascadeDepthBias, cascadeSlopeBias; }
--- wrap/light.glsl  +L_ShadowDirMinMax, L_ShadowDirTaps(+Even/Odd), L_CascadeLayer/End/Proj, L_ShadowDirFade, L_SampleShadowDir (one lookup for sun callers)
--- ambient.frag, vfog_radiance.frag   the local copies removed: L_SampleShadowDir(...); vfog: #define L_SUN_CASCADE_BLEND false
```

**Verification** (machine: Intel i5-10400F desktop, GeForce GTX 1660 Ti, driver 620.85.02, Linux 7.3.8; absolute times drifted by ~20 % between rounds, so only paired differences count).
- `check_r3d_shaders.py`: all shaders ok. `./build.sh`, `./build.sh examples`: zero warnings. `--dump-boxes` of every map identical.
- `shadow.cascades 1` against the build with only patch 40: every viewpoint of every map (52 shots, fog on and off): 0 px different.
- Default 4 cascades against the single map (all viewpoints of the four maps, fog on and off): 0 to 10 543 px of 1 440 000 differ per shot, all along shadow edges (details in the report of the change).
- hysteria-whitespace repro at `shadow.size 4096` (`--pos -5 0 4 --look 45 -55`, contrast crop): stripes gone, fog on and off; the 4096 cascaded map equals the 8192 single map visually (<= 0.66 % of pixels differ between 4096 and 8192 cascaded over the 12 viewpoints).
- Cost on hysteria-whitespace at 4096 (one map, patch 40 build, against 4 cascades), `--bench --headless --bench-frames 150`, interleaved A B A B A B: the frame time +21.8 / +7.4 / +7.3 % (the first pair had a slow base), GPU total +23.0 / +10.2 / +9.1 %; `vfog radiance` +0.24 / +0.22 / +0.20 ms (+29 / +25 / +22 %), `ambient` +0.03 / +0.01 / +0.02 ms (+8 / +3 / +5 %); `geometry`, `lights`, `shadow min/max` unchanged. Not measured: the cost of redrawing the near tiles while moving, the Windows build (no MinGW on this machine).


## Patch 42: a PCF radius per sun cascade (2026-12-12)

**Symptom.** With patch 41's default 4 cascades the soft sun edges were no longer the map's: `sun.softness` stayed in texels of the cascade the pixel reads, so on hysteria-whitespace (`shadow.size 4096`, `sun.softness 4`, range 100) the penumbra radius was about 10 cm in cascade 0 (2.4 cm texels), 30 cm before (one map, 7.4 cm texels) and 50 cm in cascade 3 (12.5 cm texels): near shadows 3x sharper, and the edge width jumped at each shell.

**Cause.** One `shadowSoftness` (uv units of the layer) for all cascades, set from cascade 0's map.

**Change.** Each cascade has its own radius: `r3d_light_data_t.cascadeSoftness[k]` = that cascade map's `softness / M` (recorded with its matrix and biases), `Light.cascadeSoftness` (vec4) in the UBO (464 -> 480 B; the forward array 15 376 B, under the 16 KB `_Static_assert`), `L_CascadeSoftness(light, c)` in `include/wrap/light.glsl` (constant selects, like the other cascade fields); `L_ShadowDirMinMax` takes the radius as an argument (the single-map path passes `light.shadowSoftness`, unchanged). The app (`SunShadowMap` in `runtime/monolith_scene.c`) sets each cascade's softness to `sun.softness / texelRatio` (texelRatio = cascade texel / the single map's), and its depth and slope bias to `max(1, texelRatio) * (W_ref / W_k)` times the map's: the PCF radius in metres is the single map's again, so the bias must not shrink with the texels (scaled down, the 12-texel radius of cascade 0 shadowed its own sunlit floor: the lit floor of the repro view 178.9 instead of 191.0 grey levels).

Files: `src/modules/r3d_light.h`, `src/modules/r3d_light.c`, `src/modules/r3d_shader.h`, `src/r3d_draw.c`, `shaders/include/ubo/light.glsl`, `shaders/include/wrap/light.glsl`; the app's side in `runtime/monolith_scene.c`.

```diff
--- r3d_light.h / r3d_shader.h   + float cascadeSoftness[4];      (data: uv units; block: alignas(16), after cascadeSlopeBias)
--- r3d_light.c   light_dir_record_cascade: + sun->cascadeSoftness[k] = map->softness / light_array(DIR, 0)->size;
                  light_dir_push:           + data.cascadeSoftness[0] = data.shadowSoftness;
--- r3d_draw.c    light_block_cascades:     + block->cascadeSoftness[k] = light->cascadeSoftness[k];
--- ubo/light.glsl                          + vec4 cascadeSoftness;
--- wrap/light.glsl
-float L_ShadowDirMinMax(Light light, vec3 projCoords, float compareDepth, int layer, out bool done)
-    float radius = light.shadowSoftness * mapSize + 2.0;
+float L_ShadowDirMinMax(vec3 projCoords, float compareDepth, int layer, float softness, out bool done)
+    float radius = softness * mapSize + 2.0;
+float L_CascadeSoftness(Light light, int c)  { constant select of cascadeSoftness.xyzw }
 cascaded path: the band's even/odd taps and the single-cascade taps and min/max use L_CascadeSoftness(light, k) / (k + 1)
```

**Verification** (machine: Intel i5-10400F desktop, GeForce GTX 1660 Ti, driver 620.85.02). `check_r3d_shaders.py`: all ok; `./build.sh` zero warnings. `shadow.cascades 1` (a scratch copy of hysteria-whitespace): the repro view, viewpoints 1 and 9 byte-identical PNGs against the build before. The repro view (`--pos -5 0 4 --look 45 -55`) against a reference single map at `--shadow 16384 100` with `sun.softness 16` (the same radius in metres, 1.85 cm texels): RMSE 0.0059 for the single 4096 map, 0.0213 for patch 42 without the bias floor, and with it the lit floor 190.7 grey levels (reference 191.0) and a difference image weaker than the single 4096 map's everywhere. Every viewpoint of every map in `maps/` (26), 4 cascades against `shadow.cascades 1`: at most 0.33 % of the pixels differ by more than 8 grey levels (hysteria-whitespace viewpoint 8), mean brightness within 0.04; CaravanGame, monolith and pine_forest 0.00 %. Not done: a benchmark (the shader adds one constant select per sun lookup), the Windows build (no MinGW on this machine). The 8-tap rotated Vogel filter's fine cross-hatch stays in a wide penumbra at any texel size (it is in the 16384 reference too): a filter question, not a resolution one.


## Patch 43: a wide Vogel disk for wide sun cascade radii (2026-12-12)

**Symptom.** After patch 42 a near cascade's PCF radius is about 12 of its texels (hysteria-whitespace, `sun.softness 4` at `shadow.size 4096`: 2.4 cm texels, the single map's 30 cm radius). 8 taps that far apart leave the texel steps and the per-pixel rotation's cross-hatch in the penumbra: in the repro view the penumbra grain (std of the image minus a 5 px box blur) was 2.8 grey levels, more than the single 4096 map's 2.2 (whose stripes were coarser instead).

**Cause.** `SHADOW_SAMPLES` 8 taps over any radius; each hardware compare blends over about one texel, so the taps only overlap up to about 2 to 3 texels of radius.

**Change.** `include/wrap/light.glsl`: a cascade whose radius is more than `SHADOW_WIDE_TEXELS` (3) texels of the layer takes `L_SUN_WIDE_TAPS` (32) taps of a 32-point Vogel disk (`VOGEL_WIDE`, the same spiral `sqrt((i + 0.5) / n)`, angle `i * 2.4`) instead of 8 (`L_SunWide`, `L_ShadowDirTapsWide`); in the cascade blend band each side takes half of its disk (even / odd), so the band is 4 + 4, 16 + 4, 4 + 16 or 16 + 16 taps. Only the cascaded path: `shadowCascades <= 1` and narrow cascades run the 8-tap code unchanged. The fog march defines `L_SUN_WIDE_TAPS 0` (its many steps average the taps; it is the most expensive pass). The disk size is a compile-time choice (16 or 32, both measured below); the developer chose 32 for the smoothest edge.

Files: `shaders/include/wrap/light.glsl`, `shaders/deferred/vfog_radiance.frag`.

```diff
--- wrap/light.glsl
+#ifndef L_SUN_WIDE_TAPS
+#define L_SUN_WIDE_TAPS 32
+#endif
+#define SHADOW_WIDE_TEXELS 3.0
+const vec2 VOGEL_WIDE[32] = ...   (#if 16: VOGEL_WIDE[16])
+float L_ShadowDirTapsWide(vec3 projCoords, float compareDepth, int layer, float softness, mat2 diskRot, int first, int stride)
+bool L_SunWide(float softness)    // L_SUN_WIDE_TAPS > 0 && softness * layer size > SHADOW_WIDE_TEXELS
 L_SampleShadowDir, cascaded path: visA / visB and the single-cascade taps call L_ShadowDirTapsWide when L_SunWide
--- vfog_radiance.frag
+#define L_SUN_WIDE_TAPS 0
```

**Verification** (machine: Intel i5-10400F desktop, GeForce GTX 1660 Ti, driver 620.85.02, Linux 7.3.8). `check_r3d_shaders.py` all ok, `./build.sh` zero warnings, the same build with `L_SUN_WIDE_TAPS 0` gives byte-identical shots to patch 42. `shadow.cascades 1` (scratch copy of hysteria-whitespace): repro view and viewpoints 1, 9 byte-identical to the build before patch 42. Penumbra grain in the repro view (two crops): 8 taps 2.81 / 2.90, 16 taps 1.62 / 1.60, 32 taps 1.04 / 1.03 (the single 4096 map 2.27 / 2.12); the lit floor 190.8 grey levels in all three. Every viewpoint of every map in `maps/` (26), 4 cascades against `shadow.cascades 1`: at most 0.61 % (16 taps) and 0.43 % (32 taps) of the pixels differ by more than 8 grey levels (hysteria-whitespace viewpoint 8: the 8-tap grain of the single map is the difference), mean brightness within 0.04; CaravanGame, monolith and pine_forest 0.00 %. Cost, hysteria-whitespace (4096, 4 cascades), `--bench --headless --bench-frames 150` (screening runs), 3 interleaved rounds 8 / 16 / 32: `ambient` 0.481 / 0.587 / 0.797, 0.479 / 0.589 / 0.797, 0.482 / 0.591 / 0.797 ms (16 taps +0.11 ms, +22 %; 32 taps +0.32 ms, +66 %); GPU total 16 taps +0.127 / +0.079 / +0.139 ms (+2.5 %), 32 taps +0.370 / +0.286 / +0.392 ms (+7.8 %); frame time 16 taps +1.6 / +0.9 / +1.9 %, 32 taps +7.3 / +5.3 / +8.9 %. Not measured: full 600-frame runs, the Windows build (no MinGW on this machine), weaker GPUs (the `ambient` pass is per pixel: its share grows with a slower GPU).


## Patch 44: the wide-cascade taps as an init hint; the min/max test before its fetches (2026-12-13)

**Symptom.** The sun's cascade filter cost every quality preset the same: patch 43 fixed the wide-edge taps at 32 in the shader, and a cascade's radius in its own texels depends only on the cascade count (patch 42: `sun.softness * (R_ref / R_k) * (M / N)`, the shadow map size cancels), so a 2048 low preset took the 32-tap path as often as ultra. The app had no way to lower it. Separately, `L_ShadowDirMinMax` fetched its four min/max tiles before testing whether the PCF footprint fits in 2 x 2 tiles; a wide cascade's footprint often doesn't, and then the fetches were wasted.

**Cause.** `L_SUN_WIDE_TAPS` was a constant of `include/wrap/light.glsl`; R3D compiles its shaders once, so a run time choice needs an init hint. The min/max code computed `covered` only after the fetches (the result didn't need them).

**Change.**
- `R3D_HINT_SHADOW_DIR_WIDE_TAPS` (`include/r3d/r3d_core.h`, `src/r3d_core.c`): 8, 16 or 32 (other values round up), default 32 (patch 43's look). Read at `R3D_Init`.
- `src/modules/r3d_shader.c`, `compile_shader`: every shader gets `#define R3D_SUN_WIDE_TAPS <0|16|32>` right after its `#version` line (`hint_defines`; 0 for 8: the plain 8-tap filter). Desktop: the source is passed as three strings (the `#version` line by length, the define, the rest); web: one more string after the ES prelude's defines. No source is copied.
- `shaders/include/wrap/light.glsl`: `L_SUN_WIDE_TAPS` is `R3D_SUN_WIDE_TAPS` when R3D defines it (a shader that defines `L_SUN_WIDE_TAPS` itself, the fog march with 0, keeps its own). `L_ShadowDirMinMax` returns "not done" before the four `texelFetch` calls when the footprint spans more than 2 x 2 tiles, in shaders with the wide disk (`L_SUN_WIDE_TAPS > 0`) only. Same result in every case. Without the wide disk (the fog march; every shader at 8 taps) the footprint is almost always covered and the branch only delays the fetches: written for every shader it cost the fog march 4.9 % on monolith (1.495 -> 1.568 ms, 3 rounds; the ambient pass gained 1.9 % on hysteria-whitespace), so it is behind `#if L_SUN_WIDE_TAPS > 0`.
- `.claude/skills/shaders/check_r3d_shaders.py --wide-taps 0|16|32` adds the define as R3D does.

monolith uses it through `MS_Quality.shadowTaps` / `MS_LoadOptions.shadowTaps` (`MS_SetInitHints`), next to the new `shadowCascades` / `shadowCascadesOverride`: the presets scale the sun lookup (ultra the map's cascades and 32 taps, high 3 cascades and 16, medium 2 and 16, low 2 and 8).

Files: `include/r3d/r3d_core.h`, `src/r3d_core.c`, `src/modules/r3d_shader.c`, `shaders/include/wrap/light.glsl`.

```diff
--- include/r3d/r3d_core.h
+    R3D_HINT_SHADOW_DIR_WIDE_TAPS,          // 8, 16 or 32; default 32
--- src/r3d_core.c
+    [R3D_HINT_SHADOW_DIR_WIDE_TAPS]          = 32,
+    case R3D_HINT_SHADOW_DIR_WIDE_TAPS:
+        value = value <= 8 ? 8 : value <= 16 ? 16 : 32;
--- src/modules/r3d_shader.c
+static const char* hint_defines(void)     // "\n#define R3D_SUN_WIDE_TAPS 0|16|32"
 compile_shader: desktop  glShaderSource(shader, 3, { source, hint_defines(), body }, { version line length, -1, -1 })
                 web      sources[5]: ES prelude, depth clamp, dual source, hint_defines(), body
--- shaders/include/wrap/light.glsl
 #ifndef L_SUN_WIDE_TAPS
+#ifdef R3D_SUN_WIDE_TAPS
+#define L_SUN_WIDE_TAPS R3D_SUN_WIDE_TAPS
+#else
 #define L_SUN_WIDE_TAPS 32
+#endif
 #endif
 L_ShadowDirMinMax:
-    ... four texelFetch ...
-    bool covered = all(lessThanEqual(t1 - t0, ivec2(1)));
+    bool covered = all(lessThanEqual(t1 - t0, ivec2(1)));
+#if L_SUN_WIDE_TAPS > 0
+    if (!covered) return 0.0;                                  // before the four texelFetch
+#endif
+    ... four texelFetch ...
```

**Verification** (machine: Intel i5-10400F desktop, GeForce GTX 1660 Ti, driver 620.85.02, Linux 7.3.8). `check_r3d_shaders.py` 62/62 for GLSL 3.30 and ES 3.00, each without the define and with `--wide-taps` 0, 16 and 32; `./build.sh` zero warnings. Against the build before (2e8452f): every viewpoint of every map in `maps/` (26) with the default (ultra) and with `shadow.cascades 1`, 52 shots, byte-identical; the repro view and viewpoint 9 of hysteria-whitespace with the fog off (`--off 1`) byte-identical (the min/max reorder changes nothing). Presets (all 26 viewpoints + the repro view): high and medium differ from before in 0.02 % of the pixels on average (at most 0.20 %, by more than 8 grey levels); low as first written, a single map, 1.5 % on average and 10.8 % in the hysteria-whitespace repro view (the single map's penumbra stripes): the developer chose 2 cascades with 8 taps for low (the stripes gone, a fine grain left; +3 % GPU over one map). Bench (`--bench --headless`, 600 frames per viewpoint, `__GL_SYNC_TO_VBLANK=0`, interleaved pairs with the order alternating, base = 2e8452f), hysteria-whitespace, GPU total / `ambient` pass, mean of 2 rounds: low (one map) 1.652 -> 1.388 ms (**-16.0 %**) / 0.480 -> 0.291 ms (-39 %), with 2 cascades +3.2 % over that (1.476 -> 1.523 ms, 2 rounds), so about -13 % against base; medium 2.216 -> 1.864 ms (**-15.9 %**) / 0.726 -> 0.450 ms (-38 %); high 2.540 -> 2.224 ms (**-12.5 %**) / 0.728 -> 0.471 ms (-35 %); `vfog radiance` -16 / -17 / -7 %. Ultra (3 rounds): hysteria-whitespace -1.2 % GPU (`ambient` -1.9 %, the min/max reorder), monolith +0.1 % (noise; `vfog radiance` 1.495 / 1.497 ms). `build/tools/leakcheck` OK; `./build.sh examples` (and `test`) zero warnings; example 01 renders the same pixels as the editor at every preset; the panel's live restart (`--settings-change shadow_cascades=2`, `shadow_taps=16`, `shadow_taps=8`) equals a run started with the setting; `--dump-boxes` of every map unchanged. Not built here: `--win` and `--web` (no MinGW, no Emscripten on this machine).

## Patch 45: the sun's min/max early-out over 3 x 3 tiles, and per side in the cascade band (2026-12-13)

**Symptom.** With 4 cascades (patch 41) the GPU frame took about +23 % on an Intel HD 5500 (pine_forest, ultra, 600-frame interleaved pairs against 65147c4): `ambient` +56 %, `vfog radiance` +52 %. Screening runs split it: 4 cascades with 8 taps brought `ambient` back to the single map's cost, 2 cascades brought `vfog radiance` back (+5 %) although the cascade selection code is the same, so neither the taps' ALU nor the selection was the cost, but pixels that paid taps they didn't need.

**Cause.** `L_ShadowDirMinMax` covers the PCF footprint with 2 x 2 min/max tiles of 16 texels. Cascade 0's radius in its own texels is ~9 at sun.softness 3 with 4 cascades (patch 42: `sun.softness * (R_ref / R_k) * (M / N)`), + 2 for the filter: a span of ~23 texels, which 2 x 2 tiles cover only about half the time. Every lit or shadowed pixel outside the cover paid all its taps: 32 in the ambient pass (patch 43), 8 per fog step. The single map's ~5-texel radius was always covered. The cascade band took no early-out at all (patch 41: "it would need extra tile fetches"), so its pixels always paid both sides' taps.

**Change** (`shaders/include/wrap/light.glsl` only).
- `L_ShadowDirMinMax`: `covered` when the tile span is at most 2 on both axes (3 x 3 tiles; was 1, 2 x 2). The four corner fetches stay; when a span is 2, five more fetch the middle row and column (`tm = min(t0 + 1, t1)`; where only one axis spans 2, some repeat a corner). The early-out stays exact: it fires only where the reference depth is in front of (or behind) every texel of a superset of the footprint, so every tap would return exactly 1 (or 0).
- `L_SampleShadowDir`, cascade band: each side runs `L_ShadowDirMinMax` with its own layer and radius before its half of the taps; a decided side returns exactly its taps' mean (0 or 1), so `mix(visA, visB, b)` is unchanged.

```diff
--- shaders/include/wrap/light.glsl
 L_ShadowDirMinMax:
-    bool covered = all(lessThanEqual(t1 - t0, ivec2(1)));
+    bool covered = all(lessThanEqual(t1 - t0, ivec2(2)));
     ... four corner texelFetch, dMin / dMax ...
+    if (covered && any(greaterThan(t1 - t0, ivec2(1))))
+    {
+        ivec2 tm = min(t0 + 1, t1);
+        ... five texelFetch (tm.x,t0.y) (tm.x,t1.y) (t0.x,tm.y) (t1.x,tm.y) (tm.x,tm.y) into dMin / dMax ...
+    }
 L_SampleShadowDir, band:
-        float visA = L_SunWide(softA) ? ...TapsWide(..., 0, 2) : ...TapsEven(...);
-        float visB = L_SunWide(softB) ? ...TapsWide(..., 1, 2) : ...TapsOdd(...);
+        bool doneA, doneB;
+        float visA = L_ShadowDirMinMax(projA, compareA, layer k, softA, doneA);
+        if (!doneA) visA = L_SunWide(softA) ? ...TapsWide(..., 0, 2) : ...TapsEven(...);
+        float visB = L_ShadowDirMinMax(projB, compareB, layer k + 1, softB, doneB);
+        if (!doneB) visB = L_SunWide(softB) ? ...TapsWide(..., 1, 2) : ...TapsOdd(...);
```

The shaders that include `wrap/light.glsl` (`deferred/ambient.frag`, `deferred/lighting.frag`, `deferred/vfog_radiance.frag`, `scene/forward.frag`) must be touched for the build to embed the new text.

**Verification** (machine: laptop, Intel HD Graphics 5500, Mesa 25.2.8, i5-5300U, Ubuntu 24.04, Linux 6.8). `./build.sh` zero warnings; no shader or GL error in any shot (Mesa compiled every program; `glslangValidator` is not installed on this machine, so `check_r3d_shaders.py` was not run). Against the build before (2bc853d), pine_forest (the only map package checked out here): viewpoints 1-5 at ultra, a yaw sweep 0/60/.../300 from viewpoint 2, viewpoints 1, 2, 5 at low, medium and high, `--shadow-cascades 1`, `--off 1` and a `--reload-test`: 21 shots, all byte-identical. Bench (`--bench --headless`, 600 frames per viewpoint, `__GL_SYNC_TO_VBLANK=0`, pine_forest at ultra, 3 rounds of base 65147c4 / 2bc853d / this patch with the order rotated each round, mean of the 3): frame 102.4 / 124.9 / 112.6 ms, so the cascades' cost falls from +22.0 % to +10.0 % (each round +8.6, +11.7, +9.7 %); GPU total 94.2 / 116.2 / 104.0 ms (+23.3 % -> +10.3 %; one 2bc853d run's GPU total was a timer glitch, left out); `ambient` 15.5 / 24.3 / 20.7 ms, `vfog radiance` 26.3 / 40.0 / 31.4 ms. `--win` and `--web` not built (no MinGW, no Emscripten here); the other maps in `maps/` are not checked out on this machine.

## Patch 46: the fog march carries the sun cascade along its ray (2026-12-13)

**Symptom.** Part of the cascades' cost in `vfog radiance` (patch 41) looked like the per-step cascade choice: every march step took `length(Pws - eye)`, the 3-step count over the cascade ends and the full `L_SampleShadowDir` entry.

**Cause.** The march passed each step to `L_SampleShadowDir`, which chooses the cascade from the eye distance. Along a ray that distance is the march's own `t` and only grows, so the cascade can only move outward.

**Change.**
- `shaders/include/wrap/light.glsl`: the cascade choice is `L_CascadeIndex(light, eyeDist)`, and the cascaded part of `L_SampleShadowDir` is `L_SampleShadowDirCascade(light, Pws, fadeDist, eyeDist, k, NoL, diskRot)` (declared before `L_SampleShadowDir`); `L_SampleShadowDir` calls both, so every other caller runs the same arithmetic.
- `shaders/deferred/vfog_radiance.frag`: `VFog_SunVisibility(Pws, fadeDist, t, inout int k, diskRot)` takes the step's distance `t = tStart + l` and the ray's cascade `k` (0 at the ray's start), advances `k` with `while (k < C - 1 && t > end[k]) k++` and calls `L_SampleShadowDirCascade`; with one map (`shadowCascades <= 1`) it calls `L_SampleShadowDir` as before. The generic loop's sun case (never reached: the sun takes its own branch) keeps its own `sunCascade`.

**Verification** (laptop, Intel HD Graphics 5500, Mesa 25.2.8). `./build.sh` zero warnings, no shader or GL error. Against 27dd15f (patch 45), pine_forest: the same 23 shots as patch 45 (viewpoints at ultra, a yaw sweep, low / medium / high, cascades 1, fog off, reload test), all byte-identical. Mesa's fog program: 2650 -> 2646 SIMD8 instructions (both SIMD8, as was the single map's). Bench (600 frames, pine_forest ultra, A B B A A B, 3 pairs): frame -3.5 / -0.4 / -0.2 ms; the first A run was an outlier (`vfog radiance` 33.0 ms against ~31.4 in every other run), the other two pairs give about -0.3 ms (-0.3 %), `vfog radiance` -0.3 ms: small, at the noise floor. Not run: `glslangValidator`, `--win`, `--web` (not installed here).

## Patch 47: the sun shadow's 2x2 quad mean in the ambient pass; ultra at 16 taps (2026-12-13)

**Symptom.** On hysteria-whitespace (sun.softness 4) the soft sun-shadow edges showed a regular cross-hatch (x-shaped dither) near the camera, strong at the low preset (2 cascades, 8 taps; the developer's own setting on the Intel HD 5500 laptop), finer at ultra. The pattern is fixed to the screen, so when the camera moved it crawled over the world (a shimmer reported as "pixelation" in motion and up close).

**Cause.** Every pixel rotates its Vogel taps by its own interleaved gradient noise (`L_ShadowDebandingMatrix`, `M_HashIGN(gl_FragCoord)`), a pattern meant to be averaged by TAA; R3D has none. A few taps over a radius of several texels (low: ~5.6 texels with 8 taps) leave that noise's structure in the image.

**Change.**
- `shaders/include/wrap/light.glsl`: `L_ShadowQuadMean(v, valid, eyeDist, N)`: the pixel's shadow mixed with the other three pixels of its 2x2 quad, read through fine derivatives (the diagonal one through `dFdx(dFdy(v))`), with tent weights 4 / 2 / 2 / 1 (an equal mean gave the four pixels one value: 2x2 blocks). A neighbour counts only where it took the lookup (`valid`) and lies on the same surface (eye distance within 3 % + 2 cm, normal change below 0.1). `L_DFDX` / `L_DFDY` are `dFdxFine` / `dFdyFine` when `GL_ARB_derivative_control` and `R3D_DERIVATIVE_CONTROL` are defined, else `dFdx` / `dFdy` (a coarse dFdx would give a pixel the other row's neighbour).
- `shaders/deferred/ambient.frag`: `SunLight` returns the shadow unapplied (`shadowOut`, `shadowValid`); `main()` takes the quad mean inside `if (uSunEnabled)` (a uniform: uniform control flow, as derivatives need) and multiplies the sun's diffuse and specular by it.
- `src/modules/r3d_shader.c`, `compile_shader` (desktop): after the `#version` line, `#extension GL_ARB_derivative_control : enable` and `#define R3D_DERIVATIVE_CONTROL` (a driver without the extension only warns). The web path is unchanged (`dFdx`).
- monolith: the ultra preset and an unset `MS_LoadOptions.shadowTaps` take 16 taps instead of 32 (`runtime/monolith_scene.c`): with the quad mean 16 look as smooth as 32 did.

Files: `shaders/include/wrap/light.glsl`, `shaders/deferred/ambient.frag`, `src/modules/r3d_shader.c`.

**Verification** (laptop, Intel HD Graphics 5500, Mesa 25.2.8, i5-5300U). `./build.sh`, `./build.sh examples` zero warnings; no shader or GL error. Look against 747562a, ultra and low, every viewpoint of hysteria-whitespace (12) and pine_forest (5), a near view (`--view 4 --eye -6.95 2.85 7.6`), the repro view (`--pos -5 0 4 --look 45 -55`) and `--off 1`: changes only in soft shadow edges, at most 0.08 % of the pixels by more than 8 grey levels and 0.003 % by more than 24 (the largest, 45, at a small sunlit patch far down the dark hall, smoother after); no line along silhouettes (8x diff images). The cross-hatch is gone at low and ultra (3x zooms, contrast stretched). Bench (`--bench --headless`, 600 frames, hysteria-whitespace views 2, 3, 4, 6, A B B A A B against 747562a): ultra frame -6.7 ms (**-5.3 %**; pairs -8.6 / -5.4 / -6.2 ms), `ambient` 29.0 -> 23.9 ms (-17.6 %); low frame +1.2 ms (**+2.1 %**; pairs +0.9 / +1.8 / +0.8 ms), `ambient` +0.8 ms (the quad mean's derivatives). Not run: `glslangValidator`, `--win`, `--web` (not installed here).

## Patch 48: Full-res stratified quadratic SSAO, separable 3x3 blur, distance fade, R32F depth, and upsample fallback (2026-12-14)

**Symptom.** While walking, SSAO-darkened corners, arches, and balustrades pixelated, crawled, and flickered—even with SSIL and all other effects off—and worsened with distance. Silhouettes also had dark single pixels hopping on a 2-pixel grid.

**Cause.**
- Half-res SSAO read `R3D_TARGET_DEPTH` level 1 (2×2 block min-depth) and coarse pyramid mips (patch 32), plus `R3D_TARGET_NORMAL` level 1 (selector corner normal), snapping corners on a 2-pixel screen grid and mixing orthogonal faces in the depth-only upsample (`sampling.glsl`).
- A per-pixel R2 hash spin with the 8-tap sparse denoiser left screen-fixed noise on creases where normal weights rejected neighbours.
- At distance, `ssRadius` shrank, `ivec2` truncation killed inner taps (`(0,0)`), and `R16F` linear depth quantization (3.125 cm ULP at 32–64 m) exceeded `ssao.bias` (0.03).
- In `sampling.glsl`, when all four low-res neighbours failed the depth test (`wSum < 1e-5`), dividing by `max(wSum, 1e-5)` returned ~0 (black silhouette pinholes).

**Fix.**
- `src/modules/r3d_target.c`: `R3D_TARGET_DEPTH` changed from `FORMAT_R16F` to `FORMAT_R32F`; `R3D_TARGET_SSAO_0/1` `resolutionDiv` changed from `2` to `1` (full resolution).
- `shaders/prepare/ssao.frag`: full-res level 0 depth/normal (`TapMip` removed), 2×2 quad-stratified quadratic radii (`r = R * alpha^2`, weighted by `2 * alpha`) with golden-ratio per-ring rotation (`GOLDEN_ROT`) and symmetric `+o`/`-o` pairs (`pairs = max(2, (sampleCount + 1) / 2)`), `round()` + min 1 px radius, 2×2 phase/spin fading to one shared pattern as `ssRadius` shrinks (`smoothstep(3.0, 10.0, ssRadius)`), and `smoothstep(1.5, 4.5, ssRadius)` sub-pixel distance fade-out.
- `shaders/prepare/ssao_blur.frag` + `src/modules/r3d_shader.h/.c` + `CMakeLists.txt`: 1D separable 3-tap edge-aware blur (`uDirection` `(1,0)` then `(0,1)`, weights `0.5, 1.0, 0.5`, skipping centre re-read) with depth-proportional plane tolerance `0.05 + 0.005 * centerDepth`.
- `src/r3d_draw.c` + `shaders/deferred/ambient.frag`: `pass_prepare_ssao` runs at level 0 and skips pyramid/normal downsample when only SSAO is enabled (`aoTop = ssil ? 1 + R3D_TARGET_AO_MIPS : 1`); `ambient.frag` reads `uSsaoTex` directly with `texelFetch`.
- `shaders/include/lib/sampling.glsl`: nearest-in-depth neighbour fallback when `wSum < 1e-5` (kept for SSIL, SSGI, volumetric fog compose).

Files: `CMakeLists.txt`, `src/modules/r3d_target.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `src/r3d_draw.c`, `shaders/prepare/ssao.frag`, `shaders/prepare/ssao_blur.frag`, `shaders/deferred/ambient.frag`, `shaders/include/lib/sampling.glsl`.

**Verification** (desktop, GTX 1660 Ti, NVIDIA 620.85.02, i5-10400F). `check_r3d_shaders.py` and `--es` pass for `ssao.frag`, `ssao_blur.frag`, `ambient.frag`; `./build.sh` and `./build.sh examples` build with zero warnings; `leakcheck: OK: zero leaks of ours`. Bench (`--bench --headless --bench-still --bench-views 1,5 --bench-frames 100`, monolith map): SSAO 1.352 ms (Canyon) / 0.948 ms (Terrace), mean 1.150 ms, GPU total 7.589 ms. Visual check (`hysteria-whitespace`, `--off 1245`, 1280×720): close-up views 9 & 10 show smooth contact darkening anchored at walls/pillars/balconies with no detached bands; 36 m far-strafe video shows 2×2 blockiness and crawling blobs are gone. Not run: `--win`, `--web` (not installed).


## Patch 49: SSAO blur reads the centre normal once; no clear before the vertical blur (2026-12-15)

**Symptom.** None in the image: two pieces of redundant work in patch 48's SSAO, found by reading the code for its cost on an integrated GPU (Intel HD Graphics 5500: the SSAO pass went from ~7.5 to ~21.6 ms at `--quality low --ao ssao`, 1920 x 1006).

**Cause.**
- `ssao_blur.frag` fetched and decoded the centre normal twice per pass: `V_GetViewNormal(uNormalTex, pixCoord)` and `V_GetWorldNormal(uNormalTex, pixCoord)` read the same texel.
- `pass_prepare_ssao` cleared `R3D_TARGET_SSAO_0` again before the vertical blur. Its sky texels still hold the first clear (the `GL_GREATER` test against the z = 1 screen triangle keeps every pass off them) and the vertical blur rewrites every other texel.

**Fix.**
- `shaders/prepare/ssao_blur.frag`: `cnWorld` first, then `cn = V_GetViewNormal(cnWorld)` (the same `normalize(mat3(uView.view) * n)`).
- `src/r3d_draw.c`: `R3D_TARGET_BIND_LOAD` instead of `R3D_TARGET_BIND_CLEAR` for the vertical blur.

Files: `shaders/prepare/ssao_blur.frag`, `src/r3d_draw.c`.

**Verification** (laptop, Intel HD Graphics 5500, Mesa 25.2.8, i5-5300U). `./build.sh`, `./build.sh examples` zero warnings. Pixel-identical against 5889f43: every viewpoint of pine_forest (5) and hysteria-whitespace (12) at ultra (full SSAO + blur) and low, the raw SSAO buffer (`--output-mode ssao`) of each, and a `--reload-test` (52 pairs, 0 changed pixels); `--dump-boxes` identical. Bench (`--bench --headless --bench-still --bench-views 1,2 --bench-frames 100`, pine_forest, `--quality low --ao ssao --fx ssao.samples=16`, 3 interleaved pairs, screening): SSAO pass -0.73 ms (**-3.2 %**; pairs -0.89 / -0.72 / -0.58), frame within noise. Not run: `glslangValidator`, `--win`, `--web` (not installed here).

## Patch 50: the sun's far shadow map past its range (2026-12-15)

**Symptom.** The sun's shadows end at `sun.range` (full to 75 %, none from 100 %): on a large level (a 1.4 km map at range 100) every building, rock and tree farther than ~75 m from the eye is lit as if nothing cast a shadow, which reads as wrong. Raising the range spreads the cascades' texels over more metres (a near rock's shadow went visibly blurry at 600 m).

**Cause.** Nothing shadows past the last cascade: `L_ShadowDirFade` fades the shadow to 1 by `light.range`, and the cascades are fitted around the eye.

**Fix.** One more directional map, fitted by the app over the whole level and drawn once, read only by the ambient pass (the sun):
- `include/r3d/r3d_draw.h`, `src/r3d_draw.c`: `R3D_SetPushSunFar()`: the next directional push (after the sun and its cascades) is recorded as the sun's far map instead of a light; one-shot, cleared by `r3d_light_set_push_cascade` after every public push.
- `src/modules/r3d_light.h/.c`: `r3d_light_data_t` gets `farViewProj`, `farLayer` (-1: none), `farDepthBias`, `farSlopeBias`, `farSoftness`; `pushFar`, `r3d_light_set_push_far`, `light_dir_record_far` (the last entry must be the sun pushed through the cascade logic, a directional light with a shadow map; otherwise a warning and nothing). The job is queued like any fixed-shadow push, so the min/max pass builds the far layer's tiles when it is drawn.
- `src/modules/r3d_shader.h/.c`, `src/r3d_draw.c` (`pass_deferred_ambient`): uniforms `uSunFarViewProj` and `uSunFar` (depth bias, slope bias, softness in uv, layer; w = -1 without a far map). Not in the light UBO: 80 B more per light would push the forward array over its 16 KB `_Static_assert`.
- `shaders/deferred/ambient.frag`: the uniforms and `#define L_SUN_FAR` before the include.
- `shaders/include/wrap/light.glsl`: the old `L_SampleShadowDir` is `L_SampleShadowDirNear`; `L_SampleShadowFar` (8 taps or the min/max early-out, the edge fade, no opacity); `L_SampleShadowDir` under `L_SUN_FAR` with a far map: past 75 % of the range `near - (1 - d)(1 - far)` = mix(far, edge-faded near, d) with d the near distance fade (in [0, 1]; past the range the near lookups are skipped). The fog march, `lighting.frag` and `forward.frag` don't define `L_SUN_FAR`: unchanged.

The app side (`runtime/monolith_scene.c`): `SunPushFar` (the content bounds, a square `SunShadowBoxMatrix`, `SunFarShadowMap`'s biases and softness), the `sunShadowFar` setting (on in every preset), the cache rules in `Restamp`, `UnitsStamp` and `VarSwitchCaches`; and the cascade split no longer follows a range past 100 m (`CASCADE_NEAR_RANGE`: cascade 0 keeps its 17 m, the ends grow geometrically to the range).

Files: `include/r3d/r3d_draw.h`, `src/r3d_draw.c`, `src/modules/r3d_light.h`, `src/modules/r3d_light.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `shaders/deferred/ambient.frag`, `shaders/include/wrap/light.glsl`.

**Verification** (desktop, see the bench line for the GPU). `./build.sh`, `./build.sh examples` zero warnings; `check_r3d_shaders.py` (GL and `--es`) every shader ok. Far off (`shadow_far = off`): every viewpoint of caravan-game (8), hysteria-whitespace (12), monolith (7) and pine_forest (5), 32 shots, 0 changed pixels against the build before; `--dump-boxes` identical on all four. Far on: hysteria-whitespace 0 px (nothing past 75 m), pine_forest ≤ 240 px of 1 level, caravan-game 258–8579 px, monolith 0–92083 px (the far buildings' window recesses and rocks get shadows; most changed pixels are 1–2 levels of bloom and SSIL spreading them; 50528 pixels darker and 10 lighter by more than 3 on monolith view 7, as the crossfade can only darken). `--reload-test` monolith and caravan-game view 3: identical. A live edit (`--edit-script`, a 80 m wall moved 12 m) redraws the far map. Bench (GTX 1660 Ti, driver 620.85.02, i5-10400F; `--bench --headless --bench-still --bench-frames 150`, ultra, far off against on, 3 interleaved pairs, screening): the `ambient` pass +0.011 ms on caravan-game views 2, 4 (+2.8 %) and +0.020 ms on monolith views 3, 7 (+3.9 %), the same sign in every pair; GPU total and frame time within noise. Memory: one more directional layer (32 MB at ultra's M = 4096). Not run: `--win` (no MinGW here), `--web`; the `Restamp` stamping path (the script runs took the full-upload path).

## Patch 51: no sun shadow where the distance fog hides the surface (2026-12-16)

**Symptom.** On an Intel HD 5500 (Mesa 25.2.8, 1366 × 768, low) patch 50 cost the `ambient` pass +0.52 ms (+7.7 %) over 8 viewpoints of pine_forest (5 of its own, 3 added 120–250 m out), up to +0.88 ms (+15 %) at the far ones, for 1–2 levels of change: its `fog.mode exp2`, `fog.density 0.022` leaves 1/1024 of a surface at 119 m.

**Cause.** The far map is read wherever `fadeDist > 0.75 range`, also where the fog pass then covers the surface completely.

**Fix.** `src/r3d_draw.c`: `sun_far_fog_dist()`, the eye distance past which the distance fog (fog.frag's `FogFactor` of the same distance) leaves less than 1/1024 of the surface (linear: `end - (end - start) / 1024`; exp2: `sqrt(ln 1024) / density`; exp: `ln 1024 / density`; off: `FLT_MAX`), set as `uSunFarFogDist` with the far map (`src/modules/r3d_shader.h/.c`, `shaders/deferred/ambient.frag`). `shaders/include/wrap/light.glsl`: in `L_SampleShadowDir` under `L_SUN_FAR`, with a far map, past 75 % of the range and past that distance the shadow is 1 with no lookup. Without a far map nothing changes. Two versions that were slower on the HD 5500 (the ambient shader is SIMD8 with 5:18 spills there): returning the near path instead (past the range it still samples the last cascade before its fade makes it 1: ambient +0.2 ms at the far views against patch 50) and computing the fog factor in the shader (the `uFog` reads were +4 memory sends per pixel, +50 instructions: again slower than patch 50). The uniform compare is +8 instructions, no sends.

Files: `src/r3d_draw.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `shaders/deferred/ambient.frag`, `shaders/include/wrap/light.glsl`.

```diff
diff --git a/shaders/deferred/ambient.frag b/shaders/deferred/ambient.frag
index f54e24a..0cf8a9a 100644
--- a/shaders/deferred/ambient.frag
+++ b/shaders/deferred/ambient.frag
@@ -74,6 +74,7 @@ uniform bool uSunEnabled;
 uniform bool uSunMinMax;                        //< uShadowDirMinMaxTex is valid
 uniform mat4 uSunFarViewProj;                   //< local patch 50: the sun's far map (uSunFar.w >= 0)
 uniform vec4 uSunFar;                           //< depth bias, slope bias, softness (uv), layer (-1: none)
+uniform float uSunFarFogDist;                   //< local patch 51: no sun shadow past it (the fog hides it)
 
 // Local patch 26: without SSR this pass also does compose.frag's work (scene = radiance +
 // specular): it reads the two targets (emission and the lights pass) and writes the scene
diff --git a/shaders/include/wrap/light.glsl b/shaders/include/wrap/light.glsl
index 33c23ec..db412a0 100644
--- a/shaders/include/wrap/light.glsl
+++ b/shaders/include/wrap/light.glsl
@@ -356,7 +356,8 @@ float L_SampleShadowDirNear(Light light, vec3 Pws, float fadeDist, float eyeDist
 
 #ifdef L_SUN_FAR
 // Local patch 50: the sun's far map at Pws (the includer declares uSunFarViewProj and uSunFar: depth
-// bias, slope bias, PCF radius in uv units, layer), faded out over its own edge, without the opacity
+// bias, slope bias, PCF radius in uv units, layer; patch 51: uSunFarFogDist), faded out over its own
+// edge, without the opacity
 float L_SampleShadowFar(vec3 Pws, float NoL, mat2 diskRot)
 {
     vec4 Pls = uSunFarViewProj * vec4(Pws, 1.0);
@@ -379,9 +380,13 @@ float L_SampleShadowFar(vec3 Pws, float NoL, mat2 diskRot)
 // over the same band, so it alone shadows past the range. The fade d is the near shadow's distance fade
 // (L_ShadowDirFade): near = 1 - d e o (1 - s), so near - (1 - d)(1 - far) = mix(far, 1 - e o (1 - s), d),
 // the crossfade of the edge-faded near shadow and the far one. Past the range the near lookups are skipped.
+// Past uSunFarFogDist (local patch 51: the distance fog leaves less than 1/1024 of the surface there, so no
+// shadow can show) it is 1 without a lookup: the near path past the range still samples the last cascade
+// before its fade makes it 1, which cost more than the far map.
 float L_SampleShadowDir(Light light, vec3 Pws, float fadeDist, float eyeDist, float NoL, mat2 diskRot)
 {
 #ifdef L_SUN_FAR
+    if (uSunFar.w >= 0.0 && fadeDist > light.range * 0.75 && eyeDist > uSunFarFogDist) return 1.0;
     if (uSunFar.w >= 0.0 && fadeDist > light.range * 0.75)
     {
         float d = smoothstep(light.range, light.range * 0.75, fadeDist);
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 6e97aed..4184a58 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -1562,6 +1562,7 @@ bool r3d_shader_load_deferred_ambient(r3d_shader_custom_t* custom)
     GET_LOCATION(ambient, uSunMinMax);
     GET_LOCATION(ambient, uSunFarViewProj);     // local patch 50
     GET_LOCATION(ambient, uSunFar);
+    GET_LOCATION(ambient, uSunFarFogDist);      // local patch 51
 
     // Local patch 26: compose fused
     SET_SAMPLER(ambient, uRadianceTex, R3D_SHADER_SAMPLER_BUFFER_RADIANCE);
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index 3afc944..c4b36f1 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -1179,6 +1179,7 @@ typedef struct {
   r3d_shader_uniform_int_t uSunMinMax;
   r3d_shader_uniform_mat4_t uSunFarViewProj; //< local patch 50: the sun's far map
   r3d_shader_uniform_vec4_t uSunFar;
+  r3d_shader_uniform_float_t uSunFarFogDist; //< local patch 51
   r3d_shader_uniform_sampler_t uRadianceTex; //< local patch 26: compose fused
   r3d_shader_uniform_sampler_t uSpecularTex;
   r3d_shader_uniform_int_t uCompose;
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index df2999e..4565a4d 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -2835,6 +2835,20 @@ static const r3d_light_data_t* deferred_sun(void)
     return NULL;
 }
 
+// Local patch 51: the eye distance past which the distance fog leaves less than 1/1024 of a surface
+// (fog.frag's FogFactor, the same distance), so the ambient pass skips the sun's shadow there
+static float sun_far_fog_dist(void)
+{
+    const R3D_EnvFog* fog = &R3D.environment.fog;
+    const float ln1024 = 6.931472f;
+    switch (fog->mode) {
+    case R3D_FOG_LINEAR: return fog->end - (fog->end - fog->start) / 1024.0f;
+    case R3D_FOG_EXP2: return fog->density > 0.0f ? sqrtf(ln1024) / fog->density : FLT_MAX;
+    case R3D_FOG_EXP: return fog->density > 0.0f ? ln1024 / fog->density : FLT_MAX;
+    default: return FLT_MAX;
+    }
+}
+
 void pass_deferred_lights(void)
 {
     /* --- Setup OpenGL pipeline --- */
@@ -2974,6 +2988,7 @@ void pass_deferred_ambient(r3d_target_t ssaoSource, r3d_target_t ssilSource, r3d
             ? (Vector4){ sun->farDepthBias, sun->farSlopeBias, sun->farSoftness, (float)sun->farLayer }
             : (Vector4){ 0.0f, 0.0f, 0.0f, -1.0f });
         if (far) R3D_SHADER_SET_MAT4(deferred.ambient, uSunFarViewProj, sun->farViewProj);
+        if (far) R3D_SHADER_SET_FLOAT(deferred.ambient, uSunFarFogDist, sun_far_fog_dist());
     }
 
     R3D_RENDER_SCREEN();
```

**Verification** (laptop: Intel HD Graphics 5500 (BDW GT2), Mesa 25.2.8, i5-5300U, on mains). `./build.sh` zero warnings; the ambient shader compiles on Mesa with no GL errors (`INTEL_DEBUG=fs`: 3436 → 3444 instructions, sends and spills unchanged). Shots against patch 50 (1600 × 900): hysteria-whitespace, 12 viewpoints × low and ultra, 0 changed pixels; pine_forest's 5 viewpoints plus 3 at 120–250 m, variations base and winter × low and ultra, 0 to 217 pixels changed by 1–2 levels, one pixel at a tree tip against the sky by 7 (low, view 5); blizzard 0. Bench (`--bench --headless`, full runs, 1366 × 768 headless build, `preset = low`, pine_forest with the 3 far viewpoints, 3 interleaved pairs against patch 50), ambient pass, paired medians: far views −0.19 / −0.58 / −0.92 ms (−2.7 / −8.1 / −15.1 %, the same sign in every pair), the map's own 5 views within ±0.2 ms; all views −0.27 ms (−3.6 %); frame time within the noise (±1 ms between pairs). Not run: `check_r3d_shaders.py` (no glslangValidator on this machine), `--win` (no MinGW), `--web` (no Emscripten), maps/monolith (not on this machine).

## Patch 52: a baked sky-visibility volume dims the ambient light (2026-12-19)

**Symptom.** A corridor deep inside a building, a room with no window, an underground passage: every place no sky reaches is lit by the ambient light (the IBL of the ambient sky) exactly as brightly as the open street (liminal_voxel request 2026-12-19: "Place where light no exists should be dark"). Lowering `ambient.energy` darkens the outdoor shade by the same factor.

**Cause.** R3D's ambient light has no visibility term: `E_ComputeAmbientAndProbes` scales the IBL only by the pixel's occlusion (material AO x SSAO / SSIL x patch 11's distance-field AO), all of which reach a few metres at most.

**Fix.** A second baked world-space volume next to patch 11, read in the ambient pass:
- `include/r3d/r3d_draw.h`, `src/r3d_draw.c`: `R3D_SetSkyVisibility(visibility, w, h, d, min, voxelSize, floor, full)` (an R8 3D texture, trilinear, clamp to edge) and `R3D_ClearSkyVisibility()`; `pass_deferred_ambient` binds it and sets `uSkyVisEnabled`, `uSkyVisMin`, `uSkyVisInvExtent`, `uSkyVisParams` (offset along the normal = one voxel, floor, 1 / full).
- `src/r3d_core.c`: `R3D_Close` clears it.
- `src/modules/r3d_shader.h/.c`: sampler `R3D_SHADER_SAMPLER_SKY_VIS` = 8 (a unit no sampler used: 8 and 9 were free between the omni tiers and the shadow maps; on the web unit 4, a material's ORM map, which the ambient pass doesn't read), the uniforms of the ambient program.
- `shaders/deferred/ambient.frag`: `SkyVisibility(P, N)`: the volume one voxel out along the normal, `mix(floor, 1, clamp(v / full, 0, 1))`, faded to 1 over the outer 1/32 of the volume and 1 outside it; `orm.x *= SkyVisibility(P, N)` after the world AO, so it scales the IBL diffuse and specular like the other occlusion terms. Lights, the sun, emission and SSIL's bounce are not touched.

Without a volume (`uSkyVisEnabled` 0) the shader does what it did: every map without `env skyLight.enabled on` is unchanged. The app side (`runtime/monolith_scene.c`, `BakeSkyVisibility`; the keys `skyLight.*`): the volume's bytes are baked on the CPU from the boxes (two passes of rays through a grid of the boxes: the sky seen directly, then one bounce), see `docs/code/monolith_scene.md`, "Sky light".

Files: `include/r3d/r3d_draw.h`, `src/r3d_draw.c`, `src/r3d_core.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `shaders/deferred/ambient.frag`.

```diff
diff --git a/include/r3d/r3d_draw.h b/include/r3d/r3d_draw.h
index 50394c7..142e241 100644
--- a/include/r3d/r3d_draw.h
+++ b/include/r3d/r3d_draw.h
@@ -274,6 +274,24 @@ R3DAPI void R3D_SetWorldOcclusion(const unsigned char *distance, int w, int h, i
 /** @brief Drops the world occlusion volume (and frees its texture). */
 R3DAPI void R3D_ClearWorldOcclusion(void);
 
+/**
+ * @brief Sets a baked sky-visibility volume for the ambient light.
+ *
+ * Local monolith patch 52 (see patches.md). 'visibility' is a w x h x d grid (x fastest, then y,
+ * then z) of one byte per voxel: how much of the sky (directly or over one bounce) is seen from the
+ * voxel centre, 0 (none: a closed room) to 255 (open sky). Voxel (i, j, k) is centred at
+ * min + (i + 0.5, j + 0.5, k + 0.5) * voxelSize. The ambient pass reads it (trilinear) one voxel out
+ * along each pixel's normal and scales the ambient light (IBL diffuse and specular) by
+ * mix(floor, 1, clamp(v / full, 0, 1)): places that see no sky keep 'floor' of it, places that see
+ * at least 'full' of it keep all. Outside the volume, and near its border, the factor fades to 1.
+ * VRAM: one byte per voxel. The volume stays until the next call or R3D_ClearSkyVisibility().
+ */
+R3DAPI void R3D_SetSkyVisibility(const unsigned char *visibility, int w, int h, int d, Vector3 min, float voxelSize,
+                                 float floor, float full);
+
+/** @brief Drops the sky-visibility volume (and frees its texture). */
+R3DAPI void R3D_ClearSkyVisibility(void);
+
 /**
  * @brief Queues a probe to be rendered for the current frame.
  *
diff --git a/shaders/deferred/ambient.frag b/shaders/deferred/ambient.frag
index 0cf8a9a..b962338 100644
--- a/shaders/deferred/ambient.frag
+++ b/shaders/deferred/ambient.frag
@@ -64,6 +64,13 @@ uniform vec3 uWorldAoInvExtent;     //< 1 / volume size
 uniform vec2 uWorldAoDecode;        //< distance (m) = value * x + y
 uniform float uWorldAoIntensity;
 
+// Local patch 52: baked sky visibility (R3D_SetSkyVisibility)
+uniform sampler3D uSkyVisTex;       //< how much sky a voxel sees, 0 (none) to 1 (open sky)
+uniform bool uSkyVisEnabled;
+uniform vec3 uSkyVisMin;            //< volume corner (world)
+uniform vec3 uSkyVisInvExtent;      //< 1 / volume size
+uniform vec3 uSkyVisParams;         //< offset along the normal (m: one voxel), floor, 1 / full
+
 // Local patch 25: the sun (the first visible directional light, in uLight) is lit here, not
 // in the lights pass, which saves its G-buffer read and its blend into both targets
 uniform sampler2DArrayShadow uShadowDirTex;
@@ -128,6 +135,24 @@ float WorldOcclusion(vec3 P, vec3 N)
     return mix(1.0, ao, inside);
 }
 
+// ================================
+// Sky visibility (local patch 52)
+// ================================
+
+// The ambient light that reaches P: the volume read one voxel out along the normal (so the voxel
+// that decides is in front of the surface, not behind a thin wall), mapped from [0, full] to
+// [floor, 1]. Static (world position and normal only); outside the volume and near its border 1.
+float SkyVisibility(vec3 P, vec3 N)
+{
+    vec3 uvw = (P + N * uSkyVisParams.x - uSkyVisMin) * uSkyVisInvExtent;
+    vec3 edge = min(uvw, 1.0 - uvw);
+    float inside = clamp(min(edge.x, min(edge.y, edge.z)) * 32.0, 0.0, 1.0);
+    if (inside <= 0.0) return 1.0;
+    float v = texture(uSkyVisTex, uvw).r;
+    float sky = mix(uSkyVisParams.y, 1.0, clamp(v * uSkyVisParams.z, 0.0, 1.0));
+    return mix(1.0, sky, inside);
+}
+
 // ================================
 // Sun (local patch 25)
 // ================================
@@ -246,6 +271,11 @@ void main()
         orm.x *= WorldOcclusion(P, N);
     }
 
+    if (uSkyVisEnabled)
+    {
+        orm.x *= SkyVisibility(P, N);
+    }
+
     vec3 diff = vec3(0.0);
     vec3 spec = vec3(0.0);
     E_ComputeAmbientAndProbes(diff, spec, kD, orm.rgb, F0, P, N, V, NoV);
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 4184a58..919727d 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -1552,6 +1552,7 @@ bool r3d_shader_load_deferred_ambient(r3d_shader_custom_t* custom)
     SET_SAMPLER(ambient, uBrdfLutTex, R3D_SHADER_SAMPLER_IBL_BRDF_LUT);
 
     SET_SAMPLER(ambient, uWorldAoTex, R3D_SHADER_SAMPLER_WORLD_AO);
+    SET_SAMPLER(ambient, uSkyVisTex, R3D_SHADER_SAMPLER_SKY_VIS);    // local patch 52
 
     // Local patch 25: the sun
     SET_SAMPLER(ambient, uShadowDirTex, R3D_SHADER_SAMPLER_SHADOW_DIR);
@@ -1573,6 +1574,10 @@ bool r3d_shader_load_deferred_ambient(r3d_shader_custom_t* custom)
     GET_LOCATION(ambient, uWorldAoInvExtent);
     GET_LOCATION(ambient, uWorldAoDecode);
     GET_LOCATION(ambient, uWorldAoIntensity);
+    GET_LOCATION(ambient, uSkyVisEnabled);      // local patch 52
+    GET_LOCATION(ambient, uSkyVisMin);
+    GET_LOCATION(ambient, uSkyVisInvExtent);
+    GET_LOCATION(ambient, uSkyVisParams);
 
     return true;
 }
@@ -2219,6 +2224,7 @@ static const uint8_t WEB_SAMPLER_UNITS[R3D_SHADER_SAMPLER_COUNT] = {
     // Volumes and the cube capture: other targets of the material units
     [R3D_SHADER_SAMPLER_FOG_SUNVOL] = 1,
     [R3D_SHADER_SAMPLER_WORLD_AO] = 2,
+    [R3D_SHADER_SAMPLER_SKY_VIS] = 4,      // (local patch 52: unit 4 is a material's ORM map, not in the ambient pass)
     [R3D_SHADER_SAMPLER_SOURCE_CUBE_0] = 3,
 };
 
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index c4b36f1..886bd1a 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -309,6 +309,9 @@ typedef enum {
   R3D_SHADER_SAMPLER_SHADOW_OMNI_2 = 6,
   R3D_SHADER_SAMPLER_SHADOW_OMNI_3 = 7,
 
+  // Baked sky-visibility volume (local patch 52, see patches.md)
+  R3D_SHADER_SAMPLER_SKY_VIS = 8,
+
   // Shadow maps
   R3D_SHADER_SAMPLER_SHADOW_DIR = 10,
   R3D_SHADER_SAMPLER_SHADOW_SPOT = 11,
@@ -404,6 +407,7 @@ static const GLenum R3D_MOD_SHADER_SAMPLER_TYPES[R3D_SHADER_SAMPLER_COUNT] = {
     [R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX] = GL_TEXTURE_2D_ARRAY,
     [R3D_SHADER_SAMPLER_FOG_SUNVOL] = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_WORLD_AO] = GL_TEXTURE_3D,
+    [R3D_SHADER_SAMPLER_SKY_VIS] = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_BUFFER_SCENE] = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_ALBEDO] = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_NORMAL] = GL_TEXTURE_2D,
@@ -1171,6 +1175,11 @@ typedef struct {
   r3d_shader_uniform_vec3_t uWorldAoInvExtent;
   r3d_shader_uniform_vec2_t uWorldAoDecode;
   r3d_shader_uniform_float_t uWorldAoIntensity;
+  r3d_shader_uniform_sampler_t uSkyVisTex; //< local patch 52
+  r3d_shader_uniform_int_t uSkyVisEnabled;
+  r3d_shader_uniform_vec3_t uSkyVisMin;
+  r3d_shader_uniform_vec3_t uSkyVisInvExtent;
+  r3d_shader_uniform_vec3_t uSkyVisParams;
   r3d_shader_uniform_sampler_t uShadowDirTex; //< local patch 25: the sun
   r3d_shader_uniform_sampler_t uShadowSpotTex;
   r3d_shader_uniform_sampler_t uShadowOmniTex;
diff --git a/src/r3d_core.c b/src/r3d_core.c
index f998d71..31928ce 100644
--- a/src/r3d_core.c
+++ b/src/r3d_core.c
@@ -233,6 +233,7 @@ bool R3D_Init(int resWidth, int resHeight)
 void R3D_Close(void)
 {
     R3D_ClearWorldOcclusion();  // local patch 11
+    R3D_ClearSkyVisibility();   // local patch 52
     r3d_stack_destroy(R3D.stack);
     r3d_texture_quit();
     r3d_target_quit();
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index 4565a4d..06b875a 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -655,6 +655,54 @@ void R3D_ClearWorldOcclusion(void)
     memset(&worldAo, 0, sizeof(worldAo));
 }
 
+// Local patch 52: baked sky-visibility volume, see R3D_SetSkyVisibility()
+static struct {
+    GLuint texture;
+    Vector3 min, invExtent;
+    Vector3 params;         //< offset along the normal (m), floor, 1 / full
+} skyVis;
+
+void R3D_SetSkyVisibility(const unsigned char *visibility, int w, int h, int d, Vector3 min, float voxelSize,
+                          float floor, float full)
+{
+    if (!visibility || w <= 0 || h <= 0 || d <= 0 || voxelSize <= 0.0f || !(full > 0.0f))
+    {
+        R3D_TRACELOG(LOG_WARNING, "R3D_SetSkyVisibility: invalid volume");
+        R3D_ClearSkyVisibility();
+        return;
+    }
+
+    if (skyVis.texture == 0) glGenTextures(1, &skyVis.texture);
+
+    glBindTexture(GL_TEXTURE_3D, skyVis.texture);
+    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
+    r3d_driver_clear_errors();
+    glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, w, h, d, 0, GL_RED, GL_UNSIGNED_BYTE, visibility);
+    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
+    if (r3d_driver_check_error("Sky visibility -> texture upload"))
+    {
+        glBindTexture(GL_TEXTURE_3D, 0);
+        R3D_ClearSkyVisibility();
+        return;
+    }
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
+    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
+    glBindTexture(GL_TEXTURE_3D, 0);
+
+    skyVis.min = min;
+    skyVis.invExtent = (Vector3){ 1.0f / (voxelSize * w), 1.0f / (voxelSize * h), 1.0f / (voxelSize * d) };
+    skyVis.params = (Vector3){ voxelSize, floor < 0.0f ? 0.0f : floor > 1.0f ? 1.0f : floor, 1.0f / full };
+}
+
+void R3D_ClearSkyVisibility(void)
+{
+    if (skyVis.texture != 0) glDeleteTextures(1, &skyVis.texture);
+    memset(&skyVis, 0, sizeof(skyVis));
+}
+
 void R3D_BakeFogSunVisibility(R3D_ShadowMap map, Matrix lightViewProj, BoundingBox region, float voxelSize, int subsamples)
 {
     r3d_light_request_fog_sunvol(&map, lightViewProj, region, voxelSize, subsamples);
@@ -2973,6 +3021,16 @@ void pass_deferred_ambient(r3d_target_t ssaoSource, r3d_target_t ssilSource, r3d
         R3D_SHADER_SET_FLOAT(deferred.ambient, uWorldAoIntensity, worldAo.intensity);
     }
 
+    // Local patch 52: baked sky visibility
+    R3D_SHADER_SET_INT(deferred.ambient, uSkyVisEnabled, skyVis.texture != 0 ? 1 : 0);
+    if (skyVis.texture != 0)
+    {
+        R3D_SHADER_BIND_SAMPLER(deferred.ambient, uSkyVisTex, skyVis.texture);
+        R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisMin, skyVis.min);
+        R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisInvExtent, skyVis.invExtent);
+        R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisParams, skyVis.params);
+    }
+
     // Local patch 25: the sun, see deferred_sun()
     const r3d_light_data_t* sun = deferred_sun();
     R3D_SHADER_SET_INT(deferred.ambient, uSunEnabled, sun != NULL ? 1 : 0);
```

**Verification** (desktop, 16 threads; GPU and driver not recorded by the request session). `./build.sh`, `./build.sh --win`, `./build.sh examples` (and `test`), `./build.sh --web` (R3D's web libraries) zero warnings; the runtime compiles with and without `MS_PATCHED_R3D` and `MONOLITH_EDITOR`; `check_r3d_shaders.py` (GL and `--es`) every shader ok. Every map in `maps/` (hysteria, hysteria-whitespace, liminal_voxel before its edit, monolith, pine_forest, voxel-test; 53 viewpoints plus a yaw sweep 0/60/.../300 from view 1 of each, 89 shots) against the build before (191a3b5): `--dump-boxes` identical, every shot 0 changed pixels except 5 (liminal_voxel views 2, 7, 12, 15 and hysteria-whitespace view 13), which differ just as much between two runs of the old build (animated water and shaders). With the volume (liminal_voxel, `skyLight.voxel 1`, 340 x 120 x 345 voxels, 48 561 boxes): baked in ~1.1 s, two runs pixel-identical; after a live edit (`--edit-script`, a 23-box `repeat` line removed) the volume's bytes equal those of a fresh load of the `--apply-edits` result (FNV hash of both passes), the shots differ in 169 pixels by at most 9 levels near the removed floor (3 pixels without the volume). Not measured: the ambient pass's GPU cost (one trilinear fetch per pixel).


## Patch 53: the sky-visibility read leaves out voxels behind a wall (2026-12-20)

**Symptom.** liminal_voxel (request 2026-12-20 "Sky light still leaks through walls", the third on it): inside a closed room the ceiling along every outer wall, and the inner corner where two outer walls meet, glowed with the street's ambient light, although patch 52's bake already filled wall voxels with their darker side (two app-side fixes in `SkyFillSolid`).

**Cause.** liminal_voxel's walls, floors and roofs are 0.25 m thick on a 0.25 m grid; most of them lie *between* two rows of 1 m voxel centres (a wall at x 25.75..26 between the centres at 25.5 and 26.5), so no voxel is inside them and `SkyFillSolid` never sees them. The ambient pass's trilinear read, one voxel out along the normal, then blends the voxel on the other side of the wall (the street, the roof's top) into the room wherever the point read is within half a voxel of the wall: the ceiling beside the wall and the wall beside the ceiling. One value per voxel can't fix it (darkening the street voxel darkens the street at the wall's foot, the first attempt of the second request).

**Fix.** The app bakes a second grid next to the visibility (`runtime/monolith_scene.c`, `SkyEdges`): per voxel a 16-bit word with, per axis, where boxes cut the segment from its centre to its +axis neighbour's centre (5 bits: 0 = not cut, else k for a cut around (k - 0.5) / 31 of the way). The ambient pass reads the 8 voxels of the trilinear read with `texelFetch` (`SkyVisRead`) and weights each by how little the cuts separate it from the point read: per axis, the 4 edges along it, weighted bilinearly over the other two axes, shut out the voxels on the far side of a cut from the point; the rest are renormalised, with 1/1000 of the plain trilinear value mixed in so a point with no voxel on its side (between two walls closer than a voxel) falls back to it smoothly. Where no edge of the cell is cut the result is the trilinear value. The weights are continuous across cell borders (the shared face's edges and weights agree), so no seams appear where nothing is cut.
- `include/r3d/r3d_draw.h`, `src/r3d_draw.c`: `R3D_SetSkyVisibility` takes `const unsigned short *edges` (NULL: the plain trilinear read, as before), uploaded as an R16UI 3D texture (nearest; `skyVis.edges`), freed by `R3D_ClearSkyVisibility`; `pass_deferred_ambient` sets `uSkyEdgeEnabled` and binds `uSkyEdgeTex`.
- `src/modules/r3d_shader.h/.c`: sampler `R3D_SHADER_SAMPLER_SKY_EDGE` = 9 (free between patch 52's 8 and the shadow maps; on the web unit 3, a material's normal map and the cube capture's source, neither in the ambient pass), the ambient program's two new uniforms.
- `shaders/generic/es_prelude.glsl`: `precision highp usampler3D;` (GLSL ES has no default precision for it).
- `shaders/deferred/ambient.frag`: `SkyVisRead(uvw)`; `SkyVisibility` uses it when `uSkyEdgeEnabled`.

Files: `include/r3d/r3d_draw.h`, `src/r3d_draw.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `shaders/generic/es_prelude.glsl`, `shaders/deferred/ambient.frag`.

```diff
--- a/include/r3d/r3d_draw.h
+++ b/include/r3d/r3d_draw.h
@@ -284,10 +284,18 @@
  * along each pixel's normal and scales the ambient light (IBL diffuse and specular) by
  * mix(floor, 1, clamp(v / full, 0, 1)): places that see no sky keep 'floor' of it, places that see
  * at least 'full' of it keep all. Outside the volume, and near its border, the factor fades to 1.
- * VRAM: one byte per voxel. The volume stays until the next call or R3D_ClearSkyVisibility().
+ *
+ * Local patch 53: 'edges' (may be NULL) is a grid of the same size of one 16-bit word per voxel:
+ * per axis a (x, y, z: 5 bits at bit 5 * a) where geometry cuts the segment from the voxel's centre
+ * to the centre of its +a neighbour, 0 = not cut, else k (1..31) for a cut around (k - 0.5) / 31
+ * of the way. With it the read leaves out the voxels that geometry separates from the point it
+ * reads (a wall or a ceiling thinner than a voxel blends no light from its other side); without it
+ * the read is the plain trilinear one.
+ * VRAM: one byte per voxel, three with 'edges'. The volume stays until the next call or
+ * R3D_ClearSkyVisibility().
  */
-R3DAPI void R3D_SetSkyVisibility(const unsigned char *visibility, int w, int h, int d, Vector3 min, float voxelSize,
-                                 float floor, float full);
+R3DAPI void R3D_SetSkyVisibility(const unsigned char *visibility, const unsigned short *edges, int w, int h, int d,
+                                 Vector3 min, float voxelSize, float floor, float full);
 
 /** @brief Drops the sky-visibility volume (and frees its texture). */
 R3DAPI void R3D_ClearSkyVisibility(void);
--- a/shaders/deferred/ambient.frag
+++ b/shaders/deferred/ambient.frag
@@ -70,6 +70,9 @@
 uniform vec3 uSkyVisMin;            //< volume corner (world)
 uniform vec3 uSkyVisInvExtent;      //< 1 / volume size
 uniform vec3 uSkyVisParams;         //< offset along the normal (m: one voxel), floor, 1 / full
+uniform usampler3D uSkyEdgeTex;     //< local patch 53: per voxel where geometry cuts the segments to its
+                                    //  +x, +y, +z neighbours' centres (5 bits each, 0 = not cut)
+uniform bool uSkyEdgeEnabled;
 
 // Local patch 25: the sun (the first visible directional light, in uLight) is lit here, not
 // in the lights pass, which saves its G-buffer read and its blend into both targets
@@ -139,6 +142,67 @@
 // Sky visibility (local patch 52)
 // ================================
 
+// Local patch 53: the volume at uvw like a trilinear read, but each of the 8 voxels is weighted by
+// how little geometry separates it from the point read. Per axis, the 4 voxel edges along it that
+// geometry cuts (bilinear weights over the other two axes) shut out the voxels on the far side of
+// the cut from the point; the rest are renormalised. A wall or a ceiling thinner than a voxel that
+// lies between two rows of voxel centres then blends no light from its other side into the room.
+// Where no voxel is left (a point between two close walls) it falls back to the trilinear value.
+float SkyVisRead(vec3 uvw)
+{
+    ivec3 dim = textureSize(uSkyVisTex, 0);
+    vec3 g = uvw * vec3(dim) - 0.5;
+    vec3 b = floor(g);
+    vec3 f = g - b;
+    ivec3 i0 = ivec3(b), top = dim - 1;
+
+    float val[8];
+    uint code[8];
+    for (int k = 0; k < 8; k++)
+    {
+        ivec3 c = clamp(i0 + ivec3(k & 1, (k >> 1) & 1, k >> 2), ivec3(0), top);
+        val[k] = texelFetch(uSkyVisTex, c, 0).r;
+        code[k] = (k == 7) ? 0u : texelFetch(uSkyEdgeTex, c, 0).r;   // (voxel 7 owns none of the 12 edges)
+    }
+
+    // shutLo[a] / shutHi[a]: how much of the low / high side along axis a the cuts hide from the point
+    vec3 shutLo = vec3(0.0), shutHi = vec3(0.0);
+    for (int k = 0; k < 8; k++)
+    {
+        ivec3 o = ivec3(k & 1, (k >> 1) & 1, k >> 2);
+        for (int a = 0; a < 3; a++)
+        {
+            if (o[a] != 0) continue;    // the edge along a starts at the low voxel
+            uint q = (code[k] >> uint(5 * a)) & 31u;
+            if (q == 0u) continue;
+            float w = 1.0;
+            for (int e = 0; e < 3; e++)
+            {
+                if (e != a) w *= (o[e] != 0) ? f[e] : 1.0 - f[e];
+            }
+            float t = (float(q) - 0.5) / 31.0;
+            if (f[a] < t) shutHi[a] += w;
+            else shutLo[a] += w;
+        }
+    }
+
+    float sum = 0.0, acc = 0.0, tri = 0.0;
+    for (int k = 0; k < 8; k++)
+    {
+        ivec3 o = ivec3(k & 1, (k >> 1) & 1, k >> 2);
+        float w = 1.0, open = 1.0;
+        for (int a = 0; a < 3; a++)
+        {
+            w *= (o[a] != 0) ? f[a] : 1.0 - f[a];
+            open *= 1.0 - clamp((o[a] != 0) ? shutHi[a] : shutLo[a], 0.0, 1.0);
+        }
+        tri += w * val[k];
+        sum += w * open;
+        acc += w * open * val[k];
+    }
+    return (acc + 1e-3 * tri) / (sum + 1e-3);
+}
+
 // The ambient light that reaches P: the volume read one voxel out along the normal (so the voxel
 // that decides is in front of the surface, not behind a thin wall), mapped from [0, full] to
 // [floor, 1]. Static (world position and normal only); outside the volume and near its border 1.
@@ -148,7 +212,7 @@
     vec3 edge = min(uvw, 1.0 - uvw);
     float inside = clamp(min(edge.x, min(edge.y, edge.z)) * 32.0, 0.0, 1.0);
     if (inside <= 0.0) return 1.0;
-    float v = texture(uSkyVisTex, uvw).r;
+    float v = uSkyEdgeEnabled ? SkyVisRead(uvw) : texture(uSkyVisTex, uvw).r;
     float sky = mix(uSkyVisParams.y, 1.0, clamp(v * uSkyVisParams.z, 0.0, 1.0));
     return mix(1.0, sky, inside);
 }
--- a/shaders/generic/es_prelude.glsl
+++ b/shaders/generic/es_prelude.glsl
@@ -17,6 +17,7 @@
 precision highp sampler2D;
 precision highp usampler2D;
 precision highp sampler3D;
+precision highp usampler3D;     // (local patch 53: the sky visibility's edge words)
 precision highp samplerCube;
 precision highp sampler2DArray;
 precision highp sampler2DArrayShadow;
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -1553,6 +1553,7 @@
 
     SET_SAMPLER(ambient, uWorldAoTex, R3D_SHADER_SAMPLER_WORLD_AO);
     SET_SAMPLER(ambient, uSkyVisTex, R3D_SHADER_SAMPLER_SKY_VIS);    // local patch 52
+    SET_SAMPLER(ambient, uSkyEdgeTex, R3D_SHADER_SAMPLER_SKY_EDGE);  // local patch 53
 
     // Local patch 25: the sun
     SET_SAMPLER(ambient, uShadowDirTex, R3D_SHADER_SAMPLER_SHADOW_DIR);
@@ -1578,6 +1579,7 @@
     GET_LOCATION(ambient, uSkyVisMin);
     GET_LOCATION(ambient, uSkyVisInvExtent);
     GET_LOCATION(ambient, uSkyVisParams);
+    GET_LOCATION(ambient, uSkyEdgeEnabled);     // local patch 53
 
     return true;
 }
@@ -2225,6 +2227,8 @@
     [R3D_SHADER_SAMPLER_FOG_SUNVOL] = 1,
     [R3D_SHADER_SAMPLER_WORLD_AO] = 2,
     [R3D_SHADER_SAMPLER_SKY_VIS] = 4,      // (local patch 52: unit 4 is a material's ORM map, not in the ambient pass)
+    [R3D_SHADER_SAMPLER_SKY_EDGE] = 3,     // (local patch 53: unit 3 is a material's normal map and the cube capture's source,
+                                           //  neither in the ambient pass)
     [R3D_SHADER_SAMPLER_SOURCE_CUBE_0] = 3,
 };
 
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -311,6 +311,7 @@
 
   // Baked sky-visibility volume (local patch 52, see patches.md)
   R3D_SHADER_SAMPLER_SKY_VIS = 8,
+  R3D_SHADER_SAMPLER_SKY_EDGE = 9,     //< local patch 53: its edge words (R16UI)
 
   // Shadow maps
   R3D_SHADER_SAMPLER_SHADOW_DIR = 10,
@@ -408,6 +409,7 @@
     [R3D_SHADER_SAMPLER_FOG_SUNVOL] = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_WORLD_AO] = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_SKY_VIS] = GL_TEXTURE_3D,
+    [R3D_SHADER_SAMPLER_SKY_EDGE] = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_BUFFER_SCENE] = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_ALBEDO] = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_NORMAL] = GL_TEXTURE_2D,
@@ -1180,6 +1182,8 @@
   r3d_shader_uniform_vec3_t uSkyVisMin;
   r3d_shader_uniform_vec3_t uSkyVisInvExtent;
   r3d_shader_uniform_vec3_t uSkyVisParams;
+  r3d_shader_uniform_sampler_t uSkyEdgeTex; //< local patch 53
+  r3d_shader_uniform_int_t uSkyEdgeEnabled;
   r3d_shader_uniform_sampler_t uShadowDirTex; //< local patch 25: the sun
   r3d_shader_uniform_sampler_t uShadowSpotTex;
   r3d_shader_uniform_sampler_t uShadowOmniTex;
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -658,12 +658,13 @@
 // Local patch 52: baked sky-visibility volume, see R3D_SetSkyVisibility()
 static struct {
     GLuint texture;
+    GLuint edges;           //< local patch 53: R16UI, 0 = none
     Vector3 min, invExtent;
     Vector3 params;         //< offset along the normal (m), floor, 1 / full
 } skyVis;
 
-void R3D_SetSkyVisibility(const unsigned char *visibility, int w, int h, int d, Vector3 min, float voxelSize,
-                          float floor, float full)
+void R3D_SetSkyVisibility(const unsigned char *visibility, const unsigned short *edges, int w, int h, int d,
+                          Vector3 min, float voxelSize, float floor, float full)
 {
     if (!visibility || w <= 0 || h <= 0 || d <= 0 || voxelSize <= 0.0f || !(full > 0.0f))
     {
@@ -692,6 +693,36 @@
     glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
     glBindTexture(GL_TEXTURE_3D, 0);
 
+    // Local patch 53: the edge words (integer texture: read with texelFetch only)
+    if (edges)
+    {
+        if (skyVis.edges == 0) glGenTextures(1, &skyVis.edges);
+        glBindTexture(GL_TEXTURE_3D, skyVis.edges);
+        glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
+        r3d_driver_clear_errors();
+        glTexImage3D(GL_TEXTURE_3D, 0, GL_R16UI, w, h, d, 0, GL_RED_INTEGER, GL_UNSIGNED_SHORT, edges);
+        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
+        if (r3d_driver_check_error("Sky visibility edges -> texture upload"))
+        {
+            glDeleteTextures(1, &skyVis.edges);
+            skyVis.edges = 0;
+        }
+        else
+        {
+            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
+            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
+            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
+            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
+            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
+        }
+        glBindTexture(GL_TEXTURE_3D, 0);
+    }
+    else if (skyVis.edges != 0)
+    {
+        glDeleteTextures(1, &skyVis.edges);
+        skyVis.edges = 0;
+    }
+
     skyVis.min = min;
     skyVis.invExtent = (Vector3){ 1.0f / (voxelSize * w), 1.0f / (voxelSize * h), 1.0f / (voxelSize * d) };
     skyVis.params = (Vector3){ voxelSize, floor < 0.0f ? 0.0f : floor > 1.0f ? 1.0f : floor, 1.0f / full };
@@ -700,6 +731,7 @@
 void R3D_ClearSkyVisibility(void)
 {
     if (skyVis.texture != 0) glDeleteTextures(1, &skyVis.texture);
+    if (skyVis.edges != 0) glDeleteTextures(1, &skyVis.edges);     // local patch 53
     memset(&skyVis, 0, sizeof(skyVis));
 }
 
@@ -3029,6 +3061,9 @@
         R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisMin, skyVis.min);
         R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisInvExtent, skyVis.invExtent);
         R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisParams, skyVis.params);
+        // Local patch 53: the read that doesn't cross walls
+        R3D_SHADER_SET_INT(deferred.ambient, uSkyEdgeEnabled, skyVis.edges != 0 ? 1 : 0);
+        if (skyVis.edges != 0) R3D_SHADER_BIND_SAMPLER(deferred.ambient, uSkyEdgeTex, skyVis.edges);
     }
 
     // Local patch 25: the sun, see deferred_sun()
```

**Verification.** See patch 54 (one request, verified together).

## Patch 54: the sun shadow looked up out along the normal in the ambient pass (2026-12-20)

**Symptom.** liminal_voxel (the same request): with patch 53 the ceiling no longer glowed, but the top 25 cm of the room's sunward inner walls, right under the 0.25 m roof, stayed lit. It is the sun (gone with effect toggle 6), not the sky light.

**Cause.** The sun's biases are fractions of the static tiles' depth window, about 400 m deep (2 x the fit radius of range 100 + `TILE_Z_EXTENSION`), so the map's (R3D's default) 0.0001 + 0.0015 x (1 - NoL) are 0.3-0.5 m on a wall the sun strikes at NoL 0.3-0.55. A receiver closer than that, along the light, to the occluder's stored (back) face is lit: the wall just under a thin roof. The slope bias can't simply be lowered: `sun.softness 8` (a 30 cm penumbra) makes the PCF disk so wide that a sloped receiver shadows itself across it (slope bias 0.0003 alone darkened the sunlit ground in 10 of 24 viewpoints by up to 37 levels).

**Fix.** `R3D_SetSunNormalOffset(metres)` (`include/r3d/r3d_draw.h`, `src/r3d_draw.c`): the ambient pass's sun (patch 25) samples its shadow at P + N x metres (`uSunNormalOffset`, `shaders/deferred/ambient.frag`; the uniform in `src/modules/r3d_shader.h/.c`). An offset of o keeps a disk of radius r off the receiver's own plane when o >= r sin(theta), whatever the slope, so the biases can be small; a wall under a roof is offset into the room, still under the roof. 0 (the default, and what the app sets for every map without `sun.normalOffset`) samples at P: unchanged. Other callers (the fog march, forward shaders, the lights pass) are untouched.

Files: `include/r3d/r3d_draw.h`, `src/r3d_draw.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`, `shaders/deferred/ambient.frag`.

```diff
--- a/include/r3d/r3d_draw.h
+++ b/include/r3d/r3d_draw.h
@@ -300,6 +300,16 @@
 /** @brief Drops the sky-visibility volume (and frees its texture). */
 R3DAPI void R3D_ClearSkyVisibility(void);
 
+/**
+ * @brief Sets how far out along the surface normal the deferred ambient pass looks up the sun's shadow.
+ *
+ * Local monolith patch 54 (see patches.md). The sun (lit in the ambient pass, local patch 25) samples
+ * its shadow at P + N * metres instead of at P. A soft shadow's wide PCF disk otherwise needs a large
+ * slope bias so a sloped receiver doesn't shadow itself, and that bias, in metres, lets the sun through
+ * roofs and walls thinner than it; the offset keeps the disk off the receiver's own surface with small
+ * biases instead. 0 (the default) samples at P, as R3D does. Kept until the next call.
+ */
+R3DAPI void R3D_SetSunNormalOffset(float metres);
 
 /**
  * @brief Queues a probe to be rendered for the current frame.
--- a/shaders/deferred/ambient.frag
+++ b/shaders/deferred/ambient.frag
@@ -85,6 +85,7 @@
 uniform mat4 uSunFarViewProj;                   //< local patch 50: the sun's far map (uSunFar.w >= 0)
 uniform vec4 uSunFar;                           //< depth bias, slope bias, softness (uv), layer (-1: none)
 uniform float uSunFarFogDist;                   //< local patch 51: no sun shadow past it (the fog hides it)
+uniform float uSunNormalOffset;                 //< local patch 54: the sun shadow is looked up this far out along N (m)
 
 // Local patch 26: without SSR this pass also does compose.frag's work (scene = radiance +
 // specular): it reads the two targets (emission and the lights pass) and writes the scene
@@ -256,7 +257,8 @@
     {
         mat2 diskRot = L_ShadowDebandingMatrix(gl_FragCoord.xy);
         float eyeDist = length(P - uView.position);
-        shadowOut = L_SampleShadowDir(uLight, P, eyeDist, eyeDist, NoL, diskRot);
+        // Local patch 54: looked up uSunNormalOffset out along the normal (0: at P, as R3D does)
+        shadowOut = L_SampleShadowDir(uLight, P + N * uSunNormalOffset, eyeDist, eyeDist, NoL, diskRot);
         shadowValid = 1.0;
     }
 
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -1565,6 +1565,7 @@
     GET_LOCATION(ambient, uSunFarViewProj);     // local patch 50
     GET_LOCATION(ambient, uSunFar);
     GET_LOCATION(ambient, uSunFarFogDist);      // local patch 51
+    GET_LOCATION(ambient, uSunNormalOffset);    // local patch 54
 
     // Local patch 26: compose fused
     SET_SAMPLER(ambient, uRadianceTex, R3D_SHADER_SAMPLER_BUFFER_RADIANCE);
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -1193,6 +1193,7 @@
   r3d_shader_uniform_mat4_t uSunFarViewProj; //< local patch 50: the sun's far map
   r3d_shader_uniform_vec4_t uSunFar;
   r3d_shader_uniform_float_t uSunFarFogDist; //< local patch 51
+  r3d_shader_uniform_float_t uSunNormalOffset; //< local patch 54
   r3d_shader_uniform_sampler_t uRadianceTex; //< local patch 26: compose fused
   r3d_shader_uniform_sampler_t uSpecularTex;
   r3d_shader_uniform_int_t uCompose;
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -728,6 +728,14 @@
     skyVis.params = (Vector3){ voxelSize, floor < 0.0f ? 0.0f : floor > 1.0f ? 1.0f : floor, 1.0f / full };
 }
 
+// Local patch 54: the sun shadow's lookup offset along the normal, see R3D_SetSunNormalOffset()
+static float sunNormalOffset;
+
+void R3D_SetSunNormalOffset(float metres)
+{
+    sunNormalOffset = (metres > 0.0f) ? metres : 0.0f;
+}
+
 void R3D_ClearSkyVisibility(void)
 {
     if (skyVis.texture != 0) glDeleteTextures(1, &skyVis.texture);
@@ -3082,6 +3090,7 @@
             : (Vector4){ 0.0f, 0.0f, 0.0f, -1.0f });
         if (far) R3D_SHADER_SET_MAT4(deferred.ambient, uSunFarViewProj, sun->farViewProj);
         if (far) R3D_SHADER_SET_FLOAT(deferred.ambient, uSunFarFogDist, sun_far_fog_dist());
+        R3D_SHADER_SET_FLOAT(deferred.ambient, uSunNormalOffset, sunNormalOffset);     // local patch 54
     }
 
     R3D_RENDER_SCREEN();
```

**Verification (patches 53 and 54).** `check_r3d_shaders.py` (desktop and `--es`) ok; `./build.sh`, `./build.sh --win`, `./build.sh examples` zero warnings; `./build.sh --web` not run (no Emscripten on this machine). Every map but liminal_voxel (the only one with `skyLight.enabled on` or `sun.normalOffset`): shots of its viewpoints old build against new are pixel-identical and box dumps identical. liminal_voxel with `sun.depthBias 0.00003`, `sun.slopeBias 0.0003`, `sun.normalOffset 0.15`: the request's view goes from lit ceiling edges, a lit corner and a lit wall top to an evenly dark closed room; 24 viewpoints old against new: interiors darker near walls, sunlit ground and shadow edges outdoors up to ~17 levels brighter on 0-3 % of the pixels (the old slope bias let the wide disk shadow flat ground a little), no acne. `--reload-test` into liminal_voxel equals a plain shot. `build/tools/leakcheck`: OK, zero leaks of ours.

## Patch 55: a dim fill from clipped lamps on what they don't hit directly (2026-12-23)

**Symptom.** In lit rooms of liminal_voxel the sides of furniture, counters, bench legs and pillars turned away from the lamp were flat black while the floor beside them was lit: props read as black boxes.

**Cause.** A spot or omni light adds nothing where N.L <= 0 or in its shadow, and there is no indirect light from lamps (SSIL adds little). What is left is the ambient IBL, which the sky-visibility volume (patch 52) takes to a few percent in a closed room; the ACES toe turns that into black.

**Fix.** `R3D_SetLightFill(strength)` (`include/r3d/r3d_lighting.h`, `src/modules/r3d_light.c`): a light pushed with a clip box (patch 16), spot or omni, carries `fill`; the lights pass and the forward shader add albedo x colour x energy x (1 - metalness) x distance and cone falloff x fill x (1 - N.L x shadow) to the diffuse light (N.L x shadow taken as 0 where turned away). Faces lit head on get nothing extra; outside the clip box and beyond the range the light still adds exactly 0, so the stencil, scissor and discard optimisations (patches 22, 23, 31) hold. A light without a clip box gets no fill (nothing would stop it at a wall). The member sits in the free 4 bytes before `clipMin`, so the uniform block's size and layout are unchanged. 0 (the default) lights as before.

Files: `include/r3d/r3d_lighting.h`, `src/modules/r3d_light.h`, `src/modules/r3d_light.c`, `src/modules/r3d_shader.h`, `src/r3d_draw.c`, `shaders/include/ubo/light.glsl`, `shaders/deferred/lighting.frag`, `shaders/scene/forward.frag`.

```diff
diff --git a/include/r3d/r3d_lighting.h b/include/r3d/r3d_lighting.h
index 1532aa0..a35e5ab 100644
--- a/include/r3d/r3d_lighting.h
+++ b/include/r3d/r3d_lighting.h
@@ -158,6 +158,18 @@ R3DAPI bool R3D_IsShadowMapValid(R3D_ShadowMap shadowMap);
  */
 R3DAPI void R3D_DrawLightDebug(R3D_Light light);
 
+/**
+ * @brief Gives every clipped spot and omni light a dim diffuse fill.
+ *
+ * Local monolith patch 55 (see patches.md). Direct light alone leaves a face turned away from its lamp,
+ * or one in the lamp's shadow, black. With a fill such a surface gets albedo x light colour x energy x
+ * the light's distance (and cone) falloff x strength, fading to nothing where the light strikes head on;
+ * only inside the light's clip box and range, and without specular. A light without a clip box gets none
+ * (nothing would stop its fill at a wall), and neither does a directional light. 0 (the default) lights
+ * as R3D does. Applies to the lights pushed after the call, kept until the next call.
+ */
+R3DAPI void R3D_SetLightFill(float strength);
+
 #ifdef __cplusplus
 } // extern "C"
 #endif
diff --git a/shaders/deferred/lighting.frag b/shaders/deferred/lighting.frag
index 5c3016e..da9af35 100644
--- a/shaders/deferred/lighting.frag
+++ b/shaders/deferred/lighting.frag
@@ -110,13 +110,29 @@ void main()
 
     float NoL = dot(N, L);
 
-    if (NoL <= 0.0) UNLIT();
+    /* Local patch 55: a light with a fill also reaches what it doesn't hit directly */
+
+    if (NoL <= 0.0 && uLight.fill <= 0.0) UNLIT();
 
     /* Sample albedo and ORM buffers */
 
     vec3 albedo = texelFetch(uAlbedoTex, pixCoord, 0).rgb;
     vec4 orm = texelFetch(uOrmTex, pixCoord, 0);
 
+    if (NoL <= 0.0) // only with a fill (local patch 55)
+    {
+        float reach = pow(1.0 - clamp(Ldist / uLight.range, 0.0, 1.0), uLight.falloff);
+        if (uLight.type == LIGHT_SPOT)
+        {
+            float theta = dot(L, -uLight.direction);
+            float epsilon = (uLight.innerCutOff - uLight.outerCutOff);
+            reach *= smoothstep(0.0, 1.0, (theta - uLight.outerCutOff) / epsilon);
+        }
+        FragRadiance = vec4(albedo * (uLight.color * uLight.energy) * (1.0 - orm.b) * (uLight.fill * reach), 1.0);
+        FragSpecular = vec4(0.0);
+        return;
+    }
+
     /* Compute view direction and the dot product of the normal and view direction */
 
     vec3 V = normalize(uView.position - P);
@@ -161,6 +177,8 @@ void main()
         shadow *= smoothstep(0.0, 1.0, (theta - uLight.outerCutOff) / epsilon);
     }
 
+    float reach = shadow; // attenuation and cone, without the shadow map (local patch 55)
+
     if (uLight.shadowLayer >= 0 && uLight.shadowOpacity != 0.0 && shadow > 1e-4)
     {
         mat2 diskRot = L_ShadowDebandingMatrix(gl_FragCoord.xy);
@@ -178,5 +196,11 @@ void main()
     /* Compute final lighting contribution */
 
     FragRadiance = vec4(diff * shadow, 1.0);
+
+    /* Local patch 55: the fill, strongest where the light strikes least (at a grazing angle or in shadow);
+       it joins the value of the faces turned away above at NoL = 0 */
+
+    if (uLight.fill > 0.0)
+        FragRadiance.rgb += albedo * lightColE * (1.0 - orm.b) * (uLight.fill * (reach - NoL * shadow));
     FragSpecular = vec4(spec * shadow, 1.0);
 }
diff --git a/shaders/include/ubo/light.glsl b/shaders/include/ubo/light.glsl
index c19bc85..f41a605 100644
--- a/shaders/include/ubo/light.glsl
+++ b/shaders/include/ubo/light.glsl
@@ -31,6 +31,7 @@ struct Light {
     int type;
     int shadowTier;         //< omni cube tier, 0 = full size (local patch 34)
     int shadowCascades;     //< cascades of a sun, 0 or 1 = not cascaded (local patch 41)
+    float fill;             //< diffuse fill on what the light doesn't hit directly (local patch 55)
     vec3 clipMin;           //< world-space clip box (local patch 16); +-1e30 without one
     vec3 clipMax;
     mat4 cascadeViewProj[3]; //< cascade k (1..3) = [k-1]; cascade 0 is viewProj
diff --git a/shaders/scene/forward.frag b/shaders/scene/forward.frag
index cb2a273..9ed83dd 100644
--- a/shaders/scene/forward.frag
+++ b/shaders/scene/forward.frag
@@ -142,7 +142,21 @@ void main()
         vec3 L = (light.type == LIGHT_DIR) ? -light.direction : Ldelta / max(Ldist, 1e-4);
         float NoL = dot(N, L);
 
-        if (NoL <= 0.0) continue;
+        /* Local patch 55: a light with a fill also reaches what it doesn't hit directly */
+
+        if (NoL <= 0.0)
+        {
+            if (light.fill <= 0.0) continue;
+            float reachAway = pow(1.0 - clamp(Ldist / light.range, 0.0, 1.0), light.falloff);
+            if (light.type == LIGHT_SPOT)
+            {
+                float theta = dot(L, -light.direction);
+                float epsilon = (light.innerCutOff - light.outerCutOff);
+                reachAway *= smoothstep(0.0, 1.0, (theta - light.outerCutOff) / epsilon);
+            }
+            diff += light.color * light.energy * dielectric * (light.fill * reachAway);
+            continue;
+        }
 
         /* Compute the halfway vector between the view and light directions */
 
@@ -182,6 +196,8 @@ void main()
             shadow *= smoothstep(0.0, 1.0, (theta - light.outerCutOff) / epsilon);
         }
 
+        float reach = shadow; // attenuation and cone, without the shadow map (local patch 55)
+
         if (light.shadowLayer >= 0 && light.shadowOpacity != 0.0 && shadow > 1e-4)
         {
             switch (light.type)
@@ -196,6 +212,8 @@ void main()
 
         diff += diffLight * shadow;
         spec += specLight * shadow;
+
+        if (light.fill > 0.0) diff += lightColE * dielectric * (light.fill * (reach - NoL * shadow));
     }
 
     /* Compute ambient */
diff --git a/src/modules/r3d_light.c b/src/modules/r3d_light.c
index 62f20e0..28cbabe 100644
--- a/src/modules/r3d_light.c
+++ b/src/modules/r3d_light.c
@@ -926,6 +926,13 @@ static bool light_clip_bounds(r3d_light_data_t *data) {
   return data->minNdc.x < data->maxNdc.x && data->minNdc.y < data->maxNdc.y;
 }
 
+// Local patch 55: see R3D_SetLightFill()
+static float lightFill;
+
+void R3D_SetLightFill(float strength) {
+  lightFill = (strength > 0.0f) ? strength : 0.0f;
+}
+
 void r3d_light_push(const R3D_Light *light, const R3D_ShadowMap *map,
                     bool updateShadow, const Matrix *fixedViewProj) {
   if (map && !light_check_shadow_validity(light, map)) {
@@ -957,6 +964,7 @@ void r3d_light_push(const R3D_Light *light, const R3D_ShadowMap *map,
   if (R3D_MOD_LIGHT.listLightData->elemCount > before) {
     r3d_light_data_t *data = r3d_light_get((int)before);
     bool clip = light->clip;
+    data->fill = (clip && light->type != R3D_LIGHT_DIR) ? lightFill : 0.0f;
     data->clipMin = clip ? light->clipMin
                          : (Vector3){-R3D_LIGHT_NO_CLIP, -R3D_LIGHT_NO_CLIP,
                                      -R3D_LIGHT_NO_CLIP};
diff --git a/src/modules/r3d_light.h b/src/modules/r3d_light.h
index 3607877..ff0710c 100644
--- a/src/modules/r3d_light.h
+++ b/src/modules/r3d_light.h
@@ -64,6 +64,7 @@ typedef struct {
     int shadowTier;             // Omni: size tier of the cube array the layer is in (local patch 34)
     R3D_LightType type;
     Vector3 clipMin, clipMax;   // World-space clip box, +-R3D_LIGHT_NO_CLIP without one (local patch 16)
+    float fill;                 // R3D_SetLightFill's value for a clipped spot or omni light, else 0 (local patch 55)
     BoundingBox bounds;         // Volume inside the clip box, if hasBounds (local patch 22)
     bool hasBounds;
     // Local patch 41: sun cascades (R3D_SetPushCascade). cascadeCount 0 = a light pushed without
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index b551bd8..e30d391 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -690,6 +690,7 @@ typedef struct {
   alignas(4) int32_t
       shadowTier;              // local patch 34: omni cube tier (0 = full size)
   alignas(4) int32_t shadowCascades; // local patch 41: cascades of a sun (0 = not cascaded)
+  alignas(4) float fill; // local patch 55 (the free slot before clipMin)
   alignas(16) Vector3 clipMin; // local patch 16
   alignas(16) Vector3 clipMax;
   // Local patch 41: cascade k (1..3) = [k - 1] of the matrices; cascade 0 is viewProj. The
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index 6f09368..33ee88b 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -1212,6 +1212,7 @@ void upload_light_array_block_for_mesh(const r3d_render_call_t* call, bool shado
         data->shadowLayer     = shadow ? light->shadowLayer : -1;
         data->type            = light->type;
         data->shadowTier      = light->shadowTier;
+        data->fill            = light->fill;
         data->clipMin         = light->clipMin;
         data->clipMax         = light->clipMax;
         light_block_cascades(data, light);
@@ -2891,6 +2892,7 @@ static void upload_light_block(const r3d_light_data_t* light)
         .shadowLayer     = light->shadowLayer,
         .type            = light->type,
         .shadowTier      = light->shadowTier,
+        .fill            = light->fill,
         .clipMin         = light->clipMin,
         .clipMax         = light->clipMax,
     };
```

**Verification.** `check_r3d_shaders.py` (desktop and `--es`) ok; `./build.sh`, `./build.sh --win`, `./build.sh examples` zero warnings; `./build.sh --web` not run (no Emscripten on this machine). With no fill set, old build against new: every map in `maps/` and `tests/models` has identical box dumps and pixel-identical shots (viewpoints and yaw sweeps, every third viewpoint of liminal_voxel; the views with animated water or TV shaders compared with `TIME` frozen, as they differ between two runs of one build). liminal_voxel with `env light.fill 0.08`: compiled map and `--reload-test` shots equal the text's, an export's runtime renders it as monolith does, unlit places stay black. `build/tools/leakcheck`: OK, zero leaks of ours.

## Patch 56: model textures failed to load at random; a failed one is an error (2026-12-23)

**Symptom.** Now and then a model texture was missing: `FILEIO: [/textures/x.jpg] Failed to open file` (the model's folder gone from the path), `[] Failed to open file`, `IMAGE: Invalid file data`. 9 of 150 shots of liminal_voxel under load, exit 0.

**Cause.** `r3d_importer_load_texture_cache` loads images on several threads, and `load_image_base` called raylib's `GetDirectoryPath`, which clears and fills a static buffer, and `LoadImage`, whose `IsFileExtension` splits and lowers into static buffers.

**Fix.** The model's folder is cut from its name in the caller's own buffer, and the file is read with `LoadFileData` + `LoadImageFromMemory` (no static buffers). The three "failed to load / compose" messages are `LOG_ERROR` now, so that a shot with a missing texture fails.

**Verification.** 150 shots at 4 parallel afterwards: no such message.

Files: `src/importer/r3d_importer_texture.c`.

```diff
diff --git a/src/importer/r3d_importer_texture.c b/src/importer/r3d_importer_texture.c
index c817d80..c96f0ac 100644
--- a/src/importer/r3d_importer_texture.c
+++ b/src/importer/r3d_importer_texture.c
@@ -273,19 +273,33 @@ static bool load_image_base(Image* outImage, bool* outOwned, const R3D_Importer*
             if (*p == '\\') *p = '/';
         }
 
-        // Prepend base directory if path is relative
+        // Prepend base directory if path is relative. This runs on the loader threads, so no
+        // raylib helper that answers from a static buffer (GetDirectoryPath): another thread
+        // clears it meanwhile, and the texture was then looked for at "/textures/..."
         if (!r3d_is_absolute_path(fullPath))
         {
-            const char* baseDir = GetDirectoryPath(importer->name);
-            // Shift the relative path to the right to make room for baseDir
-            size_t baseDirLen = strlen(baseDir);
+            const char* slash = strrchr(importer->name, '/');
+            const char* backslash = strrchr(importer->name, '\\');
+            if (!slash || (backslash && backslash > slash)) slash = backslash;
+            size_t baseDirLen = slash ? (size_t)(slash - importer->name) : 0;
             size_t pathLen = strlen(fullPath);
-            memmove(fullPath + baseDirLen + 1, fullPath, pathLen + 1);
-            memcpy(fullPath, baseDir, baseDirLen);
-            fullPath[baseDirLen] = '/';
+            if (slash && baseDirLen + 1 + pathLen < sizeof(fullPath))
+            {
+                memmove(fullPath + baseDirLen + 1, fullPath, pathLen + 1);
+                memcpy(fullPath, importer->name, baseDirLen);
+                fullPath[baseDirLen] = '/';
+            }
         }
 
-        *outImage = LoadImage(fullPath);
+        // Not LoadImage: its IsFileExtension() splits and lowers into static buffers as well
+        int dataSize = 0;
+        unsigned char* fileData = LoadFileData(fullPath, &dataSize);
+        *outImage = (Image){0};
+        if (fileData != NULL)
+        {
+            *outImage = LoadImageFromMemory(GetFileExtension(fullPath), fileData, dataSize);
+            UnloadFileData(fileData);
+        }
         *outOwned = (outImage->data != NULL);
     }
 
@@ -298,7 +312,7 @@ static bool load_image_simple(texture_slot_t* slot, const R3D_Importer* importer
     bool success = load_image_base(&slot->image, &slot->ownsImageData, importer, job->paths[0]);
     if (!success)
     {
-        R3D_TRACELOG(LOG_WARNING, "Failed to load texture: %s", job->paths[0]);
+        R3D_TRACELOG(LOG_ERROR, "Failed to load texture: %s", job->paths[0]);
     }
     return success;
 }
@@ -317,7 +331,7 @@ static bool load_image_orm(texture_slot_t* slot, const R3D_Importer* importer, c
         {
             if (!load_image_base(&sources[i], &owned[i], importer, job->paths[i]))
             {
-                R3D_TRACELOG(LOG_WARNING, "Failed to load ORM component %d: %s", i, job->paths[i]);
+                R3D_TRACELOG(LOG_ERROR, "Failed to load ORM component %d: %s", i, job->paths[i]);
             }
             if (i == ROUGHNESS_IDX && job->isShininessORM && sources[i].data)
             {
@@ -351,7 +365,7 @@ static bool load_image_orm(texture_slot_t* slot, const R3D_Importer* importer, c
     bool success = (slot->image.data != NULL);
     if (!success)
     {
-        R3D_TRACELOG(LOG_WARNING, "Failed to compose ORM texture");
+        R3D_TRACELOG(LOG_ERROR, "Failed to compose ORM texture");
     }
 
     return success;
```

## Patch 57: room for many meshes at once (2026-12-24)

**Symptom.** Loading a map with 6 400 merged box meshes (4.9 million vertices) spent about 140 of 250 ms not on the meshes but on buffers growing.

**Cause.** All meshes share one vertex and one index buffer, which double when full: seven new buffers, each with a GPU copy of everything loaded so far that the next upload waits for.

**Fix.** `R3D_ReserveMeshBuffers(vertices, indices)` (`r3d_render_reserve`) grows both once before the meshes come, to the capacity the doubling would reach. Freed ranges count as room, so a reload that fits into them grows nothing. Without the call nothing changes.

**Verification.** Meshes get the same offsets. The map's 88 viewpoints are pixel-identical, from text and compiled.

Files: `include/r3d/r3d_mesh.h`, `src/r3d_mesh.c`, `src/modules/r3d_render.h`, `src/modules/r3d_render.c`.

```diff
diff --git a/include/r3d/r3d_mesh.h b/include/r3d/r3d_mesh.h
index fae0f97..2b85c79 100644
--- a/include/r3d/r3d_mesh.h
+++ b/include/r3d/r3d_mesh.h
@@ -87,6 +87,14 @@ extern "C" {
  */
 R3DAPI R3D_Mesh R3D_LoadMesh(R3D_PrimitiveType type, R3D_MeshData data, const BoundingBox* aabb);
 
+/**
+ * @brief Makes room for meshes about to be loaded (local patch 57).
+ * @param vertexCount Vertices of all those meshes together.
+ * @param indexCount Indices of all those meshes together.
+ * @note Optional: without it the shared buffers grow (a copy of all their data) as the meshes come.
+ */
+R3DAPI void R3D_ReserveMeshBuffers(int vertexCount, int indexCount);
+
 /**
  * @brief Destroys a 3D mesh and frees its resources.
  * @param mesh R3D_Mesh to destroy.
diff --git a/src/modules/r3d_render.c b/src/modules/r3d_render.c
index 37ee380..5bc0418 100644
--- a/src/modules/r3d_render.c
+++ b/src/modules/r3d_render.c
@@ -1020,6 +1020,23 @@ void r3d_render_quit(void)
     R3D_LIST_DESTROY(R3D_MOD_RENDER.freeElements);
 }
 
+static int free_list_total(r3d_list_t* list)
+{
+    const r3d_render_range_t* data = (const r3d_render_range_t*)list->elements;
+    int total = 0;
+    for (size_t i = 0; i < R3D_LIST_LENGTH(list); i++) total += data[i].count;
+    return total;
+}
+
+void r3d_render_reserve(int vertices, int elements)
+{
+    int needed = R3D_MOD_RENDER.globalVertexCount + vertices - free_list_total(R3D_MOD_RENDER.freeVertices);
+    if (vertices > 0 && needed > R3D_MOD_RENDER.globalVertexCapacity) vbo_grow(needed);
+
+    needed = R3D_MOD_RENDER.globalElementCount + elements - free_list_total(R3D_MOD_RENDER.freeElements);
+    if (elements > 0 && needed > R3D_MOD_RENDER.globalElementCapacity) ebo_grow(needed);
+}
+
 bool r3d_render_alloc_vertices(int count, int* outOffset)
 {
     R3D_ASSERT(outOffset != NULL);
diff --git a/src/modules/r3d_render.h b/src/modules/r3d_render.h
index 2ea0363..c8fb413 100644
--- a/src/modules/r3d_render.h
+++ b/src/modules/r3d_render.h
@@ -311,6 +311,12 @@ bool r3d_render_init(void);
  */
 void r3d_render_quit(void);
 
+/*
+ * Grows the global VBO and EBO once for 'vertices' and 'elements' slots to come (local patch 57), to the
+ * capacity they would reach step by step. What the free lists hold counts as room.
+ */
+void r3d_render_reserve(int vertices, int elements);
+
 /*
  * Allocates 'count' vertex slots from the global VBO; returns their offset via 'outOffset'.
  * Reuses a free block when possible, otherwise extends the buffer (growing it if needed).
diff --git a/src/r3d_mesh.c b/src/r3d_mesh.c
index 0d49b66..48874f9 100644
--- a/src/r3d_mesh.c
+++ b/src/r3d_mesh.c
@@ -20,6 +20,11 @@
 // PUBLIC API
 // ========================================
 
+void R3D_ReserveMeshBuffers(int vertexCount, int indexCount)
+{
+    r3d_render_reserve(vertexCount, indexCount);
+}
+
 R3D_Mesh R3D_LoadMesh(R3D_PrimitiveType type, R3D_MeshData data, const BoundingBox* aabb)
 {
     R3D_Mesh mesh = {0};
```

## Patch 58: draws that dissolve with the distance, and draws over loaded meshes (2026-12-24)

**Symptom.** Small objects vanished at once at their draw distance while they were still many pixels high: walking down a street, up to 3 142 pixels changed in one step of a quarter of a metre or so.

**Cause.** R3D could draw a mesh or leave it out, nothing between. And drawing everything as long as it can be seen costs one draw per material and cell, thousands of them.

**Fix.**
- `R3D_Material.fadeStart` / `fadeEnd`: over that band of distances from the camera an opaque draw loses its pixels in a fixed pattern (interleaved gradient noise of the pixel: the same every frame), a blended one its alpha (an unlit one, blended or not, loses its pixels in the pattern). The opaque ones use a geometry shader variant of their own (`GEOMETRY_FADE`, compiled at its first draw), so other draws pay nothing; it discards, so such a draw stays out of the depth pre-pass. Shadows don't fade. Both 0 (the default): as before.
- `R3D_LoadMeshIndices(indices, count, aabb)`: a mesh of indices only, over vertices that other meshes own. One draw can so show triangles of many meshes without a second copy of their vertices.
- An 8-bit colour becomes linear by a table of 256 instead of three `powf` per colour uniform that changes (the same values; about 0.15 ms of CPU time a frame on a map with hundreds of materials).

**Verification.** `check_r3d_shaders.py` passes, also with `--es`. With no fade set every picture is as before (89 viewpoints of one map; seven other maps).

Files: `include/r3d/r3d_material.h`, `include/r3d/r3d_mesh.h`, `shaders/scene/geometry.frag`, `shaders/scene/forward.frag`, `shaders/scene/unlit.frag`, `src/common/r3d_math.h`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`, `src/r3d_draw.c`, `src/r3d_mesh.c`.

```diff
--- a/include/r3d/r3d_material.h
+++ b/include/r3d/r3d_material.h
@@ -269,6 +269,10 @@
     bool unlit;                             ///< If true, material does not participate in lighting (default: false)
     bool noDepthPrepass;                    ///< If true, never drawn in the depth pre-pass: one shading draw, depth-tested normally (default: false) (local patch 28)
 
+    float fadeStart;                        ///< Distance from the camera in metres where the draw starts to fade out (local patch 58, see fadeEnd)
+    float fadeEnd;                          ///< Distance where nothing is left of it; no fade while this is not above fadeStart (default: 0, none).
+                                            ///< Opaque draws dissolve by a fixed pixel pattern, blended ones by their alpha
+
     int priority;                           ///< Render order priority; lower values are drawn first (default: 0)
     R3D_SurfaceShader* shader;              ///< Custom shader applied to the material (default: NULL)
 
--- a/include/r3d/r3d_mesh.h
+++ b/include/r3d/r3d_mesh.h
@@ -9,6 +9,7 @@
 #ifndef R3D_MESH_H
 #define R3D_MESH_H
 
+#include <stdint.h>
 #include "./r3d_mesh_data.h"
 #include "./r3d_platform.h"
 #include "./r3d_camera.h"
@@ -96,6 +97,15 @@
 R3DAPI void R3D_ReserveMeshBuffers(int vertexCount, int indexCount);
 
 /**
+ * @brief Triangles over the vertices of meshes that are already loaded (local patch 58).
+ *
+ * `indices` count from the start of the shared vertex buffer: vertex v of a mesh is
+ * `mesh.vertexOffset + v`. The mesh owns its indices, not the vertices: the meshes it was made from
+ * must outlive it. An empty mesh when there is no room.
+ */
+R3DAPI R3D_Mesh R3D_LoadMeshIndices(const uint32_t *indices, int indexCount, BoundingBox aabb);
+
+/**
  * @brief Destroys a 3D mesh and frees its resources.
  * @param mesh R3D_Mesh to destroy.
  */
--- a/shaders/scene/forward.frag
+++ b/shaders/scene/forward.frag
@@ -72,6 +72,9 @@
 uniform float uSpecular;
 
 uniform vec3 uViewPosition;
+#if defined(FORWARD)
+uniform vec2 uFade;     //< The band of distances a blended draw fades over (local patch 58, see geometry.frag); y = 0: none
+#endif
 
 #if defined(PROBE)
 uniform bool uProbeInterior;
@@ -227,6 +230,14 @@
 
     /* Compute the final fragment color */
 
+#if defined(FORWARD)
+    if (uFade.y > 0.0)
+    {
+        float gone = clamp((distance(vPosition, uViewPosition) - uFade.x) * uFade.y, 0.0, 1.0);
+        ALPHA *= 1.0 - gone;
+    }
+#endif
+
     FragColor = vec4(ALBEDO * diff + spec + EMISSION, ALPHA);
     FragColor = FogColorMix(FragColor, vLinearDepth);
 }
--- a/shaders/scene/geometry.frag
+++ b/shaders/scene/geometry.frag
@@ -13,6 +13,9 @@
 // ================================
 
 #include <ubo/frame.glsl>
+#if defined(GEOMETRY_FADE)
+#include <ubo/view.glsl>
+#endif
 #include <lib/math.glsl>
 
 // ================================
@@ -63,6 +66,13 @@
 uniform bool uDepthOnly;
 #endif
 
+#if defined(GEOMETRY_FADE)
+// Local patch 58: a draw that dissolves over a band of distances from the camera: x = where the
+// band starts, y = 1 / its length. The pattern is the pixel's own (interleaved gradient noise), so
+// it is the same every frame.
+uniform vec2 uFade;
+#endif
+
 // ================================
 // User Override
 // ================================
@@ -79,6 +89,12 @@
     if (uDepthOnly) return;
 #endif
 
+#if defined(GEOMETRY_FADE)
+    float gone = clamp((distance(vPosition, uView.position) - uFade.x) * uFade.y, 0.0, 1.0);
+    float pattern = fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(0.06711056, 0.00583715))));
+    if (pattern < gone) discard;
+#endif
+
     SceneFragment(vTexCoord, vTBN, uAlphaCutoff, 1.0);
 
     mat3 TBN = mat3(TANGENT, BITANGENT, NORMAL);
--- a/src/common/r3d_math.h
+++ b/src/common/r3d_math.h
@@ -76,13 +76,31 @@
 // COLOR FUNCTIONS
 // ========================================
 
+// Local patch 58: a colour uniform is converted on every change of material (3 powf each); the 256
+// results are kept, the same values
+static inline float r3d_srgb8_to_linear(unsigned char c)
+{
+    static float table[256];
+    static bool made = false;
+    if (!made)
+    {
+        for (int i = 0; i < 256; i++)
+        {
+            float v = (float)i / 255.0f;
+            table[i] = (v < 0.04045f) ? v * (1.0f / 12.92f) : powf((v + 0.055f) * (1.0f / 1.055f), 2.4f);
+        }
+        made = true;
+    }
+    return table[c];
+}
+
 static inline Vector3 r3d_color_srgb_to_linear_vec3(Color color)
 {
     Vector4 linear = ColorNormalize(color);
 
-    linear.x = (linear.x < 0.04045f) ? linear.x * (1.0f / 12.92f) : powf((linear.x + 0.055f) * (1.0f / 1.055f), 2.4f);
-    linear.y = (linear.y < 0.04045f) ? linear.y * (1.0f / 12.92f) : powf((linear.y + 0.055f) * (1.0f / 1.055f), 2.4f);
-    linear.z = (linear.z < 0.04045f) ? linear.z * (1.0f / 12.92f) : powf((linear.z + 0.055f) * (1.0f / 1.055f), 2.4f);
+    linear.x = r3d_srgb8_to_linear(color.r);
+    linear.y = r3d_srgb8_to_linear(color.g);
+    linear.z = r3d_srgb8_to_linear(color.b);
 
     return (Vector3) {linear.x, linear.y, linear.z};
 }
@@ -91,9 +109,9 @@
 {
     Vector4 linear = ColorNormalize(color);
 
-    linear.x = (linear.x < 0.04045f) ? linear.x * (1.0f / 12.92f) : powf((linear.x + 0.055f) * (1.0f / 1.055f), 2.4f);
-    linear.y = (linear.y < 0.04045f) ? linear.y * (1.0f / 12.92f) : powf((linear.y + 0.055f) * (1.0f / 1.055f), 2.4f);
-    linear.z = (linear.z < 0.04045f) ? linear.z * (1.0f / 12.92f) : powf((linear.z + 0.055f) * (1.0f / 1.055f), 2.4f);
+    linear.x = r3d_srgb8_to_linear(color.r);
+    linear.y = r3d_srgb8_to_linear(color.g);
+    linear.z = r3d_srgb8_to_linear(color.b);
 
     return linear;
 }
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -940,10 +940,12 @@
 
 // Monolith patch: `prepass` builds the depth pre-pass variant (see geometry.frag).
 // Its vertex shader is the same source with the same defines as the base variant.
-static bool load_scene_geometry(r3d_shader_custom_t* custom, bool prepass)
+// Local patch 58: `fade` builds the one that dissolves over a distance band (never with `prepass`).
+static bool load_scene_geometry(r3d_shader_custom_t* custom, bool prepass, bool fade)
 {
     const char* VS_DEFINES[] = {"STAGE_VERT", "GEOMETRY"};
     const char* FS_DEFINES[] = {"STAGE_FRAG", "GEOMETRY", "GEOMETRY_PREPASS", "R3D_NO_ALPHA_TEST"};
+    const char* FADE_DEFINES[] = {"STAGE_FRAG", "GEOMETRY", "GEOMETRY_FADE"};
 
     const char* userCode = custom ? custom->program->userCode : NULL;
 
@@ -952,14 +954,14 @@
         .vsDefines     = VS_DEFINES,
         .vsDefineCount = R3D_ARRAY_SIZE(VS_DEFINES),
         .fsTemplate    = GEOMETRY_FRAG,
-        .fsDefines     = FS_DEFINES,
-        .fsDefineCount = prepass ? R3D_ARRAY_SIZE(FS_DEFINES) : 2,
+        .fsDefines     = fade ? FADE_DEFINES : FS_DEFINES,
+        .fsDefineCount = prepass ? R3D_ARRAY_SIZE(FS_DEFINES) : fade ? R3D_ARRAY_SIZE(FADE_DEFINES) : 2,
         .userCode      = userCode,
     };
 
     r3d_shader_scene_geometry_t* geometry = (custom == NULL)
-        ? (prepass ? &R3D_MOD_SHADER.scene.geometryPrepass : &R3D_MOD_SHADER.scene.geometry)
-        : (prepass ? &custom->program->scene.geometryPrepass : &custom->program->scene.geometry);
+        ? (prepass ? &R3D_MOD_SHADER.scene.geometryPrepass : fade ? &R3D_MOD_SHADER.scene.geometryFade : &R3D_MOD_SHADER.scene.geometry)
+        : (prepass ? &custom->program->scene.geometryPrepass : fade ? &custom->program->scene.geometryFade : &custom->program->scene.geometry);
     LOAD_SHADER_EX(geometry, desc);
 
     SET_UNIFORM_BUFFER(geometry, FrameBlock, R3D_SHADER_BLOCK_SLOT_FRAME);
@@ -987,6 +989,7 @@
     GET_LOCATION(geometry, uMetalness);
     GET_LOCATION(geometry, uSpecular);
     GET_LOCATION(geometry, uDepthOnly);
+    GET_LOCATION(geometry, uFade);
 
     USE_SHADER(geometry);
 
@@ -1006,12 +1009,17 @@
 
 bool r3d_shader_load_scene_geometry(r3d_shader_custom_t* custom)
 {
-    return load_scene_geometry(custom, false);
+    return load_scene_geometry(custom, false, false);
 }
 
 bool r3d_shader_load_scene_geometry_prepass(r3d_shader_custom_t* custom)
 {
-    return load_scene_geometry(custom, true);
+    return load_scene_geometry(custom, true, false);
+}
+
+bool r3d_shader_load_scene_geometry_fade(r3d_shader_custom_t* custom)
+{
+    return load_scene_geometry(custom, false, true);
 }
 
 // Local patch 38: forward.frag reads up to 13 textures besides the material's own samplers, and
@@ -1091,6 +1099,7 @@
     GET_LOCATION(forward, uMetalness);
     GET_LOCATION(forward, uSpecular);
     GET_LOCATION(forward, uViewPosition);
+    GET_LOCATION(forward, uFade);
 
     USE_SHADER(forward);
 
@@ -2137,6 +2146,7 @@
 
     UNLOAD_SHADER(scene.geometry);
     UNLOAD_SHADER(scene.geometryPrepass);
+    UNLOAD_SHADER(scene.geometryFade);
     UNLOAD_SHADER(scene.forward);
     UNLOAD_SHADER(scene.unlit);
     UNLOAD_SHADER(scene.background);
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -971,6 +971,7 @@
   r3d_shader_uniform_float_t uMetalness;
   r3d_shader_uniform_float_t uSpecular;
   r3d_shader_uniform_int_t uDepthOnly;
+  r3d_shader_uniform_vec2_t uFade;
 } r3d_shader_scene_geometry_t;
 
 typedef struct {
@@ -1007,6 +1008,7 @@
   r3d_shader_uniform_float_t uMetalness;
   r3d_shader_uniform_float_t uSpecular;
   r3d_shader_uniform_vec3_t uViewPosition;
+  r3d_shader_uniform_vec2_t uFade;
 } r3d_shader_scene_forward_t;
 
 typedef struct {
@@ -1373,6 +1375,7 @@
     struct {
       r3d_shader_scene_geometry_t geometry;
       r3d_shader_scene_geometry_t geometryPrepass;
+      r3d_shader_scene_geometry_t geometryFade;     //< Dissolving over a distance band (local patch 58)
       r3d_shader_scene_forward_t forward;
       r3d_shader_scene_unlit_t unlit;
       r3d_shader_scene_depth_t depth;
@@ -1471,6 +1474,7 @@
   struct {
     r3d_shader_scene_geometry_t geometry;
     r3d_shader_scene_geometry_t geometryPrepass;
+    r3d_shader_scene_geometry_t geometryFade;       //< Dissolving over a distance band (local patch 58)
     r3d_shader_scene_forward_t forward;
     r3d_shader_scene_unlit_t unlit;
     r3d_shader_scene_background_t background;
@@ -1571,6 +1575,7 @@
 bool r3d_shader_load_prepare_cubemap_custom_sky(r3d_shader_custom_t *custom);
 bool r3d_shader_load_scene_geometry(r3d_shader_custom_t *custom);
 bool r3d_shader_load_scene_geometry_prepass(r3d_shader_custom_t *custom);
+bool r3d_shader_load_scene_geometry_fade(r3d_shader_custom_t *custom);
 bool r3d_shader_load_scene_forward(r3d_shader_custom_t *custom);
 bool r3d_shader_load_scene_unlit(r3d_shader_custom_t *custom);
 bool r3d_shader_load_scene_background(r3d_shader_custom_t *custom);
@@ -1648,6 +1653,7 @@
   struct {
     r3d_shader_loader_func geometry;
     r3d_shader_loader_func geometryPrepass;
+    r3d_shader_loader_func geometryFade;
     r3d_shader_loader_func forward;
     r3d_shader_loader_func unlit;
     r3d_shader_loader_func background;
@@ -1748,6 +1754,7 @@
         {
             .geometry = r3d_shader_load_scene_geometry,
             .geometryPrepass = r3d_shader_load_scene_geometry_prepass,
+            .geometryFade = r3d_shader_load_scene_geometry_fade,
             .forward = r3d_shader_load_scene_forward,
             .unlit = r3d_shader_load_scene_unlit,
             .background = r3d_shader_load_scene_background,
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -1731,6 +1731,13 @@
 // Stencil bit that marks "this pixel has been shaded" in the GL_EQUAL pass, cleared after it
 #define GEOMETRY_PREPASS_STENCIL_BIT 0x80
 
+// Local patch 58: the band a draw fades over, as the shaders take it (y = 0: none)
+static Vector2 material_fade(const R3D_Material* material)
+{
+    if (!(material->fadeEnd > material->fadeStart)) return (Vector2) {0};
+    return (Vector2) {material->fadeStart, 1.0f / (material->fadeEnd - material->fadeStart)};
+}
+
 bool geometry_call_prepassable(const r3d_render_call_t* call)
 {
     // A pre-passed draw must produce exactly the depth the shading pass will produce:
@@ -1742,7 +1749,9 @@
     R3D_StencilState stencil = material->stencil;
     // Local patch 28: a material may opt out (cheap shader, many triangles: the pre-pass would
     // only double its vertex cost); it is then drawn once, as any non-prepassable draw
+    // Local patch 58: a dissolving draw discards
     return !material->noDepthPrepass
+        && !(material->fadeEnd > material->fadeStart)
         && material->alphaCutoff <= 0.0f
         && (depthMode == R3D_COMPARE_LESS || depthMode == R3D_COMPARE_LEQUAL)
         && stencil.mode == R3D_COMPARE_ALWAYS
@@ -1764,7 +1773,14 @@
     // no alpha test); everything else uses the regular geometry program.
     R3D_SurfaceShader* shader = call->mesh.material.shader;
     r3d_shader_scene_geometry_t* program = NULL;
-    if (mode == GEOMETRY_RASTER_FULL)
+    Vector2 fade = material_fade(material);
+    if (mode == GEOMETRY_RASTER_FULL && fade.y > 0.0f)
+    {
+        R3D_SHADER_USE_SELECT(scene.geometryFade, shader);
+        program = R3D_SHADER_SELECT(scene.geometryFade, shader);
+        R3D_SHADER__SET_VEC2_IMPL(program, uFade, fade);
+    }
+    else if (mode == GEOMETRY_RASTER_FULL)
     {
         R3D_SHADER_USE_SELECT(scene.geometry, shader);
         program = R3D_SHADER_SELECT(scene.geometry, shader);
@@ -1987,6 +2003,7 @@
 
     // NOTE: We don't use the UBO view position because this shader is reused by probes with their own view position
     R3D_SHADER_SET_VEC3_SELECT(scene.forward, shader, uViewPosition, R3D.viewState.camera.position);
+    R3D_SHADER_SET_VEC2_SELECT(scene.forward, shader, uFade, material_fade(material));
 
     /* --- Send matrices --- */
 
--- a/src/r3d_mesh.c
+++ b/src/r3d_mesh.c
@@ -65,6 +65,23 @@
     return mesh;
 }
 
+R3D_Mesh R3D_LoadMeshIndices(const uint32_t* indices, int indexCount, BoundingBox aabb)
+{
+    R3D_Mesh mesh = {0};
+
+    if (indexCount <= 0 || !r3d_render_alloc_elements(indexCount, &mesh.indexOffset)) return mesh;
+    r3d_render_upload_elements(mesh.indexOffset, indices, indexCount, 0);
+
+    mesh.vertexCount = indexCount;
+    mesh.indexCount = mesh.indexCapacity = indexCount;
+    mesh.shadowCastMode = R3D_SHADOW_CAST_ON_AUTO;
+    mesh.layerMask = R3D_LAYER_01;
+    mesh.primitiveType = R3D_PRIMITIVE_TRIANGLES;
+    mesh.aabb = aabb;
+
+    return mesh;
+}
+
 void R3D_UnloadMesh(R3D_Mesh mesh)
 {
     if (mesh.vertexCapacity > 0)
```

## Patch 59: less CPU work per draw: joined draws, draws left for later, parts of a mesh (2026-12-24)

**Symptom.** A map with thousands of merged meshes spent about 3 ms of CPU time a frame on submitting them, though the camera saw a quarter: every draw was queued, culled and sorted, and each visible one was a GL call of its own.

**Cause.** The shadow maps may need what the camera can't see, and lights can be pushed after the draws, so the caller can't know whether to leave it out. The sort compared all calls, visible or not. Draws in a row that differ only in their mesh had all their state set again.

**Fix.**
- `R3D_PushLateDraws(draw, user)`: the caller queues what the camera sees and leaves the rest to this function, which `R3D_End` calls first thing, only when the frame draws a shadow map, a probe or the fog's sun volume.
- `r3d_render_keep_visible`: after the views that need everything, only the visible calls stay in the lists and are sorted. A tie in the opaque material sort is broken by the order of queueing, as a stable `qsort` did.
- The geometry pass (depth pre-pass too) joins indexed one-instance draws in a row with the same material and instances into one `glMultiDrawElementsBaseVertex`; the state is set for the first. The order of the triangles is the same. WebGL 2 has no multi-draw: there each is a draw, still without setting the state again.
- `R3D_DrawMeshRuns`: a mesh of which the geometry pass draws only some runs of indices (those that can't be seen left out); every other pass draws all of it.

**Verification.** Pictures of 89 viewpoints of one map and all viewpoints of the other maps are identical to those before, with detail distance 0 and with the default. `R3D_End` on that map's four heavy views: see `.claude/skills/benchmarking/measurements.md`.

Files: `include/r3d/r3d_draw.h`, `include/r3d/r3d_mesh.h`, `src/modules/r3d_render.c`, `src/modules/r3d_render.h`, `src/r3d_draw.c`.

```diff
--- a/include/r3d/r3d_draw.h
+++ b/include/r3d/r3d_draw.h
@@ -374,6 +374,26 @@
 R3DAPI void R3D_DrawMeshInstancedEx(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int offset, int count);
 
 /**
+ * @brief As R3D_DrawMeshInstancedEx, but the camera draws only parts of the mesh (local patch 59).
+ *
+ * For a caller that knows which triangles can't be seen, e.g. those facing away. The geometry pass draws
+ * the runs, in their order; every other pass (shadow maps, probes, unlit and blended draws) the whole mesh.
+ * `runs` is copied. No runs: the whole mesh everywhere.
+ */
+R3DAPI void R3D_DrawMeshRuns(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int offset, int count,
+                             const R3D_IndexRun* runs, int runCount);
+
+/**
+ * @brief Leaves draws the camera can't see for later (local patch 59).
+ *
+ * `draw(user)` is called at the start of R3D_End, and only when this frame renders something the camera's
+ * frustum doesn't bound: a shadow map, a probe or the fog's sun volume. It then queues the draws the
+ * caller left out (R3D_Draw*, clusters), at that frame's camera: those outside R3D_GetFrustum() and those
+ * that only cast shadows. Lights and probes may be pushed before or after this call.
+ */
+R3DAPI void R3D_PushLateDraws(void (*draw)(void* user), void* user);
+
+/**
  * @brief Queues an instanced mesh draw command with an instance range and an additional transform.
  *
  * Draws 'count' instances starting at 'offset' in the instance buffer.
--- a/include/r3d/r3d_mesh.h
+++ b/include/r3d/r3d_mesh.h
@@ -70,6 +70,15 @@
 
 } R3D_Mesh;
 
+/**
+ * @brief A part of a mesh's indices: `count` of them from `offset` on (counted from the mesh's first index;
+ * local patch 59, R3D_DrawMeshRuns).
+ */
+typedef struct R3D_IndexRun {
+    int offset;
+    int count;
+} R3D_IndexRun;
+
 // ========================================
 // PUBLIC API
 // ========================================
--- a/src/modules/r3d_render.c
+++ b/src/modules/r3d_render.c
@@ -927,7 +927,11 @@
     const r3d_render_sort_t* aEntry = &R3D_LIST_GET(R3D_MOD_RENDER.sortCache, r3d_render_sort_t, *(const int*)(a));
     const r3d_render_sort_t* bEntry = &R3D_LIST_GET(R3D_MOD_RENDER.sortCache, r3d_render_sort_t, *(const int*)(b));
 
-    return compare_material(aEntry, bEntry);
+    int cmp = compare_material(aEntry, bEntry);
+    if (cmp != 0) return cmp;
+
+    // Local patch 59: equal ones in the order they were queued (a stable qsort did that; not every libc's is)
+    return compare_i32(*(const int*)a, *(const int*)b);
 }
 
 // ========================================
@@ -955,6 +959,11 @@
     R3D_MOD_RENDER.calls        = R3D_LIST_CREATE(r3d_render_call_t, cap);
     R3D_MOD_RENDER.groupIndices = R3D_LIST_CREATE(int, cap);
     R3D_MOD_RENDER.sortCache    = R3D_LIST_CREATE(r3d_render_sort_t, cap);
+    R3D_MOD_RENDER.runs         = R3D_LIST_CREATE(R3D_IndexRun, cap);
+    R3D_MOD_RENDER.late         = R3D_LIST_CREATE(r3d_render_late_t, 4);
+    R3D_MOD_RENDER.multiCounts  = R3D_LIST_CREATE(GLsizei, cap);
+    R3D_MOD_RENDER.multiStarts  = R3D_LIST_CREATE(const void*, cap);
+    R3D_MOD_RENDER.multiBases   = R3D_LIST_CREATE(GLint, cap);
 
     R3D_MOD_RENDER.activeCluster = -1;
 
@@ -1010,6 +1019,11 @@
     R3D_LIST_DESTROY(R3D_MOD_RENDER.groupIndices);
     R3D_LIST_DESTROY(R3D_MOD_RENDER.callIndices);
     R3D_LIST_DESTROY(R3D_MOD_RENDER.sortCache);
+    R3D_LIST_DESTROY(R3D_MOD_RENDER.runs);
+    R3D_LIST_DESTROY(R3D_MOD_RENDER.late);
+    R3D_LIST_DESTROY(R3D_MOD_RENDER.multiCounts);
+    R3D_LIST_DESTROY(R3D_MOD_RENDER.multiStarts);
+    R3D_LIST_DESTROY(R3D_MOD_RENDER.multiBases);
     R3D_LIST_DESTROY(R3D_MOD_RENDER.clusters);
     R3D_LIST_DESTROY(R3D_MOD_RENDER.groups);
     R3D_LIST_DESTROY(R3D_MOD_RENDER.calls);
@@ -1306,6 +1320,8 @@
     R3D_LIST_CLEAR(R3D_MOD_RENDER.calls);
     R3D_LIST_CLEAR(R3D_MOD_RENDER.groupIndices);
     R3D_LIST_CLEAR(R3D_MOD_RENDER.sortCache);
+    R3D_LIST_CLEAR(R3D_MOD_RENDER.runs);
+    R3D_LIST_CLEAR(R3D_MOD_RENDER.late);
 
     R3D_MOD_RENDER.groupCulled = false;
 }
@@ -1466,6 +1482,111 @@
     }
 }
 
+void r3d_render_late_push(void (*draw)(void* user), void* user)
+{
+    r3d_render_late_t late = {draw, user};
+    R3D_LIST_PUSH(R3D_MOD_RENDER.late, late);
+}
+
+void r3d_render_late_run(void)
+{
+    size_t count = R3D_LIST_LENGTH(R3D_MOD_RENDER.late);
+    for (size_t i = 0; i < count; i++)
+    {
+        r3d_render_late_t late = R3D_LIST_GET(R3D_MOD_RENDER.late, r3d_render_late_t, i);
+        late.draw(late.user);
+    }
+}
+
+int r3d_render_runs_push(const R3D_IndexRun* runs, int count)
+{
+    int first = (int)R3D_LIST_LENGTH(R3D_MOD_RENDER.runs);
+    for (int i = 0; i < count; i++) R3D_LIST_PUSH(R3D_MOD_RENDER.runs, runs[i]);
+    return first;
+}
+
+bool r3d_render_multi_joins(const r3d_render_call_t* prev, const r3d_render_call_t* call)
+{
+    const r3d_render_group_t* b = r3d_render_get_call_group(call);
+
+    // (one instance: a plain multi-draw reads instance 0 of each attribute)
+    if (b->instanceCount != 1 || call->mesh.instance.indexCount <= 0) return false;
+    if (prev == NULL) return true;
+
+    const r3d_render_group_t* a = r3d_render_get_call_group(prev);
+    return prev->mesh.material.shader == call->mesh.material.shader
+        && prev->mesh.instance.primitiveType == call->mesh.instance.primitiveType
+        && a->instanceOffset == b->instanceOffset
+        && a->skinTexture == b->skinTexture
+        && memcmp(&prev->mesh.material, &call->mesh.material, sizeof(R3D_Material)) == 0
+        && memcmp(&a->instances, &b->instances, sizeof(a->instances)) == 0
+        && memcmp(&a->transform, &b->transform, sizeof(a->transform)) == 0;
+}
+
+void r3d_render_multi_add(const r3d_render_call_t* call)
+{
+    const R3D_Mesh* mesh = &call->mesh.instance;
+
+    if (R3D_LIST_EMPTY(R3D_MOD_RENDER.multiCounts))
+    {
+        const r3d_render_group_t* group = r3d_render_get_call_group(call);
+        instances_enable(group->instances.buffers, group->instances.layout, group->instanceOffset);
+        R3D_MOD_RENDER.multiPrimitive = get_opengl_primitive(mesh->primitiveType);
+    }
+
+    R3D_IndexRun whole = {0, mesh->indexCount};
+    int count = call->mesh.runCount;
+    for (int i = 0; i < (count > 0 ? count : 1); i++)
+    {
+        R3D_IndexRun run = count > 0 ? R3D_LIST_GET(R3D_MOD_RENDER.runs, R3D_IndexRun, call->mesh.firstRun + i) : whole;
+        GLsizei indices = run.count;
+        const void* start = (const void*)((size_t)(mesh->indexOffset + run.offset) * sizeof(GLuint));
+        GLint base = mesh->vertexOffset;
+        R3D_LIST_PUSH(R3D_MOD_RENDER.multiCounts, indices);
+        R3D_LIST_PUSH(R3D_MOD_RENDER.multiStarts, start);
+        R3D_LIST_PUSH(R3D_MOD_RENDER.multiBases, base);
+    }
+}
+
+void r3d_render_multi_flush(void)
+{
+    GLsizei draws = (GLsizei)R3D_LIST_LENGTH(R3D_MOD_RENDER.multiCounts);
+    if (draws == 0) return;
+
+    const GLsizei* counts = R3D_MOD_RENDER.multiCounts->elements;
+    const void* const* starts = R3D_MOD_RENDER.multiStarts->elements;
+#ifdef R3D_WEB
+    for (GLsizei i = 0; i < draws; i++)
+    {
+        glDrawElementsInstanced(R3D_MOD_RENDER.multiPrimitive, counts[i], GL_UNSIGNED_INT, starts[i], 1);
+    }
+#else
+    const GLint* bases = R3D_MOD_RENDER.multiBases->elements;
+    if (draws == 1) glDrawElementsInstancedBaseVertex(R3D_MOD_RENDER.multiPrimitive, counts[0], GL_UNSIGNED_INT, starts[0], 1, bases[0]);
+    else glMultiDrawElementsBaseVertex(R3D_MOD_RENDER.multiPrimitive, counts, GL_UNSIGNED_INT, starts, draws, bases);
+#endif
+
+    R3D_LIST_CLEAR(R3D_MOD_RENDER.multiCounts);
+    R3D_LIST_CLEAR(R3D_MOD_RENDER.multiStarts);
+    R3D_LIST_CLEAR(R3D_MOD_RENDER.multiBases);
+}
+
+void r3d_render_keep_visible(const R3D_Frustum* frustum)
+{
+    for (int l = 0; l < R3D_RENDER_LIST_COUNT; l++)
+    {
+        r3d_list_t* list = R3D_MOD_RENDER.list[l];
+        size_t count = R3D_LIST_LENGTH(list), kept = 0;
+        for (size_t i = 0; i < count; i++)
+        {
+            int index = R3D_LIST_GET(list, int, i);
+            const r3d_render_call_t* call = &R3D_LIST_GET(R3D_MOD_RENDER.calls, r3d_render_call_t, index);
+            if (r3d_render_call_is_visible(call, frustum)) R3D_LIST_GET(list, int, kept++) = index;
+        }
+        list->elemCount = kept;
+    }
+}
+
 bool r3d_render_call_is_visible(const r3d_render_call_t* call, const R3D_Frustum* frustum)
 {
     // Get the draw call's parent group and its visibility state
--- a/src/modules/r3d_render.h
+++ b/src/modules/r3d_render.h
@@ -204,6 +204,7 @@
 typedef struct {
     R3D_Material material;
     R3D_Mesh instance;
+    int firstRun, runCount;     //< What the geometry pass draws of it (local patch 59; 0 runs: all)
 } r3d_render_call_mesh_t;
 
 /*
@@ -227,6 +228,14 @@
 } r3d_render_call_t;
 
 /*
+ * A caller's function that queues the draws the camera can't see (local patch 59).
+ */
+typedef struct {
+    void (*draw)(void* user);
+    void* user;
+} r3d_render_late_t;
+
+/*
  * Sort key derived from a rendering state.
  * Fields are declared in priority order: the first differing field
  * encountered during comparison determines the sort result.
@@ -290,6 +299,13 @@
     r3d_list_t* sortCache;                              //< Draw call sorting data cache array (list<r3d_render_sort_t>)
     r3d_list_t* calls;                                  //< Array of draw calls (list<r3d_render_call_t>)
     r3d_list_t* groupIndices;                           //< Array of group indices for each draw call (list<int>, automatically managed)
+    r3d_list_t* runs;                                   //< Index runs of the draw calls that have some (list<R3D_IndexRun>, local patch 59)
+    r3d_list_t* late;                                   //< Draws left for later (list<r3d_render_late_t>, local patch 59)
+
+    r3d_list_t* multiCounts;                            //< The joined draw being gathered: index counts (list<GLsizei>, local patch 59),
+    r3d_list_t* multiStarts;                            //< where they start in the EBO (list<const void*>)
+    r3d_list_t* multiBases;                             //< and their base vertices (list<GLint>)
+    GLenum multiPrimitive;                              //< Its primitive
 
     bool groupCulled;                                   //< Indicates if groups already culled (controls visibility reset)
 
@@ -414,6 +430,31 @@
 void r3d_render_cull_groups(const R3D_Frustum* frustum);
 
 /*
+ * Queues a caller's function for the draws it left out; '_run' calls them all once (local patch 59).
+ */
+void r3d_render_late_push(void (*draw)(void* user), void* user);
+void r3d_render_late_run(void);
+
+/*
+ * Copies index runs for a draw call about to be pushed; returns the first one's place (local patch 59).
+ */
+int r3d_render_runs_push(const R3D_IndexRun* runs, int count);
+
+/*
+ * Joined draws of the geometry pass (local patch 59). '_joins': may 'call' be drawn with the state the call
+ * before it set up ('prev', NULL: none)? '_add' queues its indices, '_flush' draws what is queued, in order.
+ */
+bool r3d_render_multi_joins(const r3d_render_call_t* prev, const r3d_render_call_t* call);
+void r3d_render_multi_add(const r3d_render_call_t* call);
+void r3d_render_multi_flush(void);
+
+/*
+ * Leaves only what the last r3d_render_cull_groups found visible in the draw lists (local patch 59).
+ * For the camera's passes, after every other view is rendered.
+ */
+void r3d_render_keep_visible(const R3D_Frustum* frustum);
+
+/*
  * Returns true if the draw call is visible within the given frustum.
  * Uses both per-call culling and the results produced by `r3d_render_cull_groups()`
  * Make sure to compute visible groups with the same frustum before calling this function.
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -306,6 +306,11 @@
 {
     PROF_FRAME_BEGIN();
 
+    // Local patch 59: what the camera can't see, for the passes with other views
+    bool otherViews = r3d_light_has_shadow_job() || R3D_MOD_LIGHT.fogSunVol.request.pending || r3d_env_has_any_probe_jobs();
+    bool hasLate = !R3D_LIST_EMPTY(R3D_MOD_RENDER.late);
+    if (otherViews) r3d_render_late_run();
+
     r3d_render_prepare_drawing(); // bind global VAO
 
     /* --- Invalidates OpenGL cache and save some infos --- */
@@ -357,7 +362,11 @@
 
     /* --- Cull groups and sort all draw calls before rendering --- */
 
+    // Local patch 59: only the visible calls are sorted (every pass from here on is the camera's). A frame
+    // that shows no opaque draw takes the deferred path all the same when some are queued or left out
+    bool hasOpaque = hasLate || r3d_render_has_opaque();
     r3d_render_cull_groups(&R3D.viewState.frustum);
+    r3d_render_keep_visible(&R3D.viewState.frustum);
 
     r3d_render_sort_list(R3D_RENDER_LIST_OPAQUE, R3D.viewState.camera.position, R3D_RENDER_SORT_FRONT_TO_BACK);
     r3d_render_sort_list(R3D_RENDER_LIST_BLEND, R3D.viewState.camera.position, R3D_RENDER_SORT_BACK_TO_FRONT);
@@ -382,7 +391,7 @@
     r3d_target_t ssgiSource  = R3D_TARGET_INVALID;
     r3d_target_t ssrSource   = R3D_TARGET_INVALID;
 
-    if (r3d_render_has_opaque())
+    if (hasOpaque)
     {
         PROF_PASS(R3D_PROFILER_GEOMETRY, pass_scene_geometry());
 
@@ -803,6 +812,36 @@
     R3D_DrawMeshInstancedPro(mesh, material, instances, offset, count, R3D_MATRIX_IDENTITY);
 }
 
+void R3D_DrawMeshRuns(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int offset, int count,
+                      const R3D_IndexRun* runs, int runCount)
+{
+    if (count <= 0 || !IS_MESH_VALID(mesh)) return;
+
+    r3d_render_group_t drawGroup = {0};
+    drawGroup.transform = R3D_MATRIX_IDENTITY;
+    drawGroup.instances = instances;
+    drawGroup.instanceOffset = R3D_CLAMP(offset, 0, instances.capacity);
+    drawGroup.instanceCount = R3D_CLAMP(count, 0, instances.capacity - offset);
+    r3d_render_group_push(&drawGroup);
+
+    r3d_render_call_t drawCall = {0};
+    drawCall.type = R3D_RENDER_CALL_MESH;
+    drawCall.mesh.material = material;
+    drawCall.mesh.instance = mesh;
+    // (the runs are drawn by the joined draws alone: one instance, indexed)
+    if (runCount > 0 && drawGroup.instanceCount == 1 && mesh.indexCount > 0)
+    {
+        drawCall.mesh.firstRun = r3d_render_runs_push(runs, runCount);
+        drawCall.mesh.runCount = runCount;
+    }
+    r3d_render_call_push(&drawCall);
+}
+
+void R3D_PushLateDraws(void (*draw)(void* user), void* user)
+{
+    if (draw != NULL) r3d_render_late_push(draw, user);
+}
+
 void R3D_DrawMeshInstancedPro(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int offset, int count, Matrix transform)
 {
     if (count <= 0) return;
@@ -1907,7 +1946,8 @@
     if (r3d_render_has_instances(group))
     {
         R3D_SHADER__SET_INT_IMPL(program, uInstancing, true);
-        r3d_render_draw_instanced(call);
+        if (r3d_render_multi_joins(NULL, call)) r3d_render_multi_add(call);     // (drawn by geometry_flush)
+        else r3d_render_draw_instanced(call);
     }
     else
     {
@@ -1916,6 +1956,28 @@
     }
 }
 
+// Local patch 59: draws in a row with the same state (a material's meshes, one per place) go to GL as one
+// multi-draw, in their order. raster_geometry sets the state for the first one and queues it here
+static const r3d_render_call_t* geometryRow;
+
+static void geometry_flush(void)
+{
+    r3d_render_multi_flush();
+    geometryRow = NULL;
+}
+
+static void geometry_draw(const r3d_render_call_t* call, geometry_raster_mode_t mode)
+{
+    if (geometryRow != NULL && r3d_render_multi_joins(geometryRow, call))
+    {
+        r3d_render_multi_add(call);
+        return;
+    }
+    geometry_flush();
+    raster_geometry(call, mode);
+    if (r3d_render_has_instances(r3d_render_get_call_group(call)) && r3d_render_multi_joins(NULL, call)) geometryRow = call;
+}
+
 void raster_decal(const r3d_render_call_t* call)
 {
     R3D_ASSERT(call->type == R3D_RENDER_CALL_DECAL); //< Paranoid assert, should be fine
@@ -2474,8 +2536,9 @@
         glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
         R3D_RENDER_FOR_EACH(call, COND && geometry_call_prepassable(call), &R3D.viewState.frustum, R3D_RENDER_LIST_OPAQUE_INST, R3D_RENDER_LIST_OPAQUE)
         {
-            raster_geometry(call, GEOMETRY_RASTER_DEPTH_ONLY);
+            geometry_draw(call, GEOMETRY_RASTER_DEPTH_ONLY);
         }
+        geometry_flush();
         glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
     }
 
@@ -2483,9 +2546,10 @@
     R3D_RENDER_FOR_EACH(call, COND, &R3D.viewState.frustum, R3D_RENDER_LIST_OPAQUE_INST, R3D_RENDER_LIST_OPAQUE)
     {
         bool prepassed = R3D.depthPrepass && geometry_call_prepassable(call);
-        raster_geometry(call, prepassed ? GEOMETRY_RASTER_EQUAL : GEOMETRY_RASTER_FULL);
+        geometry_draw(call, prepassed ? GEOMETRY_RASTER_EQUAL : GEOMETRY_RASTER_FULL);
         anyPrepassed |= prepassed;
     }
+    geometry_flush();
     #undef COND
 
     if (anyPrepassed)
```

## Patch 60: large mesh pools grow by an eighth, not by doubling (2026-12-24)

**Symptom.** liminal_voxel's global vertex pool took 144 MiB for 102 MiB of vertices.

**Cause.** `vbo_grow` / `ebo_grow` doubled the capacity, and the pools never shrink: up to half of a large pool stays empty.

**Fix.** `src/modules/r3d_render.c`: `pool_capacity()`, doubling up to 1 Mi vertices (36 MiB) or 1 Mi indices (4 MiB), then an eighth more at a time. More copies on the way (all on the GPU), at most ~11 % left empty past that size.

**Verification.** Below, with patch 61.

Files: `src/modules/r3d_render.c`.

```diff
diff --git a/src/modules/r3d_render.c b/src/modules/r3d_render.c
index 37ee380..28afc4d 100644
--- a/src/modules/r3d_render.c
+++ b/src/modules/r3d_render.c
@@ -13,6 +13,7 @@
 #include <stddef.h>
 #include <stdlib.h>
 #include <string.h>
+#include <limits.h>
 #include <float.h>
 #include <glad.h>
 
@@ -120,6 +121,20 @@ static void vao_configure(bool rebindVbo, bool configInstances)
     }
 }
 
+// Local patch 60: the size from which the pools stop doubling (1 Mi vertices = 36 MiB, 1 Mi indices = 4 MiB)
+#define POOL_DOUBLING_MAX (1 << 20)
+
+/*
+ * Local patch 60: the capacity a full pool grows to: twice as much while it is small, then an eighth
+ * more. A pool never shrinks, so doubling a large one kept up to half of it empty.
+ */
+static int pool_capacity(int capacity, int minCapacity)
+{
+    int64_t grown = capacity;
+    while (grown < minCapacity) grown += (grown < POOL_DOUBLING_MAX) ? grown : grown / 8;
+    return (int)R3D_MIN(grown, (int64_t)INT_MAX);
+}
+
 /*
  * Grows the global VBO to at least 'minCapacity' vertices.
  * Creates a new buffer, copies the old content via glCopyBufferSubData,
@@ -127,8 +142,7 @@ static void vao_configure(bool rebindVbo, bool configInstances)
  */
 static bool vbo_grow(int minCapacity)
 {
-    int newCapacity = R3D_MOD_RENDER.globalVertexCapacity * 2;
-    while (newCapacity < minCapacity) newCapacity *= 2;
+    int newCapacity = pool_capacity(R3D_MOD_RENDER.globalVertexCapacity, minCapacity);
 
     GLuint newVbo;
     glGenBuffers(1, &newVbo);
@@ -164,8 +178,7 @@ static bool vbo_grow(int minCapacity)
  */
 static bool ebo_grow(int minCapacity)
 {
-    int newCapacity = R3D_MOD_RENDER.globalElementCapacity * 2;
-    while (newCapacity < minCapacity) newCapacity *= 2;
+    int newCapacity = pool_capacity(R3D_MOD_RENDER.globalElementCapacity, minCapacity);
 
     GLuint newEbo;
     glGenBuffers(1, &newEbo);
```

## Patch 61: textures compressed to BC7 on the GPU at load (2026-12-24)

**Symptom.** Every texture was stored as the file's 8-bit RGB(A): 5.3 MiB for 1024 x 1024 with its mipmaps, 169 MiB in liminal_voxel.

**Fix.** `R3D_SetTextureCompression(bool)` (off by default): 8-bit RGB / RGBA images of at least 128 x 128 loaded with a filter other than POINT, on their own or with a model, are stored as BC7 (1 byte per texel). `src/common/r3d_image.c`: the texture is uploaded and its mipmaps are made as before, then `compress_bc7` draws each level into an RGBA32UI target, one texel per 4 x 4 block (`shaders/prepare/texture_bc7.frag`: modes 6, 5 and 1, the best per block), and uploads the blocks from a pixel buffer, without a trip through the CPU. Kept uncompressed: one- and two-channel images, small ones, a GPU without BC7 (OpenGL < 4.2 without `GL_ARB_texture_compression_bptc`), the web. `R3D_ReplaceTextureImage` gives a texture new, uncompressed pixels (a compressed one takes no `glTexSubImage2D` rectangle). An alpha of 255 stays 255.

Two things learned: dynamic writes to a `mat4`'s elements (`m[i][j] = x`) gave wrong values on NVIDIA 620.85 (build matrices from expressions), and with the fit written out once per mode the driver took ~3 s to compile the shader (one loop over the modes: ~1.1 s, once per driver cache).

**Verification.** `check_r3d_shaders.py` (desktop and `--es`) ok; `./build.sh` and `./build.sh examples` without warnings; `--win` and `--web` not built (no MinGW and no Emscripten on this machine). With compression off the shots equal the build before (liminal_voxel view 1: 0 px). Loss and memory: `.claude/skills/benchmarking/measurements.md`, "Texture compression".

Files: `shaders/prepare/texture_bc7.frag` (new), `CMakeLists.txt`, `include/r3d/r3d_texture.h`, `src/r3d_texture.c`, `src/r3d_core_state.h`, `src/common/r3d_image.h`, `src/common/r3d_image.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_shader.c`.

```diff
diff --git a/CMakeLists.txt b/CMakeLists.txt
index 461f0a3..18b3c81 100644
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -330,6 +330,7 @@ embed_shaders(${PROJECT_NAME}
     "${R3D_ROOT_PATH}/shaders/prepare/pyramid.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/shadow_minmax.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/fog_sunvol.frag"
+    "${R3D_ROOT_PATH}/shaders/prepare/texture_bc7.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssao.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssao_blur.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/ssil.frag"
diff --git a/include/r3d/r3d_texture.h b/include/r3d/r3d_texture.h
index 8d8787f..989685c 100644
--- a/include/r3d/r3d_texture.h
+++ b/include/r3d/r3d_texture.h
@@ -104,6 +104,25 @@ R3DAPI Texture2D R3D_LoadTextureFromMemory(const char* fileType, const void* fil
  */
 R3DAPI Texture2D R3D_LoadTextureFromMemoryEx(const char* fileType, const void* fileData, int dataSize, TextureWrap wrap, TextureFilter filter, bool isColor);
 
+/**
+ * @brief Stores the textures loaded from now on compressed (local patch 61; off by default).
+ *
+ * An uncompressed 8-bit RGB or RGBA image of at least 128 x 128 texels, loaded with a filter other than
+ * TEXTURE_FILTER_POINT (by the functions above or with a model), is compressed on the GPU to BC7: a
+ * quarter of the video memory, with a small loss. Everything else is stored as before, and so is
+ * everything on a GPU without BC7. The texture's `format` stays the image's; its pixels can't be changed
+ * with raylib's UpdateTexture (R3D_ReplaceTextureImage replaces them all).
+ */
+R3DAPI void R3D_SetTextureCompression(bool enabled);
+R3DAPI bool R3D_GetTextureCompression(void);
+
+/**
+ * @brief Gives a texture new pixels, stored uncompressed, with a new mipmap chain (local patch 61).
+ *
+ * The texture keeps its id, wrap and filter.
+ */
+R3DAPI void R3D_ReplaceTextureImage(Texture2D texture, Image image, bool isColor);
+
 /**
  * @brief Unloads a texture.
  *
diff --git a/src/common/r3d_image.c b/src/common/r3d_image.c
index 26183b5..739d8a7 100644
--- a/src/common/r3d_image.c
+++ b/src/common/r3d_image.c
@@ -16,7 +16,13 @@
 #include <glad.h>
 
 #include "../modules/r3d_driver.h"
+#include "../modules/r3d_render.h"
+#include "../modules/r3d_shader.h"
 #include "../common/r3d_helper.h"
+#include "../r3d_core_state.h"
+
+// The smallest side worth compressing: below it a texture takes under 100 KB (local patch 61)
+#define BC7_MIN_SIZE 128
 
 // ========================================
 // INTERNAL DECLARATIONS
@@ -42,6 +48,8 @@ static void image_blit_linear(
 
 static void get_texture_format(int format, bool isColor, GLenum* glInternalFormat, GLenum* glFormat, GLenum* glType);
 static void upload_texture_mipmap(const uint8_t *data, int width, int height, int level, int format, bool isColor);
+static void upload_levels(const Image* image, bool isColor, bool mipmaps);
+static GLuint compress_bc7(GLuint source, int width, int height, int levels, bool isColor);
 static void set_texture_swizzle(int format);
 static void set_texture_wrap(TextureWrap wrap);
 static void set_texture_filter(TextureFilter filter);
@@ -231,26 +239,23 @@ Texture2D r3d_image_upload(const Image* image, TextureWrap wrap, TextureFilter f
     GLuint id = 0;
     glGenTextures(1, &id);
     glBindTexture(GL_TEXTURE_2D, id);
-    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
 
-    const uint8_t *dataPtr = image->data;
-    int mipW = image->width, mipH = image->height;
+    bool mipmaps = image->mipmaps == 1 && filter >= TEXTURE_FILTER_TRILINEAR;
+    upload_levels(image, isColor, mipmaps);
 
-    for (int i = 0; i < image->mipmaps; i++)
+    // Local patch 61: the finished levels, compressed into a texture that takes this one's place
+    if (R3D.textureCompression && filter != TEXTURE_FILTER_POINT
+        && (image->format == RL_PIXELFORMAT_UNCOMPRESSED_R8G8B8 || image->format == RL_PIXELFORMAT_UNCOMPRESSED_R8G8B8A8)
+        && image->width >= BC7_MIN_SIZE && image->height >= BC7_MIN_SIZE)
     {
-        upload_texture_mipmap(dataPtr, mipW, mipH, i, image->format, isColor);
-        if (i == 0) set_texture_swizzle(image->format);
-
-        int mipSize = GetPixelDataSize(mipW, mipH, image->format);
-        if (dataPtr) dataPtr += mipSize;
-
-        mipW = (mipW > 1) ? mipW / 2 : 1;
-        mipH = (mipH > 1) ? mipH / 2 : 1;
-    }
-
-    if (image->mipmaps == 1 && filter >= TEXTURE_FILTER_TRILINEAR)
-    {
-        glGenerateMipmap(GL_TEXTURE_2D);
+        int levels = mipmaps ? r3d_get_mip_levels_2d(image->width, image->height) : image->mipmaps;
+        GLuint compressed = compress_bc7(id, image->width, image->height, levels, isColor);
+        if (compressed != 0)
+        {
+            glDeleteTextures(1, &id);
+            id = compressed;
+        }
+        glBindTexture(GL_TEXTURE_2D, id);
     }
 
     set_texture_wrap(wrap);
@@ -266,10 +271,146 @@ Texture2D r3d_image_upload(const Image* image, TextureWrap wrap, TextureFilter f
     };
 }
 
+void r3d_image_replace(unsigned int id, const Image* image, bool isColor)
+{
+    glBindTexture(GL_TEXTURE_2D, id);
+    upload_levels(image, isColor, image->mipmaps == 1);
+    glBindTexture(GL_TEXTURE_2D, 0);
+}
+
 // ========================================
 // INTERNAL FUNCTIONS
 // ========================================
 
+/* Uploads the image's levels to the bound texture; `mipmaps`: the smaller ones are made from the first */
+void upload_levels(const Image* image, bool isColor, bool mipmaps)
+{
+    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
+
+    const uint8_t *dataPtr = image->data;
+    int mipW = image->width, mipH = image->height;
+
+    for (int i = 0; i < image->mipmaps; i++)
+    {
+        upload_texture_mipmap(dataPtr, mipW, mipH, i, image->format, isColor);
+        if (i == 0) set_texture_swizzle(image->format);
+
+        int mipSize = GetPixelDataSize(mipW, mipH, image->format);
+        if (dataPtr) dataPtr += mipSize;
+
+        mipW = (mipW > 1) ? mipW / 2 : 1;
+        mipH = (mipH > 1) ? mipH / 2 : 1;
+    }
+
+    if (mipmaps) glGenerateMipmap(GL_TEXTURE_2D);
+}
+
+#ifndef R3D_WEB
+static bool has_bc7(void)
+{
+    GLint major = 0, minor = 0;
+    glGetIntegerv(GL_MAJOR_VERSION, &major);
+    glGetIntegerv(GL_MINOR_VERSION, &minor);
+    return major > 4 || (major == 4 && minor >= 2) || r3d_driver_check_ext("GL_ARB_texture_compression_bptc");
+}
+#endif
+
+/*
+ * Local patch 61: a BC7 copy of the first `levels` levels of a texture, compressed on the GPU: each level
+ * is drawn into an RGBA32UI target with one texel per 4x4 block (texture_bc7.frag), read into a pixel
+ * buffer and uploaded from it, so no pixel passes through the CPU. Wrap and filter are left to the caller.
+ * Returns 0 when the GPU can't (the caller keeps the source).
+ */
+GLuint compress_bc7(GLuint source, int width, int height, int levels, bool isColor)
+{
+#ifdef R3D_WEB
+    (void)source; (void)width; (void)height; (void)levels; (void)isColor;
+    return 0;
+#else
+    if (!has_bc7()) return 0;
+
+    // Called between frames: raylib's or the caller's target, buffer bindings and viewport are put back
+    GLint drawFbo = 0, readFbo = 0;
+    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
+    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
+    r3d_driver_invalidate_cache();
+    r3d_driver_store_viewport();
+
+    int blocksW = (width + 3) / 4, blocksH = (height + 3) / 4;
+    GLuint target = 0, fbo = 0, pixels = 0, result = 0;
+
+    glGenTextures(1, &target);
+    glBindTexture(GL_TEXTURE_2D, target);
+    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32UI, blocksW, blocksH, 0, GL_RGBA_INTEGER, GL_UNSIGNED_INT, NULL);
+    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
+    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
+
+    glGenFramebuffers(1, &fbo);
+    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
+    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
+
+    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
+    {
+        glGenBuffers(1, &pixels);
+        glBindBuffer(GL_PIXEL_PACK_BUFFER, pixels);
+        glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)blocksW * blocksH * 16, NULL, GL_STREAM_COPY);
+        glGenTextures(1, &result);
+
+        r3d_driver_disable(GL_STENCIL_TEST);
+        r3d_driver_disable(GL_SCISSOR_TEST);
+        r3d_driver_disable(GL_DEPTH_TEST);
+        r3d_driver_disable(GL_CULL_FACE);
+        r3d_driver_disable(GL_BLEND);
+
+        R3D_SHADER_USE(prepare.textureBc7);
+        R3D_SHADER_SET_INT(prepare.textureBc7, uColor, isColor ? 1 : 0);
+        r3d_render_prepare_drawing();
+
+        // (texelFetch reads a level only inside a complete chain)
+        glBindTexture(GL_TEXTURE_2D, source);
+        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
+        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
+        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
+
+        GLenum format = isColor ? GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM : GL_COMPRESSED_RGBA_BPTC_UNORM;
+        for (int level = 0; level < levels; level++)
+        {
+            int w = R3D_MAX(width >> level, 1), h = R3D_MAX(height >> level, 1);
+            int bw = (w + 3) / 4, bh = (h + 3) / 4;
+
+            glViewport(0, 0, bw, bh);
+            R3D_SHADER_BIND_SAMPLER(prepare.textureBc7, uSourceTex, source);
+            R3D_SHADER_SET_INT(prepare.textureBc7, uLevel, level);
+            R3D_RENDER_SCREEN();
+
+            glBindBuffer(GL_PIXEL_PACK_BUFFER, pixels);
+            glReadPixels(0, 0, bw, bh, GL_RGBA_INTEGER, GL_UNSIGNED_INT, NULL);
+            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
+
+            glBindTexture(GL_TEXTURE_2D, result);
+            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pixels);
+            glCompressedTexImage2D(GL_TEXTURE_2D, level, format, w, h, 0, bw * bh * 16, NULL);
+            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
+        }
+        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
+
+        R3D_SHADER_BIND_SAMPLER(prepare.textureBc7, uSourceTex, 0);
+        glDeleteBuffers(1, &pixels);
+        glBindVertexArray(0);
+        r3d_shader_invalidate_cache();
+    }
+
+    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)drawFbo);
+    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)readFbo);
+    glDeleteFramebuffers(1, &fbo);
+    glDeleteTextures(1, &target);
+    r3d_driver_restore_viewport();
+    r3d_driver_enable(GL_CULL_FACE);
+    r3d_driver_enable(GL_BLEND);
+    return result;
+#endif
+}
+
 void image_blit_copy(
     Image* dst, const Image* src,
     int clipX0, int clipY0, int outW, int outH,
diff --git a/src/common/r3d_image.h b/src/common/r3d_image.h
index 7e7ad8b..7453ca1 100644
--- a/src/common/r3d_image.h
+++ b/src/common/r3d_image.h
@@ -38,4 +38,9 @@ Image r3d_image_compose_rgb(const Image* sources[3], Color defaultColor);
  */
 Texture2D r3d_image_upload(const Image* image, TextureWrap wrap, TextureFilter filter, bool isColor);
 
+/**
+ * Replaces every level of texture `id` with the image's, uncompressed; wrap and filter stay.
+ */
+void r3d_image_replace(unsigned int id, const Image* image, bool isColor);
+
 #endif // R3D_COMMON_IMAGE_H
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 5aa8b3d..9dd1bbc 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -33,6 +33,7 @@
 #include <shaders/blur_up.frag.h>
 #include <shaders/pyramid.frag.h>
 #include <shaders/shadow_minmax.frag.h>
+#include <shaders/texture_bc7.frag.h>
 #include <shaders/fog_sunvol.frag.h>
 #include <shaders/ssao.frag.h>
 #include <shaders/ssil.frag.h>
@@ -487,6 +488,22 @@ bool r3d_shader_load_prepare_shadow_minmax(r3d_shader_custom_t* custom)
     return true;
 }
 
+bool r3d_shader_load_prepare_texture_bc7(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+
+    DECL_SHADER(r3d_shader_prepare_texture_bc7_t, prepare, textureBc7);
+    LOAD_SHADER(textureBc7, SCREEN_VERT, TEXTURE_BC7_FRAG);
+
+    GET_LOCATION(textureBc7, uLevel);
+    GET_LOCATION(textureBc7, uColor);
+
+    USE_SHADER(textureBc7);
+    SET_SAMPLER(textureBc7, uSourceTex, R3D_SHADER_SAMPLER_SOURCE_2D_0);
+
+    return true;
+}
+
 bool r3d_shader_load_prepare_fog_sunvol(r3d_shader_custom_t* custom)
 {
     R3D_UNUSED(custom);
@@ -2116,6 +2133,7 @@ void r3d_shader_quit(void)
     UNLOAD_SHADER(prepare.blurUp);
     UNLOAD_SHADER(prepare.pyramid);
     UNLOAD_SHADER(prepare.shadowMinMax);
+    UNLOAD_SHADER(prepare.textureBc7);
     UNLOAD_SHADER(prepare.fogSunVol);
     UNLOAD_SHADER(prepare.downsample);
     UNLOAD_SHADER(prepare.ssao);
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index e30d391..85cf996 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -793,6 +793,13 @@ typedef struct {
   r3d_shader_uniform_int_t uPass;
 } r3d_shader_prepare_shadow_minmax_t;
 
+typedef struct {
+  GLuint id;
+  r3d_shader_uniform_sampler_t uSourceTex;
+  r3d_shader_uniform_int_t uLevel;
+  r3d_shader_uniform_int_t uColor;
+} r3d_shader_prepare_texture_bc7_t;
+
 typedef struct {
   GLuint id;
   r3d_shader_uniform_sampler_t uShadowTex;
@@ -1442,6 +1449,7 @@ extern struct r3d_mod_shader {
     r3d_shader_prepare_blur_up_t blurUp;
     r3d_shader_prepare_pyramid_t pyramid;
     r3d_shader_prepare_shadow_minmax_t shadowMinMax;
+    r3d_shader_prepare_texture_bc7_t textureBc7;
     r3d_shader_prepare_fog_sunvol_t fogSunVol;
     r3d_shader_prepare_downsample_t downsample;
     r3d_shader_prepare_ssao_t ssao;
@@ -1532,6 +1540,7 @@ bool r3d_shader_load_prepare_blur_down(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_blur_up(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_pyramid(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_shadow_minmax(r3d_shader_custom_t *custom);
+bool r3d_shader_load_prepare_texture_bc7(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_fog_sunvol(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_downsample(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_ssao(r3d_shader_custom_t *custom);
@@ -1621,6 +1630,7 @@ static const struct r3d_shader_loader {
     r3d_shader_loader_func blurUp;
     r3d_shader_loader_func pyramid;
     r3d_shader_loader_func shadowMinMax;
+    r3d_shader_loader_func textureBc7;
     r3d_shader_loader_func fogSunVol;
     r3d_shader_loader_func downsample;
     r3d_shader_loader_func ssao;
@@ -1705,6 +1715,7 @@ static const struct r3d_shader_loader {
             .blurUp = r3d_shader_load_prepare_blur_up,
             .pyramid = r3d_shader_load_prepare_pyramid,
             .shadowMinMax = r3d_shader_load_prepare_shadow_minmax,
+            .textureBc7 = r3d_shader_load_prepare_texture_bc7,
             .fogSunVol = r3d_shader_load_prepare_fog_sunvol,
             .downsample = r3d_shader_load_prepare_downsample,
             .ssao = r3d_shader_load_prepare_ssao,
diff --git a/src/r3d_core_state.h b/src/r3d_core_state.h
index 891b6d8..67f4a44 100644
--- a/src/r3d_core_state.h
+++ b/src/r3d_core_state.h
@@ -72,6 +72,7 @@ extern struct r3d_core_state {
     bool outputDepth;                   //< R3D_End copies the scene depth into the target (local patch 24)
     TextureFilter textureFilter;        //< Default texture filter for model loading
     TextureWrap textureWrap;            //< Default texture wrap for material map loading
+    bool textureCompression;            //< Textures loaded from now on are stored as BC7 (local patch 61)
     Matrix matCubeViews[6];             //< Pre-computed view matrices for cubemap faces
     r3d_hint_t hints[R3D_HINT_COUNT];   //< User-configurable hints, resolved at R3D_Init()
     r3d_stack_t* stack;                 //< Main thread stack allocator
diff --git a/src/r3d_texture.c b/src/r3d_texture.c
index 14901ff..3c4feb7 100644
--- a/src/r3d_texture.c
+++ b/src/r3d_texture.c
@@ -101,6 +101,22 @@ Texture2D R3D_LoadTextureFromMemoryEx(const char* fileType, const void* fileData
     return texture;
 }
 
+bool R3D_GetTextureCompression(void)
+{
+    return R3D.textureCompression;
+}
+
+void R3D_SetTextureCompression(bool enabled)
+{
+    R3D.textureCompression = enabled;
+}
+
+void R3D_ReplaceTextureImage(Texture2D texture, Image image, bool isColor)
+{
+    if (texture.id == 0 || !IsImageValid(image)) return;
+    r3d_image_replace(texture.id, &image, isColor);
+}
+
 void R3D_UnloadTexture(Texture2D texture)
 {
     if (texture.id == 0 || r3d_texture_is_default(texture.id))
```

`shaders/prepare/texture_bc7.frag` is a new file (354 lines): see the file itself.

## Patch 62: fog banks (2026-12-27)

**Symptom.** Mist with a place and a shape (a bank over a lake, clear air around it) couldn't be drawn: the distance and the volumetric fog fill the whole view.

**Fix.** `R3D_PushFogBanks(banks, count, steps)` between `R3D_Begin` and `R3D_End` (design: `docs/fog-banks.md`). `src/modules/r3d_fogbank.c` culls the banks, writes those in view into an RGBA32F texture (six texels a bank, no limit on their number), gathers touching ones into groups and orders the groups. `fogbank.frag` marches each group at half resolution inside its screen rectangle, lit by the sun with its shadow maps and by the ambient light, dimmed by the haze in front; `fogbank_compose.frag` lays the result over the scene with a depth-aware upsample. Both run after the fogs and before the forward pass. Blended and unlit surfaces then use a `FOG_BANKS` variant of their shader, which fogs them by the part of the bank before them (`shaders/include/wrap/fogbank.glsl`). Targets, noise volume, programs and variants are made when the first bank is in view; without one nothing is made, bound or drawn. On the web the bank texture shares unit 3 with a material's normal map, not unit 5: the BRDF table is bound there once a frame, and the forward pass after the march reads it.

**Verification.** `check_r3d_shaders.py` (desktop and `--es`) ok for the four shaders; `./build.sh` without warnings; two runs of `tests/fogbanks` give the same pixels in nine views. In them, or in earlier shots of the same scene: yaw sweep, inside a bank, from above, with the volumetric fog, blended panes before, in and behind a bank. The Windows build under wine draws the same pixels; the web export differs by 0.03 % RMSE, as it does without banks.

Files: `shaders/deferred/fogbank.frag` (new), `shaders/deferred/fogbank_compose.frag` (new), `shaders/include/wrap/fogbank.glsl` (new), `src/modules/r3d_fogbank.c` (new), `src/modules/r3d_fogbank.h` (new), `CMakeLists.txt`, `include/r3d/r3d_draw.h`, `include/r3d/r3d_profiler.h`, `shaders/scene/forward.frag`, `shaders/scene/unlit.frag`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_target.c`, `src/modules/r3d_target.h`, `src/r3d_core.c`, `src/r3d_draw.c`.

```diff
diff --git a/CMakeLists.txt b/CMakeLists.txt
index 18b3c81..62a3aaa 100644
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -269,6 +269,7 @@ add_library(${PROJECT_NAME}
     "${R3D_ROOT_PATH}/src/modules/r3d_light.c"
     "${R3D_ROOT_PATH}/src/modules/r3d_render.c"
     "${R3D_ROOT_PATH}/src/modules/r3d_env.c"
+    "${R3D_ROOT_PATH}/src/modules/r3d_fogbank.c"
     # Core
     "${R3D_ROOT_PATH}/src/r3d_animation_player.c"
     "${R3D_ROOT_PATH}/src/r3d_animation_tree.c"
@@ -364,6 +365,8 @@ embed_shaders(${PROJECT_NAME}
     "${R3D_ROOT_PATH}/shaders/deferred/vfog_transmittance.frag"
     "${R3D_ROOT_PATH}/shaders/deferred/vfog_radiance.frag"
     "${R3D_ROOT_PATH}/shaders/deferred/vfog_compose.frag"
+    "${R3D_ROOT_PATH}/shaders/deferred/fogbank.frag"
+    "${R3D_ROOT_PATH}/shaders/deferred/fogbank_compose.frag"
     # Post
     "${R3D_ROOT_PATH}/shaders/post/dof.frag"
     "${R3D_ROOT_PATH}/shaders/post/bloom.frag"
diff --git a/include/r3d/r3d_draw.h b/include/r3d/r3d_draw.h
index 78bb1ba..a14d5dd 100644
--- a/include/r3d/r3d_draw.h
+++ b/include/r3d/r3d_draw.h
@@ -383,6 +383,36 @@ R3DAPI void R3D_DrawMeshInstancedEx(R3D_Mesh mesh, R3D_Material material, R3D_In
 R3DAPI void R3D_DrawMeshRuns(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int offset, int count,
                              const R3D_IndexRun* runs, int runCount);
 
+/**
+ * @brief A bank of fog: a soft patch of mist with a place and a size (local patch 62).
+ *
+ * Its footprint is an ellipse in size.x x size.z around `position`, the middle of its floor; it rises to
+ * size.y, densest at the floor, and fades to nothing before its border.
+ */
+typedef struct R3D_FogBank {
+    Vector3 position;           ///< Middle of the floor
+    Quaternion rotation;        ///< Turn about `position`
+    Vector3 size;               ///< Full size along its own axes (m)
+    Color color;                ///< What the mist scatters (sRGB); alpha is unused
+    float density;              ///< Extinction in its thickest part (1/m)
+    float softness;             ///< Share of the radius its edge fades over, 0 to 1
+    float noise;                ///< How far patches are eaten out of it, 0 to 1
+    float noiseSize;            ///< Size of those patches (m)
+    Vector3 noiseOffset;        ///< How far the patches have drifted (m); repeats every R3D_FogBankNoisePeriod()
+} R3D_FogBank;
+
+/**
+ * @brief Queues fog banks for this frame (local patch 62).
+ *
+ * Call it between R3D_Begin() and R3D_End(); `banks` is copied. Any number, in any order: those out of view
+ * cost nothing on the GPU. They are lit by the frame's first directional light, with its shadow, and by the
+ * ambient light. `steps` is how many samples a view ray takes through them (the last call's counts).
+ */
+R3DAPI void R3D_PushFogBanks(const R3D_FogBank* banks, int count, int steps);
+
+/** @brief The distance (m) after which a bank's noise repeats along each axis: wrap a drift by it. */
+R3DAPI float R3D_FogBankNoisePeriod(float noiseSize);
+
 /**
  * @brief Leaves draws the camera can't see for later (local patch 59).
  *
diff --git a/include/r3d/r3d_profiler.h b/include/r3d/r3d_profiler.h
index 41313be..19ce817 100644
--- a/include/r3d/r3d_profiler.h
+++ b/include/r3d/r3d_profiler.h
@@ -45,6 +45,7 @@ typedef enum R3D_ProfilerPass {
     R3D_PROFILER_VFOG_TRANSMITTANCE,  ///< Volumetric fog: transmittance (full res)
     R3D_PROFILER_VFOG_RADIANCE,       ///< Volumetric fog: radiance march per light (half res)
     R3D_PROFILER_VFOG_COMPOSE,        ///< Volumetric fog: bilateral upsample + compose
+    R3D_PROFILER_FOG_BANKS,           ///< Fog banks: march (half res) + compose (local patch 62)
     R3D_PROFILER_FORWARD,             ///< Forward (unlit / blended) objects
     R3D_PROFILER_DOF,                 ///< Depth of field
     R3D_PROFILER_BLOOM,               ///< Bloom
diff --git a/shaders/scene/forward.frag b/shaders/scene/forward.frag
index 3edb5df..049fd5c 100644
--- a/shaders/scene/forward.frag
+++ b/shaders/scene/forward.frag
@@ -87,6 +87,9 @@ uniform bool uProbeInterior;
 #include <wrap/light.glsl>
 #include <wrap/env.glsl>
 #include <wrap/fog.glsl>
+#if defined(FOG_BANKS)
+#include <wrap/fogbank.glsl>
+#endif
 
 // ================================
 // User Override
@@ -240,4 +243,7 @@ void main()
 
     FragColor = vec4(ALBEDO * diff + spec + EMISSION, ALPHA);
     FragColor = FogColorMix(FragColor, vLinearDepth);
+#if defined(FOG_BANKS)
+    FragColor = FogBankMix(FragColor, gl_FragCoord.xy * uFrame.texelSize, distance(vPosition, uViewPosition));   // (local patch 62)
+#endif
 }
diff --git a/shaders/scene/unlit.frag b/shaders/scene/unlit.frag
index 435a2cf..99dfa1f 100644
--- a/shaders/scene/unlit.frag
+++ b/shaders/scene/unlit.frag
@@ -14,6 +14,9 @@
 
 #include <ubo/frame.glsl>
 #include <wrap/fog.glsl>
+#if defined(FOG_BANKS)
+#include <wrap/fogbank.glsl>
+#endif
 
 // ================================
 // In - Varyings
@@ -66,4 +69,7 @@ void main()
 
     FragColor = vec4(ALBEDO, ALPHA);
     FragColor = FogColorMix(FragColor, vLinearDepth);
+#if defined(FOG_BANKS)
+    FragColor = FogBankMix(FragColor, gl_FragCoord.xy * uFrame.texelSize, distance(vPosition, uViewPosition));   // (local patch 62)
+#endif
 }
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 503fccf..667525b 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -71,6 +71,8 @@
 #include <shaders/vfog_transmittance.frag.h>
 #include <shaders/vfog_radiance.frag.h>
 #include <shaders/vfog_compose.frag.h>
+#include <shaders/fogbank.frag.h>
+#include <shaders/fogbank_compose.frag.h>
 #include <shaders/dof.frag.h>
 #include <shaders/bloom.frag.h>
 #include <shaders/auto_exposure.frag.h>
@@ -1042,10 +1044,9 @@ bool r3d_shader_load_scene_geometry_fade(r3d_shader_custom_t* custom)
 // Local patch 38: forward.frag reads up to 13 textures besides the material's own samplers, and
 // WebGL 2 guarantees 16 per fragment shader. Where a material's four don't fit, its variant
 // computes the BRDF table's two values instead (env.glsl). NULL: nothing to define.
-static const char* forward_brdf_define(const r3d_shader_custom_t* custom)
+static const char* forward_brdf_define(const r3d_shader_custom_t* custom, int samplers)
 {
 #ifdef R3D_WEB
-    int samplers = 13;
     for (int i = 0; custom && i < R3D_MAX_SHADER_SAMPLERS && custom->data.samplers[i].name[0] != '\0'; i++)
     {
         samplers++;
@@ -1055,12 +1056,35 @@ static const char* forward_brdf_define(const r3d_shader_custom_t* custom)
     if (samplers > units) return "R3D_NO_BRDF_LUT";
 #else
     R3D_UNUSED(custom);
+    R3D_UNUSED(samplers);
 #endif
     return NULL;
 }
 
-bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom)
+// Local patch 62: whether a material's own samplers leave room for the fog banks' two (WebGL: the 13
+// above without the BRDF table, plus two). One that has too many stays without the banks' fog.
+static bool forward_banks_fit(const r3d_shader_custom_t* custom)
 {
+#ifdef R3D_WEB
+    int samplers = 14;
+    for (int i = 0; custom && i < R3D_MAX_SHADER_SAMPLERS && custom->data.samplers[i].name[0] != '\0'; i++)
+    {
+        samplers++;
+    }
+    GLint units = 16;
+    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
+    return samplers <= units;
+#else
+    R3D_UNUSED(custom);
+    return true;
+#endif
+}
+
+// Local patch 62: `banks` builds the variant that takes on the fog banks in front of the surface
+static bool load_scene_forward(r3d_shader_custom_t* custom, bool banks)
+{
+    bool fog = banks && forward_banks_fit(custom);
+
     char defNumIlluminationProbes[32] = {0};
     char defNumReflectionProbes[32]   = {0};
     char defNumLights[32]             = {0};
@@ -1070,7 +1094,7 @@ bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom)
     r3d_string_format(defNumLights, sizeof(defNumLights), "MAX_LIGHTS_FORWARD %i", R3D_SHADER_LIGHT_FORWARD_UBO_CAP);
 
     const char* VS_DEFINES[] = {"STAGE_VERT", "FORWARD", defNumLights};
-    const char* FS_DEFINES[] = {"STAGE_FRAG", "FORWARD", defNumLights, defNumIlluminationProbes, defNumReflectionProbes, forward_brdf_define(custom)};
+    const char* FS_DEFINES[] = {"STAGE_FRAG", "FORWARD", defNumLights, defNumIlluminationProbes, defNumReflectionProbes, forward_brdf_define(custom, fog ? 15 : 13), fog ? "FOG_BANKS" : NULL};
 
     const char* userCode = custom ? custom->program->userCode : NULL;
 
@@ -1084,7 +1108,9 @@ bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom)
         .userCode      = userCode,
     };
 
-    DECL_SHADER_SELECT(r3d_shader_scene_forward_t, scene, forward, custom);
+    r3d_shader_scene_forward_t* forward = (custom == NULL)
+        ? (banks ? &R3D_MOD_SHADER.scene.forwardBanks : &R3D_MOD_SHADER.scene.forward)
+        : (banks ? &custom->program->scene.forwardBanks : &custom->program->scene.forward);
     LOAD_SHADER_EX(forward, desc);
 
     SET_UNIFORM_BUFFER(forward, LightArrayBlock, R3D_SHADER_BLOCK_SLOT_LIGHT_ARRAY);
@@ -1117,6 +1143,7 @@ bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom)
     GET_LOCATION(forward, uSpecular);
     GET_LOCATION(forward, uViewPosition);
     GET_LOCATION(forward, uFade);
+    if (banks) GET_LOCATION(forward, uBankBlend);
 
     USE_SHADER(forward);
 
@@ -1134,6 +1161,11 @@ bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom)
     SET_SAMPLER(forward, uIrradianceTex, R3D_SHADER_SAMPLER_IBL_IRRADIANCE);
     SET_SAMPLER(forward, uPrefilterTex, R3D_SHADER_SAMPLER_IBL_PREFILTER);
     SET_SAMPLER(forward, uBrdfLutTex, R3D_SHADER_SAMPLER_IBL_BRDF_LUT);
+    if (banks)
+    {
+        SET_SAMPLER(forward, uBankLightTex, R3D_SHADER_SAMPLER_FOG_BANK_LIGHT);
+        SET_SAMPLER(forward, uBankRangeTex, R3D_SHADER_SAMPLER_FOG_BANK_RANGE);
+    }
 
     if (custom != NULL)
     {
@@ -1143,10 +1175,20 @@ bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom)
     return true;
 }
 
-bool r3d_shader_load_scene_unlit(r3d_shader_custom_t *custom)
+bool r3d_shader_load_scene_forward(r3d_shader_custom_t* custom)
+{
+    return load_scene_forward(custom, false);
+}
+
+bool r3d_shader_load_scene_forward_banks(r3d_shader_custom_t* custom)
+{
+    return load_scene_forward(custom, true);
+}
+
+static bool load_scene_unlit(r3d_shader_custom_t *custom, bool banks)   // (banks: local patch 62)
 {
     const char* VS_DEFINES[] = {"STAGE_VERT", "UNLIT"};
-    const char* FS_DEFINES[] = {"STAGE_FRAG", "UNLIT"};
+    const char* FS_DEFINES[] = {"STAGE_FRAG", "UNLIT", "FOG_BANKS"};
 
     const char* userCode = custom ? custom->program->userCode : NULL;
 
@@ -1156,11 +1198,13 @@ bool r3d_shader_load_scene_unlit(r3d_shader_custom_t *custom)
         .vsDefineCount = R3D_ARRAY_SIZE(VS_DEFINES),
         .fsTemplate    = UNLIT_FRAG,
         .fsDefines     = FS_DEFINES,
-        .fsDefineCount = R3D_ARRAY_SIZE(FS_DEFINES),
+        .fsDefineCount = banks ? 3 : 2,
         .userCode      = userCode,
     };
 
-    DECL_SHADER_SELECT(r3d_shader_scene_unlit_t, scene, unlit, custom);
+    r3d_shader_scene_unlit_t* unlit = (custom == NULL)
+        ? (banks ? &R3D_MOD_SHADER.scene.unlitBanks : &R3D_MOD_SHADER.scene.unlit)
+        : (banks ? &custom->program->scene.unlitBanks : &custom->program->scene.unlit);
     LOAD_SHADER_EX(unlit, desc);
 
     SET_UNIFORM_BUFFER(unlit, FrameBlock, R3D_SHADER_BLOCK_SLOT_FRAME);
@@ -1184,11 +1228,17 @@ bool r3d_shader_load_scene_unlit(r3d_shader_custom_t *custom)
     GET_LOCATION(unlit, uCutoffSign);
     GET_LOCATION(unlit, uFade);
     GET_LOCATION(unlit, uViewPosition);
+    if (banks) GET_LOCATION(unlit, uBankBlend);
 
     USE_SHADER(unlit);
 
     SET_SAMPLER(unlit, uBoneMatricesTex, R3D_SHADER_SAMPLER_BONE_MATRICES);
     SET_SAMPLER(unlit, uAlbedoMap, R3D_SHADER_SAMPLER_MAP_ALBEDO);
+    if (banks)
+    {
+        SET_SAMPLER(unlit, uBankLightTex, R3D_SHADER_SAMPLER_FOG_BANK_LIGHT);
+        SET_SAMPLER(unlit, uBankRangeTex, R3D_SHADER_SAMPLER_FOG_BANK_RANGE);
+    }
 
     if (custom != NULL)
     {
@@ -1198,6 +1248,16 @@ bool r3d_shader_load_scene_unlit(r3d_shader_custom_t *custom)
     return true;
 }
 
+bool r3d_shader_load_scene_unlit(r3d_shader_custom_t* custom)
+{
+    return load_scene_unlit(custom, false);
+}
+
+bool r3d_shader_load_scene_unlit_banks(r3d_shader_custom_t* custom)
+{
+    return load_scene_unlit(custom, true);
+}
+
 bool r3d_shader_load_scene_background(r3d_shader_custom_t* custom)
 {
     R3D_UNUSED(custom);
@@ -1344,7 +1404,7 @@ bool r3d_shader_load_scene_probe_forward(r3d_shader_custom_t* custom)
     r3d_string_format(defNumLights, sizeof(defNumLights), "MAX_LIGHTS_FORWARD %i", R3D_SHADER_LIGHT_FORWARD_UBO_CAP);
 
     const char* VS_DEFINES[] = {"STAGE_VERT", "PROBE", "PROBE_FORWARD", defNumLights};
-    const char* FS_DEFINES[] = {"STAGE_FRAG", "PROBE", "PROBE_FORWARD", defNumLights, defNumIlluminationProbes, defNumReflectionProbes, forward_brdf_define(custom)};
+    const char* FS_DEFINES[] = {"STAGE_FRAG", "PROBE", "PROBE_FORWARD", defNumLights, defNumIlluminationProbes, defNumReflectionProbes, forward_brdf_define(custom, 13)};
 
     const char* userCode = custom ? custom->program->userCode : NULL;
 
@@ -1775,6 +1835,74 @@ bool r3d_shader_load_deferred_vfog_compose(r3d_shader_custom_t* custom)
     return true;
 }
 
+// Local patch 62
+bool r3d_shader_load_deferred_fogbank(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+
+    char defNumIlluminationProbes[32] = {0};
+    char defNumReflectionProbes[32]   = {0};
+
+    r3d_string_format(defNumIlluminationProbes, sizeof(defNumIlluminationProbes), "MAX_ILLUMINATION_PROBES %i", R3D_SHADER_PROBE_ILLUMINATION_UBO_CAP);
+    r3d_string_format(defNumReflectionProbes, sizeof(defNumReflectionProbes), "MAX_REFLECTION_PROBES %i", R3D_SHADER_PROBE_REFLECTION_UBO_CAP);
+
+    const char* FS_DEFINES[] = {defNumIlluminationProbes, defNumReflectionProbes};
+
+    shader_source_desc_t desc = {
+        .vsTemplate    = SCREEN_VERT,
+        .fsTemplate    = FOGBANK_FRAG,
+        .fsDefines     = FS_DEFINES,
+        .fsDefineCount = R3D_ARRAY_SIZE(FS_DEFINES),
+    };
+
+    DECL_SHADER(r3d_shader_deferred_fogbank_t, deferred, fogbank);
+    LOAD_SHADER_EX(fogbank, desc);
+
+    SET_UNIFORM_BUFFER(fogbank, LightBlock, R3D_SHADER_BLOCK_SLOT_LIGHT);
+    SET_UNIFORM_BUFFER(fogbank, ViewBlock, R3D_SHADER_BLOCK_SLOT_VIEW);
+    SET_UNIFORM_BUFFER(fogbank, EnvBlock, R3D_SHADER_BLOCK_SLOT_ENV);
+    SET_UNIFORM_BUFFER(fogbank, FxBlock, R3D_SHADER_BLOCK_SLOT_FX);
+
+    USE_SHADER(fogbank);
+
+    SET_SAMPLER(fogbank, uDepthTex, R3D_SHADER_SAMPLER_BUFFER_DEPTH);
+    SET_SAMPLER(fogbank, uRadianceTex, R3D_SHADER_SAMPLER_BUFFER_VFOG_RAD);
+    SET_SAMPLER(fogbank, uBankTex, R3D_SHADER_SAMPLER_FOG_BANK_DATA);
+    SET_SAMPLER(fogbank, uNoiseTex, R3D_SHADER_SAMPLER_FOG_BANK_NOISE);
+    SET_SAMPLER(fogbank, uIrradianceTex, R3D_SHADER_SAMPLER_IBL_IRRADIANCE);
+    SET_SAMPLER(fogbank, uShadowDirTex, R3D_SHADER_SAMPLER_SHADOW_DIR);
+    SET_SAMPLER(fogbank, uShadowSpotTex, R3D_SHADER_SAMPLER_SHADOW_SPOT);
+    SET_SAMPLER(fogbank, uShadowOmniTex, R3D_SHADER_SAMPLER_SHADOW_OMNI);
+    SET_SAMPLER(fogbank, uShadowDirMinMaxTex, R3D_SHADER_SAMPLER_SHADOW_DIR_MINMAX);
+    SET_SAMPLER(fogbank, uFogSunVolTex, R3D_SHADER_SAMPLER_FOG_SUNVOL);
+
+    GET_LOCATION(fogbank, uFogSunVolEnabled);
+    GET_LOCATION(fogbank, uFogSunVolMin);
+    GET_LOCATION(fogbank, uFogSunVolInvExtent);
+    GET_LOCATION(fogbank, uFogSunVolHalfTexel);
+    GET_LOCATION(fogbank, uFirst);
+    GET_LOCATION(fogbank, uCount);
+    GET_LOCATION(fogbank, uSteps);
+    GET_LOCATION(fogbank, uSunEnabled);
+    GET_LOCATION(fogbank, uVFogLight);
+
+    return true;
+}
+
+bool r3d_shader_load_deferred_fogbank_compose(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+
+    DECL_SHADER(r3d_shader_deferred_fogbank_compose_t, deferred, fogbankCompose);
+    LOAD_SHADER(fogbankCompose, SCREEN_VERT, FOGBANK_COMPOSE_FRAG);
+
+    USE_SHADER(fogbankCompose);
+    SET_SAMPLER(fogbankCompose, uBankLightTex, R3D_SHADER_SAMPLER_FOG_BANK_LIGHT);
+    SET_SAMPLER(fogbankCompose, uDepthTex, R3D_SHADER_SAMPLER_BUFFER_DEPTH);
+
+    return true;
+}
+
 bool r3d_shader_load_post_dof(r3d_shader_custom_t* custom)
 {
     R3D_UNUSED(custom);
@@ -2169,6 +2297,8 @@ void r3d_shader_quit(void)
     UNLOAD_SHADER(scene.geometryFade);
     UNLOAD_SHADER(scene.forward);
     UNLOAD_SHADER(scene.unlit);
+    UNLOAD_SHADER(scene.forwardBanks);
+    UNLOAD_SHADER(scene.unlitBanks);
     UNLOAD_SHADER(scene.background);
     UNLOAD_SHADER(scene.skybox);
     UNLOAD_SHADER(scene.depth);
@@ -2186,6 +2316,8 @@ void r3d_shader_quit(void)
     UNLOAD_SHADER(deferred.vfogTransmittance);
     UNLOAD_SHADER(deferred.vfogRadiance);
     UNLOAD_SHADER(deferred.vfogCompose);
+    UNLOAD_SHADER(deferred.fogbank);
+    UNLOAD_SHADER(deferred.fogbankCompose);
 
     UNLOAD_SHADER(post.dof);
     UNLOAD_SHADER(post.bloom);
@@ -2241,6 +2373,13 @@ static const uint8_t WEB_SAMPLER_UNITS[R3D_SHADER_SAMPLER_COUNT] = {
     [R3D_SHADER_SAMPLER_SOURCE_2D_0] = 31,
     [R3D_SHADER_SAMPLER_SOURCE_1D_0] = 31,
 
+    // Fog banks (local patch 62): the march reads no material map, the forward pass no AO buffer. Not
+    // unit 5: the BRDF table is bound there once a frame, and the forward pass after the march reads it
+    [R3D_SHADER_SAMPLER_FOG_BANK_DATA] = 3,
+    [R3D_SHADER_SAMPLER_FOG_BANK_NOISE] = 2,
+    [R3D_SHADER_SAMPLER_FOG_BANK_LIGHT] = 28,
+    [R3D_SHADER_SAMPLER_FOG_BANK_RANGE] = 29,
+
     // Passes after the lighting, which read no shadow or ambient arrays
     [R3D_SHADER_SAMPLER_BUFFER_SCENE] = 11,
     [R3D_SHADER_SAMPLER_BUFFER_SELECTOR] = 12,
@@ -2420,6 +2559,8 @@ void r3d_shader_custom_free(r3d_shader_custom_t* custom)
             DELETE_PROGRAM(custom->program->scene.geometryPrepass.id);
             DELETE_PROGRAM(custom->program->scene.forward.id);
             DELETE_PROGRAM(custom->program->scene.unlit.id);
+            DELETE_PROGRAM(custom->program->scene.forwardBanks.id);
+            DELETE_PROGRAM(custom->program->scene.unlitBanks.id);
             DELETE_PROGRAM(custom->program->scene.depth.id);
             DELETE_PROGRAM(custom->program->scene.depthCube.id);
             DELETE_PROGRAM(custom->program->scene.probeForward.id);
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index c99c953..dcf3850 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -365,8 +365,14 @@ typedef enum {
   R3D_SHADER_SAMPLER_SOURCE_2D_1 = 43,
   R3D_SHADER_SAMPLER_SOURCE_CUBE_0 = 44,
 
+  // Fog banks (local patch 62)
+  R3D_SHADER_SAMPLER_FOG_BANK_DATA = 45,
+  R3D_SHADER_SAMPLER_FOG_BANK_NOISE = 46,
+  R3D_SHADER_SAMPLER_FOG_BANK_LIGHT = 47,
+  R3D_SHADER_SAMPLER_FOG_BANK_RANGE = 48,
+
   // Custom samplers
-  R3D_SHADER_SAMPLER_CUSTOM_1D = 45,
+  R3D_SHADER_SAMPLER_CUSTOM_1D = 49,
   R3D_SHADER_SAMPLER_CUSTOM_2D =
       R3D_SHADER_SAMPLER_CUSTOM_1D + R3D_MAX_SHADER_SAMPLERS,
   R3D_SHADER_SAMPLER_CUSTOM_3D =
@@ -435,6 +441,10 @@ static const GLenum R3D_MOD_SHADER_SAMPLER_TYPES[R3D_SHADER_SAMPLER_COUNT] = {
     [R3D_SHADER_SAMPLER_SOURCE_2D_0] = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_SOURCE_2D_1] = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_SOURCE_CUBE_0] = GL_TEXTURE_CUBE_MAP,
+    [R3D_SHADER_SAMPLER_FOG_BANK_DATA] = GL_TEXTURE_2D,
+    [R3D_SHADER_SAMPLER_FOG_BANK_NOISE] = GL_TEXTURE_3D,
+    [R3D_SHADER_SAMPLER_FOG_BANK_LIGHT] = GL_TEXTURE_2D,
+    [R3D_SHADER_SAMPLER_FOG_BANK_RANGE] = GL_TEXTURE_2D,
 
     // NOTE: Custom samplers are defined at initialization
     //       time in `R3D_MOD_SHADER.samplerTargets`
@@ -1016,6 +1026,9 @@ typedef struct {
   r3d_shader_uniform_float_t uSpecular;
   r3d_shader_uniform_vec3_t uViewPosition;
   r3d_shader_uniform_vec2_t uFade;
+  r3d_shader_uniform_sampler_t uBankLightTex;   // the FOG_BANKS variant's (local patch 62)
+  r3d_shader_uniform_sampler_t uBankRangeTex;
+  r3d_shader_uniform_int_t uBankBlend;
 } r3d_shader_scene_forward_t;
 
 typedef struct {
@@ -1034,6 +1047,9 @@ typedef struct {
   r3d_shader_uniform_float_t uCutoffSign;
   r3d_shader_uniform_vec2_t uFade;
   r3d_shader_uniform_vec3_t uViewPosition;
+  r3d_shader_uniform_sampler_t uBankLightTex;   // the FOG_BANKS variant's (local patch 62)
+  r3d_shader_uniform_sampler_t uBankRangeTex;
+  r3d_shader_uniform_int_t uBankBlend;
 } r3d_shader_scene_unlit_t;
 
 typedef struct {
@@ -1272,6 +1288,36 @@ typedef struct {
 #endif
 } r3d_shader_deferred_vfog_compose_t;
 
+// Local patch 62
+typedef struct {
+  GLuint id;
+  r3d_shader_uniform_sampler_t uDepthTex;
+  r3d_shader_uniform_sampler_t uRadianceTex;
+  r3d_shader_uniform_sampler_t uBankTex;
+  r3d_shader_uniform_sampler_t uNoiseTex;
+  r3d_shader_uniform_sampler_t uIrradianceTex;
+  r3d_shader_uniform_sampler_t uShadowDirTex;
+  r3d_shader_uniform_sampler_t uShadowSpotTex;
+  r3d_shader_uniform_sampler_t uShadowOmniTex;
+  r3d_shader_uniform_sampler_t uShadowDirMinMaxTex;
+  r3d_shader_uniform_sampler_t uFogSunVolTex;
+  r3d_shader_uniform_int_t uFogSunVolEnabled;
+  r3d_shader_uniform_vec3_t uFogSunVolMin;
+  r3d_shader_uniform_vec3_t uFogSunVolInvExtent;
+  r3d_shader_uniform_vec3_t uFogSunVolHalfTexel;
+  r3d_shader_uniform_int_t uFirst;
+  r3d_shader_uniform_int_t uCount;
+  r3d_shader_uniform_int_t uSteps;
+  r3d_shader_uniform_int_t uSunEnabled;
+  r3d_shader_uniform_int_t uVFogLight;
+} r3d_shader_deferred_fogbank_t;
+
+typedef struct {
+  GLuint id;
+  r3d_shader_uniform_sampler_t uBankLightTex;
+  r3d_shader_uniform_sampler_t uDepthTex;
+} r3d_shader_deferred_fogbank_compose_t;
+
 typedef struct {
   GLuint id;
   r3d_shader_uniform_sampler_t uSceneTex;
@@ -1387,6 +1433,8 @@ typedef struct {
       r3d_shader_scene_geometry_t geometryFade;     //< Dissolving over a distance band (local patch 58)
       r3d_shader_scene_forward_t forward;
       r3d_shader_scene_unlit_t unlit;
+      r3d_shader_scene_forward_t forwardBanks;      //< Fogged by the fog banks in front (local patch 62)
+      r3d_shader_scene_unlit_t unlitBanks;
       r3d_shader_scene_depth_t depth;
       r3d_shader_scene_depth_cube_t depthCube;
       r3d_shader_scene_probe_forward_t probeForward;
@@ -1487,6 +1535,8 @@ extern struct r3d_mod_shader {
     r3d_shader_scene_geometry_t geometryFade;       //< Dissolving over a distance band (local patch 58)
     r3d_shader_scene_forward_t forward;
     r3d_shader_scene_unlit_t unlit;
+    r3d_shader_scene_forward_t forwardBanks;        //< Fogged by the fog banks in front (local patch 62)
+    r3d_shader_scene_unlit_t unlitBanks;
     r3d_shader_scene_background_t background;
     r3d_shader_scene_skybox_t skybox;
     r3d_shader_scene_depth_t depth;
@@ -1508,6 +1558,8 @@ extern struct r3d_mod_shader {
     r3d_shader_deferred_vfog_transmittance_t vfogTransmittance;
     r3d_shader_deferred_vfog_radiance_t vfogRadiance;
     r3d_shader_deferred_vfog_compose_t vfogCompose;
+    r3d_shader_deferred_fogbank_t fogbank;
+    r3d_shader_deferred_fogbank_compose_t fogbankCompose;
   } deferred;
 
   // Post shaders
@@ -1605,6 +1657,10 @@ bool r3d_shader_load_deferred_fog(r3d_shader_custom_t *custom);
 bool r3d_shader_load_deferred_vfog_transmittance(r3d_shader_custom_t *custom);
 bool r3d_shader_load_deferred_vfog_radiance(r3d_shader_custom_t *custom);
 bool r3d_shader_load_deferred_vfog_compose(r3d_shader_custom_t *custom);
+bool r3d_shader_load_deferred_fogbank(r3d_shader_custom_t *custom);
+bool r3d_shader_load_deferred_fogbank_compose(r3d_shader_custom_t *custom);
+bool r3d_shader_load_scene_forward_banks(r3d_shader_custom_t *custom);
+bool r3d_shader_load_scene_unlit_banks(r3d_shader_custom_t *custom);
 bool r3d_shader_load_post_dof(r3d_shader_custom_t *custom);
 bool r3d_shader_load_post_bloom(r3d_shader_custom_t *custom);
 bool r3d_shader_load_post_auto_exposure(r3d_shader_custom_t *custom);
@@ -1666,6 +1722,8 @@ static const struct r3d_shader_loader {
     r3d_shader_loader_func geometry;
     r3d_shader_loader_func geometryPrepass;
     r3d_shader_loader_func geometryFade;
+    r3d_shader_loader_func forwardBanks;
+    r3d_shader_loader_func unlitBanks;
     r3d_shader_loader_func forward;
     r3d_shader_loader_func unlit;
     r3d_shader_loader_func background;
@@ -1688,6 +1746,8 @@ static const struct r3d_shader_loader {
     r3d_shader_loader_func vfogTransmittance;
     r3d_shader_loader_func vfogRadiance;
     r3d_shader_loader_func vfogCompose;
+    r3d_shader_loader_func fogbank;
+    r3d_shader_loader_func fogbankCompose;
   } deferred;
 
   // Post shaders
@@ -1768,6 +1828,8 @@ static const struct r3d_shader_loader {
             .geometry = r3d_shader_load_scene_geometry,
             .geometryPrepass = r3d_shader_load_scene_geometry_prepass,
             .geometryFade = r3d_shader_load_scene_geometry_fade,
+            .forwardBanks = r3d_shader_load_scene_forward_banks,
+            .unlitBanks = r3d_shader_load_scene_unlit_banks,
             .forward = r3d_shader_load_scene_forward,
             .unlit = r3d_shader_load_scene_unlit,
             .background = r3d_shader_load_scene_background,
@@ -1790,6 +1852,8 @@ static const struct r3d_shader_loader {
             .vfogTransmittance = r3d_shader_load_deferred_vfog_transmittance,
             .vfogRadiance = r3d_shader_load_deferred_vfog_radiance,
             .vfogCompose = r3d_shader_load_deferred_vfog_compose,
+            .fogbank = r3d_shader_load_deferred_fogbank,
+            .fogbankCompose = r3d_shader_load_deferred_fogbank_compose,
         },
 
     .post =
diff --git a/src/modules/r3d_target.c b/src/modules/r3d_target.c
index 07553fa..ab26c6b 100644
--- a/src/modules/r3d_target.c
+++ b/src/modules/r3d_target.c
@@ -125,6 +125,8 @@ static const target_config_t TARGET_CONFIG[] = {
     [R3D_TARGET_RADIANCE]    = { FORMAT_RGB16F,     1, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 2 + R3D_TARGET_AO_MIPS, {0} },
     [R3D_TARGET_SPECULAR]    = { FORMAT_RGB16F,     1, GL_NEAREST,                GL_NEAREST, 2, {0} },
     [R3D_TARGET_VFOG_RAD]    = { FORMAT_R11G11B10F, 2, GL_LINEAR,                 GL_LINEAR,  1, {0} },
+    [R3D_TARGET_FOG_BANK]       = { FORMAT_RGBA16F, 2, GL_LINEAR,                 GL_LINEAR,  1, {0} },   // (local patch 62)
+    [R3D_TARGET_FOG_BANK_RANGE] = { FORMAT_RGBA16F, 2, GL_LINEAR,                 GL_LINEAR,  1, {0} },
     [R3D_TARGET_SSAO_0]      = { FORMAT_R8,         1, GL_LINEAR,                 GL_LINEAR,  1, {0} },
     [R3D_TARGET_SSAO_1]      = { FORMAT_R8,         1, GL_LINEAR,                 GL_LINEAR,  1, {0} },
     [R3D_TARGET_SSIL_0]      = { FORMAT_RGBA16F,    2, GL_LINEAR,                 GL_LINEAR,  1, {0} },
diff --git a/src/modules/r3d_target.h b/src/modules/r3d_target.h
index bdbf3d4..775723e 100644
--- a/src/modules/r3d_target.h
+++ b/src/modules/r3d_target.h
@@ -35,6 +35,8 @@ typedef enum {
     R3D_TARGET_RADIANCE,        //< Full - Mip 2 + R3D_TARGET_AO_MIPS - RGB16F
     R3D_TARGET_SPECULAR,        //< Full - Mip 2 - RGB16F
     R3D_TARGET_VFOG_RAD,        //< Half - Mip 1 - R11G11B10F
+    R3D_TARGET_FOG_BANK,        //< Half - Mip 1 - RGBA16F (local patch 62)
+    R3D_TARGET_FOG_BANK_RANGE,  //< Half - Mip 1 - RGBA16F
     R3D_TARGET_SSAO_0,          //< Half - Mip 1 - R8
     R3D_TARGET_SSAO_1,          //< Half - Mip 1 - R8
     R3D_TARGET_SSIL_0,          //< Half - Mip 1 - RGBA16F
diff --git a/src/r3d_core.c b/src/r3d_core.c
index 31928ce..a2525f5 100644
--- a/src/r3d_core.c
+++ b/src/r3d_core.c
@@ -19,6 +19,7 @@
 #include "./modules/r3d_render.h"
 #include "./modules/r3d_light.h"
 #include "./modules/r3d_env.h"
+#include "./modules/r3d_fogbank.h"
 #include "./r3d_core_state.h"
 
 // ========================================
@@ -234,6 +235,7 @@ void R3D_Close(void)
 {
     R3D_ClearWorldOcclusion();  // local patch 11
     R3D_ClearSkyVisibility();   // local patch 52
+    r3d_fogbank_quit();         // local patch 62
     r3d_stack_destroy(R3D.stack);
     r3d_texture_quit();
     r3d_target_quit();
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index 0adeac9..43def40 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -31,6 +31,7 @@
 #include "./modules/r3d_render.h"
 #include "./modules/r3d_light.h"
 #include "./modules/r3d_env.h"
+#include "./modules/r3d_fogbank.h"  // (local patch 62)
 
 // ========================================
 // HELPER MACROS
@@ -230,8 +231,8 @@ typedef enum {
 static bool geometry_call_prepassable(const r3d_render_call_t* call);
 static void raster_geometry(const r3d_render_call_t* call, geometry_raster_mode_t mode);
 static void raster_decal(const r3d_render_call_t* call);
-static void raster_forward(const r3d_render_call_t* call);
-static void raster_unlit(const r3d_render_call_t* call, bool opaque);
+static void raster_forward(const r3d_render_call_t* call, bool fogBanks);
+static void raster_unlit(const r3d_render_call_t* call, bool opaque, bool fogBanks);
 
 static void pass_scene_shadows(void);
 static void pass_scene_shadow_minmax(void);
@@ -253,7 +254,8 @@ static void pass_deferred_compose(r3d_target_t sceneTarget, r3d_target_t ssrSour
 static void pass_deferred_fog(r3d_target_t sceneTarget);
 static void pass_deferred_volumetric_fog(r3d_target_t sceneTarget);
 
-static void pass_scene_forward(r3d_target_t sceneTarget);
+static void pass_fog_banks(r3d_target_t sceneTarget, int groupCount);
+static void pass_scene_forward(r3d_target_t sceneTarget, bool fogBanks);
 static void pass_scene_background(r3d_target_t sceneTarget);
 
 static r3d_target_t pass_post_setup(r3d_target_t sceneTarget);
@@ -300,6 +302,7 @@ void R3D_BeginPro(R3D_View view)
     r3d_env_probe_clear();
     r3d_render_clear();
     r3d_light_clear();
+    r3d_fogbank_clear();
 }
 
 void R3D_End(void)
@@ -376,6 +379,9 @@ void R3D_End(void)
     r3d_render_sort_list(R3D_RENDER_LIST_BLEND_INST, R3D.viewState.camera.position, R3D_RENDER_SORT_MATERIAL_ONLY);
     r3d_render_sort_list(R3D_RENDER_LIST_DECAL_INST, R3D.viewState.camera.position, R3D_RENDER_SORT_MATERIAL_ONLY);
 
+    // Local patch 62: the fog banks in view
+    int bankGroups = r3d_fogbank_prepare(&R3D.viewState.frustum, R3D.viewState.viewProj, R3D.viewState.camera.position);
+
     /* --- Clear all G-Buffer before writing in it --- */
 
     r3d_driver_set_depth_mask(GL_TRUE);
@@ -405,7 +411,7 @@ void R3D_End(void)
         bool vfog = R3D.environment.volumetricFog.enabled;
         bool dof  = R3D.environment.dof.mode;
 
-        if (ssil || ssgi || ssr || vfog || dof)
+        if (ssil || ssgi || ssr || vfog || dof || bankGroups > 0)
         {
             PROF_BEGIN(R3D_PROFILER_PYRAMID);
             // Monolith patch 10: only SSR reads the whole depth pyramid (SSGI, the fog and DoF
@@ -467,7 +473,12 @@ void R3D_End(void)
         PROF_PASS(R3D_PROFILER_FOG, pass_deferred_fog(sceneTarget));
     }
 
-    PROF_PASS(R3D_PROFILER_FORWARD, pass_scene_forward(sceneTarget));
+    if (bankGroups > 0)
+    {
+        PROF_PASS(R3D_PROFILER_FOG_BANKS, pass_fog_banks(sceneTarget, bankGroups));
+    }
+
+    PROF_PASS(R3D_PROFILER_FORWARD, pass_scene_forward(sceneTarget, bankGroups > 0));
 
     /* --- Applying effects over the scene and final blit --- */
 
@@ -2049,7 +2060,7 @@ void raster_decal(const r3d_render_call_t* call)
     }
 }
 
-void raster_forward(const r3d_render_call_t* call)
+void raster_forward(const r3d_render_call_t* call, bool fogBanks)
 {
     R3D_ASSERT(call->type == R3D_RENDER_CALL_MESH); //< Paranoid assert, should be fine
 
@@ -2059,64 +2070,77 @@ void raster_forward(const r3d_render_call_t* call)
     /* --- Use shader --- */
 
     R3D_SurfaceShader* shader = call->mesh.material.shader;
-    R3D_SHADER_USE_SELECT(scene.forward, shader);
+    r3d_shader_scene_forward_t* program = NULL;
+    if (fogBanks)   // (local patch 62: fogged by the banks in front)
+    {
+        R3D_SHADER_USE_SELECT(scene.forwardBanks, shader);
+        program = R3D_SHADER_SELECT(scene.forwardBanks, shader);
+        R3D_SHADER__BIND_SAMPLER_IMPL(program, uBankLightTex, r3d_target_get_level(R3D_TARGET_FOG_BANK, 1));
+        R3D_SHADER__BIND_SAMPLER_IMPL(program, uBankRangeTex, r3d_target_get_level(R3D_TARGET_FOG_BANK_RANGE, 1));
+        R3D_SHADER__SET_INT_IMPL(program, uBankBlend, (int)material->blendMode);
+    }
+    else
+    {
+        R3D_SHADER_USE_SELECT(scene.forward, shader);
+        program = R3D_SHADER_SELECT(scene.forward, shader);
+    }
 
     /* --- Set view related data --- */
 
     // NOTE: We don't use the UBO view position because this shader is reused by probes with their own view position
-    R3D_SHADER_SET_VEC3_SELECT(scene.forward, shader, uViewPosition, R3D.viewState.camera.position);
-    R3D_SHADER_SET_VEC2_SELECT(scene.forward, shader, uFade, material_fade(material));
+    R3D_SHADER__SET_VEC3_IMPL(program, uViewPosition, R3D.viewState.camera.position);
+    R3D_SHADER__SET_VEC2_IMPL(program, uFade, material_fade(material));
 
     /* --- Send matrices --- */
 
     Matrix matNormal = r3d_matrix_normal(&group->transform);
 
-    R3D_SHADER_SET_MAT4_SELECT(scene.forward, shader, uMatModel, group->transform);
-    R3D_SHADER_SET_MAT4_SELECT(scene.forward, shader, uMatNormal, matNormal);
+    R3D_SHADER__SET_MAT4_IMPL(program, uMatModel, group->transform);
+    R3D_SHADER__SET_MAT4_IMPL(program, uMatNormal, matNormal);
 
     /* --- Send skinning related data --- */
 
     if (group->skinTexture > 0)
     {
-        R3D_SHADER_BIND_SAMPLER_SELECT(scene.forward, shader, uBoneMatricesTex, group->skinTexture);
-        R3D_SHADER_SET_INT_SELECT(scene.forward, shader, uSkinning, true);
+        R3D_SHADER__BIND_SAMPLER_IMPL(program, uBoneMatricesTex, group->skinTexture);
+        R3D_SHADER__SET_INT_IMPL(program, uSkinning, true);
     }
     else
     {
-        R3D_SHADER_SET_INT_SELECT(scene.forward, shader, uSkinning, false);
+        R3D_SHADER__SET_INT_IMPL(program, uSkinning, false);
     }
 
     /* --- Send billboard related data --- */
 
-    R3D_SHADER_SET_INT_SELECT(scene.forward, shader, uBillboard, material->billboardMode);
+    R3D_SHADER__SET_INT_IMPL(program, uBillboard, material->billboardMode);
 
     /* --- Set factor material maps --- */
 
-    R3D_SHADER_SET_FLOAT_SELECT(scene.forward, shader, uEmissionEnergy, material->emission.energy);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.forward, shader, uAlphaCutoff, material->alphaCutoff);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.forward, shader, uCutoffSign, (material->transparencyMode == R3D_TRANSPARENCY_HYBRID) ? -1.0f : 0.0f);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.forward, shader, uNormalScale, material->normal.scale);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.forward, shader, uOcclusion, Clamp(material->orm.occlusion, 0.0f, 1.0f));
-    R3D_SHADER_SET_FLOAT_SELECT(scene.forward, shader, uRoughness, Clamp(material->orm.roughness, 0.0f, 1.0f));
-    R3D_SHADER_SET_FLOAT_SELECT(scene.forward, shader, uMetalness, Clamp(material->orm.metalness, 0.0f, 1.0f));
-    R3D_SHADER_SET_FLOAT_SELECT(scene.forward, shader, uSpecular, Clamp(material->orm.specular, 0.0f, 1.0f));
+    R3D_SHADER__SET_FLOAT_IMPL(program, uEmissionEnergy, material->emission.energy);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uAlphaCutoff, material->alphaCutoff);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uCutoffSign, (material->transparencyMode == R3D_TRANSPARENCY_HYBRID) ? -1.0f : 0.0f);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uNormalScale, material->normal.scale);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uOcclusion, Clamp(material->orm.occlusion, 0.0f, 1.0f));
+    R3D_SHADER__SET_FLOAT_IMPL(program, uRoughness, Clamp(material->orm.roughness, 0.0f, 1.0f));
+    R3D_SHADER__SET_FLOAT_IMPL(program, uMetalness, Clamp(material->orm.metalness, 0.0f, 1.0f));
+    R3D_SHADER__SET_FLOAT_IMPL(program, uSpecular, Clamp(material->orm.specular, 0.0f, 1.0f));
 
     /* --- Set texcoord offset/scale --- */
 
-    R3D_SHADER_SET_VEC2_SELECT(scene.forward, shader, uTexCoordOffset, material->uvOffset);
-    R3D_SHADER_SET_VEC2_SELECT(scene.forward, shader, uTexCoordScale, material->uvScale);
+    R3D_SHADER__SET_VEC2_IMPL(program, uTexCoordOffset, material->uvOffset);
+    R3D_SHADER__SET_VEC2_IMPL(program, uTexCoordScale, material->uvScale);
 
     /* --- Set color material maps --- */
 
-    R3D_SHADER_SET_COL4_SELECT(scene.forward, shader, uAlbedoColor, material->albedo.color);
-    R3D_SHADER_SET_COL3_SELECT(scene.forward, shader, uEmissionColor, material->emission.color);
+    R3D_SHADER__SET_COL4_IMPL(program, uAlbedoColor, material->albedo.color);
+    R3D_SHADER__SET_COL3_IMPL(program, uEmissionColor, material->emission.color);
 
     /* --- Bind active texture maps --- */
 
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.forward, shader, uAlbedoMap, R3D_TEXTURE_SELECT(material->albedo.texture.id, WHITE));
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.forward, shader, uNormalMap, R3D_TEXTURE_SELECT(material->normal.texture.id, NORMAL));
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.forward, shader, uEmissionMap, R3D_TEXTURE_SELECT(material->emission.texture.id, WHITE));
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.forward, shader, uOrmMap, R3D_TEXTURE_SELECT(material->orm.texture.id, WHITE));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uAlbedoMap, R3D_TEXTURE_SELECT(material->albedo.texture.id, WHITE));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uNormalMap, R3D_TEXTURE_SELECT(material->normal.texture.id, NORMAL));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uEmissionMap, R3D_TEXTURE_SELECT(material->emission.texture.id, WHITE));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uOrmMap, R3D_TEXTURE_SELECT(material->orm.texture.id, WHITE));
 
     /* --- Applying material parameters that are independent of shaders --- */
 
@@ -2129,17 +2153,17 @@ void raster_forward(const r3d_render_call_t* call)
 
     if (r3d_render_has_instances(group))
     {
-        R3D_SHADER_SET_INT_SELECT(scene.forward, shader, uInstancing, true);
+        R3D_SHADER__SET_INT_IMPL(program, uInstancing, true);
         r3d_render_draw_instanced(call);
     }
     else
     {
-        R3D_SHADER_SET_INT_SELECT(scene.forward, shader, uInstancing, false);
+        R3D_SHADER__SET_INT_IMPL(program, uInstancing, false);
         r3d_render_draw(call);
     }
 }
 
-void raster_unlit(const r3d_render_call_t* call, bool opaque)
+void raster_unlit(const r3d_render_call_t* call, bool opaque, bool fogBanks)
 {
     R3D_ASSERT(call->type == R3D_RENDER_CALL_MESH); //< Paranoid assert, should be fine
 
@@ -2149,50 +2173,63 @@ void raster_unlit(const r3d_render_call_t* call, bool opaque)
     /* --- Use shader --- */
 
     R3D_SurfaceShader* shader = call->mesh.material.shader;
-    R3D_SHADER_USE_SELECT(scene.unlit, shader);
+    r3d_shader_scene_unlit_t* program = NULL;
+    if (fogBanks)   // (local patch 62: fogged by the banks in front)
+    {
+        R3D_SHADER_USE_SELECT(scene.unlitBanks, shader);
+        program = R3D_SHADER_SELECT(scene.unlitBanks, shader);
+        R3D_SHADER__BIND_SAMPLER_IMPL(program, uBankLightTex, r3d_target_get_level(R3D_TARGET_FOG_BANK, 1));
+        R3D_SHADER__BIND_SAMPLER_IMPL(program, uBankRangeTex, r3d_target_get_level(R3D_TARGET_FOG_BANK_RANGE, 1));
+        R3D_SHADER__SET_INT_IMPL(program, uBankBlend, opaque ? (int)R3D_BLEND_ALPHA : (int)material->blendMode);
+    }
+    else
+    {
+        R3D_SHADER_USE_SELECT(scene.unlit, shader);
+        program = R3D_SHADER_SELECT(scene.unlit, shader);
+    }
 
     /* --- Send matrices --- */
 
     Matrix matNormal = r3d_matrix_normal(&group->transform);
 
-    R3D_SHADER_SET_MAT4_SELECT(scene.unlit, shader, uMatModel, group->transform);
-    R3D_SHADER_SET_MAT4_SELECT(scene.unlit, shader, uMatNormal, matNormal);
+    R3D_SHADER__SET_MAT4_IMPL(program, uMatModel, group->transform);
+    R3D_SHADER__SET_MAT4_IMPL(program, uMatNormal, matNormal);
 
     /* --- Send skinning related data --- */
 
     if (group->skinTexture > 0)
     {
-        R3D_SHADER_BIND_SAMPLER_SELECT(scene.unlit, shader, uBoneMatricesTex, group->skinTexture);
-        R3D_SHADER_SET_INT_SELECT(scene.unlit, shader, uSkinning, true);
+        R3D_SHADER__BIND_SAMPLER_IMPL(program, uBoneMatricesTex, group->skinTexture);
+        R3D_SHADER__SET_INT_IMPL(program, uSkinning, true);
     }
     else
     {
-        R3D_SHADER_SET_INT_SELECT(scene.unlit, shader, uSkinning, false);
+        R3D_SHADER__SET_INT_IMPL(program, uSkinning, false);
     }
 
     /* --- Send billboard related data --- */
 
-    R3D_SHADER_SET_INT_SELECT(scene.unlit, shader, uBillboard, material->billboardMode);
+    R3D_SHADER__SET_INT_IMPL(program, uBillboard, material->billboardMode);
 
     /* --- Set texcoord offset/scale --- */
 
-    R3D_SHADER_SET_VEC2_SELECT(scene.unlit, shader, uTexCoordOffset, material->uvOffset);
-    R3D_SHADER_SET_VEC2_SELECT(scene.unlit, shader, uTexCoordScale, material->uvScale);
+    R3D_SHADER__SET_VEC2_IMPL(program, uTexCoordOffset, material->uvOffset);
+    R3D_SHADER__SET_VEC2_IMPL(program, uTexCoordScale, material->uvScale);
 
     /* --- Set color material maps --- */
 
     bool hybrid = (material->transparencyMode == R3D_TRANSPARENCY_HYBRID);
     float cutoffSign = opaque ? 1.0f : (hybrid ? -1.0f : 0.0f);
 
-    R3D_SHADER_SET_COL4_SELECT(scene.unlit, shader, uAlbedoColor, material->albedo.color);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.unlit, shader, uAlphaCutoff, material->alphaCutoff);
-    R3D_SHADER_SET_FLOAT_SELECT(scene.unlit, shader, uCutoffSign, cutoffSign);
-    R3D_SHADER_SET_VEC2_SELECT(scene.unlit, shader, uFade, material_fade(material));
-    R3D_SHADER_SET_VEC3_SELECT(scene.unlit, shader, uViewPosition, R3D.viewState.camera.position);
+    R3D_SHADER__SET_COL4_IMPL(program, uAlbedoColor, material->albedo.color);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uAlphaCutoff, material->alphaCutoff);
+    R3D_SHADER__SET_FLOAT_IMPL(program, uCutoffSign, cutoffSign);
+    R3D_SHADER__SET_VEC2_IMPL(program, uFade, material_fade(material));
+    R3D_SHADER__SET_VEC3_IMPL(program, uViewPosition, R3D.viewState.camera.position);
 
     /* --- Bind active texture maps --- */
 
-    R3D_SHADER_BIND_SAMPLER_SELECT(scene.unlit, shader, uAlbedoMap, R3D_TEXTURE_SELECT(material->albedo.texture.id, WHITE));
+    R3D_SHADER__BIND_SAMPLER_IMPL(program, uAlbedoMap, R3D_TEXTURE_SELECT(material->albedo.texture.id, WHITE));
 
     /* --- Applying material parameters that are independent of shaders --- */
 
@@ -2205,12 +2242,12 @@ void raster_unlit(const r3d_render_call_t* call, bool opaque)
 
     if (r3d_render_has_instances(group))
     {
-        R3D_SHADER_SET_INT_SELECT(scene.unlit, shader, uInstancing, true);
+        R3D_SHADER__SET_INT_IMPL(program, uInstancing, true);
         r3d_render_draw_instanced(call);
     }
     else
     {
-        R3D_SHADER_SET_INT_SELECT(scene.unlit, shader, uInstancing, false);
+        R3D_SHADER__SET_INT_IMPL(program, uInstancing, false);
         r3d_render_draw(call);
     }
 }
@@ -3313,7 +3350,92 @@ void pass_deferred_volumetric_fog(r3d_target_t sceneTarget)
     PROF_END();
 }
 
-void pass_scene_forward(r3d_target_t sceneTarget)
+// Local patch 62: the screen pixels of a rectangle in NDC, `margin` pixels wider, on a w x h target
+static r3d_rect_t ndc_rect(Vector2 min, Vector2 max, int w, int h, int margin)
+{
+    int x0 = (int)floorf((min.x * 0.5f + 0.5f) * w) - margin, x1 = (int)ceilf((max.x * 0.5f + 0.5f) * w) + margin;
+    int y0 = (int)floorf((min.y * 0.5f + 0.5f) * h) - margin, y1 = (int)ceilf((max.y * 0.5f + 0.5f) * h) + margin;
+    x0 = R3D_MAX(x0, 0); y0 = R3D_MAX(y0, 0);
+    x1 = R3D_MIN(x1, w); y1 = R3D_MIN(y1, h);
+    return (r3d_rect_t){ x0, y0, R3D_MAX(x1 - x0, 0), R3D_MAX(y1 - y0, 0) };
+}
+
+// Local patch 62: the fog banks, marched at half resolution and blended over the fogged scene
+void pass_fog_banks(r3d_target_t sceneTarget, int groupCount)
+{
+    r3d_driver_disable(GL_STENCIL_TEST);
+    r3d_driver_disable(GL_DEPTH_TEST);
+    r3d_driver_disable(GL_CULL_FACE);
+    r3d_driver_enable(GL_BLEND);
+
+    // Premultiplied, farthest group first
+    r3d_driver_set_blend_func(GL_FUNC_ADD, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
+
+    /* --- March --- */
+
+    R3D_TARGET_BIND_CLEAR(1, false, R3D_TARGET_FOG_BANK, R3D_TARGET_FOG_BANK_RANGE);
+    r3d_driver_enable(GL_SCISSOR_TEST);
+
+    R3D_SHADER_USE(deferred.fogbank);
+    R3D_SHADER_BIND_SAMPLER(deferred.fogbank, uDepthTex, r3d_target_get_level(R3D_TARGET_DEPTH, 1));
+    R3D_SHADER_BIND_SAMPLER(deferred.fogbank, uBankTex, r3d_fogbank_data_texture());
+    R3D_SHADER_BIND_SAMPLER(deferred.fogbank, uNoiseTex, r3d_fogbank_noise_texture());
+    R3D_SHADER_BIND_SAMPLER(deferred.fogbank, uShadowDirMinMaxTex, r3d_light_shadow_minmax_map());
+    R3D_SHADER_SET_INT(deferred.fogbank, uSteps, r3d_fogbank_steps());
+
+    bool vfog = R3D.environment.volumetricFog.enabled;
+    R3D_SHADER_SET_INT(deferred.fogbank, uVFogLight, vfog ? 1 : 0);
+    if (vfog) R3D_SHADER_BIND_SAMPLER(deferred.fogbank, uRadianceTex, r3d_target_get_level(R3D_TARGET_VFOG_RAD, 1));
+
+    const r3d_light_fog_sunvol_t* sunVol = &R3D_MOD_LIGHT.fogSunVol;
+    R3D_SHADER_SET_INT(deferred.fogbank, uFogSunVolEnabled, sunVol->valid ? 1 : 0);
+    if (sunVol->valid)
+    {
+        R3D_SHADER_BIND_SAMPLER(deferred.fogbank, uFogSunVolTex, sunVol->texture);
+        R3D_SHADER_SET_VEC3(deferred.fogbank, uFogSunVolMin, sunVol->min);
+        R3D_SHADER_SET_VEC3(deferred.fogbank, uFogSunVolInvExtent,
+            (Vector3){ 1.0f / sunVol->extent.x, 1.0f / sunVol->extent.y, 1.0f / sunVol->extent.z });
+        R3D_SHADER_SET_VEC3(deferred.fogbank, uFogSunVolHalfTexel,
+            (Vector3){ 0.5f / sunVol->dims[0], 0.5f / sunVol->dims[1], 0.5f / sunVol->dims[2] });
+    }
+
+    const r3d_light_data_t* sun = deferred_sun();
+    R3D_SHADER_SET_INT(deferred.fogbank, uSunEnabled, sun ? 1 : 0);
+    if (sun) upload_light_block(sun);
+
+    const r3d_fogbank_group_t* groups = r3d_fogbank_groups();
+    Vector2 min = { 1.0f, 1.0f }, max = { -1.0f, -1.0f };
+    for (int i = 0; i < groupCount; i++)
+    {
+        r3d_rect_t r = ndc_rect(groups[i].minNdc, groups[i].maxNdc, R3D_TARGET_SIZE_W / 2, R3D_TARGET_SIZE_H / 2, 1);
+        if (r.w == 0 || r.h == 0) continue;
+        r3d_driver_set_scissor(r.x, r.y, r.w, r.h);
+        R3D_SHADER_SET_INT(deferred.fogbank, uFirst, groups[i].first);
+        R3D_SHADER_SET_INT(deferred.fogbank, uCount, groups[i].count);
+        R3D_RENDER_SCREEN();
+        min = Vector2Min(min, groups[i].minNdc);
+        max = Vector2Max(max, groups[i].maxNdc);
+    }
+
+    /* --- Compose --- */
+
+    R3D_TARGET_BIND_LOAD(0, true, sceneTarget);   // with depth: see pass_deferred_fog (local patch 20)
+    R3D_SHADER_USE(deferred.fogbankCompose);
+    R3D_SHADER_BIND_SAMPLER(deferred.fogbankCompose, uBankLightTex, r3d_target_get_level(R3D_TARGET_FOG_BANK, 1));
+    R3D_SHADER_BIND_SAMPLER(deferred.fogbankCompose, uDepthTex, r3d_target_get_levels(R3D_TARGET_DEPTH, 0, 1));
+
+    r3d_rect_t r = ndc_rect(min, max, R3D_TARGET_SIZE_W, R3D_TARGET_SIZE_H, 4);
+    if (r.w > 0 && r.h > 0)
+    {
+        r3d_driver_set_scissor(r.x, r.y, r.w, r.h);
+        R3D_RENDER_SCREEN();
+    }
+
+    r3d_driver_set_scissor(0, 0, R3D_TARGET_SIZE_W, R3D_TARGET_SIZE_H);
+    r3d_driver_disable(GL_SCISSOR_TEST);
+}
+
+void pass_scene_forward(r3d_target_t sceneTarget, bool fogBanks)
 {
     R3D_TARGET_BIND_LOAD(0, true, sceneTarget);
 
@@ -3328,7 +3450,7 @@ void pass_scene_forward(r3d_target_t sceneTarget)
     #define COND (IS_MESH_VISIBLE_CAMERA(call->mesh.instance) && (call->mesh.material.unlit))
     R3D_RENDER_FOR_EACH(call, COND, &R3D.viewState.frustum, R3D_RENDER_LIST_OPAQUE_INST, R3D_RENDER_LIST_OPAQUE)
     {
-        raster_unlit(call, true);
+        raster_unlit(call, true, fogBanks);
     }
     #undef COND
 
@@ -3342,11 +3464,11 @@ void pass_scene_forward(r3d_target_t sceneTarget)
         if (!call->mesh.material.unlit)
         {
             upload_light_array_block_for_mesh(call, true);
-            raster_forward(call);
+            raster_forward(call, fogBanks);
         }
         else
         {
-            raster_unlit(call, false);
+            raster_unlit(call, false, fogBanks);
         }
     }
 
@@ -4010,6 +4132,7 @@ static const char* PROF_PASS_NAMES[R3D_PROFILER_PASS_COUNT] = {
     [R3D_PROFILER_VFOG_TRANSMITTANCE] = "vfog transmit",
     [R3D_PROFILER_VFOG_RADIANCE]      = "vfog radiance",
     [R3D_PROFILER_VFOG_COMPOSE]       = "fog + vfog compose",
+    [R3D_PROFILER_FOG_BANKS]          = "fog banks",
     [R3D_PROFILER_FORWARD]            = "forward",
     [R3D_PROFILER_DOF]                = "DoF",
     [R3D_PROFILER_BLOOM]              = "bloom",
```

The new files are not repeated here: see the files themselves.

## Patch 63: a deleted cubemap is forgotten, `geometryFade` is freed (2026-12-27)

**Symptoms.** (1) After two live edits in a row of a map with variations, with no frame between them, the scene could lose the light of its sky. (2) Every custom surface shader that had drawn a dissolving object leaked a GPU program when it was unloaded.

**Causes.** (1) `r3d_shader_bind_sampler` skips a texture whose name is bound already and forgets the names only at the end of a frame. Each full upload makes a temporary cubemap for the ambient map and deletes it; GL may give its name to the next one, which was then taken for bound, so the irradiance was computed from no texture. (2) `r3d_shader_custom_free` didn't delete the program patch 58 added.

**Fix.** `R3D_UnloadCubemap` calls the new `r3d_shader_forget_texture`; `r3d_shader_custom_free` deletes `scene.geometryFade`.

**Verification.** `tests/unit/variation_edits_test.c`, case `live-twice`: the live picture equals the written map's (it fails without the fix).

Files: `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`, `src/r3d_cubemap.c`.

```diff
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 667525b..4ecdd07 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -2557,6 +2557,7 @@ void r3d_shader_custom_free(r3d_shader_custom_t* custom)
         case R3D_SHADER_CUSTOM_SURFACE:
             DELETE_PROGRAM(custom->program->scene.geometry.id);
             DELETE_PROGRAM(custom->program->scene.geometryPrepass.id);
+            DELETE_PROGRAM(custom->program->scene.geometryFade.id);
             DELETE_PROGRAM(custom->program->scene.forward.id);
             DELETE_PROGRAM(custom->program->scene.unlit.id);
             DELETE_PROGRAM(custom->program->scene.forwardBanks.id);
@@ -2682,6 +2683,24 @@ void r3d_shader_custom_bind_samplers(r3d_shader_custom_t* shader)
     }
 }
 
+void r3d_shader_forget_texture(GLuint texture)
+{
+    if (texture == 0) return;
+#ifdef R3D_WEB
+    for (int unit = 0; unit < R3D_WEB_TEXTURE_UNITS; unit++)
+    {
+        for (int i = 0; i < 4; i++)
+        {
+            if (R3D_MOD_SHADER.webBindings[unit][i] == texture) R3D_MOD_SHADER.webBindings[unit][i] = 0;
+        }
+    }
+#endif
+    for (int iSampler = 0; iSampler < R3D_SHADER_SAMPLER_COUNT; iSampler++)
+    {
+        if (R3D_MOD_SHADER.samplerBindings[iSampler] == texture) R3D_MOD_SHADER.samplerBindings[iSampler] = 0;
+    }
+}
+
 void r3d_shader_invalidate_cache(void)
 {
     // Disable current program shader
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index dcf3850..68c3b31 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -2000,4 +2000,10 @@ void r3d_shader_custom_bind_samplers(r3d_shader_custom_t *shader);
  */
 void r3d_shader_invalidate_cache(void);
 
+/*
+ * Local patch 63: call after deleting a texture that shaders sampled: GL may give its name to the next
+ * one, which would then pass for bound already.
+ */
+void r3d_shader_forget_texture(GLuint texture);
+
 #endif // R3D_MODULE_SHADER_H
diff --git a/src/r3d_cubemap.c b/src/r3d_cubemap.c
index 66db32e..212c08c 100644
--- a/src/r3d_cubemap.c
+++ b/src/r3d_cubemap.c
@@ -105,6 +105,7 @@ void R3D_UnloadCubemap(R3D_Cubemap cubemap)
 {
     glDeleteFramebuffers(1, &cubemap.fbo);
     glDeleteTextures(1, &cubemap.texture);
+    r3d_shader_forget_texture(cubemap.texture);     // (local patch 63)
 }
 
 // ========================================
```

## Patch 64: reflection probes with a box (2026-12-27)

**Symptom.** Reflections went when the camera looked down: SSR shows only what is on the screen, and R3D's own probes draw the scene with its forward shader (16 lights a mesh, the camera's shadow maps and mesh levels, no fog), have a round reach and no parallax correction.

**Fix** (design: `docs/reflection-probes.md`). A second kind of probe beside R3D's own, which stay as they are:
- `R3D_LoadProbeBoxes` / `R3D_UnloadProbeBoxes` reserve pictures. They are layers of the ambient maps' prefilter array, so no program needs another sampler: while any are loaded the array's faces grow to their size (256 px), and an ambient map is the same chain of levels as before, from level `uPrefilterBase` on.
- `R3D_GetProbeFaceCamera` and `R3D_BeginProbeFace` … `R3D_End` take one face with an ordinary deferred frame. `R3D_End` stops after the forward pass and averages the scene into the face (`prepare/probe_face.frag`); after the sixth it filters the picture for each roughness. `r3d_pass_prepare_prefilter` takes the target's size for that.
- `R3D_PushProbeBoxes` says which count in a frame (at most `R3D_SHADER_PROBE_REFLECTION_UBO_CAP`, 16). `E_SampleProbeBox` (`wrap/env.glsl`) weighs them (1 inside the box, down to 0 over `fade` outside it), reads each in the direction corrected for its walls, and leaves the rest to the ambient map. They count in the order pushed: each covers those after it, and the loop ends at a covered pixel. Box probes get the specular occlusion without the sky's visibility: they know what hides the sky.
- `ssr.frag` has two programs too: `prepare.ssr[1]` (`PROBE_BOXES`) while box probes count. It fades a hit out by its distance from the reflecting point (0.5 to 2 m, `PROBE_SSR_FULL` / `PROBE_SSR_NONE`) times the cover of the boxes there (`lib/probe_box.glsl`, shared with `env.glsl`): farther things come from the probe at every angle, or their reflection would change as they leave the screen.
- `compose.frag` weighs SSR with the BRDF table when box probes count, as the probes are, or a reflection would change its brightness where SSR hands over to them. Without any it is as before.
- The ambient pass has two programs: `deferred.ambient[1]` while pictures are loaded, `[0]` (`NO_PROBE_BOXES`) otherwise. One program for both cost maps without probes 0.02 ms (4 % of the pass).

Without loaded probes the array, the levels read and the picture are the same as before the patch.

**Verification.** `check_r3d_shaders.py`, plain and `--es`; `tests/probes`: camera from level to straight down, two runs with the same pixels; maps without probes: 0 pixels different from the build before.

Files: `shaders/prepare/probe_face.frag` (new), `CMakeLists.txt`, `include/r3d/r3d_probe.h`, `shaders/deferred/ambient.frag`, `shaders/deferred/compose.frag`, `shaders/include/lib/ibl.glsl`, `shaders/include/ubo/env.glsl`, `shaders/include/wrap/env.glsl`, `shaders/prepare/ssr.frag`, `shaders/scene/forward.frag`, `src/common/r3d_pass.c`, `src/common/r3d_pass.h`, `src/modules/r3d_env.c`, `src/modules/r3d_env.h`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`, `src/r3d_ambient_map.c`, `src/r3d_draw.c`, `src/r3d_probe.c`.

```diff
diff --git a/CMakeLists.txt b/CMakeLists.txt
index 62a3aaa..ab26f4b 100644
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -345,6 +345,7 @@ embed_shaders(${PROJECT_NAME}
     "${R3D_ROOT_PATH}/shaders/prepare/cubemap_from_equirectangular.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/cubemap_irradiance.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/cubemap_prefilter.frag"
+    "${R3D_ROOT_PATH}/shaders/prepare/probe_face.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/cubemap_procedural_sky.frag"
     "${R3D_ROOT_PATH}/shaders/prepare/cubemap_custom_sky.frag"
     # Scene
diff --git a/include/r3d/r3d_probe.h b/include/r3d/r3d_probe.h
index 7b2d395..2917f2f 100644
--- a/include/r3d/r3d_probe.h
+++ b/include/r3d/r3d_probe.h
@@ -10,6 +10,7 @@
 #define R3D_PROBE_H
 
 #include "./r3d_platform.h"
+#include "./r3d_camera.h"
 #include <raylib.h>
 #include <stdint.h>
 
@@ -47,6 +48,23 @@ typedef struct R3D_Probe {
     bool shadows;           ///< Whether shadows are included in the capture
 } R3D_Probe;
 
+/**
+ * @brief A reflection probe with a box (local patch 64).
+ *
+ * Surfaces inside the box take their reflections from its picture, corrected as if everything the picture
+ * shows were on its walls: the box's own sides, or farther out where a side is open. Where boxes overlap they mix; where none reaches, the ambient map counts.
+ */
+typedef struct R3D_ProbeBox {
+    uint32_t handle;        ///< From R3D_LoadProbeBoxes()
+    Vector3 eye;            ///< Where the picture was taken
+    Vector3 center;         ///< Middle of the box
+    Vector3 size;           ///< Full size along its own axes
+    Quaternion rotation;    ///< Turn of the box about its middle
+    BoundingBox walls;      ///< Where the walls are, from `center` along the box's own axes; holds the box
+    float fade;             ///< How far outside the box it fades out
+    float strength;         ///< 0 to 1, times its weight
+} R3D_ProbeBox;
+
 // ========================================
 // PUBLIC API
 // ========================================
@@ -74,6 +92,38 @@ R3DAPI void R3D_UnloadProbe(R3D_Probe probe);
  */
 R3DAPI bool R3D_IsProbeValid(R3D_Probe probe);
 
+/**
+ * @brief Reserves pictures for `count` box probes (local patch 64).
+ *
+ * `faceSize` is a power of two, at least the ambient maps' (R3D_HINT_IBL_PREFILTER_SIZE); while any are loaded
+ * the first call's counts. Load all of a scene in one call: each call may move every picture there is.
+ */
+R3DAPI bool R3D_LoadProbeBoxes(uint32_t* handles, int count, int faceSize);
+
+/** @brief Releases them. With the last one the memory for the larger faces goes too. */
+R3DAPI void R3D_UnloadProbeBoxes(const uint32_t* handles, int count);
+
+/** @brief The camera (90 degrees) that sees face 0 to 5 of a probe's picture. */
+R3DAPI Camera3D R3D_GetProbeFaceCamera(Vector3 eye, int face);
+
+/**
+ * @brief Begins a frame that becomes one face of a box probe's picture, instead of R3D_Begin().
+ *
+ * Push and draw the scene as for any frame, then R3D_End(): it stops before the effects of the picture as a
+ * whole (screen shaders, depth of field, bloom, exposure, tonemapping, anti-aliasing) and draws nothing on the
+ * screen. After face 5 the picture is filtered and replaces the probe's last one. Take the six faces of one
+ * probe in order; other frames may come between them.
+ */
+R3DAPI void R3D_BeginProbeFace(uint32_t handle, int face, R3D_Camera camera);
+
+/**
+ * @brief The box probes of this frame, between R3D_Begin() and R3D_End(). `probes` is copied.
+ *
+ * At most 16 count (the last call's first 16). Where boxes overlap the earlier one covers the later: push small
+ * boxes before the large ones around them.
+ */
+R3DAPI void R3D_PushProbeBoxes(const R3D_ProbeBox* probes, int count);
+
 #ifdef __cplusplus
 } // extern "C"
 #endif
diff --git a/shaders/deferred/ambient.frag b/shaders/deferred/ambient.frag
index cb1524f..6fb0470 100644
--- a/shaders/deferred/ambient.frag
+++ b/shaders/deferred/ambient.frag
@@ -337,14 +337,15 @@ void main()
         orm.x *= WorldOcclusion(P, N);
     }
 
+    float sky = 1.0;    // (apart from the rest: local patch 64)
     if (uSkyVisEnabled)
     {
-        orm.x *= SkyVisibility(P, N);
+        sky = SkyVisibility(P, N);
     }
 
     vec3 diff = vec3(0.0);
     vec3 spec = vec3(0.0);
-    E_ComputeAmbientAndProbes(diff, spec, kD, orm.rgb, F0, P, N, V, NoV);
+    E_ComputeAmbientAndProbes(diff, spec, kD, orm.rgb, sky, F0, P, N, V, NoV);
 
     vec3 outDiff = diff + io.rgb + sunDiff;
     vec3 outSpec = spec + sunSpec;
diff --git a/shaders/deferred/compose.frag b/shaders/deferred/compose.frag
index f4117d7..252c320 100644
--- a/shaders/deferred/compose.frag
+++ b/shaders/deferred/compose.frag
@@ -15,6 +15,7 @@
 // Includes
 // ================================
 
+#include <wrap/view.glsl>
 #include <lib/color.glsl>
 #include <lib/pbr.glsl>
 
@@ -42,6 +43,13 @@ uniform sampler2D uSsrTex;
 
 uniform float uSsrNumLevels;
 
+// Local patch 64: with box probes the reflection found on the screen weighs what the probe's does, or it would
+// change its brightness where one takes over from the other
+uniform sampler2D uNormalTex;
+uniform sampler2D uDepthTex;
+uniform sampler2D uBrdfLutTex;
+uniform bool uProbeBoxes;
+
 // ================================
 // Main Function
 // ================================
@@ -58,6 +66,14 @@ void main()
     vec3 F0 = PBR_F0(orm.z, orm.w, albedo);
     vec3 kS_approx = F0 * (1.0 - orm.y * 0.5);
 
+    if (uProbeBoxes)
+    {
+        vec3 N = V_GetViewNormal(uNormalTex, ivec2(gl_FragCoord.xy));
+        vec3 V = -normalize(V_GetViewPosition(vTexCoord, texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r));
+        vec2 brdf = texture(uBrdfLutTex, vec2(max(dot(N, V), 1e-4), orm.y)).xy;
+        kS_approx = F0 * brdf.x + brdf.y;
+    }
+
     specular = mix(specular, kS_approx * ssr.rgb, ssr.a);
 
     FragColor = vec4(radiance + specular, 1.0);
diff --git a/shaders/include/lib/ibl.glsl b/shaders/include/lib/ibl.glsl
index b2050ed..1d9cf49 100644
--- a/shaders/include/lib/ibl.glsl
+++ b/shaders/include/lib/ibl.glsl
@@ -24,15 +24,16 @@ vec3 IBL_SampleIrradiance(CubeArray irradiance, int index, vec3 N, vec4 rotation
     return CubeArrayTexture(irradiance, vec4(M_Rotate3D(N, rotation), float(index))).rgb;
 }
 
-vec3 IBL_SamplePrefilter(CubeArray prefilter, int index, vec3 V, vec3 N, float roughness, int numLevels)
+vec3 IBL_SamplePrefilter(CubeArray prefilter, int index, vec3 V, vec3 N, float roughness, int numLevels, int base)
 {
-    float mipLevel = roughness * float(numLevels - 1);
+    float mipLevel = float(base) + roughness * float(numLevels - 1);
     return CubeArrayTextureLod(prefilter, vec4(reflect(-V, N), float(index)), mipLevel).rgb;
 }
 
-vec3 IBL_SamplePrefilter(CubeArray prefilter, int index, vec3 V, vec3 N, vec4 rotation, float roughness, int numLevels)
+// base: the level its chain starts at (local patch 64)
+vec3 IBL_SamplePrefilter(CubeArray prefilter, int index, vec3 V, vec3 N, vec4 rotation, float roughness, int numLevels, int base)
 {
-    float mipLevel = roughness * float(numLevels - 1);
+    float mipLevel = float(base) + roughness * float(numLevels - 1);
     return CubeArrayTextureLod(prefilter, vec4(M_Rotate3D(reflect(-V, N), rotation), float(index)), mipLevel).rgb;
 }
 
diff --git a/shaders/include/ubo/env.glsl b/shaders/include/ubo/env.glsl
index 4fc2027..7ee75cb 100644
--- a/shaders/include/ubo/env.glsl
+++ b/shaders/include/ubo/env.glsl
@@ -13,6 +13,17 @@ struct E_Probe {
     int   layer;
 };
 
+// Local patch 64: a reflection probe with a box
+struct E_ProbeBox {
+    vec4 eye;       //< where its picture was taken; w: layer
+    vec4 center;    //< middle of the box; w: 1 / fade
+    vec4 halfSize;  //< w: strength, 0 to 1
+    vec4 axisX;     //< the box's own axes in the world (z = x cross y)
+    vec4 axisY;
+    vec4 wallMin;   //< where the walls are, from the center along those axes
+    vec4 wallMax;
+};
+
 struct E_Ambient {
     vec4  rotation;
     vec4  color;
@@ -29,4 +40,10 @@ layout(std140) uniform EnvBlock {
     int uNumIlluminationProbes;
     int uNumReflectionProbes;
     int uNumPrefilterLevels;
+
+    // Local patch 64
+    int uPrefilterBase;     //< level of the prefilter array the ambient map's chain starts at
+    E_ProbeBox uProbeBoxes[MAX_REFLECTION_PROBES];
+    int uNumProbeBoxes;
+    int uNumProbeBoxLevels;
 };
diff --git a/shaders/include/wrap/env.glsl b/shaders/include/wrap/env.glsl
index b117479..baf623b 100644
--- a/shaders/include/wrap/env.glsl
+++ b/shaders/include/wrap/env.glsl
@@ -8,6 +8,7 @@
 
 #include "../ubo/env.glsl"
 #include "../lib/ibl.glsl"
+#include "../lib/probe_box.glsl"
 
 // The split-sum BRDF table. Local patch 38: a WebGL variant without a texture unit left for it
 // (forward_brdf_define in r3d_shader.c) uses Karis' fit of the same function ("Physically Based
@@ -42,14 +43,43 @@ vec4 E_SampleReflectionProbe(E_Probe probe, float roughness, vec3 P, vec3 N, vec
 
     if (weight < 1e-4) return vec4(0.0);
 
-    vec3 prefilter = IBL_SamplePrefilter(uPrefilterTex, probe.layer, V, N, roughness, uNumPrefilterLevels);
+    vec3 prefilter = IBL_SamplePrefilter(uPrefilterTex, probe.layer, V, N, roughness, uNumPrefilterLevels, uPrefilterBase);
 
     return vec4(prefilter * weight, weight);
 }
 
-void E_ComputeAmbientAndProbes(inout vec3 outDiff, inout vec3 outSpec, vec3 kD, vec3 orm, vec3 F0, vec3 P, vec3 N, vec3 V, float NoV)
+// Local patch 64: a reflection probe with a box. Its weight is 1 inside the box and falls to 0 over `fade`
+// outside it. The reflected ray is followed to the probe's walls and the picture is read toward that point,
+// so what is on the walls shows where it is
+vec4 E_SampleProbeBox(E_ProbeBox probe, float roughness, vec3 P, vec3 R)
 {
-    float occlusion = orm.x;
+    vec3 axisZ = cross(probe.axisX.xyz, probe.axisY.xyz);
+    vec3 p = E_ProbeBoxLocal(probe, P);
+    float weight = E_ProbeBoxWeight(probe, p);
+    if (weight < 1e-4) return vec4(0.0);
+
+    vec3 r = vec3(dot(R, probe.axisX.xyz), dot(R, probe.axisY.xyz), dot(R, axisZ));
+    r = mix(r, vec3(1e-6), vec3(lessThan(abs(r), vec3(1e-6))));
+    p = clamp(p, probe.wallMin.xyz, probe.wallMax.xyz);
+    vec3 toWall = (mix(probe.wallMin.xyz, probe.wallMax.xyz, vec3(greaterThan(r, vec3(0.0)))) - p) / r;
+    float t = min(toWall.x, min(toWall.y, toWall.z));
+    vec3 dir = probe.center.xyz + probe.axisX.xyz * p.x + probe.axisY.xyz * p.y + axisZ * p.z + R * t - probe.eye.xyz;
+
+    float level = roughness * float(uNumProbeBoxLevels - 1);
+    return vec4(CubeArrayTextureLod(uPrefilterTex, vec4(dir, probe.eye.w), level).rgb * weight, weight);
+}
+
+// Local patch 64: NO_PROBE_BOXES is the program for scenes without box probes, which cost it nothing
+#ifdef NO_PROBE_BOXES
+#define E_PREFILTER_BASE 0
+#else
+#define E_PREFILTER_BASE uPrefilterBase
+#endif
+
+// skyOcclusion: how much of the sky reaches the surface; it dims the ambient map, not what a box probe saw
+void E_ComputeAmbientAndProbes(inout vec3 outDiff, inout vec3 outSpec, vec3 kD, vec3 orm, float skyOcclusion, vec3 F0, vec3 P, vec3 N, vec3 V, float NoV)
+{
+    float occlusion = orm.x * skyOcclusion;
     float roughness = orm.y;
     float metalness = orm.z;
 
@@ -88,7 +118,7 @@ void E_ComputeAmbientAndProbes(inout vec3 outDiff, inout vec3 outSpec, vec3 kD,
     {
         if (uAmbient.irradiance >= 0)
         {
-            spec.rgb += (1.0 - spec.w) * IBL_SamplePrefilter(uPrefilterTex, uAmbient.prefilter, V, N, uAmbient.rotation, roughness, uNumPrefilterLevels);
+            spec.rgb += (1.0 - spec.w) * IBL_SamplePrefilter(uPrefilterTex, uAmbient.prefilter, V, N, uAmbient.rotation, roughness, uNumPrefilterLevels, E_PREFILTER_BASE);
         }
     }
     else
@@ -99,6 +129,21 @@ void E_ComputeAmbientAndProbes(inout vec3 outDiff, inout vec3 outSpec, vec3 kD,
     diff.rgb *= occlusion * uAmbient.energy;
     spec.rgb *= IBL_GetSpecularOcclusion(NoV, occlusion, roughness);
 
+#ifndef NO_PROBE_BOXES
+    // Local patch 64: box probes in front of all of it
+    if (uNumProbeBoxes > 0)
+    {
+        vec4 box = vec4(0.0);
+        vec3 R = reflect(-V, N);
+        // (in their order: each covers those after it)
+        for (int i = 0; i < uNumProbeBoxes && box.w < 0.999; ++i)
+        {
+            box += E_SampleProbeBox(uProbeBoxes[i], roughness, P, R) * (1.0 - box.w);
+        }
+        spec.rgb = spec.rgb * (1.0 - box.w) + box.rgb * IBL_GetSpecularOcclusion(NoV, orm.x, roughness);
+    }
+#endif
+
     vec2 brdf = E_BRDF(NoV, roughness);
     IBL_MultiScattering(diff.rgb, spec.rgb, kD, F0, brdf, NoV);
 
@@ -127,7 +172,7 @@ void E_ComputeAmbientOnly(inout vec3 outDiff, inout vec3 outSpec, vec3 kD, vec3
 
     if (uAmbient.prefilter >= 0)
     {
-        spec  = IBL_SamplePrefilter(uPrefilterTex, uAmbient.prefilter, V, N, uAmbient.rotation, roughness, uNumPrefilterLevels).rgb;
+        spec  = IBL_SamplePrefilter(uPrefilterTex, uAmbient.prefilter, V, N, uAmbient.rotation, roughness, uNumPrefilterLevels, uPrefilterBase).rgb;
         spec *= IBL_GetSpecularOcclusion(NoV, occlusion, roughness);
     }
 
diff --git a/shaders/prepare/ssr.frag b/shaders/prepare/ssr.frag
index 5ffe5ef..c53b8ab 100644
--- a/shaders/prepare/ssr.frag
+++ b/shaders/prepare/ssr.frag
@@ -17,6 +17,15 @@
 #include <lib/math.glsl>
 #include <ubo/fx.glsl>
 
+// Local patch 64: where a box probe gives the reflection, only what stands right at the surface comes from the
+// screen (a tyre on wet asphalt). The rest would change its look when it leaves the screen, as the camera turns
+#ifdef PROBE_BOXES
+#include <ubo/env.glsl>
+#include <lib/probe_box.glsl>
+#define PROBE_SSR_FULL 0.5      //< m from the surface to what it reflects: up to here all from the screen
+#define PROBE_SSR_NONE 2.0      //< m: from here on all from the probe
+#endif
+
 // ================================
 // In - Varyings
 // ================================
@@ -208,5 +217,10 @@ void main()
     vec2 distToBorder = min(result.uv, 1.0 - result.uv);
     float edgeFade = smoothstep(0.0, uSsr.edgeFade, min(distToBorder.x, distToBorder.y));
 
+#ifdef PROBE_BOXES
+    float cover = E_ProbeBoxCover(V_GetWorldPosition(viewPos));
+    validity *= 1.0 - cover * smoothstep(PROBE_SSR_FULL, PROBE_SSR_NONE, distance(viewPos, hitPos));
+#endif
+
     FragColor = vec4(C_Tonemap(hitDiff + hitSpec), validity * edgeFade);
 }
diff --git a/shaders/scene/forward.frag b/shaders/scene/forward.frag
index 049fd5c..f1998ce 100644
--- a/shaders/scene/forward.frag
+++ b/shaders/scene/forward.frag
@@ -228,7 +228,7 @@ void main()
     if (uProbeInterior) E_ComputeAmbientColor(diff, kD, OCCLUSION);
     else E_ComputeAmbientOnly(diff, spec, kD, ORM.rgb, F0, vPosition, N, V, NoV);
 #else
-    E_ComputeAmbientAndProbes(diff, spec, kD, ORM.rgb, F0, vPosition, N, V, NoV);
+    E_ComputeAmbientAndProbes(diff, spec, kD, ORM.rgb, 1.0, F0, vPosition, N, V, NoV);
 #endif
 
     /* Compute the final fragment color */
diff --git a/src/common/r3d_pass.c b/src/common/r3d_pass.c
index 24be640..6f4c54c 100644
--- a/src/common/r3d_pass.c
+++ b/src/common/r3d_pass.c
@@ -47,7 +47,7 @@ void r3d_pass_prepare_irradiance(int layerMap, GLuint srcCubemap)
     r3d_driver_enable(GL_CULL_FACE);
 }
 
-void r3d_pass_prepare_prefilter(int layerMap, GLuint srcCubemap, int srcSize)
+void r3d_pass_prepare_prefilter(int layerMap, GLuint srcCubemap, int srcSize, int dstSize)
 {
     Matrix matProj = MatrixPerspective(90.0 * DEG2RAD, 1.0, 0.1, 10.0);
     int srcNumLevels = r3d_get_mip_levels_1d(srcSize);
@@ -63,7 +63,8 @@ void r3d_pass_prepare_prefilter(int layerMap, GLuint srcCubemap, int srcSize)
     R3D_SHADER_SET_FLOAT(prepare.cubemapPrefilter, uSourceFaceSize, (float)srcSize);
     R3D_SHADER_SET_MAT4(prepare.cubemapPrefilter, uMatProj, matProj);
 
-    int numLevels = r3d_get_mip_levels_1d(R3D_HINT(R3D_HINT_IBL_PREFILTER_SIZE));
+    int numLevels = r3d_get_mip_levels_1d(dstSize);
+    int base = r3d_env_prefilter_level(dstSize);
 
     for (int mip = 0; mip < numLevels; mip++)
     {
@@ -72,7 +73,7 @@ void r3d_pass_prepare_prefilter(int layerMap, GLuint srcCubemap, int srcSize)
 
         for (int i = 0; i < 6; i++)
         {
-            r3d_env_prefilter_bind_fbo(layerMap, i, mip);
+            r3d_env_prefilter_bind_fbo(layerMap, i, base + mip);
             R3D_SHADER_SET_MAT4(prepare.cubemapPrefilter, uMatView, R3D.matCubeViews[i]);
             R3D_RENDER_CUBE();
         }
diff --git a/src/common/r3d_pass.h b/src/common/r3d_pass.h
index d55ede4..c006898 100644
--- a/src/common/r3d_pass.h
+++ b/src/common/r3d_pass.h
@@ -17,6 +17,7 @@
 // ========================================
 
 void r3d_pass_prepare_irradiance(int layerMap, GLuint srcCubemap);
-void r3d_pass_prepare_prefilter(int layerMap, GLuint srcCubemap, int srcSize);
+// dstSize: the face size of the layer's chain (local patch 64: the array may have larger faces)
+void r3d_pass_prepare_prefilter(int layerMap, GLuint srcCubemap, int srcSize, int dstSize);
 
 #endif // R3D_COMMON_PASS_H
diff --git a/src/modules/r3d_env.c b/src/modules/r3d_env.c
index e6a8538..b85b92b 100644
--- a/src/modules/r3d_env.c
+++ b/src/modules/r3d_env.c
@@ -16,6 +16,7 @@
 
 #include "../common/r3d_helper.h"
 #include "../r3d_core_state.h"
+#include "./r3d_shader.h"
 
 // ========================================
 // CONSTANTS
@@ -135,6 +136,7 @@ static bool cubemap_array_expand(r3d_env_cubemap_array_t* arr, uint32_t growth)
     if (arr->texture != 0)
     {
         glDeleteTextures(1, &arr->texture);
+        r3d_shader_forget_texture(arr->texture);    // (local patch 64)
     }
     arr->texture = newTexture;
 
@@ -153,6 +155,44 @@ static bool cubemap_array_expand(r3d_env_cubemap_array_t* arr, uint32_t growth)
     return true;
 }
 
+// Local patch 64: other face sizes (powers of two apart), keeping every level both sizes have
+static void cubemap_array_resize(r3d_env_cubemap_array_t* arr, int size)
+{
+    if (size == arr->size) return;
+
+    int levels = r3d_get_mip_levels_1d(size);
+    GLuint texture = 0;
+    if (arr->texture != 0)
+    {
+        glGenTextures(1, &texture);
+        cubemap_array_allocate_texture(texture, size, levels, arr->layerCount);
+
+        glActiveTexture(GL_TEXTURE0);
+        glBindFramebuffer(GL_FRAMEBUFFER, arr->framebuffer);
+        glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, texture);
+        for (int level = 0; level < levels; level++)
+        {
+            int from = level + arr->mipLevels - levels;
+            if (from < 0) continue;
+            int mipSize = R3D_MAX(size >> level, 1);
+            for (int layerFace = 0; layerFace < (int)arr->layerCount * 6; layerFace++)
+            {
+                glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, arr->texture, from, layerFace);
+                glCopyTexSubImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, level, 0, 0, layerFace, 0, 0, mipSize, mipSize);
+            }
+        }
+        glBindFramebuffer(GL_FRAMEBUFFER, 0);
+        glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, 0);
+
+        glDeleteTextures(1, &arr->texture);
+        r3d_shader_forget_texture(arr->texture);
+    }
+
+    arr->texture = texture;
+    arr->size = size;
+    arr->mipLevels = levels;
+}
+
 static int cubemap_array_acquire_layer(r3d_env_cubemap_array_t* arr)
 {
     if (R3D_LIST_EMPTY(arr->freeList))
@@ -359,6 +399,7 @@ void r3d_env_quit(void)
 {
     cubemap_destroy(&R3D_MOD_ENV.irradianceCapture);
     cubemap_destroy(&R3D_MOD_ENV.prefilterCapture);
+    cubemap_destroy(&R3D_MOD_ENV.boxCapture);
 
     cubemap_array_destroy(&R3D_MOD_ENV.irradiance);
     cubemap_array_destroy(&R3D_MOD_ENV.prefilter);
@@ -412,6 +453,7 @@ void r3d_env_probe_clear(void)
     R3D_LIST_CLEAR(R3D_MOD_ENV.listProbeIllumination);
     R3D_LIST_CLEAR(R3D_MOD_ENV.listProbeReflection);
     R3D_LIST_CLEAR(R3D_MOD_ENV.listProbeJobs);
+    R3D_MOD_ENV.boxCount = 0;
 }
 
 bool r3d_env_probe_layer_is_valid(R3D_ProbeType type, int layer)
@@ -585,6 +627,61 @@ bool r3d_env_prefilter_layer_is_valid(int layer)
     return state->acquired;
 }
 
+int r3d_env_prefilter_level(int size)
+{
+    return R3D_MOD_ENV.prefilter.mipLevels - r3d_get_mip_levels_1d(size);
+}
+
+bool r3d_env_box_load(uint32_t* handles, int count, int size)
+{
+    if (count <= 0) return true;
+
+    r3d_env_cubemap_array_t* arr = &R3D_MOD_ENV.prefilter;
+    if (R3D_MOD_ENV.boxSize == 0)
+    {
+        R3D_MOD_ENV.boxSize = size;
+        R3D_MOD_ENV.boxCapture = cubemap_create(size, true);
+        if (size > arr->size) cubemap_array_resize(arr, size);
+    }
+
+    // As many layers as are missing, not a step of the array's growth: one is megabytes
+    int free = (int)R3D_LIST_LENGTH(arr->freeList);
+    if (free < count) cubemap_array_expand(arr, (uint32_t)(count - free));
+
+    for (int i = 0; i < count; i++)
+    {
+        handles[i] = (uint32_t)(1 + cubemap_array_acquire_layer(arr));
+    }
+    R3D_MOD_ENV.boxLoaded += count;
+    return true;
+}
+
+void r3d_env_box_unload(const uint32_t* handles, int count)
+{
+    for (int i = 0; i < count; i++)
+    {
+        if (!r3d_env_prefilter_layer_is_valid((int)handles[i] - 1)) continue;
+        r3d_env_prefilter_release_layer((int)handles[i] - 1);
+        R3D_MOD_ENV.boxLoaded--;
+    }
+    if (R3D_MOD_ENV.boxLoaded == 0 && R3D_MOD_ENV.boxSize != 0)
+    {
+        cubemap_destroy(&R3D_MOD_ENV.boxCapture);
+        R3D_MOD_ENV.boxSize = 0;
+        cubemap_array_resize(&R3D_MOD_ENV.prefilter, R3D_HINT(R3D_HINT_IBL_PREFILTER_SIZE));
+    }
+}
+
+void r3d_env_box_bind_fbo(int face)
+{
+    cubemap_bind_fbo(&R3D_MOD_ENV.boxCapture, face);
+}
+
+void r3d_env_box_gen_mipmaps(void)
+{
+    cubemap_gen_mipmaps(&R3D_MOD_ENV.boxCapture);
+}
+
 GLuint r3d_env_prefilter_get(void)
 {
     return R3D_MOD_ENV.prefilter.texture;
diff --git a/src/modules/r3d_env.h b/src/modules/r3d_env.h
index 8fa69f2..fc4f517 100644
--- a/src/modules/r3d_env.h
+++ b/src/modules/r3d_env.h
@@ -11,6 +11,7 @@
 
 #include <r3d/r3d_frustum.h>
 #include <r3d/r3d_probe.h>
+#include <r3d_config.h>
 #include <raylib.h>
 #include <stdint.h>
 #include <glad.h>
@@ -82,6 +83,14 @@ extern struct r3d_env {
     r3d_list_t* listProbeIllumination;
     r3d_list_t* listProbeReflection;
     r3d_list_t* listProbeJobs;
+
+    // Local patch 64: reflection probes with a box. Their pictures are layers of `prefilter`, whose faces grow
+    // to theirs while there are any (the ambient maps' chains then start at a higher level)
+    r3d_env_cubemap_t boxCapture;       // the picture being taken, boxSize a face
+    int boxSize;                        // 0: none loaded
+    int boxLoaded;                      // how many are
+    R3D_ProbeBox boxes[R3D_SHADER_PROBE_REFLECTION_UBO_CAP];    // this frame's
+    int boxCount;
 } R3D_MOD_ENV;
 
 // ========================================
@@ -148,6 +157,17 @@ void r3d_env_prefilter_bind_fbo(int layer, int face, int mipLevel);
 /**/
 bool r3d_env_prefilter_layer_is_valid(int layer);
 
+/* Local patch 64: the level of the prefilter array that faces of `size` texels are at */
+int r3d_env_prefilter_level(int size);
+
+/* Local patch 64: layers for `count` box probes with faces of `size` texels; the caller releases them */
+bool r3d_env_box_load(uint32_t* handles, int count, int size);
+void r3d_env_box_unload(const uint32_t* handles, int count);
+
+/* Local patch 64: the framebuffer of one face of the picture being taken; then its filtering into a layer */
+void r3d_env_box_bind_fbo(int face);
+void r3d_env_box_gen_mipmaps(void);
+
 /* Get prefiltered cubemap array texture ID */
 GLuint r3d_env_prefilter_get(void);
 
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 4ecdd07..b345469 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -53,6 +53,7 @@
 #include <shaders/cubemap_from_equirectangular.frag.h>
 #include <shaders/cubemap_irradiance.frag.h>
 #include <shaders/cubemap_prefilter.frag.h>
+#include <shaders/probe_face.frag.h>
 #include <shaders/cubemap_procedural_sky.frag.h>
 #include <shaders/cubemap_custom_sky.frag.h>
 #include <shaders/scene.vert.h>
@@ -607,15 +608,30 @@ bool r3d_shader_load_prepare_ssgi(r3d_shader_custom_t* custom)
     return true;
 }
 
-bool r3d_shader_load_prepare_ssr(r3d_shader_custom_t* custom)
+// boxes: 1 the program that knows the box probes (local patch 64)
+static bool load_prepare_ssr(int boxes)
 {
-    R3D_UNUSED(custom);
+    char defNumIlluminationProbes[32] = {0};
+    char defNumReflectionProbes[32]   = {0};
+
+    r3d_string_format(defNumIlluminationProbes, sizeof(defNumIlluminationProbes), "MAX_ILLUMINATION_PROBES %i", R3D_SHADER_PROBE_ILLUMINATION_UBO_CAP);
+    r3d_string_format(defNumReflectionProbes, sizeof(defNumReflectionProbes), "MAX_REFLECTION_PROBES %i", R3D_SHADER_PROBE_REFLECTION_UBO_CAP);
+
+    const char* FS_DEFINES[] = {defNumIlluminationProbes, defNumReflectionProbes, "PROBE_BOXES"};
 
-    DECL_SHADER(r3d_shader_prepare_ssr_t, prepare, ssr);
-    LOAD_SHADER(ssr, SCREEN_VERT, SSR_FRAG);
+    shader_source_desc_t desc = {
+        .vsTemplate    = SCREEN_VERT,
+        .fsTemplate    = SSR_FRAG,
+        .fsDefines     = FS_DEFINES,
+        .fsDefineCount = boxes ? R3D_ARRAY_SIZE(FS_DEFINES) : 0,
+    };
+
+    DECL_SHADER_INDEXED(r3d_shader_prepare_ssr_t, prepare, ssr, boxes);
+    LOAD_SHADER_EX(ssr, desc);
 
     SET_UNIFORM_BUFFER(ssr, ViewBlock, R3D_SHADER_BLOCK_SLOT_VIEW);
     SET_UNIFORM_BUFFER(ssr, FxBlock, R3D_SHADER_BLOCK_SLOT_FX);
+    if (boxes) SET_UNIFORM_BUFFER(ssr, EnvBlock, R3D_SHADER_BLOCK_SLOT_ENV);
 
     USE_SHADER(ssr);
 
@@ -627,6 +643,18 @@ bool r3d_shader_load_prepare_ssr(r3d_shader_custom_t* custom)
     return true;
 }
 
+bool r3d_shader_load_prepare_ssr(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+    return load_prepare_ssr(0);
+}
+
+bool r3d_shader_load_prepare_ssr_boxes(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+    return load_prepare_ssr(1);
+}
+
 bool r3d_shader_load_prepare_dof_coc(r3d_shader_custom_t* custom)
 {
     R3D_UNUSED(custom);
@@ -876,6 +904,22 @@ bool r3d_shader_load_prepare_cubemap_irradiance(r3d_shader_custom_t* custom)
     return true;
 }
 
+// Local patch 64: a rendered frame becomes a face of a box probe
+bool r3d_shader_load_prepare_probe_face(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+
+    DECL_SHADER(r3d_shader_prepare_probe_face_t, prepare, probeFace);
+    LOAD_SHADER(probeFace, SCREEN_VERT, PROBE_FACE_FRAG);
+
+    GET_LOCATION(probeFace, uTexel);
+
+    USE_SHADER(probeFace);
+    SET_SAMPLER(probeFace, uSceneTex, R3D_SHADER_SAMPLER_BUFFER_SCENE);
+
+    return true;
+}
+
 bool r3d_shader_load_prepare_cubemap_prefilter(r3d_shader_custom_t* custom)
 {
     R3D_UNUSED(custom);
@@ -1598,26 +1642,25 @@ bool r3d_shader_load_scene_decal(r3d_shader_custom_t* custom)
     return true;
 }
 
-bool r3d_shader_load_deferred_ambient(r3d_shader_custom_t* custom)
+// boxes: 1 the program that knows the box probes (local patch 64)
+static bool load_deferred_ambient(int boxes)
 {
-    R3D_UNUSED(custom);
-
     char defNumIlluminationProbes[32] = {0};
     char defNumReflectionProbes[32]   = {0};
 
     r3d_string_format(defNumIlluminationProbes, sizeof(defNumIlluminationProbes), "MAX_ILLUMINATION_PROBES %i", R3D_SHADER_PROBE_ILLUMINATION_UBO_CAP);
     r3d_string_format(defNumReflectionProbes, sizeof(defNumReflectionProbes), "MAX_REFLECTION_PROBES %i", R3D_SHADER_PROBE_REFLECTION_UBO_CAP);
 
-    const char* FS_DEFINES[] = {defNumIlluminationProbes, defNumReflectionProbes};
+    const char* FS_DEFINES[] = {defNumIlluminationProbes, defNumReflectionProbes, "NO_PROBE_BOXES"};
 
     shader_source_desc_t desc = {
         .vsTemplate    = SCREEN_VERT,
         .fsTemplate    = AMBIENT_FRAG,
         .fsDefines     = FS_DEFINES,
-        .fsDefineCount = R3D_ARRAY_SIZE(FS_DEFINES),
+        .fsDefineCount = R3D_ARRAY_SIZE(FS_DEFINES) - boxes,
     };
 
-    DECL_SHADER(r3d_shader_deferred_ambient_t, deferred, ambient);
+    DECL_SHADER_INDEXED(r3d_shader_deferred_ambient_t, deferred, ambient, boxes);
     LOAD_SHADER_EX(ambient, desc);
 
     SET_UNIFORM_BUFFER(ambient, ViewBlock, R3D_SHADER_BLOCK_SLOT_VIEW);
@@ -1673,6 +1716,18 @@ bool r3d_shader_load_deferred_ambient(r3d_shader_custom_t* custom)
     return true;
 }
 
+bool r3d_shader_load_deferred_ambient(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+    return load_deferred_ambient(0);
+}
+
+bool r3d_shader_load_deferred_ambient_boxes(r3d_shader_custom_t* custom)
+{
+    R3D_UNUSED(custom);
+    return load_deferred_ambient(1);
+}
+
 // The blocks and samplers of a loaded lights pass program (local patch 31: two variants)
 static void lighting_setup(r3d_shader_deferred_lighting_t* lighting)
 {
@@ -1743,7 +1798,10 @@ bool r3d_shader_load_deferred_compose(r3d_shader_custom_t* custom)
     DECL_SHADER(r3d_shader_deferred_compose_t, deferred, compose);
     LOAD_SHADER(compose, SCREEN_VERT, COMPOSE_FRAG);
 
+    SET_UNIFORM_BUFFER(compose, ViewBlock, R3D_SHADER_BLOCK_SLOT_VIEW);     // (local patch 64)
+
     GET_LOCATION(compose, uSsrNumLevels);
+    GET_LOCATION(compose, uProbeBoxes);
 
     USE_SHADER(compose);
 
@@ -1752,6 +1810,9 @@ bool r3d_shader_load_deferred_compose(r3d_shader_custom_t* custom)
     SET_SAMPLER(compose, uSpecularTex, R3D_SHADER_SAMPLER_BUFFER_SPECULAR);
     SET_SAMPLER(compose, uOrmTex, R3D_SHADER_SAMPLER_BUFFER_ORM);
     SET_SAMPLER(compose, uSsrTex, R3D_SHADER_SAMPLER_BUFFER_SSR);
+    SET_SAMPLER(compose, uNormalTex, R3D_SHADER_SAMPLER_BUFFER_NORMAL);
+    SET_SAMPLER(compose, uDepthTex, R3D_SHADER_SAMPLER_BUFFER_DEPTH);
+    SET_SAMPLER(compose, uBrdfLutTex, R3D_SHADER_SAMPLER_IBL_BRDF_LUT);
 
     return true;
 }
@@ -2279,7 +2340,7 @@ void r3d_shader_quit(void)
     UNLOAD_SHADER(prepare.ssaoBlur);
     UNLOAD_SHADER(prepare.ssil);
     UNLOAD_SHADER(prepare.ssgi);
-    UNLOAD_SHADER(prepare.ssr);
+    UNLOAD_SHADERS(prepare.ssr);
     UNLOAD_SHADER(prepare.dofCoc);
     UNLOAD_SHADER(prepare.dofDown);
     UNLOAD_SHADER(prepare.dofBlur);
@@ -2290,6 +2351,7 @@ void r3d_shader_quit(void)
     UNLOAD_SHADER(prepare.cubemapFromEquirectangular);
     UNLOAD_SHADER(prepare.cubemapIrradiance);
     UNLOAD_SHADER(prepare.cubemapPrefilter);
+    UNLOAD_SHADER(prepare.probeFace);
     UNLOAD_SHADER(prepare.cubemapProceduralSky);
 
     UNLOAD_SHADER(scene.geometry);
@@ -2307,7 +2369,7 @@ void r3d_shader_quit(void)
     UNLOAD_SHADER(scene.probeUnlit);
     UNLOAD_SHADER(scene.decal);
 
-    UNLOAD_SHADER(deferred.ambient);
+    UNLOAD_SHADERS(deferred.ambient);
     UNLOAD_SHADER(deferred.lighting);
     UNLOAD_SHADER(deferred.lightingDiscard);
     UNLOAD_SHADER(deferred.lightVolume);
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index 68c3b31..b5b4661 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -559,6 +559,17 @@ typedef struct {
   alignas(4) int32_t layer;
 } r3d_shader_block_env_probe_t;
 
+// Local patch 64: a reflection probe with a box (R3D_ProbeBox)
+typedef struct {
+  alignas(16) Vector4 eye;      // w: layer
+  alignas(16) Vector4 center;   // w: 1 / fade
+  alignas(16) Vector4 half;     // w: strength
+  alignas(16) Vector4 axisX;    // the box's own axes in the world (z = x cross y)
+  alignas(16) Vector4 axisY;
+  alignas(16) Vector4 wallMin;  // from the center, along those axes
+  alignas(16) Vector4 wallMax;
+} r3d_shader_block_env_probe_box_t;
+
 typedef struct {
   alignas(16) Vector4 rotation;
   alignas(16) Vector4 color;
@@ -576,6 +587,11 @@ typedef struct {
   alignas(4) int32_t uNumIlluminationProbes;
   alignas(4) int32_t uNumReflectionProbes;
   alignas(4) int32_t uNumPrefilterLevels;
+  alignas(4) int32_t uPrefilterBase;      // (local patch 64, from here on)
+  alignas(16) r3d_shader_block_env_probe_box_t
+      uProbeBoxes[R3D_SHADER_PROBE_REFLECTION_UBO_CAP];
+  alignas(4) int32_t uNumProbeBoxes;
+  alignas(4) int32_t uNumProbeBoxLevels;
 } r3d_shader_block_env_t;
 
 typedef struct {
@@ -939,6 +955,12 @@ typedef struct {
   r3d_shader_uniform_float_t uRoughness;
 } r3d_shader_prepare_cubemap_prefilter_t;
 
+typedef struct {
+  GLuint id;
+  r3d_shader_uniform_sampler_t uSceneTex;
+  r3d_shader_uniform_vec2_t uTexel;
+} r3d_shader_prepare_probe_face_t;
+
 typedef struct {
   GLuint id;
   r3d_shader_uniform_mat4_t uMatProj;
@@ -1253,6 +1275,10 @@ typedef struct {
   r3d_shader_uniform_sampler_t uOrmTex;
   r3d_shader_uniform_sampler_t uSsrTex;
   r3d_shader_uniform_float_t uSsrNumLevels;
+  r3d_shader_uniform_sampler_t uNormalTex;    // (local patch 64, from here on)
+  r3d_shader_uniform_sampler_t uDepthTex;
+  r3d_shader_uniform_sampler_t uBrdfLutTex;
+  r3d_shader_uniform_int_t uProbeBoxes;
 } r3d_shader_deferred_compose_t;
 
 typedef struct {
@@ -1509,7 +1535,7 @@ extern struct r3d_mod_shader {
     r3d_shader_prepare_ssao_blur_t ssaoBlur;
     r3d_shader_prepare_ssil_t ssil;
     r3d_shader_prepare_ssgi_t ssgi;
-    r3d_shader_prepare_ssr_t ssr;
+    r3d_shader_prepare_ssr_t ssr[2];     // [1]: with box probes (local patch 64)
     r3d_shader_prepare_dof_coc_t dofCoc;
     r3d_shader_prepare_dof_down_t dofDown;
     r3d_shader_prepare_dof_blur_t dofBlur;
@@ -1525,6 +1551,7 @@ extern struct r3d_mod_shader {
         cubemapFromEquirectangular;
     r3d_shader_prepare_cubemap_irradiance_t cubemapIrradiance;
     r3d_shader_prepare_cubemap_prefilter_t cubemapPrefilter;
+    r3d_shader_prepare_probe_face_t probeFace;
     r3d_shader_prepare_cubemap_procedural_sky_t cubemapProceduralSky;
   } prepare;
 
@@ -1548,7 +1575,7 @@ extern struct r3d_mod_shader {
 
   // Deferred shaders
   struct {
-    r3d_shader_deferred_ambient_t ambient;
+    r3d_shader_deferred_ambient_t ambient[2];   // [1]: with box probes (local patch 64)
     r3d_shader_deferred_lighting_t lighting;
     r3d_shader_deferred_lighting_t
         lightingDiscard; //< local patch 31: LIGHT_DISCARD variant
@@ -1606,6 +1633,7 @@ bool r3d_shader_load_prepare_ssao_blur(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_ssil(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_ssgi(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_ssr(r3d_shader_custom_t *custom);
+bool r3d_shader_load_prepare_ssr_boxes(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_dof_coc(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_dof_down(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_dof_blur(r3d_shader_custom_t *custom);
@@ -1633,6 +1661,7 @@ bool r3d_shader_load_prepare_cubemap_from_equirectangular(
     r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_cubemap_irradiance(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_cubemap_prefilter(r3d_shader_custom_t *custom);
+bool r3d_shader_load_prepare_probe_face(r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_cubemap_procedural_sky(
     r3d_shader_custom_t *custom);
 bool r3d_shader_load_prepare_cubemap_custom_sky(r3d_shader_custom_t *custom);
@@ -1649,6 +1678,7 @@ bool r3d_shader_load_scene_probe_forward(r3d_shader_custom_t *custom);
 bool r3d_shader_load_scene_probe_unlit(r3d_shader_custom_t *custom);
 bool r3d_shader_load_scene_decal(r3d_shader_custom_t *custom);
 bool r3d_shader_load_deferred_ambient(r3d_shader_custom_t *custom);
+bool r3d_shader_load_deferred_ambient_boxes(r3d_shader_custom_t *custom);
 bool r3d_shader_load_deferred_lighting(r3d_shader_custom_t *custom);
 bool r3d_shader_load_deferred_lighting_discard(r3d_shader_custom_t *custom);
 bool r3d_shader_load_deferred_light_volume(r3d_shader_custom_t *custom);
@@ -1700,7 +1730,7 @@ static const struct r3d_shader_loader {
     r3d_shader_loader_func ssaoBlur;
     r3d_shader_loader_func ssil;
     r3d_shader_loader_func ssgi;
-    r3d_shader_loader_func ssr;
+    r3d_shader_loader_func ssr[2];
     r3d_shader_loader_func dofCoc;
     r3d_shader_loader_func dofDown;
     r3d_shader_loader_func dofBlur;
@@ -1713,6 +1743,7 @@ static const struct r3d_shader_loader {
     r3d_shader_loader_func cubemapFromEquirectangular;
     r3d_shader_loader_func cubemapIrradiance;
     r3d_shader_loader_func cubemapPrefilter;
+    r3d_shader_loader_func probeFace;
     r3d_shader_loader_func cubemapProceduralSky;
     r3d_shader_loader_func cubemapCustomSky;
   } prepare;
@@ -1737,7 +1768,7 @@ static const struct r3d_shader_loader {
 
   // Deferred shaders
   struct {
-    r3d_shader_loader_func ambient;
+    r3d_shader_loader_func ambient[2];
     r3d_shader_loader_func lighting;
     r3d_shader_loader_func lightingDiscard;
     r3d_shader_loader_func lightVolume;
@@ -1790,7 +1821,8 @@ static const struct r3d_shader_loader {
             .ssaoBlur = r3d_shader_load_prepare_ssao_blur,
             .ssil = r3d_shader_load_prepare_ssil,
             .ssgi = r3d_shader_load_prepare_ssgi,
-            .ssr = r3d_shader_load_prepare_ssr,
+            .ssr[0] = r3d_shader_load_prepare_ssr,
+            .ssr[1] = r3d_shader_load_prepare_ssr_boxes,
             .dofCoc = r3d_shader_load_prepare_dof_coc,
             .dofDown = r3d_shader_load_prepare_dof_down,
             .dofBlur = r3d_shader_load_prepare_dof_blur,
@@ -1818,6 +1850,7 @@ static const struct r3d_shader_loader {
                 r3d_shader_load_prepare_cubemap_from_equirectangular,
             .cubemapIrradiance = r3d_shader_load_prepare_cubemap_irradiance,
             .cubemapPrefilter = r3d_shader_load_prepare_cubemap_prefilter,
+            .probeFace = r3d_shader_load_prepare_probe_face,
             .cubemapProceduralSky =
                 r3d_shader_load_prepare_cubemap_procedural_sky,
             .cubemapCustomSky = r3d_shader_load_prepare_cubemap_custom_sky,
@@ -1843,7 +1876,8 @@ static const struct r3d_shader_loader {
 
     .deferred =
         {
-            .ambient = r3d_shader_load_deferred_ambient,
+            .ambient[0] = r3d_shader_load_deferred_ambient,
+            .ambient[1] = r3d_shader_load_deferred_ambient_boxes,
             .lighting = r3d_shader_load_deferred_lighting,
             .lightingDiscard = r3d_shader_load_deferred_lighting_discard,
             .lightVolume = r3d_shader_load_deferred_light_volume,
diff --git a/src/r3d_ambient_map.c b/src/r3d_ambient_map.c
index 3e641c5..d7b7196 100644
--- a/src/r3d_ambient_map.c
+++ b/src/r3d_ambient_map.c
@@ -19,6 +19,7 @@
 #include "./modules/r3d_driver.h"
 #include "./modules/r3d_render.h"
 #include "./modules/r3d_env.h"
+#include "./r3d_core_state.h"
 
 // ========================================
 // PUBLIC API
@@ -90,7 +91,7 @@ R3D_AmbientMap R3D_GenAmbientMap(R3D_Cubemap cubemap, R3D_AmbientFlags flags)
             r3d_env_irradiance_release_layer(irradiance);
             return ambientMap;
         }
-        r3d_pass_prepare_prefilter(prefilter, cubemap.texture, cubemap.size);
+        r3d_pass_prepare_prefilter(prefilter, cubemap.texture, cubemap.size, R3D_HINT(R3D_HINT_IBL_PREFILTER_SIZE));
     }
 
     glBindVertexArray(0);
@@ -129,7 +130,7 @@ void R3D_UpdateAmbientMap(R3D_AmbientMap ambientMap, R3D_Cubemap cubemap)
 
     if (R3D_BIT_ANY(ambientMap.flags, R3D_AMBIENT_REFLECTION) && ambientMap.prefilter > 0)
     {
-        r3d_pass_prepare_prefilter((int)ambientMap.prefilter - 1, cubemap.texture, cubemap.size);
+        r3d_pass_prepare_prefilter((int)ambientMap.prefilter - 1, cubemap.texture, cubemap.size, R3D_HINT(R3D_HINT_IBL_PREFILTER_SIZE));
     }
 
     glBindVertexArray(0);
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index 43def40..8494d6a 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -305,6 +305,48 @@ void R3D_BeginPro(R3D_View view)
     r3d_fogbank_clear();
 }
 
+// Local patch 64: the face of a box probe that the frame between R3D_BeginProbeFace() and R3D_End() becomes
+static struct {
+    bool active;
+    int layer, face;
+} probeFace;
+
+void R3D_BeginProbeFace(uint32_t handle, int face, R3D_Camera camera)
+{
+    // (square whatever the aspect mode: the frame's pixels are wider than high then, the face averages them)
+    R3D_AspectMode mode = R3D.aspectMode;
+    R3D.aspectMode = R3D_ASPECT_EXPAND;
+    R3D_BeginPro((R3D_View) { .camera = camera, .viewport = { 0.0f, 0.0f, 1.0f, 1.0f } });
+    R3D.aspectMode = mode;
+
+    probeFace.active = true;
+    probeFace.layer = (int)handle - 1;
+    probeFace.face = face;
+}
+
+// The rendered scene into its face; after the last one the filtered picture into the probe's layer
+static void pass_probe_face(r3d_target_t sceneTarget)
+{
+    r3d_driver_disable(GL_STENCIL_TEST);
+    r3d_driver_disable(GL_DEPTH_TEST);
+    r3d_driver_disable(GL_CULL_FACE);
+    r3d_driver_disable(GL_BLEND);
+
+    r3d_env_box_bind_fbo(probeFace.face);
+    R3D_SHADER_USE(prepare.probeFace);
+    R3D_SHADER_BIND_SAMPLER(prepare.probeFace, uSceneTex, r3d_target_get(sceneTarget));
+    float texel = 1.0f / (float)R3D_MOD_ENV.boxSize;
+    R3D_SHADER_SET_VEC2(prepare.probeFace, uTexel, (Vector2) { texel, texel });
+    R3D_RENDER_SCREEN();
+
+    if (probeFace.face == 5 && r3d_env_prefilter_layer_is_valid(probeFace.layer))
+    {
+        r3d_env_box_gen_mipmaps();
+        r3d_pass_prepare_prefilter(probeFace.layer, R3D_MOD_ENV.boxCapture.texture, R3D_MOD_ENV.boxSize, R3D_MOD_ENV.boxSize);
+    }
+    r3d_target_invalidate_cache();
+}
+
 void R3D_End(void)
 {
     PROF_FRAME_BEGIN();
@@ -351,7 +393,7 @@ void R3D_End(void)
 
     /* --- Update all visible environment probes and render their cubemaps --- */
 
-    if (r3d_env_has_any_probes() || R3D.environment.ambient.map.flags != 0)
+    if (r3d_env_has_any_probes() || R3D_MOD_ENV.boxCount > 0 || R3D.environment.ambient.map.flags != 0)
     {
         r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_IBL_IRRADIANCE, r3d_env_irradiance_get());
         r3d_shader_bind_sampler(R3D_SHADER_SAMPLER_IBL_PREFILTER, r3d_env_prefilter_get());
@@ -480,6 +522,17 @@ void R3D_End(void)
 
     PROF_PASS(R3D_PROFILER_FORWARD, pass_scene_forward(sceneTarget, bankGroups > 0));
 
+    // Local patch 64: a probe's face is the scene itself
+    if (probeFace.active)
+    {
+        PROF_PASS(R3D_PROFILER_PROBES, pass_probe_face(sceneTarget));
+        probeFace.active = false;
+        r3d_stack_reset(R3D.stack);
+        cleanup_after_render();
+        PROF_FRAME_END();
+        return;
+    }
+
     /* --- Applying effects over the scene and final blit --- */
 
     sceneTarget = pass_post_setup(sceneTarget);
@@ -1357,6 +1410,31 @@ void upload_env_block(void)
         env->uNumReflectionProbes   = iReflectionProbe;
         env->uNumPrefilterLevels    = r3d_get_mip_levels_1d(R3D_HINT(R3D_HINT_IBL_PREFILTER_SIZE));
 
+        // Local patch 64: the box probes
+        env->uPrefilterBase = 0;
+        env->uNumProbeBoxes = R3D_MOD_ENV.boxCount;
+        env->uNumProbeBoxLevels = 1;
+        if (R3D_MOD_ENV.boxSize > 0)
+        {
+            env->uPrefilterBase = r3d_env_prefilter_level(R3D_HINT(R3D_HINT_IBL_PREFILTER_SIZE));
+            env->uNumProbeBoxLevels = r3d_get_mip_levels_1d(R3D_MOD_ENV.boxSize);
+        }
+        for (int i = 0; i < R3D_MOD_ENV.boxCount; i++)
+        {
+            const R3D_ProbeBox* b = &R3D_MOD_ENV.boxes[i];
+            Vector3 x = Vector3RotateByQuaternion((Vector3) { 1.0f, 0.0f, 0.0f }, b->rotation);
+            Vector3 y = Vector3RotateByQuaternion((Vector3) { 0.0f, 1.0f, 0.0f }, b->rotation);
+            env->uProbeBoxes[i] = (r3d_shader_block_env_probe_box_t) {
+                .eye    = { b->eye.x, b->eye.y, b->eye.z, (float)(b->handle - 1) },
+                .center = { b->center.x, b->center.y, b->center.z, 1.0f / R3D_MAX(b->fade, 1e-3f) },
+                .half   = { 0.5f * b->size.x, 0.5f * b->size.y, 0.5f * b->size.z, b->strength },
+                .axisX  = { x.x, x.y, x.z, 0.0f },
+                .axisY  = { y.x, y.y, y.z, 0.0f },
+                .wallMin = { b->walls.min.x, b->walls.min.y, b->walls.min.z, 0.0f },
+                .wallMax = { b->walls.max.x, b->walls.max.y, b->walls.max.z, 0.0f },
+            };
+        }
+
         r3d_shader_set_uniform_block(R3D_SHADER_BLOCK_ENV, env, false);
     }
 }
@@ -2537,7 +2615,7 @@ void pass_scene_probes(void)
                 r3d_env_probe_capture_gen_mipmaps(job->probeType);
                 GLuint captureTex = r3d_env_probe_capture_get(job->probeType);
                 int captureSize   = r3d_env_probe_capture_size(job->probeType);
-                r3d_pass_prepare_prefilter(job->layer, captureTex, captureSize);
+                r3d_pass_prepare_prefilter(job->layer, captureTex, captureSize, captureSize);
             }
             break;
 
@@ -2895,12 +2973,13 @@ r3d_target_t pass_prepare_ssr(void)
     /* --- Calculate SSR --- */
 
     R3D_TARGET_BIND_CLEAR(minLevel, true, R3D_TARGET_SSR);
-    R3D_SHADER_USE(prepare.ssr);
+    int boxes = R3D_MOD_ENV.boxCount > 0;   // (local patch 64)
+    R3D_SHADER_USE(prepare.ssr[boxes]);
 
-    R3D_SHADER_BIND_SAMPLER(prepare.ssr, uRadianceTex, r3d_target_get_level(R3D_TARGET_RADIANCE, 1));
-    R3D_SHADER_BIND_SAMPLER(prepare.ssr, uSpecularTex, r3d_target_get_level(R3D_TARGET_SPECULAR, 1));
-    R3D_SHADER_BIND_SAMPLER(prepare.ssr, uNormalTex, r3d_target_get_level(R3D_TARGET_NORMAL, 1));
-    R3D_SHADER_BIND_SAMPLER(prepare.ssr, uDepthTex, r3d_target_get_levels(R3D_TARGET_DEPTH, minLevel, maxLevel));
+    R3D_SHADER_BIND_SAMPLER(prepare.ssr[boxes], uRadianceTex, r3d_target_get_level(R3D_TARGET_RADIANCE, 1));
+    R3D_SHADER_BIND_SAMPLER(prepare.ssr[boxes], uSpecularTex, r3d_target_get_level(R3D_TARGET_SPECULAR, 1));
+    R3D_SHADER_BIND_SAMPLER(prepare.ssr[boxes], uNormalTex, r3d_target_get_level(R3D_TARGET_NORMAL, 1));
+    R3D_SHADER_BIND_SAMPLER(prepare.ssr[boxes], uDepthTex, r3d_target_get_levels(R3D_TARGET_DEPTH, minLevel, maxLevel));
 
     R3D_RENDER_SCREEN();
 
@@ -3155,64 +3235,66 @@ void pass_deferred_ambient(r3d_target_t ssaoSource, r3d_target_t ssilSource, r3d
         r3d_driver_set_blend_func(GL_FUNC_ADD, GL_ONE, GL_ONE);
         R3D_TARGET_BIND_LOAD(0, true, R3D_TARGET_RADIANCE, R3D_TARGET_SPECULAR);
     }
-    R3D_SHADER_USE(deferred.ambient);
+    // Local patch 64: [1] knows the box probes and where the ambient map lies beside their pictures
+    int boxes = R3D_MOD_ENV.boxSize > 0;
+    R3D_SHADER_USE(deferred.ambient[boxes]);
 
-    R3D_SHADER_SET_INT(deferred.ambient, uCompose, compose ? 1 : 0);
+    R3D_SHADER_SET_INT(deferred.ambient[boxes], uCompose, compose ? 1 : 0);
     if (compose)
     {
-        R3D_SHADER_BIND_SAMPLER(deferred.ambient, uRadianceTex, r3d_target_get_level(R3D_TARGET_RADIANCE, 0));
-        R3D_SHADER_BIND_SAMPLER(deferred.ambient, uSpecularTex, r3d_target_get_level(R3D_TARGET_SPECULAR, 0));
+        R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uRadianceTex, r3d_target_get_level(R3D_TARGET_RADIANCE, 0));
+        R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uSpecularTex, r3d_target_get_level(R3D_TARGET_SPECULAR, 0));
     }
 
-    R3D_SHADER_BIND_SAMPLER(deferred.ambient, uAlbedoTex, r3d_target_get_level(R3D_TARGET_ALBEDO, 0));
-    R3D_SHADER_BIND_SAMPLER(deferred.ambient, uNormalTex, r3d_target_get_level(R3D_TARGET_NORMAL, 0));
-    R3D_SHADER_BIND_SAMPLER(deferred.ambient, uDepthTex, r3d_target_get_levels(R3D_TARGET_DEPTH, 0, 1));
-    R3D_SHADER_BIND_SAMPLER(deferred.ambient, uSsaoTex, r3d_target_get_or_null(ssaoSource));
-    R3D_SHADER_BIND_SAMPLER(deferred.ambient, uSsilTex, r3d_target_get_or_null(ssilSource));
-    R3D_SHADER_BIND_SAMPLER(deferred.ambient, uSsgiTex, r3d_target_get_or_null(ssgiSource));
-    R3D_SHADER_BIND_SAMPLER(deferred.ambient, uOrmTex, r3d_target_get_level(R3D_TARGET_ORM, 0));
+    R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uAlbedoTex, r3d_target_get_level(R3D_TARGET_ALBEDO, 0));
+    R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uNormalTex, r3d_target_get_level(R3D_TARGET_NORMAL, 0));
+    R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uDepthTex, r3d_target_get_levels(R3D_TARGET_DEPTH, 0, 1));
+    R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uSsaoTex, r3d_target_get_or_null(ssaoSource));
+    R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uSsilTex, r3d_target_get_or_null(ssilSource));
+    R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uSsgiTex, r3d_target_get_or_null(ssgiSource));
+    R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uOrmTex, r3d_target_get_level(R3D_TARGET_ORM, 0));
 
     // Local patch 11: baked world occlusion
-    R3D_SHADER_SET_INT(deferred.ambient, uWorldAoEnabled, worldAo.texture != 0 ? 1 : 0);
+    R3D_SHADER_SET_INT(deferred.ambient[boxes], uWorldAoEnabled, worldAo.texture != 0 ? 1 : 0);
     if (worldAo.texture != 0)
     {
-        R3D_SHADER_BIND_SAMPLER(deferred.ambient, uWorldAoTex, worldAo.texture);
-        R3D_SHADER_SET_VEC3(deferred.ambient, uWorldAoMin, worldAo.min);
-        R3D_SHADER_SET_VEC3(deferred.ambient, uWorldAoInvExtent, worldAo.invExtent);
-        R3D_SHADER_SET_VEC2(deferred.ambient, uWorldAoDecode, worldAo.decode);
-        R3D_SHADER_SET_FLOAT(deferred.ambient, uWorldAoIntensity, worldAo.intensity);
+        R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uWorldAoTex, worldAo.texture);
+        R3D_SHADER_SET_VEC3(deferred.ambient[boxes], uWorldAoMin, worldAo.min);
+        R3D_SHADER_SET_VEC3(deferred.ambient[boxes], uWorldAoInvExtent, worldAo.invExtent);
+        R3D_SHADER_SET_VEC2(deferred.ambient[boxes], uWorldAoDecode, worldAo.decode);
+        R3D_SHADER_SET_FLOAT(deferred.ambient[boxes], uWorldAoIntensity, worldAo.intensity);
     }
 
     // Local patch 52: baked sky visibility
-    R3D_SHADER_SET_INT(deferred.ambient, uSkyVisEnabled, skyVis.texture != 0 ? 1 : 0);
+    R3D_SHADER_SET_INT(deferred.ambient[boxes], uSkyVisEnabled, skyVis.texture != 0 ? 1 : 0);
     if (skyVis.texture != 0)
     {
-        R3D_SHADER_BIND_SAMPLER(deferred.ambient, uSkyVisTex, skyVis.texture);
-        R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisMin, skyVis.min);
-        R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisInvExtent, skyVis.invExtent);
-        R3D_SHADER_SET_VEC3(deferred.ambient, uSkyVisParams, skyVis.params);
+        R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uSkyVisTex, skyVis.texture);
+        R3D_SHADER_SET_VEC3(deferred.ambient[boxes], uSkyVisMin, skyVis.min);
+        R3D_SHADER_SET_VEC3(deferred.ambient[boxes], uSkyVisInvExtent, skyVis.invExtent);
+        R3D_SHADER_SET_VEC3(deferred.ambient[boxes], uSkyVisParams, skyVis.params);
         // Local patch 53: the read that doesn't cross walls
-        R3D_SHADER_SET_INT(deferred.ambient, uSkyEdgeEnabled, skyVis.edges != 0 ? 1 : 0);
-        if (skyVis.edges != 0) R3D_SHADER_BIND_SAMPLER(deferred.ambient, uSkyEdgeTex, skyVis.edges);
+        R3D_SHADER_SET_INT(deferred.ambient[boxes], uSkyEdgeEnabled, skyVis.edges != 0 ? 1 : 0);
+        if (skyVis.edges != 0) R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uSkyEdgeTex, skyVis.edges);
     }
 
     // Local patch 25: the sun, see deferred_sun()
     const r3d_light_data_t* sun = deferred_sun();
-    R3D_SHADER_SET_INT(deferred.ambient, uSunEnabled, sun != NULL ? 1 : 0);
+    R3D_SHADER_SET_INT(deferred.ambient[boxes], uSunEnabled, sun != NULL ? 1 : 0);
     if (sun != NULL)
     {
         GLuint minMax = r3d_light_shadow_minmax_map();
         upload_light_block(sun);
-        R3D_SHADER_SET_INT(deferred.ambient, uSunMinMax, minMax != 0 ? 1 : 0);
-        if (minMax != 0) R3D_SHADER_BIND_SAMPLER(deferred.ambient, uShadowDirMinMaxTex, minMax);
+        R3D_SHADER_SET_INT(deferred.ambient[boxes], uSunMinMax, minMax != 0 ? 1 : 0);
+        if (minMax != 0) R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uShadowDirMinMaxTex, minMax);
         // Local patch 50: the sun's far map (layer < 0: none, the shader skips it)
         bool far = sun->shadowLayer >= 0 && sun->farLayer >= 0;
-        R3D_SHADER_SET_VEC4(deferred.ambient, uSunFar, far
+        R3D_SHADER_SET_VEC4(deferred.ambient[boxes], uSunFar, far
             ? (Vector4){ sun->farDepthBias, sun->farSlopeBias, sun->farSoftness, (float)sun->farLayer }
             : (Vector4){ 0.0f, 0.0f, 0.0f, -1.0f });
-        if (far) R3D_SHADER_SET_MAT4(deferred.ambient, uSunFarViewProj, sun->farViewProj);
-        if (far) R3D_SHADER_SET_FLOAT(deferred.ambient, uSunFarFogDist, sun_far_fog_dist());
-        R3D_SHADER_SET_FLOAT(deferred.ambient, uSunNormalOffset, sunNormalOffset);     // local patch 54
+        if (far) R3D_SHADER_SET_MAT4(deferred.ambient[boxes], uSunFarViewProj, sun->farViewProj);
+        if (far) R3D_SHADER_SET_FLOAT(deferred.ambient[boxes], uSunFarFogDist, sun_far_fog_dist());
+        R3D_SHADER_SET_FLOAT(deferred.ambient[boxes], uSunNormalOffset, sunNormalOffset);     // local patch 54
     }
 
     R3D_RENDER_SCREEN();
@@ -3241,6 +3323,12 @@ void pass_deferred_compose(r3d_target_t sceneTarget, r3d_target_t ssrSource)
 
     R3D_SHADER_SET_FLOAT(deferred.compose, uSsrNumLevels, (float)r3d_target_get_num_levels(R3D_TARGET_SSR));
 
+    // Local patch 64
+    R3D_SHADER_BIND_SAMPLER(deferred.compose, uNormalTex, r3d_target_get_level(R3D_TARGET_NORMAL, 0));
+    R3D_SHADER_BIND_SAMPLER(deferred.compose, uDepthTex, r3d_target_get_level(R3D_TARGET_DEPTH, 0));
+    if (R3D_MOD_ENV.boxCount > 0) R3D_SHADER_BIND_SAMPLER(deferred.compose, uBrdfLutTex, r3d_texture_get(R3D_TEXTURE_BRDF_LUT));
+    R3D_SHADER_SET_INT(deferred.compose, uProbeBoxes, R3D_MOD_ENV.boxCount > 0);
+
     R3D_RENDER_SCREEN();
 }
 
diff --git a/src/r3d_probe.c b/src/r3d_probe.c
index 9f34fe7..a4ae713 100644
--- a/src/r3d_probe.c
+++ b/src/r3d_probe.c
@@ -13,6 +13,7 @@
 #include <stdint.h>
 
 #include "./modules/r3d_env.h"
+#include "./r3d_core_state.h"
 
 // ========================================
 // PUBLIC API
@@ -71,3 +72,40 @@ bool R3D_IsProbeValid(R3D_Probe probe)
 {
     return r3d_env_probe_layer_is_valid(probe.type, (int)probe.handle - 1);
 }
+
+// Local patch 64: probes with a box (R3D_BeginProbeFace is in r3d_draw.c)
+
+bool R3D_LoadProbeBoxes(uint32_t* handles, int count, int faceSize)
+{
+    int size = R3D_HINT(R3D_HINT_IBL_PREFILTER_SIZE);
+    while (size < faceSize) size *= 2;
+    return r3d_env_box_load(handles, count, size);
+}
+
+void R3D_UnloadProbeBoxes(const uint32_t* handles, int count)
+{
+    r3d_env_box_unload(handles, count);
+}
+
+Camera3D R3D_GetProbeFaceCamera(Vector3 eye, int face)
+{
+    static const Vector3 DIRS[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
+    static const Vector3 UPS[6] = { { 0, -1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, -1, 0 }, { 0, -1, 0 } };
+    return (Camera3D) {
+        .position = eye,
+        .target = Vector3Add(eye, DIRS[face]),
+        .up = UPS[face],
+        .fovy = 90.0f,
+        .projection = CAMERA_PERSPECTIVE,
+    };
+}
+
+void R3D_PushProbeBoxes(const R3D_ProbeBox* probes, int count)
+{
+    R3D_MOD_ENV.boxCount = 0;
+    for (int i = 0; i < count && R3D_MOD_ENV.boxCount < R3D_SHADER_PROBE_REFLECTION_UBO_CAP; i++)
+    {
+        if (!r3d_env_prefilter_layer_is_valid((int)probes[i].handle - 1)) continue;
+        R3D_MOD_ENV.boxes[R3D_MOD_ENV.boxCount++] = probes[i];
+    }
+}
diff --git a/shaders/prepare/probe_face.frag b/shaders/prepare/probe_face.frag
new file mode 100644
index 0000000..bcb1eac
--- /dev/null
+++ b/shaders/prepare/probe_face.frag
@@ -0,0 +1,35 @@
+/* probe_face.frag -- One face of a box probe's cubemap from a rendered frame (local patch 64)
+ *
+ * Local monolith patch 64 (see patches.md).
+ */
+
+#version 330 core
+
+noperspective in vec2 vTexCoord;
+
+out vec4 FragColor;
+
+uniform sampler2D uSceneTex;
+uniform vec2 uTexel;        //< size of a face's texel in texture coordinates
+
+const int TAPS = 4;
+
+void main()
+{
+    // The frame has more pixels than the face: the mean over the texel. A pixel far brighter than the rest
+    // of its texel (a lamp seen edge-on) counts by its tonemapped weight, or it would sparkle
+    vec3 sum = vec3(0.0);
+    float weights = 0.0;
+    for (int y = 0; y < TAPS; y++)
+    {
+        for (int x = 0; x < TAPS; x++)
+        {
+            vec2 offset = (vec2(float(x), float(y)) + 0.5) / float(TAPS) - 0.5;
+            vec3 color = max(textureLod(uSceneTex, vTexCoord + offset * uTexel, 0.0).rgb, vec3(0.0));
+            float weight = 1.0 / (1.0 + max(color.r, max(color.g, color.b)));
+            sum += color * weight;
+            weights += weight;
+        }
+    }
+    FragColor = vec4(min(sum / weights, vec3(1000.0)), 1.0);
+}
diff --git a/shaders/include/lib/probe_box.glsl b/shaders/include/lib/probe_box.glsl
new file mode 100644
index 0000000..5f911d1
--- /dev/null
+++ b/shaders/include/lib/probe_box.glsl
@@ -0,0 +1,29 @@
+/* probe_box.glsl -- How much a box probe counts at a point (local patch 64, see patches.md).
+ *
+ * Needs ubo/env.glsl.
+ */
+
+// 1 inside its box, falling to 0 over `fade` outside it. local: P from the box's middle, along its axes
+float E_ProbeBoxWeight(E_ProbeBox probe, vec3 local)
+{
+    vec3 outside = max(abs(local) - probe.halfSize.xyz, vec3(0.0));
+    float weight = clamp(1.0 - length(outside) * probe.center.w, 0.0, 1.0);
+    return weight * weight * (3.0 - 2.0 * weight) * probe.halfSize.w;
+}
+
+vec3 E_ProbeBoxLocal(E_ProbeBox probe, vec3 P)
+{
+    vec3 rel = P - probe.center.xyz;
+    return vec3(dot(rel, probe.axisX.xyz), dot(rel, probe.axisY.xyz), dot(rel, cross(probe.axisX.xyz, probe.axisY.xyz)));
+}
+
+// How much of a point's reflection the box probes give together
+float E_ProbeBoxCover(vec3 P)
+{
+    float open = 1.0;
+    for (int i = 0; i < uNumProbeBoxes && open > 0.001; ++i)
+    {
+        open *= 1.0 - E_ProbeBoxWeight(uProbeBoxes[i], E_ProbeBoxLocal(uProbeBoxes[i], P));
+    }
+    return 1.0 - open;
+}
```

## Patch 65: lamps whose rectangle lies off the screen are skipped (2026-12-27)

**Symptom.** `GL_INVALID_VALUE` ("Width and height must not be negative") from `glScissor`, now and then while walking through a map with many lamps. The lamp was then drawn with the scissor rectangle of the one before.

**Cause.** `r3d_light_screen_rect` clamps the rectangle to the screen; of a lamp that passes the frustum test but lies beside the screen a negative size is left.

**Fix.** The light pass and the volumetric fog's light pass skip a lamp without a rectangle.

**Verification.** `--shot-walk` along the street of a map with 181 lights: no GL errors (it ended with one before).

Files: `src/r3d_draw.c`.

```diff
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index 43def40..8494d6a 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -3097,6 +3176,7 @@ void pass_deferred_lights(void)
 
         // Set scissors rect
         r3d_rect_t dst = r3d_light_screen_rect(light, R3D_TARGET_SIZE_W, R3D_TARGET_SIZE_H);
+        if (dst.w <= 0 || dst.h <= 0) continue;    // off the screen after all (local patch 65)
         r3d_driver_set_scissor(dst.x, dst.y, dst.w, dst.h);
 
         // Send light data to the GPU
@@ -3304,6 +3392,7 @@ void pass_deferred_volumetric_fog(r3d_target_t sceneTarget)
         if (light->fogEnergy == 0.0f) continue;
 
         r3d_rect_t dst = r3d_light_screen_rect(light, R3D_TARGET_SIZE_W / 2, R3D_TARGET_SIZE_H / 2);
+        if (dst.w <= 0 || dst.h <= 0) continue;    // off the screen after all (local patch 65)
         r3d_driver_set_scissor(dst.x, dst.y, dst.w, dst.h);
 
         upload_light_block(light);   // (local patch 25: shared helper)
```

## Patch 66: the ambient pass read 17 textures, and a Mac allows 16 (2026-12-29)

**Symptom.** A game's web build with this R3D drew nothing on a Mac (Chrome); a map's web export fails at the same shader when the browser is held to a Mac's limit: `R3D: Shader program linking failed: FRAGMENT shader texture image units count exceeds MAX_TEXTURE_IMAGE_UNITS(16)`, `Failed to load shader 'ambient'`. 16 is also all that WebGL 2 guarantees, so phones with no more fail the same way. The GPUs maps are made on take 32 and show nothing.

**Cause.** `ambient.frag` had 15 samplers with patch 38; patches 52 and 53 added two volumes, `uSkyVisTex` (R8) and `uSkyEdgeTex` (R16UI): 17 in use. (`uShadowSpotTex` and `uShadowOmniTex` are declared but unused, so the compiler drops them.)

**Fix.** The two volumes always have the same size and are read at the same voxels, so they are one RGBA8 texture now: r the visibility, g and b the low and high byte of the edge word. Every byte comes back exactly (`value * 255 + 0.5`), so the picture is the same. 16 samplers, no feature left out, on the desktop and the web alike.
- `R3D_SetSkyVisibility` fills it slice by slice (one slice of scratch memory). Without `edges` it stays an R8 texture, read trilinearly as before. VRAM with `edges`: 4 bytes per voxel instead of 3.
- `uSkyEdgeTex`, `R3D_SHADER_SAMPLER_SKY_EDGE` (9 is free again) and the ES prelude's `usampler3D` precision are gone.
- There is no sampler to spare in this pass. A material with samplers of its own is a different program (`forward.frag`, patches 38 and 62), which already counts them.

**Guard** (outside R3D): `check_r3d_shaders.py --es` counts the samplers each fragment shader uses and fails above 16 (less where a material adds its own); `build/tools/web-shot` tells the page that there are 16 and fails on a program that uses more.

**Verification.** `check_r3d_shaders.py`, plain and `--es`, and it fails on the shader from before (17). A browser made to refuse programs with more than 16 textures: before, neon_district and `tests/skylight` ended in "Failed to load shader 'ambient'"; after, neon_district, voxel-test, hysteria, hysteria-whitespace, pine_forest and `tests/` probes, fogbanks, skylight, models draw without an error. Before against after, without that limit, web and desktop, `high` (baked occlusion) and `ultra` (SSAO, SSIL), SSR on and off, SSGI on: 0 pixels different (maps with animated surfaces with the clock stopped). Not tried on a real Mac or phone.

Files: `include/r3d/r3d_draw.h`, `shaders/deferred/ambient.frag`, `shaders/generic/es_prelude.glsl`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`, `src/r3d_draw.c`.

```diff
diff --git a/include/r3d/r3d_draw.h b/include/r3d/r3d_draw.h
index a14d5dd..c67d946 100644
--- a/include/r3d/r3d_draw.h
+++ b/include/r3d/r3d_draw.h
@@ -291,7 +291,7 @@ R3DAPI void R3D_ClearWorldOcclusion(void);
  * of the way. With it the read leaves out the voxels that geometry separates from the point it
  * reads (a wall or a ceiling thinner than a voxel blends no light from its other side); without it
  * the read is the plain trilinear one.
- * VRAM: one byte per voxel, three with 'edges'. The volume stays until the next call or
+ * VRAM: one byte per voxel, four with 'edges'. The volume stays until the next call or
  * R3D_ClearSkyVisibility().
  */
 R3DAPI void R3D_SetSkyVisibility(const unsigned char *visibility, const unsigned short *edges, int w, int h, int d,
diff --git a/shaders/deferred/ambient.frag b/shaders/deferred/ambient.frag
index 6fb0470..fb1e17d 100644
--- a/shaders/deferred/ambient.frag
+++ b/shaders/deferred/ambient.frag
@@ -65,14 +65,16 @@ uniform vec2 uWorldAoDecode;        //< distance (m) = value * x + y
 uniform float uWorldAoIntensity;
 
 // Local patch 52: baked sky visibility (R3D_SetSkyVisibility)
-uniform sampler3D uSkyVisTex;       //< how much sky a voxel sees, 0 (none) to 1 (open sky)
+uniform sampler3D uSkyVisTex;       //< r: how much sky a voxel sees, 0 (none) to 1 (open sky)
+                                    //  g, b: the low and high byte of its edge word (uSkyEdgeEnabled)
 uniform bool uSkyVisEnabled;
 uniform vec3 uSkyVisMin;            //< volume corner (world)
 uniform vec3 uSkyVisInvExtent;      //< 1 / volume size
 uniform vec3 uSkyVisParams;         //< offset along the normal (m: one voxel), floor, 1 / full
-uniform usampler3D uSkyEdgeTex;     //< local patch 53: per voxel where geometry cuts the segments to its
-                                    //  +x, +y, +z neighbours' centres (5 bits each, 0 = not cut)
-uniform bool uSkyEdgeEnabled;
+uniform bool uSkyEdgeEnabled;       //< local patch 53: the edge words are there: per voxel where geometry cuts the
+                                    //  segments to its +x, +y, +z neighbours' centres (5 bits each, 0 = not cut).
+                                    //  Local patch 66: in uSkyVisTex, not in a texture of their own (this pass
+                                    //  has 16 samplers, the most a web browser on a Mac allows)
 
 // Local patch 25: the sun (the first visible directional light, in uLight) is lit here, not
 // in the lights pass, which saves its G-buffer read and its blend into both targets
@@ -162,8 +164,10 @@ float SkyVisRead(vec3 uvw)
     for (int k = 0; k < 8; k++)
     {
         ivec3 c = clamp(i0 + ivec3(k & 1, (k >> 1) & 1, k >> 2), ivec3(0), top);
-        val[k] = texelFetch(uSkyVisTex, c, 0).r;
-        code[k] = (k == 7) ? 0u : texelFetch(uSkyEdgeTex, c, 0).r;   // (voxel 7 owns none of the 12 edges)
+        vec3 voxel = texelFetch(uSkyVisTex, c, 0).rgb;
+        val[k] = voxel.r;
+        uvec2 bytes = uvec2(voxel.gb * 255.0 + 0.5);
+        code[k] = (k == 7) ? 0u : (bytes.x | (bytes.y << 8u));   // (voxel 7 owns none of the 12 edges)
     }
 
     // shutLo[a] / shutHi[a]: how much of the low / high side along axis a the cuts hide from the point
diff --git a/shaders/generic/es_prelude.glsl b/shaders/generic/es_prelude.glsl
index a5a19a5..999be63 100644
--- a/shaders/generic/es_prelude.glsl
+++ b/shaders/generic/es_prelude.glsl
@@ -17,7 +17,6 @@ precision highp int;
 precision highp sampler2D;
 precision highp usampler2D;
 precision highp sampler3D;
-precision highp usampler3D;     // (local patch 53: the sky visibility's edge words)
 precision highp samplerCube;
 precision highp sampler2DArray;
 precision highp sampler2DArrayShadow;
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index b345469..46696de 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -1684,7 +1684,6 @@ static bool load_deferred_ambient(int boxes)
 
     SET_SAMPLER(ambient, uWorldAoTex, R3D_SHADER_SAMPLER_WORLD_AO);
     SET_SAMPLER(ambient, uSkyVisTex, R3D_SHADER_SAMPLER_SKY_VIS);    // local patch 52
-    SET_SAMPLER(ambient, uSkyEdgeTex, R3D_SHADER_SAMPLER_SKY_EDGE);  // local patch 53
 
     // Local patch 25: the sun
     SET_SAMPLER(ambient, uShadowDirTex, R3D_SHADER_SAMPLER_SHADOW_DIR);
@@ -2459,8 +2458,6 @@ static const uint8_t WEB_SAMPLER_UNITS[R3D_SHADER_SAMPLER_COUNT] = {
     [R3D_SHADER_SAMPLER_FOG_SUNVOL] = 1,
     [R3D_SHADER_SAMPLER_WORLD_AO] = 2,
     [R3D_SHADER_SAMPLER_SKY_VIS] = 4,      // (local patch 52: unit 4 is a material's ORM map, not in the ambient pass)
-    [R3D_SHADER_SAMPLER_SKY_EDGE] = 3,     // (local patch 53: unit 3 is a material's normal map and the cube capture's source,
-                                           //  neither in the ambient pass)
     [R3D_SHADER_SAMPLER_SOURCE_CUBE_0] = 3,
 };
 
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index b5b4661..d96a3c0 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -311,7 +311,6 @@ typedef enum {
 
   // Baked sky-visibility volume (local patch 52, see patches.md)
   R3D_SHADER_SAMPLER_SKY_VIS = 8,
-  R3D_SHADER_SAMPLER_SKY_EDGE = 9,     //< local patch 53: its edge words (R16UI)
 
   // Shadow maps
   R3D_SHADER_SAMPLER_SHADOW_DIR = 10,
@@ -415,7 +414,6 @@ static const GLenum R3D_MOD_SHADER_SAMPLER_TYPES[R3D_SHADER_SAMPLER_COUNT] = {
     [R3D_SHADER_SAMPLER_FOG_SUNVOL] = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_WORLD_AO] = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_SKY_VIS] = GL_TEXTURE_3D,
-    [R3D_SHADER_SAMPLER_SKY_EDGE] = GL_TEXTURE_3D,
     [R3D_SHADER_SAMPLER_BUFFER_SCENE] = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_ALBEDO] = GL_TEXTURE_2D,
     [R3D_SHADER_SAMPLER_BUFFER_NORMAL] = GL_TEXTURE_2D,
@@ -1232,8 +1230,7 @@ typedef struct {
   r3d_shader_uniform_vec3_t uSkyVisMin;
   r3d_shader_uniform_vec3_t uSkyVisInvExtent;
   r3d_shader_uniform_vec3_t uSkyVisParams;
-  r3d_shader_uniform_sampler_t uSkyEdgeTex; //< local patch 53
-  r3d_shader_uniform_int_t uSkyEdgeEnabled;
+  r3d_shader_uniform_int_t uSkyEdgeEnabled; //< local patch 53
   r3d_shader_uniform_sampler_t uShadowDirTex; //< local patch 25: the sun
   r3d_shader_uniform_sampler_t uShadowSpotTex;
   r3d_shader_uniform_sampler_t uShadowOmniTex;
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index 8494d6a..c9841da 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -731,7 +731,7 @@ void R3D_ClearWorldOcclusion(void)
 // Local patch 52: baked sky-visibility volume, see R3D_SetSkyVisibility()
 static struct {
     GLuint texture;
-    GLuint edges;           //< local patch 53: R16UI, 0 = none
+    bool edges;             //< local patch 53: the texture has the edge words too (RGBA8, else R8)
     Vector3 min, invExtent;
     Vector3 params;         //< offset along the normal (m), floor, 1 / full
 } skyVis;
@@ -751,7 +751,26 @@ void R3D_SetSkyVisibility(const unsigned char *visibility, const unsigned short
     glBindTexture(GL_TEXTURE_3D, skyVis.texture);
     glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
     r3d_driver_clear_errors();
-    glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, w, h, d, 0, GL_RED, GL_UNSIGNED_BYTE, visibility);
+    if (edges)
+    {
+        // Local patch 66: visibility and edge word (low byte, high byte) in one texture, filled slice by slice
+        glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, w, h, d, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
+        size_t count = (size_t)w * (size_t)h;
+        unsigned char *slice = r3d_zalloc(count * 4);
+        for (int z = 0; z < d; z++)
+        {
+            for (size_t i = 0; i < count; i++)
+            {
+                size_t voxel = (size_t)z * count + i;
+                slice[4 * i + 0] = visibility[voxel];
+                slice[4 * i + 1] = (unsigned char)(edges[voxel] & 0xFF);
+                slice[4 * i + 2] = (unsigned char)(edges[voxel] >> 8);
+            }
+            glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, z, w, h, 1, GL_RGBA, GL_UNSIGNED_BYTE, slice);
+        }
+        MemFree(slice);
+    }
+    else glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, w, h, d, 0, GL_RED, GL_UNSIGNED_BYTE, visibility);
     glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
     if (r3d_driver_check_error("Sky visibility -> texture upload"))
     {
@@ -766,36 +785,7 @@ void R3D_SetSkyVisibility(const unsigned char *visibility, const unsigned short
     glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
     glBindTexture(GL_TEXTURE_3D, 0);
 
-    // Local patch 53: the edge words (integer texture: read with texelFetch only)
-    if (edges)
-    {
-        if (skyVis.edges == 0) glGenTextures(1, &skyVis.edges);
-        glBindTexture(GL_TEXTURE_3D, skyVis.edges);
-        glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
-        r3d_driver_clear_errors();
-        glTexImage3D(GL_TEXTURE_3D, 0, GL_R16UI, w, h, d, 0, GL_RED_INTEGER, GL_UNSIGNED_SHORT, edges);
-        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
-        if (r3d_driver_check_error("Sky visibility edges -> texture upload"))
-        {
-            glDeleteTextures(1, &skyVis.edges);
-            skyVis.edges = 0;
-        }
-        else
-        {
-            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
-            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
-            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
-            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
-            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
-        }
-        glBindTexture(GL_TEXTURE_3D, 0);
-    }
-    else if (skyVis.edges != 0)
-    {
-        glDeleteTextures(1, &skyVis.edges);
-        skyVis.edges = 0;
-    }
-
+    skyVis.edges = edges != NULL;
     skyVis.min = min;
     skyVis.invExtent = (Vector3){ 1.0f / (voxelSize * w), 1.0f / (voxelSize * h), 1.0f / (voxelSize * d) };
     skyVis.params = (Vector3){ voxelSize, floor < 0.0f ? 0.0f : floor > 1.0f ? 1.0f : floor, 1.0f / full };
@@ -812,7 +802,6 @@ void R3D_SetSunNormalOffset(float metres)
 void R3D_ClearSkyVisibility(void)
 {
     if (skyVis.texture != 0) glDeleteTextures(1, &skyVis.texture);
-    if (skyVis.edges != 0) glDeleteTextures(1, &skyVis.edges);     // local patch 53
     memset(&skyVis, 0, sizeof(skyVis));
 }
 
@@ -3274,8 +3263,7 @@ void pass_deferred_ambient(r3d_target_t ssaoSource, r3d_target_t ssilSource, r3d
         R3D_SHADER_SET_VEC3(deferred.ambient[boxes], uSkyVisInvExtent, skyVis.invExtent);
         R3D_SHADER_SET_VEC3(deferred.ambient[boxes], uSkyVisParams, skyVis.params);
         // Local patch 53: the read that doesn't cross walls
-        R3D_SHADER_SET_INT(deferred.ambient[boxes], uSkyEdgeEnabled, skyVis.edges != 0 ? 1 : 0);
-        if (skyVis.edges != 0) R3D_SHADER_BIND_SAMPLER(deferred.ambient[boxes], uSkyEdgeTex, skyVis.edges);
+        R3D_SHADER_SET_INT(deferred.ambient[boxes], uSkyEdgeEnabled, skyVis.edges ? 1 : 0);
     }
 
     // Local patch 25: the sun, see deferred_sun()
```

## Patch 67: web exports on Android phones (2026-12-30)

**Symptom.** A web build with this R3D stopped at the start on an Android phone (Realme RMX3710, Mali-G52, Brave): the G-buffer's framebuffer is refused, and several shaders don't compile (S0032). Found with games made with this R3D, not with a map's export.

**Cause.** (1) The G-buffer has six targets. WebGL 2 promises four, and this phone has no more; GPUs with eight show nothing. (2) `const float X[4] = float[4](...)` is refused by the Mali compiler. (3) Not a failure but slow there: `glGetError` around every instance upload waits for the GPU, and raylib writes its one 2D batch buffer again while a draw still uses it.

**Change.** On the desktop only the constants of (2) are written differently.
- `r3d_target_max_count()`: how many targets fit at once. Below six the shaders get `R3D_FOUR_TARGETS`, and `pass_scene_geometry` runs twice: albedo, normal, geometry normal and ORM with the depth, then linear depth and radiance for the fragments whose depth is equal. The same program does both (`uSecondPart`), so the depths match. `r3d_target_bind_clear` clears more targets than fit in groups.
- `ssao.frag`, `denoiser_atrous.frag`, `ambient.frag`, `cube_array.glsl`: no float arrays.
- `r3d_instance.c`: web builds don't ask for errors after an upload. The checks at setup stay.
- raylib, web only: 64 batch buffers of 1024 elements (`cmake/ParseConfigHeader.cmake`; that file reads `config.h` without its `#if` lines, so a condition there would change the desktop too).

**Tried and left out.** Clamping the depth in `scene.vert` instead of writing `gl_FragDepth` in `depth.frag` (for a browser without `EXT_depth_clamp`): much faster on the phone, but pine_forest lost shadows (up to 264 711 pixels of 921 600 off by more than 2/255), because a triangle across a cascade's near plane bends. Lighting simple scenes without the G-buffer: every quality preset has baked occlusion or SSAO, so no export would use it.

**Limit.** With four targets, of two surfaces in exactly the same place the first round keeps one and the second round may keep the other: voxel-test differs in up to 732 pixels by more than 2/255.

**Verification.** `check_r3d_shaders.py`, plain and `--es` (now also with `R3D_FOUR_TARGETS`). Before against after: desktop, 66 shots of 11 maps and test packages at `ultra`, `high` and `low`, and 4 box lists identical (neon_district is left out: two shots of one build already differ); web, 1280 x 720, 51 pictures as written and 51 at `low` identical. In a browser that reports four targets and counts a fifth as an error: the version before fails, now shapes, models, probes, pine_forest, voxel-test, fogbanks and skylight draw. The exports themselves were not tried on a phone.

Files: `external/raylib/cmake/ParseConfigHeader.cmake`, `shaders/deferred/ambient.frag`, `shaders/include/lib/cube_array.glsl`, `shaders/prepare/denoiser_atrous.frag`, `shaders/prepare/ssao.frag`, `shaders/scene/geometry.frag`, `src/modules/r3d_shader.c`, `src/modules/r3d_shader.h`, `src/modules/r3d_target.c`, `src/modules/r3d_target.h`, `src/r3d_draw.c`, `src/r3d_instance.c`.

```diff
diff --git a/external/raylib/cmake/ParseConfigHeader.cmake b/external/raylib/cmake/ParseConfigHeader.cmake
index 797eea3..ebba26b 100644
--- a/external/raylib/cmake/ParseConfigHeader.cmake
+++ b/external/raylib/cmake/ParseConfigHeader.cmake
@@ -15,3 +15,11 @@ list(TRANSFORM CONFIG_HEADER_FLAGS REPLACE ${MACRO_REGEX} [[\2=ON]])
 set(CONFIG_HEADER_VALUES ${MACRO_LIST})
 list(FILTER CONFIG_HEADER_VALUES EXCLUDE REGEX "(^.+SUPPORT_)|(^//)")
 list(TRANSFORM CONFIG_HEADER_VALUES REPLACE ${MACRO_REGEX} [[\2=\3]])
+
+# Local patch 67 (R3D's patches.md), for the web only: many small batch buffers instead of one big one. Phones wait
+# or copy when a buffer is written again while a draw still uses it: once per texture, shader or blend change of the
+# 2D drawing. Here and not in config.h, whose #if lines this file doesn't look at.
+if("${PLATFORM}" MATCHES "Web")
+    list(TRANSFORM CONFIG_HEADER_VALUES REPLACE "^RL_DEFAULT_BATCH_BUFFERS=.*$" "RL_DEFAULT_BATCH_BUFFERS=64")
+    list(APPEND CONFIG_HEADER_VALUES "RL_DEFAULT_BATCH_BUFFER_ELEMENTS=1024")
+endif()
diff --git a/shaders/deferred/ambient.frag b/shaders/deferred/ambient.frag
index fb1e17d..f1ca0e7 100644
--- a/shaders/deferred/ambient.frag
+++ b/shaders/deferred/ambient.frag
@@ -120,7 +120,7 @@ uniform bool uCompose;
 // changes when the camera turns, and it sees occluders that are off screen.
 float WorldOcclusion(vec3 P, vec3 N)
 {
-    const float H[5] = float[5](0.15, 0.4, 0.9, 1.8, 3.2);
+    const vec4 H = vec4(0.15, 0.4, 0.9, 1.8);     // and 3.2 (local patch 67: not a float array, see lib/cube_array.glsl)
 
     vec3 uvw = (P - uWorldAoMin) * uWorldAoInvExtent;
     vec3 edge = min(uvw, 1.0 - uvw);
@@ -130,9 +130,10 @@ float WorldOcclusion(vec3 P, vec3 N)
     float occ = 0.0, wsum = 0.0, w = 1.0;
     for (int i = 0; i < 5; i++)
     {
-        vec3 q = (P + N * H[i] - uWorldAoMin) * uWorldAoInvExtent;
+        float h = (i < 4) ? H[i] : 3.2;
+        vec3 q = (P + N * h - uWorldAoMin) * uWorldAoInvExtent;
         float d = texture(uWorldAoTex, q).r * uWorldAoDecode.x + uWorldAoDecode.y;
-        occ += w * clamp((H[i] - d) / H[i], 0.0, 1.0);
+        occ += w * clamp((h - d) / h, 0.0, 1.0);
         wsum += w;
         w *= 0.75;
     }
diff --git a/shaders/include/lib/cube_array.glsl b/shaders/include/lib/cube_array.glsl
index 1395eb0..7435c89 100644
--- a/shaders/include/lib/cube_array.glsl
+++ b/shaders/include/lib/cube_array.glsl
@@ -90,7 +90,8 @@ vec4 CubeArray_Level(highp sampler2DArray tex, int face, vec2 uv, int cube, int
     bvec2 high = greaterThanEqual(p1, ivec2(size));
 
     ivec2 c[4] = ivec2[4](p0, ivec2(p1.x, p0.y), ivec2(p0.x, p1.y), p1);
-    float w[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
+    // Local patch 67: not a float array, which the compiler of some Mali phones refuses (S0032)
+    vec4 w = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
 
     // At a corner of the cube only three faces meet: the missing fourth texel is their average
     vec4 sum = vec4(0.0), three = vec4(0.0);
diff --git a/shaders/prepare/denoiser_atrous.frag b/shaders/prepare/denoiser_atrous.frag
index ea7d368..e4d71ca 100644
--- a/shaders/prepare/denoiser_atrous.frag
+++ b/shaders/prepare/denoiser_atrous.frag
@@ -52,11 +52,13 @@ const ivec2 OFFSETS[8] = ivec2[8](
     ivec2(-1, 1), ivec2(0, 1), ivec2(1, 1)
 );
 
-const float WEIGHTS[8] = float[8](
-    0.0625, 0.125, 0.0625,
-    0.125,         0.125,
-    0.0625, 0.125, 0.0625
-);
+// Local patch 67: not a float array, which the compiler of some Mali phones refuses (S0032)
+// 0.0625 for the corners, 0.125 for the sides
+float Weight(int i)
+{
+    ivec2 o = abs(OFFSETS[i]);
+    return (o.x + o.y == 2) ? 0.0625 : 0.125;
+}
 
 // ================================
 // Helper Macros
@@ -92,7 +94,7 @@ void main()
         float planeDist = dot(sp - cp, cn);
         float nDiff = dot(cn - sn, cn - sn) * uInvStepWidth2;
 
-        float w = WEIGHTS[i] * exp(
+        float w = Weight(i) * exp(
             -nDiff * uNormalSharpness
             -planeDist * planeDist * uDepthSharpness
         );
diff --git a/shaders/prepare/ssao.frag b/shaders/prepare/ssao.frag
index 31220b1..12279fa 100644
--- a/shaders/prepare/ssao.frag
+++ b/shaders/prepare/ssao.frag
@@ -26,7 +26,8 @@
 // The 2x2 quad shares one stratified pattern: each pixel takes a quarter of the radii, and the
 // four +- pairs of a ring point in 8 even directions. The 3x3 blur averages the quad exactly.
 const int   PHASE_2X2[4]  = int[4](0, 2, 3, 1);
-const float PHASE_SPIN[4] = float[4](0.0, 0.5 * M_PI, 0.25 * M_PI, 0.75 * M_PI);
+// Local patch 67: not a float array, which the compiler of some Mali phones refuses (S0032)
+const vec4  PHASE_SPIN    = vec4(0.0, 0.5 * M_PI, 0.25 * M_PI, 0.75 * M_PI);
 
 // Rotation by PI / golden ratio: decorrelates direction from radius between rings
 const mat2 GOLDEN_ROT = mat2(-0.3623748, 0.9320324, -0.9320324, -0.3623748);
diff --git a/shaders/scene/geometry.frag b/shaders/scene/geometry.frag
index 6f8fb04..5731cc6 100644
--- a/shaders/scene/geometry.frag
+++ b/shaders/scene/geometry.frag
@@ -34,12 +34,22 @@ smooth in float vLinearDepth;
 // Out - Fragments
 // ================================
 
+// Local patch 67: WebGL 2 promises only 4 targets, and many Android phones have no more. There the
+// G-buffer is filled in two rounds by the same program, so that both have the same depths.
+#if defined(R3D_FOUR_TARGETS)
+layout(location = 0) out vec4 FragPart0;
+layout(location = 1) out vec4 FragPart1;
+layout(location = 2) out vec4 FragPart2;
+layout(location = 3) out vec4 FragPart3;
+uniform bool uSecondPart;
+#else
 layout(location = 0) out vec3  FragAlbedo;
 layout(location = 1) out vec2  FragNormal;
 layout(location = 2) out vec2  FragGeomNormal;
 layout(location = 3) out vec4  FragORM;
 layout(location = 4) out float FragDepth;
 layout(location = 5) out vec3  FragRadiance;
+#endif
 
 // ================================
 // Samplers & Uniforms
@@ -104,10 +114,24 @@ void main()
     // Flip for back facing triangles with double sided meshes
     if (!gl_FrontFacing) N = -N, gN = -gN;
 
+#if defined(R3D_FOUR_TARGETS)
+    if (uSecondPart)
+    {
+        FragPart0 = vec4(vLinearDepth, 0.0, 0.0, 1.0);
+        FragPart1 = vec4(EMISSION, 1.0);
+        FragPart2 = FragPart3 = vec4(0.0);
+        return;
+    }
+    FragPart0 = vec4(ALBEDO, 1.0);
+    FragPart1 = vec4(M_EncodeOctahedral(N), 0.0, 1.0);
+    FragPart2 = vec4(M_EncodeOctahedral(gN), 0.0, 1.0);
+    FragPart3 = vec4(OCCLUSION, ROUGHNESS, METALNESS, SPECULAR);
+#else
     FragAlbedo     = ALBEDO;
     FragNormal     = M_EncodeOctahedral(N);
     FragGeomNormal = M_EncodeOctahedral(gN);
     FragORM        = vec4(OCCLUSION, ROUGHNESS, METALNESS, SPECULAR);
     FragDepth      = vLinearDepth;
     FragRadiance   = EMISSION;
+#endif
 }
diff --git a/src/modules/r3d_shader.c b/src/modules/r3d_shader.c
index 46696de..c8dcb44 100644
--- a/src/modules/r3d_shader.c
+++ b/src/modules/r3d_shader.c
@@ -15,6 +15,7 @@
 #include "../common/r3d_helper.h"
 #include "../r3d_core_state.h"
 #include "./r3d_driver.h"   // r3d_driver_check_ext (local patch 38)
+#include "./r3d_target.h"   // r3d_target_max_count (local patch 67)
 
 // ========================================
 // SHADER CODE INCLUDES
@@ -249,14 +250,15 @@ static GLuint compile_shader(const char* source, GLenum shaderType)
     // Local patch 38: the shaders are written for "#version 330 core"; WebGL gets the ES
     // prelude (shaders/generic/es_prelude.glsl) in place of that line
     const char* body = strchr(source, '\n');
-    const char* sources[5] = {
+    const char* sources[6] = {
         ES_PRELUDE_GLSL,
         r3d_driver_check_ext("GL_EXT_depth_clamp") ? "" : "\n#define R3D_NO_DEPTH_CLAMP",
         r3d_driver_check_ext("GL_WEBGL_blend_func_extended") ? "\n#define R3D_DUAL_SOURCE" : "",
         hint_defines(),     // (local patch 44)
+        r3d_target_max_count() < 6 ? "\n#define R3D_FOUR_TARGETS" : "",    // (local patch 67)
         body ? body : ""
     };
-    glShaderSource(shader, 5, sources, NULL);
+    glShaderSource(shader, 6, sources, NULL);
 #else
     // Local patch 44: the hint defines go right after the #version line (it must come first).
     // Local patch 47: so does the fine-derivative extension (the sun shadow's quad mean needs
@@ -1052,6 +1054,7 @@ static bool load_scene_geometry(r3d_shader_custom_t* custom, bool prepass, bool
     GET_LOCATION(geometry, uMetalness);
     GET_LOCATION(geometry, uSpecular);
     GET_LOCATION(geometry, uDepthOnly);
+    GET_LOCATION(geometry, uSecondPart);
     GET_LOCATION(geometry, uFade);
 
     USE_SHADER(geometry);
diff --git a/src/modules/r3d_shader.h b/src/modules/r3d_shader.h
index d96a3c0..419707b 100644
--- a/src/modules/r3d_shader.h
+++ b/src/modules/r3d_shader.h
@@ -1008,6 +1008,7 @@ typedef struct {
   r3d_shader_uniform_float_t uMetalness;
   r3d_shader_uniform_float_t uSpecular;
   r3d_shader_uniform_int_t uDepthOnly;
+  r3d_shader_uniform_int_t uSecondPart;     //< (local patch 67: four targets)
   r3d_shader_uniform_vec2_t uFade;
 } r3d_shader_scene_geometry_t;
 
diff --git a/src/modules/r3d_target.c b/src/modules/r3d_target.c
index ab26c6b..0614700 100644
--- a/src/modules/r3d_target.c
+++ b/src/modules/r3d_target.c
@@ -431,6 +431,13 @@ r3d_target_t r3d_target_swap_scene(r3d_target_t scene)
 
 void r3d_target_bind_clear(const r3d_target_t* targets, int count, int level, bool depth)
 {
+    // Local patch 67: more targets than fit at once are cleared in groups
+    int most = r3d_target_max_count();
+    for (; count > most; targets += most, count -= most, depth = false)
+    {
+        r3d_target_bind_clear(targets, most, level, depth);
+    }
+
     r3d_target_bind_load(targets, count, level, depth);
 
     for (int i = 0; i < count; i++)
@@ -447,6 +454,23 @@ void r3d_target_bind_clear(const r3d_target_t* targets, int count, int level, bo
     }
 }
 
+int r3d_target_max_count(void)
+{
+    static GLint most = 0;
+#ifdef R3D_WEB
+    if (most == 0)
+    {
+        GLint buffers = 0, attachments = 0;
+        glGetIntegerv(GL_MAX_DRAW_BUFFERS, &buffers);
+        glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &attachments);
+        most = R3D_MAX(4, R3D_MIN(R3D_MIN(buffers, attachments), R3D_TARGET_MAX_ATTACHMENTS));
+    }
+#else
+    most = R3D_TARGET_MAX_ATTACHMENTS;
+#endif
+    return most;
+}
+
 void r3d_target_bind_load(const r3d_target_t* targets, int count, int level, bool depth)
 {
     R3D_ASSERT(count > 0 || depth);
diff --git a/src/modules/r3d_target.h b/src/modules/r3d_target.h
index 775723e..f64b524 100644
--- a/src/modules/r3d_target.h
+++ b/src/modules/r3d_target.h
@@ -232,6 +232,12 @@ void r3d_target_bind_clear(const r3d_target_t* targets, int count, int level, bo
  */
 void r3d_target_bind_load(const r3d_target_t* targets, int count, int level, bool depth);
 
+/*
+ * Local patch 67: how many targets can be drawn to at once. Desktop GL has at least 8, WebGL 2
+ * promises 4 and many phones have no more. A clear may name more than that, a load may not.
+ */
+int r3d_target_max_count(void);
+
 /*
  * Sets the viewport according to the specified level.
  */
diff --git a/src/r3d_draw.c b/src/r3d_draw.c
index c9841da..373fda8 100644
--- a/src/r3d_draw.c
+++ b/src/r3d_draw.c
@@ -1877,6 +1877,9 @@ bool geometry_call_prepassable(const r3d_render_call_t* call)
         && (stencil.ref & GEOMETRY_PREPASS_STENCIL_BIT) == 0;
 }
 
+// Local patch 67: true during the second round of the geometry pass, on devices with few targets
+static bool geometrySecondPart;
+
 void raster_geometry(const r3d_render_call_t* call, geometry_raster_mode_t mode)
 {
     R3D_ASSERT(call->type == R3D_RENDER_CALL_MESH); //< Paranoid assert, should be fine
@@ -2019,6 +2022,18 @@ void raster_geometry(const r3d_render_call_t* call, geometry_raster_mode_t mode)
         r3d_driver_set_depth_mask(GL_TRUE);
     }
 
+    /* --- Second round: only the fragments that the first one left visible (local patch 67) --- */
+
+    R3D_SHADER__SET_INT_IMPL(program, uSecondPart, geometrySecondPart);
+    if (geometrySecondPart)
+    {
+        r3d_driver_set_stencil_func(GL_ALWAYS, 0, 0xFF);
+        r3d_driver_set_stencil_op(GL_KEEP, GL_KEEP, GL_KEEP);
+        r3d_driver_set_stencil_mask(0x00);
+        r3d_driver_set_depth_func(GL_EQUAL);
+        r3d_driver_set_depth_mask(GL_FALSE);
+    }
+
     /* --- Rendering the object corresponding to the draw call --- */
 
     if (r3d_render_has_instances(group))
@@ -2629,7 +2644,10 @@ void pass_scene_geometry(void)
     r3d_driver_set_depth_mask(GL_TRUE);
     r3d_driver_set_stencil_mask(0xFF);
 
-    R3D_TARGET_BIND_LOAD(0, true, R3D_TARGET_GBUFFER);
+    // Local patch 67: with few targets the first round fills these four, a second one the other two
+    bool twoParts = r3d_target_max_count() < 6;
+    if (twoParts) R3D_TARGET_BIND_LOAD(0, true, R3D_TARGET_ALBEDO, R3D_TARGET_NORMAL, R3D_TARGET_GEOM_NORMAL, R3D_TARGET_ORM);
+    else R3D_TARGET_BIND_LOAD(0, true, R3D_TARGET_GBUFFER);
 
     #define COND (IS_MESH_VISIBLE_CAMERA(call->mesh.instance) && (!call->mesh.material.unlit))
 
@@ -2656,6 +2674,19 @@ void pass_scene_geometry(void)
         anyPrepassed |= prepassed;
     }
     geometry_flush();
+
+    if (twoParts)
+    {
+        geometrySecondPart = true;
+        R3D_TARGET_BIND_LOAD(0, true, R3D_TARGET_DEPTH, R3D_TARGET_RADIANCE);
+        R3D_RENDER_FOR_EACH(call, COND, &R3D.viewState.frustum, R3D_RENDER_LIST_OPAQUE_INST, R3D_RENDER_LIST_OPAQUE)
+        {
+            bool prepassed = R3D.depthPrepass && geometry_call_prepassable(call);
+            geometry_draw(call, prepassed ? GEOMETRY_RASTER_EQUAL : GEOMETRY_RASTER_FULL);
+        }
+        geometry_flush();
+        geometrySecondPart = false;
+    }
     #undef COND
 
     if (anyPrepassed)
diff --git a/src/r3d_instance.c b/src/r3d_instance.c
index b2ac8ef..87f0d7d 100644
--- a/src/r3d_instance.c
+++ b/src/r3d_instance.c
@@ -17,6 +17,16 @@
 #include "./modules/r3d_driver.h"
 #include "./common/r3d_helper.h"
 
+// Local patch 67: uploads happen every frame, and in a browser glGetError waits for the GPU (more than half of
+// a phone's frame). The browser writes GL errors to its console anyway
+#ifdef R3D_WEB
+#define UPLOAD_CLEAR_ERRORS() ((void)0)
+#define UPLOAD_CHECK_ERROR(msg) false
+#else
+#define UPLOAD_CLEAR_ERRORS() r3d_driver_clear_errors()
+#define UPLOAD_CHECK_ERROR(msg) r3d_driver_check_error(msg)
+#endif
+
 #ifdef R3D_WEB
 
 #include <webgl/webgl2.h>   // glGetBufferSubData
@@ -417,10 +427,10 @@ void R3D_UploadInstances(R3D_InstanceBuffer buffer, R3D_InstanceFlags flag,
         glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)totalSize, NULL, GL_DYNAMIC_DRAW);
     }
 
-    r3d_driver_clear_errors();
+    UPLOAD_CLEAR_ERRORS();
     glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)offsetBytes, (GLsizeiptr)uploadSize, data);
 
-    if (r3d_driver_check_error("UploadInstances -> glBufferSubData failed"))
+    if (UPLOAD_CHECK_ERROR("UploadInstances -> glBufferSubData failed"))
     {
         R3D_TRACELOG(LOG_WARNING, "UploadInstances -> failed to upload attribute data (%.2f MiB)", (double)uploadSize / (1024.0 * 1024.0));
     }
@@ -476,7 +486,7 @@ void* R3D_MapInstancesEx(R3D_InstanceBuffer buffer, R3D_InstanceFlags flag,
 
     glBindBuffer(GL_ARRAY_BUFFER, buffer.buffers[index]);
 
-    r3d_driver_clear_errors();
+    UPLOAD_CLEAR_ERRORS();
 #ifdef R3D_WEB
     void* ptr = web_map_buffer(buffer.buffers[index], offsetBytes, rangeSize, discard);
     R3D_UNUSED(mapFlags);
@@ -484,7 +494,7 @@ void* R3D_MapInstancesEx(R3D_InstanceBuffer buffer, R3D_InstanceFlags flag,
     void* ptr = glMapBufferRange(GL_ARRAY_BUFFER, offsetBytes, rangeSize, mapFlags);
 #endif
 
-    if (r3d_driver_check_error("MapInstancesEx -> glMapBufferRange failed") || ptr == NULL)
+    if (UPLOAD_CHECK_ERROR("MapInstancesEx -> glMapBufferRange failed") || ptr == NULL)
     {
         R3D_TRACELOG(LOG_WARNING, "MapInstancesEx -> failed to map GPU buffer (flag=0x%04x)", flag);
         ptr = NULL;
@@ -520,7 +530,7 @@ void R3D_UnmapInstances(R3D_InstanceBuffer buffer, R3D_InstanceFlags flags)
 
         glBindBuffer(GL_ARRAY_BUFFER, buffer.buffers[i]);
 
-        r3d_driver_clear_errors();
+        UPLOAD_CLEAR_ERRORS();
 #ifdef R3D_WEB
         if (!web_unmap_buffer(buffer.buffers[i]))
 #else
@@ -530,7 +540,7 @@ void R3D_UnmapInstances(R3D_InstanceBuffer buffer, R3D_InstanceFlags flags)
             R3D_TRACELOG(LOG_WARNING, "UnmapInstances -> GPU data may be corrupted (flag=0x%04x)", flag);
         }
 
-        r3d_driver_check_error("UnmapInstances -> glUnmapBuffer failed");
+        (void)UPLOAD_CHECK_ERROR("UnmapInstances -> glUnmapBuffer failed");
     }
 
     glBindBuffer(GL_ARRAY_BUFFER, 0);
```
