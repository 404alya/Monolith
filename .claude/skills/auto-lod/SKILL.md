---
name: auto-lod
description: monolith's automatic levels of detail — merged box meshes by chunk, model meshes, chunk streaming, the lod_pixels setting. Use when far geometry costs too much, when choosing or debugging lod_pixels, when a model has too many triangles or simplifies badly (faceted, foliage), when something pops or disappears with distance, or before changing the level code.
---

# Automatic levels of detail

Nothing is authored in the map: levels are built at load from what the map and its models already hold. `lodPixels` (setting `lod_pixels`, default 1, `off` = full geometry) is the one control: a level is drawn where what it changes stays under that many pixels on screen.

## The three mechanisms

| What | Built from | Chosen per | Drops |
|---|---|---|---|
| Box levels | merged box meshes (region "Levels of the merged box meshes") | 128 m node (4 x 4 cells of 32 m), then 512 m node | boxes too small to see |
| Model levels | each static model mesh (MR3D's `r3d_lod.c`, region "Levels of the model files") | 128 m model cell and mesh, by the cell's largest instance scale | triangles whose removal stays under the error |
| Chunk streaming | level 0 of the boxes, built from the map's boxes | 128 m node, by distance | nothing: which geometry is in video memory |

Shared rules:
- A level is usable from `error x scale x render height / (2 tan(fovy/2) x lodPixels)` metres; the way back to the finer one is at 0.9 of that (no flicker at the edge).
- Shadow maps are drawn once and kept, so they are always cast by the full geometry: a frame that renders one submits the full meshes as shadow-only draws beside the levels.
- A level switches at once. Dissolving what it leaves out was tried and changed nothing measurable (`measurements.md`); check pops with `--shot-walk` (`docs/code/shotwalk.md`), which compares every step with `lod_pixels` 0.
- Model levels are only index ranges: the mesh's vertices are shared, so their cost is indices (under 100 % of the mesh's own) and load time (worker threads).
- Full meshes stay for: skinned models, painted groups, a surface shader that reads `POSITION` or `INSTANCE_*` in `vertex()`, movable units, and the editor's draw filter, 3D snip clip and transform preview. Picking, collision and dumps always use the full geometry.

## Chunk streaming

Region "Streaming of level 0" in `runtime/monolith_scene.c`. Levels 1 and 2 of the boxes are always in video memory: 24 bytes per visible face (an instance of one face of the unit cube). Level 0, the merged meshes at 168 bytes a face, is built per 128 m node while the camera moves:

- **Radius:** a node loads inside 1.25 x the distance level 1 takes over (at least the sun shadows' range) and is released beyond 1.5 x. So `lod_pixels` sets the radius too; `off` keeps everything.
- **Budget:** 1 ms of building a frame, nearest first, what is ahead before what is behind. 2 ms gave visibly more slow frames. `stream_budget` caps the megabytes; when it cuts into the level 1 distance, level 1 is drawn closer than its error allows (logged once).
- **Never a hole:** until all meshes of a node are there its level 1 draws, and casts its shadow. A lamp whose reach gains level 0 draws its shadow again.
- **Settling:** a reload, `--shot` and standing bench views build all they need at once (`MS_StreamSettle`); `--bench-fly` streams as in play. The first frame after `MS_Load` has all its box meshes, but only the nearest lamps' shadows and some textures.
- **Editing:** whatever reads or edits level 0 meshes calls `StreamAll` first: all resident, no streaming until the next load. New code that touches `DrawRange.mesh` of a merged range must do the same: a streamed range's mesh is empty.
- **Watch it:** `MS_GetStreamStats`, the log line `streaming on: ...` and the *Streaming* line of the bench report.

It pays with the size of the map. On a map that fits in the level 1 distance nearly all of level 0 stays resident and the levels come on top; there `stream_budget` or a larger `lod_pixels` is what saves memory. Textures are streamed on their own, from a texture pack and only when switched on (`texture_streaming`, `docs/streaming.md`); shadow maps and render targets aren't (the sun's maps have their own saving, `shadow_compact`): check what the memory goes to before blaming the boxes.

## Draw calls: sparse cells are joined

Ranges are cut by material and 32 m cell. Where a material has at most `CELL_JOIN` (1024) boxes in a 128 m node (else in 64 m), its cells become one range (`R3D_SortCellItems`): a draw call costs more than the few boxes finer culling would save. Every place that sorts `CellItem`s must go through it, or the live path and the draw index see other ranges than the upload made. A range keeps its cell in `DrawRange.cx/cz`: don't compute it from a box.

Don't lower `R3D_BOX_LEVEL_SIZE_1` (0.18 m) to make level 1 start nearer on a small map: 0.10 and 0.06 m cut draws and memory but cost more GPU time than they save (thin instances: 0.2 and 0.7 ms on a dense city), so the frame got slower.

## Draws behind large boxes

