// monolith_scene -- load, draw, collide with and pick a monolith map package in any
// raylib + R3D program. C11; depends only on raylib (raymath, rlgl) and R3D.
//
// It reads a map's compiled form, <name>.mapb (monolith's docs/compiled-map.md). Compile with
// -DMS_PATCHED_R3D against monolith's patched R3D; without it only upstream R3D APIs are used.
// Scene contents are read-only for callers and MS_Unload frees everything the runtime owns; one
// scene can be drawn at a time per R3D context.
// Reference (overview, minimal use): monolith's docs/code/monolith_scene.md (in the monolith
// repository, not part of an export).
#ifdef MONOLITH_EDITOR
//
// Built with -DMONOLITH_EDITOR, the module also has the map text's parser (the format: that
// reference), the compiler, hot reload, the map's source lines and the package / environment
// writers (the sections marked "editor"). --export writes the module without them.
#endif
#ifndef MONOLITH_SCENE_H
#define MONOLITH_SCENE_H

#include <r3d/r3d.h>
#include <raylib.h>
#include <stdbool.h>
#include <stdio.h>

#define MS_FORMAT_VERSION       4       // the map format this runtime reads (the only one)

// No content limits: boxes, models, groups, materials, lights, viewpoints, dependencies,
// names and map lines live in heap arrays sized to the map. The remaining caps only stop
// runaway input (a `repeat` grid of 100 M boxes, a 1 GB file) with a clear error:
#define MS_MAX_OBJECTS          1000000 // boxes + model instances + lights a map may make (and
                                        // model collision boxes, counted separately)
#define MS_MAX_FILE_BYTES       (4 * 1024 * 1024)   // each map-text file (and a .gltf/.obj read for its
                                                    // references); no cap on a map's total
#define MS_PATH_MAX             1024    // longest path the loader builds (package root + relative path)
#define MS_MAX_COMPILED_BYTES   (256 * 1024 * 1024) // compiled map file (<name>.mapb)
#define MS_DEFAULT_EYE_HEIGHT   1.62f   // eye above the spawn's feet (for the viewpoint made from the spawn)

// ======================================================================================
// Scene contents (read-only for callers; valid until MS_Unload)
// ======================================================================================

typedef enum {
    MS_OBJ_NONE = 0, MS_OBJ_BOX, MS_OBJ_MODEL, MS_OBJ_LIGHT, MS_OBJ_BARRIER, MS_OBJ_SHAPE, MS_OBJ_FOG_BANK, MS_OBJ_PROBE
} MS_ObjKind;

// An object of the scene: a box (index into boxes[]), a model instance (into models[]), a light
// (into lights[]), a barrier (into barriers[]), a shape (into shapes[]), a fog bank (into fogBanks[]) or a
// reflection probe (into probes[]). MS_Raycast never returns lights, barriers, fog banks or probes.
typedef struct { MS_ObjKind kind; int index; } MS_ObjRef;

// Where an object came from in the map text
typedef struct {
    int line;               // 1-based source line in its file, 0 = not from a file
    int file;               // the map-text file holding that line: 0 = the main map file, else a
                            // file the main one imports (the compiled map lists them)
    int prim;               // index of the statement (map line) that generated it, -1 = none
    int group;              // index into groups[], -1 = no group
    int material;           // index into materials[] (boxes: the material; models: the override, -1 = own)
    int copy;               // which copy of the statement's `repeat` grid made it (0-based, first repeat
                            // outermost, counted from the line's first copy)
    int part;               // index among the objects that copy made (stairs steps, waffle pieces; else 0)
} MS_Ref;

// ======================================================================================
// Entities: every box, model instance, light, barrier, shape and fog bank, with its data attached as components
// ======================================================================================
// Entities are numbered 0..entityCount-1 in map order (one load; a reload renumbers them).
// What stays the same across loads is the MS_EntityId: the statement's key plus the object's
// index within that statement. The key is the line's `id N` when it has one (N, 1..2^31-1,
// bit 31 clear: stable while the line keeps its id), else an implicit key derived from the
// statement's text (bit 31 set: stable while that text, and the order of identical
// statements, stays the same; lines inserted, removed or moved elsewhere don't change it).
// Components are parallel arrays indexed by entity; new components are new arrays.

typedef struct {
    unsigned int stmt;      // `id N`, or an implicit key with bit 31 set
    int index;              // the object's index among the objects of its statement (map order)
} MS_EntityId;

#define MS_ENTITY_EXPLICIT(eid) (((eid).stmt & 0x80000000u) == 0)

typedef struct {
    Vector3 position;       // boxes, barriers: the centre; models: the position as written; lights: the position;
                            // fog banks: the middle of the floor
    Vector3 rotationDeg;    // models, fog banks, turned boxes and barriers: yaw, pitch, roll; other boxes and lights: 0
    Vector3 scale;          // boxes, barriers: the size (turned: along their own axes); models: the scale;
                            // fog banks: the size; lights: 1
} MS_Transform;

// A turned box (a `box` / `block` line with `rot`): the box before it turned, and its rotation
// about its centre. Its boxes[] entry (and colliders[] entry) is its world AABB.
typedef struct {
    Vector3 center;         // world
    Vector3 size;           // along its own axes (the extents as written)
    Vector3 rotationDeg;    // yaw, pitch, roll as written (R = Ry * Rx * Rz, about center)
    Vector3 axis[3];        // its own x, y, z axes in the world: the columns of R (unit)
} MS_TurnedBox;

// A `barrier` line: an invisible wall. It blocks the player exactly like a box of the same shape
// (MS_Collides, MS_FirstCollision, MS_ColliderTop / MS_ColliderBottom), but it is not drawn, casts
// no shadow and is in no draw range, cache or box list (boxes[]); MS_Raycast passes through it
// (MS_RaycastBarriers finds it) and scene->bounds leaves it out. Its collider is
// colliders[barrierColliderFirst + i]. Every barrier keeps its exact shape in `shape` (an
// axis-aligned one: rotation 0, the world's axes), so no lookup table is needed.
typedef struct {
    BoundingBox box;        // world AABB (a turned barrier: of its turned shape) = its colliders[] entry
    bool turned;            // written with a nonzero `rot`
    MS_TurnedBox shape;     // centre, size along its own axes, rotation as written, axes
    MS_Ref ref;             // line, file, statement, group, repeat copy (material: the `use` active there, unused; part 0)
} MS_Barrier;

// The kinds of a `shape` line (an untextured primitive; the mesh of each kind is generated by the
// runtime with fixed segment counts: monolith's docs/editor-tools.md 2.2)
typedef enum {
    MS_SHAPE_CUBE = 0, MS_SHAPE_SPHERE, MS_SHAPE_CYLINDER, MS_SHAPE_CONE, MS_SHAPE_CAPSULE, MS_SHAPE_PLANE,
    MS_SHAPE_KIND_COUNT
} MS_ShapeKind;

// A `shape <kind> cx y0 cz sx sy sz [rot y p r]` line: the kind drawn inside the box a `block` with the
// same numbers makes, turned with it. It is drawn with its material (the `use` active there), collides
// as its turned box (colliders[shapeColliderFirst + i]; a plane: 0.01 m thick below y0) and is hit by
// MS_Raycast through its triangles. Its paint regions are its parts (MS_ShapePartName).
typedef struct {
    MS_ShapeKind kind;
    BoundingBox box;        // world AABB of its turned box (= its colliders[] entry; a plane's: 0.01 m below it too)
    bool turned;            // written with a nonzero `rot`
    MS_TurnedBox shape;     // centre, size along its own axes, rotation as written, axes (always filled)
    MS_Ref ref;             // line, file, statement, group, material (the active `use`), repeat copy; part 0
} MS_Shape;

// "cube", "sphere", "cylinder", "cone", "capsule", "plane"; a kind outside the enum is a bug: an
// assert, NULL under NDEBUG
const char *MS_ShapeKindName(MS_ShapeKind kind);
// The paint regions of a kind: a cube's six faces (+x -x +y -y +z -z), a sphere's "surface", a
// cylinder's / capsule's "side" "top" "bottom", a cone's "side" "bottom", a plane's "top" "bottom"
int MS_ShapePartCount(MS_ShapeKind kind);
// NULL for a part the kind doesn't have; a kind outside the enum is a bug (as MS_ShapeKindName)
const char *MS_ShapePartName(MS_ShapeKind kind, int part);

typedef struct {
    int line, file, prim;   // map line, its map-text file and the statement index (= MS_Ref)
    int copy, part;         // `repeat` copy and the object within it (= MS_Ref)
} MS_Source;

// ======================================================================================
// Pivots, groups and movable units (monolith's docs/movable-objects.md)
// ======================================================================================
// Every object and every group has a pivot: the point it turns about. A line or a group
// statement may write one (`pivot x y z`, a world point, or `pivot edge -x -z` ..., a point of the
// object's own box that follows it when it is resized, moved or turned); without one it has the
// default: a box's, shape's or barrier's centre, a model's position as written, a light's
// position, the middle of a fog bank's floor, a stairs / waffle copy's bounds centre, a group's bounds centre.

// How a pivot is given. MS_PIVOT_DEFAULT: not written (the default point). MS_PIVOT_POINT:
// `pivot x y z`. The others name a point of the object's own box (a group's: of its bounds, on the
// world axes) by the signs of MS_Pivot.sign: center (0 0 0), face (one axis), edge (two), corner (three).
typedef enum {
    MS_PIVOT_DEFAULT = 0, MS_PIVOT_POINT, MS_PIVOT_CENTER, MS_PIVOT_FACE, MS_PIVOT_EDGE, MS_PIVOT_CORNER,
    MS_PIVOT_FORM_COUNT
} MS_PivotForm;

typedef struct {
    Vector3 point;          // the world point at rest (resolved at load and after each edit)
    bool written;           // the map writes it (form != MS_PIVOT_DEFAULT)
    unsigned char form;     // MS_PivotForm
    signed char sign[3];    // relative forms: -1, 0 or +1 along the object's own x, y, z (a group's:
                            // the world's), e.g. `edge -x -z` = { -1, 0, -1 }; 0 0 0 otherwise
} MS_Pivot;

// "default", "point", "center", "face", "edge", "corner"; a form outside the enum is a bug: an
// assert, NULL under NDEBUG
const char *MS_PivotFormName(MS_PivotForm form);

// A group: every `group "<name>"` statement with that name, in any file, is one group (the
// statements are scene->groups[], MS_Ref.group; scene->groupRecordOf[] maps them here). Its id is the
// `id n` written on one of its statements (0 = none; ids share one number space with line ids, so an
// id names exactly one line or group); its pivot the one written on one of them, else the centre of
// its bounds.
typedef struct {
    const char *name;
    int id;                 // `id n group "<name>"`, 0 = none
    MS_Pivot pivot;         // written (sign: world axes of `bounds`) or the default (bounds centre)
    BoundingBox bounds;     // its objects at rest (boxes, shapes, models, barriers; its lights'
                            // positions and fog banks only when it has nothing else)
    int entityFirst, entityCount;   // its entities: groupEntityList[entityFirst ..], map order
    int line, file;         // its first `group` statement
} MS_Group;

// A movable unit: objects that game code moves and turns as one, relative to where the map places
// them, about the unit's pivot (MS_SetMovablePose). Made at load for each copy of a `movable` line,
// and for a group when it is first turned (MS_MakeGroupMovable). Its objects leave the static draws
// and caches and cast their shadows dynamically (docs/movable-objects.md).
typedef struct {
    int group;              // the group it moves (index into groupRecords), -1 = a `movable` line's copy
    int entityFirst, entityCount;   // its entities: movableEntityList[entityFirst ..], map order
    Vector3 pivot;          // world, at rest
    BoundingBox restBounds; // its objects at rest (as MS_Group.bounds)
    BoundingBox bounds;     // at the current pose (a turned box's / model's world AABB)
    Quaternion rotation;    // the current pose: turned by rotation about pivot, then moved by
    Vector3 translation;    //   translation (identity and 0 0 0 at rest)
} MS_Movable;

// Strings in scene contents (names, paths) are heap strings owned by the scene
typedef struct {
    const char *name;
    int line;               // first map line that defines it, 0 = built-in
    int file;               // the map-text file of that line (MS_Ref.file)
    R3D_Material material;  // ready to draw (shader, textures loaded)
    const char *shader;     // package-relative shader path, NULL = none
    float drawDistance;     // m (`draw_distance`, obsolete: nothing is hidden by distance; parsed and
                            // written back as before): 0 = not set, < 0 = `off`
    bool noCollide;         // `collide off`: its boxes don't block (MS_Collides / MS_FirstCollision skip
                            // them); they stay in boxes[] and colliders[], are drawn, picked and cast shadows
    bool noShadow;          // `shadow off`: its boxes cast no shadow (the sun's, nor any light's); they still
                            // receive shadows, are drawn, picked and collide as usual. Models use their own `shadow`
} MS_Material;

// A model file (glTF/GLB, OBJ, FBX, DAE through R3D's importer), loaded once per map load
typedef struct {
    const char *path;           // package-relative
    R3D_Model model;            // GPU loads only (zero in noGpu scenes); its meshCount and materialCount
                                // are the file's mesh and material (slot) counts, so 0 in noGpu scenes
    bool loaded;                // false in noGpu scenes: the file was not read, bounds are a zero box
    BoundingBox bounds;         // model space (R3D's aabb: node transforms applied, no unit scale)
    int triangleCount;          // summed over the meshes (R3D doesn't store it), 0 in noGpu scenes
    int line;                   // first map line that uses it
    int file;                   // the map-text file of that line (MS_Ref.file)
} MS_ModelFile;

typedef enum { MS_ORIGIN_MODEL = 0, MS_ORIGIN_BOTTOM, MS_ORIGIN_CENTER } MS_ModelOrigin;
typedef enum { MS_COLLIDE_AABB = 0, MS_COLLIDE_NONE, MS_COLLIDE_BOXES } MS_ModelCollide;

// `material.N "name"`: slot N of the model's materials is drawn with materials[material]
typedef struct { int slot, material; } MS_SlotMaterial;

