// --flatten-variation: a map's text with one variation written into it (flatten.c)
#ifndef MONOLITH_FLATTEN_H
#define MONOLITH_FLATTEN_H

#include "common.h"

// Writes the map `mapPath` (a package or .map file) with variation `which` (a number or a name)
// resolved into `outPath`, and every map-text file it imports next to it under the same relative
// paths, line for line (docs/variations.md 6.2): a plain load of the result is the map loaded in that
// variation. Returns 0 when written; 1 on a failure, reported on stderr (the map doesn't load, no such
// variation, a file can't be written). A mix (group / entity NULL: none): the lines of group `group`
// written in variation groupWhich, the line of entity `entity` (`<explicit id>:0`, a one-object line) in
// entityWhich, each with the mix materials "<name> (<variation>)" it needs appended to the main file.
unsigned char FlattenVariation(const char *mapPath, const char *which, const char *outPath, const char *group,
                               const char *groupWhich, const char *entity, const char *entityWhich);

#endif
