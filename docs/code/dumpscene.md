# `src/dumpscene.c`

`--dump-scene`, `--dump-scene-diff`, `--dump-entities`, `--dump-boxes` and `--dump-collision`: everything a map produces, one item per line, so map diffs stay checkable (diff two dumps).

Floats that come from geometry are C hex floats (`%a`, exact); a few human-readable values follow in decimal after a `#`.

## --dump-scene

The version line comes first:

```
monolith-scene-dump 1
map "<path>" format <n>
counts boxes <n> models <n> modelFiles <n> materials <n> lights <n> groups <n> colliders <n> [turned <n>] [barriers <n>] [shapes <n>] [fogbanks <n>] [probes <n>]
box <i> <minx miny minz maxx maxy maxz>  line <[path:]l> group <g> material <m>
    [rot <3 hex> center <3 hex> size <3 hex>]
modelfile <i> "<path>" loaded <yes|no> meshes <n> triangles <n> materials <n> bounds <6 hex>
model <i> file <f> line <[path:]l> group <g> material <m|-1> origin <o> collide <c> shadow <on|off>
      position <3 hex> rotationDeg <3 hex> scale <3 hex> translation <3 hex> rotation <4 hex>
      bounds <6 hex> colliders <first> <count> slots <N=m,...|->
collider <i> <6 hex>
material <i> "<name>" line <[path:]l> shader "<path>" unlit <on|off> [draw_distance <off|hex>] [collide off] [shadow off]
light <i> <point|spot|dir> line <[path:]l> position <3 hex> direction <3 hex> color r g b energy <hex> range <hex> shadow <on|off> [depthBias <hex>] [slopeBias <hex>] [clip <3 hex> <3 hex>]
sun direction <3 hex> energy <hex> range <hex> shadow <on|off>
fogzone <i> <6 hex: min, max> fade <hex> [fog.density <hex>] [fog.color r g b a] [fog.start <hex>] [fog.end <hex>] [fog.skyAffect <hex>] [sun.color r g b a] [sun.energy <hex>]
barrier <i> <6 hex: min, max> line <[path:]l> group <g> [rot <3 hex> center <3 hex> size <3 hex>]
fogbank <i> position <3 hex> size <3 hex> rot <3 hex> density <hex> color r g b soft <hex> noise <hex> <hex> drift <3 hex> line <[path:]l> group <g>
probe <i> position <3 hex> size <3 hex> rot <3 hex> eye <3 hex> fade <hex> line <[path:]l> group <g>
shape <i> <kind> center <3 hex> size <3 hex> [rot <3 hex>] bounds <6 hex: min, max> line <[path:]l> group <g> material <m>
note <i> "<text>" point <3 hex> [size <px>] [color r g b] [id <n>] line <[path:]l> group <g>
grouprec <g> "<name>" id <n|-> pivot <form> [<axes>] <3 hex> bounds <6 hex> entities <n>
movable <m> group <g|-> pivot <3 hex> bounds <6 hex> entities <n> line <[path:]l> copy <c>
```

**Pivots, group ids, movable units** ([movable-objects.md](../movable-objects.md) §7), only for a map with pivot data (a line's `pivot` or `movable`, a group's `id` or `pivot`), so every other map dumps as before: `counts` adds `grouprecs <n> movables <n>`; a `box`, `model`, `barrier` or `shape` whose line writes a pivot adds ` pivot <form> [<axes>] <3 hex>` (the form as written: `point` for `pivot x y z`, `center`, `face -x`, `edge -x -z`, `corner -x +y -z`; then the resolved world point at rest), and one in a `movable` line's unit ` movable <m>`; then a `grouprec` line per group (one per name, in the order of their first statements: id, pivot written or `default`, rest bounds, entity count) and a `movable` line per unit (the units of `movable` lines, then those groups have when the dump is written: pivot, rest bounds, entity count, the line and copy of its first object). A model line's ` pivot` goes before its `  #` comment.

