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
| Model levels | each static model mesh (`runtime/monolith_lod.c`, region "Levels of the model files") | 128 m model cell and mesh, by the cell's largest instance scale | triangles whose removal stays under the error |
| Chunk streaming | see below | | |

Shared rules:
- A level is usable from `error x scale x render height / (2 tan(fovy/2) x lodPixels)` metres; the way back to the finer one is at 0.9 of that (no flicker at the edge).
- Shadow maps are drawn once and kept, so they are always cast by the full geometry: a frame that renders one submits the full meshes as shadow-only draws beside the levels.
- Model levels are only index ranges: the mesh's vertices are shared, so their cost is indices (under 100 % of the mesh's own) and load time (worker threads).
- Full meshes stay for: skinned models, painted groups, a surface shader that reads `POSITION` or `INSTANCE_*` in `vertex()`, movable units, and the editor's draw filter, 3D snip clip and transform preview. Picking, collision and dumps always use the full geometry.

## Chunk streaming

(To be filled in.)

## Check a model

`build/linux/monolith --inspect-model <file>` prints, per mesh, each level's triangles, error (model units; multiply by the instance `scale`) and switch distance. The load log has one line per model file: levels, triangles at level 1 and at the coarsest, build time.

Read it as:
- error small next to the model's size and triangles about halving per level: good;
- "no levels": under 128 triangles, or nothing can be removed within the error limit;
- levels that barely shrink: see below.

## A model that simplifies badly

- **Faceted / flat-shaded** (every face has its own vertices): nothing can be collapsed without changing the shading, so the levels stay near the full count. Such models are usually cheap already; otherwise smooth the normals or decimate in Blender (`assets-and-licences`).
- **Foliage, cards, thin parts**: small separate pieces are removed whole, so crowns can thin out. Compare shots far away; if it shows, use a coarser-friendly model (fewer, larger cards), or accept `off` for the check.
- **Double-sided geometry on shared vertices** stays as it is.
- The error is measured at the original vertices only: look at the shots, not just the number.
- Changing how a map looks needs the developer's approval (`AGENTS.md`); levels at 1 px are meant to be invisible, larger values are not.

## Choosing lod_pixels

1 (the default, also in `ultra`): differences are a few pixels. `low` / `medium` presets use 2 / 1.5. Raise it only when triangle count shows in the measurements; `off` for pixel comparisons against a build without levels.

For one run: a settings file with `lod_pixels = off` (or a number) and `--settings <file>`. Write `off`, not `0`.

## Measuring

- `--tri-report <file>`: per viewpoint `triangles` (full) and `levels_triangles`. It runs before the command line's settings are applied, so it always uses the scene's default `lodPixels`.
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
