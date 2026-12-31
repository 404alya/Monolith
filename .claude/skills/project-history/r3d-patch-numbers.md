# Old R3D patch numbers

Until 2026-12-31 monolith kept R3D as a plain copy (`submodules/r3d`) and numbered its changes in a `patches.md`. They are commits of MR3D (`submodules/mr3d`) now. Older notes, measurements, code comments and commit messages still say "patch N": `git -C submodules/mr3d show <commit>` has its reason, change and checks. New changes get no number.

| Patch | Commit | Change |
|---|---|---|
| 1 | `f01b244d` | Fix the volumetric fog shaders failing to compile on AMD and Intel |
| 2 | `ca5236b5` | Volumetric fog: drop the shadow PCF taps whose result is discarded |
| 3 | `5f4749b0` | Volumetric fog: skip shadow lookups where all PCF taps must agree |
| 4 | `2b77b59d` | Fade fog and sun shadows by eye distance, not view depth |
| 5 | `741202a8` | Add a per-pass GPU profiler |
| 6 | `792802ea` | Add a depth pre-pass for the G-buffer pass |
| 7 | `74f60264` | Add caller-fitted (static) directional shadow maps |
| 8 | `495aff02` | Add baked sun visibility for the volumetric fog |
| 9 | `d2068c36` | Volumetric fog: move work that is constant along the ray out of the march |
| 10 | `1115ad63` | Trim post passes that only move pixels around |
| 11 | `e1c6d9d8` | Add baked world-space occlusion for the ambient light |
| 12 | `98ce753c` | Fix the model importer leaking uthash's table |
| 13 | `c72225a0` | Volumetric fog: fade the density out by distance from the eye |
| 14 | `8c1ac483` | Fix a hard line in the volumetric fog at 75 % of the sun range |
| 15 | `e8da1570` | Volumetric fog: fade the density in near the eye |
| 16 | `c6e52584` | Add a clip box per light |
| 17 | `07702359` | Make the draw order independent of heap addresses |
| 18 | `4c6eb0a2` | Fix the misspelled visibility enum |
| 19 | `1a732be9` | Skip framebuffer switches and clears that change nothing |
| 20 | `a6b50428` | Skip uploads of unchanged matrices and redundant depth/stencil state |
| 21 | `0c355fcb` | Grow the omni shadow array by one cube layer at a time |
| 22 | `26d3548f` | Cull and scissor clip-boxed lights by their box |
| 23 | `bdebd536` | Stencil-mask lights so hidden pixels skip the lighting shader |
| 24 | `ec428139` | Fuse the fog blends and skip an unread depth copy |
| 25 | `1ba8d7d6` | Light the sun and compose the scene in the ambient pass |
| 26 | `1ba8d7d6` | Light the sun and compose the scene in the ambient pass |
| 27 | `9d2157f2` | Add a caller-set draw sort key for surface shaders |
| 28 | `dd8bfea1` | Add a per-material opt-out of the depth pre-pass |
| 29 | `2eb34bc1` | Render sky and IBL cubemaps with blending off |
| 30 | `14383813` | Don't draw shadow-only meshes for the camera |
| 31 | `f8708162` | Lights pass: discard pixels the light does not reach |
| 32 | `87b99ab2` | SSAO and SSIL: read far taps from the depth pyramid |
| 33 | `11d2ea05` | Volumetric fog: march a spot light's cone, not its range sphere |
| 34 | `08888337` | Size point-light shadow cubes in four tiers |
| 35 | `4ba2b098` | Draw moving shadow casters as an overlay on the static shadow maps |
| 36 | `0be0bacc` | Bind a fallback texture to unused shadow samplers |
| 37 | `cf681eb5` | Delete a custom shader's programs only once |
| 38 | `61e2eaab` | Run on WebGL 2 |
| 39 | `b7b4ff49` | Web: fix raylib's default shader and batch setup |
| 40 | `a031ac81` | Rebuild the shadow min/max tiles with the fog off too |
| 41 | `5213b5e8` | Add cascaded sun shadow maps |
| 42 | `5213b5e8` | Add cascaded sun shadow maps |
| 43 | `5213b5e8` | Add cascaded sun shadow maps |
| 44 | `9f334cbd` | Make the wide-cascade tap count a hint; test min/max before its fetches |
| 45 | `b3866cec` | Sun shadow: min/max early-out over 3x3 tiles and per side of the cascade band |
| 46 | `10651ce9` | Volumetric fog: carry the sun cascade along the ray |
| 47 | `7081dfff` | Sun shadow: 2x2 quad mean in the ambient pass |
| 48 | `341f6459` | SSAO: full-resolution stratified sampling with a separable blur |
| 49 | `36fe7dd4` | SSAO blur: read the centre normal once |
| 50 | `8488aa57` | Add a far sun shadow map past the shadow range |
| 51 | `2e60d8f9` | Skip the sun shadow where distance fog hides the surface |
| 52 | `e4480bd2` | Add a baked sky-visibility volume for the ambient light |
| 53 | `6cbf00f6` | Sky visibility: leave out voxels behind a wall |
| 54 | `694ae019` | Look up the sun shadow out along the normal in the ambient pass |
| 55 | `b92a4b00` | Add a dim fill from clipped lights |
| 56 | `0d860573` | Fix model textures failing to load at random; report failures |
| 57 | `d42df792` | Reserve room for many meshes at once |
| 58 | `1e260d6e` | Add draws that dissolve with distance and draws over loaded meshes |
| 59 | `61b8d993` | Cut CPU work per draw: joined, deferred and partial draws |
| 60 | `83952bcb` | Grow large mesh pools by an eighth instead of doubling |
| 61 | `4c5172b3` | Compress textures to BC7 on the GPU at load |
| 62 | `6be6924b` | Add fog banks |
| 63 | `292ee26b` | Forget deleted cubemaps and free the geometryFade programs |
| 64 | `300302f6` | Add reflection probes with a box |
| 65 | `43e01fa7` | Skip lights whose rectangle lies off the screen |
| 66 | `37416938` | Keep the ambient pass within 16 textures for macOS browsers |
| 67 | `2c7a4a9f` | Run on Android phones with four render targets |
| 68 | `db890e27` | Run on Android as a native app |
