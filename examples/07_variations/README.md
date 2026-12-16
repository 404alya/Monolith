# 07_variations: one level in several looks (map, group and object variations)

A map may declare **variations**: other looks of the same level (a winter, a night), written next to
the lines they change ([docs/variations.md](../../docs/variations.md)). Every variation is built when
the map loads, so the game switches between them at run time without a stall; a group or a single
object can be shown in another variation than the map.

| In the map | In the game |
|---|---|
| `variation 1 "winter"`, `variation 2 "thaw" parent "winter"`, `variation 3 "night"` | `MS_LoadOptions.variation = 1` starts in winter; `MS_VariationCount`, `MS_VariationName`, `MS_FindVariation` |
| `in "winter" env ...`, `in "winter" swap "grass" "snow"`, `variant "winter" ...` on object lines | `MS_SetVariation(scene, v)` between frames, then `MS_ApplyEnvironment(scene)` as after the load: a prebuilt switch, nothing rebuilt |
| `group "camp"` (in `parts/camp.map`) with its own winter changes | `MS_SetGroupVariation(scene, MS_FindGroup(scene, "camp"), 1)`: the camp in winter while the map is not (a one-time rebuild of what it touches); `MS_VARIATION_FOLLOW` follows the map again |
| `id 41 box ... variant "winter" "thaw" <taller>` (the tent) | `MS_SetEntityVariation(scene, MS_FindEntity(scene, (MS_EntityId){ 41, 0 }), 1)`: just the tent |
| `only "winter" ...`, `except "winter" ...` | `MS_EntityPresent(scene, entity)`: false while the line is left out; the entity and its number stay |

Drawing, shadows, `MS_Collides`, `MS_Raycast` and the objects' records follow the variation shown.
The program's readout shows the map's, the camp's and the tent's variation, whether four objects are
present (a rock and the camp's stool not in winter, a snow drift only in winter, a lamp only at
night), and three collision probes (the pond's barrier, lowered in winter; the stool; above the
summer tent, inside the taller winter one).

The scene is monolith's test package `tests/variations`, copied as `scene/` and compiled. Built like
an exported game: the runtime without its editor parts.

```sh
examples/build/linux/07_variations/variations                        # V map, G camp, T tent
examples/build/linux/07_variations/variations --variation night --cycle 2   # the map's next variation every 2 s
examples/build/linux-test/07_variations/variations --shot ~/tmp-work/v.png --check  # test build: a shot + the self-check
examples/build/linux-test/07_variations/variations --shot ~/tmp-work/camp.png --variation summer --camp winter --view 3
```

`--check` prints and checks (exit status 1 when one fails): the lookups; an unknown variation
refused (`MS_LastError()`); for every map variation, a switch that only publishes the prebuilt one
(`MS_CacheStats.variationSwitches` up, `variationRebuilds` not), then the four objects' presence and
the three probes against what the map says; the map in summer with the camp in winter (the stool
gone, the tent grown, the rest of the map in summer) and back; the map in summer with only the tent
in winter; a map switch to night keeping the tent's own variation. `--cycle <s>` switches the map
every s seconds (with the test build's fixed 1/60 s frames, `--variation 0 --cycle 0.3` shows
winter in its shot, pixel-identical to `--variation 1`).
