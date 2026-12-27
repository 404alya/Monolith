# Compiled maps

Short version for people: [docs-simple/export.md](../docs-simple/export.md).

A map's source is its text file, `<name>.map` ([map-format.md](map-format.md)), with the files it imports, if any (§2.10 there). The editor, hot reload, requests and manual edits all work on that text. Programs that only play a map (an export, the game-style examples) load a **compiled map** instead: `<name>.mapb`, a binary file with the scene already parsed. monolith writes it (`monolith --compile <out> --map <path>`, and `--export` does it for you). The scene runtime of a game build has no text parser at all: it reads fixed-size records into the scene's arrays, checks them, and continues with the same load steps as a text load (models, colliders, entities, GPU upload), so the scene renders the same pixels.

Code: `runtime/monolith_scene.c`, region "Compiled maps" (records, `ReadCompiled`, `WriteCompiled`) and `MS_Compile`; `--compile` in `src/main.c`. Tests: `./build.sh test compiled`, `./build.sh test export_strip`. Sizes for scale: the monolith map's 2.0 MB of text compiles to 2.7 MB (52,244 boxes once its `repeat` lines are expanded, 291 lights), `pine_forest`'s 133 kB to 108 kB.

## 1. What is stored, what is computed at load

The compiled file holds what the text parser produces, before anything that depends on the GPU, the model files or load options:

| Stored | Computed at load (both inputs, same code) |
|---|---|
| boxes, already expanded from `repeat` / `stairs` / `waffle`, each with its `MS_Ref` (line, file, statement, group, material, copy, part); a turned box (`rot`) as written, its corners before the turn | the default viewpoint made from the spawn (when the map has none), the sun light, `shadowSizeOverride` / `shadowRangeOverride` |
| box turns: the rotation of each turned box | a turned box's record (centre, size, axes) and its world AABB, which becomes its entry in the box list (the parser's own code, `TurnedBoxMake`) |
| materials (every key the map can set, shader and texture paths, uniforms, samplers, `wrap`, `inherit`, `instanced`, the map lines of the keys and their files) | model bounds, `origin` shifts, transforms and colliders (they need the model file) |
| groups, model files, model instances (as written: position, rotation, scale, origin, collide boxes in model space, slot materials, shadow) | the collider list and its BVH, the scene bounds |
| lights (as the parser leaves them: direction normalised, defaults filled in, clip box shifted) | entities (ids come from the stored statement keys) |
| the environment: every `env` key with its final value | hidden box faces, the per-cell meshes, every GPU object |
| spawn, viewpoints, the map format version (3) | |
| paint entries (`paint` lines), each resolved to its box or model instance; a material's paint atlas, `paint_filter` and `paint_grid` (the map's `paint.grid` is an env key) | which entries draw (the atlas sizes, the model files' slots and UVs, a box face's grid cells: [painting.md](painting.md) §4.2, §17.2), the paint keys and their table (a face's extent on the grid), the paint shaders, the models' paint meshes |
| one key per statement (its `id`, or the implicit key from its text) | |
| each `group` statement's `id` and `pivot`; each copy of a line's `pivot` (as written) and `movable` flag | every pivot resolved to a world point, the group records (one per name), the units of `movable` lines ([movable-objects.md](movable-objects.md)) |
| the dependency list (every file the map references, also the files model files name) | |
| the source file's name, size and FNV-1a 64 hash; every map-text file the map was compiled from (the main file and each imported one: name, size, hash, the import line that reached it) | |
| the variations ([variations.md](variations.md)): the declarations, `only` / `except`, each varied line's records per variation (resolved: what the line makes there), the `in … env` values, each material as it is in a variation, the swaps and group keys (the map as written stays in sections 1–24) | the records of the variation the scene loads in (`ResolveVariation`: the same code for both inputs), what `only` / `except` leave out, what differs per entity (`MS_EntityVaries`) |

**Not stored: `note` lines** ([map-format.md](map-format.md) §2.11). They are text for whoever edits the map, never part of a game: `WriteCompiled` skips them and the layout has no record for them, so a compiled map holds no note and no note text, and the same map with and without its notes compiles to the same records (only the source hash in the header, which is the text's, differs). A compiled load has no notes (`MS_Scene.notes` exists only in editor builds anyway). Adding notes needed no `CM_VERSION` bump.

**Not stored: the `main-cap` line** ([map-format.md](map-format.md) §2.10). It is the main file's line limit for the tools that measure map text, so, like a note, it has no record: a map with the line compiles to the same records as with a comment in its place (only the text's size and hashes, in the header and the sources section, differ). No `CM_VERSION` bump.

**One compiled file per map.** A map whose text is split over several files (imports) compiles into one `<name>.mapb` that holds the whole map, every imported file flattened into it: there is never a `.mapb` per part, and the reader needs nothing from the text files to load it. Each line a record names is a (file, line) pair, the file an index into the `sources` section (0 = the main file), so messages after the load still name the right file and line. Only `MS_CompiledSource` reads the text files, to tell whether the compiled file is out of date.

Values are copied bit for bit (floats as their IEEE bits, `-0` stays `-0`), so a scene loaded from the compiled file is identical to the scene loaded from the text: the same box list, the same entity ids, the same image. The derived data in the right column is cheap or depends on the GPU load; storing it is a possible follow-up once the load time has been measured.

## 2. File layout

Little-endian only, every field a fixed-width integer or an IEEE-754 `float`, every record a multiple of 4 bytes, every section starting at a multiple of 8. All offsets are from the start of the file.

**Header** (64 bytes, at offset 0):

| Offset | Type | Field |
|---|---|---|
| 0 | `u8[8]` | magic `89 4D 41 50 42 0D 0A 1A` (`\x89MAPB\r\n\x1a`: not text, and catches a file mangled by newline conversion) |
| 8 | `u32` | binary-format version, `MS_COMPILED_VERSION` (21; see *Versions* below). Separate from the map format version `MS_FORMAT_VERSION`; bumped whenever a record or section changes |
| 12 | `u32` | header size (64) |
| 16 | `u32` | byte-order tag `0x01020304` (a big-endian reader sees `0x04030201` and refuses the file) |
| 20 | `u32` | map format version of the source (`MS_FORMAT_VERSION`, 3) |
| 24 | `u32` | section count (41) |
| 28 | `u32` | offset of the section table |
| 32 | `u64` | file size in bytes (a truncated file fails here) |
| 40 | `u64` | FNV-1a 64 of the source `.map` bytes (the main file; `sources[0]` repeats it) |
| 48 | `u64` | size of the source `.map` in bytes |
| 56 | `u32` | the source's file name (string offset, e.g. `forest.map`: a plain file name next to the compiled file) |
| 60 | `u32` | flags (0) |

**Section table**: one 16-byte entry per section, `{ u32 id; u32 offset; u32 count; u32 recordSize; }`. Each id appears once. The record size must equal the reader's: a different size is a different format version. An unknown id is an error (an older runtime can't know what it would have meant).

