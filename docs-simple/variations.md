# Variations: other looks of the same level

A winter version, night, after a fire: a **variation** is another look of the same map, written in the same `.map` file next to the lines it changes. A game picks one when it loads the map and can change it while it runs, for the whole map, for one group or for one object. Every variation is built when the map loads, so switching the whole map is instant.

## Declaring variations

```
variation 1 "winter"
variation 2 "thaw" parent "winter"      # winter, plus the thaw's own changes
variation 0 "summer"                    # optional: a name for the map as written (default "base")
```

Write them in the main `.map` file, near the top. Number them 1, 2, 3 … without gaps; your game may use the number, the map's other lines use the name. Variation 0 is always the map as written. A variation with a `parent` is its parent plus its own changes, and its own values win.

## Changing the whole map: `in`

| Line | Does |
|---|---|
| `in "winter" env sun.direction 0.35 -0.18 0.92` | an `env` key's value in winter (any key but `shadow.size` and `shadow.cascades`) |
| `in "winter" material "needles" albedo 205 215 220` | a material's keys in winter |
| `in "winter" swap "forest floor" "snow"` | everything drawn with one material draws with another |
| `in "winter" group "camp" swap "wood" "frosted wood"` | the same, for one group only |
| `in "winter" group "lanterns" shadow on` | every model and light of a group with shadows on |

## Changing one object: `variant`

Put `variant "<name>"` at the end of an object line, then only what differs:

```
light point 0 1.1 0 color 255 130 50 energy 5 shadow on variant "winter" color 255 150 70 energy 7
model "models/tree.glb" 3 0 5 scale 3 variant "winter" model "models/tree_snow.glb" variant "thaw" scale 3.2
box -12 0 -6 -8 3 -5 variant "winter" -12 0 -6 -7 4 -4      # new numbers: all of them
block 4 0 2 1 2 1 variant "night" "winter" material "dark"   # one variant for two variations
```

A variant may give the line all its numbers again, and any key the line takes (`rot`, `scale`, `material`, a model's file with `model "…"`, a shape's kind with `shape sphere`, a light's keys, `shadow`, `collide`, `pivot`); `no <key>` removes one. Keep the line's own keys before the first `variant`. Box and shape lines also take `material "<name>"` in the map as written.

## Objects in only some variations: `only`, `except`

```
only "winter" shape sphere 6 -0.4 3 3 0.8 2 material "snow"    # a snow drift, only in winter
except "night" box -12 0 -40 -10 3 -38                         # a stall packed away at night
```

`only "winter"` also counts for winter's children. An absent object isn't drawn, casts no shadow, doesn't block and isn't hit by rays, but your game can still find it (its id stays the same in every variation).

## In the editor

| Key | Does |
|---|---|
| **Y** / **Shift+Y** | the next / previous variation |
| **Alt+Y** | pick a variation by name; with objects selected, pick one for just those objects (or *follow* to let them follow the map again) |
| **Shift+O** | the variation overlay: objects that vary, coloured by what changes; hover for details; absent objects as faint outlines you can still click |

The groups panel (**F6**) and the id panel (**F5**) show what varies, and **Ctrl+Y** in the groups panel shows one group in another variation. While a variation is on screen, an edit changes that variation's value where it has its own, and the line itself otherwise (the screen says which). A request sent while a variation is on screen says so.

To check a variation from the command line: `--shot … --variation winter`; `--flatten-variation winter --map <package> --out <copy>/<name>.map` writes the map with winter written into its lines.

## In your game

```c
MS_Scene *scene = MS_Load("forest", &(MS_LoadOptions){ .variation = 1 });   // starts in winter
MS_SetVariation(scene, MS_FindVariation(scene, "summer"));                  // the whole map
MS_ApplyEnvironment(scene);                                                 // then your quality settings
MS_SetGroupVariation(scene, MS_FindGroup(scene, "camp"), 1);                // one group in winter
MS_SetEntityVariation(scene, entity, MS_VARIATION_FOLLOW);                  // an object back to following
bool here = MS_EntityPresent(scene, entity);
```

Call these between frames. After `MS_SetVariation`, apply the environment again (sky, fog and sun may differ). Switching the whole map is instant; showing one group or object in another variation rebuilds only what it touches, a short one-time step. Each variation costs memory only for what really differs; the sun's shadow maps are shared and drawn again right after a switch where the sun or the shadows differ (`.variationCaches = MS_VARIATION_CACHES_KEPT` keeps a set per variation instead: about 256 MB each at `shadow.size` 8192). A game short of memory loads with `.variationBuild = MS_VARIATIONS_ON_SWITCH`. The exported viewer switches variations with **V**; the example [07_variations](../examples/07_variations/README.md) shows all of it.

Full reference: [docs/variations.md](../docs/variations.md)
