// --dump-scene, --dump-entities, --dump-boxes, --dump-collision: the loaded scene as stable text (dumpscene.c)
#ifndef MONOLITH_DUMPSCENE_H
#define MONOLITH_DUMPSCENE_H

#include "common.h"

// A map with variations is dumped as the scene of the variation it is in lists it: what `only` /
// `except` leave out is left out and every index is counted over the rest (as the flattened text's
// load numbers them). `variation`: the dump is of a --variation run (no variation data is printed);
// else a map with variations gets its variation data (docs/code/dumpscene.md).

// --dump-boxes: every box's corners (hex floats), a turned one's rotation and shape
bool DumpBoxes(const MS_Scene *s, const char *path);

// Writes boxes (hex floats, as --dump-boxes), model files, model instances (transform and
// world bounds as hex floats), model colliders, materials and lights of `s` to `path`.
// diff: without indices and map lines, references by name (--dump-scene-diff), so the
// dumps of a map before and after inserting lines diff to just the changed objects
bool DumpScene(const MS_Scene *s, const char *path, bool diff, bool variation);

// --dump-entities: one line per entity (map order) with its id, object, source and transform
bool DumpEntities(const MS_Scene *s, const char *path, bool variation);

// --dump-collision: collision and ray queries over a fixed grid of the scene's bounds
bool DumpCollision(const MS_Scene *s, const char *path);

#endif