**Sections** (id, record, size in bytes):

| Id | Section | Record | Bytes |
|---|---|---|---|
| 1 | strings | the string table: NUL-terminated UTF-8, `count` bytes, first byte and last byte `0` | 1 |
| 2 | boxes | `f32 min[3], max[3]; i32 line, file, prim, group, material, copy, part` | 52 |
| 3 | groups | `u32 name` | 4 |
| 4 | materials | names and paths (`name`, `shader`, `maps[4]`: albedo, normal, orm, emission), `i32 line, shaderLine, mapLine[4]`, `i32 file, shaderFile, mapFile[4]` (the files of those lines: a material can get keys in several files), `u8 albedo[4], emission[4]` (RGBA), `f32 emissionEnergy, normalScale, occlusion, roughness, metalness, specular, uvScale[2], uvOffset[2], alphaCutoff`, `i32 cull, transparency, blend, priority, wrap`, `u32 inherit, unlit, instanced`, `u32 uniformFirst, uniformCount, samplerFirst, samplerCount`, `u8 uvFaces[6], filter, pad` (the box face layout `uv_faces`, a cell per face +x −x +y −y +z −z, all 255 = none; `filter` 0 trilinear, 1 nearest; `pad` 0), `paint` (the paint atlas path, `paint`, or none), `u8 paintFilter, pad2[3]` (`paint_filter` 0 trilinear, 1 nearest; padding 0), `u32 noPrepass` (`prepass off` = 1, else 0), `f32 drawDistance` (`draw_distance` in m, 0 = auto, −1 = off), `f32 paintGrid` (`paint_grid` in texels per metre: −1 = not set, the map's `env paint.grid` applies; 0 = none; else 1..1024), `u32 noCollide` (`collide off` = 1, else 0), `i32 paintLine, paintFile` (the `paint` key's line and file; 0 0 without one), `u32 noShadow` (`shadow off` = 1, else 0), `i8 paintRuntime, u8 pad3[3]` (`paint_runtime`: 1 on, 0 off, −1 = not set, the map's `env paint.runtime` applies; padding 0) | 220 |
| 5 | uniforms | `u32 name, count; f32 v[4]` | 24 |
| 6 | samplers | `u32 name, path; i32 line, file; u32 data` (1 = `data_sampler`) | 20 |
| 7 | lights | `u32 type; f32 position[3], direction[3]; u8 color[4]; f32 energy, specular, range, falloff, inner, outer, fogEnergy; u32 shadow, clip; f32 clipMin[3], clipMax[3]; f32 depthBias, slopeBias; i32 ref[7]` | 128 |
| 8 | viewpoints | `u32 name; f32 eye[3], target[3]` | 28 |
| 9 | model files | `u32 path; i32 line, file` (the line that first names it) | 12 |
| 10 | models | `i32 file; f32 position[3], rotationDeg[3], scale[3]; u32 origin, collide, castShadow; i32 colliderFirst, colliderCount, slotFirst, slotCount; i32 ref[7]` | 96 |
| 11 | model colliders | `f32 min[3], max[3]` (model space, `collide box`) | 24 |
| 12 | model slots | `i32 slot, material` (`material.N`) | 8 |
| 13 | statements | `u32 key` (by statement index, `MS_Ref.prim`) | 4 |
| 14 | environment | `u32 key` (string: the `env` key, e.g. `fog.density`), `u32 type`, `u32 value[6]` | 32 |
| 15 | spawn | one record: `u32 hasSpawn; f32 feet[3], yawDeg, pitchDeg` | 24 |
| 16 | dependencies | `u32 path` (package-relative) | 4 |
| 17 | box turns | `u32 box; f32 rotationDeg[3]` (yaw, pitch, roll as written): one record per turned box, sorted by box, each box at most once | 16 |
| 18 | paint | `u32 material` (`0xFFFFFFFF`: the model slot's own material), `u32 kind` (0 a box, 1 a model instance, 2 a shape), `u32 object` (index into boxes, models or shapes), `u32 facesOrSlot` (a box: bit f for face f, +x −x +y −y +z −z; a shape: bit p for part p, `MS_ShapePartName`; a model: the slot), `u32 x, y, w, h` (texels of the atlas), `u32 filter` (`paint own … paint_filter`: 0 trilinear, 1 nearest; 0 for a material's entry), `i32 line, file`: one record per `paint` line in map order, also the ones that don't draw | 44 |
| 19 | sources | `u32 path; i32 importFile, importLine; u32 pad; u64 size, hash`: every map-text file the map was compiled from, `[0]` the main file (its name, size and hash equal the header's; `importFile` −1, `importLine` 0), then each imported file in the order the parser first reached it (`path` package-relative as normalised, a `.map` file, each once; `importFile` an earlier source, `importLine` ≥ 1: the `import` line that reached it); `size` at most 4 MB; `pad` 0 | 32 |
| 20 | fog zones | `f32 min[3], max[3], fade; u32 set; f32 density, start, end, skyAffect; u8 color[4]; f32 sunEnergy; u8 sunColor[4]`: one record per `fogzone` line in map order; `set` says which values the line gives (bit 0 `fog.density`, 1 `fog.color`, 2 `fog.start`, 3 `fog.end`, 4 `fog.skyAffect`, 5 `sun.color`, 6 `sun.energy`; the other values 0), `color` and `sunColor` sRGB RGBA. The reader checks them as the parser does (box within the coordinate limit, min ≤ max, `fade` ≥ 0, at least one known bit, each value in its `env` key's range) | 60 |
| 21 | barriers | `f32 min[3], max[3], rotationDeg[3]; i32 line, file, prim, group, material, copy, part`: one record per `barrier` copy (after `repeat`) in map order, the box **as written** (corners ordered) and its rotation (0 0 0: not turned); the reader rebuilds the world AABB and the turned shape with the parser's code (bits as a text load) and checks finite ordered corners, a finite rotation, the reference (`material`: the `use` active at the line) and map order; barriers count toward the object cap | 64 |
| 22 | shapes | `u32 kind; f32 min[3], max[3], rotationDeg[3]; i32 line, file, prim, group, material, copy, part`: one record per `shape` copy (after `repeat`) in map order: its kind (`MS_ShapeKind`, 0..5: cube sphere cylinder cone capsule plane), the box **as written** (the box a `block` with the line's numbers makes, corners ordered) and its rotation (0 0 0: not turned); the reader rebuilds the record (world AABB, turned shape, the collider's shape) with the parser's code (bits as a text load) and checks a known kind, finite ordered corners with x and z sizes > 0 and a y size > 0 (a plane: 0), a finite rotation, the reference (`material`: the `use` it is drawn with) and map order; shapes count toward the object cap. Stored as the box rather than the centre and size the design note sketched (64 bytes), so the rebuilt floats are the parser's bit for bit | 68 |
| 23 | group info | `i32 id, line, file; u32 form; i8 sign[3]; u8 pad; f32 point[3]`: one record per `group` statement, parallel to section 3: its `id n` (0 = none; [movable-objects.md](movable-objects.md) §1.3), its line and file, its `pivot` as written (`form`: `MS_PivotForm`, 0 = none, 1 `pivot x y z`, 2 center, 3 face, 4 edge, 5 corner; `sign`: −1 / 0 / +1 per axis of a relative form; `point`: the point of `pivot x y z`, else 0 0 0; `pad` 0). The reader checks a valid pivot (as many signs as the form names axes, a finite point only for form 1), an id no statement key has, one id per name and one name per id, one pivot per name (statements of one name may repeat the same) | 32 |
| 24 | pivots | `u32 stmt, copy, form; i8 sign[3]; u8 movable; f32 point[3]`: one record per copy (after `repeat`) of an object line that writes `pivot` or `movable`, sorted by statement, then copy, each at most once: the pivot as written (as in section 23; `point`: `pivot x y z` with the copy's `repeat` shift, the parser's float math), `movable` 0 or 1. Stored as written, not resolved: a model's relative pivot needs its file's bounds, which a compile (a `noGpu` load) doesn't have, so the load resolves every pivot (both inputs, the same code). The reader checks a statement in range that makes no light, the order, a valid pivot, `movable` 0 or 1, and at least one of the two | 28 |
| 25 | variations | `u32 name; i32 parent, line, file`: record *i* is variation *i* ([variations.md](variations.md)); record 0 is variation 0 (its name `base` unless the map names it with `variation 0 "<name>"`; parent −1; line 0 when unnamed), each other's `parent` lower than *i* (0 for a top-level one), its line in the main file (file 0). Empty for a map without variations; else at least two records. The reader checks unique non-empty names, the parents and the lines | 16 |
| 26 | variation lists | `u32 variation`: the variations `only` / `except` name (section 31 points into it); each < the variation count | 4 |
| 27 | variation environment | `u32 variation; u32 key, type, value[6]; i32 line, file`: an `in "<v>" env` value: the env record of section 14 with its variation (not 0) and line (main file). Read as section 14's into a scratch environment (`CheckEnvValue`), each key once per variation, never `shadow.size` or `shadow.cascades` | 44 |
| 28 | variation materials | `u32 variation, material; i32 line, file` + a section 4 record: material *m* as it is in variation *v* (the `in "<v>" material` keys of *v*'s chain applied to the map's material, parents first), one record per (variation, material) whose variation itself gives the material keys, sorted by variation, then material; its uniforms and samplers follow the map's in sections 5 and 6 (the reader checks that every uniform and sampler record belongs to one material after this section); its name is the map material's | 236 |
| 29 | swaps | `u32 variation, group, from, to; i32 line, file`: `in "<v>" [group "<g>"] swap "<from>" "<to>"`; `group` a group name's string offset, `0xFFFFFFFF` for the map-wide form; materials of the map, different, each swapped once per variation and group | 24 |
| 30 | group keys | `u32 variation, group, set, shadow; i32 material, line, file`: one record per (variation, group) with `in "<v>" group "<g>" shadow` / `material` keys: `set` bit 0 shadow (`shadow` 1 = on), bit 1 material (`material` its index, else −1). The group exists and has a model or light (shadow) or a box, shape or model (material) | 28 |
| 31 | presence | `u32 what, index, kind, listFirst, listCount`: `only` (kind 1) / `except` (2) on statement `index` (what 0) or on fog zone `index` (what 1, its index among the `fogzone` lines), naming the variations of section 26's `[listFirst, listFirst + listCount)`; sorted by what, then index; no variation twice or inside another in one list | 20 |
| 32 | variant statements | `u32 variation, stmt; u32 first[8], count[8]; u32 keys; i32 line, file`: the records of statement `stmt` in variation `variation` (a variation that writes a `variant` on the line; its parents' variants applied first), per kind (box, model, light, shape, barrier, fog bank, probe, pivot) a range of sections 33–37, 43, 45 and 38, each kind's ranges consecutive in record order; `keys` the `VK_*` bits of the keys its variants set (1 numbers, 2 rot, 4 scale, 8 origin, 16 model file, 32 shape kind, 64 collide, 128 material, 256 shadow, 512 a light's look, 1024 biases, 2048 pivot: a group key yields to a key the line's variant set). Sorted by statement, then variation; as many boxes, models, lights, shapes, barriers, fog banks and probes as the line makes; only for a variation the line is there in | 84 |
| 33 | variant boxes | section 2's layout (a turned one as written, its turn in section 39) | 52 |
| 34 | variant models | section 10's layout; their `collide box` boxes and slots are in sections 11 and 12 with the map's | 96 |
| 35 | variant lights | section 7's layout | 128 |
| 36 | variant shapes | section 22's layout | 68 |
| 37 | variant barriers | section 21's layout | 64 |
| 38 | variant pivots | section 24's layout | 28 |
| 39 | variant box turns | section 17's layout (`box`: an index into section 33) | 16 |
| 40 | sky light | `u32 dim[3], outBytes, edgeBytes, pad; u64 key, hash`: the sky-visibility volume (`env skyLight.*`) baked when the map was compiled, at most one record (none for a map without sky light): its size in voxels, the fingerprint of everything it was baked from, the packed bytes of its values and of its edge words, and the FNV-1a 64 of those bytes | 40 |
| 41 | sky light bytes | the packed volume, `count` bytes: `outBytes` of values, then `edgeBytes` of edge words (see *Stored sky light*) | 1 |
| 42 | fog banks | `f32 position[3], size[3], rotationDeg[3]; u8 color[4]; f32 density, softness, noise, noiseSize, drift[3]; i32 line, file, prim, group, material, copy, part`: one record per `fogbank` copy (after `repeat`) in map order, with the defaults filled in. The reader checks every number against the parser's ranges, the reference and the order | 96 |
| 43 | variant fog banks | section 42's layout | 96 |
| 44 | probes | `f32 position[3], size[3], rotationDeg[3], eye[3], fade; i32 line, file, prim, group, material, copy, part`: one record per `probe` copy (after `repeat`) in map order, with the defaults filled in. The reader checks as for fog banks, and that the eye lies in the box | 80 |
| 45 | variant probes | section 44's layout | 80 |

**Stored sky light** (sections 40 and 41): baking the volume takes seconds on a large map, unpacking it a few tens of milliseconds. Each byte is compared with the one a z slice before it (0 in the first slice); the packing alternates between a count of equal bytes and a count of others followed by those bytes (counts: 7 bits a byte, the lowest first, the top bit set while more follow). At load the runtime works out the fingerprint of its own scene (the bake's version, the volume's region, size and voxel, and every box it sees): when it equals `key` the stored volume is used, otherwise (another variation, objects made movable, a GPU with a smaller 3D texture limit) the volume is baked as from text. `skyLight.floor` and `skyLight.full` aren't part of it. The bytes are checked against `hash` when they are unpacked for the GPU; damaged ones are logged and the volume is baked. The volume is the last thing in the file, so a map without sky light is the same but for two empty table entries. A volume that would take the file over its size cap, or longer than 16 384 voxels on an axis, is left out.

**Turned boxes:** for a box with a box turn record, its `boxes` record holds the box **as written** (the two corners before the turn, ordered), not its world AABB; the reader rebuilds the turned-box record (centre, size, axes) and the AABB with the parser's own code, so the bits match a text load. Every other box is stored as its corners.

**Versions:** the reader reads exactly one binary-format version, 22, and only files compiled from the current map format (3); the writer writes the same. Any other file is refused and nothing is loaded:

- another binary-format version: `compiled map version 21; this runtime reads compiled map version 22: compile the map again`;
- compiled from an older map format (every file an earlier monolith wrote): `compiled map of map format 3; this runtime reads map format 4: compile the map again`;
- compiled from a newer map format: `compiled map of map format 4 is newer than this runtime (3): update monolith`.

**Version history** (the versions before 7 are in the git history of this file and of `CM_VERSION`):

- 22 (2026-12-27, reflection probes, [reflection-probes.md](reflection-probes.md)): the new sections 44, `probes`, and 45, `variant probes`; variant statements (section 32) gain the kind probe before pivot (76 → 84 bytes). Every existing `.mapb` must be compiled again.
- 21 (2026-12-27, fog banks, [fog-banks.md](fog-banks.md)): the new sections 42, `fog banks`, and 43, `variant fog banks`; variant statements (section 32) gain the kind fog bank before pivot (68 → 76 bytes). Every existing `.mapb` must be compiled again.
- 20 (2026-12-24, stored sky light): the new sections 40, `sky light`, and 41, `sky light bytes`. Sections 1–39 keep their layouts. Every existing `.mapb` must be compiled again.
- 19 (2026-12-17, runtime paint's opt-out, [painting.md](painting.md) §19.1): materials gain `i8 paintRuntime, u8 pad3[3]` at the end (`paint_runtime`; 216 → 220 bytes, a variation material 232 → 236). The map-wide `env paint.runtime` needs no layout change (an env record by name). Every existing `.mapb` must be compiled again.
- 18 (2026-12-13, sun keys in fog zones, [map-format.md](map-format.md) §2.5): fog zone records (section 20) gain `f32 sunEnergy; u8 sunColor[4]` at the end (52 → 60 bytes) and the bits 5 `sun.color` and 6 `sun.energy`. Every existing `.mapb` must be compiled again.
- 17 (2026-12-09, map variations, [variations.md](variations.md) §5): the new sections 25–39 (the variations, their lists, environment values, materials, swaps, group keys, `only` / `except`, the variant statements and their records). Sections 1–24 keep their layouts and hold the map as written: a map without variations writes them byte for byte as before, the new sections empty. Deviations from the design note's table: presence records name a statement or a fog zone (`what, index`: fog zones have no statement; 20 bytes, not 16), variant statements carry `keys` (68 bytes, not 64), a variation material is 232 bytes (the material record is 216). Every existing `.mapb` must be compiled again.
- 16 (2026-12-05, pivots, group ids and movable objects, [movable-objects.md](movable-objects.md)): the new sections 23, `group info` (each `group` statement's id, line and pivot), and 24, `pivots` (the copies of lines with `pivot` or `movable`). Every existing `.mapb` must be compiled again.
- 15 (2026-11-27, shapes, [map-format.md](map-format.md) §2.1 *Shapes*): the new section 22, `shapes`, one record per `shape` copy; paint entries take kind 2 (a shape, `facesOrSlot` its part bits). Every existing `.mapb` must be compiled again.
- 14 (2026-11-27, barriers, [map-format.md](map-format.md) §2.1 *Barriers*): the new section 21, `barriers`, one record per `barrier` copy. Every existing `.mapb` must be compiled again.
- 13 (2026-11-25, fog zones, [map-format.md](map-format.md) §2.5): the new section 20, `fog zones`, one record per `fogzone` line. Every existing `.mapb` must be compiled again.
- 12 (2026-11-22, materials that cast no shadow): materials gain `u32 noShadow` at the end (`shadow off`; 212 → 216 bytes). Every existing `.mapb` must be compiled again.
- 11 (2026-11-22, light shadow biases): lights gain `depthBias, slopeBias` after `clipMax` (-1 = R3D's default for the type; 120 → 128 bytes). Every existing `.mapb` must be compiled again.
- 10 (2026-11-21, imports, [map-format.md](map-format.md) §2.10): every line gets its map-text file: `ref` gains `file` after `line` (boxes 48 → 52, lights 116 → 120, models 92 → 96 bytes), materials gain `file, shaderFile, mapFile[4]` after the lines and `paintLine, paintFile` at the end (180 → 212; the paint key's line was the material's first line before), samplers, model files and paint entries a `file` after their `line` (16 → 20, 8 → 12, 40 → 44); the new section 19, `sources`, lists the map-text files. Every existing `.mapb` must be compiled again.
- 9: the layout before 10 (`noCollide` on materials).
- 8 (2026-11-21, the paint grid, [painting.md](painting.md) §17): materials gain `f32 paintGrid` (record 172 → 176 bytes). The map-wide `env paint.grid` needs no layout change (an env record by name).
- 7: the layout above without `paintGrid`.

A compiled map is build output, so the way out is always to compile the `.map` again (`--compile`, or `--export`), after migrating the text if it is an older format ([map-format.md](map-format.md) §1.3). A change to the layout always comes with a new version: the version, not a check in the code, is what tells a reader whether it can read a file.

`ref[7]` is `MS_Ref` in its field order (line, file, prim, group, material, copy, part). Every `file` field is an index into the `sources` section (0 = the main map file). A string field holds an offset into the string table; `0xFFFFFFFF` means none (a material without a shader). Every name and path is stored once. Unused bytes are zero.

**Environment values** are stored by key name rather than by position, so the key tables can grow or be reordered without breaking compiled files. The value words by type: float and degree keys one `f32` (degree keys hold the radians the parser computed), integers one `i32`, switches 0 / 1, colours four words 0–255, vectors 3, quaternions 4, boxes 6 (`min`, then `max`), enums their index, paths a string offset. The compiler writes every key with its final value (built-in defaults included), except the optional ones the map didn't set (`shadow.home`, `fogCache.region`, `sky.sunDirection`, unset `ambientSky.*`, an empty `sky.panorama`). The reader starts from the built-in environment and applies the records, which gives the same environment as the text parser.

The records are defined once, in `runtime/monolith_scene.c` (region "Compiled maps"). The file's version is what guards the layout: any change to a record (a field added, removed, resized or moved, even one that keeps the size), to a section or to a stored value type bumps `CM_VERSION`, and the reader refuses every other version and sections whose record size differs.

**Deterministic output:** the same map gives byte-identical compiled files: records in map order, strings in first-use order, no timestamps, padding zeroed. (The stored sky light is worked out in floating point, so another compiler's build of monolith may round single voxels differently; one build always writes the same bytes.)

## 3. The reader checks everything first

A compiled file is input like any other. Before it trusts a byte, the reader checks:
- the magic, the binary-format version and the map format version, the byte-order tag, the header size, the file size against the real size, and a size cap (`MS_MAX_COMPILED_BYTES`, 256 MB);
- the section table: every section inside the file, aligned, known, once, with the expected record size; counts against `MS_MAX_OBJECTS` (boxes + models + lights, then with barriers and shapes as they are read, model collision boxes, and every other list);
- every string offset inside the table, the table NUL-terminated, no control characters in a name or path;
- every index in range: `MS_Ref` group / material / statement / file (and every other line's file: a source), a model's file, slot and collider ranges, slot materials; each material's uniforms and samplers follow the previous material's (no shared ranges, which would let a small file make the reader allocate a lot);
- every float finite, and the checks the parser makes on the same values (exactly those: a file the parser could have produced always loads): box corners ordered with finite sizes, box turns in range (box < box count), strictly increasing, with finite angles that are not all 0 and a turned box whose centre, size and AABB stay finite, a material's paint atlas a path inside the package that exists, its `paint_filter` 0 or 1, its `paintGrid` −1, 0 or 1..1024 and its `paintRuntime` −1, 0 or 1 (padding 0), paint entries naming a material with a paint atlas (or a model slot's own material, then a model), a box with faces 1..63, a shape with part bits of its kind (at least one) or a model with a slot, made by a line with an explicit `id`, a rectangle of at least 1 × 1 texel, `paint_filter` only on own entries, no two rectangles of one atlas sharing a texel and no face or slot of an object in two entries of one material (the parser's own check, `PaintConflict`), a material's `uv_faces` none or a layout the parser accepts (cells 0..5, every number up to the largest used, on a material with `uv_scale 1 1` and `uv_offset 0 0`) and its `filter` 0 or 1, spawn and viewpoint positions within ±1 000 000 m (light positions only finite: `repeat` may shift them past the limit), model scale > 0, a point light without a direction and the others with a unit one, spot `inner <= outer`, a light clip box ordered and not flat, viewpoint eye ≠ target, the `env` checks (`CheckEnvValue`, the parser's own function: ranges, `shadow.size`, `shadow.cascades`, sky sizes, non-zero sun and sky directions), enum values, integer ranges;
- every path package-relative (no absolute path, drive letter, backslash or `..`; the parser's own check), and the file present;
- the sources: at least one, `[0]` the header's source (name, size, hash, no import line), the others what an `import` line can name (a normalised package path, each file once, reached from a line of an earlier source, at most 4 MB; the editor build also checks that it names a `.map` file: a game build reads no map text, and its runtime holds no `.map` name at all, `./build.sh test export_strip`);
- material 0 named `default`, statement keys unique and not 0, boxes, models, lights, barriers and shapes in map order, a map that makes at least one box, model or shape.

A file that fails any check is rejected with `<file>: <message>` (for example `forest.mapb: compiled map: section 'boxes' lies outside the file`, or `forest.mapb: compiled map version 10; this runtime reads compiled map version 9: compile the map again`) and nothing is loaded; a bad file never crashes the reader. Errors found later in the load (a texture that won't load) name the source map and line, as for a text load: `forest.map:41: cannot load the texture "textures/bark.png"`.

## 4. API and detection

- **`MS_Load`** (unchanged signature) tells the two inputs apart by the file's **magic**, not by its extension:
  - a file: compiled if it starts with the magic; otherwise a text map (editor builds only: a game build reports that it reads only compiled maps);
  - a package folder, game build: `<name>/<name>.mapb`, else the folder's only `.mapb`; a folder that has only a `.map` gets a clear error saying it needs compiling;
  - a package folder, editor build: `<name>.map` first (the text is the source), then the same rules for `.mapb`.
- **`bool MS_Compile(const char *mapPath, const char *outPath)`** (editor builds; `monolith --compile <out> --map <path>`; false with `file:line: message` in `MS_LastError()`): parses the text, writes the compiled bytes, runs the rest of a `noGpu` load as the package check (model files included), reads the bytes back as a game would, then writes `<out>.partial` and renames it, so a failed compile never leaves half a file. Paths inside stay package-relative, so `<out>` belongs in the package folder or a copy of it.
- **`MS_SourceState MS_CompiledSource(const MS_Scene *scene, const char **sourcePath)`** (editor builds): `MS_SOURCE_TEXT` (loaded from text), or for a compiled scene `MS_SOURCE_CURRENT` / `MS_SOURCE_STALE` / `MS_SOURCE_MISSING`, comparing the stored hash and size of every map-text file it was compiled from (the `sources` section) with the files in its package: stale when any of them changed, missing when one is gone and none changed (`*sourcePath`, when given: the main map text's path). A stale compiled file loads with a warning in the editor and the dumps; `--export` refuses it, and exports a current one from its text.
- In editor builds a compiled scene has no map text (`MS_GetLine` / `MS_LineText` return nothing; `MS_MapFileCount` / `MS_MapFileAt` list the files it was compiled from, with their hashes and sizes), its `hash` is the compiled file's, and its dependencies are the compiled file plus the stored list, so hot reload watches the right files. Manual edits and requests need the text and refuse a compiled map.
- `MS_SetInitHints` and `noGpu` peek loads work on compiled files as on text.

`--export` writes `<name>/<name>.mapb` next to the copied `<name>.map` and checks that it loads; the exported `viewer.c` opens the package folder and so the compiled map. `./build.sh examples` compiles the scene of each game-style example (`01_minimal`, `02_existing_project`, `05_entities`) with `build/linux/monolith`.

## 5. The two builds

| | editor build (`-DMONOLITH_EDITOR`: monolith, `03_live_editing`) | game build (exports, `01_minimal`, `02_existing_project`, `05_entities`) |
|---|---|---|
| reads | text and compiled | compiled only |
| text parser (tokenizer, statements, `repeat`, model-file reference scan) | yes | **not compiled in** (`--export` removes it) |
| compiled-file writer | yes (`MS_Compile`) | no |
| compiled-file reader | yes | yes |

A new statement that only makes boxes needs no format change (boxes are stored expanded), and neither does an `env` key of an existing type (keys are stored by name). Anything else the parser stores (a new field or kind of object, a new value type) needs a compiled record or field and a bump of `MS_COMPILED_VERSION` (`CM_VERSION` in the code); older compiled files are then rejected with a message to recompile.

The model-file reference check (glTF URIs, OBJ material libraries and their textures must stay inside the package and fit R3D's importer path buffer) is part of the text parser, so it runs when a map is compiled and exported, not when a game loads the compiled file. A game trusts the model files it ships with, as it trusts its own executable.

## 6. Tests

- Round trip: every map in `maps/`, `tests/models`, `tests/rotated` (turned boxes) and `tests/imports` (imports: one `.mapb` for the whole map, which loads with the `parts/` folder gone) compiled into a copy of its package (twice: byte-identical; the Windows build writes the same bytes), then `--dump-boxes`, `--dump-scene`, `--dump-entities` (all but the `map "<path>"` line) and every viewpoint's `--shot` from the `.mapb` equal the text's, 0 pixels different; a `--reload-test` of a compiled map equals its plain shot.
- `tests/skylight` (in `./build.sh test compiled`): the stored volume's record damaged case by case.
- `./build.sh test compiled`: builds the reader as a game has it with ASan + UBSan and loads ~18,000 damaged copies of the compiled `tests/models`, ~17,000 of `tests/rotated` and ~40,000 of `tests/variations` (every section, the variations' among them: counts, offsets, record sizes; then targeted damage of the variations' records: parents, names, lists, presence kinds, variants of variation 0 or making another count, swaps to themselves, group keys without a key) (box turns out of range, unsorted, twice, not finite, 0 0 0, a centre that overflows): every truncation, every single-byte flip, 2000 random damages, and targeted header, section-table, index, float, string and path damage, each refused with a message or loaded as a valid scene; no crash, no leak.
- `./build.sh test compiled` also makes the package `longname` (a texture path of ~740 bytes in 'é' folders) and loads it without its texture: the message arrives whole in a large buffer, and in every buffer of 1 byte up to its length it is cut at its end, NUL-terminated, never inside a UTF-8 character and never past the buffer. `./build.sh test parse_error` does the same for the text parser (bad tokens of 1000 bytes) and checks that short messages keep their text.
- `./build.sh test export_strip`: the exported `monolith_scene.c/.h` contain no tokenizer, statement parser, model-file scan, compiler, number parsing (`strto*`, `ato*`, `sscanf`), `".map"` lookup or `MONOLITH_EDITOR`.
- `build/tools/leakcheck` compiles a map and loads it (dumps, a shot with a reload, a damaged and a stale file).

## 7. Defaults chosen

- Extension `.mapb`, flag `--compile <out> [--map <path>]`.
- Compiled files are build output (exports, `./build.sh examples`), not committed: `.gitignore` lists `*.mapb`.
- A game build's `MS_Load` on a package folder looks for `<name>.mapb`, with a clear error when only the `.map` is there.
- No derived data (hidden faces, cell meshes, mesh levels, colliders) in this round.
- Little-endian only; a big-endian host is refused.
- Map line numbers (`MS_Ref.line`, `MS_Source`) are kept: they are public API and cost 4 bytes per object.
