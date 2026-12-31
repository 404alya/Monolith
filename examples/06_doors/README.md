# 06_doors: movable objects (a door swung about its hinge)

The map says where an object or a group turns (its **pivot**: `pivot edge -x -z`, the hinge edge of
a door, or a world point `pivot x y z`) and which single lines move on their own (`movable`). Game
code turns them with one call; the rest follows ([docs/movable-objects.md](../../docs/movable-objects.md)).

| Door | In the map | In the game |
|---|---|---|
| a single line | `id 21 block 0 0 -4 1 2.2 0.1 pivot edge -x -z movable` | `MS_FindEntity(scene, (MS_EntityId){ 21, 0 })`, then `MS_FindMovable` gives its unit (made at load); `MS_SetMovablePose(scene, unit, rotation, translation)` |
| a group (panel, frame post, handle model, shadowed lamp) | `id 40 group "door: east" pivot 5.5 0 -4` | `MS_FindGroupById(scene, 40)`, then `MS_SetGroupPose(scene, group, rotation, translation)`: the first call makes the group's unit (a one-time stall; `MS_MakeGroupMovable` takes it at a time you choose) |

A pose is relative to where the map places the objects: turned by `rotation` about the pivot, then
moved by `translation`. Drawing, shadows (in the sun and in a shadowed lamp's range), `MS_Collides` /
`MS_FirstCollision`, `MS_Raycast`, the records (`boxes[]`, `turnedBoxes`, `models[]`, `lights[]`,
`entityTransforms`) and a group's lights follow it; `scene->bounds` keeps the rest pose. A pose
allocates nothing. While a door moves, the shadow maps it reaches draw it again each frame over
their cached static depth (`MS_GetCacheStats`), a lamp's map only while the camera sees the lamp's range;
a door that stands still costs nothing.

The scene is `scene/doors.map`: `tests/pivots` with a static shadowed lamp in front of the
single-line door. It is built like an exported game: the runtime without its editor parts.

```sh
examples/build/linux/06_doors/doors                    # the doors swing back and forth
examples/build/linux/06_doors/doors --angle 60         # both held open at 60 degrees (toward the viewer)
examples/build/linux-test/06_doors/doors --shot ~/tmp-work/doors.png --angle 45 --check   # test build: a shot + the self-check
```

`--check` prints and checks (exit status 1 when one fails): the lookups; a group holding a
`movable` line refused (`MS_LastError()`); the door group's unit made by its first
`MS_SetGroupPose` (the stall's time from `MS_GetCacheStats`); every object of the door group (box,
handle model, lamp) turned about the group's pivot by the rotation (to 1e-4); the single door's
turned corners on its hinge (to 1e-4); a ray and a box through the doorway hit the closed door and
miss the open one; 200 poses allocate nothing (counted in the `lsan` test build through the
sanitizer's malloc hooks; other builds say they can't count); and, ten frames after the doors
opened, no static cache (sun tiles, light shadows, fog cache, AO volume) was drawn again for it,
only the shadow maps the doors reached (`movableShadowDraws`). It also turns the camera away while the
doors move (a lamp that moves with its door, a lamp that stands while a door moves in, into or out of its
range): no lamp's shadow map is drawn meanwhile (`movableLightDraws`), and the first picture back in view
has the same pixels as after a run that never looked away. With `--angle`, the doors stand
closed for the first 10 frames (`--rest <frames>`), so their shadows are drawn there first and the
shot shows them following: a shot with `--rest 10` equals one with `--rest 0` (open from the first
frame) where the shadows are concerned.
