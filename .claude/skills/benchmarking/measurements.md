# Measurements and performance history

Measurement history and the reasoning behind the engine's caches and trade-off knobs. The rules that follow from it are in `.claude/skills/lighting-fog-shadows/r3d-pitfalls.md` and the `benchmarking` skill; this file holds the numbers, how they were measured and the ideas not taken. Numbers are for the default map unless noted, on the machine each section names (below). Run-to-run noise differs per machine (machine A swings ~10% between GPU clock states): compare rows of one session only.

## Machines

**Every number below belongs to the machine it was measured on.** Absolute frame times don't carry over to another GPU, CPU, driver, power mode or desktop: use them only to know what was tried and how large an effect was *relative to its own baseline*. Before comparing anything with these numbers, measure your own baseline on your machine. Each section names its machine (bench reports from 2026-10-08 to 2026-10-13 in `benchmark/` confirm machine A).

| Machine | Hardware | Sections |
|---|---|---|
| **A** | Laptop: NVIDIA GeForce RTX 4050 Laptop GPU, driver 615.71, AMD Ryzen 7 7435HS (CPU recorded 2026-10-24, same GPU and driver), CachyOS (Linux), picom compositor | everything up to 2026-10-13, editor UI font, CPU profile (2026-10-25), nsys geometry pass (2026-10-27), paint layer (2026-11-04), draws behind large boxes (2026-12-31) |
| **B** | NVIDIA GeForce GTX 1660 Ti, Intel i5-10400F (desktop) | box culling, collider BVH (2026-10-20), hysteria first test (2026-11-27), levels of detail and streaming (2026-12-24) |
| **C** | Laptop (plugged in): Intel HD Graphics 5500 (Broadwell GT2, integrated, unified memory), Mesa 25.0.7 (25.2.8 from 2026-11-05), Intel i5-5300U, Ubuntu 24.04 (Linux 6.8), 1366 × 768 display | integrated-GPU diagnosis (2026-10-26), GPU per program (2026-10-27), native resolution and volumetric fog (2026-11-05), voxel-test at low (2026-11-14) |
| **D** | Phone: realme RMX3710, Mali-G52 MC2 (draws in tiles), OpenGL ES 3.2, Android 15, 2400 x 1080 | Android export (2026-12-30), the web page as an app (2026-12-31) |

When you add a section, start it with the machine: the bench report's *Setup* table (GPU, driver, CPU, system, resolution), or a new row in this table.

## R3D build type (machine A)

Before 2026-10-10 R3D/raylib/assimp were built without a build type (no optimisation), like the original `~/Projects/r3d/build`. Measured with interleaved headless pairs (4 pairs, 2026-10-10), Release vs. unoptimised made **no measurable difference**: 4.952 vs. 4.969 ms average, CPU time per frame 0.500 vs. 0.517 ms, time inside `R3D_End()` 0.358 vs. 0.371 ms. The CPU side is dominated by GL driver calls, not R3D's own code, and the frame is GPU-bound (~4.4 of ~5.0 ms). Older reports (without an `R3D build` row) stay roughly comparable.

## Sun shadow (machine A)

**Where the shadow time goes** (8192/100, `--bench` averages of 3 runs, measured 2026-10-08 with temporary switches; reports in `benchmark/2026-10-08_1157*`–`1206*`; predates patches 2–4, 7–9):

| Part | Cost | Measured as |
|---|---:|---|
| Rendering the shadow map (every frame) | ~1.2 ms | every-frame vs. map frozen after the first frame |
| Sun's volumetric-fog march, mostly its shadow lookups | ~2.6 ms | default vs. `sun.fogEnergy = 0` |
| Everything shadow-related | ~3.5 ms | default vs. sun pushed without a shadow map |
| Size penalty 8192 vs 4096 | 1.7 ms (fog on), 1.0 ms (fog off) | so ~0.7 ms is the fog's lookups missing the texture cache on the bigger map |

The fog is the big one: `vfog_radiance.frag` runs at half resolution, up to `length / stepSize` = 120 steps per pixel, and each step does the full 8-tap PCF (`L_SampleShadowDir`), i.e. up to ~460 M shadow taps per frame. The lighting pass does only 8 taps per pixel (~0.2 ms).

**Fog cost vs. camera height (fixed 2026-10-10, R3D patch 2).** Frame time used to grow with camera height (Canyon 5.3 ms vs. Tower/Overview ~8–9 ms). Only volumetric fog scaled with height; with fog off, high views were faster. Cause: the fog shadow is faded by the pixel's depth, so on sky pixels and anything beyond `sun.range` it is weighted by exactly 0, yet those pixels marched the full fog length doing 8 taps per step. `vfog_radiance.frag` now skips the taps there; bit-identical output. Headless `--bench` average 7.35 → 5.87 ms (Tower 8.84 → 4.99 ms). Steep downward views from height (`--pos -52.22 61.62 39.53 --look 140.2 -39.6`) stay the most expensive: every ray hits ground 80–100 m away and marches the full length with lookups that are used. **Patch 3**: a 512² min/max depth map of the shadow map (16×16-texel tiles, rebuilt only when the shadow map is re-rendered, ~0.35 ms) lets the fog skip the 8 PCF taps wherever they must agree (fully lit or fully shadowed): that view 6.8 → 5.7 ms still. Trade-off: views with almost no shadowed fog (eye y 100) get +0.1–0.16 ms while spinning. Cheaper still but image-changing: one tap per step (visible grain in the hall shafts) or a larger `stepSize`. Since patch 4 the fade and the skip are keyed on distance from the eye (`fragDist`), not view depth. Side effect kept from upstream: fog in front of sky, or in front of geometry more than `range` from the eye, is never shadowed.

**Static sun shadow tiles (default since 2026-10-10, patch 7).** Image vs. the camera-fitted map: 326 pixels > 2/255 over 26 shots (16-bit depth rounding, max 15/255). The gain is mostly CPU: the per-frame coverage check (~0.4 ms) goes away, plus re-renders while moving (~1.2 ms + 0.35 ms min/max each). With the default map's tile home all 7 viewpoints and the verification shots fall into two cells, so in the play area each tile is drawn once per map load; far out, a new tile every ~90 m of travel.

**Camera-fitted shadow-map reuse (`--shadow-camera`, the default before the tiles).** R3D stores the light matrix with the cached map, so a reused map is always sampled consistently; R3D's fit radius depends only on range/fov/aspect and the centre is snapped to texels, so every fit lays the same world-space texel grid. `SunShadowNeedsUpdate()` replicates R3D's fit on the CPU and samples the view frustum out to `range` (48 depth slices × 33×17); it keeps the map only while R3D's fades from the cached map are within 1/255 of a fresh fit's at every sample. Cost ~0.1–0.4 ms CPU (0.43 ms in the bench spin).
- Re-renders: walking forward ~1 per 65 m, sideways ~1 per 2.5–4.5 m, a still camera never; the bench spin (0.6°/frame) ~21% of frames before patch 4, ~1 in 4200 after.
- R3D's fit is generous (the 159 m sphere sits 50 m ahead of the camera, covering everything within ~109 m in any direction); the check is deliberately strict anyway.
- Verified: static yaw sweeps pixel-identical to the old build; after 90 frames of turning/walking/strafing/flying, reuse matches every-frame rendering (≤ 0.005% of pixels > 2/255: 16-bit depth noise), while a frozen map differs on up to 21% of pixels (180 m flight).

**Shadow size / range** (`--bench`, 1920×1006, vsync off):

| Shadow setting | Texel | Frame time | FPS |
|---|---|---|---|
| 4096 / 140 m (old) | ~10.7 cm | 6.00 ms | 167 |
| 4096 / 100 m, re-rendered every frame | ~7.4 cm | 5.85 ms* | 171 |
| 6144 / 100 m, re-rendered every frame | ~4.9 cm | 7.27 ms | 138 |
| 8192 / 100 m, re-rendered every frame (`--shadow-always`) | ~3.7 cm | 7.55 ms* | 132 |
| 8192 / 100 m, reused | ~3.7 cm | 6.62 ms* | 151 |

\* 2026-10-08 runs (`benchmark/2026-10-08_1224*`–`1226*`); the older rows were measured on a day the GPU ran ~5% slower. The cost tracks map size, not range. 6144/100 is the recommended fallback for weaker GPUs.

**Not applied: larger fog `stepSize`.** Screening (`--bench-frames 150`): 0.75 → 1.0 saves ~0.38 ms, → 1.25 ~0.69 ms. Stills look the same, but 2–5% of hall pixels change by up to ~25/255 (the march noise pattern), and thin shafts may alias differently in motion.

**R3D-side proposals** (library changes, not made):
0. *Done locally since:* patch 9 hoists the per-step constants of the directional march out of the loop and uses a closed form for rays with no shadow weighting (fog march 0.84 → 0.43 ms; 8 pixels > 2/255 over 26 shots); patch 8 optionally replaces the march's shadow lookups with a baked 3D sun-visibility texture (`--fog-cache`).
1. *Fog shadow lookups* (`shaders/deferred/vfog_radiance.frag`, `LIGHT_DIR` case): one hardware-PCF tap per step instead of the 8-tap Vogel disk; jitter + bilateral upsample already blur it. Up to ~8× fewer taps.
2. *Cascaded shadow maps* for directional lights (`light_dir_view_proj` / `light_dir_push` in `src/modules/r3d_light.c`, `L_SampleShadowDir` in `shaders/include/wrap/light.glsl`): 2–3 × 2048–4096 cascades give finer texels near the camera at a fraction of the fill and cache cost.
3. *Rotation-stable fit:* centre the fit on the camera position so turning on the spot never invalidates a cached map.

## Caching results (2026-10-10, machine A)

Default map, headless `--bench`, 1920×1006, interleaved, 3 runs per row unless noted (reports `benchmark/2026-10-10_1742*`–`1748*`). "Original" = before the map designer work (patches 1–3); "p3base" = Release R3D + profiler + patch 4, before caching.

| Build / flags | Camera | ms / frame | FPS | mean 1% low | GPU | CPU |
|---|---|---:|---:|---:|---:|---:|
| original | spinning | 4.60 | 217 | 144 | – | – |
| p3base | spinning | 4.54 | 220 | 175 | 3.72 | 0.77 |
| final default | spinning | 3.35 | 299 | 211 | 2.94 | 0.36 |
| final `--fog-cache 0.5 2` | spinning | 3.15 | 317 | 249 | 2.75 | 0.36 |
| final `--ao off --bloom off` (1 run) | spinning | 2.25 | 444 | 348 | 1.96 | 0.25 |
| p3base | still | 5.03 | 199 | 163 | 4.20 | 0.77 |
| final default | still | 3.70 | 271 | 216 | 3.29 | 0.36 |
| final, reused frame (`--frame-reuse`, 1 run) | still | 0.17 | ~5900 | – | – | – |

Where the gain comes from: depth pre-pass + streak-fbm skip (geometry pass 0.98 → 0.55 ms spinning, 1.30 → 0.66 ms still), patch 9 (fog march 0.77 → 0.42 ms spinning), static shadow tiles (CPU 0.77 → 0.36 ms).

## Pass trimming and the window (2026-10-11, machine A)

Headless `--bench`, 4 interleaved full pairs per row (notes "P final A/B (round 2)"); per-pass GPU ms averaged over all views.

| | main 4455608 spinning | now spinning | main still | now still |
|---|---:|---:|---:|---:|
| frame | 3.73 | 3.45 (−7.6%) | 4.45 | 4.09 |
| GPU total | 3.19 | 3.03 | 3.78 | 3.58 |
| CPU until finish | 0.45 | 0.33 | 0.54 | 0.38 |
| depth pyramid (+ normal/radiance downsample) | 0.164 | 0.063 | 0.183 | 0.063 |
| bloom | 0.190 | 0.145 | 0.210 | 0.146 |
| FXAA + final blit | 0.175 | 0.106 | 0.231 | 0.118 |

All of it is R3D patch 10 (pyramid only as deep as something reads it, bloom composite folded into tonemapping, FXAA writing the final target): bit-identical over 27 shots and the models test map. The honest still gain is ~−0.15 ms.

*The visible window* (`--bench-window`, 3 interleaved triples): plain headless 3.50 ms, single-sampled window 3.78, 4× MSAA window 3.94. The window's own cost is ~0.45 ms in serial terms: 4× MSAA ~0.15 ms GPU (now off by default, `--window-msaa`), HUD text + overlay + pick ~0.15 ms CPU (~1500 glyph quads), and the resolve. ~200 fps visible vs. ~300 headless is explained outside monolith: the desktop runs **picom** (glx backend, `vsync = true`, `use-damage = false`, dual-kawase blur), so every frame is also composited on the same GPU. A fullscreen window is unredirected (no compositor cost, but then the driver's vsync caps at 144 Hz unless `__GL_SYNC_TO_VBLANK=0`). Not measured with visible windows.

## Trade-off knobs (machine A)

Headless frame ms vs. the default (3 interleaved full runs each, default 3.59 ms); images: before/after sheets of views 1/2/3/5 + steep.

| Knob | What it does | Frame | Visual cost (5 views) |
|---|---|---:|---|
| `--render-scale 0.75` | R3D at 75% of the output size, bicubic upscale | 2.19 (−39%) | softer edges and concrete grain; 3.8% of pixels > 2/255, mean ±0 |
| `--render-scale 0.5` | 50%, bicubic | 1.62 (−55%) | visibly soft, aliasing on thin slits; 6.3% |
| `--ao baked` (0.5, 0.6; patch 11) | SSAO + SSIL off, baked distance-field AO (32 MB, ~60 ms bake) | 2.62 (−27%) | crisper contact darkening at wall feet, also from off-screen geometry, stable when turning; faint SSIL bounce gone; 11.7%, mean −0.7/255 |
| `--ao off` | SSAO + SSIL off | ~2.6 (screening) | soft wall-foot darkening gone; 3.5%, mean +0.4 |
| `--fog-cache 0.5 2 --fx vfog.step=1.5` | baked fog sun visibility + double step | 3.02 (−16%) | shaft edges ~0.5 m softer; 0.2% |
| `--bloom off` | no bloom, exposure ×1.19 | 3.35 (−6%) | faint halo at bright openings gone; 6.4% (±1–3/255), mean −0.1 |

`--ao` modes (2026-10-10, spinning): `ssao` −0.62, `lite` −0.67, `off` −0.93 ms per frame. `--fog-cache 0.5 2` alone: 290×202×510 voxels, 28.5 MB, 17–55 ms bake, −0.2 ms per frame, 0.5% of pixels change by > 2/255 (max 20).

Ideas not done: the concrete shader costs ~0.3 ms of the 0.58 ms geometry pass (a distance LOD for its grain would change the image); SSIL's three half-res denoise passes and SSAO's one compute the same geometric weights (fusable, ~0.05 ms); a quarter-resolution fog march (R3D change) would save ~0.3 ms on top of the fog cache.

## Quality presets (2026-10-11, machine A)

Headless `--bench`, 1920×1006, spinning, 3 interleaved rounds: ultra 3.17 ms, high 2.07, medium 1.32, low 0.77.

Single-knob costs behind the settings panel (default 3.59 ms in that session): render scale 0.75 −39% / 0.5 −55%; shadow map 8192 = 3.7 cm texels, 256 MB VRAM, 4096 = 7.4 cm, 64 MB; AO baked −27%, off ~−0.9 ms; fog cache 0.5 m + step ×2 −16%; bloom off −6%; window MSAA ~0.1 ms.

## Shadowed undersides (machine A; `r3d-pitfalls.md` §5)

Measured with `--off` on the default map (2026-10-10). Before the ambient-only sky, with the sun off (`--off 6`) soffits and the hall ceiling were exactly (0,0,0), and warm volumetric in-scatter on them came out maroon, e.g. (19,0,0), after AgX, contrast and 0.8 saturation. SSAO and SSIL each changed whole-frame mean brightness by < 0.5/255 in every test view. SSIL ≈ 0.5 ms and SSAO ≈ 0.2 ms GPU; net, SSIL darkens (its own 5 m AO term outweighs its bounce). With both off the largest change in the 26 verification shots is the darkening band along wall feet in close shaded views (view 1: up to +37/255 in that band, +1.35/255 mean); views 2/3/5 and the steep view < 0.5/255 mean.

After the fix: fully sunlit 0.25-albedo ground would be ~0.12 linear (albedo · sun 2.0 · cos 39° / π); 0.19 was picked by eye. Shadowed undersides at ~10–25% of sunlit faces in linear terms (hall ceiling (0,0,0) → (47,43,37), facade soffit (38,26,6) → (64,56,45), sunlit pillar unchanged at (149,141,130)).

## Camera turning (R3D patch 4, machine A)

View depth is distance · cos of the angle off-axis, only 0.57 · distance at a 16:9 corner, so terms keyed on it changed when the camera only turned: the hall's far opening glowed in the screen centre and dimmed at the edge, distance fog thinned toward the edges. Measurements in the MR3D commits.

## Box culling and hidden faces (2026-10-20, machine B)

The default map had grown to 46,322 boxes (555,864 triangles, 85 materials). R3D never culls an instanced draw outside a cluster, so all of it was vertex-processed every frame, twice with the depth pre-pass. Headless `--bench`, 1920×1006, spinning, 600 frames, the map snapshot of that day: the geometry pass was 70% of GPU time at `low` (1.66 of 2.38 ms), and `--off 12345` on top of `low` gained nothing.

- **Clusters** (one per 32 m cell and material, models 128 m; 307 box draws): low 4.41 → 3.44 ms, ultra 10.51 → 9.56 ms (3 interleaved pairs). Models at 32 m cells made pine_forest 25% slower (513 draws for 719 instances); at 128 m (93 draws) it is within noise.
- **Hidden faces** (opaque boxes as one mesh per cluster without the faces covered by other opaque boxes: 70,754 faces, 414,356 triangles drawn): vs. clusters alone low 2.73 → 2.56 ms, ultra 7.70 → 7.53 ms (3 interleaved triples). Requiring 0.25 m of cover (`HIDE_MIN_COVER`): 2.69 / 7.59 ms. Load +~110 ms, ~32 MB of vertex/index data.
- **Both vs. before** (same session, 3 pairs): low 3.28 → 2.61 ms (305 → 383 fps), ultra 8.39 → 7.62 ms; pine_forest low 1.09 → 1.11 ms.

Session-to-session swings were large (the clusters-alone low run measured 3.44 in one session and 2.73 in the next): compare only rows of one session. Not done: merging coplanar faces into larger quads (UV and T-junction risk), a larger near plane.

## CPU: collider BVH (2026-10-20, machine B)