typedef struct {
    int file;                   // index into modelFiles[]
    Vector3 position;           // as written (after repeat), before `origin` adjustment
    Vector3 rotationDeg;        // yaw, pitch, roll (R = Ry * Rx * Rz: roll first, then pitch, then yaw)
    Vector3 scale;
    MS_ModelOrigin origin;
    Matrix transform;           // model -> world: scale, rotate, translate (includes the origin shift)
    Quaternion rotation;        // the rotation of transform
    Vector3 translation;        // the translation of transform (= position + origin shift)
    BoundingBox bounds;         // world AABB of the transformed vertices (noGpu: of the file's bounds)
    MS_ModelCollide collide;
    int colliderFirst, colliderCount;   // range in colliders[] (0 count = collide none)
    int slotFirst, slotCount;   // range in modelSlots[] (material.N overrides)
    bool castShadow;
    MS_Ref ref;                 // ref.material: `material "x"`, else the active `use`; -1 = the model's own
} MS_ModelInstance;

typedef struct {
    R3D_Light light;            // type, position/direction, colour, energy, range, ...
    bool shadow;
    MS_Ref ref;
    bool clip;                  // `clip x0 y0 z0 x1 y1 z1`: the light only reaches points in clipBox
    BoundingBox clipBox;        //   (world space; needs the patched R3D, ignored with upstream R3D)
    float depthBias, slopeBias; // `depthBias` / `slopeBias`: the shadow map's biases (R3D_ShadowMap's units:
                                //   metres for a point light); < 0 = R3D's default for the light type
} MS_LightDef;

typedef struct {
    const char *name;
    Vector3 eye, target;
} MS_Viewpoint;

#ifdef MONOLITH_EDITOR
// A `note` line (docs/map-format.md 2.13): text for whoever edits the map, at a world point. Only an
// editor build reads them: a compiled map doesn't store them and the game build has no parser.
// Notes are no objects and no entities (no collider, bounds, raycast or entity id)
typedef struct {
    const char *text;           // as written: one line, UTF-8, never empty, no '"'
    Vector3 point;              // world space, as written
    int size;                   // `size` (label text size in px), 0 = not written (the editor's default)
    Color color;                // `color R G B` (alpha 255), alpha 0 = not written (the editor's default)
    int id;                     // the line's `id`, 0 = none
    int group;                  // the enclosing group (MS_Scene.groups index), -1 = none
    int file, line;             // its map-text file (MS_MapFileAt index) and line
} MS_Note;
#endif

// A `fogzone` line: while the camera is inside `box`, the distance fog (and, with the sun keys, the
// sun's colour and energy) takes the zone's values; over `fade` metres outside it they blend back to
// the map's (smoothstep of the camera's distance to the box). Zones apply in map order, each blending
// from the result of the ones before it. Applied by MS_PushLights every frame; a map without zones
// never touches the fog or the sun there.
#define MS_FOGZONE_DENSITY   1u     // MS_FogZone.set: which values the line gives
#define MS_FOGZONE_COLOR     2u
#define MS_FOGZONE_START     4u
#define MS_FOGZONE_END       8u
#define MS_FOGZONE_SKYAFFECT 16u
#define MS_FOGZONE_SUNCOLOR  32u
#define MS_FOGZONE_SUNENERGY 64u
typedef struct {
    BoundingBox box;            // world space
    float fade;                 // m; 0 = a hard switch at the box's faces
    unsigned int set;           // MS_FOGZONE_* bits
    float density, start, end, skyAffect;
    Color color;                // sRGB, as `env fog.color`
    Color sunColor;             // sRGB, as `env sun.color`
    float sunEnergy;            // as `env sun.energy`
} MS_FogZone;

// A `fogbank` line: a soft patch of mist with a place and a size (docs/fog-banks.md). Its footprint is an
// ellipse of size.x x size.z around `position`, the middle of its floor; it is densest at the floor and
// fades to nothing before its border. Drawn by MS_PushLights and R3D_End with the patched R3D only.
typedef struct {
    Vector3 position;
    Vector3 size;               // m, each above 0
    Vector3 rotationDeg;        // yaw, pitch, roll about `position`
    Color color;                // sRGB: what the mist scatters
    float density;              // extinction in its thickest part, 1/m
    float softness;             // share of the radius its edge fades over, 0..1
    float noise, noiseSize;     // how far patches are eaten out of it, 0..1; their size, m
    Vector3 drift;              // m/s, how fast the patches move through it
    MS_Ref ref;
} MS_FogBank;

// A `probe` line: a reflection probe (docs/reflection-probes.md). Surfaces in its box take from a picture,
// taken once from its eye, the reflections that the screen can't give. With the patched R3D only.
typedef struct {
    Vector3 position;           // the middle of the box's floor
    Vector3 size;               // m, each above 0
    Vector3 rotationDeg;        // yaw, pitch, roll about `position`
    Vector3 eye;                // where the picture is taken, from `position` along the box's own axes
    float fade;                 // m outside the box over which it fades out
    MS_Ref ref;
} MS_Probe;

// The sun: the one directional light with the static shadow tiles
typedef struct {
    bool enabled, shadow;
    R3D_Light light;            // light.direction = direction the light travels; light.range = shadow distance
    float softness, depthBias, slopeBias;
    int shadowSize;             // px (env shadow.size, or MS_LoadOptions.shadowSizeOverride)
    int shadowCascades;         // 1..4 (env shadow.cascades or MS_LoadOptions.shadowCascadesOverride, read at R3D
                                // init like shadowSize); 1 = one shadow map
    int shadowTaps;             // 8, 16 or 32: PCF taps of a cascade whose edge is wide (MS_LoadOptions.shadowTaps)
} MS_Sun;

// A variation of the map (`variation <n> "<name>"`; monolith's docs/variations.md): another look of
// the same level, chosen at load (MS_LoadOptions.variation) and switched at run time (MS_SetVariation).
// Variation 0 is the map as written. Variations nest: a variation declared with `parent "<p>"` is its
// parent plus its own changes (its own win). The counts say what the map changes in it itself (not
// what it takes from its parent).
typedef struct {
    const char *name;           // "base" for an unnamed variation 0; unique in the map
    int parent;                 // the variation it is declared in: 0 for a top-level one, -1 for 0 itself;
                                // always lower than its own number
    int line, file;             // its `variation` line (0 0 for an unnamed variation 0)
    int envKeys, materialKeys;  // `in "<v>" env` lines, `in "<v>" material` keys
    int swaps, groupKeys;       // `in "<v>" swap` lines (map-wide and per group), `in "<v>" group` keys
    int variants;               // object lines with a `variant "<v>"`
    int onlyLines, exceptLines; // lines present only in it / absent from it
} MS_Variation;

typedef struct MS_Private MS_Private;

typedef struct {
    int formatVersion;              // MS_FORMAT_VERSION (the only map format a scene loads from)
    const char *path;               // the map file
    const char *root;               // package root (folder of the map file), trailing '/'
    unsigned int version;           // 1 after MS_Load, + 1 by MS_Upload (the runtime's caches key on it)
#ifdef MONOLITH_EDITOR
    // editor: version is +1 on every successful reload, live edit (MS_EditSetText) and preview
    // step (MS_EditPreviewSet); loadVersion only on a load or reload from disk
    unsigned int loadVersion;
    const char *brief;              // root + "MAP.md" if it exists, else "" (never NULL)
    unsigned long long hash;        // the map text's hash: FNV-1a 64 of the map file's bytes; with
                                    // imports the combined hash of every map-text file (MS_MapFile)
    long mtime;                     // of the main map file
    const MS_Note *notes;           // the `note` lines in map order (none from a compiled map)
    int noteCount;
#endif

    const BoundingBox *boxes;       // axis-aligned boxes (a turned box: its world AABB)
    const MS_Ref *boxRefs;
    int boxCount;
    const MS_TurnedBox *turnedBoxes;    // the boxes with a rotation
    int turnedBoxCount;
    const int *boxTurned;           // per box: index into turnedBoxes[], -1 = axis-aligned; NULL when
                                    // turnedBoxCount == 0 (every box is then exactly boxes[i])

    const MS_ModelInstance *models;
    int modelCount;
    const MS_ModelFile *modelFiles;
    int modelFileCount;
    const MS_SlotMaterial *modelSlots;
    int modelSlotCount;

    const BoundingBox *colliders;   // boxes first (same indices as boxes[]), then model colliders, then
                                    // shapes (from shapeColliderFirst), then barriers (from
                                    // barrierColliderFirst); the boxes and shapes of a `collide off`
                                    // material (MS_Material.noCollide) are here too
    int colliderCount;

    const MS_Barrier *barriers;     // `barrier` lines (invisible walls), in map order
    int barrierCount;
    int barrierColliderFirst;       // colliders[barrierColliderFirst + i] is barrier i (= colliderCount -
                                    // barrierCount); a collider index c is a barrier when c >= it

    const MS_Shape *shapes;         // `shape` lines, in map order
    int shapeCount;
    int shapeColliderFirst;         // colliders[shapeColliderFirst + i] is shape i

    const MS_Material *materials;   // [0] = "default"
    int materialCount;

    const char *const *groups;      // group names, one per `group` statement (MS_Ref.group; a name may repeat)
    int groupCount;
    const MS_Group *groupRecords;   // the groups: one per name, in the order of their first statements
    int groupRecordCount;           //   (MS_FindGroup, MS_FindGroupById)
    const int *groupRecordOf;       // per `group` statement (groups[] index): its record
    const int *groupEntityList;     // MS_Group.entityFirst / entityCount index this

    const MS_LightDef *lights;
    int lightCount;
    MS_Sun sun;

    bool hasSpawn;
    Vector3 spawnFeet;
    float spawnYawDeg, spawnPitchDeg;
    const MS_Viewpoint *viewpoints;
    int viewpointCount;
    const MS_FogZone *fogZones;     // `fogzone` lines, in map order
    int fogZoneCount;
    const MS_FogBank *fogBanks;     // `fogbank` lines, in map order
    int fogBankCount;
    const MS_Probe *probes;         // `probe` lines, in map order
    int probeCount;

    BoundingBox bounds;             // everything drawn or lit (boxes, models, lights; not barriers, fog banks, probes)

    // Entities (see "Entities" above): components indexed by entity, in map order
    int entityCount;                // = boxCount + modelCount + lightCount + barrierCount + shapeCount +
                                    // fogBankCount + probeCount
    const MS_EntityId *entityIds;   // stable id
    const MS_ObjRef *entityObjects; // the box, model instance, light, barrier, shape, fog bank or probe it is
    const MS_Transform *entityTransforms;
    const MS_Source *entitySources;
    const int *entityModels;        // model file (index into modelFiles[]), -1 for the other kinds
    const int *boxEntities;         // object index -> entity, per kind
    const int *modelEntities;
    const int *lightEntities;
    const int *barrierEntities;
    const int *shapeEntities;
    const int *fogBankEntities;
    const int *probeEntities;
    const MS_Pivot *entityPivots;   // per entity: the pivot of its line's copy (written or the default)
    const int *entityMovables;      // per entity: the movable unit that moves it, -1 = none

    // Movable units (MS_Movable): those of `movable` lines (made at load), then those of groups in
    // the order they were made. The array may move when a group's unit is made (MS_MakeGroupMovable,
    // MS_SetGroupPose on a group without one): read these fields again after such a call.
    const MS_Movable *movables;
    int movableCount;
    const int *movableEntityList;   // MS_Movable.entityFirst / entityCount index this

    // Variations (MS_Variation; docs/variations.md): [0] the map as written, then each declared one
    // (variationCount 1 for a map without them). A switch publishes another variation's objects: the
    // object records, materials, colliders (their count and indices may differ), lights, fog zones,
    // bounds and entity transforms above are those of what is shown; entity, box, model, light,
    // shape, barrier and fog bank indices and modelFiles[] stay the same in every variation. Read the fields
    // again after a switch.
    const MS_Variation *variations;
    int variationCount;
    const bool *entityPresent;      // per entity: false while `only` / `except` leaves it out (no draw,
                                    // shadow, collider or raycast hit; its records stay readable);
                                    // NULL when every entity is present

    MS_Private *priv;              // GPU resources, caches, parsed data
} MS_Scene;

// ======================================================================================
// Errors
// ======================================================================================
// A function that can fail says so by its return value (NULL, false, MS_RELOAD_FAILED) and
// leaves the reason in the last error: "file: message", or "file:line: message" when a map
// line is to blame. A message has no length limit: one that quotes a long path or lists many
// files is never cut.
//  - Each thread has its own last error.
//  - MS_Load sets it when it fails and clears it ("") when it succeeds.
#ifdef MONOLITH_EDITOR
//  - Editor builds: MS_Reload, MS_Compile, MS_EditSetText and MS_CheckModelReferences do the
//    same; MS_Poll sets it when a reload fails, clears it when one succeeds and leaves it alone
//    when it reloads nothing. The editor's own functions report through it too (MS_SetError)
//    and set it only when they fail.
#endif
//  - MS_MakeGroupMovable and MS_SetGroupPose set it when they refuse a group.
//  - No other runtime function changes it.
//  - The pointer MS_LastError returns stays valid until the next MS_* call on the same thread:
//    copy the text (MS_StrDup) to keep it longer.
//  - Out of memory while a message is built: the message is "out of memory" (a static
//    string), never NULL and never half a message.

// The calling thread's last error; "" when there is none (never NULL)
const char *MS_LastError(void);

// Frees the calling thread's last error (MS_LastError() is "" after it). Call it at exit, and
// in a thread of your own before it ends if it called the runtime, so the message's memory is
// returned.
void MS_ClearError(void);

// printf-style argument checks where the compiler has them (MinGW: the archetype its own stdio
// declares, so %zu is checked like snprintf's)
#if defined(__MINGW32__) && defined(__MINGW_PRINTF_FORMAT)
#define MS_PRINTF_LIKE(f, a) __attribute__((format(__MINGW_PRINTF_FORMAT, f, a)))
#elif defined(__GNUC__) || defined(__clang__)
#define MS_PRINTF_LIKE(f, a) __attribute__((format(printf, f, a)))
#else
#define MS_PRINTF_LIKE(f, a)
#endif