A static draw that stands completely behind the map's large boxes isn't drawn for the camera (`MS_RenderSettings.occlusion`, always on; `--no-occlusion` for A/B). Region "Draws behind large boxes" in `runtime/monolith_scene.c`, the test itself in `submodules/mr3d/docs/occlusion.md`. It must never change a pixel, so an occluder has to be **really drawn where it stands, on every pixel of its outline**. What new code has to keep:

- **A new way of taking a box out of the static draws** (a level that leaves out larger boxes, another object kind that takes boxes over, a filter): either `R3D_BeginBoxOccluders` returns 0 for the box in the same frame, or the test is off while it lasts (as in a transform preview, the draw filter, a 3D snip and a probe's picture). A level that leaves out boxes of `R3D_BOX_LEVEL_SIZE_2` (0.7 m) or more needs the limit in `OcclusionLists` raised with it.
- **A face that isn't in the mesh** (hidden by a neighbour) covers nothing itself: every new source of missing faces belongs in `R3D_BeginBoxOccluders`. Otherwise single pixels open along the edge where the two boxes meet.
- **A material that can leave pixels open** (a new cutout, dither or fade) must not be `MatDef.solid`.
- **A draw whose vertices can leave its bounds** must count as moving (`OcclusionMoves`, `OcclusionModelMoves`): it is then always drawn.
- **A new kind of static draw** asks `R3D_IsDrawSkipped` / `R3D_IsDrawSeen` with its bounds, once for `R3D_DRAW_SEEN` and `R3D_DRAW_LATE` alike, or it is missing from the shadows.

Check it with shots on and off (0 pixels), also after taking a large wall away live, by a variation and as a unit. The test pauses for 15 frames after one that hid too little to pay (`R3D_RateBoxOccluders`), so shots of such views compare nothing: check with a scratch build that has `OCCLUSION_PAUSE` 0. How much it finds: `hidden_draws` in `--tri-report`. It pays on large dense maps; open or small ones have next to nothing to hide.

## Check a model

`build/linux/monolith --inspect-model <file>` prints, per mesh, each level's triangles, error (model units; multiply by the instance `scale`) and switch distance. The load log has one line per model file: levels, triangles at level 1 and at the coarsest, build time.

Read it as:
- the error is not only distance: turned normals, shifted uvs and a blade's or leaf's changed area count too, as metres (`submodules/mr3d/docs/lod.md`, "Error"). A level with a large error on a nearly flat model is usually shading;
- error small next to the model's size and triangles about halving per level: good;
- "no levels": under 128 triangles, or nothing can be removed within the error limit;
- levels that barely shrink: see below.

## A model that simplifies badly

- **Faceted / flat-shaded** (every face has its own vertices): nothing can be collapsed without changing the shading, so the levels stay near the full count. Such models are usually cheap already; otherwise smooth the normals or decimate in Blender (`assets-and-licences`).
- **Foliage, cards, thin parts**: small separate pieces are removed whole, and a piece that changes its area by a fraction pays that fraction of its size, so levels of grass and crowns start far away. If it still shows, compare shots far away; if it shows, use a coarser-friendly model (fewer, larger cards), or accept `off` for the check.
- **Double-sided geometry on shared vertices** stays as it is.
- The error is measured at the original vertices and three points per triangle: look at the shots, not just the number.
- Changing how a map looks needs the developer's approval (`AGENTS.md`); levels at 1 px are meant to be invisible, larger values are not.

## Choosing lod_pixels

1 (the default, also in `ultra`): differences are a few pixels. `potato` / `low` / `medium` presets use 4 / 2 / 1.5. Raise it only when triangle count shows in the measurements; `off` for pixel comparisons against a build without levels.

For one run: a settings file with `lod_pixels = off` (or a number) and `--settings <file>`.

## Measuring

- `--tri-report <file>`: per viewpoint `triangles` (full) and `levels_triangles`. It follows the run's settings (`--settings`).
- Which part of the look a level changes: the same view with `--output-mode normal` and `albedo`, levels on and off. The normal view shows wrong shading that the lit picture hides, and it doesn't change with `TIME`.
- Pixel check: `--shot` with `lod_pixels = off` against the same shot with levels, and against the merge base. Run an unchanged binary twice first: some views differ by a few pixels on their own.
- Frame time: `--bench --headless` A/B (`benchmarking`); `--bench-fly` flies the viewpoints so levels switch on the way; `--bench-still` for one pose.
- A weak machine: `--limit-gpu`, `--limit-vram`, `build/tools/weakpc` (`docs/code/weakpc.md`).
- Vertex-bound scenes gain; a view that is near everything or fill-bound does not.

## Pitfalls

- R3D's mesh indices live in one global element buffer: a level is `indexOffset` / `indexCount` on a copy of the `R3D_Mesh`. Only the file's mesh owns the range: never unload a level copy.
- A level with no triangles must not be drawn with `indexCount` 0 (R3D would draw it unindexed): its `layerMask` is cleared.
- Paint meshes have their own vertices: a level's indices don't fit them.
- Anything that moves vertices in a shader, or draws other geometry than the file's, needs the full mesh.
- Sets of a variation and live reloads borrow model files: levels belong to the file and are built once.
