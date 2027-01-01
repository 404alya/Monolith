// --shot-walk: how much the mesh levels show while the camera walks a straight line; --shot-views: a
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

// Draws the scene from `camera` into `target` (the caller's own frame code)
typedef void (*ShotWalkDraw)(Camera3D camera, RenderTexture target, void *user);

// Before each frame of a picture that isn't the window's next frame: with texture streaming its textures are all
// there when it is drawn (nothing else changes: without it the frame is what it was)
void SettleTextures(void);

// Walks with the camera's view direction and prints the table to stdout: at every place the picture
// with the mesh levels (the scene's lodPixels) is compared with the one without them (lodPixels 0).
// 0: done; 1: out of memory or a picture could not be read (MS_LastError())
unsigned char ShotWalkRun(const ShotWalk *w, Camera3D camera, RenderTexture target, ShotWalkDraw draw, void *user);

// Saves a picture of every viewpoint of the map: `<shot path without .png>-<n>.png`, n from 1.
// 0: done; 1: one could not be read or written (MS_LastError())
unsigned char ShotViewsRun(const char *shotPath, Camera3D camera, RenderTexture target, ShotWalkDraw draw, void *user);

#endif