**Lines of imported files.** `line <l>` is a line of the main map file. A line in a file the map imports (`docs/map-format.md` §2.10) prints `line <path>:<l>`, with the file's package-relative path (`line parts/lake.map:41`). So the dumps of a map without imports are byte for byte what they were before imports existed. The same holds for the `line` field of `--dump-entities`.

| Item | Notes |
|---|---|
| `box` | A turned box adds `rot`, `center` and `size` (its rotation and shape); its six numbers are then its world AABB. |
| `collider` | Model colliders only; boxes ≤ i < `shapeColliderFirst` (shapes and barriers follow them). |
| `barrier` | A `barrier` line's copy: its world AABB (its collider), then for a turned one its rotation and shape as for a box. A map without barriers has neither these lines nor `barriers` in `counts`, so its dump is as before. `--dump-boxes` never lists barriers. |
| `fogbank` | A `fogbank` line's copy, its defaults filled in. A map without banks has neither these lines nor `fogbanks` in `counts`, so its dump is as before. |
| `probe` | A `probe` line's copy, its defaults filled in; like `fogbank`, only for a map that has any. |
| `shape` | A `shape` line's copy (after the barriers): its kind, its box's centre and size (a plane's height 0), for a turned one its rotation as written, its world AABB (= its collider: a plane's reaches 0.01 m below it), source, group and material. A map without shapes has neither these lines nor `shapes` in `counts`. `--dump-boxes` never lists shapes. |
| `note` | A `note` line (editor-only text, [map-format.md](../map-format.md) §2.11): its text, point, the `size` / `color` / `id` it writes, line and group (the diff form: no index or line, the group by name). Only a text load has them (a compiled map stores no notes); a map without notes dumps as before. Notes are no entities: `--dump-entities` and `--dump-boxes` never list them. |

## Maps with variations

([variations.md](../variations.md) §6.2, §6.3.) Maps without variation data dump byte for byte as before. A map with variations is dumped as the scene of the variation it is loaded in lists it, so a dump of `--variation v` equals the dump of the `--flatten-variation v` text loaded plainly:

- **The present scene:** the objects `only` / `except` leave out (`MS_EntityPresent` false) are left out of every list (`box`, `model`, `light`, `barrier`, `shape`, entities, `--dump-boxes`), and every printed index is counted over the rest in map order: boxes, models, lights, barriers, shapes, entities, colliders (the present boxes, every model collider, the present shapes and barriers) and units (those with a present object). Model files are those the present models use, numbered in the order of their first use (`modelfile`, a model's `file`, an entity's `model`). The counts in `counts` (`turned`, `barriers`, `shapes`, `movables` too) are of the present scene, as is a group record's `entities`; pivot data is printed when the present scene has it.
- **Without `--variation`** (variation 0) the dumps add the map's variation data: `counts` ends with ` variations <n>`, and after the objects (and the group records and units) come, from `MS_DumpVariations`:

```
variation <n> "<name>" parent <p> env <k> materials <k> swaps <k> groupkeys <k> variants <k> only <k> except <k> [line <l>]
swap "<v>" [group "<g>"] "<from>" "<to>" line <l>
groupkey "<v>" "<g>" [shadow on|off] [material "<m>"] line <l>
varenv "<v>" <key> <value as the map writes it> line <l>
varmaterial "<v>" "<material>" line <l>
varies line <[path:]l> only|except "<v>"...          (a line's presence; a fog zone's: varies fogzone <i> ...)
varies line <[path:]l> variant "<v>" <keys>          (per variant: numbers rot scale origin model shape collide material shadow look bias pivot)
```

  The counts are what a variation changes itself: its `in … env` values, the materials it gives keys (`materials`), its swap lines, group keys, lines with a variant of it, lines `only` / `except` name it. The variants are described by what they set (the same from a compiled map, which keeps no text). `--dump-scene-diff` leaves out the `line` fields. `--dump-entities` adds ` varies <bits>` to an entity whose line differs in some variation (the OR of `MS_EntityVaries` over the variations: 1 presence, 2 geometry, 4 look, 8 shadow, 16 material).
