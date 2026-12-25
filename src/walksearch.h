// --walk-to, the search: a way for the player, proven by walking it (walkroute.h)
// Reference: docs/code/walkroute.md

#ifndef WALKSEARCH_H
#define WALKSEARCH_H

#include "walkroute.h"

// The way found: the points to walk to one after the other, the target last (heap)
typedef struct {
    Vector3 *points;
    int count, cap;
} WalkFound;

// Searches from one standing place to another on cells of `grid` metres and walks what it finds; where the
// walk gets stuck that move is closed and the search goes on. 0: *found, walked in *r; 1: no way found (printed:
// the nearest place reached and what is in between; *r stands there); 2: failed (MS_LastError())
unsigned char WalkSearch(Vector3 from, Vector3 to, float grid, bool jump, WalkFound *found, WalkResult *r);

#endif
