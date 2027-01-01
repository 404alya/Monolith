// --pack-textures and the export's --texture-pack: a map's textures written as a texture pack (packtextures.c)
#ifndef MONOLITH_PACKTEXTURES_H
#define MONOLITH_PACKTEXTURES_H

#include "common.h"

// Writes the pack of a map to outPath. Without a window it opens a hidden one, which stays open for the next pack
// (PackTexturesClose). False with the reason in MS_LastError(); an older pack there then stays as it was
bool PackTextures(const char *mapPath, const char *outPath, MS_PackStats *stats);

// Closes the hidden window, if PackTextures opened one
void PackTexturesClose(void);

// The mode --pack-textures: writes the pack, prints the result; the program's exit code
int PackTexturesMode(const char *mapPath, const char *outPath);

#endif
