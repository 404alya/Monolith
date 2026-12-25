// --walk-to with --shot: pictures along the walk, at eye height, looking the way it goes
// Reference: docs/code/walkroute.md

#ifndef WALKSHOTS_H
#define WALKSHOTS_H

#include "shotwalk.h"
#include "walkroute.h"

// Saves `<shot path without .png>-walk-<n>.png` every `every` metres of the walk (n from 1, the start) and, when
// it didn't arrive, `...-walk-stuck.png` from where it ended, toward where it was going. Prints each one.
// 0: done; 1: one could not be read or written (MS_LastError())
unsigned char WalkShots(const char *shotPath, const WalkResult *r, float every, Camera3D camera, RenderTexture target,
                        ShotWalkDraw draw, void *user);

#endif