Profiled with `perf record --call-graph lbr` (Intel only; on AMD + NVIDIA the recipe is the `benchmarking` skill's "CPU profiling", DWARF stacks) and `__GL_YIELD=USLEEP` (so `glFinish`'s spin-wait in headless benches doesn't pose as work). On the default map the crosshair pick (`DesignerPickCamera` → linear `PickBoxes` over 46,322 boxes) was ~21% of the CPU samples, ~0.57 ms per frame in spectator mode; walking (`player.c` `Overlap`, 3–5 linear scans per frame) and `MS_Raycast` / `MS_Collides` had the same shape.

A BVH over the published colliders (built at load, leaves of ≤ 4, also for noGpu loads) now serves `MS_Raycast`, `MS_Collides` and the new `MS_FirstCollision`; the designer's pick and the player go through them. Results are bit-identical to the linear scans (in-process self-test, 700k random/axis-aligned/corner rays and touching/apart boxes over the three test maps: 0 mismatches). A ray: 383 → 2.3 µs. Headless bench, 3 interleaved pairs: low 2.71 → 2.20 ms (CPU until finish 1.07 → 0.57 ms), ultra 8.52 → 7.87 ms. After it, `R3D_End` (draw submission, ~0.34 ms of it the geometry pass) is the largest CPU item.

## Run-to-run noise: GPU clock states (2026-10, machine A)

Headless `--bench` runs on machine A (a laptop GPU) flip between two speed levels about 10% apart (e.g. Canyon 4.8 vs. 5.4 ms) depending on the GPU's clock state, far more than the 1-2% noise measured earlier between runs in one state. In 2026-10 one 3x full A/B made Canyon look 8% slower; 6 tightly interleaved short pairs showed it wasn't. Hence the rule in the `benchmarking` skill: compare paired differences of interleaved A/B runs, never single runs.

## Editor UI font and overlay (2026-10-25, machine A)

Outfit embedded font + restyled overlay (`src/ui.c`) against the build before it (HEAD `2cedea8`), default map, `--bench-window 4` (the bench draws the spectator HUD and overlay like the window). Driver 615.71.09.
- **Whole frames are too noisy for this:** 11 interleaved full pairs of `--bench-still --frame-reuse --bench-window 4` swung 0.66–1.98 ms *within one binary* (clock states), paired differences −36% … +49%. Useless for a UI costing tens of microseconds.
- **Timing the UI block itself** (an instrumented scratch build: `glFinish` + `GetTime` before the HUD/overlay block and after `EndTextureMode`, averaged over the bench frames; never committed) is stable to ~1%: base 0.213–0.230 ms per frame.
  - First version, raylib's `DrawRectangleRounded` / `DrawRectangleRoundedLinesEx` for panels, pills and ~60 key caps: **0.36 ms (+0.14)**. Switches: plain rectangles 0.229, no text 0.25, no backdrops 0.338 → the rounded shapes were the cost (dozens of triangles each, draw-mode switches in the batch).
  - Rounded shapes as nine-slices from atlas discs / rings: 0.266 ms (+0.05); without the key-cap boxes 0.207 → the caps (~15 quads each) were the rest.
  - Key caps baked per line size into the atlas, drawn as 3-slices: **0.220 vs 0.216 ms reused (+0.004), 0.247 vs 0.235 ms spinning (+0.011)**, 4 interleaved pairs each; whole frames 0.611 → 0.613 ms and 5.31 → 5.33 ms (+0.3%).
- Final full runs (600 frames, uninstrumented), interleaved: still + reuse 4 pairs −0.5 / +3.5 / +6.3 / +0.8% (median +2.2%), spinning 3 pairs −2.5 / +1.2 / +5.8% — within the clock-state noise.

## Editor UI restyle (2026-11-05, machine A)

The restyle after notfound404.dev (`docs/ui-design.md`: translucent panels with a baked halo, Pixelify titles, status marks, flat key caps) against HEAD `113f06a`. Machine A: NVIDIA GeForce RTX 4050 Laptop GPU, driver 615.71.09, AMD Ryzen 7 7435HS, Linux 7.2.5-1-cachyos. Default map, `--bench --headless --bench-still --frame-reuse --bench-window 4 --bench-frames 150`, `__GL_SYNC_TO_VBLANK=0`.
- **The UI block itself** (instrumented scratch builds as above: `rlDrawRenderBatchActive` + `glFinish` + `GetTime` around the HUD / overlay block, never committed), 4 interleaved pairs: base 0.1405 / 0.1417 / 0.1419 / 0.1386 ms, restyle 0.1509 / 0.1257 / 0.1247 / 0.1343 ms per frame; means 0.141 vs. 0.134 ms (−5 %, within the noise). The spectator HUD only: the bench opens no panel.
- **Atlas:** 1024 × 808 → 1024 × 1047 gray-alpha (1.65 → 2.14 MB), from the Pixelify face (one size, ×3) and the 43 × 43 halo sprite.
- Plain `--bench --headless` full runs not made: the batching is unchanged (one texture, text and shapes in one batch) and plain shots draw no UI.

## CPU profile: frames and map loads (2026-10-25, machine A)

Measuring only; nothing below is implemented. Method: the `benchmarking` skill, "CPU profiling" (`./build.sh profile`, `tools/profile.sh`). Setup: NVIDIA GeForce RTX 4050 Laptop GPU, driver 615.71.09, AMD Ryzen 7 7435HS, Linux 7.2.5-1-cachyos, 1920 × 1006 headless, ultra; perf 7.2.11, `cycles:u` every 5,692,478 cycles (`perf_event_max_sample_rate` was 2000, lowered by the kernel itself), `--call-graph dwarf,16384`, `__GL_YIELD=USLEEP`, no throttle events in any run used here. Data in `benchmark/profile/2026-10-25_round3/` (frames, 2 runs per configuration of 2400 frames per view, still 6000) and `_round2/` (loads, 5 runs per map); `_round1/` was throttled and is not used.

**The profile build** is representative: against Release, 26 shots (both maps: every viewpoint, a 6-yaw sweep, a `--reload-test`) pixel-identical, `--dump-boxes` and `--dump-scene` identical, frame time −1.1 / −0.7 / −1.3% and CPU until finish −4.1 / −5.0 / +1.9% (3 interleaved short pairs). perf itself (3 interleaved short pairs, profile build alone vs. under `profile.sh`): CPU until finish +0.3 / +0.1 / +1.3%, frame time −0.2 / −0.3 / −0.1%.

**Cross-checks.** Each frame profile is scaled to its own report's *CPU until finish*; `R3D_End`'s share of the frame's samples then matches *CPU in R3D_End* ÷ *CPU until finish*: default map spinning 84.7 / 86.0% vs. 84.1 / 85.2%, HUD 64.8 / 62.9% vs. 62.1 / 63.6%, pine_forest spinning 78.6 / 78.6% vs. 77.2 / 78.2%, HUD 49.9 / 49.6% vs. 50.2 / 49.6%. The two runs of a configuration have the same top 6–7 self symbols (neighbours less than 0.3 points apart swap places), and ranks 8–15 are within 0.2–0.4 points of each other (HUD: the same top 10). Every driver sample has a monolith caller in its stack (100.0%: DWARF unwinds through the driver).

### Frames

Spinning, default map: *CPU until finish* 0.92 ms (0.99 / 0.84 in the two runs: CPU clock state), GPU 4.6 ms. Of the frame loop's samples 35–38% are work, 4% the driver polling the clock in `glFinish`, 57–59% the `glFinish` sleep. Self time by DSO: NVIDIA `libnvidia-glcore` 75%, monolith (with R3D, raylib) 17%, libc 5% (qsort, list growth, the driver's memcpy), libm 1.4%, GL dispatch / GLX / X11 ~2%. The frame's CPU time is GL calls, not R3D's own code.

