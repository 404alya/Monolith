# runtime-paint: test package

Not a level: a scratch package for runtime paint (`docs/painting.md` §19). One object of every draw kind,
laid out in rows on a 80 m platform over a 500 m ground slab, plain daylight, no fog. Scripted runtime paint
(`scripts/*.txt`, `monolith --runtime-paint-script`) lands marks on each kind near and far; the shots show
where. Used by the runtime-paint verification, `examples/08_runtime_paint` (copied as its `scene/`) and its
stress bench. Keep it small and self-contained.

## Scale and walkability

Player radius 0.3 m, eye 1.62 m. Objects are 1-3 m. The platform is x/z -40..40, top at y 0; the ground slab
below it (top y -0.05) is a single 500 m face (`MS_PAINT_TOO_LARGE`).

## Materials

| Material | What it is for |
|---|---|
| `free` | plain, no grid, no paint: merged boxes, turned box, stairs, `repeat`, shapes, the 500 m slab |
| `inst` | `instanced on`: the instanced box draw |
| `grid` / `gridp` | `paint_grid 16`; `gridp` also holds editor paint (`textures/paint/gridp.png`, box 40's top: a checker of 2 x 2 cells) next to `grid`'s box 41 with none |
| `editor` | free density with editor paint (`textures/paint/editor.png`: a ring on box 42's +z face) |
| `glass` | `transparency alpha` (blended pane) |
| `cutout` | `alpha_cutoff 0.5`, `cull none`, a leaf PNG with alpha |
| `glow` | emissive |
| `heavy` | a surface shader with three samplers (`shaders/samplers3.glsl`, textures of the package): refused at load, box 90 (`not-paintable`) |
| `noruntime` | `paint_runtime off`: runtime paint leaves it alone (no paint stage, no keys), box 91 (`not-paintable`) |
| `door` | the `movable` unit (id 70, hinge at its -x -z edge) |
| `default`, `pave` | the models' own look, the platform |

## What is where

| Row | Where | Kinds |
|---|---|---|
| A, z -8 | x -34..-1 | merged boxes (x -31..-29 and -34..-32.5), instanced boxes (x -27..-25, -23.5..-22.5), a turned box (x -19), `stairs` (x -14, 5 steps), a `repeat 3` row (x -9, -6, -3: each copy its own object) |
| B, z 4 | x -30..-5 | `shape` cube, sphere, cylinder, cone, capsule, plane |
| C, z 16 | x -30, -22, -14, -6 | models: the sedan (a palette: needs an unwrap, no sidecar: not paintable), `paintcube` (x -6: a 1 m cube whose faces have their own non-overlapping UV squares, even texel density: paints from its own UVs, no unwrap), `rock_largeA` (own UVs overlap, `models/rock_largeA.paintuv` sidecar), `tree_pineTallC` (palette UVs, needs an unwrap, **no sidecar**: not paintable) |
| D, z -24 | x -31..5 | box 40 (`gridp`, editor paint) and box 41 (`grid`, none) side by side at x -31..-27; box 42 (`editor`); the glass pane over a box; the cutout leaf; the emissive box; the movable door (id 70); box 71 with `variant "alt"` (taller in variation 1); box 90 with the three-sampler `heavy` material; box 91 (`noruntime`, x 13..15) |

## Viewpoints (`--view n`)

1 Overview, 2 Merged and instanced, 3 Turned and stairs, 4 Repeat, 5 Shapes, 6 Models, 7 Grid, 8 Editor paint,
9 Glass and cutout, 10 Emissive and movable, 11 Variation, 12 Far 190 m (the merged and instanced boxes from z 190, 40 m up), 13 Ground
500 m, 14 Three samplers, 15 Own UVs, 16 Runtime paint off.

## Scripts (`scripts/`, `--runtime-paint-script`, with `--shot --view n`)

| Script | View | What it checks |
|---|---|---|
| `merged_instanced.txt`, `stamps.txt`, `blends.txt`, `clear.txt`, `many.txt` | 2 | merged and instanced boxes; image stamps; the four blends; paint then `clear` (the second `print` equals the first, the shot equals the unpainted view 2); 400 paints into one region |
| `turned_stairs.txt` | 3 | the turned box (`ray`), two steps and a riser |
| `repeat.txt` | 4 | three copies of a `repeat`, one region each |
| `shapes.txt` | 5 | every shape kind |
| `models.txt` | 6 | rays from above onto each model: sedan (`not-paintable`), rock with sidecar (ok, two slots; the one in view), pine (`not-paintable`), paintcube (ok). Any `ok` is a model: the platform under them is `too-large`. View 6 frames the rock only |
| `ownuv.txt` | 15 | the cube with its own UVs: ok on every face, painted from its own paint UVs |
| `grid.txt` | 7 | a diagonal of 1-texel cells across the border of box 40's editor paint and box 41, an 8t heart stamp, a 6t square: cell edges meet |
| `editor_paint.txt` | 8 | paint into the map's own rectangle, `read` before and after |
| `glass_cutout.txt` | 9 | `transparency alpha` and the cutout (paint lies on them; their shadows don't change) |
| `emissive_movable.txt` | 10 | the emissive box and the movable door |
| `variation.txt` | 11 | box 71; also with `--variation 1` |
| `far.txt` | 12 | the same marks from 190 m (no z-fighting) |
| `refusals.txt` | 13 | `too-large` (the slab), `not-paintable` (the pine, the sedan, the three-sampler box 90, box 91 with `paint_runtime off`), `miss` (air, a wrong normal), `ok` (paintcube) |
| `growth.txt` | 2 | run with `--runtime-paint-atlas 256`: paints needing a larger atlas make it double (`growths` in `print`) |
| `full.txt` | 2 | run with `--runtime-paint-atlas 256 --runtime-paint-budget 1` (a default 1024 atlas alone is 9.3 MiB): the paints past 1 MiB say `full` |