#ifdef MONOLITH_EDITOR
// Editor: sets the calling thread's last error to a printf-style message, or appends one to
// it, so the editor's own functions report failures the same way as the runtime's. The
// arguments may point into MS_LastError() (e.g. to prefix it). Both return false, so a
// failing function can `return MS_SetError(...)`.
bool MS_SetError(const char *fmt, ...) MS_PRINTF_LIKE(1, 2);
bool MS_AppendError(const char *fmt, ...) MS_PRINTF_LIKE(1, 2);
#endif

// ======================================================================================
// Loading
// ======================================================================================

// Which variations a load builds (docs/variations.md 4)
typedef enum {
    MS_VARIATIONS_PREBUILD = 0,     // every variation at load (with the shader variants it draws): a
                                    // switch of the map's variation only publishes the built one (the default)
    MS_VARIATIONS_ON_SWITCH,        // only the starting one; each other one at its first switch (or
                                    // MS_BuildVariation), then kept: for programs short of memory
} MS_VariationBuild;

// Whether each variation keeps its own shadow maps where they differ (docs/variations.md 4.2)
typedef enum {
    MS_VARIATION_CACHES_REDRAW = 0, // one set of maps, drawn again after a switch where the variation's
                                    // changes reach (the default; no memory per variation)
    MS_VARIATION_CACHES_KEPT,       // the sun's tiles and light maps a variation changes are its own:
                                    // a switch draws nothing (memory per variation: a different sun at
                                    // shadow.size 8192 is 256 MB)
} MS_VariationCaches;

typedef struct {
    bool noGpu;             // parse + geometry only, no R3D calls (e.g. a peek before R3D_Init).
                            // Model files are parsed on the CPU (assimp, no GL) so a broken one
                            // fails the load like a GPU load would, then dropped; their bounds are
                            // unknown (zero box, loaded = false), so model bounds, colliders and
                            // origin bottom/center shifts are not final. MS_Upload makes such a scene
                            // the drawable one without reading the map again.
    int shadowSizeOverride; // > 0: overrides env shadow.size
    int shadowCascadesOverride; // 1..4: overrides env shadow.cascades (0 = the map's)
    int shadowTaps;         // 8, 16 or 32: the most PCF taps of a sun cascade whose soft edge is wide in its
                            // own texels (an R3D init hint, not a map key; 0 = 16). MS_QualityLoadOptions
                            // sets these three from an MS_Quality
    float shadowRangeOverride;  // > 0: overrides sun.range
    int variation;          // the map's variation the scene starts in (0 = the map as written); one
                            // the map doesn't have fails the load
    MS_VariationBuild variationBuild;   // default MS_VARIATIONS_PREBUILD
    MS_VariationCaches variationCaches; // default MS_VARIATION_CACHES_REDRAW
    bool uncompressedTextures;  // false (default): the maps' and models' colour, normal and ORM textures of
                            // at least 128 px are stored as BC7, compressed on the GPU at load: a quarter
                            // of the video memory, a loss of a few 8-bit steps. true: stored as the files
                            // hold them. Never compressed: `filter nearest`, data samplers, paint, small
                            // textures, and everything on a GPU without BC7 or on the web
    bool noTexturePack;     // false (default): textures come from the map's texture pack, a file <name>.mapt
                            // beside the map, where there is one: the same picture, loaded several times faster.
                            // A texture whose image has changed since, and every one of a damaged pack, is
                            // loaded from its image. Nothing reads a pack with uncompressedTextures, on a GPU
                            // without BC7 or on the web. true: always from the images
    bool textureStreaming;  // true: MS_RenderSettings.textureStreaming from the start, so the load reads only the
                            // textures' small levels and the first frame what it needs. (Turned on after the load,
                            // everything is loaded first and dropped then)
    // Runtime paint (the "Runtime paint" section below; monolith's docs/painting.md 19): every
    // surface that can take paint gets a paint key at load, so MS_PaintAt and friends can paint it
    // later without rebuilding a mesh. Off: the load is exactly as without these fields.
    bool runtimePaint;
    int runtimePaintAtlasSize;  // side of an atlas runtime paint creates (a material without one), a
                                // power of two 256..4096; 0 = 1024. It doubles when full, up to 4096
    int runtimePaintBudgetMiB;  // atlas memory runtime paint may add (new and grown atlases, CPU copies
                                // included), MiB; 0 = 64. Beyond it a paint returns MS_PAINT_FULL
    float runtimePaintDensity;  // texels per metre of a new region on a material without a paint grid;
                                // 0 = 64 (a material or map grid always wins)
#ifdef MONOLITH_EDITOR
    const char *shaderDefines; // editor: put before the source of a surface shader (e.g. the
                                // "#define MS_BAKE ..." lines of --bake-surface); NULL = none
    const char *shaderDefinesFile;  // only this shader file (package-relative, as the map names
                                // it); NULL = every surface shader
#endif
} MS_LoadOptions;

// Loads a compiled map (<name>.mapb: the map's text compiled by monolith, read without parsing) or
// a package folder holding one (<name>/<name>.mapb, or its only .mapb file). Needs R3D_Init first
// unless opt->noGpu. Returns NULL on failure, the reason in MS_LastError(): "file: message" (a map
// line, when there is one, refers to the map's text: "file:line: message").
#ifdef MONOLITH_EDITOR
// Editor builds also read the map's text: a folder's <name>.map (else its only .map file) comes
// before a compiled map, and a file's first bytes tell the two apart.
#endif
MS_Scene *MS_Load(const char *path, const MS_LoadOptions *opt);
void MS_Unload(MS_Scene *scene);

// Gives a scene loaded with noGpu its GPU resources: it is then what MS_Load(path, opt) would have
// returned, without reading the map a second time (the parsed map, the entities and the collision
// tree carry over). Needs R3D_Init first. opt: as for MS_Load (noGpu is ignored; NULL: the defaults);
// the options may differ from the first read's. With another variation than the scene shows, or when
// the scene was changed since its load (poses, groups made movable, variations), the map is read
// again: those changes are gone, as after MS_Load. The scene's version goes up; pointers into the
// scene's arrays taken before the call are not valid after it.
//     MS_Scene *scene = MS_Load(path, &(MS_LoadOptions){ .noGpu = true });   // errors before a window
//     if (!scene) { puts(MS_LastError()); return 1; }
//     InitWindow(...); MS_SetInitHints(scene); R3D_Init(...); MS_InitRenderer();
//     if (!MS_Upload(scene, NULL)) { puts(MS_LastError()); MS_Unload(scene); ... }
// False on failure, the reason in MS_LastError(), worded as MS_Load's: then only MS_Unload the scene
// (before R3D_Close). A scene that is on the GPU already: false, and it stays as it is.
bool MS_Upload(MS_Scene *scene, const MS_LoadOptions *opt);

// R3D hints that only take effect before R3D_Init (today: the sun's shadow map size, from
// env shadow.size or MS_LoadOptions.shadowSizeOverride, its cascade count, env shadow.cascades or
// MS_LoadOptions.shadowCascadesOverride, and the taps of a wide cascade, MS_LoadOptions.shadowTaps).
// Call it after InitWindow (R3D_SetHint queries GL) and before R3D_Init, e.g. with a noGpu scene
// (which MS_Upload then turns into the one to draw). With such a scene it also starts baking the map's
// sky-visibility volume (env skyLight.*, seconds on a large map) on threads of its own, so that it is ready, or
// nearly, when the first frame wants it; MS_Unload ends that.
void MS_SetInitHints(const MS_Scene *scene);

// GL state the scene needs that R3D doesn't set. Call once right after R3D_Init (before or
// after MS_Load). Today: glEnable(GL_DEPTH_CLAMP), "shadow pancaking": the sun's shadow map
// only reaches a limited distance toward the sun, so parts of tall casters beyond its near
// plane would be clipped and their shadows pop as the camera turns; with depth clamp they
// are flattened onto the near plane instead (R3D never touches this state). Side effect:
// geometry closer than the camera's near plane (1 cm) is clamped rather than cut away.
// It also logs the window framebuffer's sample count and any GL error left by the window and
// R3D_Init (MS_LogGLErrors), and the scene logs the GL errors of its load and first frames.
void MS_InitRenderer(void);

// GL errors: logs each pending glGetError code with TraceLog at `logLevel` ("monolith_scene:
// GL error <where>: GL_INVALID_OPERATION (0x0502)"), or "GL errors <where>: none", and returns
// how many there were. GL keeps only the first error of each kind until it is read, so `where`
// names everything since the previous check ("after the first frames", "in the last 10 s").
int MS_LogGLErrors(int logLevel, const char *where);

// GL debug output through TraceLog (opt-in, for a driver that misbehaves): GL_KHR_debug, else
// GL_ARB_debug_output, synchronous, every severity but notifications. getProc is the window
// library's GL loader (glfwGetProcAddress, SDL_GL_GetProcAddress): the runtime doesn't load GL
// functions itself. Each message id is logged its first 3 times ("monolith_scene: GL debug:
// error, high, api, id 1282: ..."). raylib opens a non-debug context, where a driver may report
// less than in a debug one. Returns 0: on with GL_KHR_debug, 1: on with GL_ARB_debug_output,
// 2: the driver has neither (logged). MS_EndGLDebugOutput turns it off and frees its list of
// seen ids: call it before CloseWindow.
unsigned char MS_BeginGLDebugOutput(void *(*getProc)(const char *name));
void MS_EndGLDebugOutput(void);

#ifdef MONOLITH_EDITOR
// Writes the texture pack of a map (any path MS_Load takes) to outPath: every texture its loads compress, in all
// of its variations, as the graphics card stores it. The pack belongs beside the map as <name>.mapt. Needs
// R3D_Init and a GPU with BC7. False with the reason in MS_LastError(); a pack that was there then stays as it was.
typedef struct { int textures; long long bytes; } MS_PackStats;
bool MS_PackTextures(const char *mapPath, const char *outPath, MS_PackStats *stats);

// ======================================================================================
// Hot reload and source lines (editor)
// ======================================================================================
// Scene contents stay valid until the next MS_Poll / MS_Reload that swaps a new load in.

typedef enum {
    MS_UNCHANGED = 0,
    MS_RELOADED,            // new contents swapped in (version + 1): re-apply environment overrides
    MS_RELOAD_FAILED,       // a file changed but the package is invalid; old scene kept, see MS_Error
} MS_ReloadResult;

// Hot reload: call once per frame. About twice a second it checks every file the scene
// depends on (map, shaders, models, textures) and reloads the package when one changed.
// A reload that changes shadow.size or shadow.cascades keeps the old shadow map size and cascade
// count until a restart.
// MS_RELOAD_FAILED: the reason in MS_LastError() and MS_Error(scene).
MS_ReloadResult MS_Poll(MS_Scene *scene, float dt);

// Reloads now, from `path` (NULL = the current one). Same swap rules as MS_Poll; the reason
// of a failure in MS_LastError().
MS_ReloadResult MS_Reload(MS_Scene *scene, const char *path);

// The scene's own copy of its last failed (re)load's message (MS_Poll, MS_Reload), "" after a
// successful one: unlike MS_LastError(), it stays until the scene reloads again. No length limit.
const char *MS_Error(const MS_Scene *scene);

// --- The map-text files (docs/map-format.md 2.10). A map's text can be split over several files:
// the main map file imports others (`import "parts/lake.map"`), which may import more. The scene
// lists them: [0] is the main map file, then each imported file in the order the parser first
// reached it. MS_Ref.file / MS_Source.file / MS_Material.file ... index this list. A compiled map
// lists the files it was compiled from (no text: MS_LineText and MS_MapText return nothing).
typedef struct {
    const char *path;           // package-relative: [0] the main file's name ("forest.map"), else the
                                // imported path as normalised ("parts/lake.map")
    const char *fullPath;       // scene->root + path: the name messages and the editor use
    unsigned long long hash;    // FNV-1a 64 of its bytes (compiled: of the bytes it was compiled from)
    long long size;             // its bytes
    int importFile, importLine; // the `import` line that reached it: file index and line (-1 0 for [0])
} MS_MapFile;

// A `macro NAME` key: the name of an id (a line's, or a group's) in the package's id header
// (docs/map-code.md 8). In map order; a group whose statements repeat it has one per statement.
// A compiled map has none
typedef struct {
    const char *name;
    int id;
    int group;                  // scene->groups[] index of the statement, -1: an object line's id
    int file, line;
} MS_IdMacro;

const MS_IdMacro *MS_IdMacros(const MS_Scene *scene, int *count);

// How many map-text files the scene has (1 without imports; 0 when nothing is loaded)
int MS_MapFileCount(const MS_Scene *scene);
// File `file`, NULL when out of range
const MS_MapFile *MS_MapFileAt(const MS_Scene *scene, int file);
// The index of the file with this package-relative path (as MS_MapFile.path), -1 if none
int MS_MapFileFind(const MS_Scene *scene, const char *path);

// Line `line` (1-based) of map-text file `file`, without the newline (cut to outSize - 1 bytes)
bool MS_GetLine(const MS_Scene *scene, int file, int line, char *out, int outSize);

// The same line without copying: a pointer into the scene's copy of that file, *length bytes,
// not NUL-terminated (print it with "%.*s"); NULL if there is no such file or line. Valid until
// the next reload. Lines have no length limit.
const char *MS_LineText(const MS_Scene *scene, int file, int line, int *length);

// The whole text of map-text file `file` as loaded (*size bytes, not NUL-terminated; its FNV-1a 64
// is MS_MapFileAt(scene, file)->hash). "" with *size 0 when out of range. Valid until the next reload.
const char *MS_MapText(const MS_Scene *scene, int file, int *size);

// The argument layout of a box primitive (box, block, stairs, waffle; and `barrier`, laid out as
// `box`): returns the argument count and fills axes[0..count-1] with what `repeat` shifts:
// MS_AXIS_X/Y/Z, MS_AXIS_NONE (a size), MS_AXIS_INT (a count). -1 if `name` is none of them. For
// tools that edit map lines.
enum { MS_AXIS_NONE = 0, MS_AXIS_X, MS_AXIS_Y, MS_AXIS_Z, MS_AXIS_INT };
int MS_PrimitiveArgs(const char *name, unsigned char axes[8]);