| ms per frame (spinning) | default map | pine_forest |
|---|---:|---:|
| *CPU until finish* | 0.92 | 0.59 |
| `R3D_End` (draw submission) | 0.78 | 0.47 |
| · `pass_scene_geometry` → `raster_geometry` | 0.34 → 0.31 | 0.10 → 0.08 |
| · · driver in the instanced draw call (`r3d_draw.c:1709`) | 0.164 | 0.023 |
| · · `glUseProgram` (`:1611`), model matrix uniform (`:1619`) | 0.035, 0.019 | –, 0.003 |
| · `glBindFramebuffer` (`r3d_target.c:397`, every pass) | 0.134 | 0.130 |
| · `glClearBuffer*` (`r3d_target.c:381`) | 0.030 | 0.027 |
| · bloom, lights, vol. fog, SSIL, SSAO, forward | 0.060, 0.055, 0.030, 0.032, 0.028, 0.021 | 0.062, 0.024, 0.034, 0.032, 0.026, 0.006 |
| · draw-call sort (`r3d_render_sort_list` + `qsort_r`) | 0.037 | 0.013 |
| `MS_DrawGeometry`, `MS_PushLights` | 0.034, 0.019 | 0.023, 0.004 |
| `EndDrawing` (the hidden window's swap) | 0.035 | 0.031 |
| `ClearBackground` (`main.c:1673`) | ~0.011 | 0.020 |
| crosshair pick (`DesignerPickCamera` → `MS_Raycast`) | 0.005 | 0.028 |

- **Spectator HUD and overlay** (`--bench-window 4`): +0.36 ms (default map, 1.28 vs. 0.92) and +0.29 ms (pine_forest). The key-hint lines (`ui.c` `Hints`) 0.115 / 0.119 ms, `DesignerDrawHud` 0.077 / 0.089 of which `MS_LineText` 0.046 / 0.015 (it walks the map text from the start to the hovered line, every frame), raylib's `GetGlyphIndex` (a linear search over the atlas glyphs per character) 0.041 / 0.055, `rlVertex3f` (the text and quad vertices) 0.066 / 0.087, the window stand-in's resolve 0.034 / 0.030.
- **Still camera with frame reuse:** 0.18–0.22 ms per frame including `glFinish`; the work is ~180–210 thousand cycles (~0.05 ms): the hidden window's swap ~70k, the cached-frame blit 30k, `BeginTextureMode` 20k, `ClearBackground` 15k, the crosshair pick 6k (default map) and 50k (pine_forest: 24% of a reused frame, the models' triangle BVH; the camera hasn't moved).
- The frame is GPU-bound at ultra (4.6 ms GPU vs. 0.9 ms CPU): a CPU saving here shortens CPU time and power; it shows in frame time only partly in the headless bench (`glFinish` per frame) and where the GPU is faster (lower presets, another GPU).

### Map load and hot reload

Wall times from an instrumented scratch build (`GetTime`/`getrusage` around the steps; median of 3), shares from perf (5 runs merged, user cycles: ~4.2 GHz for the CPU-bound steps). Wall ≈ process CPU time for every step: the load never waits.

| ms | default map: load | reload | pine_forest: load | reload |
|---|---:|---:|---:|---:|
| `MS_Load` / `MS_Reload` | 418 | 383 | 84 | 63 |
| parse | 26 | 24 | 2.3 | 2.2 |
| surface shaders (88 loads of 17 files) | 186 | 186 | – | – |
| textures | 83 | 59 | 35 | 27 |
| hidden faces (`FindHiddenFaces`) | 56 | 55 | – | – |
| box meshes (rest of `UploadBoxes`) | 40 | 38 | 1 | 0.1 |
| model files (assimp) | – | – | 37 | 28 |
| collider BVH | 8.1 | 8.0 | 0.1 | 0.1 |
| watch + hash, entities, sky + ambient, free old map | 11.5 | 8.4 | 5.3 | 4.4 |
| first frame after it (a normal frame: ~4.5 ms; pine_forest's reload: the frame after that) | 111 | 96 | 18 | 19 |

- **A hot reload of the default map is ~480 ms** (383 + ~92 in the first frame). By perf's user cycles (1.445 Gc ≈ 344 ms per reload; the rest is kernel time): surface shaders 53%, hidden faces 16%, textures 13%, parse 7%, box meshes 7%, BVH 2.4%. Kernel time (`getrusage`): textures 36% of their time, `UploadBoxes` 19%, shaders 7%.
- **Surface shaders:** every material with a shader compiles its own copy, 88 compiles of 17 files per load, the same again on reload (R3D keeps no compiled programs). The first frame after a load then compiles the variants the frame needs (~60 ms: `load_shader` / `link_shader` under `R3D_End`) and pays the driver's first-draw work in the draw call (~30 ms). That is with NVIDIA's shader disk cache; **without it** (`__GL_SHADER_DISK_CACHE=0`, as after a driver update) the shaders take 10.0 s per load and reload and the first frame 7.9 / 7.2 s: a reload ~17 s (pine_forest: first frame 553 ms).
- **Hidden faces + box meshes** (93 ms): `FindHiddenFaces`' own loops 35%, sorting the grid entries (`qsort`) 15%, `FaceHidden` and its cover tests 16%, the mesh uploads (`R3D_LoadMesh` → driver) 18%.
- **Cold start** (to the end of the first frame: 744 ms default map, 263 ms pine_forest): 45 ms before `InitWindow` (the hint-reading peek load parses the whole map), `InitWindow` 130–210 ms (GLX context, driver), `R3D_Init` 0.6 ms, then the load and the first frame.
- **Optional caches:** the AO volume (`--ao-volume 0.5 0.6`) bakes in 141 ms at load and 125 ms at reload (perf: ~0.51 Gc per bake); the fog sun-visibility bake (`--fog-cache 0.5 2`) adds ~21 ms to the first frame's `R3D_End` (GPU work behind a `glFinish`). The sun's shadow tile is rendered in the first frame.
- **`--shot` PNGs:** `ExportImage` → `stbi_write_png` takes ~200 ms of CPU for 1600 × 900 (85% in stb's zlib); every verification shot and every image of a request bundle pays it.

### Candidates (as measured before the optimisation round; results in the next section)

Ordered by expected gain ÷ risk. Load items are what the developer waits on at every hot reload; frame items save CPU time, not frame time, on this machine at ultra.

| # | Candidate | Measured | Expected gain | Risk |
|---|---|---|---|---|
| 1 | One compiled surface shader per file, the other materials as `R3D_LoadSurfaceShaderAlias` (own uniforms, shared program and lazily compiled variants) | 186 ms per load and reload + ~60 ms in the first frame; 88 compiles of 17 files | ~−150 ms per load / reload and ~−45 ms first frame: reload ~480 → ~280 ms; without the disk cache ~17 s → ~3.5 s | low–medium: runtime only; aliases must be unloaded before their original; verify draw order (sort keys) stays pixel-identical |
| 2 | Line-start index for `MS_LineText` (built with the text) | 0.046 ms per HUD frame (default map; grows with the file, up to 4 MB) | −0.045 ms per HUD frame, also on reused frames | low |
| 3 | Glyph table for the editor's text (`src/ui.c`), instead of raylib's linear `GetGlyphIndex` | 0.041 / 0.055 ms per HUD frame | ~−0.04 ms per HUD frame | low (same quads, pixel-identical) |
| 4 | Faster PNG writing for shots and bundles (stb's compression level) | ~200 ms per 1600 × 900 image | ~−100 ms per image (not measured) | low (same pixels, other bytes) |
| 5 | Keep compiled shaders and uploaded textures across a reload when their file is unchanged | after 1: ~36 ms shaders + 59 ms textures per reload (pine_forest: 27 ms textures) | ~−90 ms per reload (pine_forest ~−27) | medium: ownership across the swap; keyed on file content like the watch list, so every changed file still reloads |
| 6 | Hidden faces in parallel over cells (8 cores), without the grid sort | 93 ms per load with the box meshes | ~−50…−70 ms per load | medium: the result must stay identical (box dumps, shots); threads in the runtime |
| 7 | Fewer framebuffer switches in R3D (one FBO per target set; NVIDIA validates on bind) | `glBindFramebuffer` 0.13 ms + clears 0.03 ms per frame (15–22% of frame CPU) | ~−0.05…−0.1 ms per frame | medium: R3D patch across many passes |
| 8 | Leaner geometry submission: pre-pass draws without material uniforms and textures, pre-pass sorted by program | `raster_geometry` 0.31 ms (draw call 0.16, program switches 0.035) | ~−0.05…−0.1 ms per frame | medium: R3D patch; the pre-pass and its stencil tie-break (patch 6) must hold |
| 9 | Cache the draw-call sort keys between frames | 0.037 ms per frame | ~−0.02 ms | low–medium (R3D) |
| 10 | Skip the crosshair pick while camera and `scene->version` are unchanged | pine_forest 0.012 ms per reused frame (24% of it), 0.028 ms spinning | tiny; power on still frames | low |
| 11 | No peek parse before `InitWindow` (read only the hints) | ~25 ms at cold start only | small | low–medium |

Not covered: kernel and driver-kernel time (`perf_event_paranoid` 2; a spinning headless bench spends 2.6% of its CPU time in the kernel, 0.24 of 9.2 s), and the windowed present path (the bench's window stand-in only).

## CPU optimisations: loads, editor frames, R3D submission (2026-10-25, machine A)

The candidates above, implemented and measured one by one. Setup as in the section above (RTX 4050 Laptop, driver 615.71.09, Ryzen 7 7435HS, Linux 7.2.5-1-cachyos, 1920 × 1006 headless, ultra). Base: the tree before the round plus the load-timing log (that log changes no image or dump). Every kept change: the 90-file shot set (every viewpoint of `maps/monolith`, `maps/pine_forest`, `tests/models`; yaw sweeps 0–300 at heights 1.6 / 30 / 60; `--reload-test` of each map and both ways between the maps; `--off 16`; the steep view; picks; box, scene and entity dumps) 0 differ against the base, `--shot-hud` shots (selection, regions, prompt box with non-Latin text, settings panel, edit mode) 0 differ, both builds and the examples without warnings, leak check OK. Loads: the runtime's load log, median of 5 `--shot --view 1 --reload-test <same map>` runs per binary interleaved (no disk cache: 3). Frames: `--bench --headless` full runs in interleaved sets, *CPU until finish* (CPU in the frame before its `glFinish`).

**Load log** (new, permanent): `monolith_scene: load|reload <ms>: parse, models, collider BVH, surface shaders (n compiled), textures (n), hidden faces, box meshes, rest` per load with the GPU, and `first frames after the load a + b ms` (the two frames after it, each from one `MS_PushLights` to the next: they compile the shader variants; pine_forest's reload compiles in the second).

| ms, median | default map before | after | pine_forest before | after |
|---|---:|---:|---:|---:|
| load | 418.5 | 222.5 | 85.6 | 87.6 |
| reload | 387.8 | 198.2 | 63.2 | 64.0 |
| · surface shaders (reload) | 191.4 (88 compiled) | 41.3 (17 compiled) | – | – |
| · hidden faces (reload) | 55.2 | 14.3 | – | – |
| first frames after the load | 115.2 + 2.1 | 42.0 + 0.8 | 17.4 + 4.1 | 19.1 + 1.6 |
| first frames after the reload | 100.9 + 4.4 | 25.9 + 9.0 | 0.9 + 20.3 | 0.8 + 20.3 |
| **reload + its first frames** | **493** | **233 (−53 %)** | 84 | 85 |
| no shader disk cache: reload | 10 314 | 2 793 | 64.0 | 64.1 |
| no shader disk cache: first frames after the reload | 7 365 | 1 882 | 18.9 | 18.9 |
| **no disk cache: reload + first frames** | **17.7 s** | **4.7 s (−74 %)** | | |

| ms per frame, interleaved full runs | before | after | change |
|---|---:|---:|---:|
| default map spinning, *CPU until finish* (4 pairs) | 0.699 | 0.561 | −0.138 (−20 %) |
| · *CPU in R3D_End* | 0.591 | 0.454 | −0.137 (−23 %) |
| · frame time (GPU-bound) | 5.303 | 5.165 | −0.138 (−2.6 %) |
| default map, HUD + overlay (`--bench-window 4`, 3 pairs, before the sort cache was dropped) | 1.026 | 0.734 | −0.293 (−29 %) |
| pine_forest spinning (3 + 3 pairs) | 0.440 | ~0.43–0.45 | within noise (±0.02) |
| pine_forest still with frame reuse and HUD, frame time (3 pairs) | 0.673 | 0.589 | −0.085 (−13 %) |

What each change brought, and the decision:
1. **One compiled surface shader per file, aliases per material** (runtime): kept. Reload shaders 191 → 41 ms, first frames −75 ms, without the disk cache −13 s per reload cycle. Unexpected frame gain: the aliases share one GL program per file, so R3D skips the program switches between materials of one shader and the driver's per-draw work drops: spinning *CPU until finish* −0.116 ms (−17 %, 3 pairs: −0.108 / −0.109 / −0.132) with all the runtime and editor changes but no R3D patch; in the profile the geometry pass 0.194 → 0.077 ms per frame (driver time in the draw path 0.148 → ~0.05, with patch 20). Draw order unchanged (aliases are created in material order; the sort key is the creation serial).
6. **Hidden faces on threads, a hash instead of the sorted grid** (runtime, pthreads, up to 8 threads in chunks of 512 boxes): kept. 55 → 13–14 ms per load; the hidden-face masks are bit-identical (FNV hash and count of the masks compared on all three maps; 79 108 faces on the default map).
2. **Line-start index for `MS_LineText`** (editor block): kept. HUD profile: `MS_LineText` 0.037 ms per frame → not visible; `DesignerDrawHud` 0.061 → 0.022 ms.
3. **Glyph table in `ui.c`** (raylib's `DrawTextEx` / `MeasureTextEx` layout with a table instead of `GetGlyphIndex`): kept. HUD profile: `GetGlyphIndex` gone (pine_forest still frame: 197 of 1 402 kcycles), the key-hint lines 0.100 → 0.060 ms, text drawing 0.078 → 0.057 ms.
4. **PNG writing:** kept as a new writer (`src/png.c`: zlib level 1 on Sub-filtered rows, assimp's zlib), not stb's level. stb's knobs (level 5–8, a forced filter) gave at best 200 → 140 ms for 1600 × 900; zlib level 1 + Sub: ExportImage 178 / 176 / 155 ms → 48 / 44 / 39 ms on three 1600 × 900 images (300 × 200 crop: 7.5 → 2.0 ms), files ~20 % smaller (1.99 → 1.58 MB); decoded pixels identical (shots and every bundle image). raylib's own `CompressData` (sdefl) was slower than stb (173 ms unfiltered, 1.3 s Sub).
10. **Crosshair pick skipped while camera and scene are unchanged** (`DesignerPickCamera`): kept. pine_forest still frame: `MS_RaycastModel` gone from the profile; `--pick` output identical.
9. **Draw-call sort cached between frames** (R3D): **dropped.** The profile showed the `qsort` gone but the key fill staying (−0.01 ms per frame); benches: +0.006 ms (pairs −0.022 / +0.010 / +0.030), not measurable. Below the ~0.02 ms bar for an R3D patch: a memo with its own invariant isn't worth it.
7. **Fewer framebuffer binds and clears** (R3D patch 19): kept, −0.029 ms *CPU until finish* (3 pairs). Only 2 of 22 binds per frame could go (fog passes on the scene FBO with depth) and 9 of 10 depth/stencil clears (nothing written); the rest are real pass switches.
8. **Leaner geometry submission** (R3D patch 20: cached matrix uniforms, normal matrix only when the transform changes, no depth/stencil state set only to be overwritten after the pre-pass): kept, −0.027 ms (3 pairs). Not done: sorting the pre-pass by program (it already runs in the shading pass's shader-grouped order: no switches to save) and drawing it without material uniforms and textures (a custom `vertex()` may read them; 0 calls saved for the built-in program). Patches 19 + 20 without the sort cache: −0.025 ms (4 pairs; the pairs scatter by ±0.03).
11. **No peek load before `InitWindow`:** not done. A hints-only read would duplicate the parser, and without the parse a broken map would open the window before it fails (today it exits with `file:line` before any window); skipping only the peek's collider BVH and entities needs a new `MS_LoadOptions` field (public API, the developer's call) for ~10–20 ms at cold start only.
5. **Keeping shaders and textures across a reload:** not done (needs the developer's approval of a content-keyed cache that survives a reload).

Profiles: `benchmark/profile/2026-10-25_round4-base/` (spin, still, hud, still-pine) and `_round4-final/` (spin without the sort cache; still, hud and still-pine with it). In this round's frame profiles 26–30 % of the frame's driver samples have no monolith caller ("stack ends in the driver"; the round above had ~0 %): compare call trees between the two runs here, not with that round.

## Integrated GPU: where the frame goes (2026-10-26, machine C)

The developer saw 15–20 fps in the window (1366 × 768) on the default map, worst at the tower. Headless `--bench`, 1920 × 1006, spinning, **150-frame screening runs** (not full runs), the developer's settings file (`--settings`: custom on `low` with `ao off`, shadow 4096, volumetric fog on, fog step 2, FXAA, depth pre-pass); one run each, no A/B pairs (a diagnosis, nothing changed). Reports: `build/linux/benchmark/2026-10-26_134211_shadow-4096-100.md` (scale 1) and `_134358_` (scale 0.5).

| ms/frame (ALL views) | render_scale 1 | render_scale 0.5 |
|---|---|---|
| geometry | 42.2 | 14.8 |
| lights | 17.7 (Terrace 44.8, most views 8–9) | 3.4 (Terrace 7.9) |
| vfog radiance | 9.3 (Tower 13.2) | 2.6 |
| ambient + compose | 11.8 | 3.2 |
| GPU total | 102.3 | 33.6 |
| CPU until finish | 7.9 | 6.8 |
| frame (fps) | 111.5 (9.0) | 41.5 (24.1) |

- **GPU-bound and fill-bound:** a quarter of the pixels cuts GPU time to a third; lights scale ~5×. Fitting geometry = a + b·pixels gives a pixel-independent part of only ~6–7 ms (vertex work for ~470k drawn triangles plus the pre-pass); the rest is surface-shader fragment cost. The most expensive geometry view is Canyon (52.7 ms), which doesn't face the tower.
- **The tower slowdown is the lights pass:** ~290 point lights (one or more per flat, with `clip` boxes) whose light volumes overlap on screen from the terrace (8 → 45 ms), plus fog in-scattering (vfog radiance).
- **Triangles** (`--dump-boxes`, 12 per box before hidden faces): map 52 244 boxes / 626 928 triangles (469 018 drawn); tower + terrace zone (|x| ≤ 60, z −140…−70) 34 122 boxes / ~409k triangles (65%), ~310k of them above the terrace; the two 32 m cells holding the tower hold 47% of all triangles; 7 896 boxes in the zone are smaller than 10 cm.
- **GPU memory** (peak `drm-total-system0` in `/proc/<pid>/fdinfo`, i915; system RAM, 7.6 GB total): developer settings 900 MiB at scale 1, ~713 MiB at 0.5; the map's own settings (shadow 8192, SSAO + SSIL) 1115 MiB at 5.3 fps (30-frame run).
- Pitfall: `--settings-set` with `--settings <file>` saves into that file (as documented); point `--settings` at a scratch copy when testing knobs against a developer's settings.

## Light culling by clip box (2026-10-26, machine C)

R3D patches 22 (cull + scissor a clip-boxed light by its sphere ∩ clip box) and 23 (stencil mask of the pixels behind that box's front faces); numbers and method in their MR3D commits. Still camera at the terrace: lights 97.8 → 64.2 → 13.2 ms, frame 204.9 → 117.8 ms; spinning: Terrace frame 129.0 → 92.7 ms, Tower 107.1 → 86.5 ms; pixel-identical. Cost: +~10 ms CPU per still frame (+~4 spinning) on this 2-core CPU for the extra draws and state changes. Screening tip for this machine: a map copy with only the viewpoints under test (here Terrace + Tower) makes a 3-round A/B fit in ~10 minutes.

## nsys: the geometry pass and the concrete shader (2026-10-27, machine A)

Machine A (RTX 4050 Laptop GPU, driver 615.71.09, Ryzen 7 7435HS, Linux 7.2.5-1-cachyos), headless 1920 × 1006, ultra, default map at HEAD 1ff9879. Captures and notes: `benchmark/nsys/2026-10-27_090722_windowed-default/` (the developer's windowed run) and `_092758_headless-default/`; the recipe is in the benchmarking skill ("GPU per draw: nsys").

- **The "2.1 ms instanced draw" is the whole geometry pass.** nsys bills a GPU workload from its first call up to the next framebuffer call, so the `glDrawElementsInstancedBaseVertex` row (windowed: 1177 × 2.137 ms) holds the depth pre-pass and the GL_EQUAL shading pass of all ~207 opaque draws. Headless: nsys 1.80 ms per frame, R3D's `geometry` timer 1.729 ms in the same run, 41% of GPU time and 31% of the frame. It is the pass's own work: not the first draw after a swap, no vsync, and the `glCopyBufferSubData` calls only run at load.
- **One draw is half of it.** A scratch build with GPU timestamps after each geometry-pass draw (150-frame run, all 7 views, never committed) timed the pass at 1.94 ms: pre-pass 0.19, GL_EQUAL shading 1.64, not pre-passed draws 0.11. All `concrete` draws together: 1.29 ms (66%). One draw alone: 0.92 ms (47%). It is the merged visible-face mesh of `material "concrete"` (map line 41, `shaders/concrete.glsl`) in the 32 m cell at the origin: 1 instance, 8,620 triangles, drawn in every frame, R3D's pre-pass program variant of the concrete surface shader in the GL_EQUAL pass. Next: `tower ruin` 0.19 ms (5 cube clusters, up to 1,046 instances), then the weeds, ~0.05 ms each.
- **Cause: fragment ALU of `concrete.glsl`,** not vertices, overdraw or culling. The pre-pass already shades each pixel once, and the whole pre-pass costs 0.19 ms. The shader evaluates ~23 value noises per pixel (4-octave fbm ×4, 8 `hash13` per noise) before its conditional veins, cracks and streaks. A/B on a scratch copy of the package with the fragment function reduced to a flat albedo (3 interleaved pairs, full runs, `--map <copy>`; reports `benchmark/2026-10-27_0931*`–`0933*`): frame 4.906 / 4.962 / 4.989 → 3.657 / 3.674 / 3.687 ms (paired −1.249 / −1.288 / −1.302, **−1.28 ms, −26%**); geometry 1.75 → 0.52 ms. That is the upper bound of any concrete-shader fix.
- **Proposed fix (not built, changes the look):** a texture-backed value noise in `concrete.glsl`: one fetch from a generated 256² RG noise texture per noise instead of 8 hashes (the 2-D slice trick with the smoothstep fade applied to the coordinate). Estimated −0.6 to −0.9 ms per frame. The noise values differ from today's hashes, so the stone keeps its character but not its exact pattern; the developer chooses from before/after shots. A pixel-identical speedup isn't available: the pre-pass already removes overdraw, and the pattern is per texel and view-dependent (`PxScale`), so it can't be baked.


## Baked concrete tiles (2026-10-27, machine A)

Machine A (RTX 4050 Laptop GPU, driver 615.71.09, Ryzen 7 7435HS, Linux 7.2.5-1-cachyos, plugged in), headless 1920 × 1006, ultra, the same binary for both sides. A = a copy of `maps/monolith` as it was (procedural `concrete.glsl`, ~23 value noises per pixel); B = a scratch copy whose `concrete.glsl` fetches two baked tiles (`--bake-surface`, 2048² at 24 texels/m, 6 grid levels in a 3072 × 2048 atlas each) and keeps procedural only the per-plane hash, the tone and hue noises (2) and the height terms. 3 interleaved full pairs, `--map <copy>`; reports `benchmark/2026-10-27_101934` (A1), `_101952` (B1), `_102016`, `_102035`, `_102059`, `_102118`:

| pair | frame A | frame B | Δ frame | geometry A | geometry B | Δ geometry |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 4.926 | 3.757 | −1.169 (−23.7%) | 1.736 | 0.567 | −1.169 |
| 2 | 4.994 | 3.793 | −1.201 (−24.0%) | 1.756 | 0.570 | −1.186 |
| 3 | 4.985 | 3.800 | −1.185 (−23.8%) | 1.764 | 0.572 | −1.192 |

**−1.185 ms per frame (−23.8%)**, all of it in the geometry pass: 93% of the flat-colour upper bound (−1.28 ms, geometry 0.52 ms; section above). Screening run before: 4.871 → 3.734 ms (`_100858` / `_100905`).

- Cost: VRAM +48 MB (two 3072 × 2048 RGBA8 atlases, no mipmaps), 26 MB of PNGs in the package (noise data: zlib level 9 would still be 11 MB each), ~6 s per bake.
- The look (shots: scratch folder of the round, not kept): the same stone in different places. The tile repeats every 85.3 m per face plane, each plane at its own offset; the slow tone and hue noises stay continuous across box corners. The 7 viewpoints change 0.7–91% of their pixels with a mean difference of 0.01–5.9 / 255; mean luminance within ±0.8% on the open views, the hall −2…−4.5%, open ground +1.4…+2.4% (local patterns, no bias). Mineral patches, bedding, mottling and veins are no longer continuous around box corners (the tile is per plane; they were 3-D noise).
- **Pick the baked slice by measurement.** Slow layers have few cells per tile (vein areas: 6 per 85 m), so the first slice baked had 1.9× the shader's average vein area on side faces (0.42 vs 0.22). Mean of the procedural shader over 10 plane slices: top vein area 0.27, crack gate 5.2%, lichen area 0.040; side 0.22 / 5.0% / 0.041. The slice 97 m out: top 0.33 / 6.2% / 0.048, side 0.32 / 5.3% / 0.047.
- Rejected: fetching only the finest level at coarse texels (1-texel veins and cracks become dotted lines beyond ~27 m); edge cross-fades for tiling (they show).
- **Landed in `maps/monolith` (2026-10-27)** after the developer's live test: the old procedural-only shader was replaced (no comparison copy kept). Next round, by the developer's choice: the other `u_px` shaders, `tower_ruin` first (0.19 ms).

## tower_ruin: is it worth baking? (2026-10-27, machine A)

Machine A as above, headless, after the concrete bake, the same binary; scratch copies of `maps/monolith` with `tower_ruin.glsl`'s `fragment()` made a flat colour (upper bound of any change) and with only its `valueNoise` made constant (upper bound of baking its noise). 3 interleaved full rounds (base, flat, no noise); reports `benchmark/2026-10-27_104441` … `_104733`. Round 3 was hit by a GPU clock-state change (frame +0.7 / +3.3 ms while the geometry pass moved −0.04 / −0.02 ms): left out of the frame figures.

| | geometry pass (3 pairs) | frame (pairs 1–2) |
|---|---:|---:|
| flat colour | −0.068, −0.069, −0.042 ms | −0.014, −0.045 ms |
| noise constant | −0.064, −0.064, −0.015 ms | −0.016, −0.058 ms |

The whole shader is now ~0.07 ms of the 0.57 ms geometry pass (the nsys round's 0.19 ms was measured with the procedural concrete in the same pass), nearly all of it its value noise; a bake could save at most ~0.06 ms per frame, ~1.5%, at the noise level of a frame benchmark on this laptop. It doesn't fit the tile method either: most of its look is laid out on the building (storeys, panels, flats and their room states, soot above burnt windows, sill streaks), spalls follow each box's edges (`INSTANCE_SCALE`), and the file is at R3D's 16 KB source limit. **Not baked.** *Machine C (2026-10-27): the same shader costs 7.6 ms per frame there (INTEL_MEASURE): the verdict holds for machine A only. Since then bake-by-default (`surface-shaders` skill): its plane-stationary noise is a bake candidate, its layout stays procedural.*

## Integrated GPU per program (2026-10-27, machine C)

Machine C (Intel HD Graphics 5500, iris, Mesa 25.0.7, i5-5300U, Linux 6.8.0-64, on AC), headless 1920 × 1006, the developer's settings file (as 2026-10-26: custom on `low`, scale 1, FXAA, shadow 4096, AO off, volumetric fog step 2), binary at 8f253f6. **This machine's `maps/monolith` is an older local package with the procedural `concrete.glsl`** (maps are gitignored; the baked tiles exist only on machine A). Screening runs, one each, no A/B (a diagnosis): reports `benchmark/2026-10-27_204119` (default map), `_204851` (pine_forest); per-draw data, notes and scripts in `benchmark/nsys/2026-10-27_gpu-analysis-machineC/` (local). Method: Mesa's `INTEL_MEASURE` + `MESA_SHADER_DUMP_PATH` (benchmarking skill, "GPU per draw"); nsys gives no GPU times on Mesa.

- **Default map:** frame 97.9 ms, GPU 89.4, CPU until finish 9.4 (GPU-bound ~10:1). Geometry 40.5, vfog radiance 9.0, lights 7.3 (17.7 on 2026-10-26, before patches 22–23), ambient 6.4, FXAA 5.3, compose 5.2, vfog upsample 3.5, vfog transmit 3.3, fog 3.3, tonemap 3.1 ms.
- **Per program** (share of GPU time per frame): `concrete.glsl` **28.4 ms (28%**, ~70% of the geometry pass; 40 draws), vfog radiance 9.1, the light quads 7.8 (+1.3 stencil masks), `tower_ruin.glsl` **7.4 ms** (~0.07 ms on machine A: its "not worth baking" verdict holds there only), ambient 7.1, `weed.glsl` 5.0 ms for **1.21 M triangles in 158 draws** (~70% of the 1.74 M drawn), compose 4.7, FXAA 4.6, ivy 1.9, curtain 1.5, terrace 1.4; slow colour clears 1.4 + CCS resolves 1.0 ms.
- **A fixed full-screen chain:** fog, vfog transmit, vfog upsample, tonemap, FXAA and the depth pyramid cost 3–5 ms each in every view and on both maps (~19 ms together; with ambient and compose ~31 ms): bandwidth-bound full-screen passes on shared DDR3.
- **pine_forest:** frame 77.5 ms, GPU 70.8; geometry 15.1, lights 12.7 (Campfire clearing 23.0), vfog radiance 7.8 (Campfire 17.9), ambient 8.2, compose 6.2, then the same fixed chain.
- **Thermals:** under load the GPU ran at 750–800 MHz (top clock 900, dips to 550–650), package 78 °C median / 90 °C peak, CPU held at its 2.3 GHz base: one 15 W limit for both. Measure this machine's run-to-run spread before any A/B; keep sessions short.
- **The baked concrete here** (machine A's package copied in later the same evening; same binary, developer settings): A/B against a scratch copy of the same package with `concrete.glsl`'s `MS_BAKE` path running live (`#define MS_BAKE`, `MS_BAKE_LEVEL lod`: the procedural stone at the old shader's cost, as data colours), 2 interleaved pairs of 60-frame screening runs (`benchmark/2026-10-27_210356`, `_210530`, `_210637`, `_210813`): frame 101.6 → 65.6 and 109.2 → 69.6 ms (paired −36.0 / −39.6 ms, **−36%**, ~9.5 → ~15 fps), geometry 45.6 → 14.0 and 49.9 → 14.8 ms. The bake that saved 1.19 ms on machine A saves ~38 ms here. Baked, the concrete still costs 7.1 ms per frame (INTEL_MEASURE), now behind vfog radiance 9.3, the light quads 8.2, `tower_ruin` 7.6 and ambient 7.3 ms. Round 2 ran 4–8 ms slower on both sides from heat; the package reached 99 °C during a 1-minute run right after: keep sessions on this laptop to ~10 minutes of GPU load.

## Bake round: terrace, tower_ruin, curtain, ivy (2026-10-27, machine C)

Machine C as above (HD 5500, Mesa 25.0.7, i5-5300U), the developer's settings, binary at 8f253f6; package `maps/monolith` with the baked concrete. The bake-by-default rule (`surface-shaders` skill) applied to the four largest procedural shaders after the concrete. Backup of the package before the round, shots, logs and per-draw CSVs: `benchmark/bake-round-2026-10-27/` (local).

| Shader | What was done | GPU ms per frame before → after (INTEL_MEASURE) | Look |
|---|---|---:|---|
| `terrace.glsl` | its stone (a copy of the old procedural concrete) reads concrete's baked tiles | 1.52 → **0.35** | the slab's stone as the rest of the concrete (fewer puddles) |
| `ivy.glsl` | its ~30 value noises per pixel read a baked noise tile (`noise_bake.glsl`, 2048², 2 bilinear reads per noise mixed like a 3-D lattice's z) | 2.03 → **1.39** | same density and shapes; leaves and tone patches placed differently |
| `curtain.glsl` | `Tear()` baked exactly into a mask (data_sampler) | 1.55 → 1.58 | pixel-identical |
| `tower_ruin.glsl` | its value noises and fbm3s (~10–16 per pixel) read the same noise tile (~20 reads per pixel) | 7.60 → **10.43** | same feature cover (noise statistics matched to ~10% at the shader's thresholds) — **reverted** |

- **A/B, all four as above** (original package vs the round's, 2 interleaved pairs, 60-frame screening runs; reports `benchmark/2026-10-27_214632`, `_214736`, `_214840`, `_214945`): frame 67.08 / 66.82 vs 66.40 / 67.11 ms (paired −0.68, +0.29: no change overall). Terrace view 72.99 → 69.20 and 73.64 → 69.96 ms (−3.8 / −3.7, geometry 19.5 → 16.0), Tower and Above the roof +1 ms (tower_ruin). Package up to 95 °C.
- **tower_ruin reverted** to its procedural version. Confirmation, original package vs the final one (terrace, curtain, ivy), 3 interleaved pairs of 60-frame screening runs, each run started below 68 °C (reports `benchmark/2026-10-27_220254` … `_221027`): frame 72.21 → 71.46, 72.43 → 72.18, 71.93 → 71.53 ms (paired −0.76 / −0.25 / −0.39, **−0.47 ms, −0.6%**, 13.8 → 14.0 fps), GPU total −0.70 / −0.29 / −0.27, geometry 14.9 → 14.5 ms; Terrace view geometry 20.1 → 17.7 ms (−2.4 in every pair), frame −1.65 ms. Smaller than the per-draw estimate (−1.8 ms): INTEL_MEASURE's short runs with their own overhead, against frame times that also carry the other passes' noise. The baseline ran ~5 ms slower than in the first A/B an hour earlier (GPU more often at 550–650 MHz, package up to 96 °C): compare within a session only.
- Why tower_ruin got slower: its reads land at scattered texels of a 2048² tile at every distance (the noise frequencies are fixed, the tower is large and far), so the iGPU's texture cache misses; the concrete tile has a level per pixel-grid level and stays coherent. Untried: a far smaller tile (cache-sized, more visible repetition) or mip levels by distance (blurs the noise, fewer features far away).
- Curtain: the cost is alpha testing (no depth pre-pass) and 180k triangles, not its hashes. Weeds (5.8 ms, 1.33 M triangles) were not part of the round: triangle count, not ALU.

## Full-screen pass chain on an integrated GPU (2026-10-27, machine C)

Diagnosis, nothing changed. Developer settings (FXAA, vfog step ×2, AO off, bloom off), headless 1920 × 1006, baked concrete. Per draw: INTEL_MEASURE (`benchmark/nsys/2026-10-27_gpu-analysis-machineC/intel-measure-draw-baked.csv`, 450 frames); scaling: 2 interleaved pairs of 60-frame screening runs, render scale 1 vs 0.737 (= 1366 × 768 worth of pixels, ratio 0.543; reports `benchmark/2026-10-27_223830`, `_223923`, `_224037`, `_224129`). Full review: `benchmark/fullscreen-chain-2026-10-27/review.md` (local).

- **Bandwidth-bound, not ALU-bound.** Each pass's time follows the bytes it moves per pixel at ~10–12 GB/s (Gen8 has no lossless render-target compression; machine C runs **single-channel**: one 8 GB DDR3-1600 SODIMM in DIMM A, DIMM B empty (`dmidecode -t memory`), peak 12.8 GB/s, so the passes reach 80–95% of it; a second module would make it dual-channel, 25.6 GB/s): fog 18 B/px → 3.34 ms, vfog transmit 18 → 3.65, tonemap 16 → 3.07, compose 32 → 5.08, ambient 46 → 7.44 ms. One read or write of an RGBA16F target ≈ 1.4 ms at 1920 × 1006. On machine A the same chain is ~0.4 ms, so its "~0.05 ms, not worth it" verdicts on fusing passes (patch 10, SSIL/SSAO denoise) don't carry over.
- **Scales linearly with pixels:** render scale 0.737 cuts fog, vfog transmit/upsample, tonemap, pyramid, ambient, compose to 0.55–0.58 of their time (frame 74.6 / 78.2 → 52.5 / 52.4 ms). FXAA only to 0.36: at scale < 1 it writes an internal target, without patch 10's depth copy to the window, so that copy + HiZ resolve is ~1.9 ms at full size. The bicubic upscale blit costs 4.86 ms at 1920 × 1006 output.
- **The sun is one full-screen light draw, 5.7 ms of the 8.1 ms lights pass** (same G-buffer reads and the same two blended targets as the ambient pass right after it); the 248 scissored point lights 2.35 ms, their stencil masks 1.3 ms.
- **Fixed per-frame Gen8 costs:** the window's `ClearBackground` 0.82 ms (slow clear; FXAA-direct overwrites colour and depth anyway), the DEPTH target's clear to 65504 0.46 ms (Gen8 fast-clears only 0/1), CCS resolves median 1.0 ms (up to 4.4: fast-cleared sky blocks resolved before sampling), the HiZ resolve before FXAA reads the depth 0.65 ms.
- **vfog radiance (half res) 2.4–13.8 ms by view:** with a density fade (`fadeNear` / `fadeEnd`) the closed form for unshadowed sun rays is off, so sky pixels march the whole 50 m (~33 steps of 1.5 m).
- Fusion candidates, estimated from the bytes (not measured): fog + vfog transmit + vfog upsample as one pass ~6 ms; the sun inside the ambient pass ~4–5 ms; ambient + compose (without SSR/SSIL/SSGI) ~4 ms; tonemap to an 8-bit target ~1.4 ms; skipping FXAA's depth copy when nothing depth-tests after R3D ~1.9 ms (measured above); skipping the window clear ~0.8 ms. Halve them for the developer's 1366 × 768 window.
- **Done: R3D patch 24** (fog + vfog transmittance + vfog composition as one dual-source blend; `R3D_SetOutputDepth(false)` skips FXAA's depth copy when no overlay follows): fused pass 4.8 ms instead of 10.7, FXAA 2.4 instead of 5.5; frame 77.4 → 67.1 ms (−10.2, −13%) in a balanced-order A/B (R3D patch 24). Look: rounding level (5–8.5 % of pixels ±1/255, single FXAA edge pixels up to 29/255).
- **Benchmark order on machine C:** cool down below 70 °C before *every* run, not only before each pair. Otherwise the second run of a pair always meets a hotter chip: the 15 W budget then throttles the CPU to 1.1 GHz and lifts the GPU to 850 MHz, which biased a first A/B by +3 ms of CPU in `R3D_End` against the change.
- **Done: R3D patch 25** (the sun lit in the ambient pass, its PCF with the min/max shortcut): lights 7.85 → 1.69 ms, ambient 6.62 → 9.24, frame 67.4 → 64.2 ms (−3.2, −4.7%), balanced-order A/B against patch 24 (R3D patch 25). Look: rounding level (0.01–3.8 % of pixels ±1/255). With patches 24 and 25 the frame went 77.4 → ~64 ms on machine C (−17%).
- **What the ambient pass costs (patch 25, machine C):** a scratch build (never committed) with parts switched off by an environment variable, 60-frame runs, all views, cool-down before each: full 9.10 ms; without the IBL lookups (irradiance, prefilter, BRDF LUT) 7.24 (IBL ~1.9); without the sun 7.34 (sun ~1.8); without the blend (overwrite instead of read-add-write of RADIANCE / SPECULAR) 8.34 (~0.8); without IBL and sun 5.87; without all three 5.21 ms. That 5.2 ms floor is the G-buffer read and the two RGBA16F writes over the geometry pixels: a separate ambient pass can't go far below it. The lever is removing the pass boundary (ambient + compose in one pass: compose's 5.3 ms of re-reads and ambient's target writes), not the shader's arithmetic. World AO and probes are off in these settings.
- **Done: R3D patch 26** (without SSR the ambient pass writes the composed scene; no compose pass): ambient + compose 14.66 → 11.28 ms, frame 65.2 → 62.2 ms (−3.0, −4.6%), balanced-order A/B against patch 25 (R3D patch 26). Look: rounding level. Patches 24–26 together on machine C: frame 77.4 → ~62 ms (~−20%, 12.9 → ~16 fps; measured in three sessions, each against the previous patch).

## Live edits: edit latency (2026-10-28, machine A)

`MS_EditSetText` per manual edit (the `monolith: live edit` lines of `--edit-script` runs; CPU wall time
of the call, the caches redraw in the next frame), against the map's load from disk (`monolith_scene:
load` line). Machine A: RTX 4050 Laptop (driver 615.71.09), Ryzen 7 7435HS. Three `--shot` runs per map,
one script each: moves (whole lines, single `repeat` copies, a 2-D copy), turns, removes, duplicates,
an add, an id, undo / redo (scripts in the round's scratch folder). No benchmark.

| Map | Load | Live edit (min / median / max) | Of which |
|---|---|---|---|
| `maps/monolith` (52 243 boxes) | 526–530 ms | 41.8 / 42.6 / 49.5 ms (39 edits) | parse 25.4–26.4, collider BVH 7.6–8.2, entities 0.6–2.0, hidden faces 1.4–2.0 (partial), meshes 0.3–0.5 (0–1 of 324 ranges rebuilt), upload 3.0–3.7 (cell sort of every box); an add or redo of a model file the scene doesn't hold: + 4.7–6.5 (the file is loaded). With `--ao-volume 0.5 0.6`: + 3.1–12.3 for the voxels near the change (the full bake: 150 ms) |
| `maps/pine_forest` (25 boxes, 719 models) | 80.6–81.2 ms | 3.6 / 3.7 / 4.0 ms (42 edits) | parse 2.4 |
| `tests/models` | 7.3–9.8 ms | 0.1 / 0.1 / 0.4 ms (48 edits) | |
| `maps/test1` | 4.9–5.4 ms | 0.0 / 0.1 / 0.1 ms (24 edits) | |

The parse (~60 % on the largest map) and the collider BVH are the floor of this design (the text is
parsed again; [docs/live-editing.md](../../../docs/live-editing.md) §2). Before the grid restriction the
partial hidden-face search cost 7–11 ms on the largest map (an occluder grid over all boxes); with the
grid holding only the occluders that touch an affected box it is 1.4–2.0 ms. A fog-cache rebake after an
edit that reaches the bake's light-space box (`--fog-cache 0.5 2` on the largest map, 290 × 202 × 510
voxels) costs 19.0–20.5 ms of GPU time in the next frame (R3D's log line; the same as the bake after the
load, plus the bake's shadow map): R3D bakes the whole region, it has no sub-region bake. That is at the
~20 ms threshold of docs/live-editing.md §3.3; no R3D patch was made.

## Render inspector off: frame time (2026-10-28, machine A)

The render inspector (phase 3c of the live-editing round: draw ranges, the draw filter's branch in
`MS_DrawGeometry`, `InspectorApply` per frame, two more `FrameKey` fields) with the inspector **off**,
against the build just before it. Machine A: RTX 4050 Laptop (driver 615.71.09), Ryzen 7 7435HS,
plugged in. Full runs (600 frames), `--bench --headless`, `__GL_SYNC_TO_VBLANK=0`, interleaved A, B pairs.
Shots of every map with it off are pixel-identical to the base build.

| Map | Pairs | A (before) ms | B (with 3c) ms | Paired B − A (ms) | Mean |
|---|---:|---:|---:|---|---:|
| `maps/monolith` | 7 | 3.578 | 3.562 | +0.017, +0.033, +0.102, −0.200, −0.032, −0.016, −0.020 | −0.017 (−0.5 %) |
| `maps/pine_forest` | 3 | 3.296 | 3.242 | −0.054, −0.157, +0.048 | −0.054 (−1.6 %) |
| `maps/test1` | 2 | 1.974 | 1.934 | −0.077, −0.002 | −0.039 (−2.0 %) |
| `tests/models` | 2 | 1.668 | 1.679 | +0.006, +0.015 | +0.011 (+0.6 %) |

No measurable change (every mean inside the pairs' spread; the first three monolith pairs alone looked
like +0.05 ms, the next four the opposite). CPU until finish moved the same way (monolith mean −0.011 ms).

## Free rotation round: no-regression check (2026-10-28, machine A)

Turned boxes (`box … rot`) and the rotate gizmo (`docs/live-editing.md` §11); no map in `maps/` has a turned box, so every new path should be a branch not taken. Setup: RTX 4050 Laptop, driver 615.71.09, Ryzen 7 7435HS, Linux 7.2.5-1-cachyos, 1920 × 1006 headless, ultra, R3D Release. Base: the tree before the round (phase-0 headers only, behaviour unchanged); new: the merged round. `--bench --headless` full runs (600 frames per viewpoint), 3 interleaved base / new pairs per map; the mean over the map's viewpoints, ms.

| Map | Base (3 runs) | New (3 runs) | Paired differences | Mean change |
|---|---|---|---|---|
| monolith | 4.082 / 3.711 / 3.775 | 3.882 / 3.720 / 3.812 | −0.200 / +0.009 / +0.037 | −0.051 ms (−1.3 %) |
| pine_forest | 3.318 / 3.487 / 3.572 | 3.314 / 3.520 / 3.577 | −0.004 / +0.033 / +0.005 | +0.011 ms (+0.3 %) |
| test1 | 2.165 / 2.170 / 2.167 | 2.165 / 2.193 / 2.183 | 0.000 / +0.023 / +0.016 | +0.013 ms (+0.6 %) |

Within noise on every map (the first monolith base run is a clock-state outlier, §"Run-to-run noise"). *CPU until finish*: monolith 0.712 → 0.736, pine_forest 0.365 → 0.344, test1 0.231 → 0.241 ms (noise level). Shots and dumps of every map: 0 changed pixels, identical. Reports: `benchmark/2026-10-28_23*` on machine A.

## Paint layer: exported game and editor (2026-11-04, machine A)

Machine A (RTX 4050 Laptop, driver 615.71.09, Ryzen 7 7435HS, Linux 7.2.5, on AC), headless 1920 × 1006, full runs (600 frames per viewpoint), `__GL_SYNC_TO_VBLANK=0`. The exported game measured with the examples' harness bench (`tools/bench-export-ab.sh`: each export's own `viewer.c` + runtime, same R3D libraries on both sides). Noise: the base export against itself, 3 pairs: mean −0.17 %, pairs −0.040 … +0.053 ms (±1 %), per viewpoint ±2 %; single runs that fell into a slow clock state were up to +5–18 %.

**Unpainted, round base vs paint layer (exported, 4 interleaved pairs each):** monolith −0.66 % (paired −0.115 … +0.057 ms, base 4.43 ms), pine_forest +0.28 % (−0.105 … +0.097, base 3.96), test1 −0.64 % (−0.069 … +0.042, base 2.48): within noise, as expected (no paint code runs).

**Painted monolith vs the same map unpainted (exported, paint-layer binary)**, opaque fills on 5 faces per object (density 16): N = 10 objects / 10 materials: −2.1 % (4 pairs, within noise); N = 100 / 100 materials: +0.4 % mean, +0.7 % median (4 pairs); N = 1000 / 105 materials (17 without a shader): 12 pairs, median +0.79 %, mean +3.1 % (the mean from runs whose first viewpoint fell into a slow clock state; a rerun of 8 pairs was positive in every pair, per-viewpoint medians +0.03 … +0.10 ms). Draw counts identical for every N (359 box draws: 328 merged, 31 instanced). Reports: `benchmark/export-ab/agentD-*`.

**Editor per-pass table, N = 1000 vs unpainted (11 pairs, medians):** geometry +0.025 ms (+4.1 % of 0.60; 11/11 pairs positive), CPU in `R3D_End` +0.056 ms (+7 %), frame +0.065 ms (+1.5 % of 4.36). Every other pass < 0.02 ms. Variants: 100 objects / 100 materials: geometry +0.025, CPU +0.074; 10 / 10: +0.017, +0.017; only the 88 shader materials' entries: +0.023, +0.034; only the 17 shader-less ones: +0.004, −0.008. **The cost scales with the number of painted surface-shader materials, not with the number of painted objects**; the per-pixel atlas sample on a fully painted 800 m ground box is ~0.008 ms. Not yet profiled: which part of the CPU submission grows (the two extra samplers per painted material, a distinct atlas texture per material breaking the binding cache, the larger programs); a CPU profile of the N = 100 copy (`./build.sh profile`, `profile spin`) is the next step. Ideas, not tried: shared atlas pages across materials (fewer texture switches); the rectangle in merged meshes' vertex data instead of the paint table's `texelFetch`.

## Native resolution, volumetric fog and the weed pre-pass (2026-11-05, machine C)

Machine C with Mesa 25.2.8. Headless at the display's own 1366 × 768: a scratch build with the headless size changed in `main.c` (never committed; the bench has no size flag). The developer's settings with `render_scale = 1` (custom on low: FXAA, shadow 4096 tiles, AO off, bloom off, volumetric fog step × 2 = 1.5 m, fog cache 0.5 m). 150-frame screening runs, one per row unless noted, cool-down below 68 °C before each; diagnosis rows are single runs, not A/B. Reports `benchmark/2026-11-05_*` (local), per-draw data `benchmark/native1366-2026-11-05/` (local).

- **Frame 37.7 ms, GPU 29.1, CPU until finish 10.8.** Passes (all views): geometry 10.0 (Terrace 12.5), ambient 6.1, vfog radiance 4.9 (Canyon 1.3 … Overview 7.5), fog + vfog compose 2.6, tonemap 1.7, FXAA 1.35, lights 0.85. Per program (INTEL_MEASURE shares): weed 15 %, vfog radiance 13 %, ambient 13 %, `tower_ruin.glsl` 12 %, concrete (baked) 11 %.
- **Trivial fragment shaders** (scratch map copies, 2 runs each): `weed.glsl` −0.1 ms (nothing: its cost is 1.29 M triangles per frame, pre-pass + shading); `tower_ruin.glsl` −1.2 ms frame (Terrace −2.8). All weed boxes removed: −2.2 ms. FXAA off: no gain (+0.9 ms in one run).
- **Volumetric fog breakdown** (vfog radiance, all views, base 4.9 ms): `sun.fogEnergy 0` → 0 (the sun is all of it; the two lights with fogEnergy > 0 cost nothing); fade off (`fadeStart/fadeEnd/fadeNear 0`) → 2.07 (−58 %); fog cache off → 9.1 (+86 %); `fog_step 4` → 2.8 (−43 %). Volumetric fog off: frame 38.1 → 29.9 ms (−21 %). At 1920 × 1006 (base 8.8 ms) a scratch shader without the visibility lookup in the fade loop: 3.8 ms (**−57 %**); without the per-step `exp()`: no change. Why: with a density fade `vfog_radiance.frag` takes its per-step loop for every pixel, so sky pixels march the whole `fadeEnd` (≈ 33 steps of 1.5 m) with a fog-cache lookup each (a 30 MB 3D texture read along rays in every direction: texture-cache misses on single-channel DDR3); the closed form for unshadowed rays only runs without a fade. Not done yet: a coarse "uniformly lit / shadowed" mask of the fog cache to skip lookups (bit-identical), a closed form for fully lit rays with the fade.
- **Weed pre-pass opt-out (R3D patch 28, `prepass off` on the four weed materials):** 5 interleaved pairs, frame median −0.48 ms (−1.3 %), geometry median −0.50 ms (−5 %), one pair a clock-state outlier; numbers and look in R3D patch 28. Smaller than estimated (~1 ms): the pre-pass's depth-only draws were cheaper than the shading draws.
- **Rejected: a mask of uniformly lit / shadowed fog-cache blocks (would-be R3D patch 29).** A GL_R8 texel per 8³ voxels (dilated by one voxel each side, 37 × 26 × 64 for the default map at 0.5 m), read with `texelFetch` before the trilinear fetch, which was skipped where the block was all 0 or all 255: pixel-identical (25 shots), but vfog radiance 4.96 → 5.74 ms (+16 %, 4 balanced pairs, every pair slower), frame +0.9 ms. Diagnosis: the mask fetch alone, with no trilinear fetch even in mixed blocks, was still slower than the base (5.30 vs 4.91 ms, 2 pairs). Unrolling the fade loop by two so two lookups are in flight together: pixel-identical, vfog −0.03 … −0.06 ms (~1 %), frame within noise: not kept. So on this GPU the cost is the number of sampler messages per step (each costs sampler throughput even on a cache hit), not their latency or cache misses: a cheaper lookup must remove a message, not replace it. What is left: fewer steps (`fog_step`, a look change), or a march at lower resolution / reused across frames (R3D work, a look change). Rejected patch saved locally only (scratch).

## Ivy close up: leaf-search order, pattern bake, cull (2026-11-07, machine C)

Scratch copies of the map package with two viewpoints at one ivy sheet (30 m and 2 m, the ivy fills the screen at 2 m), `--bench-still`, full 600-frame runs, interleaved; "ivy cost" = variant − the same copy with the ivy group removed. Reports `benchmark/2026-11-07_181011` … `_201226`.
- **Before:** ivy +4.3 ms frame at 30 m, **+39.7 ms at 2 m** (geometry 32.3 → 70.1 ms). All of it in the geometry pass: alpha-tested, so no pre-pass and no early-Z, `cull none` shades both faces, ~60 bilinear reads a pixel (`Density()` for all 9 cells of the leaf search).
- **Density last in the leaf search** (pixel-identical, 3 pairs): 2 m geometry −16.8 ms (−24 %), 30 m −2.0 ms.
- **Cost floor** (a one-hash stand-in shader of similar coverage): ivy geometry +7.7 ms at 2 m against +21.9 for the shader then; with `cull back` too +4.5 ms. The gap was the shader's own work.
- **Pattern bake** (`textures/ivy/*.png`, one `texelFetch` a pixel; pixel-identical, 2 pairs): 2 m geometry −14.1 ms (−26 %), ivy cost 22.0 → 7.9 ms, at the floor; 30 m −1.9 ms.
- **`cull back` on the baked ivy** (2 pairs): 2 m geometry −3.3 ms, ivy cost 7.9 → 4.6 ms; 30 m −0.45 ms. Not pixel-identical (the back face's leaves, 2 cm behind, showed at leaf edges up close); applied by the developer's decision.

## Draw distance of small objects (2026-11-08, machine C)

`MS_RenderSettings.detailDistance` (R3D patch 30): a draw range farther from the camera than 400 × the size of its largest box (√ of its largest face) goes in shadow-only. Triangles the camera can still draw by distance alone (`--tri-report`, no frustum), `maps/monolith` (469,396 triangles): x1 70–91 % per viewpoint, x0.5 31–75 %, x2 88–95 %. `maps/pine_forest`: 100 % at x1 (its smallest models are ~1 m).

- **Frame time, x1 vs the build before** (headless 1920 × 1006, ultra, full 600-frame runs, 3 interleaved pairs, cool-down below 68 °C before every run, plugged in): frame +0.43 / −0.65 / +0.06 ms (median +0.06, noise level); geometry pass −0.34 / −0.43 / −0.10 ms (median −0.34 ms, −2.5 % of 13.5). The frame here is ~119 ms, of which geometry is 13.5 and vfog radiance 30.5, SSIL 16, ambient 13: the triangles it drops were worth a few tenths of a millisecond. Reports `benchmark/2026-11-08_022849` … `_032126` (local).
- **Look:** x1 changes 56–1758 of 1,440,000 pixels per viewpoint of `maps/monolith` (max 36/255; leaf and weed specks at 25–200 m), `pine_forest` none. x0 is pixel-identical to the build before.

## voxel-test at low, native 1366 × 768 (2026-11-14, machine C)

Machine C (HD 5500, Mesa 25.2.8, i5-5300U, Linux 6.8, plugged in), headless at 1366 × 768 (scratch build with the headless size changed in `main.c`, not committed), binary at 1fda860, `maps/voxel-test` (7,432 boxes, one surface shader `voxel.glsl`, 28 point lights: 23 with `fogEnergy` > 0, 2 street lamps with `shadow on`). Settings `preset = low` + `render_scale = 1` (so: AO off, bloom off, shadow 2048, fog step × 2, fog cache 0.5 m; **SSR stays on**: low doesn't change it and the map has it on). Cool-down below 63 °C before every run (runs end at 80–88 °C). Reports `benchmark/2026-11-14_2*`, `2026-11-15_00*` (local).

- **Full runs (600 frames):** spinning 74.0 ms (13.5 fps), GPU 64.0, CPU until finish 4.6 (R3D_End 2.9): GPU-bound ~14:1. Still camera (`_still`, looking down each viewpoint) 85.9 ms. Four 150-frame baselines spread 73.9–75.0 ms over 75 minutes.
- **Passes (spinning, all views):** lights 20.2 (Facades up / Diner ~28.5, Overview 5.0), vfog radiance 11.1 (Facades up 23.7), geometry 7.5, ambient (with the sun) 6.5, SSR 6.4, compose 3.3, fog + vfog compose 2.9, tonemap 1.8, FXAA 1.6, depth pyramid 1.4; frame − GPU total ≈ 10 ms (GPU idle between frames under `glFinish`: INTEL_MEASURE idle 11.8 ms median per frame).
- **INTEL_MEASURE per program:** point-light quads 24.8 ms (34 %, ~20.5 draws/frame; the 5 largest per frame are 66 % of it: #1 4.5, #2 3.8, #3 3.2 ms), vfog radiance 12.4 (17 %; top 5 = 80 %), `voxel.glsl` G-buffer (GL_EQUAL after the pre-pass) 8.6 (12 %, 239 draws), ambient 6.8, SSR 4.0, compose 3.3, depth pyramid 3.7.
- **Settings (full runs, 3 interleaved pairs, base 73.81 / 73.68 / 74.36):** `ssr = off` 63.21 / 63.37 / 63.09 (paired −10.60 / −10.31 / −11.27, **−10.7 ms, −14.5 %**: SSR 6.4 + compose 3.3 + 0.8 of the depth pyramid); `ssr = off` + `fog_step = 4` 59.53 / 60.35 / 60.00 (**−14.0 ms, −18.9 %**). Look: SSR off loses the lamp and neon reflections in the puddles; fog step 4 is hard to tell from the base in shots.
- **Screening (150 frames, one run each, base ~74.2):** volumetric fog off 61.7 (−12.5); SSR + vfog off 50.4 (−24); `fog_step 4` 70.0 (−4.2); no gain within ±1 ms: sun shadow off, shadow 1024, softness 0.5, distance fog off, FXAA off (+1.2), detail distance 0.5, `--no-profile`.
- **Map copies (screening):** all point lights removed 45.3 (−29: lights 20.2 → 0, vfog 11.1 → 2.5); point-light `fogEnergy 0` 65.5 (−8.7, vfog → 2.9); the 2 lamps without `shadow on` 69.8 (−4.4, nearly all in vfog: omni PCF per march step; lights −0.4); the 8 street lamps at `range 8` instead of 12: 65.3 (−10.2; lights −5.0, vfog −3.4; the street gets visibly darker); `voxel.glsl` reduced to a flat albedo 72.9 (−1.3, geometry −0.5); `sun.fogEnergy 0` 71.5 (−2.7); vfog fade off 71.3 (−2.9).
- **Why the lights cost so much:** `pass_deferred_lights` draws one full-resolution quad per light, scissored to the screen rect of its range sphere; only clip-boxed lights get the stencil mask (patch 23). `lighting.frag` has no early exit for pixels beyond the range (attenuation 0, full BRDF), and every pixel of the rect reads depth, normal, albedo, ORM and blends into two RGB16F targets: a range-12 lamp near the camera is a full-screen pass. Bandwidth-bound on shared DDR3, so the cost scales with lights × covered pixels, not with shader math.
- **Profiler glitch:** in one full run (`benchmark/2026-11-14_232820…`, Overview) one frame's GPU total came out as 2^64 ns: `r3d_draw.c:102` subtracts the two GL_TIMESTAMPs unsigned with no check for t1 < t0. Frame times are unaffected; the GPU total row of that view is.
- CPU profile not taken: `kernel.perf_event_paranoid` is 4 on this machine.

## Lights pass: discard unlit pixels, R3D patch 31 (2026-11-15, machine C)

Machine C as in "voxel-test at low" above, headless 1366 × 768, `maps/voxel-test`, `preset = low` + `render_scale = 1` (low has SSR off since 2026-11-15), `--bench-still --bench-views 1,3,4 --bench-frames 100`, 3 interleaved pairs (~9.5 minutes with cool-downs). Patch 31 discards pixels outside a point light's range, clip box or facing before the G-buffer reads, instead of blending 0.
- **Lights pass 32.3 → 14.5 ms (−55 %)**: Spawn 32.1 → 17.7, Facades up 31.7 → 8.4, Diner 32.9 → 17.2. Frame 76.1 → 58.3 ms (−23 %, pairs 2 and 3; pair 1 had a system stall in one run). Pixel-identical (87 shots, every map in `maps/` at four presets).
- **Rejected:** discarding the volumetric fog's per-light misses (`vfog_radiance.frag`): vfog radiance +0.9 ms, frame +1.3 ms (2 pairs). Discard in that shader costs more than the half-resolution zero writes it saves, likely because the discard makes every invocation of the shader pay for it, not only the missing rays (not investigated).
- What is left of the lights pass: the fragments still launched for the whole rect (a depth read each) and the full BRDF + blend inside the spheres. Next candidates (plan of 2026-11-15): a sphere proxy's back faces with a `GEQUAL` depth test, so surfaces behind a light's sphere never reach the shader; then, if needed, one tiled pass for all point lights (not pixel-identical: fp32 sum instead of fp16 blends).

## Patch 31 on maps/monolith: one program with a discard costs, two programs don't (2026-11-16, machine C)

The developer saw ~3 % lost on a GTX 1660 Ti on `maps/monolith` with patch 31's first version (one lighting program, discard switched by a uniform). `maps/monolith` has 291 lights, 290 with a clip box, so nearly all take patch 23's stencil mark, where that version never discarded. Machine C, headless 1366 × 768, low + scale 1, spinning, all 7 viewpoints, 150 frames, 2 interleaved pairs (~5 minutes): lights pass 2.02 → 2.67 ms (**+32 %**, pairs +0.56 / +0.73), GPU total +0.5 ms (+1.7 %), frame within noise. A program that may discard can't test stencil before the shader, so the marked lights ran on their whole rect again. With two programs (the plain shader for marked lights, the discard variant for the rest): lights 1.81 → 1.88 ms (+0.08), GPU +0.06, frame −0.01 ms; `maps/voxel-test` keeps its gain (lights −53 %, frame −20 %). Lesson: never put a discard into a program that draws under a stencil mask it also writes; compile a variant.

## Patch 31 on a desktop GPU, and the spot cone test (2026-11-15/16, machine B)

Machine B (GTX 1660 Ti, NVIDIA 615.71.09, i5-10400F, desktop), headless 1920 × 1006, `--quality ultra`, full runs (600 frames, spinning), 3 interleaved pairs per line. Pixel-identical throughout (every viewpoint of every map in `maps/`).
- **One program, discard by uniform (4a19f44) vs. the build before patch 31:** `maps/monolith` (291 lights, 290 with a clip box) frame 4.894 → 5.096 ms (+0.20, +4.1 %; pairs +0.19 / +0.23 / +0.18), lights 0.090 → 0.276 ms (×3.1, every viewpoint, Terrace 0.197 → 0.603); `maps/voxel-test` (28 point lights, 5 with a clip box) frame −0.08 ms (−1.1 %; pairs −0.07 / −0.08 / −0.09), lights 0.511 → 0.435 (−15 %; Terrace, near the marked ones, 0.525 → 0.557). The marked lights lost the early stencil test.
- **Two programs (dd1d299) vs. the same base:** `maps/monolith` lights 0.091 → 0.090 ms; `maps/voxel-test` lights 0.510 → 0.382 ms (−25 %, more than the one-program version: its 5 marked lights keep early stencil too). Frame times not quotable: Unity was running (GPU ~30 % busy at idle, base frames 5.15–5.44 ms where they had been ±0.01 the day before).
- **Spot cone discard vs. dd1d299:** on a scratch copy of `maps/monolith` with the spots' `clip` removed (162 unmarked spots) lights 0.112 → 0.096 ms (−14 %; Terrace 0.28 → 0.23, Tower 0.19 → 0.15); `maps/monolith` itself unchanged (all its spots are marked). On this GPU the whole lights pass is under 0.3 ms, so neither change moves the frame measurably; the gains matter on bandwidth-bound GPUs (machine C).

## Spot cone discard (71fd12c) on machine C (2026-11-16)

Machine C, headless 1366 × 768, low + `render_scale = 1`, against dd1d299, 2 interleaved pairs per line (~10 minutes for all three). Pixel-identical: 91 shots (every viewpoint of the three maps at four presets, yaw sweeps, `tests/models`, a reload) plus 28 on the scratch copy below.
- **Scratch copy of `maps/monolith` with the spots' `clip` removed** (still, Terrace + Tower, 100 frames): lights 13.30 → 10.91 ms (**−2.4 ms, −18 %**; pairs −2.10 / −2.67), frame 67.7 → 64.9 ms (−4.1 %).
- **`maps/voxel-test`** (no spot lights; still, viewpoints 1, 3, 4): lights 14.33 → 13.37 ms (−0.97, −6.7 %; pairs −0.96 / −0.97), frame −1.6 ms (−2.6 %). Not from the cone test, which never runs for point lights: the only other change is L computed before the normal read; likely the compiler's scheduling of the fetch (not investigated).
- **`maps/monolith`** (spinning, 7 viewpoints, 150 frames): lights +0.03 ms, GPU +0.02 ms (noise); frame +0.23 ms in both pairs with the GPU unchanged, so not the shader (B always ran second, at a degree higher).

## The paint grid: cost of painted materials (2026-11-21, machine A)

Machine A (RTX 4050 Laptop GPU, driver 615.71.09, Ryzen 7 7435HS, Linux 7.2.5-cachyos), plugged in; the developer's editor and the request coordinator were open during the runs. The paint-grid round (`docs/painting.md` §17) changed the paint stage: the half-texel clamp moved to the vertex stage (one more flat `vec4`, one `textureSize` there instead of per pixel) and grid faces' table texels hold the face's extent. Packages: scratch copies of `maps/monolith` with N painted concrete faces (+y, ±x, ±z of plain concrete boxes, a 1-texel checker at alpha 200, `paint_filter nearest`, one 4096-wide atlas): A = the build before the round (no grid), B = after it (`env paint.grid 24`). Full runs (600 frames), 3 interleaved pairs each.

| Exported game (`bench-export-ab`) | mean of paired differences | median | range |
|---|---:|---:|---:|
| N = 10 | −0.004 ms (−0.11 %) | −0.28 % | −0.026 .. +0.025 ms |
| N = 100 | +0.101 ms (+2.54 %) | +1.04 % | −0.060 .. +0.321 ms (pair 2 an outlier) |
| N = 1000 | +0.013 ms (+0.33 %) | −0.15 % | −0.022 .. +0.068 ms |

Editor, N = 1000 (`--bench --headless`, per-pass GPU table): geometry pass (where the paint stage runs) 0.463 → 0.464 ms (+0.001 ms, per pair +0.003 / −0.003 / +0.003); GPU total −0.022 ms (−0.70 %); frame −0.025 ms (−0.61 %). Within noise everywhere; per-view differences change sign between N (±5 %), i.e. noise.

## Spot fog cut to the cone (R3D patch 33; patch 32 on its branch) and the automatic depth pre-pass for plain materials (2026-11-23, machine C)

Machine C (Intel HD 5500, Mesa 25.2.8, i5-5300U), headless 1920 × 1006, ultra, screening runs (100–150 frames, spinning). Map: `maps/liverpool`, a local package that is **not in git** (`maps/*` is ignored): a stadium of 3 814 boxes (1 258 turned), 33 plain materials (no shader, no texture, no `alpha_cutoff` anywhere), 13 lights: 4 spots (range 150, outer 36°, `fogEnergy 0.05`), 5 unclipped lamp-post points (range 22, `fogEnergy` unset = 1), 4 clipped garage points; sun shadow 8192, volumetric fog, SSAO + SSIL on.

**Where the frame went** (7 viewpoints, 150 frames): 159 ms frame, 147 ms GPU; vfog radiance 62.4 ms (43 %; 92–100 ms at the viewpoints inside the spots' spheres, 22–27 elsewhere), geometry 16.8, SSIL 14.9, ambient 13.3, lights 12.6, SSAO 5.2, the fixed full-screen chain ~19, shadows 0 (static tiles, 0 updates). On/off sweep of scratch copies (4 viewpoints, 100 frames): spot fog 42.5 ms of vfog, lamp-post fog 9.4 (Start −25), sun fog 16–18; `alpha_cutoff 0` on every material: geometry 17.6 → 7.3 ms, pixel-identical; forest (615 pines) and grass (460 tufts) ≈ 0 ms of GPU. Spot `fogEnergy 0` (vfog 67 → 25 ms) is a look change (up to 22/255 on 92 % of the pixels at the pitch), not taken. The bench's *CPU until finish* drifted 8.8 → 23.6 ms over one session with nothing changed (shared CPU/iGPU power budget, inferred): on this laptop it can't attribute CPU cost; frame = CPU + GPU + ~3 ms in `--headless`, so that drift lands in frame time too: judge GPU changes by *GPU total* against the nearest base.

**The change** (patch 33 + `MaterialDrawMode` in `runtime/monolith_scene.c`), 2 interleaved pairs, viewpoints Start, Kop end, Garage, Road:

| | base | change | |
|---|---:|---:|---:|
| geometry | 17.4 ms | 7.0 ms | −60 % (the pre-pass) |
| vfog radiance | 66.8 ms | 57.9 ms | −13 % (patch 33; Start −17, Garage −16, Kop end ≈ 0, Road −4) |
| lights | 12.9 ms | 11.0 ms | −1.9 ms (comes with the pre-pass, cause unknown) |
| GPU total | 147.6 ms | 124.5 ms | −15.6 % (pairs −23.3 / −22.7 ms) |
| frame | 155.6 ms | 133.1 ms | −14.5 % (pairs −24.9 / −20.1 ms) |

Patch 33 saves less than a model of the march predicted (−23 of 42 ms): the skipped steps still loop (transmittance only). At Kop end most steps are inside a cone, so nothing is skipped there.

`maps/monolith` and `maps/voxel-test` (all viewpoints, 100 frames, 1 pair): no change beyond noise (monolith GPU 106.0 → 102.9, geometry 13.8 → 13.6; voxel-test GPU 139.7 → 140.8, geometry 9.80 → 9.78): most of their materials already say `alpha_cutoff 0`.

**Pixels** (`--shot` 1600 × 900 against the same tree without the pre-pass line). Patch 33 is pixel-identical: every viewpoint of `maps/liverpool`, its yaw sweep, low and medium, a reload and a paint stroke (the other maps' spots have `fogEnergy 0` and never run the new code). The automatic pre-pass changes pixels on the maps where some materials were already pre-passed and others weren't: the draw order of nearly coincident faces changes, so single pixels at the edges of thin emissive boxes (neon letters, window corners, a lamp dot in a window) flip, and bloom and SSR spread that by 1–2/255. Approved by the developer on 2026-11-26 after before/after images.

| View | changed px (of 1 440 000) | > 8/255 | > 32/255 | max |
|---|---:|---:|---:|---:|
| monolith 1 / 2 / 3 / 5 / 7 | 57 / 135 / 81 / 38 / 13 | 1 / 2 / 3 / 2 / 0 | 0 | 11 / 28 / 28 / 9 / 5 |
| monolith 4, 6 | 0 | | | |
| monolith 1 yaw 180 | 66 | 1 | 0 | 11 |
| monolith low v1 / medium v1 | 13 / 33 | | | 13 / 12 |
| voxel-test 1 / 2 / 3 / 4 / 6 | 19 900 / 23 241 / 16 285 / 1 188 / 34 288 | 200 / 385 / 185 / 9 / 389 | 25 / 75 / 53 / 0 / 55 | 66 / 78 / 68 / 26 / 73 |
| voxel-test 5 | 0 | | | |
| voxel-test 1 yaw 60–300 | 520 – 14 340 | | | 50 – 79 |
| pine_forest 1 yaw 240 | 1 | 0 | 0 | 1 |
| pine_forest (other views), liverpool (all), tests/models | 0 | | | |

**Not done on machine C, to check on another machine:**
1. `./build.sh --win` with zero warnings (no mingw-w64 here) and `python3 -I .claude/skills/shaders/check_r3d_shaders.py deferred/vfog_radiance.frag` (no `glslangValidator` here).
2. The same pixel picture there: shots of every viewpoint of every map in `maps/` and `tests/models`, base (the parent commit) against this commit. Expected: the table above (the numbers can differ per GPU; the places shouldn't: edges of emissive boxes in voxel-test and monolith, nothing elsewhere). Anything outside those places is a finding.
3. Patch 33 runs only with spot lights that have `fogEnergy > 0`; no map in git has one. Copy `maps/liverpool` over (or any map with a fogged spot) to see it: pixel-identical shots, lower vfog radiance where a view is inside a spot's sphere but looks past its cone.
4. Full runs (600 frames), interleaved A/B pairs: every map in `maps/` (the pre-pass can cost vertices on a material with very many triangles; `prepass off` is the per-material way out), and liverpool if copied.
5. `build/tools/leakcheck` (OK on machine C).

**Checked on this repo's editor machine (2026-11-27, applied onto main as patch 33):** items 1 and 5 done (`./build.sh --win` and the examples without warnings, `check_r3d_shaders.py deferred/vfog_radiance.frag` ok, leakcheck OK). Item 2 (base = the tree without these two changes): voxel-test as expected (viewpoints 1/2/3/4/6: 19 154 / 24 573 / 16 534 / 522 / 28 916 px, max 89/255; 5 unchanged), pine_forest as expected (yaws 180 / 240: 2 / 1 px, max 1), monolith on viewpoints 2–6 instead (15 / 76 / 385 / 24 / 2 px), tests/models, tests/rotated, tests/imports unchanged. **Finding: `maps/hysteria`**, not in the table above, changes on every viewpoint (11 / 2 342 / 561 / 6 px) and its yaw sweep (yaw 180: 28 413 px, 1 634 above 8/255, max 45/255): a thin band along the horizon (distant nearly coincident faces drawn in another order), awaiting the developer's look. Item 3: a copy of `maps/monolith` with its 162 spots at `fogEnergy 0.05`: patch 33 pixel-identical on every view tried (its only differences there are the pre-pass's).

## hysteria first test: VRAM, passes, grass keys (2026-11-27, machine B)

Machine B (GTX 1660 Ti 6 GB, driver 620.70.06, i5-10400F, Linux 7.3.4-1-cachyos), `--bench --headless`, 1920 × 1006, ultra, sun shadow 8192 / 100 m. **Screening runs only** (150 frames, 2 interleaved pairs), not full runs. Map: 177,957 boxes, 1,834,292 box triangles (grass 1,652,772 = 90 %), 127 materials, 66 lights (64 unshadowed house lamps, 1 shadowed point light, fire).

- **Frame:** Start 4.19 ms, Overview 3.91, Reference 4.31, Lake 4.98 (all 4.34; GPU 3.50 of it, CPU until finish ~0.8). House viewpoints (scratch copy with extra viewpoints): at the door 2.87, inside 2.83, aerial over the houses 3.64; the 64 lamps cost 0.06–0.22 ms in the lights pass. Sun shadow re-rendered 0 / 600 frames.
- **Passes (all four views):** geometry 1.34 ms, vfog radiance 0.79 (0.53 Start … 1.05 Lake; `length 80`, `stepSize 0.75`), ambient 0.24, fog compose 0.24, FXAA 0.20, lights 0.20, bloom 0.19.
- **VRAM** (nvidia-smi total, peak minus idle, `--shot` 1600 × 900): ~742 MiB. 8192² sun shadow ~245 MiB (shadow_size 2048: 494 MiB total); grass ~145 MiB (copy without the grass parts: 595 MiB).
- **64 shadowed room lamps** (scratch copy, `shadow on` on every house lamp, + the sun-ball light; `--shot` 1600 × 900, peak minus idle): old build +4.2–4.4 GiB; with R3D patch 34 (sized cubes, 312 MiB of them) +1.13–1.19 GiB, vs +0.74–0.75 GiB with no lamp shadows. Frame time not measured.
- **Grass `prepass off`** (4 grass materials): geometry −0.40 / −0.46 ms (Start / Lake, −27 %), frame −0.45 ms (−11 %), both pairs agree; pixel-identical shot (view 1).
- **Grass `instanced on`:** VRAM −195 MiB, load 876 → 361 ms, but geometry +0.30 / +0.33 ms and frame +0.3 … +1.3 ms (slower); 22 px differ of 1.44 M (normal quantisation). A VRAM-for-time trade, not a win on this GPU.

## Movable objects: still and swinging doors (2026-12-05, machine A)

Machine A (RTX 4050 Laptop, driver 615.71.09, Ryzen 7 7435HS), `--bench --headless`, 1920 × 1006, ultra, sun shadow 8192 / 100 m. Stream D of the pivots round (`docs/movable-objects.md`); the doors posed with `--pose`, swinging with `--swing 90` (a new pose every frame). Reports in the stream's worktree `build/linux/benchmark/2026-12-05_2025*`–`2034*`.

- **Maps without units (screening, 150 frames, 3 interleaved pairs, base = HEAD):** `maps/monolith` 8.293 / 6.587 / 6.770 ms base vs 7.601 / 6.985 / 6.567 new (paired −0.69 / +0.40 / −0.20); `maps/pine_forest` 6.357 / 6.727 / 6.560 vs 6.236 / 6.618 / 6.318 (−0.12 / −0.11 / −0.24). No change beyond this laptop's noise; no full run.
- **Large map** (a copy of `maps/monolith` + 20 door groups: panel, frame post, model, lamp; 2 lamps shadowed). Screening, 3 interleaved triples: stream A (groups static) 7.595 / 6.560 / 6.817, the 20 groups movable and still 7.258 / 6.896 / 6.941 (no cost), swinging 16.203 / 16.382 / 16.142. **Full pair:** still 6.749 ms, swinging 16.186 ms (+9.44 ms, +140 %): shadow maps 7.18 ms + shadow min/max 1.20 ms per frame (the sun tile drawn again in full every frame, plus the 2 shadowed lamps), CPU until finish 0.95 → 1.57 ms. **One** swinging door (screening, 2 pairs): 6.97 / 6.65 still vs 14.02 / 13.86 swinging (+7.1 ms): the cost is the first moving unit's (the full tile redraw), each further one adds ~0.1 ms.
- **`tests/pivots`** (screening, 3 triples): stream A 4.24 / 4.18 / 4.29, still 4.14 / 4.36 / 4.22, swinging 6.05 / 6.26 / 5.88 (+1.8 ms, +43 %).
- **Why:** R3D can't draw the units over a cached static depth (a shadow job clears and draws every caster), so a moving unit makes its maps be drawn in full. Options (the developer chooses): an R3D patch drawing only the units over a copy of the static layer (cost ≈ a layer copy + the units' draws, +128 MB VRAM for a second 8192² sun layer); updating the sun tile less often or only for units within `sun.range` of the eye; a lower-resolution layer for movable casters (also R3D).
- **The one-time stall** of making a group movable on the large map: 7–12 ms per group (log line `group "…" made movable in … ms`).

### With R3D patch 35: overlay shadow maps (2026-12-05, machine A, a faster clock state than above)

Same machine and setup; this session ran in a faster GPU clock state (the large-map copy still: 4.1 ms instead of 6.7), so compare only within it. A/B against a scratch build of the same tree that redraws the maps in full instead of the overlay (the path above).
- **Maps without units** (screening, 3 interleaved pairs, base = HEAD): `maps/monolith` 7.387 / 3.715 / 4.074 vs 4.280 / 3.762 / 4.219; `pine_forest` 4.124 / 3.971 / 3.931 vs 3.436 / 3.924 / 3.933: no change (the old path; refs.sh shots ALL-IDENTICAL).
- **Large-map copy, 20 door groups swinging** (screening, 3 interleaved pairs): full redraw 9.92 / 10.53 / 9.95, overlay 10.12 / 10.20 / 10.36, still 4.20 / 4.09 / 4.10. **Full pair:** full redraw 10.283 ms (shadow maps 4.74, min/max 0.55), overlay 10.055 ms (shadow maps 4.14, min/max 1.01): −0.23 ms, within noise. Two of the 20 lamps are shadowed and move with their doors, so their static cubes are drawn again every frame in both builds (the overlay adds its blit and draw on top).
- **One sun-only door swinging** (screening, 2 pairs): full redraw 7.37 / 8.01, overlay 6.82 / 6.80, still 4.07 / 4.22: the overlay saves ~0.9 ms of ~3.5. Sun shadow GPU: overlay 1.35 + min/max 0.89 ms vs redraw 2.71 + 0.35: the floor is the full-layer depth blit and the full-layer min/max reduction.
- **VRAM:** peak +405 MiB with the overlays (`nvidia-smi`, large-map copy, units vs none; includes the transient copy while the directional array grows from 2 to 3 layers); steady state one 128 MiB sun layer + 48 MiB per reached shadowed 2048 px cube.

### Patch 35 extended: the scissored overlay (2026-12-06, machine A)

Same machine and setup, one session, interleaved; three builds of the same tree: full redraw (no overlay), the first overlay (patch 35 as of 2026-12-05) and the scissored overlay. Screening runs (150 frames) unless marked.
- **Maps without units** (3 pairs, base = HEAD): `maps/monolith` 3.694 / 3.731 / 3.702 base vs 3.660 / 3.686 / 3.708; `pine_forest` 3.311 / 3.218 / 3.233 vs 3.565 / 3.168 / 3.332: no change (the old path; refs.sh shots ALL-IDENTICAL).
- **Large-map copy, 20 door groups swinging** (3 interleaved triples): full redraw 9.77 / 10.15 / 9.73, first overlay 9.87 / 9.96 / 9.86, scissored 6.55 / 6.63 / 6.59; still 3.83 / 3.82 / 3.82. GPU (run 1): shadow maps 4.51 / 4.07 / 1.98 ms, min/max 0.49 / 1.01 / 0.04 ms. **Full pair, scissored build:** still 3.834 ms, swinging 6.612 ms (+2.78 ms, +72 %); the earlier +9.4 ms (2026-12-05, other clock state) and +6.1 / +6.2 ms (full redraw / first overlay, 2026-12-05 later) are this case.
- **Per door** (2 pairs each): one sun-lit door 7.02 / 7.17 full redraw vs **3.91 / 3.92** scissored (still 3.84 / 3.81): +0.09 ms; three sun-lit doors 7.07 / 7.10 vs 3.95 / 3.96: each further door ~+0.02 ms; a door whose group carries a shadowed lamp 8.33 / 8.48 vs 5.18 / 5.19: +1.36 ms (the lamp moves, so its 2048 px cube is drawn again from every caster each frame). The 20-door case's remaining +2.8 ms is its two shadowed lamps.
- **VRAM:** as the first overlay (one 128 MiB sun layer, one cube per shadowed point light a unit reaches, loaded when a unit first reaches the map).

## Map variations (2026-12-09, machine A)

The variations round (`docs/variations.md`). Machine A: NVIDIA GeForce RTX 4050 Laptop GPU, driver 615.71.09, AMD Ryzen 7 7435HS, Linux 7.2.5-1-cachyos, on AC power; `--bench --headless`, full runs (600 frames), 1920 × 1006, ultra, `__GL_SYNC_TO_VBLANK=0`; interleaved A/B pairs, 4 each (6 for the campfire recheck). Base: a worktree of `d33495f` with the maps as before the round.

| A/B | A mean | B mean | Paired B − A |
|---|---:|---:|---:|
| hysteria: base / this build | 3.125 | 3.119 | −0.2 % (−0.054 … +0.053) |
| hysteria-whitespace: base / this build | 1.841 | 1.807 | −1.8 % (−0.075 … +0.018) |
| voxel-test: base / this build | 5.872 | 5.730 | −2.4 % (−1.090 … +0.583: this map swings ±1 ms run to run) |
| pine_forest variation 0: base (no variations) / this build (winter, blizzard prebuilt) | 3.581 | 3.478 | −2.9 % (−0.254 … +0.001) |
| monolith variation 0: base / this build (night prebuilt) | 3.551 | 3.529 | −0.6 % (−0.088 … +0.036) |
| pine_forest winter: flattened text / `--variation winter` | 3.261 | 3.383 | +3.7 % (−0.007 … +0.469) |
| pine_forest blizzard: flattened text / `--variation blizzard` | 3.529 | 3.617 | +2.5 % (+0.054 … +0.162): all of it in view 2's SSIL and fog compose (images 0 px apart) |
| … view 2 alone, 6 pairs: flattened / prebuilt | 4.472 | 4.401 | −1.6 % (−0.303 … +0.190): the +2.5 % was noise |
| … view 2 alone, 6 pairs: flattened / `--variation-build on-switch` | 4.719 | 4.564 | −3.3 % (−0.424 … +0.262) |
| monolith night: flattened text / `--variation night` | 4.094 | 4.111 | +0.4 % (−0.005 … +0.046) |
| pine_forest: variation 0 / winter | 3.712 | 3.612 | −2.7 % |
| pine_forest: variation 0 / blizzard | 3.566 | 3.572 | +0.2 % |
| monolith: variation 0 / night | 3.979 | 3.898 | −2.0 % (fewer lit sky pixels, the same draws) |
| pine_forest: no switching / `--switch-every 60` | 3.296 | 3.293 | −0.1 % |
| monolith: no switching / `--switch-every 60` | 3.734 | 3.721 | −0.3 % |

Loads (median of 3 `--shot --view 1`): pine_forest prebuild 96 ms + first frames 883 ms (the shader warm-up frame of the winter set) with 412 MiB GPU of the variations' own (winter 358: its own 8192 px sun tiles, sky, the campfire's cube; blizzard 54: its sky), on-switch 93 ms + 27 ms and the first switch to winter 164 ms; monolith prebuild 774 ms + 273 ms with 151 MiB (night: sky and two light maps; all 351 meshes and the sun tiles shared), on-switch 788 ms + 41 ms and the first switch to night 100 ms. A switch to a prebuilt variation logs 0.00 ms.

## Web export: the desktop unchanged, the browser's frame times (2026-12-12, machine A)

**Desktop A/B** (R3D patch 38 against HEAD, both with R3D built in their own tree, `maps/hysteria`, 6 interleaved full-run pairs in alternating order):

| | Frame (ms) | GPU (ms) | CPU in `R3D_End` (ms) |
|---|---|---|---|
| HEAD | 3.809 | 2.968 | 0.531 |
| patch 38 | 3.788 | 2.920 | 0.569 |

Frame time: -0.02 ms on average, single pairs from -0.37 to +0.38 (noise). The CPU figure still leans up by 0.04 ms (pairs -0.02 to +0.10, with other programs busy), although the per-frame code compiles to the same instructions and the whole run executes no more of them (28.0 to 33.2 billion user instructions against 28.4 to 29.1). On `maps/monolith` 4 pairs gave -2.6 % to +8 %.

Lessons: the control that counts is HEAD with its **own** R3D build (a base linked against another checkout's libraries differed by itself), and an `objdump` comparison of the objects finds in seconds what benches only hint at.

**Browser** (Brave 153 headless, ANGLE on OpenGL ES, 1600 x 900, viewpoint 2, still camera, 300 frames each ended by a `readPixels`; two rounds). Compare these only with other browser numbers: the camera, the size and the wait differ from `--bench`.

| Map | low | medium | high | ultra (ms) | First picture (s) | Memory of the browser's processes (MB) |
|---|---|---|---|---|---|---|
| monolith | 4.60 / 4.58 | 5.04 / 4.81 | 5.31 / 5.01 | 6.54 / 6.15 | 9.9 | 810 |
| hysteria | 3.54 / 3.44 | 4.52 / 3.55 | 3.98 / 3.85 | 4.22 / 4.00 | 6.5 | 883 |
| hysteria-whitespace | 1.98 / 1.85 | 2.24 / 1.99 | 2.74 / 2.52 | 3.30 / 3.27 | 3.8 | 536 |
| pine_forest | 3.18 / 3.18 | 3.49 / 3.43 | 4.33 / 4.50 | 5.12 / 5.67 | 3.0 | 662 |
| voxel-test | 2.82 / 2.80 | 3.74 / 3.76 | 4.17 / 4.05 | 4.99 / 5.02 | 3.9 | 517 |

First picture: from a local server, with an empty shader cache (a fresh profile); most of it is compiling shaders. Memory: peak of all its processes (PSS), without the GPU's. The test page reserved 256 MB for the program; an exported page starts small and grows.

## Sun shadow per preset: cascades and wide-edge taps (R3D patch 44, 2026-12-13, machine B)

Machine B: GeForce GTX 1660 Ti, driver 620.85.02, Intel i5-10400F, Linux 7.3.8-1-cachyos; headless 1920 x 1006, `--bench --headless`, full runs (600 frames per viewpoint), `__GL_SYNC_TO_VBLANK=0`, interleaved pairs with the order alternating each round. Base = 2e8452f (every preset: the map's 4 cascades, 32 taps), new = the presets scaled (ultra: the map's cascades / 32 taps, high 3 / 16, medium 2 / 16, low 1 / 8 as measured here; shadow map size as before). hysteria-whitespace, mean of 2 rounds (ms):

| Preset | GPU total base -> new | `ambient` | `vfog radiance` | Frame time |
|---|---|---|---|---|
| low | 1.652 -> 1.388 (**-16.0 %**) | 0.480 -> 0.291 (-39 %) | 0.390 -> 0.329 (-16 %) | 1.925 -> 1.632 (-15 %) |
| medium | 2.216 -> 1.864 (**-15.9 %**) | 0.726 -> 0.450 (-38 %) | 0.504 -> 0.418 (-17 %) | 2.679 -> 2.261 (-16 %) |
| high | 2.540 -> 2.224 (**-12.5 %**) | 0.728 -> 0.471 (-35 %) | 0.846 -> 0.789 (-7 %) | 2.876 -> 2.555 (-11 %) |
| ultra (3 rounds) | 4.721 -> 4.663 (-1.2 %) | 0.793 -> 0.778 (-1.9 %) | 1.744 -> 1.730 | |

monolith at ultra (3 rounds): GPU total 4.819 -> 4.824 (+0.1 %, noise), `vfog radiance` 1.495 -> 1.497. The min/max reorder (test the 2 x 2 tile cover before the four fetches) written for every shader cost the fog march +4.9 % there (1.568 ms; the march's footprint is almost always covered, so the branch only delays the fetches): it is limited to shaders with the wide disk. Earlier (patch 43, ambient pass, hysteria-whitespace 4096): 16 taps +0.11 ms, 32 taps +0.32 ms over 8 (GPU total +2.5 / +7.8 %).

**Low ships with 2 cascades** (the developer's choice after the images): low with 2 cascades against 1, both 8 taps, 2 interleaved rounds: GPU total 1.476 -> 1.523 ms (+3.2 %), `ambient` 0.290 -> 0.294; so low is about -13 % against base. Machine C (the integrated-GPU laptop) not measured yet: `sun-shadow-presets-check.md`.

Look: high and medium differ from base in 0.02 % of the pixels on average over every viewpoint (at most 0.20 % by more than 8 grey levels); low with a single map brings back the penumbra stripes near the camera (10.8 % of the pixels in the hysteria-whitespace repro view, 1.5 % on average).

## Full-res SSAO at low (R3D patches 48, 49, 2026-12-14/15, machine C)

Machine C (HD 5500, Mesa 25.2.8, i5-5300U, Linux 6.8, plugged in), headless 1920 × 1006, pine_forest, `--quality low --ao ssao` (SSAO on, SSIL off). Cool-down below 63 °C before every run. Reports `build/linux/benchmark/2026-12-14_2256*` … `2026-12-15_0020*` (local).

- **Patch 48 (5889f43) against its parent**, full spinning runs, 3 interleaved pairs: frame +10.05 / +12.27 / +12.04 ms (**+11.5 ms, +17.6 %**; 65.4 → 76.8 ms); SSAO pass 7.47 → 21.64 ms (×2.9); depth pyramid −0.98 (SSAO alone no longer needs levels above 1); ambient −2.74 (texelFetch instead of the upsample); untimed rest +0.38. Per view the new SSAO is nearly flat (16.6–23.8 ms): a full-screen cost (4× the pixels, level-0 R32F taps), not scene-dependent.
- **Fetches per pixel after patch 48** (code reading): ssao.frag 17 depth + 1 normal; each blur pass 3 depth + 3–4 normal + 3 AO; ambient 1. The blur is half the fetches.
- **Patch 49** (one centre-normal fetch in the blur, no clear before the vertical blur; pixel-identical), `--bench-still --bench-views 1,2 --bench-frames 100`, `--fx ssao.samples=16`, 3 pairs (screening): SSAO −0.73 ms (−3.2 %), frame within noise.
- **8 samples** (the low preset's `ssao_samples` since 2026-12-15, used only when SSAO is turned back on), same runs: SSAO 22.16 → 16.41 ms (−5.75 ms, −26 %), frame ≈ −6 ms. Halving the taps saves only a quarter: ~10 ms of the pass is the fixed part (centre fetches, the two blur passes, clears), the next place to look (e.g. the vertical blur folded into the ambient pass; not measured).

## The sun's far shadow map (R3D patch 50, 2026-12-15, machine B)

Machine B: GeForce GTX 1660 Ti, driver 620.85.02, Intel i5-10400F, Linux 7.3.8-1-cachyos; headless 1920 x 1006, `--bench --headless --bench-still --bench-frames 150` (**screening**, not full runs), `__GL_SYNC_TO_VBLANK=0`, ultra, one binary with `shadow_far = off` (a `--settings` file: the far map is still drawn once at the load, before the settings apply, and never pushed after) against on, 3 interleaved pairs. `ambient` (the only pass that reads the far map), mean of the pairs:

| Map, views | `ambient` off -> on | pairs | GPU total | Frame time |
|---|---|---|---|---|
| caravan-game 2, 4 | 0.386 -> 0.397 ms (**+0.011 ms**, +2.8 %) | +0.013 / +0.010 / +0.009 | +0.08 ms, noise (pairs +0.18 / +0.17 / -0.12) | noise (pairs +1.07 / +0.25 / -0.83) |
| monolith 3, 7 | 0.510 -> 0.530 ms (**+0.020 ms**, +3.9 %) | +0.019 / +0.021 / +0.020 | noise (-0.10 mean) | noise |

The cost is the pixels between 75 % and 100 % of the range (both lookups) and past it (the far map's alone, the cascades skipped; the min/max early-out decides most of them). The far map's own draw (the whole level, once per load and after an edit that reaches it) was not timed; the shadow min/max pass stays at 0.001 ms. Memory: one more layer of the layer size M (ultra 8192 / 4 cascades: M = 4096, 32 MB at 16 bit; low 2048 / 2: M = 1440, 4 MB) plus its min/max tiles (RG32F, (M / 16)^2 x 8 B: 0.5 MB at M = 4096).

## Runtime paint (2026-12-17, machine A)

The runtime-paint round (`docs/painting.md` §19). NVIDIA GeForce RTX 4050 Laptop GPU, driver 615.71.09, AMD Ryzen 7 7435HS, Linux 7.2.5-1-cachyos, `--bench --headless` full runs (600 frames per view), `__GL_SYNC_TO_VBLANK=0`, interleaved pairs. The machine changed clock state twice during the day (pine_forest 7.3 → 9.1 ms for the same binary; the example harness 2.6 → 5.5 ms): only paired runs taken back to back are compared.

**Opted in, nothing painted** (`--runtime-paint` against the same binary without it), relative frame time per pair:

| Map | Phase 1 (every material on its paint alias) | After the variation fix | After "bind on first paint" |
|---|---|---|---|
| monolith | +10.0 %, +12.0 % (its variation set built in full: +290 MiB GPU, 118 extra paint-alias compiles, vfog radiance +0.72 ms) | +1.5 %, +1.3 % (geometry 0.53 → 0.56 GPU ms) | 9.71 / 9.75, 9.03 / 9.04 ms (option / none): noise |
| hysteria | +1.0 %, +1.6 % | +0.6 %, +2.8 % (geometry 2.00 → 2.27 GPU ms) | four pairs +6.8, +0.5, −4.5, −0.1 %: noise |
| hysteria-whitespace | +0.4 %, −11.6 % | +0.2 %, +0.5 % | — |
| pine_forest | +5.6 %, +39.7 % (outlier) | +1.0 %, +0.8 % | — |
| voxel-test | +0.5 %, +0.4 % | −0.1 %, +0.4 % | — |

The cost left after the variation fix was the paint stage itself (a vertex `texelFetch`, three varyings, a flat test per pixel), largest on vertex-heavy hysteria; binding each material's paint alias only at its first paint removed it. Without the option every map stayed within noise of the HEAD build throughout.

**Stress** (`examples/08_runtime_paint` test build, `--paint-stress N --paint-stress-view 7` (grid boxes) and 2; 8 cm discs; a cold burst in the view's first timed frame, a warm one 120 frames later; the final build: CPU edge-only coverage, warm-up at load):

| N | Cold burst frame | Warm burst: calls + commit | Warm burst frame | Frames after |
|---|---|---|---|---|
| 100 | 14.7–15.0 ms | 0.16 + 0.8 ms | 7.4–7.7 ms | at the view's normal (~7 ms in that clock state) |
| 1000 | 18.6–22.4 ms | 1.35–2.5 + 2.4–5.7 ms | 12.9–17.9 ms | normal |
| 5000 | 31.6–32.8 ms | 6.3–6.6 + 4.2–4.3 ms | 26–28 ms (incl. the harness's 9.5 ms of raycasts) | normal |

Before the two fixes of the last step: cold bursts 160–200 ms at every N (R3D compiling the paint aliases' variants at their first draw, ~140 ms; a 1024² atlas uploaded as a zeroed image with mips, 4–13 ms each), warm paint calls ~3.5 µs per disc (16 anti-aliasing samples on every texel). The fixes: a hidden warm-up frame at load under the option, atlases cleared on the GPU, exact coverage only on edge texels (output bit-identical).

**Mip levels**: the CPU's 2 × 2 box filter over the dirty region against `rlGenTextureMipmaps` on a 1024² atlas with 40 marks: level 1 309 of 1705 painted texels differ (36 by more than 1/255, at most 3/255); rendered at 4–56 m the images differ by less than one level. The developer approved the CPU levels. Growth of a 2048 × 1024 atlas to 2048²: 35 ms (231 ms before carrying the CPU levels over).

## Flashlight and night vision (2026-12-21, machine A)

Setup: NVIDIA GeForce RTX 4050 Laptop GPU, driver 615.71.09, AMD Ryzen 7 7435HS, Linux 7.2.5-1-cachyos, 1920 × 1006 headless. One binary with and without `--flashlight --night-vision`, `maps/liminal_voxel/` (dark), `--bench-views 5,52,60`, camera spinning (the worst case: the flashlight's shadow map is drawn every frame). Still frames cost nothing more (frame reuse).

| Run | Off | On | Change |
|---|---:|---:|---:|
| screening, 150 frames | 5.509 ms | 6.082 ms | +0.57 ms (+10.4 %) |
| full pair, 600 frames | 5.545 ms | 6.296 ms | +0.75 ms (+13.5 %) |

Per pass (full pair, on vs off): flashlight shadow map 0.22 ms, lights +0.07 ms, bloom +0.04 ms (its composite is no longer fused into the tonemap pass while a POST screen shader runs, patch 10), untimed rest +0.09 ms (the night-vision pass). One pair only: a screening-level result.


## A lamp-heavy city map got slower: where it went (2026-12-24, machine A)

Machine A (RTX 4050 Laptop, driver 615.71.09, Ryzen 7 7435HS), `--bench --headless`, 1920 x 1006, ultra; `maps/liminal_voxel` against its own map of three days earlier (both on one binary, the old map given today's viewpoints: **8 viewpoints had been moved**, so the old reports' columns aren't comparable). Other programs kept the CPU busy (load 2-25). Screening, all 88 views: 6.80 -> 8.30 ms (+22 %): geometry +0.26 GPU ms (facade shader about 0.18 against a flat one, grass blades 0.05), rain +0.51 ("untimed rest"), SSAO + SSIL + ambient +0.10 (more surfaces, less sky), CPU in `R3D_End` +0.5.

- **The volumetric fog did not grow** (1.29 -> 1.31 ms). About 2 ms of it in the heavy views is the sun's march (`sun.fogEnergy 0`: 2.02 -> 0.02 ms); all lamps' fog together is below 0.05 ms.
- **Skipping lamps beyond `fadeEnd` in the fog pass** (up to 190 of 200 visible; exact): no measurable gain (their fragments exit early, the draws are cheap). Not kept.
- **Rain's cost** (then part of the scene runtime; since 2026-12-27 the maps' own code with the same shader): falling bands about 0.55 ms, wet surfaces about 0.2 (with the stage's copy), drips nothing measurable.
- **Kept (pixel-identical):** `Band` doesn't look up a column whose cell the ray passes too far from, and the two `OpenSoft` calls share their four cover texels: untimed rest 0.838 -> 0.735 ms (-12 %) in 3 interleaved full-run pairs on 6 views (-0.11, -0.09, -0.11); in one full pair over all 88 views only -0.04 ms (most views see less rain work), frame time within noise.

## Rain as map code instead of runtime code (2026-12-27, machine A)

Machine A (RTX 4050 Laptop, driver 615.71.09, Ryzen 7 7435HS), `--bench --headless`, 1920 x 1006, ultra, full runs, 3 interleaved pairs; before: commit abc12ce, after: the same shader and bake called from the maps' `runtime/rain.c`. Rain is in the "untimed rest" of the GPU table.

| Map (views) | untimed rest, before | after | frame time, before | after |
|---|---|---|---|---|
| `liminal_voxel` (1, 20) | 0.41 / 0.40 / 0.39 ms | 0.40 / 0.40 / 0.40 ms | 15.2 / 14.4 / 14.4 ms | 15.1 / 14.8 / 14.2 ms |
| `neon_district` (1, 3, 5, 7) | 0.51 / 0.70 / 0.59 ms | 0.54 / 0.72 / 0.51 ms | no result: the GPU's clock states moved both builds between 11 and 21 ms | |

No measurable difference. Cover map of `liminal_voxel` (1840 x 1540 cells): 130 ms before, 133 ms after; of `neon_district`: 8 and 10 ms.

## Levels of detail, chunk streaming, joined cells (2026-12-24, machine B)

Setup: GTX 1660 Ti, driver 620.85.02, i5-10400F, Linux 7.3.8-1-cachyos, 1920 x 1006 headless; other programs held 2.7 GB of video memory during the runs. "Before": commit 0c738de, which cut the view at 1000 m and hid small or far objects. "After" draws everything. Full runs, 2 interleaved pairs, 3 viewpoints each, camera spinning.

| | caravan-game before | after | liminal_voxel before | after |
|---|---:|---:|---:|---:|
| frame, ms | 8.90 / 9.00 | 6.19 / 6.13 (-31 %) | 11.15 / 11.09 | 11.21 / 11.19 (+0.8 %) |
| CPU until finish, ms (2nd pair) | 5.09 | 1.28 | 2.43 | 1.86 |
| GPU total, ms (2nd pair) | 3.85 | 4.79 | 8.62 | 9.40 |
| draw ranges in the map | 14165 | 2898 | 5068 | 1066 |
| box meshes in video memory, MB | 68 | 19-20 | 133 | 151-153 |
| process video memory, peak MB (one run) | 1364 | 1051 | 1283 | 1267 |
| load, ms (one run) | 640 | 606 | 1462 | 1356 |

The headless frame is CPU + GPU one after the other; a GPU-bound window gains less from the CPU part, and on liminal_voxel the GPU part alone is 9 % up: the geometry pass draws the props that used to be hidden (0.94 -> 1.72 ms).

**Joining sparse cells** (screening, frame ms): off / 64 / 256 / 1024 boxes: liminal_voxel 12.57 / 12.20 / 11.51 / 11.24; caravan-game 6.52 / 6.25 / 6.17 / 6.26.

**First level nearer** (`LOD_SIZE_1` 0.18 / 0.10 / 0.06 m, before joining): liminal_voxel 12.63 / 12.99 / 13.17 ms, its geometry pass 1.53 / 1.85 / 2.21 ms. Rejected.

**Weaker computers** (`weakpc`, 200 frames, 2 viewpoints, 2 pairs):

| Limit | caravan-game before | after | liminal_voxel before | after |
|---|---:|---:|---:|---:|
| CPU 40 % of one core, 2 CPUs | 17.35 / 16.76 | 7.36 / 7.22 (-57 %) | 15.23 / 14.92 | 13.89 / 14.03 (-7 %) |

Profile `low` (also GPU 3 x, 1536 MB of video memory; one run each, the new build with levels and streaming off / on): caravan-game 17.0 / 17.3 ms, liminal_voxel 39.0 / 39.6 ms: with the GPU as the limit the levels and streaming don't help the frame time on these maps.

**In flight** (`--bench-fly`, 600 frames): caravan-game 5.72 ms, worst frame 59 ms (47-64 ms in all builds that were flown); liminal_voxel 11.14 ms, worst 21.9 ms; at most 1.1 ms of building a frame.

## Texture compression, shared sun tiles, tighter mesh pools (2026-12-24, machine B)

Setup: GTX 1660 Ti, driver 620.85.02, i5-10400F, 1920 x 1006 headless, ultra. "Before": commit fcc7986. Screening runs (120 frames, 2 viewpoints), 2 interleaved pairs; other programs were running. Memory: the process's, from `nvidia-smi`, polled every 0.1 s.

| | caravan-game before | after | liminal_voxel before | after |
|---|---:|---:|---:|---:|
| GPU ms | 5.28 / 5.17 | 4.44 / 4.36 (-16 %) | 10.44 / 10.38 | 10.31 / 10.41 |
| Frame ms | 7.31 / 7.11 | 6.28 / 6.23 (-13 %) | 13.16 / 13.18 | 13.30 / 13.35 (+1 %) |
| Memory while drawing, MB | 1051 | 888 | 1283 | 962 |
| Memory peak, MB | 1051 | 888 | 1283 | 1102 |

liminal_voxel with `--uncompressed-textures`: 1090 MB, so the textures give 128 MB of its 321.

**A switch with one set of sun tiles** (caravan-game day / night, `--switch-every 40`): worst frame 39-54 ms before (each variation with its own tiles), 10-17 ms after (one run and a repeat of each).

**Loss of the BC7 encoder** (R3D patch 61) on the 50 textures of liminal_voxel, level 0, errors in 8-bit steps:

| | Textures | PSNR mean / worst, dB | rms mean / worst | Texels off by more than 8, mean / worst |
|---|---:|---:|---:|---:|
| colour | 25 | 48.3 / 42.4 | 1.06 / 1.94 | 0.16 / 1.31 % |
| occlusion, roughness, metalness | 10 | 44.9 / 40.4 | 1.53 / 2.43 | 0.89 / 3.11 % |
| normal | 15 | 46.8 / 34.5 | 1.44 / 4.82 | 1.88 / 20.0 % (a noisy carpet; the next 2.4 %) |

On screen (with against without compression): monolith 3 views, pine_forest 3, five close views in liminal_voxel's chapel: at most 0.016 % of the pixels differ by more than 8, PSNR 57-77 dB. The first encoder (mode 6 and 1 only) had 35-36 dB on textures with an alpha of their own.

Load: liminal_voxel 1.48 -> 1.85 s; about 30 ms per 1024 x 1024 texture, and the shader's first compile on a machine (~1.1 s) once.

## Far objects: dissolve and far draws (2026-12-24, machine A)

Measured on the branch `faster-loading-far-objects` before its merge. Its far draws were not taken (levels of detail do their work, the `project-history` skill); the loading, the queueing and the joined draws were.

Machine A (RTX 4050 Laptop, driver 615.71.09, Ryzen 7 7435HS), `maps/liminal_voxel` (300 806 boxes), 1920 x 1006, ultra. Before: ranges beyond their draw distance went in shadow-only. After: everything is drawn until it is 2 to 1 pixels high (R3D patch 58), box ranges beyond their draw distance through far draws. **Other programs loaded the CPU during all of it (load 6-22).**

- **Walks** (`--shot-walk`, 240 steps of 0.25 m, 1600 x 900; largest jump / all jumps, px): street 415 / 9 897 -> 3 / 12; the same without fog 613 / 13 175 -> 3 / 16; plaza 3 142 / 52 273 -> 67 / 1 413; roof 475 / 24 167 -> 26 / 613.
- **Frame time, 4 heavy views, 300 frames, 13 interleaved pairs:** median +5 %, single pairs -9 to +20 % (settled below, *The round's final numbers*). GPU total +0.2 to +1.0 ms of about 6.3, of which geometry +0.3 to +0.4 (it is the more reliable number here).
- **On the way** (screening): dissolve with no far draws +31 %; far draws per 32 m cell +7 to +14 %; one shadow draw per far draw instead of one per range, plain materials included, 64 m squares whose cells switch by themselves, table rows packed: each a further step down.
- **Load** (compiled, 7 single starts each, interleaved): wall 1.80 -> 1.86 s (+3 %), scene load 486 -> 504 ms. **Peak memory** 1 231 -> about 1 250 MB (+1.5 %). The index lists take about 19 MB of GPU memory; no file grows.
- **Prepared images on cards, by size only (not built):** at one texel per pixel at 55 m, 4 views, compressed: 32 MB for the prop cells of one street, 308 MB for the whole map; over the 24 MB allowed.

### Work per frame afterwards (R3D patch 59)

Same machine and views (5, 6, 33, 43), 300 frames, interleaved, **load 5-43**: compare the medians, not the numbers. "Before" = without far objects, "far" = with them, "now" = far objects with only the visible draws queued and draws joined; the same pixels as "far".

- **Where the CPU time went** ("far"): about 4 000 draws queued, some 1 200 of them drawn; queueing 0.45 ms, sorting 0.33, geometry pass 1.0, all of `R3D_End` 2.4.
- **3 rounds before / far / now:** frame 17.5 / 19.7 / 17.7 ms; far +12.5, +15.7, +8.1 % on before, now -6.2, +6.1, +0.3 %. CPU in `R3D_End` 2.16 / 2.37 / 1.76 ms. GPU geometry 2.10 / 3.10 / 2.88 ms: that part of the cost stays.
- **5 more rounds before / now** (load 11-43): frame -15.3, -7.8, +0.2, +46.5, -21.1 %.
- **4 rounds before / far / now on the final build** (load 18-27): frame 21.0 / 21.3 / 20.1 ms, now -0.8, -8.1, -3.4, +2.2 %. All 12 rounds: median -2 %, 10 of them at +2.2 % or less. The GPU still takes longer than before (GPU total +1 to +19 % in 10 of 12 rounds, geometry +0.7 to +0.8 ms), and a busy CPU makes the CPU saving look larger than it is: the quiet run below settled it.
- **Joining draws by itself** (those 5 rounds, off / on): CPU in `R3D_End` 5.0 / 3.7 ms, lower in 4 of 5.
- **A map whose far draws are grass** (2 views): its cost is triangles on the GPU, not draws. Frame +8.3 % (far +9.4 %; medians of 3); it used to end its grass at 43-56 m.
- **Not kept:** *the real meshes' faces sorted by direction too* (those looking away left out): 78 of 89 pictures changed, up to 20 000 pixels, because far faces that share a step of the depth buffer are won by the first one drawn. *The far shaders' values read per pixel instead of per vertex:* geometry -3 % on the grass map, GPU total +3 to +6 % on the large one. *Tighter object sizes:* exact sizes would put at most 0.3 to 1.4 % of the boxes in view below one pixel.
- **Load** (compiled, 9 interleaved starts): wall 2 277 -> 2 306 ms (+1.3 %; least 2 220 -> 2 253), box meshes 199 -> 237 ms, of which about half compiles 9 far shaders.

### The round's final numbers (quiet machine)

Machine A, load 3-11 and no other monolith running. "Start" = the build before the round, "now" = everything of it (loading, far objects, patch 59).

- **Whole start to a saved shot, `maps/liminal_voxel`, 5 interleaved runs, medians:** map text 7 506 -> 4 533 ms (-40 %), compiled 6 312 -> 2 140 ms (-66 %). Text: first read 1 158 -> 937, load 2 178 -> 1 329, first frame 3 640 -> 1 807 ms. Compiled: 544 -> 318, 1 508 -> 747, 3 581 -> 575 ms. The far objects' part of the compiled start: 2 067 -> 2 140 ms.
- **What it was:** one read instead of two; textures, box meshes, the collider BVH, sorting and hashing on threads; the sky-light volume (3.0 s of CPU-bound baking in the first frame) four boxes at a time, stored in the compiled map (+5.4 MB, +11.5 %), baked beside the renderer's start for map text.
- **Left in a text start:** the parser, about 850 ms with no single hot spot.
- **Frame time without and with the far objects, 600 frames:** liminal_voxel, views 5, 6, 33, 43, 5 pairs: 9.26 -> 9.20 ms (+0.2, -1.0, -0.8, -0.6, +1.3 %); GPU total 6.91 -> 7.53 ms (+9 %), geometry 1.07 -> 1.43, CPU until finish 2.36 -> 1.86 ms (-21 %). hysteria, views 2 and 4, 3 pairs: 4.38 -> 4.49 ms (+0.2, +2.5, +2.6 %), GPU total +5.5 %. The CPU saving pays for the GPU's part, so a machine whose GPU is the slower half gains nothing from it.
- **Peak memory:** text 1 225 -> 1 335 MB (+9 %), compiled 1 180 -> 1 270 MB (+8 %).

## Merge of the loading branch with the levels of detail (2026-12-24, machine B)

Setup: GTX 1660 Ti, driver 620.85.02, i5-10400F, 1920 x 1006 headless, ultra; a Unity editor was running beside it (one CPU core, part of the GPU). "main": commit 2f9ca47. "branch": `faster-loading-far-objects` (9c4517e). "merged": main with the branch's loading, late draws and joined draws, without its far draws.

Full runs, 3 interleaved rounds, 3 viewpoints, medians (ms):

| | caravan-game main | branch | merged | liminal_voxel main | branch | merged |
|---|---:|---:|---:|---:|---:|---:|
| frame | 5.72 | 6.87 | 5.60 (-2.0 %) | 11.81 | 11.26 | 11.61 (-1.7 %) |
| GPU, sum of passes | 4.44 | 4.56 | 4.43 | 10.05 | 9.74 | 10.07 |
| CPU per frame | 1.18 | not comparable | 1.07 (-10 %) | 1.78 | not comparable | 1.56 (-12 %) |

The branch still cuts the view at 1000 m, so on caravan-game it draws less of the map. Its bench report counts the CPU part differently.

Start to a saved shot, medians of 3 (caravan-game) and 5 (liminal_voxel) interleaved starts, and the process's peak video memory (`nvidia-smi`, one start each):

| | main | branch | merged |
|---|---:|---:|---:|
| caravan-game, text | 1 675 ms | 7 565 ms | 1 379 ms (-18 %) |
| caravan-game, compiled | 1 346 ms | 7 513 ms | 1 273 ms (-5 %) |
| liminal_voxel, text | 6 557 ms | 4 223 ms | 4 471 ms (-32 %) |
| liminal_voxel, compiled | 6 197 ms | 1 714 ms | 2 536 ms (-59 %) |
| caravan-game, peak | 870 MB | 1 131 MB | 704 MB |
| liminal_voxel, peak | 1 084 MB | 1 298 MB | 1 084 MB |

- The branch's 7.5 s on caravan-game: each variation had sun shadow maps of its own, and growing their array took up to a second per layer on this 6 GB card. main shares one set.
- caravan-game's 166 MB less: the sun's maps are now made before the variations' warm-up frame (`SunMapsLoad`). That frame used to draw without them, with warnings, so the first real frame still compiled shaders: 354 -> 12 ms.
- liminal_voxel's 0.8 s more than the branch when compiled: BC7 compression and the levels.

**Pictures:** merged against main: 0 pixels in 32 views of six maps (liminal_voxel with `TIME` frozen in its water shader: a shorter load shows the water at another moment).

**Dissolving what a level leaves out** (built on the levels, not kept). `--shot-walk`, `lod_pixels` 1 against 0, largest step-to-step change / all of them together, px of 1.9 million; "none dropped": levels that leave no box out, the best a dissolve could reach:

| Walk | Levels | + dissolve | None dropped |
|---|---:|---:|---:|
| caravan-game, from the hill, 60 m | 113 / 7 004 | 85 / 5 993 | 105 / 4 787 |
| caravan-game, over the town, 60 m | 106 / 4 477 | 107 / 4 438 | 33 / 1 347 |
| caravan-game, on the road, 200 m | 90 / 2 703 | 93 / 3 247 | |
| caravan-game, steppe, 130 m | 55 / 875 | 55 / 906 | |
| liminal_voxel, over the city, 60 m | 28 / 1 364 | 28 / 1 358 | 28 / 1 178 |

## Map requests: many pictures from one load, faster checks (2026-12-25, machine: RTX 4050 Laptop)

Setup: NVIDIA RTX 4050 Laptop 6 GB, driver 615.71.09, Ryzen 7 7435HS (16 threads), liminal_voxel, 1600 x 900. Other programs used 10 to 20 of the load average throughout; old and new ran in turns (pictures) or side by side (requests). "old": commit aae8205 with its skills.

| | old | new |
|---|---:|---:|
| 20 pictures (2 rounds old, 3 new), request queue paused | 103.4 / 99.0 s | 7.7 / 7.3 / 7.0 s |
| Reach check of the whole map | 100.0 s | 18.2 s |
| z-fighting check with `--before`, 4 real changes | 33 to 46 s | 4 to 9 s |

The 20 pictures are pixel-identical, the checks' reports the same.

Two past requests done again by fresh subagents, one run each (a sample: how a session goes about it differs from run to run):

| | small, old | small, new | large, old | large, new |
|---|---:|---:|---:|---:|
| Total | 3.5 min | 2.7 min | 21.1 min | 7.8 min |
| Model | 1.4 | 1.4 | 5.7 | 4.9 |
| Waiting (sleeps) | 0 | 0 | 3.0 | 0 |
| Pictures | 0.6 | 0.4 | 2.4 | 0.6 |
| z-fighting and reach check | 0.9 | 0.3 | 4.4 | 1.4 |
| Own scripts (some also ran a check) | 0.3 | 0.3 | 5.4 | 0.7 |
| Map loads (a loop counted once) | 17 | 9 | 20 | 17 |

25 requests of that day before the change, 837 min together: model 17 %, waiting 30 %, own scripts 18 %, pictures 15 %, z-fighting 7 %, dumps 5 %, reach check 4 %.

## Fog banks (2026-12-27, machine A)

`tests/fogbanks` (four banks) with two extra viewpoints, `--bench --headless --bench-still --bench-frames 150` at 1920 × 1006, 6 interleaved rounds, the fastest round per viewpoint. Other programs used the GPU during the runs, so single rounds were up to 30 % slower. The *fog banks* pass (march and compose), ms:

| View | ultra (18 steps) | high (14) | medium (10) | low (8) |
|---|---:|---:|---:|---:|
| inside a bank, filling the view | 0.83 | 0.72 | 0.68 | 0.44 |
| tree shadows through a bank | 0.55 | 0.59 | 0.37 | 0.35 |
| toward the sun | 0.36 | 0.29 | 0.26 | 0.24 |
| lake | 0.19 | 0.15 | 0.13 | 0.12 |
| from above | 0.16 | 0.12 | 0.11 | 0.10 |
| about 240 m away | 0.04 | 0.04 | 0.03 | 0.03 |
| out of view | 0 | 0 | 0 | 0 |

The *high* figure for the shadows is noise (more than *ultra* with fewer steps). The whole frame's GPU time inside a bank: 2.99 ms with the banks, 2.30 ms without (ultra).

- **Savings kept:** no noise lookup outside the shapes, and a lone bank read from its texture once a pixel. The picture stays the same (at most one level in 255).
- **Tried and dropped:** the shadow maps read at every second step, checkerboarded or not. It saved nothing measurable in these runs and put stripes or dots into thick mist, although the picture differed by only 0.36 % RMSE: **look at the pictures, an average hides a pattern**.
- **A map without banks costs nothing:** `pine_forest`, baseline against the change, 8 runs each in A-B-B-A order: 3.847 and 3.845 ms GPU at best, medians 4.150 and 4.072. A series that always ran the new binary first showed it 5 % slower in all six rounds: **alternate the order, not only the binaries**.

## Model levels that keep their shading (2026-12-27, machine A)

The levels' error counts normals, texture coordinates and lost area beside the shape. Base: commit 9e08d64. Full runs, 3 interleaved pairs, ultra, driver 615.71.09, base -> new:

| | neon_district | brick_works |
|---|---|---|
| frame, ms | 8.51 -> 8.37, 7.95 -> 8.02, 8.32 -> 8.49 | 5.86 -> 5.98, 5.88 -> 5.94, 6.06 -> 5.81 |
| *geometry* pass, ms | 0.81 -> 0.88, 0.82 -> 0.89, 0.82 -> 0.89 | 1.26 -> 1.31, 1.25 -> 1.30, 1.27 -> 1.28 |
| triangles, at most | +61 % | +17 % |
| load | +0.3 s (+7 %) | +1.6 s (+8 %) |

Frames don't differ beyond the noise; the geometry pass costs 0.01 to 0.07 ms more. Pixels that differ from full geometry: brick_works' worst view 63 386 -> 3 030; along 40 m of neon_district's street 14 763 -> 9 491 on average, largest connected patch 7 032 -> 1 024.

## Reflection probes (2026-12-27, machine A)

neon_district and a copy with nine probes along the street (all in reach), `lod_pixels = off`, full runs, 3 interleaved pairs, driver 615.71.09. Paired differences:

| | Frame, ms | Passes |
|---|---|---|
| ultra + probes, SSR on | +0.38, +0.40, +0.75 (about +4 %) | *ambient* 0.53 -> 0.71, *compose* 0.20 -> 0.29 |
| ultra, probes in place of SSR | -0.57, -0.60, -0.59 (-6 %) | *ambient* 0.53 -> 0.73, no *SSR* (0.66) or *compose* |
| low + probes | +0.26, +0.19, +0.29 (+5 %) | *ambient* 0.43 -> 0.63 |
| no probes in the map, against the base commit | +0.19, -0.24, +0.01 | *ambient* 0.508 / 0.512 / 0.511 -> 0.511 / 0.512 / 0.514 |

After the smaller box covers the larger and SSR shows only what is near the surface (same method, settings and machine; paired against the map without probes):

| | Frame, ms | Passes |
|---|---|---|
| nine street probes | +0.36, +0.34, +0.31 (about +3 %) | *ambient* 0.51 -> 0.65, *SSR* 0.85 -> 0.88, *compose* 0.19 -> 0.28 |
| the same + two rows of 12 small ones on the pavements (16 count at a time) | +0.61, +0.54, +0.51 (about +5 %) | *ambient* 0.51 -> 0.76, *SSR* 0.85 -> 0.89, *compose* 0.19 -> 0.28 |

- Memory: 4.2 MB a probe (`docs/reflection-probes.md`); `VRAM used` counts the whole GPU and swings by 150 MB between runs, too much to show it.
- Taking a probe: about 6 ms each in a warm run of neon_district, 55 ms each in the first frame after a load of the bench (nine: 0.49 to 0.51 s).
- **One ambient program for both cases cost maps without probes 0.02 ms** (0.505 -> 0.529, 0.513 -> 0.533, 0.512 -> 0.533), although the lookup is behind a uniform `if`: a branch not taken isn't free. Two programs (`NO_PROBE_BOXES`) brought it back.

## The potato preset (2026-12-27, machine A)

Screened on top of low, neon_district, per pass (the frame times jumped between two clock states): volumetric fog off saves 1.1 ms (*vfog radiance* 0.95, *compose* 0.14), a march step of x3 0.2 ms, `lod_pixels` 4 instead of 2 0.05 ms, no FXAA 0.1 ms (kept: every edge flickers without it), one 1024 px sun map about 50 MB and no time. Full runs, 3 interleaved pairs, neon_district with nine probes, low -> potato: 4.74 -> 3.30, 5.17 -> 3.31, 4.84 -> 3.23 ms (-31 to -36 %).

## Android export (2026-12-30, machine D)

`tests/phone`, viewpoint 1, 2400 x 1080, `phone-shot`, mean ms a frame (each until `glFinish`), the desktop's presets at full resolution:

| | potato | low | medium | high | ultra |
|---|---:|---:|---:|---:|---:|
| first build that drew | 371 | 443 | 565 | 632 | 889 |
| native cube map arrays | 224 | | 462 | | |
| and no sun min/max test | 160 | 246 | 282 | 318 | 579 |
| and clears where the target is drawn, ambient programs | 121 | | | | |

The phone's own presets (`MS_QualityPresetMobile`), the same way, two rounds:

| | potato | low | medium | high | ultra |
|---|---:|---:|---:|---:|---:|
| `tests/phone` | 29.2, 27.8 | 39.6, 38.8 | 59.2, 59.4 | 113, 110 | 290, 260 |
| pine_forest | 40.3, 45.1 | 52.6, 50.4 | 72.3, 73.0 | 137, 132 | 285, 293 |
| monolith | 57.5, 58.4 | 73.9, 73.8 | 95.9, 95.4 | 168, 176 | 355, 352 |

Frames a second of the running app: `docs/android-export.md` §14. The two methods don't agree frame for frame (the GPU's clock follows the load), so compare only within one.

**Towards 60 frames a second** (running app, `tests/phone`, viewpoint 1):

- The window itself with fewer pixels, scaled by the display's hardware, in place of the upscaling pass (single runs before, then after): potato 26.1 -> 29.0, low 20.6 -> 21.8, medium 13.7 -> 15.8 frames a second. Kept.
- Potato at a scale of 0.4 / 0.3 / 0.25 (viewpoint 1 is the default): 27.5 / 37.2 / 41.9. Not enough even at 600 x 270.
- Everything through R3D's forward shader in place of the deferred passes (all materials set to blend, potato, `phone-shot`): 1200 x 540 45.7 -> 79.3 ms, 960 x 432 28.2 -> 59.9 ms. Rejected; blending also turns off the depth writes, so a forward path made for it would do better than this.
- Not tried: a simpler renderer for phones (one forward pass with few lights, a simple shadow, fog in the same pass).

**The desktop is unchanged** (machine A, driver 615.71.09, pine_forest, ultra, full runs, 3 interleaved pairs, before -> after): 3.951 -> 3.978, 4.289 -> 4.147, 4.592 -> 4.664 ms (+0.7, -3.3, +1.6 %; both sides slowed down over the session).

## The web page as an Android app (2026-12-31, machine D; the browser on machine A)

`tests/phone`, viewpoint 1, 2400 x 1080, WebView 159, below 36 °C, one round (`low`: two): frames a second as the compositor counts them over 12 s, native / web app: potato 29.1 / 16.2, low 22.7, 21.5 / 15.3, 15.0, medium 15.0 / 9.3, high 8.2 / 4.5, ultra 3.3 / 2.1. Memory and start-up: `docs/android-web-export.md` §8.

**The web page on a computer** (Brave, 1920 x 869, the map as written, median ms between frames, 5 interleaved pairs, other programs on the GPU at the same time), before -> after: `tests/phone` 8.9 -> 8.0, pine_forest 7.3 -> 7.5. Runs of one page vary by up to 5 ms, so this rules out only a large slowdown.

**Not measured:** what R3D's copies of image levels cost in the WebView (there is no version without them that draws right).

## Lamps out of view: no shadow redraws for moving units (2026-12-31, machine A)

`docs/movable-objects.md` §5, "Out of view". Machine A: NVIDIA GeForce RTX 4050 Laptop GPU, driver 615.71.09, AMD Ryzen 7 7435HS, on AC power. Base: `d194e62`. A scratch copy of `maps/monolith` with one door group that carries a shadowed point lamp (range 5) on a floor of its own; `--bench --headless --bench-still`, full runs (600 frames), 3 interleaved pairs, ultra; `--pose` + `--swing 90` (swinging) or `--pose` alone (standing). ms per frame, means:

| Case | Base | Change | Paired differences |
|---|---:|---:|---|
| Door swinging, lamp out of view | 5.767 | 4.625 | -1.220 / -1.233 / -0.975 (**-19.8 %**) |
| Door swinging, lamp in view | 8.080 | 8.220 | +0.030 / +0.239 / +0.151 (+1.7 %: run order, below) |
| Door standing, lamp out of view | 4.285 | 4.322 | -0.136 / +0.341 / -0.093 |
| Door standing, lamp in view | 7.143 | 7.058 | -0.298 / +0.310 / -0.267 |

- GPU time of the shadow maps, swinging: out of view 0.800 -> 0.040 ms (the rest is the door's own sun shadow), in view 0.754 -> 0.757 ms.
- **Lamp in view:** the base ran first in each pair above. Four more pairs with the change first: -0.124 / +0.043 / -0.059 / -0.013 ms, so no change.
- Out of view the swinging door still costs +0.30 ms against the standing one (its sun shadow, and the frame that draws it).

## Draws behind large boxes (2026-12-31, machine A)

`submodules/mr3d/docs/occlusion.md`. Machine A: NVIDIA GeForce RTX 4050 Laptop GPU, driver 615.71.09, AMD Ryzen 7 7435HS, on AC power, 1920 x 1006, ultra. **Not a quiet machine:** a Unity editor was open and used about 6 cores and part of the GPU (load average 5 to 7 in the full runs, 10 to 15 in the first part), so absolute times are too high; the pairs were interleaved, their order swapped every time. Base: `aa7a1d2`.

**What hidden draws cost** (scratch build: per draw a GPU query over all viewpoints of a map says what no pixel shows). Share of the draws / triangles in view that are hidden, and how much of that the finished test finds:

| Map | Hidden, exactly | Found |
|---|---:|---:|
| `liminal_voxel` | 90 % / 83 % | 43 % / 39 % |
| `monolith` | 78 % / 44 % | 31 % / 11 % |
| `hysteria-whitespace` | 55 % / 25 % | 38 % / 25 % |
| `brick_works` | 51 % / 44 % | 48 % / 20 % |
| `voxel-test` | 39 % / 25 % | 28 % / 13 % |
| `neon_district` | 38 % / 12 % | 1 % / 1 % |
| `pine_forest` | 21 % / 16 % | 0 |
| `hysteria` | 18 % / 3 % | 0 |

Leaving out exactly the hidden ones took `liminal_voxel` (views 60, 104, 6, 33) from 15.4 to 8.9 ms (**-42 %**), `brick_works` (views 10, 4, 6) from 7.9 to 6.5 ms (3 pairs, 300 frames): the upper limit.

**The finished test, on against `--no-occlusion`,** one binary, full runs (600 frames), 3 pairs, ms per frame:

| Map | Off | On | Paired differences |
|---|---:|---:|---|
| `liminal_voxel`, views 60, 104, 6, 33, `--bench-still` | 21.242 | 19.037 | -2.137 / -2.241 / -2.237 (**-10.4 %**) |
| `liminal_voxel`, `--bench-fly` past 8 viewpoints | 19.490 | 19.048 | +0.556 / -1.763 / -0.120 (noise) |
| `brick_works`, all views, spinning | 9.185 | 9.301 | -0.176 / -0.109 / +0.633 (noise) |
| `monolith`, all views, spinning | 6.933 | 6.882 | +0.319 / -0.025 / -0.445 (noise) |
| `pine_forest`, all views, spinning | 6.229 | 6.228 | -0.035 / -0.016 / +0.049 |
| `hysteria`, all views, spinning (nothing hidden) | 5.725 | 5.742 | +0.084 / -0.018 / -0.014 |

- **Where it goes:** the GPU's geometry pass (`liminal_voxel` 10.51 -> 7.45 ms). The CPU stays even (5.05 -> 4.99 ms): what fewer draws save there, the test takes.
- **The test's own CPU time** (`liminal_voxel`, scratch timer): choosing and drawing 256 boxes 0.4 ms, 1 750 to 2 500 questions 0.5 to 1.1 ms. The first version took up to 10 ms at a load of 14. What brought it down: blocks of neighbouring candidates, the last frame's choice kept (1.05 -> 0.43 ms), 8 x 8 tiles, an early "seen" from a few points, and pixels only where the tiles leave it open (1.7 -> 1.0 ms).
- **Without the pause** (`OcclusionPays`) it cost 0.4 to 0.5 ms of CPU for next to nothing on `hysteria`, `pine_forest` and `brick_works` (+0.3 to +0.6 ms a frame in screening runs).
- **Buffer and boxes** (`liminal_voxel`, view 60, draws found hidden): 128 x 64 1 024, 256 x 128 1 743, 512 x 256 1 752 at 2.5 times the cost; 128 boxes 716, 256 1 743, 512 1 784, 1 024 1 865.
- What is hidden and not found stands behind many small boxes together, or has bounds much larger than itself.

## Sun shadow maps: reserved at once, compact layout (2026-12-31, machine A)

`shadow.size` 8192, 4 cascades. **Whole process, MiB of video memory** (`nvidia-smi`, first viewpoint). The new code saves without the setting too: the layers are reserved in one step instead of grown, and none exist while the sun shadow is off.

| Map | Before | New, `shadow_compact` off | On | Sun shadow off, before / new |
|---|---:|---:|---:|---:|
| `monolith` | 1103 | 901 | 737 | 963 / 701 |
| `hysteria` | 1011 | 886 | 722 | 852 / 590 |
| `pine_forest` | 830 | 836 | 678 | 830 / 540 |

**Time:** full runs (600 frames a view), three views, 3 interleaved rounds before / off / on, ms per frame, paired differences to before. No measurable difference:

| Map | Before | Off | On |
|---|---:|---|---|
| `monolith` | 4.763 | -0.021 / +0.014 / +0.048 | -0.013 / +0.011 / +0.032 |
| `hysteria` | 4.627 | +0.084 / +0.002 / +0.015 | +0.064 / +0.017 / +0.027 |
| `pine_forest` | 4.776 | -0.014 / +0.008 / +0.021 | +0.032 / +0.004 / +0.016 |
| `brick_works` | 6.557 | -0.022 / +0.004 / -0.036 | -0.039 / +0.006 / -0.002 |
| `liminal_voxel` | 12.844 | (-1.217) / +0.061 / +0.605 | (-1.140) / +0.023 / +0.029 |

- The first round's "before" run on `liminal_voxel` was slow by itself (the brackets): not a gain.
- **Flights** (`--bench-fly`, 2 rounds, worst frame in ms): `liminal_voxel` 33.0, 33.1 / 34.0, 33.6 / 33.8, 33.8; `brick_works` 11.3, 11.5 / 11.2, 11.6 / 11.2, 11.3. Tiles drawn: 162 in all three, and 11 / 11 / 10.
- **Load times** the same within their spread.
- **One tile per cascade needs probe pictures kept out of the camera's tiles:** a prototype without that drew 855 tiles instead of 64 on another flight over `liminal_voxel`, with worst frames of 50 to 56 ms.
- **The look, on against off** (pixels off by more than 8 / 24 of 255, worst view found): `monolith` 1213 / 0, `hysteria` 64 / 0, `pine_forest` 2 / 0, `brick_works` 684 / 8.

## Texture pack and texture streaming (2026-12-31, machine A)

`docs/streaming.md`. `brick_works` (1 414 MB of BC7 textures): full runs, 3 interleaved rounds, means; the flight is `--bench-fly` past all viewpoints at 40 m/s. The large map is generated (4 x 4 km, 756 000 boxes, 7 680 models, 4 808 MB of textures), compiled, one round, views of 300 frames.

| `brick_works` | Load s | Video memory MiB (whole process) | Frame ms, spinning | Frame ms, flight | Worst frame of the flight ms |
|---|---:|---:|---:|---:|---:|
| Before | 23.0 | 2664 | 6.10 | 6.18 | 14.3 |
| No pack | 23.0 | 2443 | 6.11 | | |
| Pack | 5.2 | 2436 to 2564 | 6.05 | 6.17 | 14.3 |
| Pack, streaming | 3.5 | 2073 (flight 2163 to 2291) | 6.21 | 7.15 | 15.1 |

| Large map | Load s | Video memory MiB | Frame ms | Frame ms, flight | Worst frame ms |
|---|---:|---:|---:|---:|---:|
| No pack | 121 (260 before the lamp fix) | the card is full | | | |
| Pack | 13.6 to 14.0 | 4900 (full) | 59.9 | 51.7 | 214 |
| Pack, streaming (limit 3 070 MB) | 3.6 to 3.8 | 2560 to 2910 | 13.0 / 13.7 | 14.2 | 158 |

- **It pays where the textures don't fit.** On `brick_works` most of the map is within reach of level 0: it saves memory and load time, and costs 0.15 ms a frame standing and 1 ms in a fast flight (CPU: 1.4 -> 2.2 ms).
- **The upload calls were the cost:** at first the flight took 9.1 ms a frame, worst 29 to 33 ms. 2.5 ms per upload were `glCompressedTexImage2D` changing a texture's size with level 0 first; the smallest level first takes a tenth. Mapping with `GL_MAP_INVALIDATE_BUFFER_BIT` cost 0.7 ms each (up to 18 ms for a new buffer), unsynchronized with a fence 0.002 ms. The first use of a `GL_STREAM_DRAW` buffer of 24 MB took 180 ms, of a `GL_STREAM_READ` one nothing.
- **Micro test, 2048 x 2048 BC7, ms of calls (median / worst):** redefined from 512 with level 0 first 1.64 / 4.44, smallest first 0.15 / 0.18, same size 0.01, new name with `glTexImage` 0.98 / 3.13, new name with `glTexStorage2D` 0.08 / 0.11 (cheapest, but every holder of the name would have to be told).

## Lamp shadow maps reserved at once (2026-12-31, machine A)

496 shadowed lamps: from over 100 s (stopped by the time limit, thousands of GL errors past 2 048 layers, those lamps without shadows) to 23 ms, no error. The array had grown by one lamp at a time and copied all earlier ones.
