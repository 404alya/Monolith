// Export: one map as a self-contained folder (package, scene runtime, R3D, build script, README),
// or only some parts of it, to one or several folders in one all-or-nothing step
#ifndef MONOLITH_EXPORT_H
#define MONOLITH_EXPORT_H

#include "common.h"

// The parts of an export (bit flags; docs/code/export.md "Parts"). EXPORT_PART_ALL is the full,
// self-contained folder, and only it carries README.md (which describes the whole folder).
typedef enum {
    EXPORT_PART_MAP      = 1 << 0,  // <name>/: the package, its compiled .mapb (compiled and loaded again)
    EXPORT_PART_RUNTIME  = 1 << 1,  // monolith_scene.h / .c without their editor parts
    EXPORT_PART_VIEWER   = 1 << 2,  // viewer.c, page.html, build.sh, nob.c, nob.h, cmake/
    EXPORT_PART_R3D      = 1 << 3,  // r3d/, prebuilt/
    EXPORT_PART_LICENCES = 1 << 4,  // LICENSES/
    EXPORT_PART_COUNT    = 5,       // (the number of parts, not a part)
    EXPORT_PART_ALL      = (1 << 5) - 1,
} ExportPart;

// One export of a command: the folder, its parts (ExportPart bits, never 0) and whether it may
// write into a folder that isn't empty, replacing only the paths it writes (the old ones are moved
// to <dir>.replaced-<stamp>/, never deleted)
typedef struct {
    const char *dir;
    unsigned parts;
    bool overwrite;
    bool texturePack;       // with the map part: the package gets a texture pack (needs OpenGL: packtextures.h)
} ExportTarget;

// Writes every target (see docs/code/export.md), all or nothing: every source of every target is
// checked first, each is written as <dir>.partial (a map part compiled and loaded again there), and
// only when all of them succeeded are they moved into place; a failure removes what was written and
// puts back any old file already moved aside. scene: the map, NULL when no target has the map or
// viewer part (ExportNeedsMap). Works with a noGpu scene (no window needed, but for a texture pack). Needs the monolith repo
// for every part but the map (the runtime, templates and R3D sources). Details are printed to
// stdout/stderr; the result is printed too: console = true as "monolith: <text>" on stdout (exported)
// or stderr (not), as --export does; false as a TraceLog (INFO / WARNING) for the editor key.
//   0: exported; the text in ExportNote() ("exported <dir> (...): build it with ./build.sh ...")
//   1: nothing written (every old file where it was); the whole "export: ..." sentence in MS_LastError()
//   2: failed while moving files into place, and some old files could not be put back: MS_LastError()
//      names where they are
unsigned char ExportScene(const MS_Scene *scene, const ExportTarget *targets, int count, bool console);
// True when a target with these parts needs the map (the map part, or the viewer, which is written
// for the map's name)
bool ExportNeedsMap(unsigned parts);
// A comma list of part names ("runtime,map") as ExportPart bits in *parts:
//   0: read; 1: an unknown or empty name, the sentence (with the valid names) in MS_LastError()
unsigned char ExportParseParts(const char *list, unsigned *parts);
// The success sentence of the last export ("" before any); freed by ExportShutdown
const char *ExportNote(void);
// Frees the export's note (call once at exit)
void ExportShutdown(void);

// <repo root or exe dir>/export/<map name>-<YYYY-MM-DD_HHMMSS> (the editor's export key): a heap
// path (free it), NULL when out of memory
char *ExportDefaultDir(const MS_Scene *scene);

#endif
