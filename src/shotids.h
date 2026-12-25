// --shot-ids: which object each pixel of a picture shows, asked with the same ray as --pick-at.
// Reference: docs/code/shotids.md

#ifndef SHOTIDS_H
#define SHOTIDS_H

#include "common.h"

typedef struct {
    int width, height;
    MS_ObjRef *obj;             // per pixel, top row first; kind MS_OBJ_NONE: nothing (the sky)
    float *depth;               // m from the eye (a cut: from the plane); 0 without an object
    unsigned char *cut;         // 1: the object is cut through here (shotcut.h)
} ShotIds;

// Room for a picture. 0: made (zeroed); 1: out of memory (MS_LastError()). Free with ShotIdsFree
unsigned char ShotIdsMake(ShotIds *px, int width, int height);
void ShotIdsFree(ShotIds *px);

// The objects a camera sees. 0: done; 1: out of memory (MS_LastError())
unsigned char ShotIdsCamera(Camera3D camera, int width, int height, ShotIds *px);

// Saves the picture where every object has a colour of its own, and its list: one line per object, the
// largest first. Prints the first lines of the list to stdout under `name`.
// 0: both written; 1: not (MS_LastError())
unsigned char ShotIdsSave(const ShotIds *px, const char *name, const char *pngPath, const char *listPath);

#endif