- **With `--variation`** nothing of the variation data is printed, and `--dump-entities` writes the statement key of an implicit id as `~<8 hex>` when the entity's line differs in some variation (its text, and so its implicit key, differs in the flattened map): the comparison of the two dumps masks those keys. Explicit ids are printed as always and must be equal.

## --dump-entities

Writes the entities (`runtime/monolith_scene.h`, "Entities"), in map order:

```
monolith-entity-dump 1
map "<path>" entities <n>
entity <e> id <stmt as 8 hex digits>:<index> <explicit|implicit> <box|model|light|barrier|shape|fogbank|probe> <object index>
       line <[path:]l> copy <c> part <p> position <3 hex> rotationDeg <3 hex> scale <3 hex> model <file|-1>
       [pivot <form> [<axes>] <3 hex> [movable <m>]]
[group <g> "<name>" id <n> byid <g'>|id - pivot <form> [<axes>] <3 hex> entities <e,e,...|->]
```

Only for a map with pivot data (as above), every entity adds its pivot (the form as written, or `default`, and the resolved world point) and, in a unit, ` movable <m>`; then a `group` line per group (one per name) with its id and `byid`, the group `MS_FindGroupById` finds for that id (it must be `<g>`), its pivot and its entities. The entity dump is a `noGpu` load: a model's relative pivot resolves to its position there (its file isn't loaded), and a group holding a model has other bounds and so another default pivot; `--dump-scene` (a GPU load) shows both on the model's bounds.

## --dump-scene-diff

Writes the same items as `--dump-scene` without anything that shifts when lines are inserted or removed above them: no object, group, material, file or collider indices and no map lines.

- References are by name instead: `group "<name>"`, `material "<name>"` or `-`, `file "<path>"`, `slots N="<name>"`.
- A model lists only its collider count.
- `grouprec` and `movable` lines have no index; a unit names its group by name, and a line's ` movable` has no unit index.
- The first line is `monolith-scene-dump 1 diff`.

So the diff of two such dumps shows only the objects that really changed: an inserted model is one added line, not a renumbering of every later row.

## --dump-collision

Collision and picking of the loaded scene as text ([variations.md](../variations.md) §6.1: two loads of a map compared query by query). A GPU load in a hidden window (ray hits on models need their files' triangles).

```
monolith-collision-dump 1
map "<path>"
bounds <6 hex: the scene's bounds>
grid 48
probe <ix> <iz> <h> -|collider <c> <6 hex: its box> top <hex> walkable <0|1> bottom <hex>
down <ix> <iz> -|entity <e> dist <hex> point <3 hex> normal <3 hex>
across x|z <k> <h> -|entity <e> dist <hex> point <3 hex> normal <3 hex>
```

- The grid: 48 × 48 columns over the bounds' x z extent, column (ix, iz) at the centre of its cell.
- `probe`: per column a 0.6 × 1.7 × 0.6 m box standing at 5 %, 35 % and 70 % (h 0, 1, 2) of the bounds' height: `MS_FirstCollision` (`-`: none), the collider's box, `MS_ColliderTop` (with `walkable`) and `MS_ColliderBottom` over the probe's footprint.
- `down`: per column `MS_Raycast` straight down from 1 m above the bounds: the entity hit, the distance, the point and the normal.
- `across`: per row (x) and column (z) of the grid a ray from 1 m outside the bounds along +x / +z at 10 % and 50 % (h 0, 1) of the height.
- Colliders and entities are numbered over the present scene, as in the other dumps (a map with variations: what its variation leaves present).
- In the order above: probes and downward rays per column (iz outer, ix inner), then the rays across.
