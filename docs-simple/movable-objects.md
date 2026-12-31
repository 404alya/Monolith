# Pivots and movable objects

Doors, gates, lids and drawbridges turn about a hinge. This page shows how the map says where the hinge is (the **pivot**), how to mark things your game moves, and the calls your game makes to move them. The hinge is written in the map, so it follows the object when you edit it; your code needs no hand-written offsets.

## Pivots in the map

Add `pivot …` anywhere after the numbers of a `box`, `block`, `stairs`, `waffle`, `barrier`, `shape` or `model` line:

| Form | Point |
|---|---|
| `pivot x y z` | a world point (a `repeat` shifts it with each copy; `rot` does not turn it) |
| `pivot center` | the centre of the object's own box |
| `pivot face -x` | the centre of that face (`+x -x +y -y +z -z`) |
| `pivot edge -x -z` | the middle of the edge where those two faces meet |
| `pivot corner -x +y -z` | that corner (each axis once, any order) |

The relative forms name a point of the object's own box, turned with the object. A hinge written `edge -x -z` stays on the same edge when you resize, move or turn the door. Without a pivot an object turns about its centre (a model: its position).

## Movable lines and groups

- **`movable`** at the end of a line makes each copy of the line a unit your game can move and turn. Mark only what the game moves.
- **A group** can be turned too, without any flag: every object and light in it moves together. Give the group a pivot and an id:

```
id 21 block 0 0 -4 1 2.2 0.1 pivot edge -x -z movable      # a door, hinged at its -x -z edge
id 50 repeat 3 1.5 0 0 block -9 0 -7 1 2.2 0.1 pivot -9.5 0 -7 movable   # three doors
id 40 group "door: east" pivot 5.5 0 -4                    # a group: panel, frame, handle, lamp
model "models/chest_lid.glb" 3 0.6 0 pivot face -z         # a lid hinged at its back face
```

A group's relative pivot names a point of the group's bounds on the world axes. Group ids and line ids share one number space (1 to 2147483647, unique in the whole map). Your game finds a group by id, so renaming the group never breaks it. Lights take no `pivot` or `movable`: a light in a group turns with the group. A wrong pivot word, a missing axis or an axis named twice is a load error with the line.

At rest a movable object looks and collides like any other object. Moving objects cast shadows as they move; one door costs little, but a lamp that moves with its door and casts shadows costs noticeably more while the camera sees the area it lights. Out of view it costs nothing extra.

## Editor keys

In edit mode (**M**):

| Key | Does |
|---|---|
| **J** | Set the pivot of the selection (a whole group: of the group) at the corner, edge or face nearest the cursor |
| **Shift+J** | Remove the pivot |
| **T** | Toggle `movable` on the selected lines |
| **Ctrl+I** | Give the selected line (or whole group) an id |
| **R** / **Shift+R** | Turn 90 degrees about the written pivot, if there is one |

A solid marker shows a written pivot, a hollow one the default. The groups panel (**F6**) shows each group's id and pivot, and the id panel (**F5**) lists group ids. In a [request](glossary.md#request), selected objects and groups are sent with their written pivots and ids.

## Calls in your game

These work in any program that loads the map with the scene runtime, including an [export](export.md). Poses are relative to the place the map puts the object: turned by `rotation` about the pivot, then moved by `translation`.

| Call | Does |
|---|---|
| `MS_FindGroupById(scene, id)`, `MS_FindGroup(scene, name)` | the group index, -1 if none |
| `MS_FindEntity(scene, (MS_EntityId){ 21, 0 })` | the entity of line `id 21`, object 0 |
| `MS_FindMovable(scene, entity)` | the unit of an entity, -1 if none |
| `MS_SetMovablePose(scene, m, rotation, translation)` | pose a unit |
| `MS_SetGroupPose(scene, group, rotation, translation)` | pose a whole group |
| `MS_GetMovablePose`, `MS_GetGroupPose` | read a pose back |
| `MS_MovableBounds(scene, m)` | the unit's world box at its pose |
| `MS_GroupPivot(scene, group)` | the group's pivot at rest |
| `MS_MakeGroupMovable(scene, group)` | prepare a group now (see below) |

```c
int g = MS_FindGroupById(scene, 40);
Quaternion open = QuaternionFromAxisAngle((Vector3){0, 1, 0}, 90*DEG2RAD);
MS_SetGroupPose(scene, g, open, (Vector3){0, 0, 0});     // the door swings 90 degrees
```

Drawing, shadows, collision (`MS_Collides`, `MS_FirstCollision`), `MS_Raycast` and the group's lights all follow the pose. A pose call allocates nothing once the unit exists. The first time a group without `movable` is turned, the runtime takes it out of the static draws: a one-time stall of a few milliseconds that allocates. Call `MS_MakeGroupMovable` at a level start to take that stall when you choose. A group that holds a `movable` line is refused (units do not nest); read `MS_LastError()`. The example [06_doors](../examples/06_doors/README.md) shows a swinging single door and a door group.

Full reference: [docs/movable-objects.md](../docs/movable-objects.md)
