// What stands completely behind large boxes: a small depth buffer on the CPU, filled with boxes that are solid
// and really drawn (occluders), then asked about the bounds of other draws. Every rounding goes to "visible".
// Plain C11 on libc + libm (no raylib, no R3D), no global state.
// Reference: docs/code/monolith_occlusion.md
#ifndef MONOLITH_OCCLUSION_H
#define MONOLITH_OCCLUSION_H

#include <stdbool.h>

// A camera: right, up and forward are unit vectors at right angles
typedef struct {
    double eye[3], right[3], up[3], forward[3];
    double halfWidth, halfHeight;   // perspective: tangents of half the view angles; orthographic: metres
    double nearPlane, farPlane;     // the clip planes
    bool orthographic;
} MO_View;

#define MO_TILE 8

// One view's buffer; { 0 } before its first use
typedef struct {
    MO_View view;
    int width, height;
    float *value;                   // per pixel how near the cover is (MO_Begin: nothing covers it yet)
    float *tile;                    // the least value of each MO_TILE x MO_TILE pixels, valid while `finished`
    bool finished;
    double *left, *right;           // scratch: a box's outline at each pixel row's edge
    double slack;                   // how much nearer a cover has to be, in steps of the renderer's depth buffer
} MO_Buffer;

// Empties the buffer for a view, width x height pixels over the whole picture. False when out of memory
// (nothing is hidden then: don't ask)
bool MO_Begin(MO_Buffer *b, int width, int height, const MO_View *view);

// The faces of a box: +x -x +y -y +z -z (bit 2 * axis, + 1 for the negative side)
#define MO_ALL_FACES 0x3fu

// Adds a solid box of which `faces` are drawn. A side whose face is left out (another box covers it) covers
// nothing here: where its cover meets it, a pixel can show what is behind both. False when the box covers no
// whole pixel, or can't be used: the camera is in it or so near that the near plane may cut it open
bool MO_AddBox(MO_Buffer *b, const float min[3], const float max[3], unsigned faces);

// After the last box: makes the questions faster (they are answered the same without it)
void MO_Finish(MO_Buffer *b);

// Whether everything within the bounds is certainly behind the boxes added so far. Bounds that reach the near
// plane, or are out of the picture, are never hidden
bool MO_Hidden(const MO_Buffer *b, const float min[3], const float max[3]);

void MO_Free(MO_Buffer *b);

#endif
