# phone: test map for phones

A test package, not a level: the map that exports to phones are tested and measured with. It is small and
light, and it uses every part of the renderer that can break on a phone, one part per viewpoint. Read this
file before any change; keep it at most 400 lines.

## Limits (starting values, to be corrected by measurement on phones)

| What | Limit | Now |
|---|---|---|
| package | 10 MB | about 0.12 MB |
| textures | 1024 px a side | brick 512 px, the lantern's own 1024 px, the rest at most 64 px |
| triangles in view | 100 000 | at most about 14 000, shapes included |
| samplers of its own in one material | 4, none in a blended one | 3 (`brick`), 2 (`sign`), else 1; blended: 0 |

`--tri-report` counts triangles per viewpoint without the `shape` lines (4 560 in the whole map).

## Viewpoints

| n | Name | What it tests |
|---|---|---|
| 1 | Everything | for speed: as much as possible at once, seen from above the south-east corner |
| 2 | Sun shadow | the mill's long shadow over the yard, the turning sails (map code, a moving shadow), normal and ORM maps |
| 3 | Shapes | every `shape` kind, textured, glazed and chrome; the emissive sign; a spot light with shadow over the door |
| 4 | Turned boxes | `rot`: a ramp, a leaning slab, a twisted stack, crates (`filter nearest`) |
| 5 | Cutout | ferns with a cutout texture and their shadows, a painted board (`paint`), a lantern |
| 6 | Fog bank | the drifting `fogbank` over the pond; at night the fireflies (a screen shader that reads depth) |
| 7 | Room | the reflection probe (polished floor, chrome ball), a shadowed lamp with `clip`, sky light (3-D texture) |
| 8 | Water and glass | blended surfaces in front of each other and of mist: two panes, water with a shader of its own; reeds (`instanced on`, a vertex stage) |
| 9 | Distance fog | columns up to 155 m away fading into `env fog.*`, small ones from coarser mesh levels |

## Engine verification

- **Pictures:** every viewpoint in both variations, with the behaviour and the effect clock fixed:
  `--variation <day|night> --view <n> --map-behaviour 60 --effect-time 1 --shot <file>`. Two runs are pixel-identical.
  Map code must be accepted first; a test uses a list of its own: `tests/map-code/accept.py <list> tests/phone`,
  then `MONOLITH_ACCEPTED_MAP_CODE=<list>`. Without its code the mill, water and reeds stand still and the fireflies are missing.
- **What must be seen:** 1 no part missing or black. 2 the shadow reaches the house. 3 the sign reads PHONE; at night
  the wet paving mirrors it. 5 holes between the leaflets, the heart upright. 6 mist with a soft edge, no box or stripes.
  7 the glowing panels in the floor and the ball. 8 the red pane tints what is behind it, the water shows the rocks below.
  9 no banding or sudden end.
- **The purple spot on the room's floor (7)** is right: the chrome ball as the probe took it, mirroring the sky only.

## Coordinates

North is -Z. The grass is at y 0, the yard (x -14 to 16.5, z -17 to 14) at 0.125, the room's floor at 0.25, the pond's
water at -0.15 (bed -0.75). Barriers stop the player at x -44 and 165, z -35 and 35.

## Style and mood

A mill yard on a hazy afternoon, or at night after rain. Friendly and simple: clear shapes, warm stone, brick and wood.
Every texture is pixel art; better shapes are welcome, blurred or photographic textures are not.

- Paint grid: 16 texels per metre (`env paint.grid 16`), the grid of every texture. The fern has 32.

## Scale and walkability

- Player: radius 0.3 m, height 1.75 m, eye at 1.62 m; steps up to 0.45 m; jumps ~0.9 m.
- Walkways need >= 2.2 m headroom; openings >= 0.6 m wide (better >= 1 m).
- From the spawn (0, 12) these stay walkable: into the room by its door (x 8 to 9.5, z -7), up the ramp to the platform
  (24.5, 2), to the pond, along the colonnade.

## Materials and palette

- **Laid over the world** (`shaders/pixel_tile.glsl`, one fetch): `grass`, `paving`, `wet paving` (night), `plaster`,
  `wood`, `polished wood`, `painted wood`, `leaves`. They fit a box of any size; corners belong on the 1/16 m grid.
- **One picture per face:** `brick` (4 x 4 m faces only), `crate` (1 x 1 m), `sail`, `sign`. Such a file's first row is
  the face's bottom row: `gen/make_assets.py` turns them over.
- **Plain:** `bark`, `rock`, `mud`, `iron`, `chrome`, `glaze`, `clay`. **Glowing:** `amber`, `cyan`. **Blended:** `water`,
  `glass`, `red glass`. **Instanced:** `reeds`.
- `brick` alone is trilinear and at least 128 px, so it is the texture that is compressed at load.
- No albedo below about 40 of 255 but on glowing things: nothing may be pure black.

## Lighting and atmosphere

- `day`: sun from the south-west, light haze. `night`: the moon from the south-east, wet paving, lamps and signs brighter,
  a second probe in front of the house.
- Four shadowed lamps: two lanterns, the room's lamp (points), the spot over the door. One more light without shadow at
  the sign. Shadow maps 4096 px, 3 cascades, 70 m.
- SSAO, SSIL, SSR, bloom and thin volumetric fog are on; the graphics preset decides what a phone runs.

## The map's code (`runtime/map.c`)

The sails (group `mill: sails`, id 1) turn 24 degrees a second in fixed steps. Water, reeds and fireflies move by the
effect clock. No random numbers, no wall clock: pictures must repeat.

## Rules for new content

- A new renderer feature gets a small example here, in the view it fits or in one of its own.
- Boxes and shapes first; models only light ones (under 1 000 triangles), CC0, recorded in `ASSETS.md` with a sidecar.
- Textures come from `gen/make_assets.py`. Shaders pass `check_surface_shader.py` plain and with `--es`.
- A map-text file has at most 1500 lines.

## Groups and landmarks

| Group | Where |
|---|---|
| `ground` | grass around the pond's hole, the yard |
| `mill: tower`, `mill: sails` | x -11 to -7, z 0 to 4, 20.6 m high; axle at y 10.5, z 5 |
| `house: walls`, `house: windows`, `house: sign`, `house: room` | x 4.5 to 15.5, z -15.5 to -6.5 |
| `shapes` | z -1, x 4 to 14 |
| `turned boxes` | x 18 to 28, z 0 to 8 |
| `planter` | x -6.5 to -1, z 5.5 to 9 |
| `pond` | x -30 to -16, z -2 to 12: water, reeds, rocks, panes, mist |
| `trees` | around the yard and along the colonnade |
| `lamps` | lanterns at (1.5, 6) and (-3.5, -5), the spot at (8.75, -6) |
| `colonnade` | x 34 to 155, z -2 and 6 |
| `edges` | barriers |
