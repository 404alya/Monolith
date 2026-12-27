# The map package and the `.map` format

A level is a **map package**: a folder with a plain-text `.map` file, a design brief and the files the map uses. You can edit the text by hand in any editor while monolith runs: it [reloads](glossary.md#hot-reload) the map on every save.

## Package layout

```
maps/<name>/
├── <name>.map     boxes, models, materials, lights, environment, spawn, viewpoints
├── MAP.md         the design brief
├── shaders/       surface shaders the materials use (.glsl)
├── models/        model files, each with a <file>.asset.md licence note
├── textures/      textures (PNG, JPG; HDR panoramas for the sky)
└── ASSETS.md      every external file: source, author, licence
```

- Every path inside a map file is relative to the package folder. Absolute paths and `..` are refused, so a package can be copied or exported as a whole.
- `--map <path>` takes the package folder or a `.map` file.
- A package is its own git repository: `monolith --new-map <name>` makes `maps/<name>/` with a ground slab, a grey `default` material, the daylight environment, a spawn and two viewpoints. Each finished [request](glossary.md#request) that changes it is one commit there, so `git -C maps/<name> log` shows what happened and `git revert` takes a change back.
- **`MAP.md`** is the [brief](glossary.md#brief): style and mood, scale and walkability (player size, step height, routes that must stay open), materials and palette, lighting, and rules for new content. Every request on the map is carried out in that style, so keep it true.

## Format versions

The current format is **4**. The first statement of a map is `monolith 4`; a file without it counts as format 1. An older map is refused with a message naming the way out: run `/migrate-map <package>` in Claude Code in this repository. It rewrites the map one step at a time and checks each step against the last monolith that read the old format. A map from a newer monolith asks you to update monolith. Compiled maps (`.mapb`) are not migrated: compile again ([export](export.md)).

## The statements by example

One statement per line; `#` starts a comment. Numbers are plain decimals. Y is up. A line number identifies an object.

```
monolith 4
group "plaza"                                   # what follows belongs to this group
box -4.5 0 40 -3 34 95                          # two opposite corners: a canyon wall, 34 m tall
block 6 0 -12 3 2.6 2                           # centre x, floor y, centre z, sizes: a 3 x 2 m stall, 2.6 m high
block 10 2.1268 -5 10 0.4 3 rot 0 0 30          # a ramp: rot yaw pitch roll, about the box centre
stairs 0 0 -40 22 40 0.3 0.75                   # cx baseY startZ width steps rise run, climbing -Z
waffle -30 30 12 92 -100 2 4 4                  # a facade with fins and ledges
shape cylinder 4 0 -6 1.2 3 1.2                 # sphere, cone, capsule, cube, plane work too
barrier -20 0 -20 -19 4 20                      # an invisible wall: stops the player, never drawn
fogbank 0 0 -40 60 7 25 density 0.12             # a bank of mist, 60 x 25 m, 7 m high, floor at y 0
probe 13 0 1 12 4 16                             # reflections in a room, 12 x 16 m, 4 m high
```

**Placement prefixes** go in front of a statement on the same line:

```
repeat 5 2 0 0 block -14 0 -4 1 2 0.3           # five posts, each 2 m further along x
repeat 4 9 0 0 repeat 8 0 0 9 block -36 0 -32 2.2 20 2.2   # up to 3 repeats make a grid
id 12 box 0 0 0 1 1 1                           # a stable name for the line
```

`repeat n dx dy dz` shifts position numbers only, never sizes or rotations. `id n` (1 to 2147483647, unique in the whole map) gives the line's objects an id that survives edits; without one the id comes from the line's text. The editor adds ids to lines it changes (**Ctrl+I** adds one by hand).

**Groups.** A `group "name"` line collects every box, model, light, barrier, shape, fog bank and probe after it, until the next `group`. Requests and the editor refer to things by group name. Use `id 40 group "door: east"` to give a group a number game code can find ([movable objects](movable-objects.md)).

**Materials.** A material is defined once, then selected with `use`:

```
material "needles" albedo 62 94 72 roughness 0.9 metalness 0
material "embers" albedo 30 14 8 emission 255 110 40 emission_energy 5
material "concrete" shader "shaders/concrete.glsl" uniform u_scale 1
use "needles"                                   # following boxes use it
use "default"                                   # back to plain grey
```

Colours are 0 to 255. Other keys name textures (`albedo_map`, `normal_map`), `collide off` (the player walks through, e.g. grass) and `shadow off`. A material is defined before a `use` names it. Hand-painted texels (draw mode) are stored in `paint` lines at the end of the file: [painting](painting.md). `paint_runtime off` keeps a game's run-time paint (marks, blood) off a material; `env paint.runtime 0` does it for the whole map.

**Environment.** One `env <key> <value>` line per setting; every key has a default, and `--new-map` writes them all out.

```
env sun.direction 0.55 -0.78 0.3                # the way the light travels
env fog.density 0.0085                          # grey haze
env sky.mode procedural
env tonemap.exposure 0.95
env color.contrast 1                            # keep at 1 in dark maps
```

Keys cover the sky, the sun, ambient light, fog, bloom, exposure and more. `shadow.cascades` (1 to 4, default 4) splits the sun's shadow into shells around the eye: finer shadow texels near the camera, the same soft edges as one map; `1` is the old single shadow map. Like `shadow.size`, it is read at start-up. A `fogzone x0 y0 z0 x1 y1 z1 fade 25 fog.density 0.015` line changes the fog while the camera is inside a box; with `sun.color` or `sun.energy` it changes the sun's colour or strength there too (`fogzone … fade 1 sun.color 255 40 28`: a red sun while you are in that room). A dusk or night map copies a similar map's `env` block and changes colours. Dark maps: keep contrast at 1, lower exposure instead, and keep the ambient sky brighter than the visible sky or shadows go black. `env skyLight.enabled on` makes places that see no sky dark: the sky's ambient light is dimmed by how much sky each spot sees (directly or through a window), so closed rooms and deep corridors go dark while the street stays as it was; `skyLight.floor` (default 0.1) is how much is left with no sky, `skyLight.full` (default 0.5) the visibility that keeps all of it. It is computed when the map loads and after every box edit (about a second on a very large map).

A `fogbank` line places separate mist: over a lake, in a hollow. `density` is how thick it is (0.05 thin, 0.12 a clear bank, 0.3 hides what is behind). Optional keys: `rot`, `color r g b`, `soft` (edge, 0 to 1), `noise <amount> <size>` (patches) and `drift <x> <y> <z>` (metres per second). Sun and shadows light it; lamps don't.

A `probe` line keeps reflections when the camera looks away from what is reflected. Its box is the room, or a piece of the street from house front to house front: `probe 13 0 1 12 4 16`. Surfaces inside it reflect what stands around them. For a long street use several boxes in a row, and small ones along shop windows: a small box covers a large one. Optional keys: `eye` (where the picture is taken), `rot` and `fade` (how far it reaches past the box, in metres). Moving objects aren't in the reflection.

Rain and other weather are not `env` keys: they are effects of a map's own code, a C file in the package's `runtime/` folder. See [map code](map-code.md).

**Lights, spawn, viewpoints:**

```
light point 0 1.1 0 color 255 130 50 energy 5 range 18 shadow on    # a campfire
light point -14 3.2 -11 color 255 40 160 energy 2 range 6           # a neon sign
light spot 4 6 0 0 -1 0 outer 40                                    # x y z, then the direction
light dir -0.3 -1 0.2 energy 0.5                                    # extra directional light
spawn 0 0 20 180                                # player feet x y z, yaw in degrees
viewpoint "Gate" 0 4 30 0 2 0                   # name, eye, target
```

Defaults: white, energy 1, range 16. Use `shadow on` for the few lights that matter; shadowed lights are expensive. An unshadowed light shines through walls, so give interior lights a `clip x0 y0 z0 x1 y1 z1` box of their own room. Viewpoints are what the arrow keys fly between and what `--view` and `--bench` use: add one per area worth seeing.

**Models.**

```
model "models/tree_pineTallC.glb" -30 0 15 rot 35 0 0 scale 12 origin bottom material.0 "needles" collide box -0.03 -0.05 -0.03 0.03 0.4 0.03
model "models/lamp.glb" 2 0 -6 origin bottom shadow off
```

glTF/GLB is preferred. `origin bottom` stands the model on y by its lowest point. `scale` is a factor (a model in centimetres needs `scale 0.01`). `material "name"` overrides every material slot, `material.N "name"` slot N. `collide` is `aabb` (default), `none`, or `box …` for a trunk only. Every model needs a recorded licence: [model library](model-library.md).

**Barriers and shapes** take the same prefixes, `rot` and `id` as boxes. Barriers show as a red overlay in spectator mode (**O**).

**Notes** are text for whoever edits the map, at a point in the world. Only the editor shows them (**U** hides or shows them); they are never part of the game: the compiled map and an exported program have none.

```
note "door to the cellar goes here" 12 1.5 -4
note "stairs up from the west still missing" 7 2.4 -3 size 20 color 255 200 80
```

One line of text in double quotes (no `"` inside), then the point. `size` is the label's text size in pixels, `color` its mark's colour; `id n` works as on other lines, `repeat` doesn't. Notes may go in imported files too.

**Imports.** A big map can be split over files:

```
import "parts/lake.map"                         # read in place of this line
```

No file of a map's text should have more than 1 500 lines. When one grows longer, the request queue splits it into parts by area by itself (see [how it works](how-it-works.md)). A part starts with its own `monolith 4` line, begins with the default material and no group, and may not hold `env`, `fogzone`, `spawn`, `viewpoint` or `main-cap`. A file is read once; ids stay unique across all files. Errors name the file and line.

**A higher limit for the main file.** `main-cap 2` in the main `.map` file doubles that file's limit to 3 000 lines; `main-cap 1.5` gives 2 250. The number is 1 or more. Imported files keep 1 500. Write it once, after the format line. It changes nothing in the map itself. It is for you to set: requests don't add it on their own. A monolith without this statement can't load a map that uses it.

**Variations** are other looks of the same map (a winter, a night) in the same lines: `variation 1 "winter"`, then `in "winter" env …` / `swap …` for map-wide changes, `variant "winter" …` at the end of an object line for what differs on it, `only "winter"` / `except "winter"` before a line for objects only some variations have. The full rules: [the map format](../docs/map-format.md) §2.12. **Edits while a variation is on screen** change what you see: a value that variation writes in a `variant` (its winter position, its winter `rot`) is edited there; anything else is edited on the line itself, which every variation without its own value follows (the edit's message says so). Removing or duplicating a line does it in every variation; to leave an object out of one variation only, use `except "<name>"` on its line.

## Limits you will hit

- At most 1 000 000 objects (boxes, models, lights, barriers, shapes, fog banks, probes) per map, and 4 MB per map-text file; imports nest at most 256 deep.
- A `repeat` that multiplies past the object limit fails with a clear message.
- Positions are limited to plus or minus 1 000 000 m; a spot light's `inner` angle must not exceed `outer`.
- Errors show as `file:line: message`; while the map has an error, the last good version stays loaded.
- Animations and skins in models are ignored (static pose).

Full reference: [docs/map-format.md](../docs/map-format.md), [docs/code/monolith_scene.md](../docs/code/monolith_scene.md)