// ======================================================================================
// Compiled maps (editor; docs/compiled-map.md)
// ======================================================================================
// A compiled map has no map text: MS_GetLine, MS_LineText and MS_MapText return nothing for it.
// It is one file for the whole map, imported files included (flattened into it); it lists every
// map-text file it was compiled from (name, size, hash) for MS_CompiledSource and messages.

// Compiles the map text at mapPath (a package folder or a .map file) into a compiled map at
// outPath: parsed, checked like a noGpu load (model files included), read back, then written
// (to outPath + ".partial", renamed). The same text always gives the same bytes. Paths in it
// stay relative to the package, so outPath belongs in the package folder (or in a copy of it).
// False with "file:line: message" in MS_LastError().
bool MS_Compile(const char *mapPath, const char *outPath);

typedef enum {
    MS_SOURCE_TEXT = 0,     // the scene was loaded from its map text
    MS_SOURCE_CURRENT,      // from a compiled map; every map-text file it was compiled from is in the
                            // package, unchanged
    MS_SOURCE_STALE,        // ... and one of them has changed since (compile it again)
    MS_SOURCE_MISSING,      // ... and one of them is not there (and none has changed)
} MS_SourceState;
// sourcePath (may be NULL): the main map text's path (for a text load, scene->path)
MS_SourceState MS_CompiledSource(const MS_Scene *scene, const char **sourcePath);

// ======================================================================================
// Live edits (editor; docs/live-editing.md)
// ======================================================================================
// The editor's working copy is map text. MS_EditSetText swaps in a new text without reading
// the package again: model files, textures, shaders, materials and the sky carry over, only
// the draws whose objects changed are rebuilt, and the static caches (sun shadow tiles, light
// shadows, fog cache, AO volume) redraw only where the changed objects reach. The result is
// what a load of the same text would give (pixel- and box-identical). Nothing is written.

typedef struct {
    bool full;                  // non-object statements changed: uploaded in full (a reload from memory)
    int boxesChanged, modelsChanged, lightsChanged;     // objects without an identical one before / after
    int rangesRebuilt, rangesKept;                      // merged box meshes
    int materialsRebuilt;       // materials appended, or changed only in uv_faces / filter / albedo_map
                                // or in their paint (built again while the others were kept;
                                // docs/painting.md 9.2)
    int instanceBuffersRebuilt; // instanced box buffers filled again (their boxes or paint keys changed)
    int paintTables;            // paint table uploads (0: the table is unchanged)
    int paintMeshFiles;         // model files whose paint meshes were built (docs/painting.md 4.5)
    int tilesDirty, lightShadowsDirty;                  // sun shadow tiles / light shadow maps to draw again
    bool fogDirty, aoDirty;                             // fog cache / AO volume to bake again (part or all)
    double ms;                  // the whole call
    double parseMs, modelsMs, bvhMs, entitiesMs, hiddenMs, meshesMs, uploadMs, aoMs;
} MS_EditStats;

// One map-text file's working text for MS_EditSetText: its package-relative path (as MS_MapFile.path)
// and its bytes (not NUL-terminated)
typedef struct {
    const char *path;
    const char *text;
    int size;
} MS_MapFileText;

// The scene becomes the parse of the given texts (copied): files[0] is the main map file (its path
// is not looked at), and each `import` takes the text given for its path, else reads the file from
// disk (a file newly imported). Texts given for files the parse doesn't reach are ignored. The new
// scene's MS_MapFile list is the parse's (its order can differ from files[]). scene->hash = the
// texts' hash, version + 1; loadVersion and the hot-reload state are unchanged (the files on disk
// are). MS_RELOADED on success (stats filled when not NULL), MS_RELOAD_FAILED with
// "file:line: message" in MS_LastError() and the scene unchanged otherwise. Ends a preview
// (MS_EditPreviewBegin) if one is running.
MS_ReloadResult MS_EditSetText(MS_Scene *scene, const MS_MapFileText *files, int count, MS_EditStats *stats);

// The editor wrote the scene's current texts (MS_MapText of every file it changed; the others are
// on disk as loaded): hot reload takes the files on disk as loaded, so MS_Poll does not reload
// them for that write
void MS_EditMarkSaved(MS_Scene *scene);

// Preview of a transform that follows the mouse (no text): Begin takes the objects out of the
// merged draws (they are drawn as instanced cubes / their own instances meanwhile), Set gives
// each one an absolute transform (MS_Transform as the entity components describe it: boxes
// centre + size + rotation (nonzero: drawn turned), models position / rotation / scale, lights
// position; version + 1, sun tiles
// and light shadows follow, fog cache and AO volume wait), End puts everything back as it was
// at Begin. Begin returns false when out of memory or a preview runs already.
bool MS_EditPreviewBegin(MS_Scene *scene, const MS_ObjRef *objs, int count);
bool MS_EditPreviewSet(MS_Scene *scene, const MS_Transform *transforms);
void MS_EditPreviewEnd(MS_Scene *scene);

// ======================================================================================
// Draw ranges and the draw filter (editor: the render inspector)
// ======================================================================================

typedef enum { MS_DRAW_BOXES_MERGED = 0, MS_DRAW_BOXES_INSTANCED, MS_DRAW_MODELS } MS_DrawKind;

typedef struct {
    MS_DrawKind kind;
    int material;               // boxes: index into materials[]; models: -1 (see slotMaterials)
    const char *shader;         // boxes: the material's shader path, NULL = none
    int modelFile;              // models: index into modelFiles[], else -1
    const int *slotMaterials;   // models: per material slot of the file, materials[] index or -1 (own)
    int slotCount;
    const int *objects;         // box indices (boxes) or model instance indices (models), draw order
    int objectCount;
    BoundingBox bounds;
    long long triangles;        // per pass (a merged mesh: its visible faces)
    bool castShadow;
} MS_DrawRangeInfo;

// The runtime's draws in MS_DrawGeometry order: box ranges, then model ranges. Valid until the
// next version change.
int MS_DrawRangeCount(const MS_Scene *scene);
bool MS_GetDrawRange(const MS_Scene *scene, int range, MS_DrawRangeInfo *out);
// Triangles box `box` draws per pass: 2 per face no other box hides (a merged material), else 12;
// 0 without the GPU upload
int MS_BoxTriangles(const MS_Scene *scene, int box);
// The box, model and shape draws of one view (the camera's passes only, frustum-culled; movable
// units not counted): all at level 0, and with the mesh levels MS_DrawGeometry would choose there at
// a render height of renderHeight pixels and the current lodPixels. hidden: how many of the latter
// aren't drawn because they stand behind large boxes (MS_RenderSettings.occlusion)
typedef struct { long long draws, triangles, levelDraws, levelTriangles, hiddenDraws, hiddenTriangles; } MS_ViewCost;
MS_ViewCost MS_ViewDrawCost(MS_Scene *scene, Camera3D camera, float aspect, int renderHeight);
// hidden[r] true: range r is not drawn (camera and shadow passes). Copied; NULL / count 0 = off.
// A change redraws the sun shadow tiles and light shadows; fog cache and AO volume keep everything.
void MS_SetDrawFilter(MS_Scene *scene, const bool *hidden, int count);
// 3D snips: while a clip box is set, MS_DrawGeometry draws only what lies inside `box` (world space):
// every material draws with a variant of its shader that discards fragments outside it (shadows are
// cast as before, so what lies outside still shades the inside), and the depth pre-pass is off.
// The variants are built on the first call after a load or edit (a compile per shader, logged as
// any shader) and freed with the scene. Returns how many materials / model slots can't be cut (they
// draw whole; logged), -1 when nothing is cut (no GPU, out of memory). Clear restores the pre-pass.
int MS_SetClipBox(MS_Scene *scene, BoundingBox box);
void MS_ClearClipBox(MS_Scene *scene);
#endif

// ======================================================================================
// Environment and drawing
// ======================================================================================

// Writes the scene's sky, ambient map, fog, volumetric fog, SSAO/SSIL/..., bloom, tonemap
// and colour settings into R3D_GetEnvironment(). Call after MS_Load; apply your own
// overrides afterwards.
void MS_ApplyEnvironment(const MS_Scene *scene);

typedef enum {
    MS_SHADOW_TILES = 0,    // static world-fixed tiles, drawn once per map load (needs MS_PATCHED_R3D)
    MS_SHADOW_CAMERA,       // R3D's camera-fitted map, re-rendered when it no longer covers the view
    MS_SHADOW_ALWAYS,       // camera-fitted, re-rendered every frame
} MS_ShadowMode;

// Render switches that are not part of the map. MS_ApplyQuality sets them from a quality
// preset; set them directly only for finer control.
typedef struct {
#ifdef MONOLITH_EDITOR
    bool sunOn;             // default true (editor: the sun toggle)
#endif
    MS_ShadowMode shadowMode;   // default MS_SHADOW_TILES (without MS_PATCHED_R3D: MS_SHADOW_CAMERA)
    float fogCacheVoxel;    // > 0: bake the fog's sun visibility (needs MS_PATCHED_R3D), 0 = off (default)
    int fogCacheSub;        // subsamples^3 per voxel, default 2
    bool depthPrepass;      // default true: R3D_SetDepthPrepass (needs MS_PATCHED_R3D; R3D-global)
    // Trade-offs (they change the image; the defaults keep the full-quality look):
    float renderScale;      // 1 (default): R3D renders at the output size. 0.25..1: at that fraction
                            // of it, upscaled with `upscale` (see MS_ApplyRenderResolution)
    R3D_UpscaleMode upscale;    // filter for renderScale < 1, default R3D_UPSCALE_BICUBIC
    float aoVolumeVoxel;    // > 0: bake a world-space occlusion volume of the boxes (voxel size in m,
                            // 0.25..4) once per map load and darken the ambient light with it
                            // (needs MS_PATCHED_R3D, patch 11); usually with SSAO + SSIL off,
                            // which it replaces. 0 = off (default)
    float aoVolumeIntensity;    // strength of that occlusion, default 1
    // Sun shadow overrides (quality settings; the defaults keep the map's):
    bool sunShadow;         // default true; false = the sun is pushed without a shadow map
    bool sunShadowFar;      // default true: past sun.range one map of the whole content shadows the sun-lit
                            // surfaces (R3D patch 50; the tiles mode with MS_PATCHED_R3D; one more shadow
                            // layer of VRAM, drawn once per load). false: no sun shadows past the range
    bool sunShadowCompact;  // default false; true: about half the VRAM for the sun's shadow maps (tiles mode
                            // with MS_PATCHED_R3D): one tile per cascade instead of two, and the far map
                            // serves the last cascade too where it holds every caster and is fine
                            // enough (reflection probes are then lit through it), with slightly
                            // softer shadow edges there. false: two tiles per cascade, which draws fewer tiles
                            // again when the eye goes back and forth over a cell border
    float shadowRange;      // > 0: shadow distance in m (10..2000) instead of the map's sun.range; 0 = the map's
    float shadowSoftness;   // > 0: PCF softness instead of the map's sun.softness; 0 = the map's
    // Level of detail of the merged box meshes (and, later, of models): far from the camera a map's
    // boxes are drawn from coarser meshes that leave out boxes too small to be seen. Nothing is left
    // out whose size on screen is more than this many pixels (the render height and the camera's fovy
    // of the last MS_PushLights). Shadows are always cast by the full geometry. 1 = default, 0 = always
    // the full geometry. Needs R3D patch 30 (MS_PATCHED_R3D): upstream R3D always draws it all.
    float lodPixels;
    // Level 0 of the merged boxes streamed (true): only what is near enough to be drawn or to cast into
    // the sun's shadows is in video memory, built a few a frame as the camera moves; the levels draw the
    // rest. false: all of it. streamBudgetMB > 0 caps what is kept (0: by distance only)
    bool streaming;
    int streamBudgetMB;
    // Textures streamed (default false): of the textures in the map's pack only the levels that can be seen from
    // here are in video memory, read from the pack as the camera moves; the picture is the same once they are there
    // (MS_StreamStats.texturesPending). Whole at any time: textures of materials with a surface shader or paint, of
    // movable units, of MS_KeepTexturesWhole, and what isn't in the pack. textureBudgetMB caps the pack's textures
    // (what is needed least gets blurrier); 0: half of the video memory where the driver says how much there is, else
    // 1024. No effect without a pack, on a GPU without BC7, on the web and on phones, and after a live edit until the
    // next load. MS_LoadOptions.textureStreaming starts a load with it. Off again: the next MS_PushLights loads all
    bool textureStreaming;
    int textureBudgetMB;
    int effectDetail;       // how much of a map's own effects is drawn: 1 least, 2, 3 (default) all. The map's
                            // code reads it ("Map code" below)
    int fogBankSteps;       // steps of a view ray through the fog banks (4..128, 0 = 18): fewer cost less and
                            // are grainier (MS_PATCHED_R3D)
    bool probesOff;         // no reflection probes: neither taken nor shown (MS_PATCHED_R3D)
    bool occlusion;         // default true: what stands completely behind the map's large boxes isn't drawn for
                            // the camera (its shadows stay). Changes no pixel (MS_PATCHED_R3D)
} MS_RenderSettings;

MS_RenderSettings MS_GetRenderSettings(const MS_Scene *scene);
void MS_SetRenderSettings(MS_Scene *scene, MS_RenderSettings settings);

// ======================================================================================
// Graphics quality presets
// ======================================================================================
// The map stays the source of the look: every setting is relative to the map's environment
// (0 / 1 / "the map's" = unchanged), so MS_QUALITY_ULTRA renders exactly what the map
// describes (only what the level of detail cannot show is left out: lodPixels), and an effect the
// map turns off stays off. Lower presets scale the cost down:
//     MS_Quality q = MS_QualityPreset(MS_QUALITY_MEDIUM);
//     MS_LoadOptions opt = { 0 };
//     MS_QualityLoadOptions(&q, &opt);             // shadow size, cascades, taps: R3D init hints
//     ... scene = MS_Load with opt + .noGpu, MS_SetInitHints(scene), R3D_Init, MS_InitRenderer ...
//     MS_Upload(scene, &opt);
//     MS_ApplyEnvironment(scene);
//     MS_ApplyQuality(scene, &q);                  // right after every MS_ApplyEnvironment
//     MS_ApplyRenderResolution(scene, w, h);
// Changing shadowSize, shadowCascades or shadowTaps later needs R3D_Close / R3D_Init (and a new MS_Load);
// everything else applies live with MS_ApplyEnvironment + MS_ApplyQuality + MS_ApplyRenderResolution.

