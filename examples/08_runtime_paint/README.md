# 08_runtime_paint: painting on the level while the game runs

A game paints marks, scorches, footprints and pixel art onto the level's walls, floors, shapes and models
while it runs ([docs/painting.md](../../docs/painting.md) §19). The marks are on their surfaces: cut at the
face's edges, lit and shadowed with the material, drawn in the surface's own draw (no floating geometry,
no new draw), on the material's paint grid where it has one, and they stay for the session.

| In the game | What it does |
|---|---|
| `MS_Load(package, &(MS_LoadOptions){ .runtimePaint = true })` | every surface that can take paint gets a paint key at load; a game that never paints leaves it off and loads exactly as before. `runtimePaintAtlasSize`, `runtimePaintBudgetMiB`, `runtimePaintDensity` tune the memory |
| `MS_RaycastSurface(scene, origin, dir, maxDist, &hit)` then `MS_PaintHit(scene, &hit, &brush)` | paint where a ray hits (no second raycast); `MS_PaintAt(scene, point, normal, &brush)` paints at a world point and normal (a bullet hole, a footprint) |
| `MS_PaintBrush` | size in metres or texels, rotation, colour, blend (`MS_PAINT_OVER`, `_REPLACE`, `_ERASE` back to the map's own paint, `_MULTIPLY`), a disc or a square, or an `Image` stamp |
| the returned `MS_PaintStatus` | `MS_PAINT_OK`, or why nothing changed (`_MISS`, `_OFF`, `_NOT_PAINTABLE`, `_TOO_LARGE`, `_FULL`); never a crash |
| `MS_PaintRead(scene, &hit, &color)` | the paint at a hit (the only read-back; persistence is the game's) |
| `MS_PaintClearRuntime(scene)` | takes all runtime paint away: the map as it loaded, its own `paint` entries included |
| `MS_GetPaintRuntimeStats` | keys, regions, atlases, paints, the last upload |

The calls change memory only; the changed texels upload once, at the start of the next `MS_Draw`
(`MS_PaintCommit` does it earlier). A frame that paints nothing costs nothing extra.

The scene is monolith's test package `tests/runtime-paint` (an object of every draw kind, a grid
material, editor paint, glass, a cutout, a movable door, a variation), copied as `scene/` and compiled.
Built like an exported game: the runtime without its editor parts.

```sh
examples/build/linux/08_runtime_paint/runtime_paint                 # LMB paints, 1-5 brushes, C clears
examples/build/linux/08_runtime_paint/runtime_paint --view 7        # start at the grid viewpoint
examples/build/linux-test/08_runtime_paint/runtime_paint --shot ~/tmp-work/rp.png --auto --view 2
```

`--auto` paints a sweep of marks over the first 20 frames without input (the test build's `--shot` has
no mouse). The test build also has the paint stress bench of `tests/examples/harness.h`
([docs/code/harness.md](../../docs/code/harness.md)): `--bench <report.md> --paint-stress <N> [--paint-stress-view <n>]`
does a cold burst of N paints in the first timed frame of that viewpoint and a warm one 120 frames later, and reports
each burst's calls, upload and frame times, and the frames after it, separately.
