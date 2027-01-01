# `runtime/monolith_scene.c` and `monolith_scene.h`

The scene runtime: it loads, draws, collides with and picks a monolith map package in any raylib + R3D program. It is C11 and depends only on raylib (raymath, rlgl) and R3D.

This page is the reference for the `.map` text format. Where [map-format.md](../map-format.md) and this page differ, this page is authoritative (it took over that role from the old top-of-file comment of `monolith_scene.c`); where this page and the code differ, the code decides. It is part of the monolith repository only: `--export` copies `monolith_scene.c` and `.h` into every export, but not this page.

**Editor-only parts.** The sections marked *(editor builds only)* below describe code inside `#ifdef MONOLITH_EDITOR` blocks: the map text's parser (the whole [Map format reference](#map-format-reference-map-editor-builds-only)), the compiler and the other editor sections. An exported game, and any program built without `-DMONOLITH_EDITOR`, has only the loader of the compiled form and what it needs to draw, collide and pick.

## Overview

monolith draws its maps with this same module, so a scene looks the same there and in your game.

A program reads a map's **compiled form**, `<name>.mapb`: the map's text compiled by monolith into fixed-size records ([compiled-map.md](../compiled-map.md); the region "Compiled maps" of `monolith_scene.c`). The runtime checks the records completely before it uses them. monolith writes the compiled form from the map's text ([map-format.md](../map-format.md)).

**MR3D or upstream R3D.** Compile with `-DMS_PATCHED_R3D` when building against MR3D, monolith's modified R3D (https://github.com/404alya/MR3D). Without it the runtime uses upstream R3D APIs only: a camera-fitted sun shadow, no depth pre-pass toggle and no fog cache.

### Editor builds

Built with `-DMONOLITH_EDITOR` (the monolith editor, its tools and the examples), the module also has:

- the map text's parser (region "Parser" of `monolith_scene.c`; the format: [Map format reference](#map-format-reference-map-editor-builds-only) below),
- the compiler, which writes the compiled form,
- hot reload,
- the map's source lines,
- the map's `note` lines (`MS_Scene.notes`: editor-only text, never compiled),
- the package and environment writers.

These are the sections marked "editor" in the source. `--export` writes the module without them.

## Minimal use

```c
InitWindow(w, h, "game");
// the map's shadow map size is an R3D init hint, so read the map first and upload it after R3D_Init
MS_Scene *scene = MS_Load("maps/forest", &(MS_LoadOptions){ .noGpu = true });
if (!scene) { puts(MS_LastError()); MS_ClearError(); return 1; }
MS_SetInitHints(scene);
R3D_Init(w, h);
MS_InitRenderer();                 // GL state the scene needs (depth clamp for the sun shadow)
if (!MS_Upload(scene, NULL)) { puts(MS_LastError()); MS_Unload(scene); MS_ClearError(); return 1; }
MS_ApplyEnvironment(scene);
while (!WindowShouldClose()) {
    BeginDrawing();
        MS_Draw(scene, camera, (RenderTexture){ 0 });   // R3D_Begin .. R3D_End
    EndDrawing();
}
MS_Unload(scene);
MS_ClearError();                   // frees the last error message, if any
```

### Loading in one step or two

`MS_Load` with a NULL or GPU option does everything at once. A `noGpu` load followed by `MS_Upload(scene, options)` gives the same scene and reads the map once, where a `noGpu` load, `MS_Unload` and a second `MS_Load` read it twice.

- **What is kept** (`FinishUpload`): boxes, lights, shapes, entities and the colliders with their BVH. Done again: what follows from the options (`FinishParse`: sun, shadow options; paint), and on a map with models what needs their files (bounds, colliders, pivots, units; the BVH only when a collider changed).
- **Options that change the map read** (another `variation`), or a scene changed since the load (a moved group, a live edit): `MS_Upload` reads the package again, in the same scene.
- **Files changed on disk in between:** the scene is the map as it was read. Models, textures and shader files are read at the upload. In editor builds `MS_Poll` then reloads as after any change.
- **Failure:** false, with the reason in `MS_LastError()`. The scene must then only be unloaded.

### Threads of a load

Part of a load's CPU work runs on worker threads (region "Small helpers: work on several threads"; at most 16, and the caller does all of it when no thread can be made). OpenGL is called only on the calling thread, and the result is the same for every number of threads.

- `WorkRun` (all items, any order): the collider BVH (`ColliderBvhThreaded`: the top levels, then their subtrees, put together in the order the one-thread build gives), the sorting of boxes and shape pieces into cells (`R3D_SortCellItems`), the stale check of a compiled map's source files (editor).
- `Ahead` (items made a few ahead of a caller that uses them in order, so only a few are in memory): the materials' texture images, or their levels from the texture pack (`ImagesStart`, 8 ahead; one that fails is loaded again by the caller, which reports it as ever), the model files' textures from the pack (`PackModelsStart`, 8 ahead) and the merged box meshes (`MeshWork`, 63 ahead).
- `BvhStart` / `BvhWait`: the collider BVH beside the entities and pivots. The load log's `collider BVH` is only what the load waited for it.

### Texture pack

A file `<name>.mapt` beside the map holds its textures ready for the graphics card. A load then reads and uploads them instead of unpacking and compressing images; the picture is the same. `MS_LoadOptions.noTexturePack` ignores it. A texture whose image changed since, and everything when the pack is damaged, loads from the images, with one log line. `MS_PackTextures` (editor builds) writes one. Format, keys and rules: [monolith_texpack.md](monolith_texpack.md).

### Inside your own R3D frame

To draw your own objects and the scene together, in your own R3D frame instead:

```c
MS_FitClipPlanes(scene, camera);    // the far plane reaches the whole map (R3D_Begin reads it)
R3D_Begin(camera);
    MS_PushLights(scene, camera, aspect);
    MS_DrawGeometry(scene);
    ... your R3D_Draw* calls ...
R3D_End();
```

### GL errors and debug output

Neither the runtime nor R3D checks GL errors per call, so a call that a stricter driver rejects would leave nothing in the log. Three checks write the answer to the log (`MS_LogGLErrors`, a `glGetError` loop: `monolith_scene: GL errors <where>: none`, or one `GL error <where>: GL_INVALID_OPERATION (0x0502)` line per kind of error):

- `MS_InitRenderer` logs the window framebuffer's sample count (`window framebuffer: 4x multisampled` / `single-sampled`) and the errors left by opening the window and `R3D_Init`;
- `MS_PushLights` logs the errors of the load and the first two frames, once per load, after the `first frames after the load` line;
- a program can call `MS_LogGLErrors(level, where)` itself (the exported viewer does after `InitWindow` and, with `--gl-debug`, every 10 s).

`MS_BeginGLDebugOutput(getProc)` (opt-in) sends the driver's `GL_KHR_debug` (else `GL_ARB_debug_output`) messages to `TraceLog`, synchronously, without notifications, each message id at most 3 times (`monolith_scene: GL debug: error, high, api, id 1282: …`); `getProc` is the window library's GL loader (`glfwGetProcAddress`), because the runtime loads no GL functions of its own. It returns 0 (KHR), 1 (ARB) or 2 (neither, logged). raylib opens a non-debug context, where a driver may report less. `MS_EndGLDebugOutput` unhooks it and frees the list of seen ids (before `CloseWindow`).

What a clean run shows today: no GL errors, plus two `GL_INVALID_VALUE` from `glDeleteProgram` at `MS_Unload` with debug output on (R3D deletes a surface shader's program through every view of a union, `r3d_shader.c` `r3d_shader_custom_free`; harmless, in the AI's TODO list), and on NVIDIA performance notes and an "undefined behaviour" note about the spot / omni shadow samplers bound to texture 0 on maps without such lights (also the smaller omni cube tiers of R3D patch 34 while no light uses them).

### Ownership

- Scene contents are read-only for callers.
- Everything the runtime owns (GPU resources, parsed data, caches) is freed by `MS_Unload`.
- One scene can be drawn at a time per R3D context: R3D's environment and fog bake are global.

## Map format reference (.map)

*Editor builds only: the text parser is not part of a game build or an export.*

The parser reads one statement per line.

| Statement | Meaning |
|---|---|
| `# comment` | `#` starts a comment anywhere outside a `"string"`. |
| `monolith 4` | The format version: the first statement of the file, required. The parser reads exactly `MS_FORMAT_VERSION`; a file without this line is format 1. |
| `[id n] group "name" [pivot …]` | The following primitives (boxes, lights, models) belong to this group, until the next `group`. Names can be any length but can't contain `"`. Every statement of one name is one group (`MS_Group`, `scene->groupRecords`). `id n`: a group id, in the line ids' number space; `pivot`: the group's pivot (see *Pivots and `movable`* below). |

### Primitives

Units are metres; +Y is up. Numbers are plain decimals, e.g. `12`, `-4.5`, `0.75`.