typedef enum {
    MS_QUALITY_POTATO = 0, MS_QUALITY_LOW, MS_QUALITY_MEDIUM, MS_QUALITY_HIGH, MS_QUALITY_ULTRA, MS_QUALITY_CUSTOM
} MS_QualityLevel;

// Screen-space AO / indirect light: what the map sets up (full), less of it, or the baked volume
typedef enum {
    MS_AO_FULL = 0,         // the map's SSAO + SSIL
    MS_AO_SSAO,             // SSIL off
    MS_AO_LITE,             // SSIL off, SSAO 8 samples
    MS_AO_BAKED,            // SSAO + SSIL off, the baked occlusion volume instead (needs MS_PATCHED_R3D)
    MS_AO_OFF,              // SSAO + SSIL off
} MS_AoMode;

typedef struct {
    // Resolution and anti-aliasing
    float renderScale;              // 0.25..1 (MS_RenderSettings.renderScale)
    R3D_UpscaleMode upscale;
    R3D_AntiAliasingMode antiAliasing;  // default FXAA
    // Sun shadow
    bool sunShadow;
    bool sunShadowFar;              // the far map past the range (MS_RenderSettings.sunShadowFar)
    bool sunShadowCompact;          // fewer shadow layers (MS_RenderSettings.sunShadowCompact)
    int shadowSize;                 // px, 0 = the map's shadow.size (an R3D init hint, see above)
    int shadowCascades;             // 1..4, 0 = the map's shadow.cascades (an R3D init hint): fewer cascades
                                    // cost less per pixel, near shadows get coarser
    int shadowTaps;                 // 8, 16 or 32 (0 = 16): the PCF taps of a cascade whose soft edge is
                                    // wide in its texels (an R3D init hint); fewer cost less, edges grainier
    float shadowRange;              // m, 0 = the map's sun.range
    float shadowSoftness;           // 0 = the map's sun.softness
    MS_ShadowMode shadowMode;
    // Ambient occlusion / indirect light
    MS_AoMode ao;
    float aoVolumeVoxel;            // m; with MS_AO_BAKED 0 = 0.5. > 0 with another mode: the volume on top
    float aoVolumeIntensity;        // with MS_AO_BAKED 0 = 0.6, else 0 = 1
    int ssaoSamples, ssilSamples;   // 0 = the map's
    float ssaoRadius, ssaoIntensity, ssilRadius;    // 0 = the map's
    // Fog
    bool volumetricFog;             // false turns the map's volumetric fog off
    float fogStepScale;             // x the map's march step (1 = the map's; 2 = half the steps)
    float fogLengthScale;           // x the map's march length (1 = the map's)
    float fogCacheVoxel;            // > 0: bake the fog's sun visibility (m), 0 = off
    int fogCacheSub;                // sub^3 samples per voxel (1..4)
    bool distanceFog;               // false turns the map's distance fog off
    // Post
    bool bloom;                     // false: bloom off, exposure x env bloom.offExposure (default 1.19)
    float bloomIntensityScale;      // x the map's bloom intensity
    int ssr, ssgi;                  // -1 off, 0 the map's, 1 on (with the map's parameters)
    bool probes;                    // false: no reflection probes (MS_RenderSettings.probesOff)
    // Display trims on top of the map's grading (multipliers, 1 = the map's)
    float exposure, brightness, contrast, saturation;
    // Performance (same image)
    bool depthPrepass;
    // Detail
    float lodPixels;                // level of detail error in pixels (MS_RenderSettings), 0 = off
    bool streaming;                 // level 0 streamed (MS_RenderSettings)
    int streamBudgetMB;             //   and its cap, 0 = none
    bool textureStreaming;          // textures streamed from the map's pack (MS_RenderSettings), false in every preset
    int textureBudgetMB;            //   and their cap, 0 = by the video memory
    int effectDetail;                 // 1..3 (MS_RenderSettings.effectDetail), 0 = 3
    int fogBankSteps;               // steps of a view ray through the fog banks, 0 = 18 (MS_RenderSettings)
} MS_Quality;

// Potato / low / medium / high / ultra (= the map exactly, but for the level of detail: lodPixels 1, medium
// 1.5, low 2, potato 4); MS_QUALITY_CUSTOM returns ultra
MS_Quality MS_QualityPreset(MS_QualityLevel level);
// The same names for a phone or a tablet, whose GPU has a fraction of a computer's speed and often more pixels
// to fill: every preset but ultra also draws at a lower resolution and scales up. ultra is what a computer
// calls high (the map exactly: MS_QualityPreset(MS_QUALITY_ULTRA))
MS_Quality MS_QualityPresetMobile(MS_QualityLevel level);
// "potato" .. "ultra", "custom"; a level outside the enum is a bug: an assert, NULL under NDEBUG
const char *MS_QualityName(MS_QualityLevel level);
bool MS_QualityFromName(const char *name, MS_QualityLevel *level);
// The preset q equals field by field, else MS_QUALITY_CUSTOM
MS_QualityLevel MS_QualityMatch(const MS_Quality *q);
bool MS_QualityEqual(const MS_Quality *a, const MS_Quality *b);
// Puts what a load needs of q into opt (shadowSizeOverride, shadowCascadesOverride, shadowTaps, R3D init hints, and
// textureStreaming): pass opt
// to the peek load before MS_SetInitHints / R3D_Init and to the real load
void MS_QualityLoadOptions(const MS_Quality *q, MS_LoadOptions *opt);

// Applies q: the render settings (renderScale, upscale, sun shadow, shadow mode, fog cache,
// AO volume, pre-pass), R3D's anti-aliasing mode, and the environment part on
// top of R3D_GetEnvironment(). Call it right after MS_ApplyEnvironment (it scales the map's
// values, so applying it twice would scale twice), then MS_ApplyRenderResolution.
// q->shadowSize, shadowCascades and shadowTaps are not applied here (init hints: MS_QualityLoadOptions).
void MS_ApplyQuality(MS_Scene *scene, const MS_Quality *q);

// R3D's internal resolution for an output of outW x outH pixels (the window, or the target
// passed to MS_Draw): renderScale x output (at least 1 px), plus the upscale filter. Only calls
// R3D when something changed. Call it after R3D_Init, when the output size changes and after
// changing renderScale / upscale (in place of R3D_SetResolution).
void MS_ApplyRenderResolution(const MS_Scene *scene, int outW, int outH);

// A whole frame into `target` (zero = the current framebuffer): R3D_BeginPro, lights,
// geometry, R3D_End. Returns true when a sun shadow map was (re)rendered this frame.
bool MS_Draw(MS_Scene *scene, Camera3D camera, RenderTexture target);

// The map has a fog bank whose patches drift: its image moves while the camera is still. The banks run
// on the effect clock (MS_SetEffectTime).
bool MS_FogBanksMoving(const MS_Scene *scene);

// Takes the pictures of the map's reflection probes that are missing or out of date, one of a probe's six
// sides a call, those nearest to `camera` first; all of them after MS_StreamSettle. Call it once a frame
// before R3D_Begin*, never between it and R3D_End (each side is an R3D frame of its own). MS_Draw does it
// itself. Nothing to do for a map without probes. Returns how many probes still wait or fade in.
int MS_UpdateProbes(MS_Scene *scene, Camera3D camera);
// Goes up whenever a probe's part in the picture changed (a program that reuses its last picture asks this)
unsigned int MS_ProbeGeneration(const MS_Scene *scene);

// The parts, for use inside your own R3D_Begin*/R3D_End. aspect = target width / height.
// MS_DrawGeometry submits R3D clusters (R3D_BeginCluster / R3D_EndCluster, one per map cell,
// so R3D frustum-culls the level): don't call it between your own BeginCluster and EndCluster.
// It queues what the camera sees; R3D_End asks for the rest when a shadow map needs it (patched R3D),
// so load, reload or unload the scene only after R3D_End.
// MS_PushLights also sets the distance fog for the camera's position when the map has `fogzone`
// lines (MS_FogZone): change R3D's fog after MS_ApplyEnvironment as usual; the zones blend from it.
// A zone's sun keys change only the sun light it pushes that frame (from MS_Scene.sun.light).
bool MS_PushLights(MS_Scene *scene, Camera3D camera, float aspect);
void MS_DrawGeometry(MS_Scene *scene);

// raylib's far plane is 1000 m: a larger map is cut off. This sets the clip planes (rlSetClipPlanes)
// to the smallest of 1000 x 2^n m (at most 32000) that reaches the whole scene from the camera. R3D
// reads them when a frame begins, so call it before R3D_Begin*: MS_Draw does, and MS_PushLights does
// for the next frame. A far plane the program set itself is left alone; MS_Unload puts 1000 m back.
void MS_FitClipPlanes(MS_Scene *scene, Camera3D camera);

// ======================================================================================
// Map code (monolith's docs/map-code.md)
// ======================================================================================

#define MS_MAP_CODE_VERSION 1       // of this section; code built for another one is refused

// A map's own code. Any function may be NULL. `state` is what init stored.
typedef struct {
    int version;                    // MS_MAP_CODE_VERSION (MS_MAP_CODE fills it in)
    const char *name;               // the package's name as an identifier (MS_MAP_CODE fills it in)

    // Once, after the upload. False: the map runs without its code (free what you made first)
    bool (*init)(MS_Scene *scene, void **state);
    // After init, and after every real change of the scene: a reload, an edit, a variation switch. Not
    // for a pose. Bake again here. Don't pose objects here
    void (*changed)(MS_Scene *scene, void *state);
    // Behaviour: 0..n times a frame, `step` always the same. Never read key presses here
    void (*fixed_update)(MS_Scene *scene, void *state, float step);
    // Once a frame, outside R3D_Begin .. R3D_End: input, and poses for this picture only
    void (*update)(MS_Scene *scene, void *state, float dt, float alpha);
    // Inside every R3D frame that draws the scene: effects. `time`: the effect clock, in seconds
    void (*draw3d)(MS_Scene *scene, void *state, double time);
    // After R3D_End: text, HUD
    void (*draw2d)(MS_Scene *scene, void *state);
    // True while the picture moves although camera and scene stand still. NULL: never
    bool (*animated)(const MS_Scene *scene, void *state);
    // Once, before the scene is freed (R3D and the window are still there)
    void (*shutdown)(MS_Scene *scene, void *state);
} MS_MapCode;

