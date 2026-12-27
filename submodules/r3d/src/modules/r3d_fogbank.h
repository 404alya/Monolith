/* r3d_fogbank.h -- Internal R3D fog bank module (local patch 62, see patches.md)
 *
 * The banks of a frame: culled, sorted into groups, and written into the texture the march reads.
 */

#ifndef R3D_MODULE_FOGBANK_H
#define R3D_MODULE_FOGBANK_H

#include <r3d/r3d_draw.h>
#include <r3d/r3d_frustum.h>
#include <glad.h>

/* Banks marched together: rows first .. first + count - 1 of the texture */
typedef struct {
    int first, count;
    Vector2 minNdc, maxNdc;     //< its screen rectangle
} r3d_fogbank_group_t;

/* Forgets the frame's banks */
void r3d_fogbank_clear(void);

/* Copies banks for this frame */
void r3d_fogbank_push(const R3D_FogBank* banks, int count, int steps);

/*
 * Culls and groups the pushed banks and uploads the visible ones. Returns the number of groups;
 * with none, nothing is uploaded or created.
 */
int r3d_fogbank_prepare(const R3D_Frustum* frustum, Matrix viewProj, Vector3 eye);

/* The groups of the last prepare, farthest first */
const r3d_fogbank_group_t* r3d_fogbank_groups(void);

int r3d_fogbank_steps(void);
GLuint r3d_fogbank_data_texture(void);
GLuint r3d_fogbank_noise_texture(void);

void r3d_fogbank_quit(void);

#endif // R3D_MODULE_FOGBANK_H
