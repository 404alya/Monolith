// The id header of a map's code (maps/<name>/runtime/<ident>_ids.h): a macro per special id, and the names
// and hash of a package that map code uses. No window, no GPU: unit-tested in tests/unit/map_ids_test.c.
// Reference: docs/map-code.md 8
#ifndef MONOLITH_MAPIDS_H
#define MONOLITH_MAPIDS_H

#include "monolith_scene.h"

// The package's name as a C identifier ('_' for every character that is no letter, digit or '_'); a heap
// string (free it), NULL when out of memory
char *MapIdent(const char *package);
// The 16 bits that end every macro of the package: 32-bit FNV-1a of its name, the halves XORed
unsigned int MapIdHash(const char *package);

// The header's text for the loaded map text s, as a heap string in *text (free it):
//   0: written; 1: the map has no special ids (*text NULL); 2: refused, MS_LastError() names both lines
unsigned char MapIdsText(const MS_Scene *s, char **text);
// Its path, <package>/runtime/<ident>_ids.h (free it), NULL when out of memory
char *MapIdsPath(const MS_Scene *s);
// Brings the package's header up to date, written only when its text changes (a header the map has no ids
// for any more keeps its file, without macros):
//   0: written; 1: nothing to do; 2: not written, MS_LastError()
unsigned char MapIdsWrite(const MS_Scene *s);

#endif