// Defines a map's entry point, MS_MapCode_<ident>(). <ident>: the package's name with '_' for every
// character that is not a letter, digit or '_' (voxel-test: voxel_test)
//     MS_MAP_CODE(voxel_test, .init = Init, .draw3d = Draw);
#define MS_MAP_CODE(ident, ...) \
    const MS_MapCode *MS_MapCode_##ident(void); \
    const MS_MapCode *MS_MapCode_##ident(void) \
    { \
        static const MS_MapCode code = { .version = MS_MAP_CODE_VERSION, .name = #ident, __VA_ARGS__ }; \
        return &code; \
    } \
    _Static_assert(MS_MAP_CODE_VERSION == 1, "map code interface")

// --- For the program

// Gives the scene its map's code: init, then changed. After MS_Upload. False: the reason in
// MS_LastError(), and the scene draws without code. MS_Unload calls shutdown; MS_DetachMapCode earlier
bool MS_AttachMapCode(MS_Scene *scene, const MS_MapCode *code);
void MS_DetachMapCode(MS_Scene *scene);

// Once a frame, before R3D_Begin / MS_Draw. dt: the frame's time. Runs the steps that are due, then update
void MS_UpdateMapCode(MS_Scene *scene, float dt);
// For a game with a fixed loop of its own, in place of MS_UpdateMapCode: MS_StepMapCode once per step
// of the game, then MS_FrameMapCode once a frame (alpha 0..1: how far it is past the last step)
void MS_StepMapCode(MS_Scene *scene);
void MS_FrameMapCode(MS_Scene *scene, float dt, float alpha);
// The step in seconds (default 1/60) and the most steps in one MS_UpdateMapCode (default 5)
void MS_SetMapCodeStep(MS_Scene *scene, float step, int maxSteps);

// After R3D_End, where the program draws its own text
void MS_DrawMapCode2D(MS_Scene *scene);

// Pause: no steps, no update, and the effect clock stands. Going on drops the time in between
void MS_PauseMapCode(MS_Scene *scene, bool paused);
// The effect clock: >= 0 holds it at that time (repeatable pictures), below 0 lets it run again
void MS_SetEffectTime(MS_Scene *scene, double seconds);
double MS_EffectTime(const MS_Scene *scene);
// The picture moves while the camera stands still (a program that reuses its last picture asks this)
bool MS_MapCodeAnimated(const MS_Scene *scene);

// After R3D_End, for a program with its own R3D frame: takes the frame's screen shaders out of R3D, so
// other R3D renders don't get them. MS_Draw does it itself
void MS_EndFrame(MS_Scene *scene);

// --- For effects (map code, and the program's own)

// A screen shader of the package ("shaders/haze.glsl"), loaded at the first call and kept. The scene
// owns it: don't unload it. NULL when it doesn't load (logged once). Ask for it every frame: after a
// reload it is a new one
R3D_ScreenShader *MS_GetScreenShader(MS_Scene *scene, const char *path);
// Adds a screen shader to a stage for this R3D frame only, after those already added. In draw3d, or in the
// program before MS_DrawGeometry. False (logged once) when the stage has R3D's most (4)
bool MS_AddScreenShader(MS_Scene *scene, R3D_ScreenShaderStage stage, R3D_ScreenShader *shader);
// Sets a uniform on every material drawn with this surface shader file ("shaders/water.glsl"); value as for
// R3D_SetSurfaceShaderUniform. False when no material of the variation shown uses the file
bool MS_SetMaterialShaderUniform(MS_Scene *scene, const char *path, const char *name, const void *value);
// The environment as the map writes it for the variation shown: before quality settings and fog zones,
// which change R3D_GetEnvironment()
const R3D_Environment *MS_GetMapEnvironment(const MS_Scene *scene);

// What covers the ground: per cell the height of the highest solid along a slanted fall. Solids are boxes,
// turned boxes and shapes that are present and don't move; models are not. Coordinates are sheared:
// q = (x + lean.x * y, z + lean.y * y) is the same for every point of one fall, so "is this point in the
// open" is one lookup: y >= height at q
typedef struct {
    Vector2 lean;                   // horizontal shift per metre of height; 0 0: straight down
    float cell;                     // m, 0 = 0.25; larger when the map needs more than maxCells
    int maxCells;                   // most cells along a side, 0 = 4096
    float margin;                   // m around the region, 0 = 2
    bool hasRegion;                 // false: the sky light's region if the map sets one, else its content
    BoundingBox region;
} MS_CoverOptions;
typedef struct {
    Texture2D texture;              // R16F, one texel per cell, point filter; -1000: nothing there
    Vector2 origin;                 // q of the first cell's corner
    int width, height;              // cells
    float cell;                     // m
} MS_CoverMap;
// Bakes into *map (zeroed, or an earlier bake, which is replaced). False when out of memory (logged)
bool MS_BakeCoverMap(const MS_Scene *scene, const MS_CoverOptions *options, MS_CoverMap *map);
void MS_FreeCoverMap(MS_CoverMap *map);

// ======================================================================================
// Queries
// ======================================================================================

typedef struct {
    MS_ObjRef obj;          // kind MS_OBJ_NONE = nothing hit
    Vector3 point, normal;  // normal: face normal (boxes: their face's, turned with a turned box)
    float dist;
} MS_Hit;

// First object along the ray within maxDist (<= 0: unlimited). Boxes that contain the
// origin are skipped (so you can pick out of a box you are inside); models are tested
// against their bounds, then their triangles where available (MS_RaycastModel). On equal
// distances the lower box index wins, and a box wins over a model. Barriers are invisible:
// the ray passes through them (MS_RaycastBarriers tests them alone).
MS_Hit MS_Raycast(const MS_Scene *scene, Vector3 origin, Vector3 dir, float maxDist);

// The first barrier along the ray within maxDist (<= 0: unlimited), by its exact (turned) shape, with
// the same rules as MS_Raycast's boxes (a barrier containing the origin is skipped; on equal distances
// the lower index wins). obj.kind MS_OBJ_NONE when none is hit. Nothing else blocks the ray.
MS_Hit MS_RaycastBarriers(const MS_Scene *scene, Vector3 origin, Vector3 dir, float maxDist);

// One model instance: its world bounds first, then its triangles (a BVH over a CPU copy of
// the mesh). Without triangle data (noGpu scenes) the bounds are hit like a box (an origin
// inside them is skipped). The normal faces the ray. False if missed or beyond maxDist
// (<= 0: unlimited).
bool MS_RaycastModel(const MS_Scene *scene, int model, Vector3 origin, Vector3 dir, float maxDist, MS_Hit *hit);

// One shape (index into shapes[]): its triangles, as MS_Raycast tests them (only faces turned toward
// the ray, so an origin inside it sees out). The normal faces the ray. False if missed or not nearer
// than maxDist (<= 0: unlimited).
bool MS_RaycastShape(const MS_Scene *scene, int shape, Vector3 origin, Vector3 dir, float maxDist, MS_Hit *hit);

// Strict overlap (touching is not a hit) of `box` with any collider (a turned box or barrier: its
// turned shape, not its AABB). Barriers collide; boxes of a `collide off` material
// (MS_Material.noCollide) never do.
bool MS_Collides(const MS_Scene *scene, BoundingBox box);
// The lowest index into scene->colliders that `box` strictly overlaps, -1 for none
int MS_FirstCollision(const MS_Scene *scene, BoundingBox box);

// Steepest face a player may stand and walk on (MS_ColliderTop's *walkable)
#define MS_WALKABLE_SLOPE_DEG   46.0f
// The top of collider c above the footprint (the x, z rectangle) of `box`: the collider's highest
// point over that rectangle (an axis-aligned collider: its max.y). *walkable (may be NULL): its
// most upward face is at most MS_WALKABLE_SLOPE_DEG steep (axis-aligned: true). For landing and
// stepping up after MS_FirstCollision.
float MS_ColliderTop(const MS_Scene *scene, int c, BoundingBox box, bool *walkable);
// The underside of collider c above that footprint: its lowest point there (axis-aligned: min.y)
float MS_ColliderBottom(const MS_Scene *scene, int c, BoundingBox box);

const MS_Ref *MS_ObjectRef(const MS_Scene *scene, MS_ObjRef obj);     // NULL for MS_OBJ_NONE
BoundingBox MS_ObjectBounds(const MS_Scene *scene, MS_ObjRef obj);    // world AABB (lights: their position)

// The entity of an object, -1 for none / out of range
int MS_ObjectEntity(const MS_Scene *scene, MS_ObjRef obj);
// The triangles shape `shape` (index into scene->shapes) is drawn with (0 when out of range)
int MS_ShapeTriangles(const MS_Scene *scene, int shape);
// The entity with this id in the loaded map, -1 if there is none (a hash lookup)
int MS_FindEntity(const MS_Scene *scene, MS_EntityId id);

// ======================================================================================
// Groups and movable objects (monolith's docs/movable-objects.md)
// ======================================================================================
// Game code moves and turns objects through movable units (MS_Movable). Every group can be turned:
// a group stays in the static draws and caches until it is first turned, when its unit is made (a
// one-time stall that allocates and is logged with its time; call MS_MakeGroupMovable at a level
// start or a loading screen to take it then). A `movable` line's copies have their units from the
// load. A pose is relative to where the map places the objects: turned by `rotation` about the unit's
// pivot, then moved by `translation`. Drawing, shadows (cast dynamically, every frame), colliders
// (MS_Collides, MS_FirstCollision), MS_Raycast, picking, the objects' bounds and entity transforms,
// and the lights of a group follow the pose; scene->bounds keeps the rest pose. A pose call allocates
// nothing once the unit exists.

// The group with this name / this id (MS_Group.id), -1 if there is none
int MS_FindGroup(const MS_Scene *scene, const char *name);
int MS_FindGroupById(const MS_Scene *scene, int id);
// A group's entities (map order), *count of them; NULL with *count 0 when out of range
const int *MS_GroupEntities(const MS_Scene *scene, int group, int *count);
// A group's pivot at rest (MS_Group.pivot.point); 0 0 0 when out of range
Vector3 MS_GroupPivot(const MS_Scene *scene, int group);

// The movable unit that moves this entity, -1 for none (an object of a group that was never turned
// has none)
int MS_FindMovable(const MS_Scene *scene, int entity);
// The unit of a group, -1 while it has none
int MS_GroupMovable(const MS_Scene *scene, int group);
// Makes a group's unit now (its objects leave the static draws and caches: the stall described
// above) and returns it; returns the unit it has when it has one. -1 when refused, the reason in
// MS_LastError(): out of range, a group holding a `movable` line (units don't nest), out of memory.
// Call it between frames (outside R3D_Begin .. R3D_End, as MS_Load): it replaces static meshes.
int MS_MakeGroupMovable(MS_Scene *scene, int group);

// Poses unit `m`: turned by `rotation` (normalised by the call) about its pivot, then moved by
// `translation`, relative to its rest pose (identity, 0 0 0: back at rest). False when out of range
// (or a translation that isn't finite). The records and queries follow at once; the next frame draws
// the unit there, also into the shadow maps its old and new places reach (MS_GetCacheStats).
bool MS_SetMovablePose(MS_Scene *scene, int m, Quaternion rotation, Vector3 translation);
// Its current pose (identity and 0 0 0 when out of range)
void MS_GetMovablePose(const MS_Scene *scene, int m, Quaternion *rotation, Vector3 *translation);
// Its objects' world AABB at the current pose (a zero box when out of range)
BoundingBox MS_MovableBounds(const MS_Scene *scene, int m);

// MS_SetMovablePose on a group's unit, made first when it has none (MS_MakeGroupMovable). False when
// refused (the reason in MS_LastError(), as MS_MakeGroupMovable).
bool MS_SetGroupPose(MS_Scene *scene, int group, Quaternion rotation, Vector3 translation);
// A group's current pose: identity and 0 0 0 for a group never turned (or out of range)
void MS_GetGroupPose(const MS_Scene *scene, int group, Quaternion *rotation, Vector3 *translation);

// What the static caches and the movable units' dynamic shadows have drawn since the load (counts
// only grow; a reload starts again at 0): a pose change must not draw a static cache again
typedef struct {
    int sunTileRenders;         // sun shadow tiles drawn from the static casters
    int lightShadowRenders;     // point / spot light shadow maps drawn from the static casters
    int fogCacheBakes, aoBakes; // fog cache / occlusion volume bakes (whole or part)
    int movableShadowDraws;     // shadow maps the movable units were drawn into (sun tiles and lights,
                                // summed over frames)
    int movableLightDraws;      //   ... those of them for point / spot lights (none while the camera can't
                                //   see the light's range)
    int movableUnitsMade;       // units made after the load (groups turned for the first time)
    double movableMakeMs;       // the time those took (the stalls), summed
    int variationSwitches;      // MS_SetVariation calls that published a built variation
    double variationSwitchMs;   //   ... their time, summed
    int variationRebuilds;      // variations built after the load, and group / entity variation changes
    double variationRebuildMs;  //   ... their time (the stalls), summed
} MS_CacheStats;
MS_CacheStats MS_GetCacheStats(const MS_Scene *scene);

// Streaming of level 0 (MS_RenderSettings.streaming), as of the last MS_PushLights
typedef struct {
    bool on;                        // streaming: false when everything is kept (off, or after an edit)
    int nodes, nodesResident;       // level 1 nodes, and those whose level 0 meshes are all in video memory
    double residentMB[3];           // merged box geometry in video memory: level 0, level 1, level 2
    int pending;                    // meshes wanted and not built yet, lights to draw again, and texturesPending
    int built, released;            // meshes, this frame
    double ms;                      // time the builds took this frame
    unsigned int generation;        // changes whenever what is in video memory does
    // Texture streaming (MS_RenderSettings.textureStreaming), of the textures from the map's pack
    int texturesStreamed;           // how many can be there in part (0: off, or nothing to stream)
    int texturesPending;            // ... miss levels the camera wants, or get others; at least 1 until that is known
    double textureMB, textureFullMB;    // in video memory now, and if all were whole
    double textureUploadMB;         // uploaded this frame
} MS_StreamStats;
MS_StreamStats MS_GetStreamStats(const MS_Scene *scene);
// The next MS_PushLights builds all that is wanted at once (a screenshot, a measured view); a load's
// first frame does so by itself
void MS_StreamSettle(MS_Scene *scene);
// For a program (or a map's code) that draws with a material or a model file of the scene itself: its textures are
// kept whole, texture streaming doesn't know where they are seen. name: the material's name or the model file's path,
// as in materials[] and modelFiles[]; from the next MS_PushLights on, across reloads. False when out of memory
bool MS_KeepTexturesWhole(MS_Scene *scene, const char *name);

// Everything that is drawn once and then kept (the shadow maps of the sun and the lights, the fog's cache, the sky's
// light, the reflection probes) is drawn again in the next frame: for a program that can't trust what was drawn so
// far. Raises the scene's version.
void MS_DrawKeptAgain(MS_Scene *scene);

// ======================================================================================
// Variations (monolith's docs/variations.md)
// ======================================================================================
// A map may declare variations: other looks of the same level (a winter version, night). The map's
// variation applies everywhere; a group or one entity can be shown in another variation of the map's
// list, or follow the map again (MS_VARIATION_FOLLOW). An entity is shown in its own variation if set,
// else its group's, else the map's. In a variation an object may differ in anything its line has, may
// be absent (MS_EntityPresent), and the environment, materials and fog zones may differ; the scene is
// then exactly what the map's text with that variation written into it would load.
//
// Call these between frames (outside R3D_Begin .. R3D_End, as MS_Load): they replace what draws. They
// return false for an unknown variation, group or entity, the reason in MS_LastError(). A switch of
// the map's variation to a built one, with no group or entity variation set, only publishes it (no
// allocation, upload or compile); a group or entity variation is a one-time rebuild of what it
// touches (logged, counted in MS_CacheStats). After MS_SetVariation call MS_ApplyEnvironment (then
// MS_ApplyQuality and your own overrides), as after a reload: the environment may differ.

#define MS_VARIATION_FOLLOW (-1)    // a group follows the map, an entity its group

// What differs about an entity in a variation, against variation 0 (MS_EntityVaries)
#define MS_VARIES_PRESENCE  1u      // `only` / `except`
#define MS_VARIES_GEOMETRY  2u      // its numbers, rot, scale, origin, a model's file, a shape's kind, collide
#define MS_VARIES_LOOK      4u      // its material keys, a light's colour, energy, range ...
#define MS_VARIES_SHADOW    8u      // shadow on / off, a light's shadow or biases
#define MS_VARIES_MATERIAL  16u     // drawn with a material a swap or `in "<v>" material` changes

// 1 + the variations the map declares (1 for a map without them; 0 for NULL)
int MS_VariationCount(const MS_Scene *scene);
// Variation v's name ("base" for an unnamed 0), NULL when out of range
const char *MS_VariationName(const MS_Scene *scene, int v);
// The variation with this name, -1 if there is none
int MS_FindVariation(const MS_Scene *scene, const char *name);

// The map's variation
bool MS_SetVariation(MS_Scene *scene, int v);
int MS_GetVariation(const MS_Scene *scene);
// A group's variation (index into groupRecords); v = MS_VARIATION_FOLLOW: the map's. Get: as set
bool MS_SetGroupVariation(MS_Scene *scene, int group, int v);
int MS_GetGroupVariation(const MS_Scene *scene, int group);
// An entity's variation; v = MS_VARIATION_FOLLOW: its group's, else the map's. Get: as set
bool MS_SetEntityVariation(MS_Scene *scene, int entity, int v);
int MS_GetEntityVariation(const MS_Scene *scene, int entity);
// Many entities in one rebuild
bool MS_SetEntityVariations(MS_Scene *scene, const int *entities, int count, int v);
// The variation an entity is shown in (entity, then group, then map); -1 when out of range
int MS_EntityVariation(const MS_Scene *scene, int entity);
// False while `only` / `except` leaves the entity out of the variation it is shown in (or out of range)
bool MS_EntityPresent(const MS_Scene *scene, int entity);
// MS_VARIES_* bits: what differs about the entity in variation v against variation 0 (0 in variation 0)
unsigned int MS_EntityVaries(const MS_Scene *scene, int entity, int v);

// Builds variation v now (with MS_VARIATIONS_ON_SWITCH: at a loading screen, so the first switch to it
// is instant). True when it is built (also when it was already).
bool MS_BuildVariation(MS_Scene *scene, int v);

// What one variation's build holds: the pieces it owns and those it shares with another variation's
typedef struct {
    bool built;
    int meshesOwn, meshesShared;            // merged box meshes (one material, one cell)
    int buffersOwn, buffersShared;          // instance buffers (instanced boxes, model and shape groups)
    int shadowMapsOwn, shadowMapsShared;    // the sun's tiles and shadowed lights' maps
    int materialsOwn, materialsShared;      // GPU materials (aliases)
    bool skyOwn, collidersOwn;              // its own sky / ambient map, its own colliders and BVH
    long long gpuBytesOwn, cpuBytesOwn;     // what it allocated beyond the shared pieces
    double buildMs;                         // its build (0 for the first one: the load's)
} MS_VariationStats;
bool MS_GetVariationStats(const MS_Scene *scene, int v, MS_VariationStats *out);

#ifdef MONOLITH_EDITOR
// Editor (the variation overlay and panels, docs/variations.md 8.2). The `only` (1) / `except` (2)
// prefix of the entity's line, 0 for none or out of range
int MS_EntityPresenceKind(const MS_Scene *scene, int entity);
// What the entity's line sets in variation v itself or through its parents (its variants' keys with
// their values where short: "model models/x.glb, scale, shadow off"; a group key: "group shadow on"),
// appended to the heap string *buf (*len its length, *cap its room; grown with MS_RESERVE). Nothing for
// variation 0 or a line without variants there. False when out of memory.
bool MS_EntityVariantText(const MS_Scene *scene, int entity, int v, char **buf, int *len, int *cap);
// What variation v itself does to the group `name` (its `in "<v>" group` swaps and keys:
// "swap \"wood\" \"frozen wood\", shadow on"), appended likewise
bool MS_GroupVariantText(const MS_Scene *scene, const char *name, int v, char **buf, int *len, int *cap);
#endif

// ======================================================================================
// Runtime paint (monolith's docs/painting.md 19): marks, stains, footprints and pixel art painted
// onto the map's surfaces while the game runs, for the session
// ======================================================================================
// Paint is a layer over a surface's material (docs/painting.md 4): the material, its shader and its
// textures stay as they are, and a last stage of its fragment shader composites an atlas texture over
// what it computed. Runtime paint writes into those atlases. Load with MS_LoadOptions.runtimePaint:
// every box face, shape part and model slot that can take paint then has a paint key, and a surface's
// first paint gives it a region of its material's atlas (only the paint table and the atlas's texels
// change: no mesh, instance buffer or draw). Calls change memory only; what they changed is uploaded
// once, at the start of the next MS_DrawGeometry (or MS_PaintCommit). A frame that paints nothing does
// nothing extra. Nothing is ever written to disk: a game that wants paint to persist records its calls.
//
// Where paint lands: exactly on the surface hit (cut at its edges, lit and shadowed with it, never on a
// neighbour), on the paint grid of its material or map where it has one (`paint_grid`, `env
// paint.grid`), else at MS_LoadOptions.runtimePaintDensity. A surface that already has paint in the map
// is painted in place; MS_PAINT_ERASE and MS_PaintClearRuntime go back to the map's own paint.
//
// A map can keep runtime paint off a material (`paint_runtime off`, or `env paint.runtime 0` for every
// material without the key and for model slots drawn with their own material): its surfaces then draw as
// in a load without runtimePaint and return MS_PAINT_NOT_PAINTABLE.
//
// What can't take paint (MS_PAINT_NOT_PAINTABLE): a material whose shader already declares 3 or more
// samplers or would grow past R3D's shader size with the paint stage (logged once at load); a skinned
// model file; a model slot whose own UVs overlap, repeat, are a palette or are missing and that has no
// .paintuv unwrap sidecar; lights, the sky. A face that needs more than 2048 texels along a side at its
// grid or density is MS_PAINT_TOO_LARGE (a ground plane: paint smaller surfaces instead).
//
// Variations: a switch of the map's, a group's or an entity's variation (MS_SetVariation, ...) clears
// all runtime paint, as MS_PaintClearRuntime. Movable units (`movable`, MS_MakeGroupMovable): a unit's
// boxes are drawn as plain cubes while they can move, so they can't take paint (MS_PAINT_NOT_PAINTABLE);
// a unit's shapes and model instances can, and their paint moves with them (it lives in the object's
// own texture space; MS_PaintAt finds them at their current pose).

// Where on a surface a ray hits: the texture coordinate the albedo map is sampled at, and the paint
// layer's coordinate. In a scene loaded without runtimePaint a model hit has no texture coordinates
// in a game build (uv, bary 0, paintUv -1 -1).
typedef struct {
    MS_Hit hit;             // as MS_Raycast (the same object, point, normal and distance)
    int material;           // materials[] index the surface is drawn with; -1: a model slot's own material
    int face;               // boxes: 0..5 = +x -x +y -y +z -z (a turned box: its own axes); shapes: the
                            // part (MS_ShapePartName; faceUv and paintUv are 0..1 in it); models: -1
    int slot;               // models: the file's material slot of the triangle; boxes: -1
    int mesh, triangle;     // models: the file's mesh and the triangle in it; boxes: -1
    Vector2 faceUv;         // boxes: where on the face, 0..1 (before uv_faces); models: the texcoord
    Vector2 uv;             // where the albedo map is sampled: after uv_faces, uv_scale and
                            // uv_offset, before the wrap
    Vector3 bary;           // models: barycentric coordinates of the hit in the triangle
    Vector2 paintUv;        // the paint layer's coordinate (docs/painting.md 4.4, 6): 0..1 in the face
                            // (boxes, oriented as R3D's unit cube) or in the slot's paint domain
                            // (models: own UVs or the unwrap); -1 -1: a slot that needs an unwrap
    int paintEntry;         // the map's paint entry (`paint` statement) of this face / slot in
                            // `material`'s atlas, as the map lists them; -1: none
    float paintGrid;        // the paint grid `material` follows, texels per metre; 0: none (free
                            // density, docs/painting.md 17.1)
    Vector2 paintTexel;     // boxes on a grid: the hit in texels from the face's first grid cell (the
                            // texel is the rectangle's x + floor(.x), y + floor(.y); 17.6); else
                            // paintUv x the entry's w h (0 0 without an entry)
    int paintCellsW, paintCellsH;   // boxes on a grid: the cells the face covers (a new rectangle's
                            // least size); else 0
} MS_SurfaceHit;

// MS_Raycast, plus where on the surface it hit. False when nothing is hit (out->hit.obj.kind
// MS_OBJ_NONE). A model without texture coordinates is still hit, with uv 0 0 and slot set.
bool MS_RaycastSurface(const MS_Scene *scene, Vector3 origin, Vector3 dir, float maxDist, MS_SurfaceHit *out);

// How a brush combines with what the atlas holds (on the CPU, in straight-alpha sRGB bytes, as the
// map's paint is stored; coverage = the brush's alpha at the texel x the colour's alpha)
typedef enum {
    MS_PAINT_OVER = 0,      // source-over: the colour over what is there
    MS_PAINT_REPLACE,       // the colour replaces what is there where coverage > 0 (alpha included:
                            // a colour of alpha 0 makes the texels transparent)
    MS_PAINT_ERASE,         // back toward the map's own paint as loaded (transparent where it had none),
                            // in proportion to coverage
    MS_PAINT_MULTIPLY,      // the texel's colour x the brush colour (dirt, scorches): over transparent
                            // texels it paints the colour itself; alpha as MS_PAINT_OVER
} MS_PaintBlend;

// The footprint of a brush without a stamp image
typedef enum {
    MS_PAINT_DISC = 0,      // a disc, anti-aliased at its edge (none at a size of 1 to 2 texels)
    MS_PAINT_SQUARE,        // a square, rotated by MS_PaintBrush.rotation, texel-sharp on a paint grid
} MS_PaintShape;

// One paint: where it lands comes from the call, what it looks like from here. Zero-initialised it
// is a 0-size brush (paints nothing): set size and colour at least.
typedef struct {
    float size;             // the brush's width: metres along the surface, or texels when sizeInTexels
                            // (1 texel on a paint grid = exactly one grid cell)
    bool sizeInTexels;
    float rotation;         // degrees about the surface normal, counter-clockwise seen from outside. A
                            // stamp's up is world up laid into the surface (on a floor or a ceiling: world
                            // -z), its right up x the outward normal, whatever the surface's texel axes
                            // (squares and stamps)
    Color color;            // straight alpha; tints a stamp image (white = the image as it is)
    MS_PaintBlend blend;
    MS_PaintShape shape;    // without a stamp
    const Image *stamp;     // optional: an image stamped `size` wide, its aspect kept, centred on the
                            // point (any format; converted per call: keep it RGBA8 for speed). Not kept
                            // after the call. NULL: shape
} MS_PaintBrush;

// What a paint call did. The calls never fail silently: anything but MS_PAINT_OK changed nothing.
typedef enum {
    MS_PAINT_OK = 0,        // painted (or read)
    MS_PAINT_MISS,          // no surface at the point (MS_PaintAt), or the hit is out of date or empty
    MS_PAINT_OFF,           // the scene was loaded without MS_LoadOptions.runtimePaint
    MS_PAINT_NOT_PAINTABLE, // the surface can't take paint (the list at the top of this section)
    MS_PAINT_TOO_LARGE,     // the face needs more than 2048 texels along a side at its grid or density
    MS_PAINT_FULL,          // its atlas would pass 4096 x 4096, or runtimePaintBudgetMiB (logged once)
} MS_PaintStatus;

// Paints at a world point on a surface: finds the surface within 5 cm of `point` along `normal` (the
// surface's outward normal, as a hit gives it) and paints it there. Painting stays on that surface (a
// brush larger than the face is cut at its edges): to continue onto a neighbour, paint it too.
MS_PaintStatus MS_PaintAt(MS_Scene *scene, Vector3 point, Vector3 normal, const MS_PaintBrush *brush);
// The same at a hit the game already has from MS_RaycastSurface on this scene (no second raycast)
MS_PaintStatus MS_PaintHit(MS_Scene *scene, const MS_SurfaceHit *hit, const MS_PaintBrush *brush);
// The paint at a hit, straight alpha (the map's paint with the runtime paint over it; 0 0 0 0 where
// the surface has none). MS_PAINT_OK, or why there is nothing to read (*out is then 0 0 0 0)
MS_PaintStatus MS_PaintRead(const MS_Scene *scene, const MS_SurfaceHit *hit, Color *out);
// Takes every runtime paint away: the atlases' texels and the paint table back to what the scene
// loaded, the regions and atlases runtime paint added freed. The textures and the table are put back at
// once (call it from the thread that draws).
void MS_PaintClearRuntime(MS_Scene *scene);
// Uploads what the paint calls changed since the last commit (each atlas's changed rectangles, and
// the paint table when a region was added). MS_DrawGeometry calls it first; call it yourself to upload
// at a moment of your choice (a loading screen). Nothing to do: returns at once.
void MS_PaintCommit(MS_Scene *scene);

// What runtime paint holds and did. Zero in a scene loaded without runtimePaint.
typedef struct {
    int keys;                   // paint keys the load gave (every paintable face, part and slot)
    int paintableMaterials, refusedMaterials;   // materials compiled with the paint stage / refused
    int regions;                // regions runtime paint allocated (surfaces it gave a region to)
    int atlases, atlasesCreated;    // atlases it wrote into / created (materials without a map atlas)
    int growths;                // atlas growths (doublings) since the load or the last clear
    long long bytesAdded;       // memory it added against runtimePaintBudgetMiB (GPU + CPU copies)
    int paints;                 // paint calls that returned MS_PAINT_OK since the load or the last clear
    int lastCommitRects;        // rectangles the last commit uploaded (0: it had nothing to do)
    long long lastCommitTexels;
    double lastCommitMs;        // its CPU time (blend work happens in the paint calls, not here)
} MS_PaintRuntimeStats;
bool MS_GetPaintRuntimeStats(const MS_Scene *scene, MS_PaintRuntimeStats *out);

// The atlases runtime paint wrote into, for tests and debugging: i in 0..atlases-1 of the stats
typedef struct {
    int material;               // materials[] index; -1: a model slot's own material (file, slot)
    int file, slot;
    int width, height;          // its size now
    bool created;               // created by runtime paint (the material had no atlas)
    int regions;                // runtime regions in it
    const unsigned char *pixels;    // its texels now, straight-alpha RGBA8, width x height, row 0 at
                                // v = 0; valid until the next paint call, clear or unload
} MS_PaintRuntimeAtlas;
bool MS_GetPaintRuntimeAtlas(const MS_Scene *scene, int i, MS_PaintRuntimeAtlas *out);

// --- How large a surface's paint region is and where it goes in its atlas (monolith's
// docs/painting.md 5.1, 5.2, 17): the rules runtime paint sizes and packs its regions by
#define MS_PAINT_RECT_MIN   4       // a side of a region without a paint grid: 4 .. 2048 texels
#define MS_PAINT_RECT_MAX   2048    //   (on a grid: the cells a face covers, at most 2048)
#define MS_PAINT_ATLAS_MIN  256     // an atlas: a power-of-two square from 256, growing to 4096 x 4096
#define MS_PAINT_ATLAS_MAX  4096

// The paint grid (docs/painting.md 17): the grid material `material`'s paint texels lie on, texels per
// metre through the world origin: its `paint_grid`, else the map's `env paint.grid`; material -1 (a
// model slot's own material) the map's. 0: none (a free density applies: runtimePaintDensity for
// runtime paint).
float MS_PaintGridOf(const MS_Scene *scene, int material);
// Face `face` (0..5 = +x -x +y -y +z -z; a turned box: its own axes) of box `box` on a grid of `rho`
// texels per metre (17.2): the cells it covers along its u and v, and where its u = v = 0 corner lies
// in the first cell (0..1 texels). False when out of range or rho <= 0.
bool MS_BoxFaceCells(const MS_Scene *scene, int box, int face, float rho, int *w, int *h, Vector2 *offset);
// The albedo texture a model slot drawn with `material` (-1: its own) shows through its own UVs, when
// those UVs carry paint texel for texel (17.4: they pass the paint test, their texels are even, the
// texture is the material's albedo map at uv_scale 1 1, uv_offset 0 0): its size. False otherwise.
bool MS_PaintSlotTexels(const MS_Scene *scene, int material, int file, int slot, int *w, int *h);
// A region for faces `faces` (bit f: face f) of box `box` at `rho` texels per metre without a grid:
// the largest of the faces, each side ceil(rho x its edge), MS_PAINT_RECT_MIN .. MS_PAINT_RECT_MAX
void MS_PaintBoxRectSize(const MS_Scene *scene, int box, unsigned char faces, float rho, int *w, int *h);
// Part `part` of shape `shape`: its length along its part UV's u and v, metres (around a round side,
// up it or from a rim to a pole; a flat part: its sides)
void MS_ShapePartSize(const MS_Scene *scene, int shape, int part, float *su, float *sv);
// A region for parts `parts` (bit p: part p) of shape `shape` at `rho` texels per metre: per axis the
// longest of the parts times rho; without a grid each side MS_PAINT_RECT_MIN .. MS_PAINT_RECT_MAX, on a
// grid (`grid`) at least 1 and not clamped (a side past MS_PAINT_RECT_MAX can't be painted)
void MS_PaintShapeRectSize(const MS_Scene *scene, int shape, unsigned char parts, float rho, bool grid, int *w, int *h);
// Part `part` of shape `shape` at part UV `uv` (0..1, docs/painting.md 3.2): the point on the kind's true
// surface in the world, turned with the shape (0 0 0 when out of range)
Vector3 MS_ShapePartPoint(const MS_Scene *scene, int shape, int part, Vector2 uv);
// Slot `slot` of model instance `model`: its world area *A (m^2) and the share *a of its 0..1 paint
// domain its triangles cover (0 while the slot has no paint UVs). False when out of range.
bool MS_PaintSlotAreas(const MS_Scene *scene, int model, int slot, double *A, double *a);
// A free place for a w x h region in an atlas of *W x *H texels that holds the `n` rectangles rects[]
// (x y w h each): bottom-left on 4-texel cells, each rectangle keeping a 2-texel transparent border
// (the atlas's edges need none). *W, *H 0: a new atlas, the smallest power-of-two square from
// MS_PAINT_ATLAS_MIN that holds the region. Where it doesn't fit the atlas grows (its width doubles
// when it isn't wider than tall, else its height) up to MS_PAINT_ATLAS_MAX: *W *H are the size after,
// *x *y the place. False: no room even at MS_PAINT_ATLAS_MAX (or out of memory).
bool MS_PaintPack(const int *rects, int n, int *W, int *H, int w, int h, int *x, int *y);

#ifdef MONOLITH_EDITOR
// Editor: a live edit (MS_EditSetText) and a reload clear all runtime paint, as MS_PaintClearRuntime.
// Runtime paint never reaches MS_PaintAtlasProvide's images or a saved atlas: draw mode is refused in
// a scene loaded with runtimePaint (monolith's --runtime-paint).
#endif

#ifdef MONOLITH_EDITOR
// ======================================================================================
// Painting (editor: draw mode; docs/painting.md)
// ======================================================================================
// The triangles of a model's material slot, textures updated in place without a new scene version,
// and the paint layer: entries, atlases (provided from memory for paths that have no file yet) and
// model paint UVs. Where on a surface a ray hits: MS_RaycastSurface ("Runtime paint" above).

// The triangles of model file `file` drawn with its material slot `slot`: how many, then each
// one's three texture coordinates and model-space positions. False when out of range or the
// file has no texture coordinates.
int MS_ModelSlotTriangleCount(const MS_Scene *scene, int file, int slot);
bool MS_ModelSlotTriangle(const MS_Scene *scene, int file, int slot, int k, Vector2 uv[3], Vector3 pos[3]);
// k of MS_ModelSlotTriangle for triangle `triangle` of mesh `mesh` (MS_SurfaceHit's), in its slot
// (the mesh's material slot); -1 when out of range
int MS_ModelSlotTriangleIndex(const MS_Scene *scene, int file, int mesh, int triangle);

// Uploads rect (texels) of img (RGBA8, the texture's size) into every cached texture with this
// package path and regenerates their mipmaps; MS_TextureGeneration + 1 (scene->version is not
// changed). A material with alpha_cutoff > 0 or transparency that uses it also redraws the sun
// tiles and light shadows its objects reach. False if no texture of img's size has the path.
// (A provided image of another size than the cached texture makes the next live edit that loads
// the path load a texture of its size: an atlas that grew.)
bool MS_TextureUpdate(MS_Scene *scene, const char *rel, const Image *img, Rectangle rect);
// +1 on every MS_TextureUpdate (frame reuse keys on it)
unsigned int MS_TextureGeneration(const MS_Scene *scene);

// --- The paint layer (docs/painting.md 3-9). A material with paint keeps its shader, textures and
// draws; a last stage of its fragment shader composites its atlas over what it computed. Entries
// are the map's `paint` statements; atlases are package PNGs (straight alpha, RGBA8). A stroke is
// MS_TextureUpdate on the atlas path (premultiplied on upload).

// A paint entry (one `paint` statement), resolved against this load
typedef struct {
    int material;           // materials[] index; -1: a model slot's own material (atlas by file + slot)
    int line;               // map line of the statement
    int file;               // its map-text file (MS_Ref.file)
    MS_EntityId entity;
    MS_ObjRef obj;          // the box or model instance it resolved to (kind MS_OBJ_NONE: unresolved)
    unsigned char faces;    // boxes: bit f for each face +x -x +y -y +z -z sharing the rectangle; shapes:
                            // bit p for each part p (MS_ShapePartName); models: 0
    int slot;               // models: the slot; boxes: -1
    int x, y, w, h;         // the rectangle, texels of the atlas
    bool nearest;           // `paint own ... paint_filter nearest` (own materials only)
    bool active;            // drawn: the object draws those faces / that slot with the material, and
                            // the rectangle lies inside the atlas
} MS_PaintEntry;

int MS_PaintEntryCount(const MS_Scene *scene);
const MS_PaintEntry *MS_PaintEntryAt(const MS_Scene *scene, int i);    // NULL when out of range

// The atlas of a material (material >= 0), or of a model file's slot drawn with its own material
// (material -1, file and slot)
typedef struct {
    const char *rel;        // package path of the atlas PNG; NULL: the material has no `paint` key
    int width, height;      // of the loaded or provided image (0 x 0: none yet)
    bool nearest;           // paint_filter nearest
} MS_PaintAtlas;
bool MS_PaintAtlasOf(const MS_Scene *scene, int material, int file, int slot, MS_PaintAtlas *out);


// Straight-alpha pixels for an atlas path that the next MS_EditSetText (and any upload from
// memory) uses instead of the file, also while the file doesn't exist (a new or grown atlas).
// Copied (as RGBA8); img NULL forgets the path. Kept across live edits; dropped by a load or
// reload from disk and by MS_Unload. False when out of memory.
bool MS_PaintAtlasProvide(MS_Scene *scene, const char *rel, const Image *img);

// How model file `file`'s slot `slot` maps onto paint (docs/painting.md 4.5)
typedef enum {
    MS_PAINTUV_OWN = 0,         // its own UVs (all in 0..1, no overlap, texels even across the slot: 17.4)
    MS_PAINTUV_UNWRAP,          // the file's unwrap (its .paintuv sidecar, or a provided one)
    MS_PAINTUV_NEEDS_UNWRAP,    // own UVs overlap, repeat, are a palette or are missing, and there is
                                // no unwrap yet
    MS_PAINTUV_SKINNED,         // refused: the file is skinned (its bone channels are in use)
    MS_PAINTUV_INVALID,         // out of range or not loaded
} MS_PaintUvKind;
MS_PaintUvKind MS_ModelPaintUv(const MS_Scene *scene, int file, int slot);

// Triangle k of MS_ModelSlotTriangle with its paint UVs (own or unwrap) instead of its texture
// coordinates. False when out of range or the slot needs an unwrap.
bool MS_ModelSlotPaintTriangle(const MS_Scene *scene, int file, int slot, int k, Vector2 puv[3], Vector3 pos[3]);

// The mesh data of model file `file`'s mesh `mesh` as loaded (R3D's order; positions, texture
// coordinates, indices), for the editor's unwrap. False when out of range or not loaded.
bool MS_ModelMeshData(const MS_Scene *scene, int file, int mesh, R3D_MeshData *out);    // not owned

// An unwrap of a whole model file: the contents of its .paintuv sidecar (docs/painting.md 4.5), one
// entry per mesh of the file in R3D's order. A vertex of the unwrap is a copy of vertex source[k] of
// the mesh as loaded, with paint UV uv[2k], uv[2k + 1] (unorm16); triangles keep the mesh's order.
typedef struct {
    int slot, vertexCount, indexCount;
    unsigned int *source;
    unsigned short *uv;
    unsigned int *indices;
} MS_PaintUnwrapMesh;
typedef struct {
    int meshCount;
    MS_PaintUnwrapMesh *meshes;
    unsigned long long fileHash;    // FNV-1a 64 of the model file's bytes (a stale sidecar is ignored)
} MS_PaintUnwrap;
// The editor's unwrap of model file `file`, used by the next MS_EditSetText as if it were read
// from the sidecar. Copied; NULL forgets it. Same lifetime as MS_PaintAtlasProvide.
bool MS_PaintUnwrapProvide(MS_Scene *scene, int file, const MS_PaintUnwrap *u);
// The sidecar: written by the editor on save, read by the runtime at load (MS_PaintUnwrapFree it)
bool MS_PaintUnwrapWrite(const char *path, const MS_PaintUnwrap *u);
bool MS_PaintUnwrapRead(const char *path, MS_PaintUnwrap *out);
void MS_PaintUnwrapFree(MS_PaintUnwrap *u);
#endif

#ifdef MONOLITH_EDITOR
// ======================================================================================
// Package files and environment writers (editor: --export, --new-map)
// ======================================================================================

// Writes the scene's environment as format-2 `env` lines: every R3D_Environment field,
// sky.*, the ambientSky.* keys that are set, sun.*, shadow.size, shadow.cascades and the cache hints
// that are set. scene NULL = the built-in defaults (BuiltinEnvironment(), docs/map-format.md 2.5). For --new-map
// and export. Values are written so that they read back as the same floats.
bool MS_WriteEnvironment(const MS_Scene *scene, FILE *f);

// The variation data of a map that has variations (docs/variations.md 6.3), for --dump-scene: one line
// per variation, per rule (`swap`, `groupkey`, `varenv`, `varmaterial`) and per varied line (`varies`);
// diff: without map lines. Nothing for a map without variations. False when f has an error.
bool MS_DumpVariations(const MS_Scene *scene, FILE *f, bool diff);

// Files the loaded scene depends on, each once: [0] is the map file, then every imported map-text
// file, shader, texture, panorama and model file a statement references (in the order the parser
// reached them), as scene->root + the package-relative path written in the map. These are the
// files hot reload watches.
// Files a model file pulls in by itself (a .gltf's .bin and textures) are not listed.
int MS_DependencyCount(const MS_Scene *scene);
const char *MS_Dependency(const MS_Scene *scene, int index);   // NULL when out of range

// Checks the files a model file refers to (glTF buffers and images, OBJ material libraries
// and their texture maps) without importing it: each must stay inside `root` (a folder path
// ending in '/') and exist; references of 1024 bytes or more, control characters and
// absolute or URL references fail. modelRel: the model's path relative to root. False with
// the reason in MS_LastError(). The map loader runs this check for every model file of a map;
// --inspect-model runs it with the model's own folder as root before assimp reads anything.
bool MS_CheckModelReferences(const char *root, const char *modelRel);

// The range the map parser enforces for an `env` key (e.g. "volumetricFog.stepSize": >= 0.05):
// lo..hi, lo excluded when *loOpen. False if the key has no range. For tools that set
// environment values from elsewhere (monolith's --fx), so they can't do what a map can't.
bool MS_EnvKeyRange(const char *key, float *lo, float *hi, bool *loOpen);
#endif

// ======================================================================================
// Growable arrays and strings (plain heap memory: the runtime's own helpers, free to use;
// content-sized data is never a fixed array)
// ======================================================================================

// `arrayPtr` is the address of a `T *` with room for *cap elements of elemSize bytes. Makes
// room for at least `need` elements (the capacity doubles, at least 16; the new room is
// zeroed). False when out of memory or the size would overflow: the array is unchanged then.
bool MS_ArrayReserve(void *arrayPtr, int *cap, int need, size_t elemSize);
#define MS_RESERVE(arr, cap, need) ((need) <= (cap) || MS_ArrayReserve(&(arr), &(cap), (need), sizeof(*(arr))))
// Appends one zeroed element: a pointer to it (count + 1), or NULL when out of memory
#define MS_PUSH(arr, count, cap) (MS_RESERVE(arr, cap, (count) + 1) ? &(arr)[(count)++] : (void *)0)

// malloc'd copy of s (of its first n bytes for MS_StrNDup); NULL when out of memory
char *MS_StrDup(const char *s);
char *MS_StrNDup(const char *s, size_t n);

#endif
