// Finds a camera: a free spot with a clear view of a place or of what a map line made. Asks the scene
// with ray casts only (no GPU), so it also works on a map that is only parsed: a model is then its
// bounds instead of its triangles. The same scene gives the same camera every time.
// Reference: docs/code/shotfind.md

#ifndef SHOTFIND_H
#define SHOTFIND_H

#include "common.h"

// A camera in round numbers (cm, 0.1 degrees), so that its printed line is the same camera
typedef struct {
    double eye[3];
    double yaw, pitch;          // degrees, as --look
} ShotPlace;

// The smallest box p is inside of (at least 2 cm deep), -1 for none
int ShotBoxAround(Vector3 p);

// A clear view of the point p (inside a box: of that box). aspect: the picture's width / height.
// 0: found; 1: none (MS_LastError() names what is in the way)
unsigned char ShotFindPoint(Vector3 p, float aspect, ShotPlace *out);

// A clear view of what line `line` of map-text file `file` made: copy `copy` of its `repeat`, -1: the
// first copy with a clear view. *copyUsed: which one, -1 on a line without copies.
// 0: found; 1: no clear view; 2: the line made nothing that can be seen (MS_LastError())
unsigned char ShotFindLine(int file, int line, int copy, float aspect, ShotPlace *out, int *copyUsed);

// The view of p from one side (azimuth: degrees, 0 = from +z, 90 = from +x), `distance` away or nearer.
// 0: found; 1: the side is blocked (MS_LastError() names by what)
unsigned char ShotFindSide(Vector3 p, float distance, float azimuth, float aspect, ShotPlace *out);

// The camera as a drawing camera (lens: `like`'s), bit for bit the one a list line with these numbers gives
Camera3D ShotPlaceCamera(const ShotPlace *place, Camera3D like);

// An object in a few words for a message: "parts/lake.map:41 (box, group "pier", material "wood")".
// Heap string, NULL when out of memory
char *ShotObjectLabel(MS_ObjRef obj);

#endif
