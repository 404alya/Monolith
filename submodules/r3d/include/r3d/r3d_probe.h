/* r3d_probe.h -- R3D Probe Module.
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

#ifndef R3D_PROBE_H
#define R3D_PROBE_H

#include "./r3d_platform.h"
#include "./r3d_camera.h"
#include <raylib.h>
#include <stdint.h>

/**
 * @defgroup Probe
 * @{
 */

// ========================================
// ENUM TYPES
// ========================================

/**
 * @brief Type of data captured by a probe.
 */
typedef enum R3D_ProbeType {
    R3D_PROBE_ILLUMINATION,     ///< Captures indirect diffuse lighting.
    R3D_PROBE_REFLECTION,       ///< Captures environment reflections.
} R3D_ProbeType;

// ========================================
// STRUCT TYPES
// ========================================

/**
 * @brief Describes a probe used for indirect lighting or reflections.
 */
typedef struct R3D_Probe {
    R3D_ProbeType type;     ///< Type of data captured by the probe
    uint32_t handle;        ///< Internal probe handle (don't touch)
    Vector3 position;       ///< World-space probe position
    float falloff;          ///< Distance falloff factor
    float range;            ///< Maximum influence distance
    bool interior;          ///< Whether the probe is captured as an interior
    bool shadows;           ///< Whether shadows are included in the capture
} R3D_Probe;

/**
 * @brief A reflection probe with a box (local patch 64).
 *
 * Surfaces inside the box take their reflections from its picture, corrected as if everything the picture
 * shows were on its walls: the box's own sides, or farther out where a side is open. Where boxes overlap they mix; where none reaches, the ambient map counts.
 */
typedef struct R3D_ProbeBox {
    uint32_t handle;        ///< From R3D_LoadProbeBoxes()
    Vector3 eye;            ///< Where the picture was taken
    Vector3 center;         ///< Middle of the box
    Vector3 size;           ///< Full size along its own axes
    Quaternion rotation;    ///< Turn of the box about its middle
    BoundingBox walls;      ///< Where the walls are, from `center` along the box's own axes; holds the box
    float fade;             ///< How far outside the box it fades out
    float strength;         ///< 0 to 1, times its weight
} R3D_ProbeBox;

// ========================================
// PUBLIC API
// ========================================

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Allocates a probe of the given type.
 *
 * @param type Whether this probe contributes indirect lighting or reflections.
 * @param interior Whether the skybox is taken into account when capturing this probe.
 * @param shadow Whether shadow casters are taken into account when capturing this probe.
 */
R3DAPI R3D_Probe R3D_LoadProbe(R3D_ProbeType type, bool interior, bool shadow);

/**
 * @brief Releases a probe, freeing its layer for reuse.
 */
R3DAPI void R3D_UnloadProbe(R3D_Probe probe);

/**
 * @brief Returns whether the probe has a valid allocated layer.
 */
R3DAPI bool R3D_IsProbeValid(R3D_Probe probe);

/**
 * @brief Reserves pictures for `count` box probes (local patch 64).
 *
 * `faceSize` is a power of two, at least the ambient maps' (R3D_HINT_IBL_PREFILTER_SIZE); while any are loaded
 * the first call's counts. Load all of a scene in one call: each call may move every picture there is.
 */
R3DAPI bool R3D_LoadProbeBoxes(uint32_t* handles, int count, int faceSize);

/** @brief Releases them. With the last one the memory for the larger faces goes too. */
R3DAPI void R3D_UnloadProbeBoxes(const uint32_t* handles, int count);

/** @brief The camera (90 degrees) that sees face 0 to 5 of a probe's picture. */
R3DAPI Camera3D R3D_GetProbeFaceCamera(Vector3 eye, int face);

/**
 * @brief Begins a frame that becomes one face of a box probe's picture, instead of R3D_Begin().
 *
 * Push and draw the scene as for any frame, then R3D_End(): it stops before the effects of the picture as a
 * whole (screen shaders, depth of field, bloom, exposure, tonemapping, anti-aliasing) and draws nothing on the
 * screen. After face 5 the picture is filtered and replaces the probe's last one. Take the six faces of one
 * probe in order; other frames may come between them.
 */
R3DAPI void R3D_BeginProbeFace(uint32_t handle, int face, R3D_Camera camera);

/**
 * @brief The box probes of this frame, between R3D_Begin() and R3D_End(). `probes` is copied.
 *
 * At most 16 count (the last call's first 16). Where boxes overlap the earlier one covers the later: push small
 * boxes before the large ones around them.
 */
R3DAPI void R3D_PushProbeBoxes(const R3D_ProbeBox* probes, int count);

#ifdef __cplusplus
} // extern "C"
#endif

/** @} */ // end of Probe

#endif // R3D_PROBE_H
