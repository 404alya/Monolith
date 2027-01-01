# Variations of maps, groups and objects

Short version for people: [docs-simple/variations.md](../docs-simple/variations.md).

The design note of the round of 2026-12-09: how a map holds other looks of the same level (a winter version, night, after a fire), chosen when it loads and changed while the game runs, by the map, per group and per object. Status: **approved by the developer 2026-12-09** (§12, §13); in implementation. Implementation notes are appended per stream at the end.

Why it is in the map: a winter version is a design of the same level, so it belongs in the same text, next to the lines it changes (deterministic, checkable in dumps, moved by the editor's edits with the object), not in a second package with every line copied, where the two drift apart with the first edit.

**The one rule that everything below follows:** a scene in variation *v* is exactly what a plain load of the map's text with *v* resolved (the **flattened** text, §6.2) gives: the same boxes, models, lights, colliders, draws, caches and pixels. The runtime builds every variation the way a load builds a map and shares every piece that is equal; `--flatten-variation` writes that text, and every phase proves its variations against it.

## 1. Syntax

### 1.1 Declaring variations

```
variation 1 "winter"
variation 2 "night"
variation 0 "summer"            # optional: names the map as written (default name "base")
```

- In the main map file only (like `env`), each before any line that names it (in parse order, imports pasted in place: put them at the top).
- Numbers `1 … N`, each once, **without gaps** (a gap is an error naming the missing number), so `MS_VariationCount` is `N + 1` and a number is an index; names non-empty, unique (0's included), compared exactly, no `"`. The number is what game code may hard-code (`.variation = 1`); the name is what the map's other lines and the editor use.
- 0 is always the map as written. A map without `variation` lines has one variation and reads, dumps, compiles and draws exactly as before.

**Nested variations** (the developer, 2026-12-09): a variation may be declared inside another one, its **parent**:

```
variation 1 "winter"
variation 2 "thaw" parent "winter"          # winter, with the thaw's changes on top
variation 3 "blizzard" parent "winter"
variation 4 "night"
variation 5 "winter night" parent "winter"
```

- A child **is its parent plus its own changes**: everything the parent changes (its `in` lines, its variants, its `only` / `except`) applies to the child, then the child's own on top, where the child's value wins over the parent's for the same key. Without a `parent`, a variation's parent is 0, the map as written.
- The parent is declared before the child (so there are no cycles); nesting has no depth limit. Names stay unique across the whole map, so a name still names one variation everywhere (`MS_FindVariation`, `variant "thaw"`); the editor shows the path (`winter › thaw`).
- A child is an ordinary variation in every other way: it has its number, the map can be in it (`MS_SetVariation(scene, thaw)`), and a group or an entity can be shown in it while the map is in its parent or in any other variation (`MS_SetEntityVariation`). The usual case: the map in "winter", one tree in "thaw".

### 1.2 Map-wide changes: `in "<v>" …`

A statement that changes something the map has, in one variation. `<v>` is a variation's name (never 0: the map as written is the lines themselves).

| Statement | Where | Meaning |
|---|---|---|
| `in "<v>" env <key> <value…>` | main file | the key's value in *v*; checked like the same `env` key (`CheckEnvValue`); every key but `shadow.size` and `shadow.cascades` (init hints, read once before `R3D_Init`: `in … env shadow.size` and `in … env shadow.cascades` are errors that say so). The sun's shadow keys (`sun.shadow`, `sun.softness`, `sun.depthBias`, `sun.slopeBias`, `sun.range`) are ordinary keys here. A key at most once per variation |
| `in "<v>" material "<name>" <key value…>` | any file | the material's keys in *v* (every material key except `paint`, `paint_filter`, `paint_grid`: paint atlases don't vary this round). Several lines add up, as `material` lines do; the material must be defined first |
| `in "<v>" swap "<a>" "<b>"` | any file | every object drawn with material *a* is drawn with *b* in *v* (boxes, shapes, and models whose slot or override is *a*; a model slot drawn with its file's own material is not a map material and isn't swapped). Both defined, *a* ≠ *b*, *a* swapped at most once per variation and scope |
| `in "<v>" group "<g>" swap "<a>" "<b>"` | any file | the same, for the objects of group *g* only (every statement of the name) |
| (both swaps, and a group `material` key) | | the material a line takes by them is defined before the line in parse order (imports read in place), as `use` asks: the flattened text writes it on the line; else `file:line: material "<b>" (in "<v>", by the swap on line N) is defined after this line …` at the object line. Checked by the parser and again by the compiled reader (`VarMaterialOrder`: material and object lines with their files, and each file's import line, are in the records) |
| `in "<v>" group "<g>" shadow on\|off` | any file | `shadow` for every model and light line of *g* in *v* (boxes and shapes cast shadows by their material: change those with a swap or `in … material`) |
| `in "<v>" group "<g>" material "<m>"` | any file | every box, shape and model of *g* drawn with *m* in *v* (a model's `material` key) |

**Why `in … material` and `swap` both:** `in "winter" material "needles" albedo 235 240 245` is the short way to whiten one material everywhere; a swap draws with a *different* material that may have its own textures and shader (`swap "forest floor" "snow"`), and only a swap can be limited to a group.

**Fog zones** need no `in` form: a `fogzone` line takes the `only` / `except` prefixes of §1.4 like any other line (`only "winter" fogzone …`). `in` is for changing a value that exists; `only` / `except` for whether a line exists. (Changed from the task prompt's `in "winter" fogzone`: one rule for existence instead of two.)

### 1.3 Object lines: `variant "<v>" …`

A trailing key on any object line (`box`, `block`, `stairs`, `waffle`, `barrier`, `shape`, `model`, `light`, `fogbank`, `probe`), in any file: **what differs** in that variation. Everything from the first `variant` to the end of the line belongs to the variants, so the line's own keys come first.

```
variant "<v>" ["<v2>" …] [<numbers…>] [<key value…>…] [no <key>…]
```

- **Names:** one or more variations, as consecutive quoted strings (`variant "winter" "night" shadow off`); never variation 0. A line has at most one variant per variation.
- **Numbers:** when the first token after the names is a number, a run of **all** the line's positional numbers follows (`box` 6, `block` 6, `stairs` 7, `waffle` 8, `barrier` 6, `shape` 6, `fogbank` 6, `probe` 6, `model` 3, `light point` 3, `light spot` 6, `light dir` 3), replacing them. `repeat` shifts them like the line's own (each copy's variant moves with the copy). All of them, not some: one form, nothing to guess.
- **Keys:** the keys of the line's kind, replacing the same key on the line or adding it; `no <key>` removes one (`no clip`, `no material.1`, `no pivot`):

| Line | Keys a variant takes |
|---|---|
| `box`, `block` | `rot`, `material "<m>"` (§1.5), `pivot …` |
| `stairs`, `waffle` | `material`, `pivot` (they don't turn; the numbers must make as many boxes as the line: a `stairs` keeps its `steps`, a `waffle` its fins and ledges) |
| `barrier` | `rot`, `pivot` |
| `shape` | `shape <kind>` (another kind), `rot`, `material`, `pivot` |
| `model` | `model "<file>"` (another file), `rot`, `scale`, `origin`, `material`, `material.N`, `collide …`, `shadow on\|off`, `pivot` |
| `light` | every light key: `color`, `energy`, `range`, `falloff`, `specular`, `fogEnergy`, `inner`, `outer`, `shadow`, `depthBias`, `slopeBias`, `clip` (not its type) |
| `fogbank` | `density` (not `no density`), `rot`, `color`, `soft`, `noise`, `drift` |
| `probe` | `eye`, `rot`, `fade` |

- **Can't vary** (an error that says so): `id`, `repeat`, `group`, the keyword (a box can't become a model: write two lines with `only` / `except`), the number of objects a line makes, and `movable` (a unit is a handle game code keeps: it exists in every variation; a `movable` line may still have variants and `only` / `except`).
- `variant` on a `note`, `paint`, `group` or `use` line is an error.

**The other form, rejected (shown for the developer's choice, §12 Q1):** a whole replacement statement, `variant "winter" { model "models/tree_snow.glb" 1 0 2 rot 0 30 0 scale 1.2 }`. The parser would handle it as simply (parse the inner statement), but it copies every value of the line, so a move in the editor moves the base and leaves the winter copy behind, and every later edit has to keep two copies in step. The delta form lists only what differs: a moved tree stays one tree in every variation unless its winter numbers were written on purpose, and the edit ops (§8.3) edit one key.

### 1.4 Existence: `only` / `except`

```
only "winter" shape sphere 4 0 -6 3 0.6 2 material "snow"     # a snow drift, only in winter
except "winter" "night" model "models/flowers.glb" 2 0 5      # flowers in every variation but winter and night
id 40 only "base" light point 0 3 0 energy 2                 # 0 by its name: only in the map as written
```

- A line prefix beside `id` and `repeat`: `[id n] [only|except "<v>"…] [repeat …]… <keyword> …`; one of the two per line; variation 0 may be named.
- On object lines and `fogzone` lines.
- **An absent object keeps its entity** (ids and entity numbering are the same in every variation, as are box, model, light, shape and barrier indices) but has no draw, no shadow, no collider, no raycast hit, no place in any cache, and doesn't count in the scene's bounds. Game code asks `MS_EntityPresent`; its records stay readable (`MS_ObjectBounds` returns where it would be, so the editor can outline it). Decided default (task prompt §6), against an empty box: an empty box loses the outline and gives game code a box that looks real.
- A `variant` for a variation the line is absent in is an error (it could never show).
- **With nested variations** a list names a variation and its descendants: `only "winter"` is present in "winter", "thaw" and "blizzard"; `except "winter"` is absent from all three. The nearest named variation on the chain decides, so `except "winter"` together with a second line `only "thaw"` brings an object back in the thaw only. A line naming both a variation and one of its descendants in one list is an error (the descendant is already in it).

### 1.5 A new optional key: `material "<m>"` on box and shape lines

`box … material "snow"` draws the line's boxes with *m* instead of the active `use` (as `material` on a model line overrides its slots). Optional, so every existing line reads as before; the format stays 3. It is needed so that a variant can say `material "snow"`, and so that the flattened text (§6.2) can carry a group swap on the line itself without inserting `use` lines (which would shift every line number below and break the dump comparison).

### 1.6 How an object's values are resolved in variation *v*

The **chain** of *v* is the root's child down to *v* itself (for "thaw": winter, thaw; for a top-level variation: just itself). Each step below walks the chain from the root down, so a child's value wins over its parent's:

1. The line as written.
2. Its `variant` keys and numbers for each variation of the chain, in order (`repeat`-shifted; a later one replaces the same key or the numbers).
3. The `in "<…>" group "<g>"` keys of its group for each variation of the chain, unless step 2 set the same key.
4. Its material: the swap of its material for the nearest variation of the chain that swaps it (the group's swap before the map's at each step; applied once: `a → b` and `b → c` don't make `a → c`), then that material with the `in "<…>" material` keys of the chain applied in order.
5. Present unless `only` / `except` says otherwise (§1.4).

The environment: the `env` lines, then the `in "<…>" env` lines of the chain in order. Fog zones: the present `fogzone` lines.

### 1.7 Errors (each `file:line: message`, each triggered once in the test package, §10)

An unknown variation; a variation declared twice (number or name), with a gap, in an imported file or after a line that names it; a `parent` that is unknown, declared after the child, or 0 written out (no `parent` means 0); a list naming a variation and its descendant; `variant` naming 0; two variants of one variation on a line; a key the line's kind can't take or can't vary (`id`, `repeat`, `group`, `movable`, the keyword); the wrong count of numbers; a `stairs` / `waffle` variant that makes another number of boxes; `in … env shadow.size`; an `in … env` value out of range, or a key twice in one variation; `in … env` outside the main file; a swap to or from an undefined material, a material swapped twice in one scope, `a` = `b`; `in … material` with a paint key; `in … group` naming no group, or `shadow` / `material` on a group that has nothing that takes it; `only` and `except` on one line; `variant` for a variation the line is absent in; `variant`, `only` or `except` on a line that takes none.

### 1.8 The format version stays 3

`variation`, `in`, `variant`, `only`, `except` and the box `material` key are new statements and optional keys, as `movable` was ([movable-objects.md](movable-objects.md) §1.5): a map without them reads exactly as before, an older monolith refuses them with a line error. No migration.

### 1.9 Two maps, two styles (the developer's examples)

A winter forest (lines from `maps/pine_forest` with the changes a winter needs; the material `"snow"` and the file `tree_pineSnow.glb` are made up for the example):

```
variation 1 "winter"

in "winter" env sun.direction 0.35 -0.18 0.92        # a low, cold sun: long shadows
in "winter" env sun.color 200 215 255
in "winter" env sun.softness 5                       # softer in the haze
in "winter" env fog.color 200 210 230
in "winter" env sky.skyTopColor 120 140 180
in "winter" material "needles" albedo 205 215 220    # snow on every pine's needles
in "winter" swap "forest floor" "snow"               # the ground: another material, its own texture

light point 0 1.1 0 color 255 130 50 energy 5 range 18 shadow on variant "winter" color 255 150 70 energy 7
model "models/tree_pineTallC.glb" -30.07 0 15.26 rot 35 0 0 scale 12.84 origin bottom variant "winter" model "models/tree_pineSnow.glb"
only "winter" shape sphere 6 -0.4 3 3 0.8 2 material "snow"          # a drift that casts its shadow
in "winter" group "path: lantern posts" shadow on                       # the lanterns shadowed in winter only
```

A brutalist night (lines like `maps/monolith`'s; `"glass lit"` and the group name are made up):

```
variation 1 "night"

in "night" env sun.energy 0.3
in "night" env sun.color 150 170 255
in "night" env tonemap.exposure 1.6
in "night" env ambient.energy 1.2                    # color.contrast stays 1 (r3d-pitfalls §4)
in "night" swap "lamp dead" "lamp cold"              # the dead ceiling lamps come on
in "night" group "tower: storey 3" swap "glass" "glass lit"
light point -86.5 1 -116.583333 color 255 120 45 energy 2.5 range 5 shadow on variant "night" energy 4
only "night" light point 4 6 -20 color 196 222 255 energy 3 range 10 clip 0 4 -24 8 8 -16
except "night" box -12 0 -40 -10 3 -38               # a market stall packed away at night
```

## 2. Data model: one set per variation

A **set** is everything a load publishes (today's `SceneData`): object records, colliders and their BVH, entity components, draws, caches, environment. Each built variation (and the current mix of group and entity variations, §4.3) has one. **A switch publishes another set** (`Publish`: the `MS_Scene` arrays point to it); nothing per frame checks which variation an object is in.

- **Stable across sets:** entity count, numbering and ids; box, model, light, shape and barrier indices (an absent object keeps its slot); group records; movable units; `modelFiles[]` (the files every variation uses, in first-reference order; a file used only in winter is loaded at load).
- **Per set** (read the fields again after a switch, as after `MS_MakeGroupMovable`): the objects' records (bounds, transforms, refs, materials), `materials[]` (the map's list with the set's `in … material` keys applied; a mix appends one record per material and variation it needs, named `"<name> (<variation>)"`), `colliders[]` (a variant model's `collide` may give it another number of colliders, so collider indices are per variation) and the BVH, `entityPresent` (NULL when everything is present), `entityTransforms`, `lights[]`, `fogZones[]`, `bounds`, the environment.
- **New public data:** `variations[]` (§3), `entityPresent`.

## 3. Runtime API (not editor-only: exports have it)

Load options (zero-initialised options keep today's behaviour):

| Option | Meaning |
|---|---|
| `MS_LoadOptions.variation` | the map's variation the scene starts in (0 default). Out of range: the load fails with a message naming the count |
| `.variationBuild` | `MS_VARIATIONS_PREBUILD` (default): every variation's set built at load; `MS_VARIATIONS_ON_SWITCH`: only the starting one, the others at their first switch (or `MS_BuildVariation`) |
| `.variationCaches` | `MS_VARIATION_CACHES_REDRAW` (default since 2026-12-24): one set of maps, redrawn after a switch where the variation's changes reach (no memory per variation; a switch costs those redraws); `MS_VARIATION_CACHES_KEPT`: each set keeps its own shadow maps where they differ (§4.2) |

Calls:

| Call | Does |
|---|---|
| `MS_VariationCount(scene)` | 1 + the declared variations (1 for a map without them) |
| `MS_VariationName(scene, v)` | its name (`"base"` for an unnamed 0), NULL out of range |
| `MS_FindVariation(scene, name)` | its number, −1 for none |
| `MS_SetVariation(scene, v)` / `MS_GetVariation(scene)` | the map's variation. With a prebuilt set and no group or entity variation set, it only publishes that set (no allocation, upload or compile; logged with its time). Then call `MS_ApplyEnvironment` (+ `MS_ApplyQuality`), as after a reload |
| `MS_SetGroupVariation(scene, group, v)` / `MS_GetGroupVariation` | a group's variation, `MS_VARIATION_FOLLOW` (−1) = follow the map. Takes the rebuild path (§4.3): a one-time step, logged |
| `MS_SetEntityVariation(scene, entity, v)` / `MS_GetEntityVariation` | one entity's, −1 = follow its group, then the map |
| `MS_SetEntityVariations(scene, entities, count, v)` | many entities in one rebuild |
| `MS_EntityVariation(scene, entity)` | the variation it is shown in (resolved: entity → group → map) |
| `MS_EntityPresent(scene, entity)` | false while `only` / `except` leaves it out |
| `MS_EntityVaries(scene, entity, v)` | what differs from variation 0 there: `MS_VARIES_PRESENCE`, `_GEOMETRY`, `_LOOK`, `_SHADOW`, `_MATERIAL` bits (the editor's overlay; games may use it) |
| `MS_BuildVariation(scene, v)` | builds a set now (with `MS_VARIATIONS_ON_SWITCH`, at a loading screen); true when it is built |
| `MS_GetVariationStats(scene, v, &out)` | per set: built or not, pieces own vs. shared, GPU and CPU bytes own, build time |

- Call them between frames (outside `R3D_Begin` … `R3D_End`, as `MS_MakeGroupMovable`): they replace what draws.
- They refuse an unknown variation, group or entity (false, `MS_LastError()`).
- **The environment is not applied by `MS_SetVariation`** (decided default): the caller re-applies (`MS_ApplyEnvironment`, then `MS_ApplyQuality` and its own overrides), exactly as after `MS_Poll`'s `MS_RELOADED`, because a program layers its quality settings and toggles on top and a setter that wrote the environment would drop them. The sky and ambient maps are prebuilt, so re-applying is cheap. Group and entity variations never change the environment.

## 4. Building, switching and caches

### 4.1 Prebuilt sets that share pieces

At load the runtime builds the starting variation's set as a load builds a map (the **reference set**), then each other variation's set **the way a live edit builds a changed text** ([live-editing.md](live-editing.md) §3): its objects matched against the reference set's by content (`LiveMatch`), and every piece whose inputs are equal **is the reference set's own object**:

| Piece | Shared when |
|---|---|
| a merged mesh (one material, one 32 m cell) | the same boxes in the same order with the same hidden faces (its material may differ: a swap between two materials of the same draw kind, opacity, cull and shadow re-points the range) |
| an instanced box buffer, a model group's or shape group's instance buffer | the same instances |
| colliders and the collider BVH | the same colliders (one changed collider: the set's own copy) |
| picking triangles of a model file | always (per file) |
| a material's GPU material, shader alias, textures | equal keys (`lookHash` per material) |
| the sky cubemap, the ambient map | equal sky / ambient keys |
| a shadowed light's map | the same light and the same casters in its range |
| the sun shadow maps (a tile pair per cascade) | the same sun direction and the same casters (`variationCaches` KEPT; §4.2) |
| the AO grid (CPU) | the same boxes (occluders) |

**Nested variations are built from their parent's set**, not from the reference set: a "thaw" that changes three trees of "winter" is "winter" plus three trees, so it matches against "winter" and shares everything else with it (the sets are built parents first). A set shares only with a set built before it, so the ownership is a tree that is freed children first.

The reference set owns what it built; another set owns only what it built itself and is freed first. A map without `variation` lines has one set and runs exactly the code it ran before (no matching, no extra memory: checked by the frame-time and memory reports, §10). Shader variants every set draws with are compiled at load (a first frame drawn into a 1 × 1 target per set, or R3D's variant compile; stream B decides from the code), so a switch never hitches on a compile.

**Why the live-edit path:** it is the one code in the runtime that already builds a changed scene from a built one, keeps every equal piece, and is proven pixel-identical to a fresh load (`--edit-script` vs. `--apply-edits`). It moves out of `#ifdef MONOLITH_EDITOR` as far as variations need it (`LiveMatch`, `UploadBoxesLive`, the borrow / release, `Restamp`), as the preview code did for movable units; the export keeps no parser (`./build.sh test export_strip`).

### 4.2 Shadow maps, AO volume, fog cache

These are caches drawn on demand today (sun tiles by eye position, light maps on the first frame, AO and fog bakes once per load).

- **`MS_VARIATION_CACHES_KEPT` (the default until 2026-12-24):** a set whose changes reach a shadowed light's range, or that changes the sun's direction or casters, gets its own maps. They are drawn the first time that set draws (as a load's are, logged in "first frames"), and a later switch draws nothing. The price, measured in Phase 2: the sun's tiles were ~268 MiB at `shadow.size` 8192 per such variation, 96 to 128 MiB in the compact layout (a winter with another sun direction is one), a full point-light cube 48 MiB (`docs/architecture.md` §7.1).
- **`MS_VARIATION_CACHES_REDRAW` (default since 2026-12-24, the developer: no video memory for a variation that isn't shown):** one set of maps; a switch re-stamps them as a live edit does (`Restamp` with the bounds of everything that differs between the two sets), so only the tiles and light maps the changes reach are drawn on the next frame (~1 ms a tile on the largest map). No memory per variation.
- **The AO volume and the fog cache are one texture each inside R3D** (`R3D_SetWorldOcclusion`, `R3D_BakeFogSunVisibility`), so a set can't keep its own without an R3D patch. Both are off by default (`aoVolumeVoxel`, `fogCacheVoxel` are quality settings). Without a patch: each set keeps its AO grid on the CPU (shared when the boxes are equal) and a switch uploads it (`R3D_SetWorldOcclusion`, a few MB); the fog cache is baked again on the next frame where the casters or the sun differ. Phase 2 measures both; an R3D patch (several volumes, switched by handle) only if a switch with them on costs more than a frame, and **asked first**.

### 4.3 Group and entity variations: the rebuild path

A mix can't be prebuilt (every group times every variation). Setting a group's or an entity's variation builds a **mix set** from the current set by the same live path: its objects' records come from the prebuilt sets (their variation's), and what mixing changes beyond them is rebuilt where it lies, the cheapest way that gives the flattened mix's data:

| Change | Rebuilt |
|---|---|
| a swap between materials of the same draw kind, opacity, cull and shadow | the draw ranges' material only |
| a model's file, slot materials or transform | the affected model groups' instance buffers |
| changed boxes or shapes, `only` / `except`, a change of opacity, cull or draw kind | the affected 32 m cells' ranges and the hidden faces next to them |
| changed geometry or presence | the colliders and the BVH |
| changed casters or shadow keys | the sun tiles and light maps they reach; the AO volume and fog cache where they lie (the code `MS_MakeGroupMovable` uses) |
| a material in another variation | a mix material `"<name> (<variation>)"` (its GPU material shared when its keys equal the other set's) |

One mix set at a time (the current one), freed when everything follows the map again; `MS_SetVariation` with a group or entity variation set rebuilds the mix against the new map variation (not instant: logged). Each step is logged (`monolith_scene: group "clearing: camp" in variation "winter": 4.1 ms (2 cells, 1 model group, 1 light map, colliders)`) and counted in `MS_CacheStats` (`variationRebuilds`, `variationRebuildMs`).

**A group switched often** (decided default): no prebuilt unit this round. The rebuild is scoped to the region the group touches; the movable round measured the similar stall at 7–12 ms per group on the largest map, most of it the hidden-face grid over all boxes. If Phase 2 measures a group switch over a frame on a shipped map, the remedy is a map key (`in "<v>" group "<g>" prebuild`) that builds that group's mix with the variations at load; proposed then, with the numbers.

**`MS_VARIATIONS_ON_SWITCH`** builds a variation's set at its first switch by the same path (from the reference set), then keeps it: the first switch is a stall, later ones are instant.

### 4.4 Movable units across a switch

Units of `movable` lines are known at load: every set is built with them out of the static draws. A group turned after the load (`MS_MakeGroupMovable`) is taken out of every built set at that moment (its stall grows with the number of built sets; logged). A unit whose objects vary takes its rest records from the new set and keeps its pose (re-posed after the switch). An absent object of a unit draws nothing.

### 4.5 Stats and log

`MS_CacheStats` gains `variationSwitches`, `variationSwitchMs`, `variationRebuilds`, `variationRebuildMs`; `MS_GetVariationStats` reports each set (built, pieces own / shared, GPU and CPU bytes own, build time). One log line per switch: `monolith_scene: variation "winter" in 0.04 ms (prebuilt)`, and per load with variations: `variations: 2 built in 61 ms, 38 MiB own (winter: 31 of 412 meshes, 2 of 9 buffers, sky, sun tiles)`. Phase 2 reports, per map: load time and GPU memory with all prebuilt, with `ON_SWITCH`, and of variation 0's flattened map (`docs/architecture.md` §7).

## 5. Compiled map (version 17)

`CM_VERSION` 16 → 17. Sections 1–24 keep their layouts and hold the map as written; a map without variations writes them byte for byte as before, plus the new sections empty. New:

| Id | Section | Record | Bytes |
|---|---|---|---|
| 25 | variations | `u32 name; i32 parent, line, file`: record *i* is variation *i* (record 0: variation 0, parent −1, line 0 when unnamed); `parent` < *i* (0 for a top-level variation) | 16 |
| 26 | variation lists | `u32 variation`: the lists `only` / `except` and multi-name variants point into | 4 |
| 27 | variation environment | `u32 variation, key, type; u32 value[6]; i32 line, file` (the env record of section 14 with its variation) | 44 |
| 28 | variation materials | `u32 variation, material; i32 line, file` + the material record of section 4 with the keys applied (uniforms and samplers appended to sections 5 and 6) | 224 |
| 29 | swaps | `u32 variation, group` (a group name's string, `0xFFFFFFFF` = map-wide)`, from, to; i32 line, file` | 24 |
| 30 | group keys | `u32 variation, group (name), set` (bit 0 shadow, 1 material)`, shadow; i32 material, line, file` | 28 |
| 31 | presence | `u32 stmt, kind` (1 only, 2 except)`, listFirst, listCount` | 16 |
| 32 | variant statements | `u32 variation, stmt; u32 first[6], count[6]` (into sections 33–38 by kind: box, model, light, shape, barrier, pivot)`; i32 line, file` | 64 |
| 33–38 | variant boxes, models, lights, shapes, barriers, pivots | the layouts of sections 2, 10, 7, 22, 21, 24: every object of a varied statement in that variation, resolved (`repeat`-shifted); variant boxes' turns in section 39 (layout 17), variant models' colliders and slots appended to 11 and 12 | — |

Variants are stored **resolved** (the records the parser makes for the line in that variation), so a game build, which has no parser, reads them like any other record; swaps, group keys and material keys are stored as rules and applied at load by the same code for both inputs. The reader checks them as the parser does (every check of §1.7 that the records can fail: variation numbers in range, statements in range and in order, a variant's object count and kind equal to the statement's, materials and groups defined, env values by `CheckEnvValue`, no `shadow.size`). Section 9 lists every model file any variation uses.

## 6. Flags, dumps and the flatten proof

### 6.1 Flags

`--variation <n|name>` on `--shot`, `--dump-boxes`, `--dump-scene` / `--dump-scene-diff`, `--dump-entities`, `--tri-report`, `--bench --headless`, `--compile` (no: a compiled map holds every variation) and the editor (the view, §8). `--flatten-variation <n|name> --map <pkg> --out <file.map>` (§6.2). `--dump-collision <file>` (new, Phase 1): a fixed set of probe boxes and rays over the map's bounds (a grid, deterministic) with `MS_FirstCollision`, `MS_ColliderTop` and `MS_Raycast` results, so collision and picking are compared as text.

### 6.2 Flattening

`--flatten-variation v` writes the package's map text with *v* resolved (a nested *v* with its whole chain, §1.6) into the scratch path given (with its imported parts next to it under the same relative paths), **line for line**: every output file has exactly the lines of its source, so every `line N` in a dump stays the same.

- a line with a `variant "<v>"`: the variant's numbers and keys written into the line, every variant removed;
- an absent line (`only` / `except`): a comment, `# (absent in "winter") <the line>`; a present one loses its prefix;
- `variation` and `in` lines: comments; except an `in "<v>" env` whose key the map has no `env` line for, which becomes that `env` line (an existing `env` line gets the value instead);
- `in … material` keys: written into the material's line that sets that key last, else appended to its first line;
- swaps and group keys: written onto each affected object line (`material "<b>"` on box and shape lines, §1.5; `material` / `material.N` / `shadow` on model lines; `shadow` on lights);
- with `--flatten-group "<g>" <v>` / `--flatten-entity <id>:<i> <v>` (Phase 2's mix test) only those lines resolve in *v* (an entity of a `repeat` line is refused: pick a single-object line), and the mix materials are appended at the end of the main file as `material "<name> (<v>)" …` lines.

**The proof** (every later phase): the map loaded in *v* (`--variation v`, from the text and from the `.mapb`) equals the flattened text loaded plainly in box dump, scene dump, entity dump, `--dump-collision`, `--tri-report`, `MS_CacheStats` and shots (0 px). Two rules make the dumps comparable:
- **A dump in a variation prints the scene as the flattened load lists it:** absent objects are left out and every printed index (boxes, models, colliders, entities, model files) is counted over what is present, in the flattened order; nothing else is printed for variation data (the annotations of §6.3 are printed only without `--variation`).
- **Entity ids:** a varied line without an `id` has another implicit key in the flattened text (its tokens differ). The entity dumps are compared with the implicit keys of varied lines masked (a `--dump-entities` field the compare script masks); explicit ids must be equal.

### 6.3 Dumps of a map with variations (without `--variation`)

Maps without variation data dump byte for byte as before. With it (as [movable-objects.md](movable-objects.md) §7 did): the counts line gets ` variations N`; after the objects, one line per variation (`variation <n> "name" env <k> materials <k> swaps <k> groupkeys <k> variants <k> only <k> except <k>`), one per rule (`swap …`, `groupkey …`, `varenv …`, `varmaterial …`), and one per varied statement (`varies line <l> only|except "<v>"… variant "<v>" <the variant's tokens>`). `--dump-entities` gets ` varies <bits>` on entities with variation data.

## 7. Live edits and hot reload

- **Kept by number** across hot reloads and live edits: the map's, each group's (by name) and each entity's (by id) variation; a number that no longer exists falls back to 0 (follow, for groups and entities) with a log line.
- `lookHash` hashes `variation` and `in` lines (they change no object); `variant` keys and `only` / `except` are part of their object lines, so `LiveMatch` sees them through the current set's resolved records (an edit that changes only the winter numbers of a line changes no object in variation 0).
- **The editor builds on switch** (`MS_VARIATIONS_ON_SWITCH`, decided default): a live edit rebuilds only the set on screen and drops the others (built again at the next switch), so editing a map with variations costs what editing it costs today. Games and the exported viewer prebuild.

## 8. The editor (Phase 3)

### 8.1 On screen

- The variation on screen is a **view setting** (kept across hot reloads and live edits; not saved with the map). The spectator HUD names it when the map has variations (`variation: winter › thaw (2 of 5)`).
- **Keys** (free in spectator and edit mode, checked against `src/keyspanel.c`): **Y** the next variation, **SHIFT+Y** the previous one, **ALT+Y** a list to pick one by name (the shared `UiList`, type to filter), **SHIFT+O** the variation overlay (next to **O**, the barrier overlay). `--variation` starts the editor in one. The settings panel (F2) gets a *Variation* row when the map has variations.

### 8.2 Which objects vary (the overlay, SHIFT+O)

Every object with variation data tinted by kind (scene-side colours, module constants): geometry or mesh (numbers, `rot`, `scale`, `origin`, a model's file, a shape's kind, `collide`) orange; look (material keys on the line, light colour and energy) blue; shadow (`shadow`, a light's shadow or biases) violet; `only` green, `except` red; drawn with a material a swap or an `in … material` changes, a thin cyan outline. A label on hover names what changes (`winter: model tree_pineSnow.glb, shadow on`). Objects absent from the variation on screen show as a faint outline while the overlay is on (selectable and editable); a moved or resized object shows its base place as a dashed outline. The groups panel (F6) shows each group's swaps and keys per variation and can set a group's variation for viewing (`MS_SetGroupVariation`); the id panel (F5) and the crosshair info list an object's variants.

### 8.3 Edits while a variation is on screen (decided default)

Manual edits and requests edit the lines as written (base values); **an edit that changes a value the variation on screen overrides edits the variant instead** (moving a tree whose winter numbers are written, while winter is on screen, rewrites the winter numbers), so what you see is what you edit. A value the variation doesn't override is edited on the base line (it changes every variation that doesn't override it): the HUD says so on the first such edit in a variation (`edited the base line: every variation without its own value follows`). New edit-script ops ([code/mapedit.md](code/mapedit.md)), each the smallest text edit with its self-check, one undo step:

| Command | Writes |
|---|---|
| `variant "<v>" <numbers or keys…>` / `variant "<v>" no <key>` / `variant "<v>" remove` | the selected lines' variant for *v* (keys added, replaced, removed; the whole variant removed) |
| `presence only\|except "<v>"… ` / `presence remove` | the selected lines' prefix |
| `variation-add <n> "<name>"` / `variation-rename "<old>" "<new>"` (every line naming it) / `variation-remove "<name>"` (refused while a line names it) | the `variation` lines |
| `in-env "<v>" <key> <value…>` / `in-env "<v>" <key> remove` | an `in … env` line |
| `in-swap "<v>" ["<group>"] "<a>" "<b>"` / `… remove` | an `in … swap` line |
| `in-material "<v>" "<m>" <key value…>` / `… remove` | an `in … material` line |

### 8.4 Requests

A request sent while a variation is on screen records it in `request.json` (`"variation": {"number": 1, "name": "winter"}`, bundle format 10) and `request.md` (a line under the view: *Variation on screen: winter (1). Edit its variant keys for what should change in winter only; the base line for what should change everywhere*). The `map-request` and `map-editing` skills say how to edit a variation (variant keys vs. base lines; verify with `--variation` shots and `--flatten-variation`).

## 9. Export and example (Phase 4)

`--export` of a map with variations ships them (the `.mapb` holds them). The exported viewer cycles variations with **V** and shows the name; `--variation <n|name>` on its command line. **New example `examples/07_variations`** (decided default: `06_doors` stays about doors): loads `tests/variations` compiled with `.variation = 1`, switches the map, a group and one entity at run time, checks presence and collision (`--check`), with a `--shot` test build.

## 10. Tests and the test package

- **`tests/variations/`** (tracked, decided default: the test of §10 needs it and every later phase reuses it): every statement and key of §1, at least a variation that adds and removes objects, one that swaps a model file and moves / resizes boxes, one that turns shadows off and on (an object's, a material's, a shadowed light's, the sun's), one that changes collision; a `movable` door and a group to turn; a part file. `tests/variations-errors/` (or cases in `./build.sh test parse_error`): each message of §1.7 once.
- **`./build.sh test variations`** (Phase 2): for the test package and each map with variations, in both build modes and both cache modes: load 0, switch to every *v*, shoot and `--dump-collision`; load *v* directly, the same; back to 0, the same; one group and one entity in another variation against the mix flatten; a switch with a turned group and the `movable` door. All pairs 0 px and collision-identical.
- Maps without variations: box, scene and entity dumps byte-identical, viewpoint shots 0 px, full-run A/B bench within noise, memory unchanged.

## 11. Streams

| Stream | Phase | Files | Order |
|---|---|---|---|
| A: runtime data | 1 | `runtime/monolith_scene.c/.h`, `src/main.c` (flags), `src/dumpscene.c`, `src/flatten.c` (new: the flatten writer), `tests/variations`, `tests/unit/parse_error_test.c`, `build.sh`/`nob.c` | first, after approval |
| B: runtime switching | 2 | `runtime/monolith_scene.c/.h`, `nob.c` (the test) | after A (A's agent continued) |
| C: editor view | 3 | `src/spectator.c`, `src/designer.c`, `src/groupspanel.c`, `src/idpanel.c`, `src/inspector.c`, `src/settings*.c`, `src/keyspanel.c`, `src/main.c` | after A, beside B (switching stubbed as a reload in the variation until B merges) |
| D: edits and requests | 3 | `src/mapedit.c`, `src/editmode.c`, `src/launcher.c`, the `map-request` / `map-editing` skills | after A, beside B and C |
| E: export, example | 4 | `src/export.c`, `runtime/export/viewer.c`, `examples/07_variations` | after B |
| F: map variations | 5 | `maps/pine_forest/`, one more map | after B and C |

## 12. For the developer's approval (before Phase 1)

**Q1. The syntax** (§1): `variation`, `in "<v>" env|material|swap|group`, `variant "<v>" …` in the delta form (§1.3; the whole-statement form shown there is the alternative), `only` / `except` (also on `fogzone`, instead of `in … fogzone`), and the new `material` key on box and shape lines (§1.5). Examples on two styles: §1.9.

**Q1b. Nested variations** (§1.1, added at the developer's request): `variation <n> "<name>" parent "<p>"`; a child is its parent plus its own changes (child wins), names unique map-wide, `only` / `except` of a variation cover its descendants, a child's set is built from its parent's and shares with it.

**Q2. The API names** (§3), and that `MS_SetVariation` leaves re-applying the environment to the caller.

**Q3. Shadow maps per variation** (§4.2): (changed on 2026-12-24: redraw is the default) the default keeps each variation's own sun tiles and light maps where they differ (your "prebuilt": a switch draws nothing), at ~268 MiB per variation that changes the sun or its casters at `shadow.size` 8192; `MS_VARIATION_CACHES_REDRAW` is the memory-saving option (a switch redraws what the change reaches on the next frame). The memory budget question of the task prompt comes after Phase 2's measurements with both modes measured.

**Q4. AO volume and fog cache** (§4.2): one texture each inside R3D; without a patch a switch re-uploads the AO grid and re-bakes the fog cache (both off unless a quality setting turns them on). An R3D patch only if Phase 2 measures more than a frame, and asked first then.

Decided defaults (reported, not blocking): absent objects keep their entity and records (`MS_EntityPresent`); edits while a variation is on screen go to the variant where the variation overrides the value (§8.3); keys Y / SHIFT+Y / ALT+Y / SHIFT+O; a new `examples/07_variations`; `tests/variations/` tracked; the editor builds on switch; no prebuilt group units this round.

## 13. The developer's decisions

- 2026-12-09 (task prompt): a variation may differ in anything an object or the map has, shadows, objects, meshes and geometry included; every variation is built when the map loads by default, sharing every piece equal to another variation's.
- 2026-12-09, Phase 0 approval: the syntax (§1, delta-form `variant`, `only` / `except` on fog zones, the box `material` key) and the API (§3) as written; `MS_SetVariation` leaves the environment to the caller; **separate shadow maps per variation** (`MS_VARIATION_CACHES_KEPT`, the default) over redrawing on a switch; the AO volume and fog cache are uploaded / baked again on a switch without an R3D patch, unless Phase 2 measures more than a frame.
- 2026-12-09 (after reading the first draft): variations nest: a variation inside another (a thaw or a blizzard of the winter), the map in winter while one object or group shows a winter's child.
- 2026-12-09, Phase 5: approved as is: `maps/pine_forest` "winter" (1) with the nested "blizzard" (2), `maps/monolith` "night" (1). Variation 0 of a map that gains variations stays pixel-identical; its dumps may gain the records the variations need (materials and groups declared for them, empty or unused in 0), next to the variation annotations.
- 2026-12-09, memory budget (after Phase 2's and 5's measurements: pine_forest +412 MiB GPU and 883 ms of shader warm-up with winter and blizzard prebuilt, monolith +151 MiB and 273 ms for night): the runtime's default stays `MS_VARIATIONS_PREBUILD`; **the exported viewer loads with `MS_VARIATIONS_ON_SWITCH`** (a first switch to a variation 100–164 ms on those maps, later ones instant).

## Implementation notes

(Appended as streams merge.)

### Stream A: variation data in the runtime (Phase 1, 2026-12-09)

Built: the statements of §1 in the parser, the variation data in `SceneData.var` (`VarData`), the resolve step, stable indices with absent objects, the load option and the getters of §3, compiled map 17 (sections 25–39), `--variation`, `--flatten-variation`, `--dump-collision`, the dumps of §6.2 / §6.3, hot reload and live edits keeping the variation, and `tests/variations`. Reference: [code/monolith_scene.md](code/monolith_scene.md#variations-region-variations-resolvevariation-variationsmd), [compiled-map.md](compiled-map.md), [map-format.md](map-format.md) §2.12, [code/flatten.md](code/flatten.md), [code/dumpscene.md](code/dumpscene.md#maps-with-variations).

- **Variants stored resolved, per (variation, statement)** where the variation itself writes a variant on the line: the line rebuilt with the variants of its chain (parents first) and parsed again by the line's own code (`ParseObject`), its records moved into `VarData` (`VarTakeRecords`). A variation without its own variant on a line takes its nearest parent's records (`VarStmtOf`), so a child declared after a line that names only its parent needs nothing at that line. Materials likewise: one resolved record per (variation, material) whose variation gives the material keys itself (`VarMaterialOf`: the nearest of the chain), made after the last line (a material's later `material` lines included).
- **The resolve step** (`ResolveVariation(d, v)`) makes the records of variation *v* in place from the map as written, before `FinishLoad`'s geometry (and before `FinishParse`: the sun comes from the environment). A map without `variation` lines never calls it and runs the code it ran before. It resolves line by line (`VarStmtOf(stmt, v)`, group keys and swaps per object), so Phase 2 can pass a per-statement variation; a per-entity variation inside one statement (one copy of a `repeat` line) needs per-object choices there (an open point below).
- **Absent objects** keep their slots: the per-kind `Gone` arrays and `entityPresent`; every consumer listed in [code/monolith_scene.md](code/monolith_scene.md#variations-region-variations-resolvevariation-variationsmd) skips them (draws, hidden-face occluders, AO, BVH and queries, lights and their shadow maps, bounds of the scene, groups and units, the triangle report). A left-out model has no colliders (its `colliderCount` is 0: the variation's colliders are those of the flattened text, per §2).
- **`modelFiles[]`** holds every file any variation uses, in parse order (a variant's file after its line's), all loaded.

Deviations from the note, and why:

- **Compiled layout** (§5): presence records (section 31) are `u32 what, index, kind, listFirst, listCount` (20 bytes): fog zones have no statement, so a record names a statement (what 0) or a fog zone (what 1). Variant statements (section 32) carry `u32 keys` (68 bytes): which keys the chain's variants set, so a group key yields to a variant's key in a game build too (step 3 of §1.6) and `MS_EntityVaries` works from a compiled map. Variation materials (28) are 232 bytes (the material record is 216, not 208). Variant box turns (39) index section 33.
- **`MS_Variation.materialKeys`** counts the materials a variation gives keys (its `VarMaterial` records), not the keys: a compiled map keeps only the resolved records, and both inputs must report the same. `groupKeys` counts keys (shadow and material of one group: 2).
- **`--dump-scene` variation data** describes a variant by what it sets (`variant "winter" numbers rot`), not by its tokens: a compiled map keeps no text, and the dumps of text and `.mapb` must be equal. It also gives each variation's `parent`.
- **`--dump-entities` mask field**: with `--variation`, the statement key of an implicit id is printed `~<hex>` when the entity's line differs in some variation (the OR of `MS_EntityVaries`); the compare masks the key on those lines in both dumps. Without `--variation`, ` varies <bits>`.
- **Live edits** of a map with variations (before or after the edit) take the full upload (`MS_EditSetText`'s `full`), not the live path: the live path's matching would have to see the presence of objects; Phase 2 moves that path out of the editor anyway (§4.1). `--edit-script` in winter equals `--apply-edits` and a plain load in winter (0 px, checked).
- **Box `material` key on `barrier` lines**: not taken (a barrier draws nothing).
- **Errors added beyond §1.7**: `variation 0 … parent` (0 takes no parent), a variation name twice in one `only` / `except` list, a group key given twice in one variation, `no model` / `no shape` (a model always has a file, a shape a kind).
- **The run-sh guard** learned `--flatten-variation` and `--dump-collision` as windowless flags after this stream (the developer's approval, 2026-12-09; `tests/unit/run_sh_test.c`).

Evidence: maps without variations (the five maps: box, scene and entity dumps and 26 viewpoint shots; `tests/pivots`, `models`, `rotated`, `imports`, `shapes`: dumps and shots) identical to the starting tree's build; every package compiles twice byte-identically and its dumps and shots from the `.mapb` equal the text's; `./build.sh test compiled` (with `tests/variations`: every section damaged, plus targeted damage of the variation records), `test parse_error` (a case per message: 42 `var-*` cases), `test export_strip` pass; the flatten proof of §6.2 for variations 0–3 of `tests/variations` (thaw nested), from text and `.mapb`: box, scene, entity (implicit keys of varied lines masked), collision dumps, triangle report and the 4 viewpoint shots (0 px) all equal. Resolving costs 0.01–0.02 ms on `tests/variations` (load 24–26 ms).

Open points for Phase 2:

- **The base records are overwritten in place** by `ResolveVariation`: a set per variation needs a copy of the map as written first (the object arrays, `localColliders`, `modelSlots`, `pivotDefs`, materials, environment, fog zones), or a resolve into a second `SceneData` that shares the map's strings. Everything the switch needs is in `VarData` and stays valid (it never points into the object arrays).
- **Per-entity variations inside a statement**: records are per statement; a mix of one `repeat` copy needs `ResolveVariation` to choose per object (the `VarStmt` ranges are per copy and part in map order, so object *k* of a statement is record `first + k`).
- **Mix materials** (`"<name> (<v>)"`) and the group / map swap per object in a mix: `VarSwapOf` / `VarGroupKeysOf` take the variation per call, ready for per-object variations.
- **Live edits**: the full upload for maps with variations is the simplest correct path; §7's "the editor builds on switch" means only the set on screen.
- **Units**: a unit whose objects are absent draws nothing (`UnitsGpu` skips them); a switch has to rebuild the units' draws when presence changes.

### Stream C: the editor's view (Phase 3, 2026-12-09)

Built: a new module `src/varview.c` ([code/varview.md](code/varview.md)) with the variation on screen as a view setting (the runtime's number; `--variation` starts the editor in it; a renderer restart reloads in the one on screen), its HUD line (`variation: winter » thaw (2 of 3)`, `UiHudText`), **Y** / **SHIFT+Y** / **ALT+Y** (the `UiList`) / **SHIFT+O**, the overlay (§8.2 colours as module constants, a hover label, absent objects as faint outlines and pickable), the crosshair line `varies: …`, a column in the id panel (F5) and the groups panel (F6, with CTRL+Y for a group's variation), a *Variation* row in the settings panel (F2) on maps with variations and a saved *Variation overlay* setting (`variation_overlay`, default off), `--show-variations` for shots, the keys' rows in `keyspanel.c`. Switching calls `MS_SetVariation` / `MS_SetGroupVariation` and re-applies the environment as after a reload; while they are stubs the refusal (`MS_LastError()`) shows on the HUD line in red, with no workaround. `FrameKey` gets the variation on screen and a switch counter. Editor-only runtime queries (one `#ifdef MONOLITH_EDITOR` block at the end of the region "Public API: variations"): `MS_EntityPresenceKind`, `MS_EntityVariantText`, `MS_GroupVariantText` (words for the label and the groups panel from `VarData`).

Deviations, and why:

- **The overlay tints by what varies in any variation** (the OR of `MS_EntityVaries` over all of them), not only in the one on screen: it shows what the map varies wherever you stand; the label names each variation. Presence wins over geometry, then shadow, then look; a material change is a cyan outline added to the tint.
- **The path separator is `»`**, not `›`: the editor's font atlas has Latin-1 but no U+203A.
- **Absent objects are picked by their bounds** (the editor's own ray test against `MS_ObjectBounds`, nearer than the visible hit, only while the overlay is on): the runtime's raycasts skip them and their triangles are not in any BVH.
- **No dashed base outline** for moved or resized objects: the base records are overwritten by the loaded variation (Stream A's open point) and there is no cheap query for them; open until Phase 2 keeps a copy of the map as written.
- **The F2 Variation row is the panel's own** (`settingspanel.c`, after the Editor rows), not a `GfxSettings` row: it is a per-map view setting, never in the settings file.
- **Keys:** Y is taken by nothing in spectator and edit mode (CTRL+Y is redo, the transform modal's Y takes the keys while it runs); draw mode is left out (its keys are tools). O without SHIFT stays the barrier overlay (it used to toggle with any modifier). In the groups panel the group's variation is CTRL+Y (plain keys type into its filter).
- **Every map's settings-panel and keybindings-panel images change** (one more row each: *Variation overlay*; the Y / ALT+Y / SHIFT+O rows): the brief asked for the setting and the rows.

Open, for when stream B's switching merges: Y / SHIFT+Y / ALT+Y / the F2 row switching for real (the environment re-applied, the HUD and the overlay's absent outlines following), CTRL+Y in the groups panel with `MS_GetGroupVariation` shown as `view: …`, the absent outlines after a switch (they follow `MS_EntityPresent`), a hot reload after a switch keeping the variation, `FrameKey` invalidating on a switch that doesn't bump `scene->version`. The bits cache keys on `scene->version`: if B's switch publishes another set without bumping it, the bits are still right (they don't depend on the variation on screen), and the label is rebuilt per entity.

### Stream D: edits and requests (Phase 3, 2026-12-09)

Built: `Analyze` reads `only` / `except`, the variants and the box `material` key, so every existing op works on lines that use them (byte-identical results on lines without them: 2479 single-op scripts on `tests/rotated`, `pivots`, `models`, `shapes`, `barrier`, `imports`, `maps/hysteria-whitespace`, `voxel-test`, `pine_forest` against the Phase 1 build); a variant's numbers are positions of its variation (moved by nothing but its own edits, shifted by `repeat`, splits and duplicates); `EditOp.variation` and the view of a line in a variation (§8.3); the ops `variant`, `presence`, `variation-add` / `-rename` / `-remove`, `in-env`, `in-swap`, `in-material` with their self-check; the edit script's `variation <n|name>`; the bundle's variation (format 10); the `map-editing` and `map-request` skills. Reference: [code/mapedit.md](code/mapedit.md#variations), [map-format.md](map-format.md) §2.9, [code/launcher.md](code/launcher.md), [request-queue.md](request-queue.md) §2. Test: `./build.sh test variation_edits` (12 cases on `tests/variations`, each by `--apply-edits` against an expected line diff and by `--edit-script`, the scenes equal, in variations 0, winter, thaw and night).

Deviations from §8.3–8.4, and why:

- **"Edited in v's variant" is the variant v sees the value from**: the nearest variant of v's chain that writes it (in "thaw", winter's numbers when thaw writes none), so what you see is what you edit; a variant naming several variations (`variant "winter" "night" …`) is edited for all of them, and the note says so (`a variant shared with other variations: they follow`). Splitting it on a transform would copy every shared value; `variant "<v>" …` splits one explicitly.
- **Each value is routed on its own** (numbers, `rot`, `scale`, `pivot`, `clip`): a turn in winter of a box whose winter variant writes only its `rot` rewrites that rot, and when the result is axis-aligned again the permuted corners land on the line itself (its numbers are not winter's). Literal to "a value v doesn't override is edited on the base line"; the note says so.
- **Refused** where the routing would put a value on the wrong side: a turn while the chain's variant says `no rot`, a scale with `no scale`, a move or transform with `no pivot` / `no clip` over a written one. A dropped variant `rot` over a rot below it is written `no rot`.
- **Duplicate and remove act on the line in every variation**: a duplicate shifts the variants' numbers with the line (the copy is moved in every variation); a removal in a variation notes `removed in every variation (presence except "<v>" leaves it out of "<v>" only)`.
- **`variant "<v>" no <key>` writes `no <key>`** (the syntax's own meaning: the key removed in v); dropping an entry from the variant is `-<key>` (and `-numbers`), as `material-set`'s `-key`.
- **`variation-remove`** is also refused for any but the last number (the numbers have no gaps and game code may use them), besides while a line names it.
- **A new `in` line** of a variation without one goes after the map's last `in` line (else after the `variation` line), never before the main-file definitions of the materials it names: the `variation` lines come before the materials in a map, and an `in … swap` there would not load.
- **The bundle records the variation for every map with variations**, also variation 0 (its `request.md` line says the map has variations and what an edit of a line does); the reproduction command gets `--variation <n>`.
- **The edit script's `variation`**: with `--apply-edits` it switches the scene (`MS_SetVariation`, until Phase 2 the map loaded again in it; `main.c` takes `peek` back from the global scene, two lines); with `--edit-script` only the variation it was started in (`--variation`), since a live switch has to re-apply the environment and the quality settings, which the editor owns (stream C).
- **The base-line note** is once per variation (`MapEditor.baseNoted`), in the note of the step (the HUD's text), not in the step's undo text.

Open points:

- **Runtime queries** (stream B): the presence self-check can only test the variation on screen (`MS_EntityPresent`); an `MS_EntityPresentIn(scene, entity, v)` would let it check every variation the list touches. `MS_EntityVaries` is used as is (a variant that sets something must make the entity differ in v).
- **The editor**: `ApplyTo` in `editmode.c` sets the variation of every edit-mode op; the groups panel's and draw mode's ops are variation-independent (by name, paint) and keep 0. The transform modal's preview shows the variation's transforms (the scene's), as the edit writes them.
- **Live edits of a map with variations** take the full upload until Phase 2 (stream A's note); an edit in a variation costs a reload of that variation.

### Stream B: switching at run time (Phase 2 and 2b, 2026-12-09)

Built: run-time switching of the map's, groups' and entities' variations (§3), prebuilt sets and sets built on switch (§4.1, §4.3), both cache modes (§4.2), units across switches (§4.4), `MS_CacheStats` variation fields and `MS_GetVariationStats` (§4.5), live edits and hot reload keeping the choices (§7), the test flags and `./build.sh test variations` (§10); in Phase 2b the sharing between sets that §4.1 / §4.3 ask for (the live-edit path as the build path), shader warm-up, and stats that count own and shared pieces. Reference: [code/monolith_scene.md](code/monolith_scene.md#sets-and-switching-region-variations-sets), [architecture.md](architecture.md) §4.1 and §7.1, [code/flatten.md](code/flatten.md) (mixes).

- **A set's records are a load's.** Each set (one assignment: the map's variation, groups' choices by name, entities' by id) is a `SceneData` whose records are made by the load's own code: the map read again (its compiled bytes, kept for a map with variations, or the first set's texts), `ResolveVariation` with the assignment, `FinishLoad` (model files, textures and shader programs: the first set's).
- **Its GPU pieces are another set's where they are equal** (`SetUpload`, the live path moved out of `#ifdef MONOLITH_EDITOR` into the region "Building from a built scene": `LiveMatch`, the keys, the dirty regions, `UploadBoxesLive`, `R3D_UpdateBoxOcclusion`, `Restamp`; `export_strip` passes). Objects are matched by content against the base set; merged meshes, instanced box buffers, model and shape group buffers, the unit buffer, face cubes, GPU materials and aliases, light shadow maps, sky and ambient map, colliders and BVH, sun tiles are the base's objects when their inputs are equal (the table in the code reference). Boxes match by their material's draw class, so **a swap between two materials of the same draw kind, opacity, cull and shadow re-points the range** (`MatSwapSame`); models and shapes match by the base's material of the same name. What has no partner (and objects whose material casts another shadow) is the set's difference from its base (`diff`).
- **Ownership is a tree** (no reference counts): a set takes pieces only from its base, built before it; shared pieces are flagged and never freed by the borrower; sets are freed latest first. A set never changes a shared piece: before its movable units take objects out of the static draws (at its build, `MS_MakeGroupMovable` in every built set) it takes its own copies of the pieces they reach (`SetOwnForUnits`, `SetOwnPieces`), and the base's pieces its units changed are never taken.
- **Which base:** nested variations from their parent's set, top-level ones from the first set, a mix from the set of the map's variation (§4.3); `MS_VARIATIONS_ON_SWITCH` builds a missing parent first.
- **Switching:** `MS_SetVariation` to a built set with no choices only publishes it (`variationSwitches`; no allocation: the dirty list has room from the builds); everything else builds a set (`variationRebuilds`). The static caches follow the difference between the two sets (`VarDiff`: the `diff` of every set on the way between them through their bases) through `Restamp`: sun tiles and the camera-fitted map where it reaches their square, light maps where it reaches their range, the fog cache unless it reaches it, the occlusion volume voxel by voxel near the box differences (its grid is now kept for a map with variations in game builds too). The units keep their poses; groups made movable after the load are made movable in every set built and every set built later.
- **Caches:** `KEPT`: a set gets its own sun tiles (a pair per cascade) only when its sun (direction, shadow keys, home) or its casters differ from its base's (else it shares the base's `SetCache`: maps and tile state); a set whose sun casts no shadow has none; a mix shares its base's (re-stamped on a switch). A light shares the base's map when the map's inputs are equal and, in `KEPT`, no difference reaches its range. `REDRAW`: one pair of sun tiles; light maps shared whenever the light's map inputs are equal. A light map's state follows the map (the set it was last drawn for, recorded when that set is left), so a map several sets share is drawn again only where they differ.
- **Shader warm-up** (`VarWarmUp`, after the prebuild): a set whose draws need a shader variant no earlier set needed (a surface shader in a draw kind, blend or shadow pass, a light type, an environment effect) draws one frame at the load into a 1 × 1 target from above the map, no level of detail; the scene's frame state, environment, fog zones and counters are restored and the tiles it drew forgotten (they are for its eye). A first switch to it compiles nothing.
- **Per-object choices** in `ResolveVariation`: object *k* of a statement takes its own variation's record `first + k`, presence, group keys and swaps; a model line's copies in different variations get their own slot copies; a material that differs between an object's variation and the map's becomes a mix material `"<name> (<v>)"`.

Deviations from the note, and why:

- **`KEPT` sun tiles: "a caster within the tiles' reach"** is taken as any caster difference (the tiles follow the eye, so their reach is not known when a set is built): a set whose casters differ anywhere gets its own tiles; one that differs only in colours, materials that cast the same shadows, lights or the sky shares them.
- **A map with a paint layer** builds its sets in full (`UploadGpu`, Phase 2's path: files shared, geometry per set): the paint keys, tables and paint meshes are per set and the live path's paint handling was not extended to sets.
- **The shader warm-up draws a frame** (the note's first option): R3D compiles its built-in variants only when it draws with them, and has no call to compile one without a draw. The frame costs about one first frame per warmed set at the load (below); auto exposure is off for it (its history would carry into the first frame).
- **Mix materials** stand where the map's first `variation` line stands in the material list (after the materials defined above it), sorted by name, not appended at the end: the flattened mix must define them before the lines that use them, and the runtime's order has to equal the flattened text's (the dumps print material indices, draws sort by them). The flattened text writes them on the `variation` lines and the blank and comment lines among and right after them (§6.2's "appended at the end of the main file" would be refused by the parser: a material is defined before use).
- **`--flatten-entity`** takes a line's explicit id (`<id>:0`, a one-object line); implicit keys are not computed by the flatten writer.
- **The editor** (interactive runs) loads with `MS_VARIATIONS_ON_SWITCH`; a live edit builds the set on screen in full with the current choices and drops every other set (built again at their next switch), as §7 says.

Measured on `tests/variations` (this machine, one run each, Phase 2 → Phase 2b; shadow.size 4096, 4 variations):

| | Phase 2 | Phase 2b |
|---|---|---|
| load (first set) | 33 ms | 27 ms |
| prebuilding the 3 others, `KEPT` | 837 ms, 452 MiB GPU own | 304 ms, 340 MiB GPU own |
| prebuilding, `REDRAW` | 318 ms, 260 MiB | 168 ms, 212 MiB |
| shader warm-up at the load (`KEPT` / `REDRAW`) | — | 2 sets, 1092 / 777 ms (the first of them also compiles what the load's first frame did: first frames 1468 → 630 ms) |
| switch to a prebuilt set | 0.00 ms | 0.00 ms |
| first frame after a first switch to night (prebuilt) | 382 ms (compiles) | 1.9 ms |
| `ON_SWITCH`: first switch to winter (`KEPT` / `REDRAW`) | 141 / 3.3 ms | 142 / 3.3 ms (its own sun tiles and sky are allocated: winter's sun and sky differ) |
| group mix (camp in winter), `KEPT` / `REDRAW` | 244 / 255 ms | 0.43 / 0.40 ms |
| entity mix (41:0 in winter) | 249 ms | 0.42 ms |
| map switch with a mix shown (to night) | 1057 ms | 0.39 ms |

Per prebuilt set, own of all (`MS_GetVariationStats`), `KEPT` → `REDRAW` own GPU:

| set (built from) | meshes | buffers | shadow maps | materials | sky | own GPU `KEPT` | own GPU `REDRAW` |
|---|---|---|---|---|---|---|---|
| winter (summer) | 7 of 11 (was 12 own) | 5 of 6 | 2 of 2 (its sun tiles: another sun) | 2 of 15 | own (sky keys differ) | 118 MiB (was 118) | 54 MiB (was 54) |
| thaw (winter) | 5 of 11 (was 12) | 2 of 6 | 2 of 2 (another sun) | 2 of 15 | own | 118 MiB (was 118) | 54 MiB (was 54) |
| night (summer) | 5 of 9 (was 10) | 3 of 5 | 3 of 4 (no sun shadow: no tiles; lights it shadows) | 1 of 15 | shared | 104 MiB (was 216) | 104 MiB (was 152) |

The rest of each set's GPU bytes is what really differs there: winter's and thaw's sky (54 MiB at sky.size of the map) and sun tiles (64 MiB at 4096), night's point-light cubes. CPU: ~0.02 MiB each.

A small variation on a copy of `maps/pine_forest` (shadow.size 8192; `variation 1 "winter"`, `in "winter" material "needles" albedo 205 215 220`, `in "winter" env sun.color 200 215 255`, one pine `variant "winter" scale 14`): winter is built in 3.9 ms and owns 0 of 7 merged meshes, 1 of 29 buffers (the pine's model group), 1 of 15 materials (needles), shares the sky and the light map; own GPU **0.0 MiB with `REDRAW`** (Phase 2: 48 MiB) and **256 MiB with `KEPT`** (Phase 2: 304 MiB): its two 8192 sun tiles, because the pine is a caster. Without the pine's variant it owns 0.0 MiB in both modes (sun tiles and colliders shared).

Benchmarks for the lead: `--bench --headless --switch-every <frames>` switches to the map's next variation every that many frames (with `--variation-build prebuild`, the default for benches, every switch is a published set), e.g. `__GL_SYNC_TO_VBLANK=0 build/linux/monolith --map tests/variations --bench --headless --switch-every 60 --note "switch every 60"`; `--variation-caches redraw` for the other cache mode.

Open points: the paint layer in sets built from another; `KEPT` sun tiles shared across caster differences outside the tiles' reach (would need the tiles placed before a set is built).

### After the round: one object's variation in the editor (2026-12-10)

The developer asked how to show one object in another variation in the editor (only the map's, Y, and a group's, F6 CTRL+Y, could be changed). Option 1 of two, the developer's choice: **ALT+Y with objects selected** opens the list for them, a *follow* row first, and ENTER shows them in that variation (`MS_SetEntityVariations`, a view setting like the group's; `src/varview.c`, [code/varview.md](code/varview.md)); the crosshair line names an object's own variation. Also fixed: a switch kept the selection by remapping it by geometry, which dropped objects that move in the new variation; it now keeps the indices (`DesignerAdoptVersion`), which are the same in every variation. Checked: a scripted ALT+Y pick of one tree in thaw while the map is in winter equals `--entity-variation` of the same tree (0 px), and differs from plain winter (7,907 px).

### Stream E: export and example (Phase 4, 2026-12-09)

Built: the exported viewer (`runtime/export/viewer.c`) on a map with variations: **V** shows the map's next variation (`MS_SetVariation`, then `MS_ApplyEnvironment` as after its load; the viewer applies no quality preset), a line under the viewpoint line names it in the viewer's text style (`variation 1 (0-3): winter  |  V next`), `--variation <n|name>` starts in one; a map without variations draws no line and V does nothing. `--view <n>` (1-based) starts at a viewpoint, so the harness can render every view. The export's README gets a **Variations** paragraph (the names, V, `--variation`, the calls) only for a map with variations, and the viewer line mentions `--view` (`src/export.c`, `MakeReadme`). New example `examples/07_variations` ([README](../examples/07_variations/README.md)): `tests/variations` copied as its `scene/` and compiled, loaded in winter (`.variation = 1`), the map switched by **V** or every `--cycle <s>` seconds, the camp group (**G**, `--camp`) and the tent `41:0` (**T**, `--tent`) shown in another variation, a readout of presence and three collision probes, and `--check`. Added to `examples/nob.c`, the repo's `nob.c` (`compile_commands.json`), `tools/leakcheck.c` (its lsan run, with `--check --cycle 0.1 --camp thaw`), `examples/README.md`, `docs/architecture.md` §4.3, `docs/export.md`, `docs/code/export.md`, `docs-simple/export.md`, `docs/code/nob-examples.md`.

- **`--variation` by name is resolved on the `noGpu` load** the viewer already makes for the init hints (and then uploads with `MS_Upload`) (a number in range, else `MS_FindVariation`), then passed as `MS_LoadOptions.variation`: one load in the right variation, and an unknown name fails before the window opens, naming the variations.
- **The export's dependency list needed no change**: a variant's `model "…"`, a texture only an `in "<v>" material` line names, and a swap target's texture are all parsed through `PackagePath`, which adds them to the dependencies (checked on `tests/variations`: `tree_pineRoundC.glb`, used only in winter, is exported; and on a scratch copy with `in "winter" material "stone" albedo_map …` and a swap to a textured material: both textures exported).
- **The exported viewer built with gcc differs from monolith by 1–67 px on one viewpoint** (`tests/variations` view 1, every variation, also variation 0, so not variation-related; deterministic): the export's `build.sh` uses `cc`, which is gcc on this machine, and the runtime compiled by gcc rounds some float differently from clang, which monolith and the examples use. The same harness build compiled with clang is 0 px on every variation and view. `maps/pine_forest` (no variations) shows the same: its gcc build 1 px on view 3, its clang build 0 px on all five. Not a variation issue; recorded as an open point.

Open points: the export's build uses `cc` (gcc on many Linux systems), whose float results can differ from monolith's clang by a few pixels on some views; `CC=clang ./build.sh` in the export matches monolith exactly.
