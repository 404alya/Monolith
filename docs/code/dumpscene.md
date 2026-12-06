# `src/dumpscene.c`

`--dump-scene`, `--dump-scene-diff` and `--dump-entities`: everything a map produces, one item per line, so map diffs stay checkable (diff two dumps).

Floats that come from geometry are C hex floats (`%a`, exact); a few human-readable values follow in decimal after a `#`.

## --dump-scene

The version line comes first:

```
monolith-scene-dump 1
map "<path>" format <n>
counts boxes <n> models <n> modelFiles <n> materials <n> lights <n> groups <n> colliders <n> [turned <n>] [barriers <n>] [shapes <n>]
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
fogzone <i> <6 hex: min, max> fade <hex> [fog.density <hex>] [fog.color r g b a] [fog.start <hex>] [fog.end <hex>] [fog.skyAffect <hex>]
barrier <i> <6 hex: min, max> line <[path:]l> group <g> [rot <3 hex> center <3 hex> size <3 hex>]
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
| `shape` | A `shape` line's copy (after the barriers): its kind, its box's centre and size (a plane's height 0), for a turned one its rotation as written, its world AABB (= its collider: a plane's reaches 0.01 m below it), source, group and material. A map without shapes has neither these lines nor `shapes` in `counts`. `--dump-boxes` never lists shapes. |
| `note` | A `note` line (editor-only text, [map-format.md](../map-format.md) §2.11): its text, point, the `size` / `color` / `id` it writes, line and group (the diff form: no index or line, the group by name). Only a text load has them (a compiled map stores no notes); a map without notes dumps as before. Notes are no entities: `--dump-entities` and `--dump-boxes` never list them. |

## --dump-entities

Writes the entities (`runtime/monolith_scene.h`, "Entities"), in map order:

```
monolith-entity-dump 1
map "<path>" entities <n>
entity <e> id <stmt as 8 hex digits>:<index> <explicit|implicit> <box|model|light|barrier|shape> <object index>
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
