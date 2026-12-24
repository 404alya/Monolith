// --tri-report: where a map's triangles are, and what each viewpoint draws (trireport.c)
#ifndef MONOLITH_TRIREPORT_H
#define MONOLITH_TRIREPORT_H

#include "common.h"

// Writes the triangle report of the uploaded scene `s` to `path`: totals, per viewpoint the draws
// and triangles of its view with and without the mesh levels, then groups, materials, map lines and
// draw ranges, most triangles first
bool WriteTriReport(MS_Scene *s, const char *path);

#endif
