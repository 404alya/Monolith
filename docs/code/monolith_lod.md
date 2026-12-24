# monolith_lod

`runtime/monolith_lod.h` / `.c`: automatic levels of detail for a triangle mesh. Plain C11 on libc and libm: no raylib, no R3D, no editor, no global state, so any thread can build any mesh. A level is only a new index list into the mesh's own vertices (all levels share one vertex buffer) and its error.

Used by `monolith --inspect-model` (the level table per mesh) and compiled into every program that compiles the runtime (the monolith build, the examples, exports). The scene runtime builds levels for the map's model files at load and draws them with them (`lodPixels`; `.claude/skills/auto-lod/SKILL.md`): up to 4 per mesh, index ranges after the mesh's own in R3D's element buffer, the vertices shared. Skinned models, painted groups and groups with a surface shader that reads `POSITION` or `INSTANCE_*` in `vertex()` stay full. Test: `./build.sh test lod` (`tests/unit/lod_test.c`).

## API

| Name | What |
|---|---|
| `ML_Mesh` | the input: `positions` (3 floats), optional `normals` (3), optional `uvs` (2), each with a stride in bytes (0 = tight); `vertexCount`; `indices` (`uint32_t`), `indexCount` |
| `ML_Options` | `ratios[]` + `ratioCount` (default 0.5, 0.25, 0.12, 0.05 of the input's triangles), `minTriangles` (128), `maxError` (0.15, part of the bounds' diagonal), `normalAngle` (2 degrees). A field left 0 takes its default |
| `ML_Level` | `indices`, `indexCount`, `error` (model units) |
| `int ML_BuildLevels(mesh, opt, out, maxLevels)` | fills `out[0..n-1]`, finest first, returns `n` (0 = none); `ML_ERR_INPUT` (index count not a multiple of 3, index out of range, position not finite) or `ML_ERR_MEMORY` |
| `ML_FreeLevels(levels, n)` | frees them |
| `float ML_SwitchDistance(error, pixels, renderHeight, fovyDeg)` | `error * renderHeight / (2 tan(fovy/2) * pixels)`: from that eye distance on the error covers at most `pixels` pixels |

## How it works

- **Welding.** Vertices at one position are one point of the topology. Those that also agree in uv and (within `normalAngle`) normal are one wedge.
- **Collapse.** A point moves onto a neighbour (Garland-Heckbert quadrics decide the order; no new vertices). It is allowed only when every wedge of the moving point finds its partner on a triangle of the collapsed edge, so a uv seam or hard edge is kept, with both sides together.
- **Refused:** turning a triangle by more than about 75 degrees, degenerate triangles, mirrored uvs, breaking the surface's topology. Points on non-manifold edges, and where two open borders meet, stay. Open borders and seams get extra quadric planes.
- **Small parts.** A separate part (by position) goes as a whole, smallest first, when that costs less than the next collapse; its error is its bounds' diagonal. Parts of one size leave in a scattered order, only as many as the level needs. A collapse never removes a part, and the last part stays.
- **Error.** Every removed point is kept with the triangle it lies nearest to; a level's `error` is the largest such distance so far (or the size of a removed part). It never shrinks from one level to the next.
- **Chain.** Each level continues from the previous one and must have at most 80 % of its triangles, else it is left out. No collapse or removal goes above `maxError`; when nothing more is allowed, the chain ends.
- **Order.** Each level's triangles are ordered for a 16-entry vertex cache (Tipsify). The output is deterministic.

## Limits

- The error is measured at the input's vertices, one way. The inside of a large triangle can be farther from the input than that (a vertex-free bulge or notch), and uv or normal distortion isn't measured.
- Faceted (flat-shaded) surfaces can't be reduced where neighbouring faces have different normals.
- Double-sided geometry modelled as two layers on the same vertices is non-manifold and stays.

## Cost

About 0.1 to 0.2 s for 100 000 triangles (`-O2`, one core of an i5-10400F).
