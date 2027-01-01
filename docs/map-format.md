# Map packages and the map format

Short version for people: [docs-simple/map-format.md](../docs-simple/map-format.md).

Everything inside a map package: the folder layout, the design brief (`MAP.md`) and the `.map` file format. You can write and edit maps by hand with any text editor while monolith runs: it reloads the map on every save. The complete reference, [code/monolith_scene.md](code/monolith_scene.md#map-format-reference-map) (kept beside the parser, `runtime/monolith_scene.c`), is authoritative where this page and the code differ. Examples come from the two maps the project was built with: `maps/pine_forest` (in this repository) and the monolith map `maps/monolith` (kept outside it). "Patch N" refers to a local R3D change ([glossary.md](glossary.md)). Exporting a map to your own program: [export.md](export.md).

## 1. Map packages and the design brief

### 1.1 Package layout

```
maps/<name>/
├── <name>.map     geometry, models, materials, lights, environment, spawn, viewpoints (format 4)
├── MAP.md         the design brief: the map's style and rules (read first on every request)
├── shaders/       surface shaders the map's materials use (e.g. maps/monolith/shaders/concrete.glsl), and its code's screen shaders
├── runtime/       the map's own C code (map.c) and the generated header of its ids (map-code.md); optional. Not the repo's runtime/
├── models/        model files (+ the .bin / textures a .gltf names), each with a <file>.asset.md sidecar
├── textures/      textures (PNG, JPG; HDR panoramas for the sky)
├── parts/         imported map-text files (§2.10), map text only, subfolders too
├── gen/           the package's scripts and their data files (generators, plans); not map content
├── brief/         the design brief's topic files, brief/<topic>.md (§1.2)
├── ASSETS.md      every external file: source URL, author, licence (+ URL), date, sha256, changes
├── .gitignore     *.mapb, *.mapt and draw.ini: what the package holds that is not map content
└── .git/          the package's own git repository: its history, one commit per request
```

- **A package is a git repository of its own.** `--new-map` makes it one with a first commit, and every request that landed is one commit there, one per part for a long one (made by the request queue, with the request's id and final state in the message), so `git -C maps/<name> log` reads what each request did and `git -C maps/<name> revert <commit>` takes one back; each request's bundle also holds the change as `map.patch` ([request-queue.md §4a](request-queue.md#4a-the-maps-history-one-commit-and-one-patch-per-request)). The package `.gitignore` leaves out `*.mapb` (the compiled map, build output) and `draw.ini` (the draw mode's UI state, rewritten by the editor): a nested repository doesn't inherit the main repo's `.gitignore`. A package the main repo tracks (`maps/pine_forest/`) is not a repository of its own: its requests get a `map.patch` only. A package without a repository gets one at its first request.

- Every path in a map file is **relative to the package root** (the folder of the map file). Absolute paths and `..` are rejected, so a package can be copied anywhere (and exported, [export.md](export.md)).
- `--map <path>` takes a package folder (it loads `<folder>/<folder name>.map`, else its only `.map`) or a `.map` file. A single `.map` file outside a package loads too; its folder is its root.
- Hot reload watches every file the package uses: the map, shaders, textures, panoramas, model files and the files a model file names.

### 1.2 `MAP.md`: the design brief

Free-form Markdown with these sections (the `--new-map` template has them): *Style and mood*, *Scale and walkability* (player, steps, headroom, typical dimensions, routes that must stay walkable), *Materials and palette* (each material and what it is for, colours, how dark or bright albedos may be), *Lighting and atmosphere* (sun, sky, fog, lights, and why), *Rules for new content* (boxes or models, how models are restyled, polygon and texture budgets), *Groups and landmarks*. Examples: `maps/monolith/MAP.md` (brutalist, boxes only, one procedural concrete shader), `maps/pine_forest/MAP.md` (stylised low-poly, models restyled to a flat palette).

`MAP.md` is read before every request, so it stays short (at most 400 lines or 40 KB): style, rules, coordinates and an index (*Topic files*) that says which `brief/<topic>.md` to read for which work; the details live in those files. The package folders `gen/` (scripts and their data) and `brief/` are no map content: the loader never reads them and `--export` copies neither.

The brief is what keeps a map consistent: every request on the map is carried out in its style, and it is updated when a request adds a landmark, a group or a material.

- **New maps.** `monolith --new-map <name>` creates `maps/<name>/` (an argument with a `/` creates the package in that folder instead, e.g. a scratch draft): a 200 × 200 m ground slab (group `ground`), the plain grey `"default"` material, the built-in environment written out as `env` lines (daylight), a `spawn`, two viewpoints, empty `shaders/ models/ textures/`, an empty `ASSETS.md`, the package `.gitignore` and a `MAP.md` **template** with placeholders, and makes the folder a git repository with one commit (`Create <name> with monolith --new-map`; without git, without a git identity, or in a folder inside another repository's work tree that doesn't ignore it, the package is still created, with one warning line saying what to run). Fill in the brief yourself, or send a first request that describes the map ("a foggy pine forest at dusk", "a neon market street at night, wet asphalt, stalls on both sides"): the session writes the brief from it and then builds to it. In an AI session in this repository, `/new-map <name> <description>` does both first steps at once: it runs `--new-map`, writes the brief from the description and sets the `env` lines and the `"default"` material (the ground) to match, without building any geometry; `/new-map <name>` alone is the same as `--new-map`.

### 1.3 Format versions

The current map format is **4**, and it is the only one monolith reads. Every map starts with the format line `monolith 4` as its first statement (comments and blank lines may come before it); a file without it counts as format 1.

**An older map** is refused when it loads, with a message that names the map and the way out:

```
maps/old/old.map:1: map format 2 is older than this monolith (4): run /migrate-map maps/old/old.map … (docs/map-format.md §1.3)
```

To bring it to the current format, run `/migrate-map <package>` (or the `.map` file) in an AI session in this repository. The migration rewrites the map one format step at a time and proves each step against a build of the last monolith that read the old format: the box list, the scene dump and shots from every viewpoint must come out identical. If that old build can't be made, or any proof fails, it refuses and leaves the map untouched. On success it keeps the original next to the new file as `<name>.map.v<N>` (N: the old format), which you can remove once you no longer need it.

**A newer map** (`map format N is newer than this monolith (4): update monolith`) was written for a later monolith: update monolith.

**Compiled maps** (`.mapb`) aren't migrated: compile the map again from its `.map` text ([compiled-map.md](compiled-map.md)).

The versions:

| Format | Used | What it is |
|---|---|---|
| 1 | until 2026-10 | No format line: only `group`, `box`, `block`, `stairs`, `waffle`, `repeat` and `at`; everything else took the built-in defaults. |
| 2 | 2026-10 to 2026-11-12 | The format line `monolith 2`, plus materials, models, lights, environment, paint, spawn, viewpoints and turned boxes. |
| 3 | 2026-11-12 to 2026-12-27 | Format 2 without the `at` prefix; the format line is required. |
| 4 | current | Format 3 without the weather keys (`env rain.*`): rain is code of the maps where it rains ([map-code.md](map-code.md)). |

### 1.4 The compiled form

The `.map` text is the source and stays authoritative: the editor, hot reload, requests and manual edits all work on it. Programs that only play a map (an export, a game) load its compiled form, `<name>.mapb`, which `monolith --compile` and `--export` write from the text: the same scene, already parsed, read without parsing ([compiled-map.md](compiled-map.md)). It is build output: never edit it, never commit it; after changing the text, compile again (a compiled file whose `.map` has changed since loads with a warning in monolith, and `--export` refuses it).

## 2. Map format reference

Each statement takes one line, so a line number identifies an object. The parser is in `runtime/monolith_scene.c`; its reference, [code/monolith_scene.md](code/monolith_scene.md#map-format-reference-map), is authoritative.

```
# comment                      '#' starts a comment anywhere outside "quotes"
monolith 4                     format version, the first statement (required)
[id n] group "name" [pivot …]  every following box, model, light, barrier, shape, fog bank and probe belongs to this group, until the next group
```

### 2.1 Box primitives

Numbers are plain decimals (`12`, `-4.5`, `0.75`). Corners can be given in any order.

| Primitive | Arguments | Makes |
|---|---|---|
| `box` | `x0 y0 z0 x1 y1 z1 [rot yaw pitch roll]` | 1 box between two opposite corners |
| `block` | `cx y0 cz sx sy sz [rot yaw pitch roll]` | 1 box centred on (cx, cz), from y0 up to y0 + sy, size sx × sy × sz |
| `stairs` | `cx baseY startZ width steps rise run` | `steps` boxes (integer) climbing toward **−Z**. Step *i* (0-based) spans z from `startZ − i·run` to `startZ − (i+1)·run`, x `cx ± width/2`, y from `baseY` up to `baseY + (i+1)·rise`. The steps are solid down to baseY. |
| `waffle` | `x0 x1 y0 y1 z depth bayW floorH` | A facade facing **+Z**: a back wall (x0..x1, y0..y1, z−1..z), 0.6 m vertical fins centred at x = x0, x0+bayW, … while ≤ x1, and 0.5 m ledges with their tops at y0+floorH, y0+2·floorH, … while ≤ y1. Fins and ledges stick out from z to z + depth. bayW and floorH must be > 0. |

**A line's own material**: `material "<name>"` anywhere after the numbers of a `box`, `block`, `stairs`, `waffle` or `shape` line draws its objects with that material instead of the active `use` (as `material` on a model line overrides its slots); the material must be defined before the line. Optional: a line without it reads as before. It is what a variation's `variant "<v>" material "<m>"` and the flattened text of a swap write (§2.12).

**Turned boxes**: `rot yawDeg pitchDeg rollDeg` after a `box`'s or `block`'s six numbers turns that box about **its own centre**, with the models' convention (R = Ry · Rx · Rz: roll about +Z, then pitch about +X, then yaw about +Y). The numbers before `rot` describe the box before it turns. `rot` is never shifted: every `repeat` copy turns the same way about its own centre (a row of identically turned boxes). `rot 0 0 0` is the box without `rot`. `stairs` and `waffle` can't turn (an error). A turned box draws with all six faces (it hides no other box's face and none of its own), collides and is picked as its turned shape (a 30° ramp is walkable: the player walks on slopes up to 46°), and casts its turned shadow; the runtime's `boxes[]` / `colliders[]` hold its world AABB, `turnedBoxes` / `boxTurned` its centre, size and axes. Its texture follows it (the box's UVs in its own frame).

```
block 10 2.1268 -5 10 0.4 3 rot 0 0 30          # a 30 degree ramp climbing +X: a 10 m slab rolled about +Z
block 0 0 -15 6 3 0.4 rot 45 0 0                # a wall turned 45 degrees about the vertical
repeat 5 2 0 0 block -14 0 -4 1 2 0.3 rot 30 0 0   # five posts in a row along x, each yawed 30 degrees
```

**Barriers: invisible walls.** A `barrier` line stops the player without anything visible there (map edges, a ledge the player shouldn't walk off, a gap a player could slip through):

```
barrier x0 y0 z0 x1 y1 z1 [rot yawDeg pitchDeg rollDeg]
barrier -20 0 -20 -19 4 20                      # the west edge of the map: 4 m high, 40 m long
id 7 barrier 4 2 -6.2 10 4 -6                   # along the far edge of a 2 m ledge, so nobody walks off it
barrier 0 0 -10 6 3 -9.6 rot 30 0 0             # a yawed wall across a path
repeat 3 2 0 0 barrier -4 0 2 -3.5 1 2.5        # a row of three low blocks
```

- It takes two opposite corners and an optional `rot` exactly like `box` (the same float math, so a barrier and a box written alike have the same shape), with `id`, `repeat`, `group`, in the main file or any imported part. No `block`, `stairs` or `waffle` form.
- It **blocks the player exactly as a box of that shape would**: walls stop, tops can be stood on, a turned barrier collides as its turned shape and a walkable slope (up to 46°) can be walked up, like a turned box.
- It is **invisible**: not drawn, no shadow, not in the depth pre-pass or any cache (shadow tiles, AO volume, fog cache), so a map looks exactly the same with or without its barriers. Pointing, painting and `MS_Raycast` pass through it (a game's line of sight sees what is visible). The editor's spectator mode shows barriers as a red overlay (**O** toggles it; walk mode never shows them; [user-guide.md](user-guide.md#barriers-h-o)) and lets them be selected and edited like boxes.
- Barriers are not boxes: they are not in `--dump-boxes` or the box indices, and `use` / materials don't apply. `--dump-scene` lists them (`barrier …` lines), `--dump-entities` lists them as kind `barrier`, the compiled map stores them, and `--export` keeps them in the exported colliders.
- Rule of thumb: an invisible limit → `barrier`; a visible thing the player walks through (grass, foliage) → a material with `collide off` (§2.4).

**Shapes: generated primitives.** A `shape` line draws a cube, sphere, cylinder, cone, capsule or plane with a mesh the runtime makes (fixed segment counts, the same on every machine), laid out like a `block` ([editor-tools.md](editor-tools.md) §2 is the design):

```
shape <kind> cx y0 cz sx sy sz [rot yawDeg pitchDeg rollDeg]
shape cylinder 4 0 -6 1.2 3 1.2                 # a 1.2 m wide round pillar, 3 m tall
shape sphere 0 1 0 2 2 2                        # a 2 m ball resting on y 1
shape cone 10 0 3 4 2.5 4 rot 45 0 0            # a roof cone
id 31 repeat 4 3 0 0 shape capsule -6 0 8 0.6 1.8 0.6
shape plane 0 0.01 0 8 0 8                      # a flat 8 x 8 m sheet at y 0.01, seen from both sides
```

- **The box:** the shape fills the box a `block` with the same six numbers makes (centre x z, from y0 up, full sizes sx sy sz; the same float math), and `rot` turns it about the box's centre exactly as `block … rot` does. `id`, `repeat` (it shifts `cx y0 cz` only), `group` and `use` (its material; no `material` key on the line) apply as to boxes, in the main file or any part.
- **Rules** (errors with the line): a known kind; `sx`, `sz` > 0; `sy` > 0, but a plane's `sy` is 0 (`a plane has no height: write 0`).
- **Kinds and parts** (a part is a paint region, numbered like a box's faces): `cube` (the whole box; parts `+x -x +y -y +z -z`, UVs as a box face), `sphere` (the inscribed ellipsoid; 32 segments around, 16 rings; part `surface`: u around from −z, counter-clockwise seen from above, v from the bottom pole 0 to the top 1), `cylinder` (inscribed, 32 around; parts `side`, `top`, `bottom`: the caps' UVs are the disc's x z on 0..1, as a box's ±y face), `cone` (apex at the top centre; parts `side`, `bottom`), `capsule` (a cylinder with a half-ellipsoid at each end, each cap min(sx, sz) / 2 high and at most sy / 2; 8 rings per cap; parts `side`, `top`, `bottom`, a cap's v from its rim 0 to its pole 1), `plane` (a rectangle at y0, two-sided; parts `top`, `bottom`). The seam of a round kind is at −z; round sides are smooth, caps and cube faces flat. A material's texture shows once per part (its UVs are the part UV; `uv_scale` / `uv_offset` apply, `uv_faces` doesn't).
- **It is drawn and collides like a block of its material:** shadows unless the material says `shadow off`, and it collides as **its turned box** (the same box a `block` with the same numbers is: the player stands on a sphere's box top, not its curve), a plane as the box 0.01 m thick below it; `collide off` makes it walk-through. Pointing, painting and `MS_Raycast` hit its triangles. It is not in the occlusion volume (AO), which holds boxes only.
- **Paint** (`paint` lines, [painting.md](painting.md) §4.2): a shape's parts take the place of a box's faces, comma-separated: `paint "brick" 31:0 side 0 0 128 64`, `paint "brick" 40:0 +x,-x 0 70 64 64` (a cube). A part the kind doesn't have is an error (`paint: a sphere has no part top (its parts: surface)`).
- Shapes are not boxes: they are not in `--dump-boxes` or the box indices. `--dump-scene` lists them (`shape …` lines), `--dump-entities` as kind `shape`, `--tri-report` per kind and material; the compiled map stores them and `--export` ships the runtime that makes their meshes.

Examples, from the default brutalist map and the pine forest, plus a sketch for a neon street:

```
box -4.5 0 40 -3 34 95                  # monolith: canyon wall, 1.5 m thick, 34 m tall, 55 m long
stairs 0 0 -40 22 40 0.3 0.75           # monolith: 40 steps 22 m wide, 0.3 m rise, 0.75 m run: z -40 -> -70, up to y 12
waffle -30 30 12 92 -100 2 4 4          # monolith: tower facade, fins every 4 m, ledges every 4 m, 2 m deep
box 22 0 -42 52 2 -10                   # pine_forest: the lowest rock terrace of the ridge, top at y 2
block 6 0 -12 3 2.6 2                   # neon street: a 3 x 2 m market stall, 2.6 m high, against the facade
```

### 2.2 Placement prefixes

They go in front of a primitive (box primitive, `barrier`, `shape`, `model`, `light`, `fogbank` or `probe`) on the same line.

- `repeat n dx dy dz` makes n copies (n ≥ 0). Copy *i* (0-based) is shifted by `i · (dx, dy, dz)`. Up to **3** repeats on one line make a grid. The first repeat is the outer loop, so it decides the object order.
- `repeat n dx dy dz from k` counts the copies from *k*: copy *i* = k … k+n−1 is shifted by `i · (dx, dy, dz)`. It gives exactly the same floats as copies k… of the longer row, so a row split in two (`repeat 3 0 0 2.6 …` + `repeat 5 0 0 2.6 from 3 …`) keeps every position bit for bit, even with steps like 2.6 where moving the start value into the coordinates would change the last bit. Manual edits write it when they split a row (§2.9); for whole and half-number steps they write plain start values instead.
- `id n` gives the line's objects a stable name (an integer 1 … 2147483647, unique in the file, written first: `id 12 repeat 4 0 0 3 box …`). It changes nothing in the scene. It is the key of the line's entities (§2.9), so they keep their identity when the line's numbers change. Manual edits add it to the lines they change; keep it when you edit such a line, and when you split it, keep it on the first piece only (two lines with the same id fail to load).
- Shifts move **position arguments only** (box and barrier: all six numbers; block and shape: `cx y0 cz`; stairs: `cx baseY startZ`; waffle: `x0 x1 y0 y1 z`; model, light, fog bank and probe: `x y z`, never a direction). Sizes, `steps`, `rise`, `run`, `depth`, `bayW`, `floorH`, rotations and scales are never shifted.

```
repeat 4 9 0 0 repeat 8 0 0 9 block -36 0 -32 2.2 20 2.2   # monolith: 4 x 8 pillar grid, x -36..-9, z -32..31
repeat 5 1 0.4 0 box 17 -1 -28 18 0.4 -25                  # pine_forest: 5 steps climbing +X, 0.4 m each
repeat 8 4 0 0 light point -14 3.2 -11 color 255 40 160 energy 2 range 6   # neon street: a row of pink signs
```

Each shifted number is computed as `(i·d1 + j·d2 + k·d3) + value` in float, in that order. With whole or half-number steps the order doesn't matter; with steps like 2.6 it can change the last bit of a float, which is why `from` (above) keeps the copies of a split row at the same floats as the longer row's.

**Pivots and `movable`: the point an object turns about.** A door, a lid, a gate or a drawbridge turns about a hinge; where the hinge is, is a design decision, so it is written in the map ([movable-objects.md](movable-objects.md) is the design). A trailing key on a `box`, `block`, `stairs`, `waffle`, `barrier`, `shape` or `model` line (anywhere after its numbers; on a model line among its keys):

| Key | Meaning |
|---|---|
| `pivot x y z` | a world point; shifted by `repeat` like a position (each copy turns about its own copy of the point), never turned by the line's `rot` |
| `pivot center` | the centre of the object's own box |
| `pivot face ±a` | the centre of a face of it: `face -x`, `face +y`, … |
| `pivot edge ±a ±b` | the middle of the edge where two faces meet: `edge -x -z` is the hinge at the −x −z side |
| `pivot corner ±x ±y ±z` | a corner (each axis once, any order) |
| `movable` | each copy of the line is a **movable object**: game code moves and turns it at run time (`MS_SetMovablePose`), about its pivot |
| `macro NAME` | needs an `id`: the name this line gets in the generated id header, `LINE_NAME_<map>` ([map-code.md](map-code.md) §8). Capital letters, digits and `_`. No other line id is in the header. On a `group` line it replaces the name made from the group's, so the macro stays when the group is renamed. Only for the header: the compiled map and the picture don't change |

The relative forms name a point of the object's **own** box in its own frame: turned with its `rot`, so a hinge stays on the same edge when the door is resized, moved or turned, and its text never changes. A model's box is its file's bounds as placed (scaled, turned, with the `origin` shift), a `stairs` or `waffle` copy's the box around its pieces. Without a pivot an object has its default: a box's, barrier's or shape's centre, a model's position as written (a `stairs` / `waffle` copy: the centre of its pieces). Lights take neither key (they turn with their group). A wrong word, a repeated axis (`edge -x +x`) or a wrong count of numbers is an error with the line.

```
id 21 block 0 0 -4 1 2.2 0.1 pivot edge -x -z movable            # a 1 m door hinged at its -x -z edge
id 50 repeat 3 1.5 0 0 block -9 0 -7 1 2.2 0.1 pivot -9.5 0 -7 movable   # three doors, each about its own hinge
model "models/chest_lid.glb" 3 0.6 0 pivot face -z               # a lid hinged at its back face
```

A movable object is drawn, shadowed and collided with like any other at rest; it is kept out of the merged box meshes and the static caches (it casts its shadow dynamically, every frame), so mark only what the game moves.

### 2.3 Groups

A box, model, light, barrier, shape, fog bank or probe belongs to the most recent `group` above it. **Group ids and pivots:** `id 40 group "door: east" pivot 5.5 0 -4` gives the group an id (game code finds it by the id with `MS_FindGroupById`, so renaming the group never breaks the game) and a pivot (a world point, or `center` / `face …` / `edge …` / `corner …` of the group's bounds, on the world axes; without one, the centre of its bounds). Ids of groups and lines share one number space: an id names exactly one line or group in the whole map. The id and the pivot may be written on one of a name's `group` statements; repeating the same on another is fine, a different one is an error naming both lines. **Every group can be turned by game code** as one unit about its pivot (`MS_SetGroupPose`: boxes, shapes, models, barriers and lights follow); a group stays in the static meshes and caches until a game first turns it ([movable-objects.md](movable-objects.md) §4). Each `group` statement creates a new group, even when the name repeats, so **don't reuse a group name** in a second place: add the lines to the existing block instead. In the editor, Ctrl+click selects one group statement's objects. **The editor's group tools take a group by its name** ([editor-tools.md](editor-tools.md) §3): the groups panel (F6), `group-rename` / `group-delete` / `group-duplicate` and Ctrl+D on whole groups treat every `group` statement with the same name, in any file, as one group (a rename changes all of them, a delete removes all of them), while R on a selection turns the statements that are selected. Group names can be any length but can't contain `"`; the editor's own names (rename, new group) also take no control characters. An **area** is the text before `": "` in a name (`"plain: house"` is in area `plain`): the panel sorts and heads groups by it. A map's groups are listed in its `MAP.md` (*Groups and landmarks*).

### 2.4 Materials

```
material "name" key value [key value ...]     define a material, or add keys to one (long definitions may span lines)
use "name"                                    following boxes (and models, as an override) use it, like `group`
```

- `"default"` always exists (plain PBR: albedo 180 180 180, roughness 0.9, metalness 0) and may be redefined. A material must be defined before a `use` names it; `use "default"` goes back.
- Keys: `shader "shaders/x.glsl"` (an R3D surface shader), `uniform <name> f [f f f]`, `sampler <name> "textures/x.png"`, `data_sampler <name> "textures/x.png"` (the same for a texture of data, not colour, e.g. a tile baked with `--bake-surface` and read with `texelFetch`: loaded linear, without the sRGB decode, nearest, no mipmaps), `albedo R G B [A]` (0–255 sRGB), `albedo_map`, `normal_map`, `normal_scale`, `orm_map`, `occlusion`, `roughness`, `metalness`, `specular`, `emission R G B`, `emission_energy`, `emission_map`, `uv_scale u v`, `uv_offset u v`, `wrap repeat|clamp|mirror` (default repeat), `filter trilinear|nearest` (how the albedo, normal, orm and emission maps are magnified: trilinear by default; `nearest` keeps texels crisp up close, for pixel art, and blends the nearest texels of two mipmaps at a distance), `uv_faces a b c d e f` (see below), `alpha_cutoff` (0 = never discards, allows the depth pre-pass; an opaque `cull back` material with no `shader` and no `albedo_map` and albedo alpha 255 can't discard and is pre-passed whatever its value), `cull back|front|none`, `transparency off|prepass|alpha`, `prepass on|off` (default on: `off` keeps this material out of the depth pre-pass, so it is drawn once, in the shading pass, still occluded by the pre-passed walls through the depth test; for a cheap shader on very many triangles, where the pre-pass would only double the vertex cost; needs the patched R3D (patch 28), upstream R3D always pre-passes), `draw_distance <m>|auto|off` (obsolete: still accepted and written back, no effect; nothing is hidden by distance, far boxes are drawn from coarser mesh levels, *LOD pixels* in the graphics settings), `blend alpha|additive|add_alpha|multiply|premultiplied`, `unlit on|off`, `collide on|off` (default on: `off` lets the player walk through the material's boxes, for grass and other foliage; they are still drawn, picked and cast shadows; models use their own `collide`), `shadow on|off` (default on: `off` keeps the material's boxes out of every shadow map, the sun's and every shadowed light's, so they cast no shadow; they are still drawn, lit, shadowed by others, picked and collide; for glowing sky features in front of a shadowed light; models use their own `shadow`), `instanced on|off` (default off: keep this material's boxes as instanced unit cubes, needed by shaders that read `INSTANCE_*` or the model-space `POSITION` in `vertex()`; the loader warns and does it anyway when it finds those in the shader source), `priority n`, and `inherit albedo|normal|orm|emission|all` (model overrides only: keep that map of the model's own material). Unset keys keep R3D's defaults.
- **Textures are compressed when they load** (BC7, R3D patch 61): maps and model textures with colour, normals or ORM from 128 px on, to a quarter of the video memory. The loss is about 1 to 2 of 255 steps on average, largest on noisy normal maps. `filter nearest`, a `data_sampler`, paint and small textures stay exact; `--uncompressed-textures` turns it off to compare.
- Boxes are drawn per material and 32 m cell: as one mesh of the faces no other box hides (a face is dropped only when opaque boxes cover all of it, so what you see and the shadows don't change), or, with `instanced on` / a shader that needs the cube, as instanced unit cubes. A handful of materials costs nothing; dozens are fine.
- **Box UVs are per face (0–1)**: a texture stretches with the box. With `uv_faces a b c d e f` the six faces (+x −x +y −y +z −z, a turned box's own axes) each take a cell of the texture instead: faces with the same number (0–5, every number from 0 to the largest one used) share a cell; k cells lie in a grid of ⌈√k⌉ columns and ⌈k / columns⌉ rows (cell n at column n mod columns, row n / columns: `0 1 2 3 4 5` is 3 × 2, `0 0 1 1 2 2` is 2 × 2), each face keeps its orientation inside its cell, inset by 1/64 cell so the first few mipmap levels don't bleed from the next cell (far away, a face's edge pixels can still take on a little of the next cell's colour). It needs `uv_scale 1 1` and `uv_offset 0 0`; models ignore it. A textured material only looks right on boxes of one size, or with a `uv_scale` matched to that size (`maps/pine_forest`: `uv_scale 286 286` tiles a 2.1 m texture over the 600 m ground). For many box sizes, prefer flat colours or a world-position shader like the monolith map's `concrete.glsl`.

```
material "concrete" shader "shaders/concrete.glsl" uniform u_scale 1 alpha_cutoff 0             # monolith
material "needles" albedo 62 94 72 roughness 0.9 metalness 0                                    # pine_forest
material "embers" albedo 30 14 8 emission 255 110 40 emission_energy 5 roughness 1 metalness 0  # pine_forest
material "wet asphalt" albedo 28 28 32 roughness 0.15 metalness 0                               # neon street
```

**Paint** ([painting.md](painting.md) §4): a layer of hand-painted texels over a material, drawn by a last stage of its shader; where nothing is painted the material looks exactly as without it.

```
material "concrete" ... paint "textures/paint/concrete.png" paint_filter nearest
paint "concrete" 120:0 +x 0 0 96 64          faces of box 0 of the line `id 120`: a rectangle of the atlas
paint "concrete" 120:3 +y,-y 100 0 48 48     faces in one entry share the rectangle
paint "crate" 40:0 slot 1 0 0 512 512        slot 1 of a model instance drawn with "crate" (its override)
paint own 41:0 slot 0 0 0 256 256 paint_filter nearest   a slot drawn with the model's own material
```

- `paint "<path>"` names the material's atlas (an RGBA8 PNG, straight alpha, transparent where unpainted); `paint_filter trilinear|nearest` how it is sampled (default trilinear; `nearest`: crisp texels). A material draws with its paint stage only once an entry below draws with it.
- `paint_grid <texels per metre>` (0 = none, else 1..1024; default: the map's `env paint.grid`, itself 0 by default): the **paint grid**, a grid through the world origin (a turned box: its own axes through the origin) that the material's paint texels lie on ([painting.md](painting.md) §17). Each box face maps onto the grid cells it covers, starting at its rectangle's lower-left texel, so painted texels line up with a surface drawn on the same grid and with the paint of the next box. The rectangle's `w h` must hold the cells of each of its faces (a larger one is fine: a face uses its lower-left part); a smaller one draws nothing (logged). Model slots are not affected. A map without `paint` lines draws the same whatever the grid says.
- `paint_runtime on|off` (default: the map's `env paint.runtime`, itself 1): whether a game that loads the map with runtime paint ([painting.md](painting.md) §19) may paint the material's surfaces at run time. `off`: they are never runtime-painted (and cost nothing for it); the material's own `paint` lines still draw. Changes nothing for a game that doesn't use runtime paint, nor in the editor.
- `paint "<material>"|own <id>:<i> <faces>|slot <S> <x> <y> <w> <h>`: the entity is the line's `id` and the object's index within the line (as `select` writes it); faces are `+x -x +y -y +z -z` (a turned box: its own axes), comma-separated; the rectangle is in texels of the atlas. A face shows its rectangle in the orientation of R3D's unit cube. A model slot maps its **paint UVs** onto the rectangle: its own UVs when they all lie in 0..1 without overlap, otherwise the file's unwrap sidecar `models/<file>.paintuv` (written by draw mode). A model's own material has no line for a key: its atlas is `textures/paint/<file>_s<S>.png`.
- Errors: an unknown material, a material without `paint`, no line with that `id`, an index beyond the line's objects, bad or repeated faces, `w` or `h` below 1, a `paint_grid` / `paint.grid` other than 0 or 1..1024, two rectangles of one atlas sharing a texel, a face or slot in two entries of one material. An entry whose object no longer draws that face or slot with that material (its line was edited), or whose rectangle lies outside its atlas, is kept but draws nothing; the load logs it.
- Draw mode (**B**) writes these lines in a block at the end of the file, under `# paint (draw mode)`; they may move anywhere after their material's line. A map without paint draws exactly as before.

### 2.5 Environment

`env <key> <value...>`, one key per line. Every key has a built-in default (`BuiltinEnvironment()` in `runtime/monolith_scene.c`: the values the monolith map was built with); `--new-map` writes them all out, so a map's file shows its whole look.

- **R3D environment:** every `R3D_Environment` field by its C name: `background.*`, `ambient.*`, `ssao.*`, `ssil.*`, `ssgi.*`, `ssr.*`, `fog.*` (`fog.mode disabled|linear|exp2|exp`, `fog.color`, `fog.density`, …), `volumetricFog.*`, `dof.*` (`dof.mode disabled|enabled`), `bloom.*` (`bloom.mode disabled|mix|additive|screen`), `autoExposure.*`, `tonemap.*` (`tonemap.mode linear|reinhard|filmic|aces|agx`, `tonemap.exposure`), `color.*`. Booleans `on`/`off`, colours `R G B [A]`.
- **Sky:** `sky.mode procedural|color|panorama`, `sky.size`, `sky.panorama "textures/x.hdr"`, and the procedural sky's colours, curves and sun disc (`sky.skyTopColor`, `sky.skyHorizonColor`, `sky.groundBottomColor`, `sky.sunSizeDeg`, …; `sky.sunDirection` follows `sun.direction` unless set).
- **Ambient light (IBL):** `ambientSky.mode procedural|same|off`, `ambientSky.size`, and `ambientSky.<sky key>`: the ambient map comes from a copy of the visible sky with these keys changed. A brighter `ambientSky.groundBottomColor` is the fill light for undersides (see *Dark maps* below).
- **Sun** (the one shadowed directional light, with static shadow tiles): `sun.enabled`, `sun.direction x y z` (the direction the light travels), `sun.color`, `sun.energy`, `sun.specular`, `sun.fogEnergy`, `sun.range` (shadow distance), `sun.shadow`, `sun.softness`, `sun.depthBias`, `sun.slopeBias` (tuned for `shadow.size`; a quality preset or `--shadow` with a smaller map scales both up by the texel ratio, so they need no retuning per preset); `sun.normalOffset` (m, 0..2, default 0; R3D patch 54): the sun's shadow is looked up this far out from the surface along its normal. The biases are fractions of a depth window about 400 m deep, so R3D's defaults (0.0001, 0.0015) are 0.3-0.6 m on a wall the sun strikes at an angle, and the sun shines through roofs and walls thinner than that onto the inner face below or beside them; a soft sun (`sun.softness` well above 2) needs that slope bias only so its wide filter doesn't shadow the surface itself, which an offset of about half the penumbra (`sun.softness 8`: 0.15) does instead, with biases about a fifth as large (`maps/liminal_voxel`: `sun.depthBias 0.00003`, `sun.slopeBias 0.0003`, `sun.normalOffset 0.15`). 0 looks it up at the surface, as before; `shadow.size` (px, read at start-up only); `shadow.cascades` (1..4, default 4, read at start-up only, like `shadow.size`).
- **Sun shadow cascades:** the sun's shadow is split into `shadow.cascades` shells around the eye, each with its own pair of shadow map tiles. The nearest shell is the sharpest; the far end of the last one is `sun.range`. With the default 4 cascades and `sun.range` 100 the shells end at about 17, 31, 56 and 100 m. Past a `sun.range` of 100 m the nearest shell keeps its 17 m and the ratio between the shells grows instead (`sun.range` 400: 17, 49, 140 and 400 m), so a longer range doesn't coarsen the shadows near the camera; the biases and the softness stay those of range 100 in metres. Outside the blend band a pixel reads one cascade, chosen by its distance from the eye; in the last 15 % of a cascade's range it mixes that cascade with the next one (4 taps of each, still 8 shadow fetches), so the shells do not show as rings. The volumetric fog has no blend band. `sun.softness` counts texels of the single map of `shadow.size` (about 3 × `sun.range` / `shadow.size` each): every cascade gets the same penumbra width in metres, so a soft edge doesn't change with the eye distance or the cascade count, only its texel steps get finer near the camera (a near cascade's radius is then many of its texels, so it takes 32 shadow taps instead of 8: a smoother edge for some GPU time). The graphics presets below ultra lower both: high 3 cascades and 16 taps, medium 2 and 16, low 2 with 8 taps ([user-guide.md](user-guide.md), *Graphics settings*). The depth biases are never smaller in metres than the single map's (the PCF radius is as wide); they grow in the far cascades with their larger texels. The sun's shadow memory does not grow with the cascades: at the same `shadow.size` they hold the texels of the old two maps, each cascade getting two slots of about `shadow.size` / sqrt(cascades) per side. With `shadow.cascades 1` the sun is one cascade, the look and memory of the old single map. With the default 4 cascades a map looks like its single map (the same soft edges), with finer texels near the camera and coarser ones far away; `env shadow.cascades 1` is the single map exactly. A map that needed a large `shadow.size` only for sharpness near the camera can use a smaller one with cascades. A change of `shadow.cascades` needs a restart of the renderer (it is an R3D init hint, like `shadow.size`; a hot reload keeps the old count). `in "<v>" env shadow.cascades` is an error (see [variations.md](variations.md)). For the cost see the MR3D commit "Add cascaded sun shadow maps".
- **Far shadows** (the graphics setting *Far shadows*, on in every preset; R3D patch 50): the cascades end at `sun.range`, and past it one more shadow map of the whole level (the content bounds, as the caches use them: ground-like slabs left out) shadows the sunlit surfaces. It fades in where the cascades fade out (from 75 % of `sun.range`), so there is no line where the detailed shadows end. It is drawn once per load (again after an edit that reaches it or grows the level out of it) and costs one more shadow layer of VRAM; its texels are the level's width / the layer size (a 1.4 km level at the default 8192 and 4 cascades: about 34 cm), so it shows the shadows of buildings, rocks and trees, not of small props. Where the distance fog leaves less than 1/1024 of a surface (`fog.mode` and its keys, at the distance from the eye) the sun's shadow isn't looked up at all: it can't show through the fog. Only the sun's light on surfaces takes it: the volumetric fog's shafts and the movable units' shadows still end at `sun.range`. The camera-fitted modes (`--shadow-camera`, `--shadow-always`) have none. With *Compact sun shadows* (off in every preset) this map also stands in for the last cascade when its texels are at most about twice as large, which saves that cascade's memory; on a level wide enough to need coarser texels the cascade stays.
- **Volumetric fog fade:** `volumetricFog.fadeStart`, `volumetricFog.fadeEnd` (m from the eye; default 0 0 = off; `fadeEnd` should be > `fadeStart`): the fog's density is full up to `fadeStart` and fades out smoothly by `fadeEnd`. Keeps close light shafts while buildings further away stay clear, and gives the fog a soft end instead of the hard stop at `volumetricFog.length` (`maps/monolith`: 10 50). R3D patch 13; ignored with upstream R3D. With a fade the fog's sun shadow also fades by each step's own distance from the eye (patch 14), so the haze has no hard line where the ground crosses 75% of `sun.range` (without a fade, fog in front of anything past that distance is unshadowed). `volumetricFog.fadeNear` (m, default 0 = off; larger than `fadeStart` is clamped to it): the density also fades *in*, from 0 at the eye to full at that distance (patch 15). Without it the fog around a sunlit eye veils the whole view, so the scene looks brighter when the player stands in sun than in shade (`maps/monolith`: 15 15 50).
- **Paint grid:** `paint.grid` (texels per metre, default 0 = none, else 1..1024): the grid the paint of every material without its own `paint_grid` lies on (§2 *Paint*, [painting.md](painting.md) §17). Changes nothing in a map without `paint` lines.
- **Runtime paint:** `paint.runtime` (1 or 0, default 1): whether materials without their own `paint_runtime`, and model slots drawn with their own material, take a game's runtime paint ([painting.md](painting.md) §19.1). Changes nothing without runtime paint.
- **Quality presets:** `bloom.offExposure` (default 1.19): the exposure factor that replaces bloom when the low or potato preset (or `--bloom off`) turns it off. A map whose bloom is stronger than the monolith map's (intensity 0.04) sets its own value, measured so the mean brightness of its viewpoints stays the same (`maps/pine_forest`: bloom 0.06, `bloom.offExposure 1.3`).
- **Lamp fill:** `light.fill` (0..1, default 0 = off; R3D patch 55). A lamp lights only the faces turned toward it, so in a dark room the other sides of furniture go black. With `light.fill f` every spot and point light with a `clip` box also adds a dim diffuse light, `f` times its distance falloff, on faces turned away from it, on surfaces it strikes at a shallow angle and in its shadow; nothing on a surface it strikes head on, nothing outside its clip box or range, and no specular. A lamp without `clip` adds none, so the fill never passes a wall the clip box ends in. About 0.05 to 0.1 keeps shaded sides dark but readable (`maps/liminal_voxel`: 0.06).
- **Sky light:** `skyLight.enabled on|off` (default off), `skyLight.voxel` (m, default 1), `skyLight.floor` (default 0.1), `skyLight.full` (default 0.5), `skyLight.region x0 y0 z0 x1 y1 z1` (optional). The ambient light (the sky's IBL) is the same everywhere in R3D, so a closed room is as bright as the street outside. With `skyLight.enabled on` monolith bakes, at every load and after every change of a box, a volume of how much sky each spot sees (directly, or over one bounce off a surface that sees it) and dims the ambient light by it: where no sky is seen `floor` of it is left, from a visibility of `full` up all of it, in between a linear blend. A room with a window gets the light the window lets in, a corridor deep inside a block goes dark, outdoors nothing changes. Boxes only block it (models and shapes don't); the region (default: the map's bounds, at most 32 M voxels of `skyLight.voxel`) bounds it. The bake takes about a second on a large map (48 000 boxes, 16 threads) and is redone after every box edit; lights (`light` lines, emissive materials and SSIL's bounce) are not dimmed. Walls, floors and ceilings thinner than a voxel don't blend the light of their other side into a room: the volume also records where boxes cut the space between its voxels, and the read leaves out what lies behind a wall (R3D patch 53). With dark interiors keep `color.contrast` at 1 (see *Dark maps*). A map without the keys draws exactly as before ([code/monolith_scene.md](code/monolith_scene.md), "Sky light").
- **Weather:** there are no keys for it. Rain, snow or heat haze are effects of the map's own code ([map-code.md](map-code.md)); `maps/liminal_voxel/runtime/rain.c` is the worked example.
- **Cache hints** (optional): `shadow.home x y z`, `fogCache.region x0 y0 z0 x1 y1 z1`. Without them both follow the map's bounds, which is what new maps want; the hints only exist to reproduce an older layout exactly.
- Out-of-range values (e.g. `volumetricFog.stepSize` < 0.05) and zero directions are rejected with `file:line: message`.
- **Engine pitfalls:** dense volumetric fog turns shadowed areas into a black curtain (keep `scatteringDensity` low, add a little `emissionEnergy`, raise shafts with `sun.fogEnergy`); keep `sun.range` ≥ `volumetricFog.length`; washed-out images want less `sun.energy` or `tonemap.exposure`, not brighter fog.

- **Dark maps** (dusk, night): keep `color.contrast` at **1**. R3D applies contrast in linear space after the tonemap, so any value > 1 clips the darkest tones to pure black (at 1.08 a quarter of a dusk view went pure black). Darken the mood with `tonemap.exposure` and `ambient.energy` instead, and keep the ambient sky (`ambientSky.*`) brighter and bluer than the visible sky, or shadows go black. Count pure-black pixels of a few shots: outside genuinely black objects there should be none.
- **Bloom and the low and potato presets:** if a map's bloom is stronger than the monolith map's (`bloom.intensity` 0.04, threshold 0), set `bloom.offExposure` so `--bloom off` keeps the mean brightness of its viewpoints (Sun / quality keys above).

Two moods, side by side:
```
env sun.direction 0.55 -0.78 0.3        # monolith: high side sun through roof gaps
env fog.density 0.0085                  # monolith: megastructures fade into grey haze
env sun.direction 0.7 -0.32 0.64        # pine_forest: low, warm dusk sun between the trunks
env fog.color 62 70 102                 # pine_forest: blue-violet dusk fog
```

**Dusk**: copy the whole `env` block of `maps/pine_forest/pine_forest.map` (low warm sun, mauve horizon, blue-violet fog and ambient, exposure 0.95, contrast 1) and change colours from there. **Night** (moonlight + neon; the keys that differ from the `--new-map` daylight template, for a street with wet asphalt and neon signs: no pure black, mean brightness ~40/255):
```
env sky.skyTopColor 6 8 22               # near-black blue zenith
env sky.skyHorizonColor 40 34 60         # violet city glow on the horizon
env sky.groundHorizonColor 40 34 60      # = the horizon colour: no line where the ground ends
env sky.groundHorizonCurve 0.5
env sky.groundBottomColor 10 10 16
env sky.sunColor 190 205 255             # the "sun" is the moon
env sky.sunSizeDeg 1.5
env sky.sunEnergy 1.5
env ambientSky.skyTopColor 70 84 140     # the fill light: brighter than the visible night sky
env ambientSky.groundBottomColor 60 56 72
env ambient.energy 1.2
env sun.direction -0.35 -0.55 -0.76
env sun.color 160 180 255
env sun.energy 0.5
env sun.fogEnergy 0.8
env fog.color 22 24 42
env fog.density 0.012
env volumetricFog.emissionColor 22 24 42
env volumetricFog.emissionEnergy 0.06
env ssr.enabled on                       # wet, low-roughness ground reflects the signs
env bloom.intensity 0.08
env tonemap.exposure 1.6
env color.contrast 1
```
The light then comes from the map's lights: emissive sign materials with a weak point light in front of each (`energy 2 range 8`), lamps, windows (§2.6); props keep their own albedo (`inherit albedo`) with a low roughness for wet reflections.

**Fog zones: the distance fog (and the sun's colour) by where the player is.** `env fog.*` is one setting for the whole map. A `fogzone` line changes it while the camera (the player's eye, or the spectator camera) is in a part of the map, and can change the sun's colour and energy the same way:

```
fogzone x0 y0 z0 x1 y1 z1 fade <m> <key> <value...> [<key> <value...> ...]
fogzone -29.5 -10 133.5 83.5 40 156.5 fade 25 fog.density 0.015 fog.color 114 94 230   # maps/hysteria: the houses
fogzone 18.5 0 -31.5625 24.5 6.875 -17.5 fade 1 sun.color 255 40 28                  # maps/hysteria-whitespace: a red sun from the TV room
```

- The box is two opposite corners, like `box`; `fade` (metres, 0 or more) is how far outside the box the change fades out: inside the box the fog takes the zone's values, and as the camera moves away they blend back to the map's over `fade` metres (a smoothstep of the camera's distance to the box; `fade 0` switches at the box's faces).
- Keys: `fog.density`, `fog.color`, `fog.start`, `fog.end`, `fog.skyAffect`, and the sun's `sun.color` and `sun.energy`, each at most once, checked like the same `env` key; the keys a line leaves out keep the map's value. `fog.mode` stays the map's (a zone can't turn the fog on or off). A sun key changes only the light the sun gives that frame (its colour and strength on every surface it reaches, its light shafts in the volumetric fog, the outside seen from the zone); its shadows, direction and the sky panorama stay as they are, and a zone with only sun keys leaves the fog alone.
- The whole view changes with the camera, not the fog in one place: standing outside the zone, the zone's area looks as the rest of the map does. Several zones apply in map order, each blending from the result of the ones before it.
- Only in the main map file, like `env`. A map without `fogzone` lines draws exactly as before. The runtime applies the zones every frame in `MS_PushLights` (after `MS_ApplyEnvironment`, the quality settings and the editor's effect toggles, which they blend from); compiled maps store them ([compiled-map.md](compiled-map.md), section 20).

**Fog banks: mist with a place and a shape.** A `fogbank` line is one soft bank of mist, lit by the sun (with its shadows) and the sky, with clear air around it: over a lake, in a hollow, around a ruin. Design and limits: [fog-banks.md](fog-banks.md).

```
fogbank x y z sx sy sz density <d> [rot <yaw> <pitch> <roll>] [color <r> <g> <b>] [soft <s>] [noise <amount> <size>] [drift <vx> <vy> <vz>]
fogbank 0 0 -40 60 7 25 density 0.12                                  # over a lake: 60 x 25 m, 7 m high
fogbank 14 0 -20 30 5 12 density 0.14 rot 14 0 0 drift 0.2 0 0        # turned, its patches drifting along x
```

- `x y z` is the middle of its **floor** and `sx sy sz` its full size (m, each above 0), as `block`; the footprint is an ellipse, and the mist thins out upwards, so it looks lower than `sy`. `rot` turns it about the middle of its floor.
- `density` (per metre, 0 to 10, required): 0.05 is thin, 0.12 a clear bank, 0.3 hides what is behind it. A wide bank needs less than a narrow one: what counts is density times the way through.
- `color` (sRGB, default 236 240 244) is what the mist scatters, not a glow. `soft` (0 to 1, default 0.6) is how much of the radius the edge fades over. `noise <amount> <size>` (0 to 1, default 0.7; 0.1 to 1000 m, default about a third of the smaller footprint side) is how far patches are eaten out of it and how large they are. `drift` (m/s, at most 100 per axis, default 0 0 0) moves the patches through the bank; the bank stays where it is.
- It is an entity like a light: `id`, `repeat`, `group`, `only` / `except` and `variant` work, in the main file or any part. `use`, `pivot` and `movable` don't apply; a group's pivot turns its banks along. No collider, no shadow, nothing points at it.
- Lamps don't light a bank. A map without `fogbank` lines draws exactly as before, at no cost.

**Reflection probes: reflections of what is off the screen.** Screen-space reflections (`env ssr.*`) show only what the picture shows: look down at a wet street and the signs above it are gone from the water. A `probe` line is a picture of its surroundings in all directions, taken by the runtime after loading, and what lies inside its box reflects it; SSR adds only what stands within 0.5 to 2 m of the reflecting point there. Design and limits: [reflection-probes.md](reflection-probes.md).

```
probe x y z sx sy sz [eye <dx> <dy> <dz>] [rot <yaw> <pitch> <roll>] [fade <m>]
probe 13 0 1 12 4 16                                   # a room, 12 x 16 m, 4 m high
repeat 4 0 0 -24 probe 0 0 52 20 30 24 fade 3          # a street in pieces of 24 m, from front to front
```

- `x y z` is the middle of the box's **floor** and `sx sy sz` its full size (m, above 0, at most 10 000), as `block`. The box says which surfaces take the picture **and** where the reflected walls are: fit it to the room, floor and walls included, or to the street's fronts. A side with nothing behind it (the open end of a piece of street) is found and reflected from farther away.
- `eye` is where the picture is taken, from the middle of the floor and along the box's own axes (inside the box; default half the height, at most 1.7 m up). Move it when it would lie inside an object. `rot` turns the box about the middle of its floor. `fade` (0 to 100 m, default 0.5) is how far outside the box the probe fades out: let neighbours overlap by it.
- It is an entity like a light: `id`, `repeat`, `group`, `only` / `except` and `variant` work, in the main file or any part. `use`, `pivot` and `movable` don't apply. No collider, no shadow, nothing points at it.
- The picture shows what stands still: no movable units, no effects of the map's code. Where boxes overlap the smaller one covers the larger: a street in large pieces, and along its shop fronts a row of small boxes (5 x 8 m), whose reflections are looked at closely. 16 probes count at a time, small ones only nearby. A map without `probe` lines draws exactly as before, at no cost.

### 2.6 Lights, spawn, viewpoints

```
light point x y z [key value ...]           point light
light spot  x y z dx dy dz [key value ...]  spot light shining along (dx, dy, dz)
light dir   dx dy dz [key value ...]        extra directional light (camera-fitted shadow, expensive: re-rendered every frame, and each
                                            shadowed one takes another directional shadow layer, 128 MB at 8192 px)
    keys: color R G B, energy f, range f, falloff f, specular f, fogEnergy f, inner deg, outer deg, shadow on|off,
          depthBias f, slopeBias f, clip x0 y0 z0 x1 y1 z1
    defaults: white, energy 1, range 16 (dir: 50), falloff 1, specular 1, fogEnergy 1, cone 22.5/45, shadow off, no clip
spawn x y z yawDeg [pitchDeg]               player start (feet)
viewpoint "Name" ex ey ez tx ty tz          spectator viewpoint (eye, target), in order: --view 1..n, --bench, ← / →
```

- `depthBias` / `slopeBias` (>= 0; default R3D's for the type: a point light .025 / .1 m, a spot .0001 / .0003, a directional light .0001 / .0015) set a shadowed light's shadow biases (R3D's units: metres from the light for a point light). A point light with a long `range` that lights the ground at a low angle can shadow the ground itself in stripes (shadow acne: its 2048 px cube faces are ~7-12 cm per texel 70-120 m out); raise the biases until the stripes go, and no further, or small objects lose their shadows (`maps/hysteria`'s sun-ball light: `depthBias .05 slopeBias .3`).
- Lights belong to the current group and are shifted by `repeat`. A shadowed point or spot light renders its shadow map once per map load; use `shadow on` only for the few lights that matter (`maps/pine_forest`: the campfire, `light point 0 1.1 0 color 255 130 50 energy 5 range 18 falloff 1 fogEnergy 0.8 shadow on`; its lanterns are unshadowed).
- **Shadowed point lights size their own cubes** (R3D patch 34): while every shadowed point light's full cube (2048 px, 48 MiB) fits in 512 MiB, i.e. up to 10 of them, each gets the full size. Past that, each gets the cube that gives about 2 cm per texel at the farthest point it lights (its `range`, or its `clip` box's farthest corner when that is nearer): 1024, 512 or 256 px (12, 3, 0.75 MiB), and the largest are halved further while the total is over 512 MiB. So a house of 64 shadowed room lamps, each clipped to its room, costs ~300 MiB instead of 3 GB; a tight `clip` also gives a lamp a smaller cube. The load logs the sizes' total, and warns when even the smallest cubes don't fit. With the upstream R3D every cube is full size.
- **Unshadowed lights shine through walls and floors.** A light's `range` is a sphere, so a lamp in a room also lights the room below, above and beside it. `clip x0 y0 z0 x1 y1 z1` (a world box, shifted by `repeat` like a box) limits the light to points inside the box: give every interior light the box of its own room or storey, from the middle of the slab below to the middle of the slab above, so the slab's top face is lit and the storey below is not (`maps/monolith` tower: `clip -31 15.85 -141 31 19.85 -99` on storey 1). The same for walls: a side of the box that lies exactly in a wall's surface leaves it to rounding which pixels of the wall are lit (ragged dark wedges, other ones on every GPU). It also clips the light's volumetric fog, and a tight box makes the light cheaper: the light is skipped when its box is out of view and drawn only on the pixels where the inside of its box can be seen (a room behind a wall costs almost nothing). R3D patches 16, 22 and 23; ignored with upstream R3D.
- Without `spawn` the player starts at feet (0, 0, 0), yaw 0; without viewpoints one is made from the spawn. Viewpoints are what ← / → fly between and what `--bench` measures, so add one for each area worth looking at.

### 2.7 Models

```
model "models/x.glb" x y z [rot yawDeg pitchDeg rollDeg] [scale s | scale sx sy sz] [origin model|bottom|center]
      [material "name"] [material.N "name"] [collide aabb|none|box x0 y0 z0 x1 y1 z1 [box ...]] [shadow on|off]
```
(one line; wrapped here)

- glTF/GLB preferred (also OBJ, FBX, DAE through R3D's importer). Each file is loaded once per map load and drawn instanced. Animations and skins are ignored (static pose).
- `rot`: yaw about +Y, pitch about +X, roll about +Z, applied roll, then pitch, then yaw (`R = Ry · Rx · Rz`); yaw 90 turns the model's +Z to +X. `scale` > 0 (files have no unit scale: a model in centimetres needs `scale 0.01`).
- `origin bottom` stands the model on y by its lowest vertex after scale and rotation, centred over x z by its file bounds: the safe way to stand a model on a surface. `center`: the same x z and the middle between its lowest and highest vertex; `model` (default): the file's own origin. World bounds, `collide aabb` and picking use the rotated vertices, not the rotated file box.
- Materials: `material "name"` overrides every slot, `material.N "name"` slot N (`--inspect-model` lists the slots). Precedence: `material.N`, then `material`, then the active `use` (when it is not `"default"`), else the file's own materials.
- `collide`: `aabb` (default: the world bounds block the player), `none`, or `box …` boxes in model space (before scale and rotation), each turned into a world AABB (a tree's trunk only). `shadow off` stops it casting the sun shadow (it still receives shadows).
- Every model file needs a recorded licence (CC0 / public domain, or CC-BY with the attribution): a row in the package's `ASSETS.md` and a `<file>.asset.md` sidecar. `tools/fetch_asset.py` downloads from licence-safe sources and `tools/record_asset.py` writes both records. Restyle a model through material overrides in the map, never by editing the file, so the original stays traceable.

```
model "models/tree_pineTallC.glb" -30.07 0 15.26 rot 35 0 0 scale 12.84 origin bottom material.0 "needles" material.1 "bark" collide box -0.025 -0.05 -0.025 0.025 0.4 0.025   # pine_forest
```

### 2.8 Limits and errors

**No limits on content:** any number of boxes, models, groups, materials, lights and viewpoints, and lines of any length (everything is allocated as needed). Sanity caps only: at most 1 000 000 objects (boxes + model instances + lights + barriers + shapes + fog banks + probes) per map, so a `repeat` grid that multiplies to millions fails with a clear message, and 4 MB per map-text file (the main `.map` and each file it imports, §2.10; nothing caps their total but the object cap). Spawn, viewpoint and light positions are limited to ±1 000 000 m, and a spot light's `inner` angle must not exceed `outer`. **Errors** (unknown keyword, wrong argument count, bad number, a missing file, a path outside the package, an undefined material, too many objects, a map with no boxes, models or shapes) are reported as `file:line: message`.

### 2.9 Entities and manual edits

Every box, model instance, light, barrier, shape, fog bank and probe is an **entity**: an id plus its data (components) in the runtime's entity arrays (`MS_Scene.entityIds`, `entityObjects`, `entityTransforms`, `entitySources`, `entityModels`; `MS_FindEntity`, `MS_ObjectEntity` in `runtime/monolith_scene.h`). The id is the line's key plus the object's index within the line:

- a line with `id n` has the key *n*: stable as long as the line keeps its `id`, wherever it moves and however its numbers change;
- a line without one has a key derived from its text (shown with bit 31 set, e.g. `a278642c`): stable while that text stays the same, also when other lines are inserted, removed or moved; it changes when the line itself changes. Identical lines are numbered in map order, so removing the first of two identical lines gives the second one the first one's key.

`examples/05_entities` shows how a game uses them (its own components and systems, lookup by id). `--dump-entities <file>` lists them (`entity <e> id <key>:<index> explicit|implicit <kind> …`).

**Manual edits** (the edit mode, **M**, and `--apply-edits`) change the map file itself, with the smallest text edit, and the editor reloads it: moving or turning an object rewrites the numbers on its line (and adds `id n` to it), removing it deletes the line, and one copy of a `repeat` line is split out onto its own line (the other copies keep their exact floats, with `from` where needed). Giving a line an id (**Ctrl+I**, the script's `id [n]`) changes only its `id n` prefix; removing one (**Delete** in the id panel, **F5**, the script's `id remove`) deletes only that prefix (with the blanks after it), and the line's objects get implicit keys again. Duplicated and added objects are new lines with a new `id`; an added model goes right after the line of the object it stands on (in its group), wrapped in `use "default"` … `use "<material>"` when a `use` is active there (a `use` would restyle it). Comments, spacing, groups and every other line stay as they were. Boxes from `box` and `block` lines turn freely, like models: about any axis, globally or about their own axes (`local`), each about its own centre or orbiting a pivot (`turn … pivot x y z`). The result is written the simplest way: when the box ends up axis-aligned (a 90° step, or a turned box turned back) its corners are rewritten (a block's sizes swap places) and a `rot` it had is removed; otherwise its centre moves and `rot yaw pitch roll` is written (a turn about the vertical adds to the yaw and one about the box's own z to the roll, exactly; any other turn is composed and written with 6 decimals). `rotation y p r` (the script) / reset sets an absolute rotation (`0 0 0`: the plain box again; on a model it removes `rot`). Boxes can be scaled (corners about a pivot; a block's centre and sizes; a turned box's extents along its own axes, each by the factor of the world axis nearest to it) and resized (`size`, along the box's own axes). `barrier` lines are edited exactly like `box` lines (move, turn, scale, resize, duplicate, remove); a new one (the edit mode's **H**, volume mode's **H**, the script's `barrier-add`) is a new `id n barrier …` line after the first selected object's line, or with nothing selected at the end of the main file's `# barriers` block (made, with `group "barriers"`, when the file has none). `shape` lines are edited like `block` lines (move, turn, rotation, scale, resize, duplicate, remove, id, move-to-file), except that a turn keeps its `rot` (a quarter turn of a cylinder is not a cylinder with swapped sizes; only a turn back to none removes it) and a plane refuses a `size` that gives it a height; a new one (the script's `shape-add <kind> cx y0 cz sx sy sz`) is a new `id n shape …` line after the first selected object's line (in `use "default"` … `use "<material>"` when a `use` is active there), or with nothing selected at the end of the main file. Stairs and waffles can only move. A model's turn about another axis than the vertical composes with its `rot` (R = Ry · Rx · Rz) and is written back as yaw, pitch and roll with 6 decimals; a turn about the vertical adds to the yaw and one about the model's own z to the roll, exactly. Scaling a model multiplies its `scale` (each model axis by the factor of the world axis nearest to it) and moves its position about the pivot. A turned or scaled whole `repeat` line with a pivot gets its steps turned or scaled too. **Pivots follow the edits** ([movable-objects.md](movable-objects.md) §8): a `pivot x y z` is rewritten as the object's own numbers are (moved, turned about the same point with 6 decimals, scaled about the scale's pivot, shifted with a split `repeat` copy), a relative one (`pivot edge -x -z`) stays as written and follows the object (a box written plain again after a quarter turn gets its axis words turned with it); a group's pivot moves with a move, turn or scale of the whole group (a relative one turned by other than 90° steps is written as the world point it turned to), `group-duplicate` gives the copy the pivot shifted and, when the group has an id, the next free id, `group-rename` keeps id and pivot. A turn without a pivot turns a line with a pivot about it, and a whole group with one about the group's. The edit script sets them with `pivot …` / `pivot remove`, `movable on|off`, `group-pivot "<name>" …` and `group-id "<name>" [n|remove]` ([code/mapedit.md](code/mapedit.md#pivots)); in the editor J / Shift+J / T and Ctrl+I on a whole group.

**Edits and variations** (§2.12, [variations.md](variations.md) §8.3). Every edit keeps a line's `only` / `except` prefix and its `variant "<v>" …` part (behind the line's own keys: a new `rot` or `scale` goes before the variants). The numbers a variant writes are positions of that variation: in variation 0 a move, turn or scale of the line leaves them; a `repeat` copy split out, or a piece of the split line, gets them shifted as `repeat` shifts them; a duplicate shifts them with the line (the copy is moved in every variation); a removal deletes the line (every variation). **While a variation is on screen** (the editor's, or the script's `variation <n|name>`) an edit changes each value where that variation sees it: the numbers, `rot`, a model's `scale`, a `pivot` or a light's `clip` a variant of the variation or of one it is inside writes are edited in that variant (moving a tree whose winter numbers are written, in winter, rewrites the winter numbers; a variant named by several variations changes for all of them), every other value on the line itself, which every variation without its own value follows; the edit's note says so the first time in a variation (`edited the base line: every variation without its own value follows`). An object the variation leaves out (`only` / `except`) is edited on its line. A turn that would write a `rot` a variant removes (`no rot`) is refused. The lines themselves: `variant "<v>" <numbers or keys…>` / `no <key>` / `-<key>` / `remove`, `presence only|except "<v>"…` / `presence remove`, `variation-add`, `variation-rename` (every line naming it, in every file), `variation-remove` (refused while a line names it), `in-env`, `in-swap`, `in-material` ([code/mapedit.md](code/mapedit.md#variations)).

### 2.10 Imports: one map in several files

A large map can split its text over several files. The main `<name>.map` names the others with an `import` line, and each one reads that file's lines in place of the import line, like pasting the file's text there:

```
monolith 4
env sun.direction -0.3 -1 0.2
material "stone" albedo 0.6 0.6 0.6
import "parts/lake.map"                 # the lake: its own file
group "town"
use "stone"
box 0 0 0 10 3 10
```

```
monolith 4                              # parts/lake.map: a part starts with the same format line
group "lake"
material "water" albedo 0.1 0.3 0.4 roughness 0.05
use "water"
box -40 -0.5 -40 40 0 40
```

The rules:

- **The path** is in double quotes and relative to the package folder, like a model's path (not to the importing file), must end in `.map`, stay inside the package and exist. Parts can live anywhere in the package; `parts/` and its subfolders are the suggested place.
- **Each part starts with its own format line**, `monolith N`, with the same number as the main file. A part read alone says its format, and a migration (§1.3) rewrites every file of the map.
- **A file is read once per map.** Importing it a second time, or a cycle (a file that imports itself, directly or through other parts), is an error. Parts may import other parts (nesting, at most 256 files deep).
- **Materials are one list for the whole map,** in the order of the text with every import pasted in: a material is defined before a `use` names it, and a `material` line in any file defines that material or adds keys to it.
- **Each part starts fresh:** no `use` (the `"default"` material) and no `group`. After the import line, the importing file's `use` and `group` are what they were before it, so moving an import line never restyles the lines around it.
- **`env`, `fogzone`, `spawn`, `viewpoint` and `main-cap` belong in the main file.** In a part they are an error that says so. Everything else (boxes, barriers, shapes, models, lights, groups, materials, `use`, `paint`, `note`, `repeat`, `id`) may go in any file.
- **`id n` values are unique across the whole map,** not per file; a duplicate names both lines (`file:line`).
- **Errors name the file that holds the line:** `maps/x/parts/lake.map:41: unknown material "wter"`.

Splitting a map changes nothing it shows: the same lines in one file and split over parts give the same boxes, models, lights and image. Every tool knows which file a line is in: the editor writes each edit into the file that holds the line (only the files it changes are written), dumps print `line parts/lake.map:41` for a line in a part (`line 41` in the main file, as before), and request bundles list every map-text file with its own hash. The compiled form stays **one `<name>.mapb` for the whole map**, every part flattened into it, so a game loads one file as before; it counts as out of date when any of the files it was compiled from has changed (§1.4, `docs/compiled-map.md`).

**The line limit:** every map-text file has at most 1 500 lines (`MONOLITH_ORGANIZE_LINES`), a rule for editing that the loader does not enforce: `build/tools/map-lines <package>` lists what is over. The main file, and only it, can have a higher limit (below, `main-cap`). One group may go on in another file (`group "<name>"` again: the same group). `parts/` and its subfolders hold only map text; a package's scripts and their data go into `gen/`, and a script that writes map text keeps to the limit itself.

**`main-cap <number>`** raises the line limit of the **main file** to the normal limit × the number, rounded down: with `main-cap 2` it may have 3 000 lines, with `main-cap 1.5` 2 250. Every imported file keeps the normal limit. It can only raise the limit, never lower it.

```
monolith 4
main-cap 2          # this file: 3 000 lines; its parts: 1 500 each
```

- **The number** is 1 or more, written as digits with an optional decimal point and digits after it (`2`, `1.5`; not `.5`, `2.`, `+2` or `1e3`), and small enough that 1 500 × the number is at most 2 147 483 647.
- **The line** is written once, anywhere after the format line, in the main file only, without `id`, `repeat`, `only` or `except`. Anything else (an imported file holds it, a second one, a missing or extra value, a bad number) fails the load with `file:line: message`.
- **The limit** that is multiplied is 1 500, or `MONOLITH_ORGANIZE_LINES`; `MONOLITH_ORGANIZE_LINES=0` and a `.organize-off` file still turn the whole check off.
- **It does nothing else.** The map is the same scene with it or without it. The compiled form doesn't store it (like a `note`): only the hash of the text differs. Exports and game builds know nothing of it. The loader doesn't enforce any limit: it only checks the line.
- **Who writes it:** the developer. A request or an organize session never adds or raises it to get out of a split, unless the request asks for it.
- A monolith from before this statement refuses a map that uses it, with a line error (the format number stays 3: no existing map changes).

**Subfolders of `parts/`:** parts may lie in subfolders, and should when an area or a kind of part has more than a few files (balconies, interiors, grass blades, details, landmarks). Such files go into `parts/<area>/`, named after what is inside without repeating the folder's name (`parts/balconies/north-1.map`, not `parts/balconies/balconies-north-1.map`), one level deep as a rule. Where it helps, one file `parts/<area>.map` imports the folder's files in order and the main file imports only that one:

```
monolith 4                              # parts/balconies.map
import "parts/balconies/north.map"      # relative to the package folder, as every import is
import "parts/balconies/south.map"
```

`move-to-file "parts/balconies/north.map"` creates the folder, the file and the `import` line. Moving an existing part into a subfolder (move the file, change the path in the `import` line that names it) changes nothing the map shows: the box, scene and entity dumps stay identical but for `line` fields. A generator that writes the part, and `MAP.md`, name the new path.

**Splitting a map:** the AI splits a map with the edit-script command `move-to-file` ([code/mapedit.md](code/mapedit.md), "move-to-file"), by the procedure in `.claude/skills/organize-map/SKILL.md`: one part per area of `MAP.md`, the box dump, the scene and entity dumps and every viewpoint shot proven unchanged. The request queue starts that by itself when a map-text file grows over its limit, 1 500 lines unless `main-cap` raises the main file's (an *organize request*, [request-queue.md](request-queue.md) §5a; `MONOLITH_ORGANIZE_LINES`, a package opts out with a `.organize-off` file). When a whole group moves, its comments move with it: the block directly above its `group` line, and the comments and blank lines inside the group, each in front of the line it sat above, and the end-of-line comments of the `group` / `use` lines that go; a move that would lose a comment is refused.

**Splitting a map by hand:** move a run of lines (usually one or more whole `group`s) into a new file under `parts/`, give it the main file's `monolith N` line, and put `import "parts/<name>.map"` where the lines were. Repeat the `use` line that was active at the cut at the top of the part (a part starts with `"default"`), and a `group` line if the cut fell inside a group. Keep `env`, `spawn`, `viewpoint` and `main-cap` lines in the main file. Then check that `--dump-boxes` is unchanged.

### 2.11 Notes: text for whoever edits the map

A `note` line puts a text at a point in the world that only the editor shows: what a spot is for, what is still missing, a rule for one corner of the map. It is for whoever edits the map (people and AI sessions reading the `.map`), never part of the game.

```
note "door to the cellar goes here" 12 1.5 -4
note "stairs up from the west still missing" 7 2.4 -3 size 20 color 255 200 80
id 40 note "keep this wall at 3 m: the sniper line depends on it" -5.5 3.3 -5
```

| Part | Meaning |
|---|---|
| `"text"` | One line of text in double quotes, not empty. Like every string in the format it has no escapes, so it can't hold `"`; `#` inside it is text, UTF-8 is fine (the editor's font draws Latin letters; other characters show as `?`). |
| `x y z` | The point the note marks (metres, world space). |
| `size px` | Optional: the label's text size in pixels, 8..96; the editor draws the nearest of its text sizes (14, 16, 18, 20, 24 px). Default 16. |
| `color R G B` | Optional: the colour of the note's mark (0..255 each). Default amber. |

- **`id n` works as on every line** (the same number space as line and group ids: a note's id can't be another line's). `repeat` is refused: one line is one note.
- **Notes may go in any map-text file** (also imported parts, §2.10). Inside a group they belong to it for display only: they are no objects, so group moves don't move them.
- **Notes are not part of the scene:** no object, entity, collider or bounds; `--dump-boxes` and `--dump-entities` don't list them, and the look of the map never depends on them. A map reads, looks and compiles the same with and without its notes.
- **They never reach a game:** the compiled map (`--compile`, `--export`) doesn't store them ([compiled-map.md](compiled-map.md) §1), and a game's runtime has no code for them. Only the `.map` text keeps them (an export copies it unchanged, notes included, as the source to edit again).
- **In the editor** they show as labels in spectator and edit mode (**U** shows or hides them, the setting **Notes overlay**), hidden behind walls and beyond 60 m; edit mode selects, moves, retexts, duplicates and removes them, and the edit script has `note-add` / `note-text` and `select note` ([user-guide.md](user-guide.md#notes-u-shiftu), [code/mapedit.md](code/mapedit.md#notes)). `--dump-scene` lists them as `note` lines.

### 2.12 Variations: other looks of the same map

A map may hold **variations**: other looks of the same level (a winter, a night, after a fire), chosen when the map loads (`MS_LoadOptions.variation`, `--variation`) and, in a later round, switched while it runs. The design and every rule are in [variations.md](variations.md) (§1); a short reference:

```
variation 1 "winter"                                   # numbers 1, 2, 3 ... without gaps; names unique
variation 2 "thaw" parent "winter"                     # nested: winter plus its own changes
variation 0 "summer"                                   # optional: names the map as written ("base" otherwise)

in "winter" env sun.direction 0.35 -0.4 0.8            # an env key's value in the variation (main file)
in "winter" material "needles" albedo 205 215 220      # a material's keys in it (no paint keys)
in "winter" swap "grass" "snow"                        # everything drawn with grass is drawn with snow
in "winter" group "camp" swap "wood" "frozen wood"     # the same for one group
in "night" group "lanterns" shadow on                  # shadow of the group's models and lights
in "winter" group "path" material "snow"               # the group's boxes, shapes and models drawn with snow

model "models/tree.glb" -4 0 4 scale 3 variant "winter" model "models/tree_snow.glb" scale 3.5
box -12 0 -6 -8 3 -5 variant "winter" -12 0 -7 -7 4 -5           # all six numbers, or none
light point 6 2 -3 shadow on variant "winter" "night" shadow off variant "thaw" no depthBias
only "winter" shape sphere 1 -0.4 5 3 0.8 2 material "snow"     # only in winter (and its children)
except "winter" model "models/rock.glb" -2 0 8                  # everywhere but winter (and its children)
only "winter" fogzone -6 -1 -18 2 4 -10 fade 4 fog.density 0.03
```

- **`variation <n> "<name>" [parent "<p>"]`**: in the main file, before every line that names it; a parent declared before its child with a lower number. Variation 0 is the map as written.
- **`in "<v>" …`** changes something the map has, in *v* (never 0): `env` (every key but `shadow.size` and `shadow.cascades`, once per variation, main file only), `material` (adds up like `material` lines), `swap`, `group "<g>" swap|shadow|material`.
- **A material a line takes in a variation is defined before the line** (as `use` asks): one that a swap, a group `material` key or the line's variant gives a box, shape or model line must be defined above the first such line in the order the map is read (an imported file's lines stand at its `import` line), or the map is refused there: `material "snow" (in "winter", by the swap on line 48) is defined after this line (on line 52): define it before the first line it reaches`. The flattened map of a variation names the material on those lines.
- **`variant "<v>" ["<v2>"…] [<all the line's numbers>] [<key value>…] [no <key>…]`** at the end of an object line (`box`, `block`, `stairs`, `waffle`, `barrier`, `shape`, `model`, `light`, `fogbank`, `probe`): what differs in *v*. Everything from the first `variant` to the end of the line belongs to the variants. Keys per kind: box / block `rot material pivot`; stairs / waffle `material pivot`; barrier `rot pivot`; shape `shape rot material pivot`; model `model rot scale origin material material.N collide shadow pivot`; light every key but its type. `id`, `repeat`, `group`, `movable` and the keyword can't vary; a variant makes as many objects as the line.
- **`only` / `except "<v>"…`** is a prefix (beside `id` and `repeat`) on object lines and `fogzone` lines: whether the line is there. A name covers its descendants; 0 may be named. An object left out keeps its entity and its indices (no draw, shadow, collider, ray hit or bounds; `MS_EntityPresent` is false).
- **Resolving** (child wins over parent): the line; its variants along the chain; its group's keys (unless the variants set the key); the swap of its material (nearest variation of the chain, the group's before the map's, applied once), then the `in … material` keys; present unless `only` / `except` say otherwise. The environment: the `env` lines, then the chain's `in … env` values.
- **The format stays 3**: every new statement and key is optional (an older monolith refuses them with a line error).
- **Editing a variation** (manual edits, §2.9): while a variation is on screen, an edit of a value that variation (or one it is inside) writes in a `variant` edits that variant, any other value the line itself, so what you see is what you edit; the edit script has `variant`, `presence`, `variation-add` / `-rename` / `-remove`, `in-env`, `in-swap`, `in-material` for the lines themselves ([code/mapedit.md](code/mapedit.md#variations)).
- **Check a variation**: `--variation <n|name>` on `--shot`, the dumps, `--tri-report` and `--bench --headless`; `--flatten-variation <n|name> --map <pkg> --out <file.map>` writes the text with the variation resolved, line for line ([command-line.md](command-line.md)). `tests/variations` uses every statement and key.

