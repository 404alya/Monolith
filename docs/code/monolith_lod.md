# monolith_lod

`runtime/monolith_lod.h` / `.c`: automatic levels of detail for a triangle mesh. Plain C11 on libc and libm: no raylib, no R3D, no editor, no global state, so any thread can build any mesh. A level is only a new index list into the mesh's own vertices (all levels share one vertex buffer) and its error.

Used by `monolith --inspect-model` (the level table per mesh) and compiled into every program that compiles the runtime (the monolith build, the examples, exports). The scene runtime builds levels for the map's model files at load and draws them with them (`lodPixels`; `.claude/skills/auto-lod/SKILL.md`): up to 4 per mesh, index ranges after the mesh's own in R3D's element buffer, the vertices shared. Skinned models, painted groups and groups with a surface shader that reads `POSITION` or `INSTANCE_*` in `vertex()` stay full. Test: `./build.sh test lod` (`tests/unit/lod_test.c`).

## API

| Name | What |
|---|---|
| `ML_Mesh` | the input: `positions` (3 floats), optional `normals` (3), optional `uvs` (2), each with a stride in bytes (0 = tight); `vertexCount`; `indices` (`uint32_t`), `indexCount` |
| `ML_Options` | `ratios[]` + `ratioCount` (default 0.5, 0.25, 0.12, 0.05 of the input's triangles), `minTriangles` (128), `maxError` (0.15, part of the bounds' diagonal), `normalAngle` (2 degrees). A field left 0 takes its default |
| `ML_Level` | `indices`, `indexCount`, `error` (model units: how far the level is from the input in shape, shading and texture, below) |
| `int ML_BuildLevels(mesh, opt, out, maxLevels)` | fills `out[0..n-1]`, finest first, returns `n` (0 = none); `ML_ERR_INPUT` (index count not a multiple of 3, index out of range, position not finite) or `ML_ERR_MEMORY` |
| `ML_FreeLevels(levels, n)` | frees them |
| `float ML_SwitchDistance(error, pixels, renderHeight, fovyDeg)` | `error * renderHeight / (2 tan(fovy/2) * pixels)`: from that eye distance on the error covers at most `pixels` pixels |

## How it works

- **Welding.** Vertices at one position are one point of the topology. Those that also agree in uv and (within `normalAngle`) normal are one wedge.
- **Collapse.** A point moves onto a neighbour (no new vertices). The order: Garland-Heckbert quadrics plus how far the normals of its triangles would turn, over their area. So a bevel folds into the flat face beside it; the other way round the face's corners would take the bevel's normals and the whole face would be shaded round. It is allowed only when every wedge of the moving point finds its partner on a triangle of the collapsed edge, so a uv seam or hard edge is kept, with both sides together.
- **Refused:** turning a triangle by more than about 75 degrees, degenerate triangles, mirrored uvs, breaking the surface's topology. Points on non-manifold edges, and where two open borders meet, stay. Open borders and seams get extra quadric planes.
- **Small parts.** A separate part (by position) goes as a whole, smallest first, when that costs less than the next collapse; its error is its bounds' diagonal. Parts of one size leave in a scattered order, only as many as the level needs. A collapse never removes a part, and the last part stays.
- **Error.** The largest of these so far, in model units, so that one number says from which distance a level can be drawn. It never shrinks from one level to the next.
  - *Shape:* every removed point is kept with the triangle it lies nearest to; the distance to it.
  - *Shading and texture:* three points inside each input triangle remember the normal and uv the input has there, and are kept with their nearest triangle too. A turned normal counts as its chord times that triangle's width (a patch that wide is shaded wrong, and it stops showing where it is narrower than the pixels an error may cover). A shifted uv counts as the length the texture slid along the surface. Both are added to the point's distance (root of the squares).
  - *Coverage:* a part with an open border (a blade, a leaf, a card) whose area changed by a fraction f counts f times its size. Removing it is f = 1. Without this a clump of blades thinner than a pixel gets thicker or thinner while no border moves by a pixel.
  - *Removed parts:* their size.
- **Budget.** The queue's cost only estimates the error, and one collapse that measures badly would give the whole level its error. So collapses and removals above an error budget wait; when nothing below it is left, the budget doubles (from 1/1024 of `maxError` up to it).
- **Chain.** Each level continues from the previous one and must have at most 80 % of its triangles, else it is left out. No collapse or removal goes above `maxError`; when nothing more is allowed, the chain ends.
- **Order.** Each level's triangles are ordered for a 16-entry vertex cache (Tipsify). The output is deterministic.

## Limits

- The error is measured at the input's vertices and at three points per triangle, one way. The inside of a large triangle can be farther from the input than that (a vertex-free bulge or notch).
- Tangents aren't measured: a normal map can still turn a little where uvs and normals stay.
- Faceted (flat-shaded) surfaces can't be reduced where neighbouring faces have different normals.
- Double-sided geometry modelled as two layers on the same vertices is non-manifold and stays.

## Cost

About 0.5 s for 100 000 triangles (`-O2`, one core of a Ryzen 7 7435HS), four to five times what the shape alone took; the runtime builds on up to 8 threads.
