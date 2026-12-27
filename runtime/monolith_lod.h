// Automatic mesh levels of detail: quadric edge collapse onto existing vertices, so every level is only a new
// index list into the mesh's own vertex buffer. Plain C11 on libc + libm (no raylib, no R3D, no editor), no
// global state: any thread may build levels of any mesh.
// Reference: docs/code/monolith_lod.md
#ifndef MONOLITH_LOD_H
#define MONOLITH_LOD_H

#include <stdint.h>

// A triangle mesh read through strided pointers. A stride is the number of bytes from one vertex's value to
// the next; 0 = tightly packed (3 floats, 2 for uv).
typedef struct {
    const float *positions;         // x y z per vertex
    const float *normals;           // x y z per vertex, or NULL
    const float *uvs;               // u v per vertex, or NULL
    int positionStride, normalStride, uvStride;
    int vertexCount;
    const uint32_t *indices;        // 3 per triangle
    int indexCount;
} ML_Mesh;

#define ML_MAX_LEVELS 8

// A field left 0 takes its default
typedef struct {
    float ratios[ML_MAX_LEVELS];    // triangle targets as parts of the input, descending; default .5 .25 .12 .05
    int ratioCount;
    int minTriangles;               // meshes with fewer triangles get no level; default 128
    float maxError;                 // largest error of a level, as a part of the bounds' diagonal; default 0.15
    float normalAngle;              // degrees: normals closer than this at one position are one; default 2
} ML_Options;

typedef struct {
    unsigned int *indices;          // into the input's vertices
    int indexCount;
    float error;                    // model units: how far this level is from the input in shape, shading, texture
                                    // and (parts with an open border) covered area
} ML_Level;

enum { ML_ERR_INPUT = -1, ML_ERR_MEMORY = -2 };

// Fills out[0 .. n-1], finest first, and returns n (0: nothing to gain), or ML_ERR_INPUT (a count that isn't a
// multiple of 3, an index out of range, a position that isn't finite) / ML_ERR_MEMORY. opt NULL = defaults.
int ML_BuildLevels(const ML_Mesh *mesh, const ML_Options *opt, ML_Level *out, int maxLevels);

// Frees the index lists of <count> levels and zeroes them
void ML_FreeLevels(ML_Level *levels, int count);

// The eye distance from which a level's error covers at most <pixels> pixels on screen
float ML_SwitchDistance(float error, float pixels, float renderHeight, float fovyDeg);

#endif
