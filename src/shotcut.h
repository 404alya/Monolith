// --plan, --section: a straight view of the map cut open at a plane, in flat colours.
// Reference: docs/code/shotcut.md

#ifndef SHOTCUT_H
#define SHOTCUT_H

#include "common.h"
#include "shotids.h"
#include "shotwalk.h"

// The plane and what is shown of it. axis 'y': seen from above, x to the right, z down. 'x': seen
// toward +x, z to the right. 'z': seen toward -z, x to the right
typedef struct {
    char axis;
    float at;
    float area[4];              // left / right and down / up in the map: x0 z0 x1 z1 ('y'), a0 y0 a1 y1
} ShotCut;

// The area of a cut without one: SPAN m from top to bottom around `middle`, and any area widened to the
// picture's shape, so a pixel is as many metres wide as high
ShotCut ShotCutFit(ShotCut cut, bool hasArea, Vector3 middle, int width, int height);
float ShotCutMetresPerPixel(const ShotCut *cut, int width);

// What the cut shows, as ids: the object cut through, or the first one behind the plane
// (px->cut: 1 where it is cut through). 0: done; 1: out of memory (MS_LastError())
unsigned char ShotCutIds(const ShotCut *cut, int width, int height, ShotIds *px);

// The picture: the surfaces in their own colours without light, what is cut through in one solid
// colour, lines where the depth jumps. The renderer's settings are as before afterwards.
// `draw` draws a normal frame (it brings the meshes there into memory). ids: of ShotCutIds.
// 0: *out is an RGB picture (UnloadImage); 1: not (MS_LastError())
unsigned char ShotCutPicture(const ShotCut *cut, const ShotIds *ids, RenderTexture target, ShotWalkDraw draw, void *user, Image *out);

#endif
