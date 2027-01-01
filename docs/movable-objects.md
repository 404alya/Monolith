# Pivots and movable objects

Short version for people: [docs-simple/movable-objects.md](../docs-simple/movable-objects.md).

The design note of the round of 2026-12-05: where a map says the point an object or a group turns about (its **pivot**), how a game turns it there at run time (**movable units**), and **group ids**, so game code names a group by a number that survives a rename. The example throughout is a door whose pivot is its hinge edge, which the game swings open.

Why it is in the map: the hinge is a design decision, so it belongs in the text (deterministic, checkable in dumps, moved by the editor's edits with the object), not in hand-written offsets in the game. Doors, gates, lids, drawbridges and platforms are where levels meet game code.

## 1. Syntax

### 1.1 Pivots on object lines

A trailing key on a `box`, `block`, `stairs`, `waffle`, `barrier`, `shape` or `model` line, anywhere after the primitive's numbers (on a model line: among its keys):

| Form | Meaning |
|---|---|
| `pivot x y z` | a **world point**, shifted by `repeat` like a position (each copy's pivot moves with the copy), never turned by the line's own `rot` |
| `pivot center` | the centre of the object's own box |
| `pivot face <±x\|±y\|±z>` | the centre of that face (`face -x`) |
| `pivot edge <axis> <axis>` | the middle of the edge where those two faces meet (`edge -x -z`: the hinge of a door at its −x −z side) |
| `pivot corner <±x> <±y> <±z>` | that corner (the axes in any order, each once) |

The relative forms name a point of **the object's own box, in its own frame**: turned by its `rot`, so the point turns with the object and stays on the same edge when the object is resized, moved or turned, without any change to the pivot's text. Each `repeat` copy uses its own box. The box is:

- a `box` / `block` / `barrier`: the box as written, turned by its `rot` about its centre;
- a `shape`: its box (the `block` with the same numbers), turned with it;
- a `model`: its file's bounds as placed (scaled, turned, with the `origin` shift: an oriented box in the model's own frame); a model whose file is not loaded (a `noGpu` load) resolves to its position;
- a `stairs` / `waffle` copy: the world AABB of the boxes that copy makes (world axes; they can't turn).

A wrong word, a missing or extra axis, an axis named twice (`edge -x +x`, `corner -x -x +z`) or a `pivot` with the wrong count of numbers is a load error with the line (`file:line: pivot edge takes two different axes: pivot edge -x -z`). A relative pivot carries no offset: a point that is not an anchor is a world point.

```
id 21 block -6 0 -12 1 2.2 0.1 pivot edge -x -z movable      # a door 1 m wide, its hinge at its -x -z edge
box 4 0 -2.5 5 2.2 -2.4 pivot 4 0 -2.5                         # the same with a world point
id 22 model "models/hatch.glb" 3 1 0 rot 30 0 0 pivot face -z  # a lid hinged at its back face
```

**Lights** take neither `pivot` nor `movable` (an error: `a light turns with its group: it takes no pivot or movable`); a light in a group turns with the group.

### 1.2 `movable`

The flag `movable` on an object line (`box … pivot -6 0 0 movable`) makes each copy of the line a **movable unit** (§3): game code moves and turns it on its own. A `stairs` / `waffle` copy is one unit of all its boxes. Without a written pivot the unit turns about its default pivot (§1.4).

### 1.3 Groups: pivots and ids

```
id 40 group "door: east" pivot 4 0 -2.5
id 41 group "gate: north" pivot edge -x -z
```

- `pivot` after the name, in the same forms; the relative words name a point of the **group's bounds** on the **world axes** (a group has no frame of its own).
- `id n` in front, as on a line: a **group id**, unique and stable. Game code refers to a group by its id (`MS_FindGroupById`), so a rename (`group-rename`, the groups panel) never breaks it. A group without an id is still found by its name.
- **One number space**: group ids and line ids share 1 … 2147483647, unique across the whole map and its imported parts. An id names exactly one line or group, and the editor's "next free id" is one counter. A group id used by a line, or by two groups of different names, is the duplicate-id error (`file:line: duplicate id 40 (also at line 12)`).
- A group is every `group` statement of its name (in any file). The pivot may be written on one of them; two **different** pivots for one name are a load error naming both lines. The id is written on one of them; the others may repeat the same id; a **different** id is a load error naming both lines.
- A group's id does not change the entity ids of its objects (they stay their line's key plus index).

### 1.4 Default pivots

Without a written pivot: a box's, barrier's or shape's centre; a model's position as written; a light's position; a `stairs` / `waffle` copy's bounds centre; a group's bounds centre. The game can tell whether a pivot was written (`MS_Pivot.written`) or is the default.

**Group bounds**: the union of the world AABBs of its boxes, shapes, models and barriers at rest; its lights' positions count only when it has nothing else.

### 1.5 The format version stays 3

`pivot`, `movable` and the `id` / `pivot` on a `group` line are new optional keys, as `shape` and `barrier` were: a map without them reads exactly as before, an older monolith refuses them with a line error. No migration.

## 2. Records (`runtime/monolith_scene.h`)

| Record | What |
|---|---|
| `MS_Pivot` | `Vector3 point` (always the world point at rest, resolved at load and after each edit), `bool written`, `form` (`MS_PivotForm`: default, point, center, face, edge, corner), `sign[3]` (−1 / 0 / +1 per own axis: `edge -x -z` = −1 0 −1), so a game reads either form |
| entity component `entityPivots` | per entity: the pivot of its line's copy (written or the default). Every entity of a `stairs` copy shares the copy's pivot |
| entity component `entityMovables` | per entity: the unit that moves it, −1 = none (a group's objects get theirs when the group's unit is made) |
| `MS_Group` (`groupRecords`, one per name) | `name`, `id` (0 = none), `pivot`, `bounds`, its entities (`groupEntityList`, map order), its first statement's line and file. `groupRecordOf[]` maps each `group` statement (`groups[]`, `MS_Ref.group`) to its record |
| `MS_Movable` (`movables`) | `group` (−1: a `movable` line's copy), its entities (`movableEntityList`), `pivot` (world, at rest), `restBounds`, `bounds` (current pose), the current pose (`rotation`, `translation`) |
| `MS_CacheStats` (`MS_GetCacheStats`) | what the static caches and the units' dynamic shadows drew since the load, the units made after it and their time: a pose change must draw no static cache |

Scene contents stay read-only for callers; `movables` may move when a group's unit is made (read the fields again after `MS_MakeGroupMovable` / `MS_SetGroupPose`).

## 3. Runtime API (not editor-only: exports have it)

| Call | Does |
|---|---|
| `MS_FindGroup(scene, name)`, `MS_FindGroupById(scene, id)` | the group, −1 for none |
| `MS_GroupEntities(scene, group, &count)` | its entities (any group) |
| `MS_GroupPivot(scene, group)` | its pivot at rest |
| `MS_FindMovable(scene, entity)`, `MS_GroupMovable(scene, group)` | the unit of an entity / a group, −1 for none |
| `MS_MakeGroupMovable(scene, group)` | makes the group's unit now (the stall, §4) and returns it; refused (−1, `MS_LastError()`) for a group holding a `movable` line: units don't nest this round |
| `MS_SetMovablePose(scene, m, rotation, translation)` | the unit turned by `rotation` about its pivot, then moved by `translation`, relative to its rest pose |
| `MS_GetMovablePose`, `MS_MovableBounds` | its pose, its world AABB at the pose |
| `MS_SetGroupPose(scene, group, rotation, translation)` / `MS_GetGroupPose` | a thin wrapper over the group's unit, made first when it has none (get: identity and 0 for a group never turned) |

Every group is movable by default. A pose call allocates nothing once the unit exists; allocation happens only at load and when a group's unit is made.

**What follows a pose:** drawing; shadows (cast dynamically, §5); colliders (`MS_Collides`, `MS_FirstCollision`, `MS_ColliderTop` / `Bottom`: a turned box collides as its turned shape) with the collider BVH refit; `MS_Raycast` and picking; the objects' records (`boxes[]` world AABB, turned-box records, model transforms and bounds, shape and barrier records) and `entityTransforms`; the lights of a group (position and direction turn with it, as `turn … pivot` turns them; a `clip` box moves with the translation and turns only in 90° steps, else it keeps its rest orientation); `MS_Movable.bounds`. `scene->bounds` keeps the rest pose, so the static caches' regions don't move.

**At rest** (never posed, or posed back to identity and 0), every record and dump of a unit's objects equals a load of the same map without `movable`: being movable changes how an object is drawn and cached, not what it is.

## 4. Turning a group the first time

Every map has groups, so they can't all leave the static draws at load: that would change every map's look and frame time. A group stays merged and cached exactly as today until it is first turned. `MS_SetGroupPose` on a group without a unit first makes it (`MS_MakeGroupMovable`):

1. its boxes leave the merged meshes: the ranges they were in are built again without them, and their neighbours' hidden faces are searched again (the edit preview's `MS_EditPreviewBegin` does exactly this; that code moves out of `#ifdef MONOLITH_EDITOR` as far as the movable API needs it);
2. its instanced boxes, shapes and model instances leave their static draws (a zero scale in their buffers, as the preview does) and are drawn by the units' draw;
3. its objects leave the AO volume and the fog cache, which are baked again where it stands;
4. the static sun shadow tiles and light shadows are drawn again where it stands, without it.

That is a one-time stall that allocates, logged with its time (`monolith_scene: group "door: east" made movable in 3.2 ms`) and counted in `MS_CacheStats`. A game calls `MS_MakeGroupMovable` itself to take it when it chooses. A reload or a live edit drops the units of groups (the editor never turns groups at run time); the units of `movable` lines are made again.

## 5. Drawing and caches

- **Units are never merged** into the static box meshes and are not in the static caches (sun shadow tiles, light shadow maps, fog cache, AO volume) as casters or occluders; they still **receive** light and shadow. Their boxes are drawn by the preview's path (instanced cubes with rotation; turned boxes of merged materials as one mesh), shapes and models by their own instances, written again on each pose change (no allocation).
- **Dynamic shadows.** Each frame, the shadow maps whose region a unit's current bounds touch (the sun's tiles, shadowed point and spot lights) get the units drawn **on top of the cached static depth** (for example: the cached map copied into a second map, the units drawn into the copy, the copy sampled), so the static casters are never drawn again on a pose change, and nothing is left at the rest place. Maps without units do none of this work. Done from the app side if R3D allows; an R3D patch only if it can't be done otherwise, and asked first.
- **A unit's own lights** (a lamp in a door group) cast shadows of the static scene as they move: their maps are drawn again while the unit moves and cached again when it stops.
- **Out of view** (2026-12-31): a shadowed point or spot light whose range (its position and `range` as a sphere) the camera can't see draws no shadow map for a unit that moves, its own unit included: it lights no pixel of the frame. What moved is remembered per light, and its map is drawn in the first frame that sees the range again, so the shadow is right in that frame. Several lights that come into view together are all drawn in that frame. A light's first map after a load, and maps drawn again after streaming or an edit, are drawn out of view too. The sun and other directional lights always follow the units. Only with the patched R3D.
- **Fog and AO** (the developer's call, default): units are left out of the fog cache and AO volume, so a door doesn't darken the room behind it and its rest place isn't darkened either. Before/after shots of a door in a room are shown to the developer; this changes the look of a map once an existing object is marked `movable` or its group is turned.
- **Paint** on a box of a unit shows as the preview shows it; where the instanced path can't carry it, a load warning.
- **Frame time** of maps whose groups are never turned and that have no `movable` line must not change.

## 6. Compiled map (version 16)

`CM_VERSION` 15 → 16, two new sections:

| Id | Section | Record | Bytes |
|---|---|---|---|
| 23 | group info | one per `group` statement, parallel to section 3: `i32 id` (0 = none), `i32 line, file`, `u32 form` (`MS_PivotForm`), `i8 sign[3], u8 pad`, `f32 point[3]` (`pivot x y z` as written; 0 otherwise) | 32 |
| 24 | pivots | one per copy of a line that writes `pivot` or `movable`, sorted by (statement, copy), each at most once: `u32 stmt, copy, form`, `i8 sign[3], u8 movable`, `f32 point[3]` (`pivot x y z` with the copy's `repeat` shift, as the parser computes it; 0 for the other forms) | 28 |

Pivots are stored as written and resolved at load (a model's relative pivot needs its file's bounds, which a compile, a `noGpu` load, doesn't have); the reader checks them as the parser does (forms and signs, finite points, statements in range and in order, a light never, the group checks of §1.3).

## 7. Dumps

Only for maps with pivot data (a written pivot, `movable`, a group id or a group pivot), so every other map's dumps stay as they were:

- `--dump-scene` / `--dump-scene-diff`: the counts line gets ` movables N`; each box, model, barrier and shape whose line writes a pivot or `movable` gets ` pivot <form> <x y z>` (form words as written, `point` for a world point; the resolved point in hex) and ` movable <m>`; then a `grouprec` line per group (`grouprec <g> "name" id <n|-> pivot <form|default> <x y z> bounds <box> entities <n>`) and a `movable` line per unit (`movable <m> group <g|-> pivot <x y z> bounds <box> entities <n>`). The diff form leaves out indices and names groups.
- `--dump-entities`: each entity line gets ` pivot <form|default> <x y z>` and, in a unit, ` movable <m>`; then a `group` line per group (`group <g> "name" id <n|-> byid <MS_FindGroupById(id)> pivot … entities <e,e,…>`).

## 8. Edits keep pivots right (`src/mapedit.c`)

- Every edit that **moves, turns, scales, resizes, duplicates or splits** an object, or **moves, turns or duplicates a group**, moves the pivot with it: a world pivot by rewriting its numbers (a turn: orbits with the object, 6 decimals as other turned values; a scale: about the scale's pivot), a relative one by itself (its text never changes on move, turn, scale or resize of its own object; the resolved point follows).
- A **group's relative pivot** turned by other than 90° steps (its bounds change shape) is rewritten as the world point it was, and the edit's message says so.
- `group-duplicate` shifts the new group's world pivot; `group-new` / `group-move` leave a pivot on the moved lines on them; `group-rename` keeps id and pivot (the point of the id); `group-duplicate` gives the new group the next free id when the source has one; `group-delete` removes them with the group; `group-new` makes a group without an id.
- A turn of a **whole-group selection** uses the group's written pivot when it has one (R / Shift+R and `turn` without `pivot`); one object with a written pivot turns about it.
- New script commands, each one step (one undo) with the self-check the other ops have:

| Command | Writes |
|---|---|
| `pivot <x> <y> <z>` / `pivot center\|face …\|edge …\|corner …` / `pivot remove` | the selected lines' `pivot` key (added, replaced, removed) |
| `group-pivot "<name>" <x> <y> <z>` / `group-pivot "<name>" center\|face …\|edge …\|corner …` / `group-pivot "<name>" remove` | the pivot on the group's first statement (any other statement's pivot removed); setting one gives the group the next free id when it has none |
| `movable on\|off` | the selected lines' `movable` flag |
| `group-id "<name>" [n]` / `group-id "<name>" remove` | the group's id on its first statement (no `n`: the next free id; the other statements' ids removed) |

## 9. The editor (keys)

Chosen against the keys taken in `docs/user-guide.md` (J, Shift+J and T are free in edit mode):

| Key (edit mode) | Action |
|---|---|
| J | set the pivot of the selection (a whole-group selection: of the group) at the snap point under the cursor: a corner, edge midpoint or face centre of the selected objects' boxes, or the selection's centre. On one object's own corner, edge or face, or on the group's bounds, it writes the relative form, else a world point |
| Shift+J | remove the pivot (selection's lines, or the whole group's) |
| T | toggle `movable` on the selected lines |
| Ctrl+I on a whole-group selection | give the group an id (the line id panel: the next free one, or type it) |

A marker at each selected object's or group's pivot (written: solid; default: hollow) and the HUD naming it (`pivot edge -x -z` or the world point). The groups panel (F6) shows each group's id and whether it has a pivot; the id panel (F5) lists group ids next to line ids, and its Delete removes a group's id. R / Shift+R and the gizmo turn about the selection's pivot when it has one. `request.md` lists each selected object's written pivot (one line each) and the id of each selected group, next to its name.

## 10. Streams (the lean plan of the task prompt)

| Stream | Phase | Who | Files |
|---|---|---|---|
| A | 0, 1: this note, the headers, parser, records, compiled map v16, dumps, live edits, `tests/pivots` | lead | `runtime/monolith_scene.h/.c`, `src/dumpscene.c`, `tests/pivots` |
| B, C | 2, 3: edits, script commands, keys, panels, bundle lines | agent 1 | `src/mapedit.c/.h`, `src/editmode.c`, `src/transform.c`, `src/designer.c`, `src/groupspanel.c`, `src/idpanel.c`, `src/launcher.c` |
| D | 4: the runtime API, drawing, colliders, dynamic shadows, `examples/06_doors`, benches | agent 2 | `runtime/monolith_scene.c` (from A's result), `examples/` |
| E | 5: export, examples build, leak check, docs | lead | `src/export.c` if needed, `tools/leakcheck.c`, docs |

## 11. The developer's decisions (2026-12-05 / 06)

- **Fog and AO:** the default stays: units are left out of the fog cache and the AO volume (before/after at `--quality high`: the door and the wall around it a little brighter once it is movable, at most 29/255; no darkening is ever left where a door stood).
- **Dynamic shadows:** the app-side first version (every shadow map a moving unit reaches redrawn in full) cost +9.4 ms (+140 %) on the large-map copy with 20 swinging door groups. The developer chose an R3D patch (patch 35: a shadow job copies the cached static depth into an overlay map and draws only the movable casters on top), then its extension (only the light-space rectangle the moving units cover is copied and drawn, only those min/max tiles rebuilt; a lamp that moves with its own unit skips the overlay). Result: a swinging sun-lit door about +0.09 ms a frame (+0.02 ms each further one); a door that carries a shadowed lamp about +1.4 ms (the lamp's cube is redrawn every frame while it moves). Open: cheaper moving lamps change the look (a cube drawn less often or at a lower resolution while it moves): the developer's call when a map needs it.
- **Axis words after quarter turns** (stream B): a relative pivot's axis words are rotated when a box is written back as plain corners after a 90° turn, or when a whole group with a relative pivot turns in 90° steps (`edge -x -z` turned 90° becomes `edge -x +z`), so the point stays on the same physical edge; the note's "the text never changes" holds for every other edit.

## Implementation notes

(Appended as streams merge.)

### Stream A: pivots, group ids and `movable` lines in the runtime's data (2026-12-05)

- **Parser** (`runtime/monolith_scene.c`, region "Parser"): `TakePivotKeys` takes `pivot …` and `movable` out of an object line's tokens after `AddStatement` (the implicit key hashes the whole line) and before the primitive's own parser, which reads exactly what it read before; `ParsePivotWords` reads the forms (axis words `+x -x +y -y +z -z` with an explicit sign). Each copy of such a line gets a `PivotDef` (`AddPivotDefs`, sorted by statement and copy; a world point shifted as a position). `ParseGroup` handles `[id n] group "name" [pivot …]` through the placement path (no `repeat`, no `movable`), with the checks of §1.3 at parse time (`groupIdSet`, `GroupIdFind` / `GroupIdAdd`; `AddStatement` checks a line id against group ids).
- **Resolving** (`BuildPivots`, after `BuildEntities` in `FinishLoad` and in `MS_EditSetText`): per line copy its own box (`EntityOwnBox`), the pivot resolved on it (`PivotResolve`, `PivotOnBox`) or the default, a unit per `movable` copy (`AddMovable`, rest pose), and the group records by name (a hash of the names; bounds without lights unless the group has nothing else; a group's relative pivot on its bounds).
- **Stairs and waffles take pivots** (free: a copy's pieces share the copy's box, the AABB of its pieces) **and `movable`** (a copy is one unit of its boxes); they still can't turn in the editor.
- **A model's relative pivot** needs its file's bounds: a `noGpu` load (the entity dump, a compile) resolves it to the model's position; a GPU load to the bounds as placed. Both inputs resolve with the same code, so text and `.mapb` dump the same. The same holds for anything a model's bounds take part in: a group that contains a model has other bounds, and so another default (or relative) pivot, in a `noGpu` load (the entity dump, `--apply-edits`) than in a GPU load (the editor, `--edit-script`, a game).
- **Compiled map 16**: sections 23 (`group info`, one record per `group` statement) and 24 (`pivots`, sparse, per copy); the reader repeats the parser's checks (`CmReadGroupInfo`, `CmReadPivots`).
- **Dumps** print pivots, group records and units only for a map with pivot data (`PivotData` in `src/dumpscene.c`), so every map in `maps/` dumps byte for byte as before (checked: ALL-IDENTICAL against the baseline build for all five maps).
- **Tests:** `tests/pivots` (the doors of the task, a pivot on each kind of line, a group in two statements); `./build.sh test parse_error` has a case per new message (including a group id in an imported part clashing with a line id); round trip byte-identical, dumps from the `.mapb` equal the text's.

### Stream B, C: edits keep pivots right, and the editor (2026-12-05)

Built (`src/mapedit.c`, [code/mapedit.md](code/mapedit.md#pivots)): `Analyze` takes a line's `pivot` / `movable` tokens out as the parser does and keeps them behind the line's other tokens, so every existing rewrite still finds its numbers; a world pivot's three numbers are positional numbers of the line, so move, duplicate, `repeat` shifts and splits treat them exactly as a position, and the transforms map them with the object (`RwTransform` around the old code, now `RwTransformObj`). Groups' written pivots follow a move, a turn about a pivot and a scale about one of a whole group (`GroupPivotsFollow`); `group-duplicate` writes the next free id and the shifted pivot on the new `group` line; `move-to-file` writes a `group` statement that goes whole into the target when it holds an id or a pivot. The four commands of §8 (`EDIT_PIVOT`, `EDIT_MOVABLE`, `EDIT_GROUP_PIVOT`, `EDIT_GROUP_ID`), one step each with a self-check: the line ops check the loaded result's pivot forms / flags (`PivotSelfCheck`), the group ops go through `MoveStep`, whose snapshot now also compares every entity's pivot and `movable` flag and every group's id and written pivot. The editor (`src/editmode.c`, `src/transform.c`, `src/idpanel.c`, `src/groupspanel.c`, `src/keyspanel.c`, `src/launcher.c`): J / SHIFT+J / T, CTRL+I on a whole group, the markers and the HUD line, R / SHIFT+R / ALT+R / the gizmo about the written pivot, group rows in F5, an id / pivot column in F6, and `request.md`'s pivot lines and group keys.

Where it goes beyond or differs from the note, and why:
- **A relative pivot's axis words change in two cases** (§8 says its text never changes): a box written plain again after a turn in 90° steps (the edit writes such a box as corners without `rot`, so its own axes become the world's) gets its words permuted (`edge -x -z` turned 90° becomes `edge -x +z`), and a whole group's relative pivot turned in 90° steps likewise. Kept as written, both would name another edge than the hinge after the turn (a door turned 180° about its hinge would have its pivot on the far edge). The point stays exactly where it was; only the words that name it follow. A shape keeps its `rot` on such turns already, so its words stay.
- A whole group's relative pivot turned by other than 90° steps is written as the world point it turned to: the resolved point before the turn, turned with the group (about the group's own pivot that is the same point).
- **A turn without a pivot** of a line that writes one turns each copy about its own pivot (§8 says "one object"); a `local` turn and a set rotation (`rotation`, ALT+SHIFT+R) stay about the object's centre / origin, and a world pivot turns with the object about it. The 180° "the same box" refusal is skipped when a selected line writes a pivot.
- **`pivot` on a `repeat` line** writes the line's key (the line is not split, as `id` does): every copy gets it, a world point shifted per copy. The script's `pivot x y z` is copy 0's point; the J key writes the selected copy's point with its shift taken off (`pivotOfCopy`).
- A group's id or pivot written on a statement that `group-new` / `group-move` would remove (its only objects move out while other statements of the name stay) is refused by the self-check ("a group would lose or change its pivot …: remove it first"); moving the keys to another statement on its own seemed too clever for a rare case.
- Whole-group selections are by name (`MapEditWholeGroup`: every object of one group; its lights count only when it has nothing else), as the group keys are; CTRL+click still selects one statement's objects, so a group of two statements needs both clicked for J, SHIFT+J, CTRL+I and the pivot-following.
- The groups panel shows its id / pivot column only on maps with a group id or pivot, and the id panel lists group ids after the line ids, so the panels of every map in `maps/` look as before.

Open: a model's relative pivot needs the model file's bounds, which `--apply-edits` (a `noGpu` load) doesn't have: there it resolves to the model's position, so `turn` without a pivot of such a model turns about its position under `--apply-edits` and about the real point in the editor and under `--edit-script` (only that case; a box's relative pivot is computed from its line). The edit-mode keys are tested by hand (the steps are in the stream's report); the script path behind each one is tested.

### Stream D: movable objects at run time (2026-12-05)

Built: the API of §3 (`MS_MakeGroupMovable`, `MS_SetMovablePose`, `MS_SetGroupPose`, `MS_GetCacheStats`) in `runtime/monolith_scene.c`, region "Movable units" (reference: [code/monolith_scene.md](code/monolith_scene.md#movable-units-at-run-time-region-movable-units)); `examples/06_doors` (with a self-check, `--check`); `--pose` / `--swing` in monolith for shots, dumps and benches.

- **The preview's path, shared.** The edit preview's code that takes objects out of the static draws and draws them as cubes is now `DrawOutTake` / `DrawOutUndo` / `DrawOutKeep` and `R3D_LooseBoxes` (build, write, draw), outside `#ifdef MONOLITH_EDITOR`; the preview and the units both use them. Moved out of the editor blocks with them: `BoundsUnion`, `BoxesTouch`, the draw index (`hidden`, `boxOrder`, `boxRangeOf`, `modelSlotOf`, `modelRangeOf`, `shapeRangeOf`, `shapeSlotOf`, `KeepBoxIndex`). `PreviewModelInstance` / `PreviewShapeInstances` became `ModelInstanceWrite` / `ShapeInstancesWrite` (still editor-only: only the preview moves single instances; they write a unit's object into the unit's buffer). `RefitColliderBvh` and `ResolveOneModel` stay the preview's: a pose refits only the moved colliders' leaf-to-root paths (`UnitRefit`; a full refit of the large map's ~100 k nodes per pose would cost more than the pose) and turns a model rigidly (`ResolveOneModel` recomputes an `origin bottom` shift from the turned bounds, so the model would not turn about the pivot).
- **The draw index on demand.** Game builds keep it at upload only when the map has units (`KeepDrawIndex`), else `MS_MakeGroupMovable` builds it the first time (`DrawIndexBuild`: the upload's sorts and hidden-face search again), so a map without units keeps its memory; editor builds keep it always, as before.
- **Deviation: every box of a unit as a cube.** The note (§5) and the preview draw a turned box of a merged material as one mesh per range; the units draw every box as an instanced cube with its rotation, so a pose writes a buffer and builds no mesh (no allocation). A unit at rest is therefore drawn as cubes, not as its merged faces: `tests/pivots` view 1 differs from stream A's in 54 pixels, all on the turned door `id 23` (a `rot` box: rotation from `RotationYpr` vs. the merged mesh's `R3D_AppendTurnedBox`). Maps without units are unchanged.
- **Turned-box records.** An axis-aligned box of a unit gets a record kept after `turnedCount`; it is in use (`boxTurned[b]`, counted in `turnedBoxCount`) only while its unit is turned, so at rest the records and every dump equal a load without `movable` (checked: `tests/pivots` boxes, scene and entity dumps byte-identical to stream A's; text and `.mapb` dumps equal at rest and posed).
- **Dynamic shadows: R3D patch 35 (the developer's choice, 2026-12-05; scissored on 2026-12-06: only the light-space rectangle the moved units cover is copied and redrawn in the sun's overlay, and only those min/max tiles rebuilt).** A shadow job can start from a copy of another layer (`R3D_PushLightShadowOver`). With units, every static map draws only `R3D_LAYER_01` (once, as before); a map a unit stands in is sampled through an overlay map (a blit of the static depth plus the units' `R3D_LAYER_02` draws), drawn again only when a unit in it moved (`R3D_PushSunShadows`, `LightPushUnits`); a map no unit reaches is pushed as before. No static cache is drawn for a pose (`06_doors --check`), and the overlay gives the same pixels as a full redraw (0 px at 0 / 45 / 90 degrees). Overlay layers are loaded when a unit first reaches a map: +128 MB for an 8192 px sun, one cube per shadowed point light. Without the patched R3D the maps a moved unit reaches are drawn again in full (the first version of this stream).
- **Fog and AO default implemented**: a unit's boxes are left out of the AO volume, its draws out of the fog cache's bake; `MS_MakeGroupMovable` bakes both again (whole) by the next frame. Before/after shots: the stream's report.
- **Clip boxes.** A group light's `clip` box turns about the pivot only when the rotation is a 90-degree step (`AxisSteps`), else it keeps its rest orientation and moves by the translation, as §3 says (it does not follow the lamp's turned position).
- **Cost (machine A, `.claude/skills/benchmarking/measurements.md`), with the scissored overlay (patch 35 extension, 2026-12-06):** maps without units unchanged (screening; the same path); units standing still cost nothing. A sun-lit door swinging every frame costs about +0.1 ms (3.91 vs 3.82 still; a full redraw: 7.10), each further one about +0.02 ms; a door whose group carries a shadowed lamp about +1.4 ms (its cube drawn again every frame from every caster: the lamp moved), since 2026-12-31 only while the camera sees the lamp's range. The large-map copy with 20 swinging door groups (2 of them with shadowed lamps): 6.61 ms vs 3.83 still (full pair), down from 9.9 with the full redraw or the first overlay (screening, same session).
- **A lamp in a moving unit** skips the overlay: its map is drawn again anyway, so once from every caster, the units in its range included as they stand (`lightBaseUnits`). While it stands its map is kept as long as no unit in its range moves; when one does, the map is drawn from the static casters again and the overlay takes over; a unit leaving its range makes it draw from the static casters again.
- **The one-time stall** on the large-map copy (`maps/monolith` + 20 door groups): 7–12 ms per group (most of it the hidden-face grid over all 52 k boxes and the merged ranges built again), plus a whole AO / fog-cache bake on the next frame when those are on.
