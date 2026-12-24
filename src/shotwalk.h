// --shot-walk: how much hiding far objects shows while the camera walks a straight line; --shot-views: a
// picture of every viewpoint from one load
// Reference: docs/code/shotwalk.md

#ifndef SHOTWALK_H
#define SHOTWALK_H

#include "common.h"

// The walk: `steps` equal steps from `from` to `to` (eye positions), so steps + 1 places
typedef struct {
    Vector3 from, to;
    int steps;
} ShotWalk;

// Draws the scene from `camera` into the shot's target (the caller's own frame code)
typedef void (*ShotWalkDraw)(Camera3D camera, void *user);

// Walks with the camera's view direction and prints the table to stdout: at every place the picture
// at the scene's detail distance is compared with the one at detail distance 0 (nothing hidden).
// 0: done; 1: out of memory or a picture could not be read (MS_LastError())
unsigned char ShotWalkRun(const ShotWalk *w, Camera3D camera, RenderTexture target, ShotWalkDraw draw, void *user);

// Saves a picture of every viewpoint of the map: `<shot path without .png>-<n>.png`, n from 1.
// 0: done; 1: one could not be read or written (MS_LastError())
unsigned char ShotViewsRun(const char *shotPath, Camera3D camera, RenderTexture target, ShotWalkDraw draw, void *user);

#endif