| Primitive | Arguments | Makes |
|---|---|---|
| `box` | `x0 y0 z0 x1 y1 z1 [rot y p r]` | A box between two opposite corners, given in any order. |
| `block` | `cx y0 cz sx sy sz [rot y p r]` | A box centred on (cx, cz), from y0 up to y0 + sy. |
| `stairs` | `cx baseY startZ width steps rise run` | `steps` (an integer) solid steps climbing toward −Z from startZ, each down to baseY. |
| `waffle` | `x0 x1 y0 y1 z depth bayW floorH` | A facade: a back wall from z−1 to z, vertical fins every bayW along x and ledges every floorH, both sticking out from z to z + depth. |
| `light` | see [Lights](#lights) | A point, spot or extra directional light. |
| `model` | see [Models](#models) | A model file placed at x y z. |
| `shape` | `<kind> cx y0 cz sx sy sz [rot y p r]` | A cube, sphere, cylinder, cone, capsule or plane inside the box a `block` with the same numbers makes (see [Shapes](#shapes-shape-kind-cx-y0-cz-sx-sy-sz-rot-y-p-r)). |

#### Turned boxes: `rot yawDeg pitchDeg rollDeg`

- Turns the box as written about its own centre, with the models' convention (R = Ry · Rx · Rz).
- `rot` is never shifted: every `repeat` copy turns about its own centre.
- `rot 0 0 0` is the box without `rot`.
- A turned box draws, collides and picks as its turned shape. Its `boxes[]` / `colliders[]` entry is its world AABB (`MS_Scene.turnedBoxes`, `boxTurned`).

#### Barriers: `barrier x0 y0 z0 x1 y1 z1 [rot y p r]`

An invisible wall (user-facing: `docs/map-format.md` §2.1, *Barriers*): it blocks the player exactly like a `box` of the same corners and turn, and nothing else sees it. It is a statement with its own object kind, not a material key on boxes, so that `boxes[]`, box indices, the draw ranges, `--dump-boxes` and every cache stay as they are (the developer's call, 2026-11-27).

- **Record.** `MS_Barrier` (`scene->barriers`, `barrierCount`): its world AABB `box`, `turned`, the exact shape `shape` (an `MS_TurnedBox`, filled for every barrier: an axis-aligned one has rotation 0 and the world's axes, so collision code needs no lookup table) and its `MS_Ref` (line, file, statement, group, repeat copy; material: the `use` active there, never used; part 0). Parsed by `ParseBarrier` (`id` / `repeat` / `group` / imports as for `box`; `rot` is never shifted), with the box's float math (`TurnedBoxMake`), so a barrier and a box written alike have bit-identical shapes. `SceneData.barrierWritten` keeps each one as written (corners ordered) for the compiled map, as `turnedWritten` does for boxes.
- **Colliders.** `colliders[] = boxes, model colliders, barriers`: box indices keep matching `boxes[]` and model colliders keep theirs, so `src/player.c`'s `colliders[hit]` keeps working. `scene->barrierColliderFirst` (= `colliderCount - barrierCount`) is barrier 0's collider; a collider index `c >= barrierColliderFirst` is barrier `c - barrierColliderFirst`. With barriers and no models, `colliders` is its own array (boxes copied, then the barriers), no longer `boxes` itself. The collider BVH covers them; `MS_FirstCollision` / `MS_Collides` test a barrier's exact shape (`OverlapsTurned` when turned), `MS_ColliderTop` / `MS_ColliderBottom` give a turned barrier's span (`TurnedSpanY`) and walkability, as for turned boxes. `collide off` doesn't apply (a barrier has no material).
- **Not drawn, not in any cache.** Barriers are never in `boxes[]`, the draw ranges, `UploadBoxes`, the shadow tiles, the light shadows, the fog cache, the AO volume (all of them read boxes and models only) or `scene->bounds` (`FinishGeometry` leaves them out, so the regions the caches cover don't move). A live edit (`MS_EditSetText`) that changes only barrier lines is no full upload (they are object statements, not in the look hash) and marks nothing dirty: the caches are restamped and kept. The edit preview moves a barrier's record, collider and entity transform and refits the collider BVH, with nothing dirty either.
- **Object kind** `MS_OBJ_BARRIER` (appended, so the other kinds keep their numbers). Everything that switches over `MS_ObjKind` learns it: in the runtime `BuildEntities`, `MS_ObjectRef` / `MS_ObjectBounds` / `MS_ObjectEntity`, `MS_EditPreviewBegin` / `Set` / `End`, `Publish` (`barrierEntities`); in the editor `src/mapedit.c` (`KindName`, the edit classes `EDIT_CLASS_BARRIER`, `TakeSnapshot`, the anchor of a selection), `src/designer.c` (`KindCount` / `KindRef`, the selection tables, pointing), `src/launcher.c` (`ObjKindName`, the bundle's `request.json` / `request.md`), `src/editmode.c` (the HUD's kind name), `src/idpanel.c`, `src/transform.c` (the gizmo's single-object frame) and `src/dumpscene.c` (`--dump-entities`). `src/drawmode.c` (painting) and `src/inspector.c` (draw ranges) never see one: their picks go through `MS_Raycast`.
- **Picking.** `MS_Raycast` skips barriers (a ray hits what is visible: pointing, painting, a game's line of sight); `MS_RaycastBarriers` tests the barriers alone (exact shape, a barrier containing the origin skipped), which the editor's overlay uses to pick them while it is on.
- **Entities.** `entityCount = boxCount + modelCount + lightCount + barrierCount`; `objEntities` holds boxes, models, lights, then barriers. A barrier's implicit id is its statement's key like any other line's (its text starts with `barrier`, so it never equals a box line's and existing ids don't shift); its transform is its shape's centre, rotation and size.
- **Compiled map.** Section 21 `barriers` (`CmBarrier`: the corners as written, the rotation, the `CmRef`), `CM_VERSION` 14 (`docs/compiled-map.md`).
- **Limits.** Barriers count toward `MS_MAX_OBJECTS` with boxes, models and lights.

#### Shapes: `shape <kind> cx y0 cz sx sy sz [rot y p r]`

A primitive drawn with a mesh the runtime generates (user-facing: `docs/map-format.md` §2.1, *Shapes*; the design: `docs/editor-tools.md` §2). Region "Shapes" of `monolith_scene.c` holds everything kind-specific.

- **Record.** `MS_Shape` (`scene->shapes`, `shapeCount`): `kind` (`MS_ShapeKind`), `box` (its collider's world AABB: the turned box's, a plane's reaching 0.01 m below it), `turned`, `shape` (the box's `MS_TurnedBox`, filled for every shape: centre, size, rotation as written, axes; a plane's size y is 0) and its `MS_Ref` (material: the `use` active there). Parsed by `ParseShape` (`id` / `repeat` / `group` / `use` / imports as for `block`; `repeat` shifts `cx y0 cz`, `rot` is never shifted) from the box a `block` with the same numbers makes (the same float math) through `ShapeMake` (`TurnedBoxMake`, as `BarrierMake`). `SceneData.shapeWritten` keeps each box as written for the compiled map; `shapeHull` is each collider's exact shape (the turned box; a plane's 0.01 m thick below it, along its own up axis). `MS_ShapeKindName`, `MS_ShapePartCount`, `MS_ShapePartName` and `MS_ShapeTriangles` are the public helpers.
- **Meshes ("pieces").** One unit mesh per kind (a capsule: three, its side and two half-ellipsoid caps, because its caps' height follows its size: `ShapePieces` gives each piece's position and scale, the side left out when the caps meet), built once per process into static arrays by `ShapeBuild` (`pthread_once`; a constant of the code, never freed): cube = R3D's unit cube; sphere 32 × 16 (pole vertices split per segment); cylinder and capsule side 32 around; cone 32 (one apex vertex per segment); capsule caps 8 rings; plane two quads. The unit frame is centred on the origin (y −0.5..0.5; a capsule cap 0..1 or −1..0; a plane at 0), so an instance is placed at the box's centre with the shape's rotation. Per vertex: the part in `boneIndices[0]`, the part UV in `boneWeights` as two unorm16 (`PaintBones`, as a painted model's mesh), `texcoord` = the part UV, a tangent along u. Triangles face outward (counter-clockwise; `ShapeTri` winds each by its vertices' normals). The GPU meshes live in `MS_Private` (`ShapeMeshesLoad`: when the first map with shapes loads, so a map without shapes uploads nothing; unloaded by `MS_Unload`).
- **Drawing.** `BuildShapeGroups` (GPU, after the paint keys; at every load and live edit): one `ShapeGroup` per (piece, material) with an instance buffer (position, rotation, scale; a painted material's also `INSTANCE_CUSTOM` = the shape's first paint key and kind 2), its instances sorted into clusters by `MS_CELL_SIZE` cell as the boxes' (`shapeRanges`). `DrawShapeRange` draws each after the box and model ranges: the material, `shadow off` (no shadow cast). Shapes are not in the render inspector's ranges (`MS_DrawRangeCount`), the hidden-face search or the occlusion volume (boxes only); the shadow tiles, light shadows and fog cache draw them like any draw.
- **Colliders.** `colliders[] = boxes, model colliders, shapes, barriers`; `scene->shapeColliderFirst` (= `barrierColliderFirst - shapeCount`) is shape 0's. `ColliderTurn` gives a turned shape's `shapeHull`, so `MS_FirstCollision`, `MS_ColliderTop` / `MS_ColliderBottom` treat it as a turned box; a shape of a `collide off` material never blocks (as a box).
- **Picking.** `MS_Raycast` tests shapes by their triangles (`ShapeRaycast`: the ray in each piece's unit frame, only triangles facing the ray) once the BVH reaches their collider; a box wins a tie with a shape, a shape a tie with a model. `MS_RaycastSurface` on a shape (`SurfaceOfShape`): `face` = the part, `faceUv` = the part UV, `paintUv` = the part UV as the vertices store it (unorm16), `slot` / `mesh` / `triangle` −1, `uv` = the material's `uv_offset` + part UV × `uv_scale`, its paint entry. `MS_RaycastShape(scene, shape, origin, dir, maxDist, &hit)` tests one shape alone (the same triangles: the editor's region analysis casts it per candidate shape).
- **Paint.** `PaintDef.kind` `PAINT_SHAPE` (2): `faces` holds part bits. The parser reads the face list against `PAINT_NAMES` (the box faces, then `surface side top bottom`) and `ResolvePaintEntities` maps the names to the entity's kind (a line that makes shapes: parts; boxes: faces only), with errors naming the kind's parts. Keys as a model slot's (`shapePaintKey`: one per part, the instance's custom attribute + the vertex's part; old keys kept for unchanged shapes across live edits); no paint-grid cells (a shape's parts map like model slots).
- **Entities.** `entityCount` includes shapes; `objEntities` holds boxes, models, lights, barriers, then shapes (`shapeEntities`), so a map without shapes keeps every index; a shape's transform is its box's centre, rotation as written and size.
- **Live edits.** Shapes are matched by content (`ShapeKey` / `ShapeSame`); an unmatched old or new shape adds its AABB to the dirty regions (as a box), and so does one whose material was built again; the shape draws are built again on every edit. The edit preview moves a shape's record, collider, entity transform and instances (`PreviewShapeInstances`) and refits the collider BVH.
- **Compiled map.** Section 22 `shapes` (`CmShape`: the kind, the box as written, the rotation, the `CmRef`), `CmPaint` kind 2, `CM_VERSION` 15 (`docs/compiled-map.md`).
- **Limits.** Shapes count toward `MS_MAX_OBJECTS`; a map of only shapes is not empty.

### Lights

```
light point x y z [key value ...]            point light (R3D omni light)
light spot  x y z dx dy dz [key value ...]   spot light shining along (dx, dy, dz)
light dir   dx dy dz [key value ...]         extra directional light (no static tiles)
```

| Key | Meaning | Default |
|---|---|---|
| `color R G B` | colour | white |
| `energy f` | | 1 |
| `range f` | | 16 (dir: 50, its shadow distance) |
| `falloff f` | | 1 |
| `specular f` | | 1 |
| `fogEnergy f` | | 1 |
| `inner deg`, `outer deg` | the spot cone | 22.5 / 45 |
| `shadow on\|off` | | off |
| `depthBias f`, `slopeBias f` | The shadow map's constant and slope-scaled biases (`R3D_ShadowMap`; metres for a point light), >= 0; set on the map when `LoadLightShadow` loads it, part of `LightSame`, printed by `--dump-scene` only when set | R3D's default for the type |
| `clip x0 y0 z0 x1 y1 z1` | A world box, shifted like the position. The light reaches only points inside it, so an unshadowed light stays out of the room below or beside it. R3D patch 16; ignored with upstream R3D. | none |

### Models

```
model "models/x.glb" x y z [key value ...]
```

A model file placed at x y z. glTF/GLB works best; OBJ, FBX and DAE also load, through R3D's importer.

| Key | Meaning |
|---|---|
| `rot yawDeg pitchDeg rollDeg` | Yaw about +Y, pitch about +X, roll about +Z, applied roll, then pitch, then yaw (R = Ry · Rx · Rz). Yaw 90 turns the model's +Z to +X (like the camera's yaw). |
| `scale s` \| `scale sx sy sz` | Uniform or per-axis, > 0. Files have no unit scale: a model in cm needs `scale 0.01`. Lighting of per-axis scaled models is approximate (R3D rotates instance normals but does not re-scale them). |
| `origin model\|bottom\|center` | `model` (default): the file's origin goes to x y z. `bottom`: the model stands on y (its lowest vertex after scale and rotation), centred over x z (the centre of the file's bounds, turned with it); the safe way to stand a model on a surface. `center`: the same x z, with the middle between its lowest and highest vertex at y. |
| `material "name"` | Every material slot is drawn with this map material. |
| `material.N "name"` | Slot N only (0-based, in the file's material order). |
| `collide aabb\|none\|box x0 y0 z0 x1 y1 z1 [box ...]` | `aabb` (default): the world bounds (of the turned vertices) block the player. `none`. Or any number of boxes in model space (before scale and rotation), each turned into a world AABB (e.g. a tree's trunk only). |
| `shadow on\|off` | Casts the sun shadow (default on); a model always receives shadows. |

**Material precedence:** `material.N`, then `material`, then the active `use` (when it is not `"default"`), else the file's own. An override material with `inherit albedo|normal|orm|emission|all` keeps that texture of the slot's own material (`inherit emission` also keeps its colour and energy, `inherit normal` its scale); the override's colours and factors apply.

**Loading and drawing:**

- Each file is loaded once per map load (`R3D_LoadModel`) and drawn instanced per (file, materials, shadow).
- The file's own materials keep its choices, also `KHR_materials_unlit` (unlit: no light or shadow on it, e.g. Kenney's kits). Override it with a lit material to light it.
- Animations and skins are ignored (static pose).
- The files a `.gltf`/`.glb` names (buffers, images) and an `.obj`'s material libraries and textures must be inside the package.

### Placement prefixes

Written before a primitive on the same line.

| Prefix | Meaning |
|---|---|
| `id n` | A stable name for the line's objects: an integer 1 … 2147483647, unique in the file, written first (`id 12 repeat 4 0 0 3 box ...`). It changes nothing in the scene; it keys the entities (`MS_EntityId`), so they keep their identity when the line itself changes. |
| `repeat n dx dy dz [from k]` | n copies; copy i (0-based) is shifted by i · (dx, dy, dz). Up to 3 repeats on one line give a grid; the first is the outer loop, so it decides the box order. With `from k` the copies are i = k … k+n−1 instead: the same floats as copies k… of the longer row, so a row split in two keeps its exact positions. |

**What shifts.** Shifts apply to the position arguments only, never to sizes or counts:

| Statement | Shifted arguments |
|---|---|
| `box` | all six |
| `block` | `cx y0 cz` |
| `stairs` | `cx baseY startZ` |
| `waffle` | `x0 x1 y0 y1 z` |
| `light`, `model` | `x y z`, never a direction |

**Float order.** Each position is computed as `(i*d1 + j*d2 + k*d3) + value`, in float. With whole or half numbers the order doesn't matter; with values like 2.6 it can change the last bit of a float (`(-36 + 4.5) + 2.6` vs `-36 + (4.5 + 2.6)`). `from` gives the copies of a row split in two the same floats as the longer row's.

### Pivots and `movable`

The design: [movable-objects.md](../movable-objects.md). Keys anywhere after a `box`, `block`, `stairs`, `waffle`, `barrier`, `shape` or `model` line's numbers (on a model line: among its keys), and after a `group` statement's name:

| Key | Meaning |
|---|---|
| `pivot x y z` | a world point; on a line shifted by `repeat` like a position (`(i*d) + value`), never turned by `rot` |
| `pivot center` / `face ±a` / `edge ±a ±b` / `corner ±x ±y ±z` | a point of the object's own box in its own frame (turned with its `rot`; a model: its file bounds as placed; a `stairs` / `waffle` copy: its boxes' world AABB); on a group: of the group's bounds, world axes. Axis words `+x -x +y -y +z -z`, each axis once |
| `movable` | object lines only: each copy is a movable unit (`MS_Movable`) |

**Parsing** (`TakePivotKeys`, `ParsePivotWords`): the keys are taken out of the line's tokens after `AddStatement` (so a line's implicit key hashes them with the rest of its text) and before the primitive's own parser sees the line, which then reads exactly what it read before. Each copy of a line that writes either gets a `PivotDef` (`SceneData.pivotDefs`, sorted by statement and copy: `AddPivotDefs`, the copies numbered as `BeginCopy` numbers them); a world point is shifted per copy there. A light line refuses both (`a light turns with its group: it takes no pivot or movable`). `ParseGroup` reads `[id n] group "name" [pivot …]` (no `repeat`, no `movable`) into `SceneData.groupStmts` (parallel to `groups[]`): the id is checked against the statement keys (`StmtSlot`) and the other groups' ids (`groupIdSet`, `GroupIdFind` / `GroupIdAdd`; `AddStatement` checks a line's id against it in turn), and against the name's other statements (one id and one pivot per name; repeating the same is fine).

**Resolving** (`BuildPivots`, after `BuildEntities`, for a text load, a compiled load and a live edit alike): per line copy (its entities are consecutive) the copy's own box (`EntityOwnBox`: a turned box's record, a barrier's or shape's `shape`, a model's file bounds through its transform; a `stairs` / `waffle` copy: its boxes' AABB), the written pivot resolved on it (`PivotResolve`, `PivotOnBox`) or the default (`entityPivots`); a unit per copy of a `movable` line (`AddMovable`); the group records by name (`groupRecs`, `groupRecOf`, `groupEntityList`, bounds, pivots). Live edits match a box, model or shape whose `movable` flag changed as a changed object (`RefMovable` in `BoxSame` / `ModelSame` / `ShapeSame`); a pivot or a group id alone changes nothing drawn.

### Materials

```
material "name" key value [key value ...]
use "name"
```

- `material` defines a material, or adds keys to one: a long definition may span several lines with the same name.
- `"default"` always exists (plain PBR: albedo 180 180 180, roughness 0.9, metalness 0) and may be redefined.
- `use "name"`: the following boxes (and models) use this material, like `group`. `use "default"` goes back. The material must be defined before the `use`.
- Colours are 0–255 sRGB. Unset keys keep R3D's defaults (`R3D_MATERIAL_BASE`).

| Key | Meaning |
|---|---|
| `shader "shaders/x.glsl"` | An R3D surface shader, compiled once per file; each material draws with its own alias of it (its own uniforms and samplers). |
| `uniform <name> f [f f f]` | A float / vec2 / vec3 / vec4 uniform of that shader. |
| `sampler <name> "textures/x.png"` | A `sampler2D` uniform of that shader. |
| `data_sampler <name> "textures/x.png"` | The same for a texture of data, not colour (e.g. a baked tile read with `texelFetch`): linear, nearest, no mipmaps. |
| `albedo R G B [A]`, `albedo_map "p"`, `normal_map "p"`, `normal_scale f`, `orm_map "p"` | |
| `occlusion f`, `roughness f`, `metalness f`, `specular f` | |
| `emission R G B`, `emission_energy f`, `emission_map "p"` | |
| `uv_scale u v`, `uv_offset u v` | |
| `alpha_cutoff f` | 0 = never discards; allows the depth pre-pass. An opaque cull-back material without shader and albedo_map whose albedo alpha is 255 can't discard and is pre-passed whatever its value. |
| `cull back\|front\|none` | |
| `transparency off\|prepass\|alpha` | |
| `prepass on\|off` | Default on. `off`: this material is never drawn in the depth pre-pass, only once in the shading pass (for a cheap shader on very many triangles, where the pre-pass would only double the vertex cost). With R3D patch 28; upstream R3D always pre-passes, so the key changes nothing there. |
| `collide on\|off` | Default on. `off`: the material's boxes don't block the player (`MS_Collides` / `MS_FirstCollision` skip them: grass, foliage, anything to walk through); they are still drawn, picked, cast shadows and hide other boxes' faces, and stay in `boxes[]` / `colliders[]` (`MS_Material.noCollide`). Models ignore it (their own `collide`). |
| `shadow on\|off` | Default on. `off`: the material's boxes cast no shadow: `R3D_DrawBoxRange` draws them with `R3D_SHADOW_CAST_DISABLED`, so they stay out of the sun's tiles / camera-fitted map and every point / spot shadow,. They are still drawn, lit, shadowed by other objects, picked and collide (`MS_Material.noShadow`; `MS_GetDrawRange`'s `castShadow`). Models ignore it (their own `shadow`). |
| `draw_distance <m>\|auto\|off` | Obsolete: parsed, dumped (`MS_Material.drawDistance`) and written back, no effect (nothing is hidden by distance). |
| `blend alpha\|additive\|add_alpha\|multiply\|premultiplied` | |
| `unlit on\|off` | |
| `priority n` | |
| `inherit albedo\|normal\|orm\|emission\|all` | Model overrides: keep the model's own map. |
| `wrap repeat\|clamp\|mirror` | Wrapping of this material's textures and samplers. Default repeat, so `uv_scale` > 1 tiles; trilinear + mipmaps. |
| `filter trilinear\|nearest` | Magnification of its albedo / normal / orm / emission maps: trilinear (default), or nearest (crisp texels up close, for pixel art; the nearest texels of the two nearest mipmaps are blended at a distance). A file used with both filters is two textures. |
| `uv_faces a b c d e f` | See [uv_faces](#uv_faces) below. |
| `instanced on\|off` | Default off. Keep this material's boxes as instanced unit cubes. Off: boxes are drawn as one mesh per cell of the faces no other box hides (see `UploadBoxes`). On is for shaders that read `INSTANCE_*` or the model-space `POSITION` in `vertex()`; a scan of the source turns it on, with a warning, when it finds those. |
| `paint "textures/paint/x.png"` | The material's paint atlas (RGBA8 PNG, straight alpha). The material draws with a paint stage after its own shader once a `paint` line below draws with it ([painting.md](../painting.md) §4); without one nothing changes. |
| `paint_filter trilinear\|nearest` | How the atlas is sampled (nearest: crisp paint texels). |
| `paint_grid <0 \| 1..1024>` | The grid (texels per metre, through the world origin) the material's paint texels lie on ([painting.md](../painting.md) §17): each box face's paint maps onto the grid cells it covers, so painted texels meet the surface's own texels and the paint of neighbouring boxes. `0`: none (the map's `env paint.grid` doesn't apply either). Without the key the map's `env paint.grid` applies. Changes nothing without `paint` lines. |
| `paint_runtime on \| off` | Whether runtime paint (`MS_LoadOptions.runtimePaint`, [painting.md](../painting.md) §19) may paint the material: `off` gives it no paint stage and no keys for runtime paint (its surfaces return `MS_PAINT_NOT_PAINTABLE`; its own `paint` lines draw as before). Without the key the map's `env paint.runtime` applies. A paint key: not part of the material's look. |

#### uv_faces

`uv_faces a b c d e f` puts the box faces +x −x +y −y +z −z (a turned box: its own axes) in cells of the texture:

- Faces with the same number (0 … 5; every number from 0 to the largest used) share a cell.
- k cells lie in a grid of ⌈√k⌉ × ⌈k / cols⌉; cell n is at column n % cols, row n / cols.
- A face keeps the cube's UV orientation inside its cell, inset by 1/64 cell: the first few mipmap levels don't bleed from the next cell; far smaller ones do.
- Needs `uv_scale 1 1` and `uv_offset 0 0`.
- Boxes only (merged, instanced and turned); models ignore it.
- Without the key every face shows the whole texture.

### Paint

([painting.md](../painting.md) §4.2.) A `paint` line may be anywhere after the material's line.

| Line | Meaning |
|---|---|
| `paint "material" N:i <faces> x y w h` | Faces of box i of the line with `id N` (its index within the line, map order) get the rectangle x y w h (texels) of the material's atlas. `<faces>` is a comma list of +x −x +y −y +z −z (a turned box: its own axes). Each face shows the rectangle in its own orientation (R3D's unit cube UVs). |
| `paint "material" N:i slot S x y w h` | Slot S of model instance i of the line `id N`, drawn with that material (an override), in the slot's paint UVs: its own UVs when they lie in 0..1 without overlap, else the file's unwrap sidecar, `models/<file>.paintuv`. |
| `paint own N:i slot S x y w h [paint_filter nearest]` | The same for a slot drawn with the model's own material. Its atlas is `textures/paint/<file>_s<S>.png`. |

**Rules (errors):**

- the material exists and has a `paint` key;
- line N exists and made such an object i;
- the faces are valid and not repeated;
- w h ≥ 1;
- no two rectangles of one atlas share a texel;
- no face or slot of an object is in two entries of one material.

An entry whose object no longer draws that face or slot with that material, or whose rectangle lies outside its atlas, draws nothing (logged). On a material with a paint grid (`paint_grid`, `env paint.grid`), a box face maps onto its own grid cells from the rectangle's lower-left texel, and an entry whose rectangle is smaller than one of its faces' cells draws nothing (logged: `paint: 120:0 +x covers 12x8 cells of the grid, more than its 10x8 rectangle; inactive`). `paint` lines are not statements: they take no statement key.

### Environment

```
env <key> <value...>
```

**R3D environment.** Every field of `R3D_Environment`, by its C name: `background.color/energy/skyBlur/rotation` (x y z w), `ambient.color/energy`, `ssao.*`, `ssil.*`, `ssgi.*`, `ssr.*`, `fog.*`, `volumetricFog.*`, `dof.*`, `bloom.*`, `autoExposure.*`, `tonemap.*`, `color.*` (the table `ENV_KEYS` in the source).

- Enums by lower-case name: `fog.mode disabled|linear|exp2|exp`; `bloom.mode disabled|mix|additive|screen`; `tonemap.mode linear|reinhard|filmic|aces|agx`; `dof.mode disabled|enabled`.
- Booleans `on|off`; colours `R G B [A]`.

**Sky.** `sky.mode procedural|color|panorama`, `sky.size n`, `sky.panorama "textures/x.hdr"`, and the `R3D_ProceduralSky` fields: `sky.skyTopColor`, `sky.skyHorizonColor`, `sky.skyHorizonCurve`, `sky.skyEnergy`, `sky.groundBottomColor`, `sky.groundHorizonColor`, `sky.groundHorizonCurve`, `sky.groundEnergy`, `sky.sunDirection` (default: `sun.direction`), `sky.sunColor`, `sky.sunSizeDeg`, `sky.sunCurve`, `sky.sunEnergy`.

**Ambient sky.** `ambientSky.mode procedural|same|off`, `ambientSky.size n`, and `ambientSky.<sky field>`. The ambient map (IBL) comes from a copy of the visible sky with these keys changed (`procedural`), from the visible sky itself (`same`), or there is none (`off`).

**Sun.** `sun.enabled on|off`, `sun.direction x y z` (the direction the light travels), `sun.color`, `sun.energy`, `sun.specular`, `sun.fogEnergy`, `sun.range` (shadow distance), `sun.shadow on|off`, `sun.softness`, `sun.depthBias`, `sun.slopeBias`, `sun.normalOffset` (m, 0..2, default 0: `R3D_SetSunNormalOffset`, R3D patch 54, set every `MS_DrawGeometry`; the ambient pass looks the sun's shadow up at P + N x offset. The biases are fractions of the tiles' depth window, 2 x the fit radius of range 100 + `TILE_Z_EXTENSION` = about 400 m, so R3D's defaults are 0.3-0.6 m on a wall the sun strikes at an angle: through a 0.25 m roof onto the inner wall below it. A soft sun needs the slope bias only to keep its wide PCF disk off the receiver's own plane, which the offset does instead (about half the penumbra), so a map with thin roofs can take biases a fifth as large without acne. Not in the shadow maps' cache keys: it changes no map, only the lookup); `shadow.size n` (px, read before `R3D_Init`: `MS_SetInitHints`); `shadow.cascades n` (1..4, default 4; `MS_Sun.shadowCascades`, the same init hint as `R3D_HINT_SHADOW_DIR_CASCADES`, refused in a variation block like `shadow.size`). The biases are for `shadow.size`: with a smaller shadow map (a quality preset, `MS_LoadOptions.shadowSizeOverride`) they are scaled up by shadow.size / actual size (the texel ratio). `MS_LoadOptions.shadowCascadesOverride` replaces `shadow.cascades` and `MS_LoadOptions.shadowTaps` (8 / 16 / 32, not a map key; `MS_Sun.shadowTaps`) sets `R3D_HINT_SHADOW_DIR_WIDE_TAPS` (R3D patch 44), both through `MS_SetInitHints`; `MS_QualityLoadOptions(&q, &opt)` fills the three init-hint options from an `MS_Quality` (`shadowSize`, `shadowCascades`: 0 = the map's, `shadowTaps`: 0 = 16, as ultra since R3D patch 47).

**Sun cascades.** `R3D_GetSunCascadeCount()` is the layer count R3D allocated (1..`R3D_SUN_CASCADE_MAX`). The side of one layer is `shadow.size` for one cascade, else round16(size / sqrt(C)). `R3D_GetSunCascade(range, C, k)` gives cascade k's end (`range * 1.8^(k + 1 - C)` up to `CASCADE_NEAR_RANGE` (100 m); past it cascade 0 keeps its end at that range and the ends grow geometrically from it to `range`), its tile radius and depth half range, and the reach. `R3D_SelectSunTile(…, k, slots, …)` picks cascade k's world-fixed tile slot (the cell chosen by the eye position, snapped to the texel lattice; one slot per cascade in the compact layout, else two, LRU; `R3D_SUN_TILE_MAX` = two per cascade). `R3D_TuneSunMap(p, slot, cascade, range)` gives the slot's map with the cascade's own biases (scaled by (R_k / R_ref) (N / M) (W_ref / W_k)); `-1` is the one-map box used by `--shadow-camera` / `--shadow-always` and the fog cache bake (no per-cascade scaling there). `MS_PushLights` pushes the sun in a loop over the cascades: `R3D_SetPushCascade(k, end_k)`, then `R3D_PushSunShadows(p, k, …)`, which calls `R3D_PushLightFixedShadow` for the tile. The overlays for moving units are kept per cascade (`R3D_SunShadows.overlay[k]`). **Far map (R3D patch 50):** with `MS_RenderSettings.sunShadowFar` (the quality setting `sunShadowFar`, on in every preset) the tiles mode pushes one more map after the cascades, the far map: `R3D_SetPushSunFar()`, then `R3D_PushLightFixedShadow` with a square `R3D_GetSunBoxMatrix` over `ContentBounds` (+`SUN_FAR_MARGIN`). Its layer `R3D_SunShadows.far` is loaded with the tiles (`R3D_PushSunShadows`) and unloaded with the scene; it is drawn again when `farVersion` is not the scene's version or the sun's direction changed. `Restamp` stamps it unless a dirty region reaches it or the content bounds grew out of the ones it covers, `UnitsStamp` stamps it, `VarSwitchCaches` drops it with a different sun. `R3D_TuneSunFarMap` gives its biases and softness by the cascades' rules for its texels (2 half.x / M) and depth window (2 half.z), with a PCF radius of at least `SUN_FAR_MIN_SOFTNESS` texels; the units are left out (`R3D_LAYER_01`). **Compact layout** (`MS_RenderSettings.sunShadowCompact`, off in every preset): `R3D_GetSunSlots` gives one tile per cascade, and the far map serves the last cascade when `R3D_FitSunFarPlan` says it can (`takes`): its texels are at most `SUN_FAR_TAKEOVER` (2.1) times that cascade's and `SUN_FAR_TEXEL` (0.15 m), a depth step is at most `SUN_FAR_STEP` (2 cm), and its box holds the content, every ground-like object that rises more than `SUN_FAR_SLAB` (1 cm) above the lowest ground (a turned one counts from its lowest point: shadows fall on all of its slope), and in depth the way down to that ground. `R3D_SunShadows.farLeft` takes it back when a unit, or its shadow, leaves the map (until the next fit). Otherwise the far map is laid over the content bounds alone, as without the compact layout, and the last cascade has a tile. `R3D_PushSunShadows` then pushes the far map as that cascade first (with the units' overlay), then as the far map. The far box reaches deeper along the sun there (`R3D_GetSunFarMatrix`), so that shadows falling past the content bounds aren't cut. A probe's picture (`p->capturing`) takes the far map for every cascade: its own eye would evict the camera's only tile. Where the far map doesn't serve the last cascade, a level with probes keeps two slots. The fog bake has a slot of its own (`R3D_IsSunSlotUsed`). **Memory:** no map exists until the sun is first pushed with a shadow; `R3D_PushSunShadows` then loads what the push lacks in one allocation (`R3D_ReserveShadowMaps`), and `SunMapsDrop` frees all of them, the sets' too, before the push after the sun shadow was switched off or the layout changed. The load log (`MS_Load`) says `sun shadow <M> px, <C> cascade(s), <x> cm texels (cascade 0)` and one `sun cascade k: to <end> m, <x> cm texels` line per further cascade.

**Volumetric fog fade.**

- `volumetricFog.fadeStart f`, `volumetricFog.fadeEnd f`: the volumetric fog's density fades out by distance from the eye: 1 up to fadeStart, smoothstep to 0 at fadeEnd (fadeEnd > fadeStart). Default 0 0 = no fade: the fog stops hard at `volumetricFog.length`. Keeps the near light shafts while far buildings stay clear. R3D patch 13: ignored without `MS_PATCHED_R3D` (upstream R3D then renders the unfaded fog).
- `volumetricFog.fadeNear f`: the density also fades in, smoothstep from 0 at the eye to full at f m. Default 0 = off; at most fadeStart when a fade-out is set (larger values are clamped to it). Without it the sunlit fog around the eye veils the whole view, so the scene looks brighter when the player stands in sunlight than in shadow. R3D patch 15.

**Lamp fill (`light.fill f`, 0..1, default 0, R3D patch 55).** `R3D_SetLightFill`, set every `MS_DrawGeometry` before the lights are pushed: spot and omni lights with a clip box add `f` x falloff x (1 - N.L x shadow) of their diffuse light, so faces turned away from the lamp and shadowed surfaces aren't black; lights without a clip box and the sun add none. Stored in compiled maps only when above 0. Without `MS_PATCHED_R3D` the key is read and ignored.

**Map code (regions "Map code" and "Cover map"; [map-code.md](../map-code.md)).** A package's own C code is a table of functions (`MS_MapCode`) that `MS_AttachMapCode` gives to an uploaded scene. `MS_UpdateMapCode` collects frame time and calls `fixed_update` in steps of one length (at most 5 a frame; the rest of a stall is dropped), then `update`, then blends the poses of the last two steps; before the next step the steps' own poses are put back, so collision never depends on the frame rate. `MS_DrawGeometry` calls `changed` when `scene->version` rose for more than a pose (`UnitsStamp` carries the stamp along), then `draw3d`. Screen shaders added with `MS_AddScreenShader` are collected per R3D stage and set as one chain (at most 4 a stage); `MS_EndFrame`, which `MS_Draw` calls, takes them out after `R3D_End`. `MS_BakeCoverMap` writes, for every cell of a plane sheared along a slanted fall (`q = xz + lean * y`), the highest point of the fall's path that is inside a solid (boxes, turned boxes, shapes; no models, no movable units), so "is this point under cover" is one texture lookup: a tall thin pole covers only what is behind it. Region: `skyLight.region` if the map sets one, else the content bounds, at most 4096 cells a side (`liminal_voxel`: 1840 x 1540 cells of 0.25 m, 5.4 MB, about 120 ms). `MS_SetMaterialShaderUniform` sets a uniform on every material that uses one shader file of the package.

**Sky light (sky-visibility volume, R3D patch 52).** R3D's ambient light (the IBL of the ambient sky) is the same everywhere, so a closed room is as bright as the street. With `skyLight.enabled on` the runtime bakes, on a load and after every change of a box, a volume of how much sky each voxel sees (`SkyBake`; a compiled map holds the volume already: [compiled-map.md](../compiled-map.md), *Stored sky light*; a load whose boxes are the same as before keeps the one on the GPU; after a first read without the GPU, `MS_SetInitHints` starts the bake on a copy of the boxes while the renderer starts, `R3D_SkyBakeAhead`, and the first frame waits for the rest of it), and the ambient pass multiplies every pixel's ambient light (IBL diffuse and specular, like the AO) by `mix(floor, 1, clamp(v / full, 0, 1))`, read one voxel out along the pixel's normal. Keys:

- `skyLight.enabled on|off` (default off: R3D's image, nothing baked).
- `skyLight.voxel f` (m, 0.25..2, default 1): the voxel size. Rooms should be wider than about 2 voxels: a point read between two walls closer than a voxel has no voxel on its own side and falls back to the plain trilinear value.
- `skyLight.floor f` (0..1, default 0.1): the share of the ambient light left where no sky is seen at all.
- `skyLight.full f` (0 < f <= 1, default 0.5): the visibility from which all of it is kept (open ground sees about 0.9-1).
- `skyLight.region x0 y0 z0 x1 y1 z1` (optional): the box the volume covers; without it the content bounds (+2 m), like the occlusion volume. Either is cut to the GPU's 3D texture size and shrunk about its centre to `SKY_VOLUME_BUDGET` (32 M voxels: 128 MiB of VRAM, 4 bytes per voxel: visibility, two of its edge word, one unused). Outside the volume (and fading over its outer 1/32) the ambient light is as R3D draws it.

The bake: the signed distance to the boxes (`AoSplat`, as the occlusion volume has it) marks the voxels inside a box and those within `SKY_BAND` (2) voxels of one; only those are computed (the ambient pass reads no others), the rest are open (255). Pass 1: per voxel the share of `SKY_UP_RAYS` (16) cosine-weighted rays into the upper hemisphere that hit no box within `SKY_RAY_LENGTH` (80 m). Pass 2: the mean over `SKY_ALL_RAYS` (32) rays in every direction of 1 for a ray that hits nothing within `SKY_BOUNCE_LENGTH` (40 m), else pass 1 of the voxel half a voxel in front of the hit (one bounce: a lit wall passes its sky on); voxels with pass 1 >= 0.6 (`SKY_OPEN`) keep it. Voxels inside a box take the darkest of their free face neighbours after each pass (for the trilinear filter; the darkest, not the mean, since 2026-12-20: a wall thinner than a voxel is one solid voxel between the street and a closed room, and the mean put half the street's sky into it, which the room's ceiling and floor beside the wall read as a lit strip along every edge and pass 2 bounced into the room; outdoors a blend toward a dark wall voxel rarely falls below `skyLight.full`, so it barely shows). A second step (2026-12-20) lets a solid voxel that has free neighbours take the darkest of the solid neighbours that have some too: the voxel where two thin walls meet, whose free neighbours are all on the street side, was the one wall voxel left with the street's sky, and the ceiling of the room beside that corner read it as a lit patch (deep voxels of a thick mass have no free neighbour and are left alone). Pass 3 (`SkyEdges`, 2026-12-20): for each voxel within a voxel of a box, inside or out, a 16-bit word with, per axis, where the boxes cut the segment from its centre to the centre of its +x / +y / +z neighbour (5 bits: 0 = not cut, else 1 + floor(31 m), m the middle of the cut part from the first entry to the last exit; a segment that only runs along or touches a face is not cut, so a floor level with a row of centres cuts nothing). The ambient pass (R3D patch 53, `SkyVisRead` in `ambient.frag`) reads the 8 voxels of the trilinear read itself and weights each by how little the cuts separate it from the point read: per axis, the 4 edges along it, bilinearly weighted over the other two axes, shut out the voxels on the far side of a cut; the rest are renormalised (a small share of the plain trilinear value is mixed in so a point with no voxel left on its side falls back to it smoothly). Why: a wall or ceiling thinner than a voxel that lies *between* two rows of voxel centres has no solid voxel at all, so `SkyFillSolid` can't touch it, and the trilinear read blended the street's (or the roof's) voxel into the room within half a voxel of it: the ceiling beside every outer wall and the wall's top below a thin roof were lit (liminal_voxel request 2026-12-20, the third on sky light through walls; liminal_voxel's walls and roofs are 0.25 m on a 0.25 m grid, so most of them fall between voxel centres). Where no box cuts a cell's edges the read is exactly the trilinear one, so open ground is unchanged. Rays walk a uniform grid of the boxes (`SkyGrid`: cells of 2 voxels or more, at most 8 M of them, over the volume + `SKY_GRID_MARGIN` 8 m: boxes farther outside don't block), turned boxes tested in their own frame; boxes only (models and shapes are not in it), movable units' and absent (only / except) boxes left out. Each voxel's ray sets are turned about the vertical by a hash of its index; threads (up to `SKY_THREADS`, 16) take z slices, and the bytes don't depend on the thread count. Cost: liminal_voxel (48 561 boxes, 340 x 120 x 345 voxels of 1 m) about 1.1 s on 16 threads (some 16 s of CPU), 13 MiB of VRAM; in the ambient pass one trilinear fetch per pixel (its GPU cost not measured yet). With pass 3 (2026-12-20; 432 x 128 x 367 voxels by then): 1.6-1.8 s with or without it (pass 3 is within the run-to-run noise), 58 MiB of VRAM instead of 19, and 8 + 7 `texelFetch`es per pixel instead of the one trilinear fetch (GPU cost not measured).

Cache rules: `skyVersion` is the scene version it was baked for (`skyLoaded`: R3D holds one). `Restamp` keeps it when no box changed and the `skyLight.*` keys and the layout are equal (a preview step keeps it until the edit is confirmed), else it is baked in full by the next `MS_DrawGeometry` (no partial update: every voxel's rays reach 80 m); `UnitsStamp` stamps it; a group made movable bakes it again (its boxes leave it); `skyLight.enabled off` clears it. Without `MS_PATCHED_R3D` the keys are read and ignored.

**Paint grid.** `paint.grid f`: the paint grid (texels per metre) of every material without `paint_grid` and of model slots drawn with their own material; `0` (the default) or 1..1024 ([painting.md](../painting.md) §17.1). Changes nothing without `paint` lines; a live edit of it rebuilds only the paint table.

**Runtime paint.** `paint.runtime i`: 1 (the default) or 0, whether materials without `paint_runtime` and model slots drawn with their own material take runtime paint ([painting.md](../painting.md) §19.1). A paint key like `paint.grid` (in the paint statements' hash, not the look's).

**Bloom off.** `bloom.offExposure f`: the exposure factor applied when a quality setting turns bloom off, so the mean brightness stays (default 1.19, matched on the monolith map).

**Cache hints** (optional; derived from the map bounds without them, see the region "Caches" in the source): `shadow.home x y z`, `fogCache.region x0 y0 z0 x1 y1 z1`.

**Defaults and checks.** Every key has a built-in default (`BuiltinEnvironment()`: the values the monolith map was built with), so a map without `env` lines renders with those. Numeric values outside sane ranges (`ENV_RANGES`, e.g. `volumetricFog.stepSize` ≥ 0.05) and zero directions are rejected.

**Fog zones.** `fogzone x0 y0 z0 x1 y1 z1 fade <m> <key> <value...> ...` (main file only, like `env`): while the camera is inside the box the distance fog takes the line's values for `fog.density`, `fog.color`, `fog.start`, `fog.end`, `fog.skyAffect`, and the sun its values for `sun.color`, `sun.energy` (each at most once, checked like the `env` key; a key's values run up to the next word starting with `fog.` or `sun.`); over `fade` m outside it they blend back (smoothstep of the camera's distance to the box). Stored in `SceneData.fogZones` (`MS_Scene.fogZones`, `MS_FogZone`), compiled as section 20. `ApplyFogZones`, called at the top of `MS_PushLights`, blends from the fog values R3D's environment held when something else last set them (it keeps the values it wrote, `MS_Private.fogWritten*`; when the environment holds others, `MS_ApplyEnvironment`, a quality setting or the program changed it, and those become the base), zones in map order, and writes the result for `R3D_End` to upload. The sun keys are applied by `ApplySunZones` to the copy of `sunLight` that `MS_PushLights` pushes that frame (colour blended in sRGB bytes, like `fog.color`; energy linearly), so the shadow tiles, the fog's sun-visibility bake and `MS_Scene.sun` are untouched; both share `FogZoneWeight`. A map without zones returns at once, so its image is unchanged. The line goes into the look hash, so a live edit of it is a full upload. User-facing description: `docs/map-format.md` §2.5.

**Fog banks.** `fogbank x y z sx sy sz density <d> ...` (any file; [fog-banks.md](../fog-banks.md) has the keys, the shape and the renderer's passes):

- **Record.** `MS_FogBank` (`scene->fogBanks`, `fogBankCount`): position (the middle of its floor), size, rotation, colour, density, softness, noise and its size, drift. `ParseFogBank` and `CmReadFogBanks` check the same ranges (`FogBankInRange`).
- **Object kind** `MS_OBJ_FOG_BANK` (appended); `objEntities` holds the banks last, so a map without them keeps every index. `MS_ObjectBounds` is the world AABB of its turned box. No collider, not in any cache, not in `scene->bounds`; it counts for a group's bounds only when the group holds nothing else (as a light).
- **Units.** A posed group turns its banks along (`UnitRest.fogBank`); a bank's line takes no `pivot` or `movable`.
- **Drawing.** `PushFogBanks` hands the present banks to `R3D_PushFogBanks` each frame, with `MS_Quality.fogBankSteps`; `drift` follows the effect clock. `MS_FogBanksMoving(scene)` says whether a present bank drifts: a program that keeps a still image must draw again then. Needs `MS_PATCHED_R3D`.
- **Compiled map.** Sections 42 and 43 (`CmFogBank`).

**Reflection probes.** `probe x y z sx sy sz ...` (any file; [reflection-probes.md](../reflection-probes.md) has the keys, the capture and the lookup):

- **Record.** `MS_Probe` (`scene->probes`, `probeCount`): position (the middle of its floor), size, rotation, eye, fade. `ParseProbe` and `CmReadProbes` check the same ranges (`ProbeInRange`). Compiled sections 44 and 45 (`CmProbe`).
- **Object kind** `MS_OBJ_PROBE` (appended; last in `objEntities`), otherwise as a fog bank: no collider, not in `scene->bounds`, no `pivot` or `movable`. A posed group leaves its probes where they are: their pictures are of what stands still.
- **Pictures** (region "Reflection probes"; needs `MS_PATCHED_R3D`). `MS_UpdateProbes(scene, camera)` runs once a frame before `R3D_Begin` (`MS_Draw` calls it) and returns how many pictures are still missing or fading in. It draws one cube face per call, first the probe that matters most (`ProbeRank`: distance in box sizes); in a load's first frame and after `MS_StreamSettle` the nearest `R3D_PROBES_ACTIVE` (16) whole. `R3D_ProbeKey` says what a picture was taken of: the scene's version, the sun, its shadows, the fogs. At most `R3D_PROBES_KEPT` (32) pictures exist, in the same order. `PushProbes` hands them to R3D smallest box first: the smaller covers the larger.
- **While a face is drawn** `p->capturing` is set: no movable units, no map code, no streaming decisions, no dissolving. Anything new that belongs to the player's view only must check it too.
- **Off:** `MS_RenderSettings.probesOff` / `MS_Quality.probes`. A program that keeps a still image must draw again when `MS_ProbeGeneration` changes.

### Player and cameras

| Statement | Meaning |
|---|---|
| `spawn x y z yawDeg [pitchDeg]` | The player start, feet position (default 0 0 0, yaw 0). |
| `viewpoint "Name" ex ey ez tx ty tz` | A camera viewpoint (eye, target), in order 1..n. Without any, one viewpoint is made from the spawn. |
| `main-cap <number>` | The main file's line limit is the normal one × the number, for the tools that measure map text ([map-format.md](../map-format.md) §2.10). Main file only, at most once, no prefix; digits with an optional `.digits`, at least 1, and 1 500 × it must fit in a signed 32-bit number (`MainCapValue`). The parser only checks it (`Parser.mainCapLine`): nothing is stored in the scene, it is in no look hash (a live edit of it uploads nothing) and the compiled map has no record for it. |

### Notes (editor only)

| Statement | Meaning |
|---|---|
| `[id n] note "text" x y z [size px] [color R G B]` | Text for whoever edits the map at a world point ([map-format.md](../map-format.md) §2.11). One line, not empty, no `"`; `size` 8..96 (px), `color` 0..255 each; `repeat` refused; `id` in the one number space of line and group ids (a duplicate is reported against the line, the group or the note that has it). Allowed in imported files. |

Parsed into `MS_Scene.notes` / `noteCount` (`MS_Note`: text, point, `size` and `color` as written or 0, id, group index, file and line), which exist only with `MONOLITH_EDITOR`. A note is no statement (no `MS_Ref.prim`, no statement key), no object and no entity, and is in no look hash: a live edit that changes only notes uploads nothing. `WriteCompiled` writes nothing for notes and the compiled layout has no record for them (`CM_VERSION` unchanged), so a compiled load has none and the game build has no code for them (`./build.sh test export_strip` checks it).

### Paths, limits, entities and errors

**Paths** are relative to the package root (the folder of the map file). Absolute paths and `..` components are rejected, so a package can be copied anywhere. The files a model file itself refers to (glTF buffer / image URIs, OBJ `mtllib`, `.mtl` texture maps) must stay inside the package too; this is checked as assimp reads them (`MS_CheckModelReferences`).

**Limits:** none on content: any number of objects, groups, materials, lights and viewpoints; lines and names of any length. Sanity caps against runaway input:

| Cap | Value |
|---|---|
| `MS_MAX_OBJECTS` | 1 000 000 boxes + models + lights; a `repeat` grid multiplying to more fails |
| `MS_MAX_FILE_BYTES` | 4 MB per map-text file (the main file and each imported one) |
| positions | spawn / viewpoint / light positions within ±1 000 000 m |

**Source lines.** Every box remembers the map line of the statement that made it and that line's map-text file (`boxRefs[]`: `line`, `file`).

**Entities.** Every box, model, light, barrier, shape, fog bank and probe is an entity (the `MS_Scene` `entity*` arrays) with a stable id: the line's `id` (or a key derived from the statement's text) and its index within the line.

**Errors** are reported as `file:line: message`. Besides syntax errors (unknown keyword, wrong argument count, bad number) these include a missing file, a path outside the package, an undefined material, too many objects, a spot light whose `inner` angle exceeds `outer` (`spot light: inner must be <= outer`), and a map with no boxes, models or shapes (`map is empty (no boxes, models or shapes)`; the compiled-map reader refuses it too). A line in an imported file is reported with that file's path (`maps/x/parts/lake.map:41: …`); the imports' own messages are in the next section.

**Enum names.** `MS_QualityName` and `MS_ShapeKindName` read a table with one name per enum value; a `_Static_assert` on the table's length ties it to the enum, so a value added without its name doesn't compile (the environment's mode names, `fog.mode` … `ambientSky.mode`, are tied the same way). A value outside the enum is the caller's bug: the function stops at an `assert`, and where asserts are compiled out (`NDEBUG`) it returns NULL, never another value's name, so check the result before passing it to `%s` in such a build. `MS_ShapePartName` returns NULL for a part the kind doesn't have: that is an answer (ask for parts 0..5 of any kind), not an error. `MS_QualityFromName` accepts exactly the names `MS_QualityName` returns (case-sensitive).

## Imports: a map in several map-text files

The format is [map-format.md §2.10](../map-format.md#210-imports-one-map-in-several-files). This is how the runtime and its API carry it (design of 2026-11-21).

**Sources are per file.** The scene keeps a list of its map-text files (`MS_MapFile`: package-relative `path`, `fullPath`, `hash`, `size`, and the `import` line that reached it): `[0]` is the main map file, then each imported file in the order the parser first reached it. Every source line is a pair (file, line):

- `MS_Ref.file`, `MS_Source.file`, `MS_Material.file`, `MS_ModelFile.file` and `MS_PaintEntry.file` say which file their `line` is in (0 = the main file, so a map without imports has every `file` 0);
- the source-line API takes the file: `MS_LineText(scene, file, line, &len)`, `MS_GetLine(scene, file, line, …)`, `MS_MapText(scene, file, &size)`; `MS_MapFileCount` / `MS_MapFileAt` / `MS_MapFileFind` list the files;
- the live edit takes the text of every file: `MS_EditSetText(scene, files, count, stats)` with `MS_MapFileText { path, text, size }`, `files[0]` the main file; an `import` takes the text given for its path, else reads the file (a newly imported file). The new scene's file list is the parse's own, so the editor keys its working copies by path.

*Rejected:* one expanded text (every import pasted in) with a line map back to the files. The editor's working copy is whole text that it patches and hands to the live edit; with one expanded text it could not tell which file an inserted line (a split `repeat`, a duplicate, a new model or `paint` line) belongs to, and a line at a file boundary would be ambiguous. Per-file texts make every edit a patch of one file.

**Parsing.** An `import "<path>.map"` line (exactly one quoted path; no `id` / `repeat` prefix) parses that file's statements where it stands: `Parser.path` and the line number switch to the imported file while it is read, so every message is `<that file>:<line>: …`. The path goes through `InsidePackage` and `PackagePath` (so it is watched by hot reload even while missing, then must exist), is normalised (empty and `.` components dropped) and must end in `.map`. Each file is read with `ReadWholeFile(…, MS_FILE_MAX, …)`: the 4 MB cap is per file. A set of the files reached so far (the main file included; a hash set by path, also in the compiled reader, so many parts stay linear; files are told apart by their normalised path, so a symlink to a part counts as another file) refuses a second import (`"parts/a.map" is already imported (at x.map:12): a file is read once per map`) and a cycle (the chain of open imports is in the message). Before the import the parser saves `cur.group`, `cur.material` and its format-line state, clears them (group -1, material 0 = `"default"`, no format line seen), and restores them afterwards. A part must begin with `monolith N` equal to the main file's (in practice `MS_FORMAT_VERSION`: an older or missing one gives the usual migration message, naming the part's line). `env`, `fogzone`, `spawn`, `viewpoint` and `main-cap` in a part fail with `<file>:<line>: env lines belong in the main map file (<main>)`. The empty-map check runs once, for the whole map.

**Entity ids keep today's rule.** Implicit keys come from the statement's tokens (not its file), assigned in the order of the expanded text; explicit `id n` values are unique across the whole map (`StmtSlot` is per scene); the duplicate-id message names the other line as `<file>:<line>` when it is in another file (today's `also on line N` when both are in the same file). The next free id for an edit is the largest in any file + 1. A map split into parts (with `use` / `group` restated as §2.10 says) has the same ids as the single file, because every statement's tokens and their order are unchanged.

**Hash.**

- `scene->hash` without imports: FNV-1a 64 of the main file's bytes, as before.
- With imports: FNV-1a 64 over the concatenation, for every map-text file in file order (`[0]` first), of `<path>` `\0` `<size in decimal ASCII>` `\0` `<the file's bytes>`, where `<path>` is `MS_MapFile.path` (the main file: its file name). For example, in Python: `h=0xcbf29ce484222325; for p,b in files: for c in p.encode()+b"\0"+str(len(b)).encode()+b"\0"+b: h=((h^c)*0x100000001b3)&(2**64-1)`.
- Each file's own FNV-1a 64 is `MS_MapFileAt(scene, i)->hash` (bundles, and the editor's check that a file on disk is still the one loaded).

Hot reload is unchanged in kind: imported files are dependencies (`AddDep`, in `MS_Dependency` order), so `MS_Poll` watches them and its combined hash covers them.

**Compiled maps.** One `<name>.mapb` per map, never one per part: the compiler writes the whole parsed map, parts included, into that single file, and the reader needs nothing from the parts to load it (a game loads the one file as today). `CmRef` and every record field that holds a map line get the line's file; a new section `sources` lists every map-text file (`[0]` the main file, equal to the header's `sourceName` / `sourceHash` / `sourceSize`) with its package-relative name, size and FNV-1a 64. Only `SourceState` (`MS_CompiledSource`) reads the parts' text: stale when any file differs, missing when one is gone. `CM_VERSION` 9 → 10, so every existing `.mapb` must be compiled again.

**Dumps.** A line in the main file still prints `line <l>`, so the dumps of every map without imports stay byte-identical; a line in a part prints `line <path>:<l>` (package-relative). The dumps have no version line to bump, and no field is added that every dump shows.

**Defaults chosen** (the developer may change them): sources per file (above); each part has its own `monolith N`, equal to the main file's; nesting allowed, each file read once per map, cycles an error; `use` and `group` restored after an import; new lines go into the file of the line they come from (a split `repeat`, a duplicate, an `add`ed model next to an object) and a new `paint` line into the file of the painted object's line; import paths relative to the package; dumps and `scene->hash` unchanged without imports; the 4 MB cap per file.

**Messages** (`tests/unit/parse_error_test.c` has a case for each):

| Case | Message (at the line named) |
|---|---|
| a file imported a second time | `"parts/a.map" is already imported (at x.map:12): a file is read once per map` (the first import's file and line) |
| a cycle (a file importing itself, directly or not) | `import cycle: "parts/a.map" is already being read: parts/a.map -> parts/b.map -> parts/a.map` (the open files from the one imported again) |
| an `id` or `repeat` prefix on an import | `import takes no id or repeat prefix: import "parts/name.map"` |
| imports nested deeper than 256 files (`MS_IMPORT_DEPTH_MAX`: each level is a recursion of the parser) | `imports nested more than 256 files deep` |
| outside the package, missing, not quoted | the path checks every quoted path gets (`path must stay inside the package: …`, `file not found: … (paths are relative to the package folder)`, `a path must be in double quotes: …`) |
| not a `.map` file | `import: "textures/a.png" is not a map-text file (an imported file's name ends in .map)` |
| not one path | `import takes one path in double quotes: import "parts/name.map"` |
| `env` / `spawn` / `viewpoint` in a part | `env lines belong in the main map file (x.map)` (at the part's line) |
| a part without the current format line | the migration message at the part's line, naming the main map: `run /migrate-map <main map> …` |
| a duplicate `id` in another file | `duplicate id 5 (also at x.map:2)` (`also on line 2` when both lines are in one file) |

Other messages that name a second line (paint entries: `line 12 makes no boxes`, `overlaps line 12's`) write a line in an imported file as `line parts/a.map:12`, as the dumps do.

**Implementation** (`runtime/monolith_scene.c`). The file list is `SceneData.srcs[]` (`MapSrc`: `path`, `fullPath`, and in editor builds the public `MS_MapFile`, the text and its line index); `[0]` is made by `ParseScene` before the first line, each part by `ParseImport` (region "Parser") when its import line is read, and a compiled load fills it from the `sources` section, so both builds can name a line's file. Every later message that names a map line (textures, shaders, model files, paint entries) takes the line's file through `SrcName(d, file)`, so each object, material key (`MatDef.shaderFile`, `mapFile[]`, `paintFile`, `MatSampler.file`), model file, `paint` entry and statement (`stmtFiles`) records its file next to its line. `ParseImport` copies the path before it parses the part (the parser's line buffer and tokens are reused by the part's lines) and keeps the open files in `Parser.open` (the cycle check). An `import` line goes into the live edit's look hash like a `material` or `env` line: adding, removing or moving one makes the edit a full upload.


## What MR3D draws of a scene

The renderer's part of this file lives in MR3D ([MR3D: scene.md](../../submodules/mr3d/docs/scene.md)): hidden faces, cells, levels, the occluder test, mesh and texture streaming, the sun's cached maps, the occlusion and sky volumes, probes, and boxes drawn on their own. What stays here describes the map to it: `BoxList` (the boxes), `BoxLook` (how a material is drawn), `BuildBoxMesh` (a mesh with paint keys), and wrappers with the old names (`LodBuild`, `LodSelect`, `OcclusionBegin`, `StreamUpdate`, `DrawOutTake`, `PushProbes`) that pass the scene's arrays and settings.

## Only what the camera sees is queued

`MS_Private.pass` (`R3D_DrawPass`), `R3D_IsDrawSkipped`. `MS_DrawGeometry` queues the static draws in the view (`R3D_DRAW_SEEN`) and hands R3D `DrawLate`, which queues the others and the shadow-only ones (`R3D_DRAW_LATE`). `R3D_End` calls it only in a frame that draws a shadow map or a probe, whichever lights were pushed after `MS_DrawGeometry` included, so the scene must live until then. The render inspector's filter and the 3D snip queue everything at once (`R3D_DRAW_ALL`). Movable units and previews always do.

## Movable units at run time (region "Movable units")

The design and the API are `docs/movable-objects.md` §3–§5; this is how the runtime does it.

**Rest copies.** `UnitsRecords(d, first)` (after `BuildPivots`, for every load and live edit; again in `MS_MakeGroupMovable`) copies each object of a unit at rest into `struct Units.rest[]` (`UnitRest`, parallel to `movableEntityList`: entity transform, box AABB and shape, model instance, light, barrier, shape and collider hull). Every pose writes the records from these copies, never from the previous pose, so a pose back to identity and `0 0 0` gives every record back bit for bit (the dumps of a unit at rest equal a load without `movable`). An axis-aligned box of a unit gets a turned-box record kept for it after `turnedCount` (`turnSlot`); `boxTurned[b]` points at it only while its unit is turned, and `MS_Scene.turnedBoxCount` counts the kept records only while one of them is in use (`UnitsPublishTurned`). `d->boxOut[b]` marks the boxes the units draw. A map without units allocates none of this (`d->units`, `d->boxOut` stay NULL).

**Leaving the static draws.** `UnitsGpu(d, first)` (at the end of `UploadGpu` and of a live edit's upload for the units of `movable` lines; in `MS_MakeGroupMovable` for a group's) takes the new units' objects out of the static draws: their boxes through `DrawOutTake` (instanced: a zero scale in their slot of the material's buffer; merged: the ranges they were in are built again without them, and every merged box that touches one gets its hidden faces searched again with the units' boxes left out as occluders), their model instances and shape pieces by a zero scale in their groups' buffers (`StaticModelScale`, `StaticShapeScale`). Then it builds the units' draws again from every unit: the boxes as one `R3D_LooseBoxes` (instanced cubes with position, rotation and scale, one range per material), the model instances and shape pieces per static group in `UnitDraw`s with buffers of their own (painted groups carry the paint keys; the models' mesh array is a copy with `layerMask = R3D_LAYER_02`). Paint on a unit's box is not carried by the cube buffer: a load warning, once per map. `DrawOutTake` needs the **draw index** (`boxOrder`, `boxRangeOf`, `hidden`, `modelSlotOf`, `modelRangeOf`, `shapeRangeOf`, `shapeSlotOf`): kept at upload in editor builds and when the map has units (`KeepDrawIndex`), else built when the first group is made movable (`DrawIndexBuild`: the same sorts and the same hidden-face search as the upload, which gives the index of the draws as uploaded).

**The editor's preview** uses the same functions: `MS_EditPreviewBegin` takes its selection out with `DrawOutTake` (the units' boxes in its skip list too) and draws its boxes with a `R3D_LooseBoxes` (`turnMeshes`: a turned box of a merged material as one mesh per range, as before); `End` is `DrawOutUndo`. A selected unit's box gets a zero scale in the units' buffer while the preview draws it; `ModelInstanceWrite` / `ShapeInstancesWrite` write a unit's model or shape into its unit buffer.

**Drawing.** `MS_DrawGeometry` draws the static ranges, the preview's boxes, then `UnitsDraw` (which first writes the units' buffers when a pose made them dirty: once per frame, whatever the number of poses), models and shapes. The units' draws are on `R3D_LAYER_02`, every static draw on R3D's default `R3D_LAYER_01`; the camera sees both. A 3D snip's clip and `shadow off` apply as to the static draws.

**A pose** (`MS_SetMovablePose` → `UnitPose`): boxes (centre turned about the pivot and moved, rotation `q · rest`, `rotationDeg` from it with `YprOf`, axes from the quaternion, the world AABB from the corners), model instances (transform `R(q) · rest` with the translation turned and moved, bounds from the file's vertices like `ResolveModels`, colliders), lights (position, direction; a `clip` box turned only when `q` is a 90-degree step, else moved), barriers and shapes (`BarrierMake` / `ShapeMake` at the posed centre and rotation), entity transforms, `MS_Movable.bounds`. Every collider that moved is refitted in the collider BVH along its leaf-to-root path (`UnitRefit`, the parents and leaves recorded once in `UnitsRecords`), so queries right after a pose see it. `scene->bounds` and `ContentBounds` keep the rest pose (`UnitsRestContent`), so the regions of the shadow tiles, fog cache and AO volume never move. `UnitsStamp` gives the scene a new version (frame reuse) and stamps every static cache with it (tiles, camera-fitted cache, fog cache, AO volume, the editor's snip clip): none is drawn again for a pose. No allocation (the example counts them under LeakSanitizer's malloc hooks).

**Caches and shadows.** The units' boxes are left out of the AO volume (`AoSplat`) and their draws out of the fog cache's bake (its map's `cullMask = R3D_LAYER_01`). With units, every static shadow map (sun tiles, the camera-fitted map, point / spot maps) is drawn from the static casters only (`cullMask = R3D_LAYER_01`), as before: once, or when the eye's tile changes. A map a unit stands in (the units' current bounds: `R3D_ShadowMovers`, `UnitsReachSphere`) is sampled through an **overlay** (R3D patch 35, `R3D_PushLightShadowOver`): a copy of the static map's depth with the units' draws (`UNIT_LAYER`) on top, drawn again only when a unit there moved (the bounds before and after), the static map was drawn, or it was last drawn over another tile (`R3D_PushSunShadows`, `LightPushUnits`); else sampled as it is. The sun's overlay is redrawn only in the light-space rectangle the moved units cover (`R3D_PushLightShadowOverRect`: a scissored copy and draw, and only those min/max tiles); a point / spot overlay is redrawn whole (a cube's six faces would need six rectangles; its layers are small). A light that moves with its own unit (a door group's lamp) skips the overlay: its map is drawn again anyway, so it is drawn once from every caster (`cullMask = R3D_LAYER_ALL`), the units in its range as they stand included (`Units.lightBaseUnits`); while that light stands, its map is sampled as it is as long as no unit in its range moves, and when one does, the map is drawn from the static casters again and the overlay takes over (a unit that leaves its range: drawn from the static casters again). So a pose never draws a static cache, and a unit that stands still costs nothing. Overlay maps are loaded when a unit first reaches a map: one directional layer for the sun (`MS_Private.sun.overlay`, kept until `MS_Unload`), a cube or spot layer of the static map's size per light (`Units.lightOverlay`, freed with the load's GPU state). A map no unit reaches is pushed exactly as before: no overlay, pass or memory for a map without units. Overlay draws count as `MS_CacheStats.movableShadowDraws`; a unit's own light's static map is drawn again where it moved (also counted there); `movableLightDraws` counts those of both for point / spot lights alone. **Lights out of view:** the light loop of `MS_PushLights` doesn't push a shadowed point / spot light at all when its sphere (position, range) is outside `R3D_GetFrustum()` and its map is stale only because a unit moved (its own: `Units.lightMoved`; another one in its range: `UnitsHitSphere`). It lights no pixel then. The reason stays for its next push in view: `lightMoved` keeps its flag and `lightShadowDrawn` stays false for a lamp that moved, `Units.lightMissed` remembers a move in the range (`UnitsMovedClear` forgets the moves themselves every frame) and is `LightPushUnits`' `hit` then; `shadowFrame` isn't set, so `DrawLate` submits nothing for it. A map stale for another reason (`lightShadowDrawn` false after a load, an edit or streaming) is pushed out of view as before. A probe's picture (`capturing`) is drawn without the units, so its push never uses up a move: the flags stay for the next frame of the camera. A map that holds units and missed a move isn't handed to another scene as drawn (`LightMapKeeps`: live edits, variation sets). Without `MS_PATCHED_R3D` the maps a moved unit reaches are drawn again in full. `MS_MakeGroupMovable` sets the AO volume and the fog cache to be baked again (whole) by the next frame.

**Live edits and reloads.** A new `SceneData` starts without groups' units; the units of `movable` lines are made again at rest. A live edit after units left the static draws (`old->boxOut`) keeps none of the old box draws (no reused instanced buffer, merged mesh or copied hidden faces: they lack the units' boxes, which may be static again).

## Levels of the merged box meshes (region "Levels of the merged box meshes")

With `MS_RenderSettings.lodPixels` > 0 (R3D patch 30) the merged materials' boxes are drawn from coarser levels far from the camera; nothing else changes with distance.

- **Levels.** Level 0: the box ranges (per material and 32 m cell; where a material has at most 1024 boxes in 128 m, else in 64 m, one range for them all), meshes of the visible faces. Level 1 and 2: per material and 128 m / 512 m node. Level *L* leaves out a box whose second largest size is under `R3D_BOX_LEVEL_SIZE_1` (0.18 m) / `R3D_BOX_LEVEL_SIZE_2` (0.70 m), unless it touches others under that size (or leaves a gap under a quarter of it) and their union's second largest size reaches it (`R3D_KeepBoxClusters`: a wall of small voxels stays). Hidden faces are searched again per level with the dropped boxes out of the occluders. A box hiding a face of a box outside its level 1 node is kept at every level. Boxes wider than a cell, instanced materials, models and shapes have no levels.
- **Faces as instances** (levels 1 and 2). A level has no meshes: per visible face one instance of one face of the unit cube (the box's centre and size, 24 B; a painted material's boxes 16 B more), sorted by material, face direction and node, in one buffer per level; a turned box is one whole cube with its rotation in a second buffer. A run of faces is one instanced draw of the cube's 6 indices of that direction (`R3D_ForBoxLevelRuns`); directions the eye is behind for the whole node are left out. Against level 0 meshes (168 B a face) the levels are 7 times smaller.
- **Data** (`SceneData.lod`, a `BoxLevels`, beside `boxRanges`): `nodes` (level 2 first, then level 1 with `parent`; bounds), `meshes` (material, node, its instances' places), the instance buffers, and what streaming builds level 0 from. Built by `LodBuild` at the upload (with the upload's grid of occluders), or at the first draw that wants levels after an edit; freed by `LodFree` whenever the boxes change (`DrawOutKeep`, `LiveRetire`), so no stale level is drawn. A variation set with the same boxes, faces and face layouts shares the first set's (`LodShare`, `refs`).
- **Selection** (`MS_PushLights`: `LodCamera`; `MS_DrawGeometry`: `LodSelect`): level *L* from the distance `size_L × render height / (2 tan(fovy / 2) × lodPixels)` between the eye and the node's bounds, with 10 % hysteresis (`R3D_BOX_LEVEL_HYSTERESIS`). The editor draws level 0 while a draw filter, a 3D snip clip or a transform preview is active.
- **Shadows.** A frame that draws any shadow map also submits the level 0 ranges behind the levels as shadow-only draws, and the levels then cast nothing: a cached shadow map doesn't depend on the selection.
- **The picture.** A level's faces are drawn direction by direction, not box by box as a mesh is: where two faces meet at the same depth (the edges of voxel steps) the other one can show, a pixel-wide difference.
- A load logs one line (`R3D: Box mesh levels: ...`: nodes, meshes, faces, turned boxes, MB, dropped boxes, ms).

## Draws behind large boxes (region "Draws behind large boxes")

With `MS_RenderSettings.occlusion` (on by default, in every quality preset) a static draw that stands completely behind the map's large boxes isn't drawn for the camera. No pixel changes, nothing is written in the map, and shadows, levels and streaming stay as they are. How the cover is computed: [occlusion.md](../../submodules/mr3d/docs/occlusion.md).

- **Occluders** (`OcclusionLists`, once per `scene->version` and `SceneData`): merged boxes whose material draws every pixel (`MatDef.solid`: no `discard` or `ALPHA` in its shader, alpha 255, no billboard; an albedo texture only when every texel has alpha 1, `TexEntry.solid`, looked up while the image is decoded), not turned, the largest side at least 1 m², the second largest size at least `R3D_BOX_LEVEL_SIZE_2`, so no level leaves one out.
- **Each frame** (`OcclusionBegin` in `MS_DrawGeometry`): up to `R3D_OCCLUDER_MAX` (256) occluders in view, those that cover the most, go into a buffer of 256 x 128 pixels with the faces that are drawn in every level (`R3D_BeginBoxOccluders`). A box a unit took over (`boxOut`) or `only` / `except` left out (`boxGone`) is no occluder. Any choice of occluders is correct, so it keeps the last frame's and looks through one eighth of the candidates again (blocks of 64 neighbours, passed over together when they are out of view); after a jump of the camera, or for a new `scene->version`, through all of them.
- **Only where it pays** (`R3D_RateBoxOccluders`): a frame that hid fewer than 200 draws, plus one for every 8 asked about, is followed by 15 frames without the test. An open place or a small map so pays a sixteenth of it, and a view that comes to hide a lot gains at most 15 frames later. `MS_ViewDrawCost` always tests: it says what stands behind the boxes, also where the frames leave the test out.
- **Asked** in `R3D_IsDrawSeen`: box ranges, level runs, model ranges and shapes, by their bounds. `R3D_DRAW_SEEN` and `R3D_DRAW_LATE` get the same answer, so a hidden draw is queued by R3D_End when a shadow map needs it. A hidden model range still updates the distance its level is chosen at. Draws whose vertices can leave their bounds (a shader that reads `POSITION`, billboards) are always drawn, and so are movable units.
- **Off** in a probe's picture, while the draw filter, a 3D snip clip or a transform preview is on, for a program that draws without `MS_PushLights` or began the frame with another camera (`R3D_GetCameraOcclusionView` compares the camera with R3D's frustum), and without `MS_PATCHED_R3D`.
- `MS_ViewDrawCost` counts `hiddenDraws` and `hiddenTriangles` of the draws it counts with levels.

## Streaming of level 0 (region "Streaming of level 0")

With `MS_RenderSettings.streaming` (on by default) the level 0 meshes the levels cover (`DrawRange.streamed`) are not built at the load. Levels 1 and 2 are always resident.

- **Unit.** A level 1 node: all its ranges. Until all of a node's meshes are there its level 1 is drawn, and casts into the shadow maps in their place (every face): never a hole.
- **Radius.** Meshes are built within 1.25 × the distance from which level 1 is drawn, with sun shadows at least within the shadow range, and released beyond 1.5 ×. Level 0 off distance (`lodPixels` 0): everything.
- **Budget.** `streamBudgetMB` > 0 caps the streamed meshes: the nearest nodes that fit are kept, the radius shrinks down to level 1's distance, and below it level 1 is drawn closer than it should be (logged once). 0: by distance only.
- **Time.** 1 ms a frame (`STREAM_MS`), at least one mesh, nearest first and ahead of the camera before behind; what casts into the sun's first cascade is built whatever it takes. Released meshes go through the retired list (`LiveRetire`). A point or spot light whose reach gains level 0 after its shadow was drawn is drawn again, at most 2 a frame.
- **All at once.** The first frame after a load, a variation switch and `MS_StreamSettle` (the editor's `--shot` and a standing bench view) build all that is wanted.
- **Editing.** Live edits, the transform preview, making a group movable, the draw filter and the 3D snip clip call `StreamAll` first: everything resident, in the ranges, until the next load. A map with `movable` lines builds its meshes at the load.
- **Counters.** `MS_GetStreamStats`; one log line at the first frame (`streaming on: level 0 ...`); the bench report's `Streaming` line. `generation` changes with what is resident (the editor's frame reuse keys on it and keeps drawing while `pending` > 0).
- A far sun map drawn while a node isn't resident has that node's level 1 casters: its shadows can differ by a few pixels from the fully resident picture.

## Texture streaming (region "Texture streaming")

With `MS_RenderSettings.textureStreaming` (off by default) the textures from the map's pack have only the levels that can be seen from where the camera is. Rules, loader and limits: [texture_stream.md](../../submodules/mr3d/docs/texture_stream.md).

## Variations (region "Variations", ResolveVariation; [variations.md](../variations.md))

**Statements** (editor builds parse them; [map-format.md](../map-format.md) §2.12 is the short reference, [variations.md](../variations.md) §1 the rules):

| Statement | Parsed by | Stored in `SceneData.var` (`VarData`) |
|---|---|---|
| `variation <n> "<name>" [parent "<p>"]` (main file) | `ParseVariation` | `vars[n]` (`MS_Variation`: name, parent, line); `vars[0]` the map as written (`base` unless named); `count` 0 for a map without variations. Gaps are refused after the last line (`VarFinishParse`) |
| `in "<v>" env <key> <value…>` (main file) | `ParseInEnv`: the value read by `ParseEnv` into the map's environment, taken out, the environment put back | `env[]` (`VarEnv`: the key, its type, the value's bytes or a path) |
| `in "<v>" material "<m>" <keys…>` | `ParseInMaterial`: checked on a copy of the material now; kept as tokens (`Parser.inMat`) and applied once every line is read (`VarResolveMaterials`: the map's material with the chain's keys, parents first) | `materials[]` (`VarMaterial`: the whole record per variation and material, sorted) |
| `in "<v>" [group "<g>"] swap "<a>" "<b>"` | `ParseInSwap`; after every line is read `VarMaterialOrder` (also run by the compiled reader) refuses a material a swap, a group `material` key or a variant gives a box, shape or model line in any variation when it is defined after that line in parse order (`ParseBefore`: an imported file's lines stand at its import line, `MapSrc.importFile` / `importLine`) | `swaps[]` (`VarSwap`; group NULL map-wide) |
| `in "<v>" group "<g>" shadow on\|off` / `material "<m>"` | `ParseInGroupKey` | `groupKeys[]` (`VarGroupKey`: one per variation and group, `set` bits) |
| `only` / `except "<v>"…` (prefix of an object or `fogzone` line) | `TakePresence` (out of the tokens before the line is read; the statement key hashes the line as written) | `presence[]` (`VarPresence`: statement or fog zone, kind, its list in `list[]`; sorted after the last line) |
| `variant "<v>"…` (end of an object line) | `ParseVariants`: per variation it names (in number order) the line rebuilt with the variants of the variation's chain (`VarSpecs`, `VarSplitLine`, `VarBuildLine`) and parsed again by `ParseObject` (the line's own code); the records it appended moved out (`VarTakeRecords`); the same object counts per kind as the line, or an error | `stmts[]` (`VarStmt`: variation, statement, a range per kind of `boxes` / `models` / `lights` / `shapes` / `barriers` / `pivots`, the `VK_*` keys set); a variant model's `collide box` boxes and slots stay in the map's `localColliders` / `modelSlots` |
| `material "<m>"` on `box` / `block` / `stairs` / `waffle` / `shape` | `TakeMaterialKey` (in `ParseObject`) | the objects' `MS_Ref.material` |

`ParseObject` is the old tail of `ParseStatement` (pivot keys, the line's material key, the primitive's parser, the pivot defs), shared by a line and its variants. A line without `only`, `except` or `variant` takes the path it took before (`VarWords`). `variation` and `in` lines go into `lookHash` (`HashLook`).

**Resolving** (`ResolveVariation(d, v)`, at the start of `FinishLoad`, and in `MS_EditSetText` before `FinishParse`; only for a map with variations): from the map as written (a parse or a compiled read) the records of variation *v*: what differs per statement and variation is noted first (`VarComputeVaries` → `d->stmtVaries`, `MS_EntityVaries`); the chain's `in … env` values (parents first, `VarEnvApply`); each material's `VarMaterial` of the nearest variation of the chain; each varied statement's records (`VarStmtOf`: the nearest variation of the chain with a `VarStmt`), the turned boxes' records made again in box order; the presence per object (`d->boxGone` …, NULL for a kind without a left-out object); the group keys (unless the line's variants set the key) and swaps (`VarGroupKeysOf`, `VarSwapOf`) on every object (a line's copies share their slots: swapped once); the models' `collide box` boxes again in model order (none for a left-out model) and `modelColliderCount`; the pivots of the varied lines; the fog zones left out dropped. Every index stays (an object left out keeps its slot). Lines resolve by statement, so a later mix (per group or entity) can pick a statement's own variation where this picks *v*.

**What a left-out object is** (`Gone`): in no bounds (`FinishGeometry`, `ContentBounds`, group and unit bounds in `BuildPivots`), no collider in the BVH (`ColliderGone`; a model left out has none: `ResolveModels`), no draw (`BoxCellItems`, `BuildModelGroups`, `BuildShapeGroups`: draw index −1, `UnitsGpu`, `DrawIndexBuild`), no hidden-face occluder (`R3D_BuildFaceGrid`), no AO splat, no light pushed or shadow map loaded (`MS_PushLights`, `UploadGpu`, `OmniShadowSizes`), no ray hit (`MS_Raycast`), no triangles (`MS_BoxTriangles`). `d->entityPresent` (published as `MS_Scene.entityPresent`) after `BuildEntities` (`VarEntityPresence`).

**Load and reload:** `MS_LoadOptions.variation` (`VarPick`): a first load fails on a variation the map doesn't have; a reload (`MS_Reload`, `MS_Poll`) and a live edit keep the scene's variation and its group and entity choices (`MS_Private.assign`), falling back to 0 / dropping a choice with a log line when the map lost it. A live edit of a map with variations (before or after) is uploaded in full. One log line per load: `variation <n> "<name>" of <count>: its records made in <ms>`.

**API** (header, "Variations"): `MS_VariationCount`, `MS_VariationName`, `MS_FindVariation`, `MS_SetVariation` / `MS_GetVariation`, `MS_SetGroupVariation` / `MS_GetGroupVariation`, `MS_SetEntityVariation(s)` / `MS_GetEntityVariation`, `MS_EntityVariation` (entity → group → map), `MS_EntityPresent`, `MS_EntityVaries`, `MS_BuildVariation`, `MS_GetVariationStats` (below: *Sets and switching*). Editor builds: `MS_DumpVariations` (the dumps' variation data); `MS_EntityPresenceKind`, `MS_EntityVariantText`, `MS_GroupVariantText` (the editor's overlay label and groups panel: words for what a line's variants and a group's `in "<v>" group` lines set, appended to a caller's growing heap string; one `#ifdef MONOLITH_EDITOR` block at the end of the region "Public API: variations").

**Compiled maps:** sections 25–39 ([compiled-map.md](../compiled-map.md)); the reader reads the variants' records with the map's own section readers (`VarSwapRecords` swaps the arrays around them) and repeats the parser's checks.

### Sets and switching (region "Variations: sets")

**A set** is the scene of one assignment (`VarAssign`: the map's variation, and the groups' choices by name and the entities' by id; `MS_VARIATION_FOLLOW` is never stored, a following choice is removed). `VarBuild(s, a, base)` makes one: the map read again (a compiled map: its bytes, kept in `MS_Private.cmBytes` for a map with variations; a text map: the first set's texts, as `given` texts to `ParseScene`), `ResolveVariation(d, a)`, `FinishLoad` with `d->borrow` set to the first set (`VarSets.ref`: the model files and their picking data, `BorrowModelFiles`; the textures and shader files, `UseBorrowed`: entries copied, never freed by the borrower) and `d->base` set to the set it is built from; `FinishLoad` then leaves the GPU to `SetUpload`. A map with a paint layer has no `base`: its sets are built in full by `UploadGpu` (the paint pieces are per set). The groups made movable after the load are made movable in it (`MakeGroupUnit`).

**Per-object choices** (`ResolveVariation` with an assignment that has group or entity choices, `VarObjectChoices`): each object's variation is its entity's choice, else its group's (by name), else the map's; object *k* of a statement takes record `first + k` of the `VarStmt` of its own variation, and its presence, group keys and swaps are those of its variation. A model line's copies in different variations get their own copies of the line's slots. A material that differs between an object's variation *w* and the map's (another `VarMaterial`) becomes a **mix material** `"<name> (<w>)"` (`VarMixMaterial`: the material as it is in *w*), sorted by name and placed where the map's first `variation` line stands (after the materials defined above it; the others move up), every material reference remapped — where the flattened mix text defines them ([code/flatten.md](flatten.md)).

**Built from another set** (`SetUpload`, the live-edit path of region "Building from a built scene"): every piece whose input is the same is the base's object, marked shared in the new set and never freed by it:

| Piece | Shared when | Flag |
|---|---|---|
| GPU material (with its shader alias) | the same values before the upload (`matSrc`, `SaveMatSrc`), files, shader, uniforms, samplers and keys (`MatGpuSame`), matched by name (`MatIndexOf`); an alias only under the same material index (it carries the draw order) | `matShared[m]` |
| face layout cubes | the same layouts in the same order (`SetFaceCubes`: the array copied, meshes and data shared) | `faceCubesShared` |
| merged box mesh (one material, one cell) | the base's range of the first box's partner holds the partners of its boxes in the same order with the same hidden faces, none taken out by the base's units (`UploadBoxesLive`, set mode) | `DrawRange.shared` |
| instanced box buffer | the base's boxes of one material, the same order, none in the base's units | `instShared[m]` |
| unit buffer | always | `unitShared` |
| model / shape group buffer | the same instances (partners) in the same slots of one of the base's groups, none in the base's units, neither painted (`ModelGroupFromBase`, `ShapeGroupFromBase`) | `instShared` of the group |
| a shadowed light's map | the same light as far as its map goes (`LightSame` in set mode: position, direction, range, type, cut-offs, shadow keys, clip), the same cube size, and with KEPT no difference in its range | `lightShared[i]` |
| sky and ambient map | equal keys (`SkyKeysEqual`) with the base, else with the first set (`UploadSky`) | `skyBorrowed` |
| colliders and BVH | the same published colliders, order and nodes, neither set with movable units | `collidersShared` |
| sun shadow maps (KEPT) | the same sun (`SunKeysSame`: direction, shadow keys, home, fog region) and no difference at all (`diffCount` 0); a mix always shares its base's | `cacheShared` (one `SetCache`) |

Objects are matched by content (`LiveMatchAll`). Boxes match by draw class while a set is built (`matKey` = `MatSwapKey`; `BoxSame` → `MatSwapSame`: the same draw kind, face layout, opacity, cut-out, cull, billboard, shadow flag and shader), so **a swap between two such materials re-points the range** (the new range's material, the base's mesh); models and shapes match by the base's material of the same name (`matFrom`, `LiveMatOf` / `LiveMatEq`; -2: none there). **The differences** (`d->diff`, boxes first: `diffBoxes`; `diffAll` when unknown): the boxes, models and shapes without a partner on either side (those drawn), the matched ones whose material casts another shadow (`MatShadowSame`), boxes whose hidden faces changed; `sunDiffers` when `SunKeysSame` fails. The transient match data (`matFrom`, `matKey`, `modelFrom`, `shapeFrom`) is freed at the end of `SetUpload`.

**Ownership is a tree**: a set takes pieces only from its base, which was built before it; `VarSetsFree` frees the sets latest first (`buildSeq`), the first set last. Freeing never reads another set, so freeing a base before a child (`MS_EditSetText` frees the shown set first) is safe too. **A set changes only pieces of its own:** before movable units take objects out of its static draws (`UnitsGpu` at its build, `MakeGroupUnit`), `SetOwnForUnits` gives it its own copies of the shared buffers those objects reach (`UnitPieces`: their instanced materials' buffers, their model and shape groups' buffers; named by GPU object in a `PieceSet`; `SetOwnPieces` builds them again as the upload did) and of its colliders (`SetOwnColliders`); a shared merged mesh stays shared until `DrawOutTake` replaces it. `MS_MakeGroupMovable` collects what the unit reaches in every built set, merged meshes too (their ranges and those of the merged boxes touching them: a set that owns one replaces it), and gives every set its own copies before any set makes it. `DrawOutTake` / `DrawOutKeep` / `DrawOutUndo` keep a shared mesh they replace (`R3D_BoxCut.shared`), `LiveRetire` skips shared meshes and face cubes. **Nothing a set replaces is freed before a frame:** the meshes `DrawOutKeep` replaces in a set of a map with variations (`SceneData.retireTo`, set for the first set before its load finishes and for every set built) and the own meshes of a freed mix (`VarFreeMix`) go to `MS_Private.retired` (`LiveRetire`, in every build now), freed by the next `MS_DrawGeometry`. Freed at once, the prebuild's and a mix's back-to-back builds filled, freed and filled the same vertex ranges with no frame between, and under GPU load NVIDIA sometimes drew a merged mesh of the next build empty (the group-mix ground of `tests/variations`, a few runs in a hundred with two other GPU programs running; that mesh was the copy a set made of a shared merged mesh right before its units were made, which is no longer made).

**Which base:** `VarSetOf(v)`: a nested variation from its parent's set (built first), a top-level one from the first set; a mix (`VarShow` with choices) from the set of the map's variation (built first). `VarPrebuild` builds them all at the load (one line per set: own and shared pieces, bytes; then the §4.5 line: `variations: 3 built in 380 ms, 340 MiB GPU and 0.05 MiB CPU of their own (winter: 7 of 11 meshes, 5 of 6 buffers, 2 of 2 shadow maps, sky, sun tiles; …)`).

**Runtime paint warm-up** (`RtWarmUp`, after `LogLoadTimes` when the scene loads with `runtimePaint` and has materials bound on first paint): every such material and own atlas is bound (`RtBindAll`), one `VarWarmFrame` is drawn, they are unbound again, the sun tiles it drew are forgotten and the frame state restored (`WarmKeep` / `WarmRestore`, shared with `VarWarmUp`), so a first mark compiles no shader variant (docs/painting.md §19.2).

**Shader warm-up** (`VarWarmUp`, after `VarPrebuild`): R3D compiles a shader variant when it first draws with it. `VarVariantKeys` lists what selects variants for a set (each used material's shader with its draw kind and blend, its shadow passes per shadowed light type, the light types, the environment's effects after `MS_ApplyEnvironment`); a set with a key no earlier set had is published and draws one frame into a 1 × 1 target from above its bounds with no level of detail (`VarWarmFrame`, auto exposure off for it). The shown set is published again, and the environment, frame state (the next frame is the load's first), fog-zone state and `MS_CacheStats` are restored.

**`MS_Private`:** `assign` (the choice shown), `vs` (`VarSets`: `sets[v]` per map variation, NULL until built; `mix`; `ref`, the first set; `seq`, the next `buildSeq`), `madeGroups` (groups made movable after the load, by name), `sunShadowBase` (the scene's own sun maps; `sunShadow` are the shown set's), `dirty` (the dirty regions), `ao.grid` (the occlusion volume's bytes, kept for a map with variations in every build).

**Showing a set** (`VarPublishSet`): `scene->version` moves on (the first-frame log is not repeated). KEPT: sets with the same `SetCache` share its maps and tile state; when the cache changes, the shown set's state is saved into its cache (`R3D_SaveSunState`; `last`: the set it was drawn for) and the new set's restored (`R3D_UseSunState`) (a set whose sun casts no shadow has no cache). `Publish`, then `VarSwitchCaches`: the differences between the two sets (`VarDiff`: the `diff` of every set on the way from one to the other through their bases; unknown → everything) go through `Restamp` — sun tiles and the camera-fitted map invalidated only where a difference reaches their square, light maps where it reaches their range, the fog cache kept unless it reaches it, the occlusion volume recomputed voxel by voxel near the box differences (`R3D_UpdateBoxOcclusion`). Restored tiles drawn for another set than the old one are checked against the differences from that set. A light map the old set has too takes the old set's drawn state; one of the new set's own keeps its own. A different sun (`SunKeysSame`) draws the fog cache and shared tiles again. Every unit's pose is carried over (`UnitPose`). A freed mix (`VarFreeMix`) makes a cache whose state was drawn for it forget it. `VarShow` after a change of the assignment: no choices → `sets[map]` (built now if missing: `MS_VARIATIONS_ON_SWITCH`), choices → a new mix set built from it, the old mix freed (unless it is the first set). Each change logs `monolith_scene: <what> in <ms> ms (prebuilt|built)` and counts in `MS_CacheStats`.

**Load, reload, live edit:** `LoadBytes` builds the first set with the kept assignment (`VarAssignKeep`), frees every old set (`VarSetsFree`), starts the list (`VarSetsStart`) and, with `MS_VARIATIONS_PREBUILD`, builds the others (`VarPrebuild`) and warms their shaders (`VarWarmUp`). `MS_EditSetText` builds the edited set in full with the assignment and drops every other set (built again at their next switch). `MS_Unload` frees every set.

**Stats** (`MS_GetVariationStats`, `VarSetBytes`: estimates from the records): built; merged meshes, instance buffers (instanced materials, model and shape groups), shadow maps (lights' and sun tiles), GPU materials — each own or shared (the flags above); `skyOwn`, `collidersOwn`; GPU bytes of its own pieces only (meshes, instance buffers, shadow maps, sky and ambient), CPU bytes (records, own colliders and BVH, entities, materials); build time.
