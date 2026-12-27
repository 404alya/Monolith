# variations (test package)

The test package of map variations (`docs/variations.md`): every statement and key of variation data
in one small yard, so each phase of the variations work can prove a variation against its flattened text
(`--variation v` vs `--flatten-variation v` loaded plainly: box, scene, entity and collision dumps, the
triangle report and every viewpoint shot, from the text and from the compiled map).

Not a level to play: keep every line's purpose when editing it, and keep the variants' object counts.

## The variations

| # | Name | Parent | What it tests |
|---|---|---|---|
| 0 | `summer` | | the map as written, named (`variation 0`); lines `only "summer"` (a stool box, a spot light) |
| 1 | `winter` | | adds and removes objects (`only` / `except`: a snow drift shape, a snow roof in the camp, the pond's fog zone; a rock, the camp's stool gone); swaps a model file and grows it (the tree); moves and resizes a wall box, turns another; shadows: a tree's off (`variant … shadow off`), stone's off (`in … material "stone" shadow off`), a shadowed light's off, the sun lower (`in … env sun.direction`); collision: the pond's box becomes `ice` (`collide off`), a rock `collide none`, the pond's barrier lowered; env keys (one the map has no `env` line for: `sky.skyTopColor`); `in … material` (needles); swaps map-wide (grass to snow) and per group (the camp's wood); a group `material` key (the path); the `movable` door frozen; the imported camp's variants |
| 2 | `thaw` | `winter` | nested: winter plus its own changes; another sun direction, stone shadowed again, a turned wall straight (`no rot`), new stair numbers, the path's boxes wider, a light's `no depthBias`, snow swapped to slush (the ground stays snow: a swap applies once) |
| 3 | `night` | | relights the yard: the sun's energy and shadow off, exposure, the lanterns' group `shadow on`, a light only at night (`id 30 only "night"`, with a clip box), glass lit (`in … material "glass" emission …`), a waffle in another material, a shape turned into a cone, a spot light moved (all six numbers), the camp's lamp post moved |

The group `mist` holds the fog banks: one that each variation changes (place, size, density, colour, turn, noise, drift), one only in `winter` and a repeated pair that `night` leaves out. The camp has one more.

## Viewpoints

1. **Yard**: the whole yard: ground, walls, trees, lanterns, camp.
2. **Walls**: the walls that move, turn and lose their shadow; the stairs and the waffle.
3. **Camp**: the imported camp (its roof, stool and lamp post) and the door.
4. **Pond and path**: the pond (water, ice and its fog zone), the path boxes and the shape.

## Models

Copies of `maps/pine_forest`'s (`ASSETS.md`, sidecars in `models/`): `tree_pineTallC.glb` (summer) and
`tree_pineRoundC.glb` (winter's file swap), `rock_largeA.glb`, `lantern.glb`.
