/* r3d_draw.h -- R3D Draw Module.
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

#ifndef R3D_DRAW_H
#define R3D_DRAW_H

#include "./r3d_animation_player.h"
#include "./r3d_instance.h"
#include "./r3d_platform.h"
#include "./r3d_lighting.h"
#include "./r3d_camera.h"
#include "./r3d_model.h"
#include "./r3d_decal.h"
#include "./r3d_probe.h"
#include <raylib.h>

/**
 * @defgroup Draw
 * @{
 */

// ========================================
// STRUCT TYPES
// ========================================

/**
 * @brief Describes an R3D rendering view.
 *
 * A view defines the camera and output area used for a single rendering
 * session. It combines an R3D camera, an optional render target and an optional
 * viewport inside that target.
 *
 * If `target` is zero-initialized, rendering is directed to the default
 * framebuffer. If `viewport.width` or `viewport.height` is less than or equal
 * to zero, the full target size is used.
 */
typedef struct R3D_View {
    R3D_Camera camera;      ///< Camera used for this view.
    RenderTexture target;   ///< Render target. Zero-initialized means screen/backbuffer.
    Rectangle viewport;     ///< Viewport inside the target. If width or height <= 0, the full target is used.
} R3D_View;

// ========================================
// PUBLIC API
// ========================================

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Begins a rendering session using the given raylib camera.
 *
 * Rendering output is directed to the default framebuffer.
 *
 * The given Camera3D is converted internally to an R3D_Camera. Since raylib
 * cameras do not store near/far clipping planes, the converted camera uses the
 * current rlgl culling distances for those values.
 *
 * @param camera Camera used to render the scene.
 */
R3DAPI void R3D_Begin(Camera3D camera);

/**
 * @brief Begins a rendering session using an R3D camera.
 *
 * Rendering output is directed to the default framebuffer.
 *
 * This entry point provides access to R3D-specific camera features such as
 * layer masks, custom near/far clipping planes and quaternion-based orientation.
 *
 * @param camera Camera used to render the scene.
 */
R3DAPI void R3D_BeginEx(R3D_Camera camera);

/**
 * @brief Begins a rendering session using a complete R3D view descriptor.
 *
 * This is the advanced entry point. It allows the caller to specify the camera,
 * render target and viewport used for the rendering session.
 *
 * The view camera is used as-is, including its near/far clipping planes and
 * layer mask. If the camera was created from a raylib Camera3D using
 * `R3D_CameraFromRL()`, its near/far planes come from the current rlgl culling
 * distances because raylib cameras do not store those values directly.
 *
 * Use this function for render-to-texture workflows, custom viewports,
 * multipass rendering, editor views, minimaps, probes or any case where the
 * default framebuffer is not enough.
 *
 * @param view View descriptor used to render the scene.
 */
R3DAPI void R3D_BeginPro(R3D_View view);

/**
 * @brief Ends the current rendering session.
 *
 * This function is the one that actually performs the full
 * rendering of the described scene. It carries out culling,
 * sorting, shadow rendering, scene rendering, and screen /
 * post-processing effects.
 */
R3DAPI void R3D_End(void);

/**
 * @brief Begins a clustered draw pass.
 *
 * All draw calls submitted in this pass are first tested against the
 * cluster AABB. If the cluster fails the scene/shadow frustum test,
 * none of the contained objects are tested or drawn.
 *
 * @param aabb Bounding box used as the cluster-level frustum test.
 */
R3DAPI void R3D_BeginCluster(BoundingBox aabb);

/**
 * @brief Ends the current clustered draw pass.
 *
 * Stops submitting draw calls to the active cluster.
 */
R3DAPI void R3D_EndCluster(void);

/**
 * @brief Queues a light to be rendered for the current frame, without shadows.
 *
 * The light is submitted for rendering during R3D_End(), and must be pushed
 * again on every frame between R3D_Begin() and R3D_End() to remain visible.
 *
 * @param light The light data to submit (see R3D_Light).
 */
R3DAPI void R3D_PushLight(R3D_Light light);

/**
 * @brief Queues a light to be rendered for the current frame, with an associated shadow map.
 *
 * The light is submitted for rendering during R3D_End(), and must be pushed
 * again on every frame between R3D_Begin() and R3D_End() to remain visible.
 *
 * The shadow map is re-rendered whenever updateShadow is true, or when it has never
 * been rendered before (so static lights can safely pass false from the start and
 * still get valid shadows). This happens even if the light is currently off-screen,
 * so you can safely ignore visibility when driving updateShadow, or factor it in
 * yourself if you want to defer updates for off-screen lights.
 *
 * @param light The light data to submit (see R3D_Light).
 * @param map The shadow map to associate with this light for this frame.
 * @param updateShadow Whether the shadow map should be re-rendered this frame.
 *                     If false, the previously rendered content is reused instead.
 */
R3DAPI void R3D_PushLightEx(R3D_Light light, R3D_ShadowMap map, bool updateShadow);

/**
 * @brief Like R3D_PushLightEx() for a directional light, but the caller fits the shadow map.
 *
 * Local monolith patch (see patches.md). R3D normally fits a directional shadow map to
 * the camera frustum, so its coverage moves whenever the camera moves or turns. Here
 * the map is rendered with lightViewProj instead (an orthographic light-space matrix,
 * e.g. a world-fixed tile), and sampled with the matrix it was last rendered with, so
 * a static scene can render it once and only sample it afterwards.
 *
 * The map is rendered when updateShadow is true or when it has never been rendered;
 * otherwise lightViewProj is ignored. Shadows fade by distance from the eye over
 * 75..100% of light.range, as usual, and over the outer 1% of the map.
 * For other light types this is R3D_PushLightEx() (lightViewProj ignored).
 */
R3DAPI void R3D_PushLightFixedShadow(R3D_Light light, R3D_ShadowMap map, Matrix lightViewProj, bool updateShadow);

/**
 * @brief Pushes a light whose shadow is a cached map plus dynamic casters on top of it.
 *
 * Local monolith patch 35 (see patches.md). `base` holds the static casters: it is rendered
 * (from its own cullMask) only when it was never rendered or updateBase is true; for a
 * directional light with baseViewProj (a caller-fitted matrix, as R3D_PushLightFixedShadow),
 * else with R3D's fit. `map` is rendered on every call: a copy of base's depth, then the
 * casters of map's cullMask drawn on top (give the static and the dynamic draws different
 * layers and the two maps those cull masks), with base's matrix; the light samples `map`.
 * So moving casters cast shadows every frame without drawing the static ones again. Both
 * maps must have the light's type and, for point lights, the same size tier; otherwise this
 * is R3D_PushLightEx / R3D_PushLightFixedShadow with `base`.
 */
R3DAPI void R3D_PushLightShadowOver(R3D_Light light, R3D_ShadowMap map, R3D_ShadowMap base, const Matrix *baseViewProj, bool updateBase);

/**
 * @brief R3D_PushLightShadowOver() that redraws only part of a directional overlay.
 *
 * Local monolith patch 35. rect is the part of the map that changed (uv 0..1 of the map: x, y from its
 * lower left corner, width, height; e.g. the light-space box of the casters that moved, before and
 * after). While both maps are drawn already and base is not drawn this frame, only those texels of
 * `map` are copied from base and get its casters again (scissored; the min/max tiles of the volumetric
 * fog are rebuilt there only); the rest keeps what it holds. An empty rect samples `map` as it is. Any
 * other case, and other light types, draw all of `map` as R3D_PushLightShadowOver().
 */
R3DAPI void R3D_PushLightShadowOverRect(R3D_Light light, R3D_ShadowMap map, R3D_ShadowMap base, const Matrix *baseViewProj,
                                        bool updateBase, Rectangle rect);

/**
 * @brief Sets the sun shadow cascade the next directional-light shadow pushes belong to.
 *
 * Local monolith patch 41 (see patches.md). The sun's shadow can be split into up to 4 cascades
 * (R3D_HINT_SHADOW_DIR_CASCADES), each a directional shadow map with its own light-space matrix,
 * fitted by the caller. Set the cascade, then push: R3D_PushLightFixedShadow(), R3D_PushLightEx(),
 * R3D_PushLightShadowOver() and R3D_PushLightShadowOverRect() with a directional light use it, for
 * that one push (the next push, of any light, is cascade 0 again). The shadow job of each push is queued as usual. With cascade 0 the push also adds
 * the light (as always). With cascade k >= 1 no light is added: its map is recorded as cascade k of
 * the sun, which must be the last light pushed and must already hold cascades 0 .. k - 1. Push the
 * cascades in order 0, 1, 2, ... every frame; a cascade out of order is ignored with a warning.
 *
 * endDist is the eye distance (metres) up to which the shaders use this cascade; the last cascade's
 * value is informational. cascade is clamped to 0..3. A program that never calls this pushes cascade 0.
 */
R3DAPI void R3D_SetPushCascade(int cascade, float endDist);

/**
 * @brief Makes the next directional-light shadow push the sun's far shadow map.
 *
 * Local monolith patch 50 (see patches.md). The sun's cascades end at its range; beyond it the far
 * map, one caller-fitted directional map (usually the whole level, drawn once), shadows the surfaces
 * lit in the ambient pass instead: it is crossfaded in over the last quarter of the range, where the
 * cascades fade out. Call it, then push the far map with R3D_PushLightFixedShadow() (or
 * R3D_PushLightEx()) after the sun and its cascades, every frame. No light is added: the map is
 * recorded as the far map of the sun, which must be the last light pushed with a shadow map. For that
 * one push only (any push clears it, as R3D_SetPushCascade's cascade). Only the deferred ambient pass
 * (the sun) reads it; the volumetric fog, the lights pass and the forward pass keep the cascades alone.
 */
R3DAPI void R3D_SetPushSunFar(void);

/**
 * @brief Bakes the sun visibility the volumetric fog samples into a 3D texture.
 *
 * Local monolith patch (see patches.md). For a static directional light over static
 * geometry, the fog march's shadow lookups are a fixed function of the world position.
 * Call this between R3D_Begin() and R3D_End(), after the frame's draws (they are the
 * shadow casters): during R3D_End() 'map' is rendered with lightViewProj (which must
 * cover 'region' in light space), then every voxel of 'region' stores the mean shadow
 * visibility over subsamples^3 points inside it (GL_R8, trilinear). From then on the
 * fog's march takes one fetch per step for directional lights inside the region and
 * falls back to the shadow map outside it. Bias and softness: the map's depthBias;
 * the PCF softness is replaced by the voxel box filter.
 *
 * The baked layer keeps lightViewProj as its matrix (re-render it before using it as a
 * normal shadow map again). The volume stays until the next bake or
 * R3D_ClearFogSunVisibility(); re-bake whenever the geometry or the light changes.
 * VRAM: one byte per voxel.
 */
R3DAPI void R3D_BakeFogSunVisibility(R3D_ShadowMap map, Matrix lightViewProj, BoundingBox region, float voxelSize, int subsamples);

/** @brief Drops the baked fog sun visibility: the fog samples the shadow map again everywhere. */
R3DAPI void R3D_ClearFogSunVisibility(void);

/** @brief GPU time of the last fog sun-visibility bake in ms (0 = none yet), measured with glFinish. */
R3DAPI float R3D_GetFogSunVisibilityBakeTime(void);

/**
 * @brief Sets a baked world-space occlusion volume for the ambient light.
 *
 * Local monolith patch 11 (see patches.md). 'distance' is a w x h x d grid (x fastest, then
 * y, then z) of one byte per voxel: the signed distance from the voxel centre to the nearest
 * surface (negative inside geometry), decoded as value / 255 * (maxDistance - minDistance) +
 * minDistance metres. Voxel (i, j, k) is centred at min + (i + 0.5, j + 0.5, k + 0.5) * voxelSize.
 * The ambient pass then scales the ambient occlusion of every pixel inside the volume by a
 * distance-field AO estimate (a few trilinear fetches along the normal, 0.15 to 3.2 m out),
 * times 'intensity' (1 = full); outside it, and near its border, the factor fades to 1.
 * It works with or without SSAO/SSIL (it multiplies with them). VRAM: one byte per voxel.
 * The volume stays until the next call or R3D_ClearWorldOcclusion().
 */
R3DAPI void R3D_SetWorldOcclusion(const unsigned char *distance, int w, int h, int d, Vector3 min, float voxelSize,
                                  float minDistance, float maxDistance, float intensity);

/** @brief Drops the world occlusion volume (and frees its texture). */
R3DAPI void R3D_ClearWorldOcclusion(void);

/**
 * @brief Sets a baked sky-visibility volume for the ambient light.
 *
 * Local monolith patch 52 (see patches.md). 'visibility' is a w x h x d grid (x fastest, then y,
 * then z) of one byte per voxel: how much of the sky (directly or over one bounce) is seen from the
 * voxel centre, 0 (none: a closed room) to 255 (open sky). Voxel (i, j, k) is centred at
 * min + (i + 0.5, j + 0.5, k + 0.5) * voxelSize. The ambient pass reads it (trilinear) one voxel out
 * along each pixel's normal and scales the ambient light (IBL diffuse and specular) by
 * mix(floor, 1, clamp(v / full, 0, 1)): places that see no sky keep 'floor' of it, places that see
 * at least 'full' of it keep all. Outside the volume, and near its border, the factor fades to 1.
 *
 * Local patch 53: 'edges' (may be NULL) is a grid of the same size of one 16-bit word per voxel:
 * per axis a (x, y, z: 5 bits at bit 5 * a) where geometry cuts the segment from the voxel's centre
 * to the centre of its +a neighbour, 0 = not cut, else k (1..31) for a cut around (k - 0.5) / 31
 * of the way. With it the read leaves out the voxels that geometry separates from the point it
 * reads (a wall or a ceiling thinner than a voxel blends no light from its other side); without it
 * the read is the plain trilinear one.
 * VRAM: one byte per voxel, three with 'edges'. The volume stays until the next call or
 * R3D_ClearSkyVisibility().
 */
R3DAPI void R3D_SetSkyVisibility(const unsigned char *visibility, const unsigned short *edges, int w, int h, int d,
                                 Vector3 min, float voxelSize, float floor, float full);

/** @brief Drops the sky-visibility volume (and frees its texture). */
R3DAPI void R3D_ClearSkyVisibility(void);

/**
 * @brief Sets how far out along the surface normal the deferred ambient pass looks up the sun's shadow.
 *
 * Local monolith patch 54 (see patches.md). The sun (lit in the ambient pass, local patch 25) samples
 * its shadow at P + N * metres instead of at P. A soft shadow's wide PCF disk otherwise needs a large
 * slope bias so a sloped receiver doesn't shadow itself, and that bias, in metres, lets the sun through
 * roofs and walls thinner than it; the offset keeps the disk off the receiver's own surface with small
 * biases instead. 0 (the default) samples at P, as R3D does. Kept until the next call.
 */
R3DAPI void R3D_SetSunNormalOffset(float metres);

/**
 * @brief Queues a probe to be rendered for the current frame.
 *
 * The probe is submitted for rendering during R3D_End(), and must be pushed
 * again on every frame between R3D_Begin() and R3D_End() to remain active.
 *
 * The probe is re-captured whenever updateProbe is true, or when it has never been
 * captured before (so static probes can safely pass false from the start and still
 * get valid data). This happens even if the probe is currently off-screen, so you
 * can safely ignore visibility when driving updateProbe, or factor it in yourself
 * if you want to defer updates for off-screen probes.
 *
 * @param probe The probe data to submit (see R3D_Probe).
 * @param updateProbe Whether the probe's capture should be re-rendered this frame.
 *                    If false, the previously captured content is reused instead.
 */
R3DAPI void R3D_PushProbe(R3D_Probe probe, bool updateProbe);

/**
 * @brief Queues a mesh draw command with position and uniform scale.
 * 
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawMesh(R3D_Mesh mesh, R3D_Material material, Vector3 position, float scale);

/**
 * @brief Queues a mesh draw command with position, rotation and non-uniform scale.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawMeshEx(R3D_Mesh mesh, R3D_Material material, Vector3 position, Quaternion rotation, Vector3 scale);

/**
 * @brief Queues a mesh draw command using a full transform matrix.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawMeshPro(R3D_Mesh mesh, R3D_Material material, Matrix transform);

/**
 * @brief Queues an instanced mesh draw command.
 *
 * Draws multiple instances using the provided instance buffer.
 * Does nothing if the number of instances is <= 0.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawMeshInstanced(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int count);

/**
 * @brief Queues an instanced mesh draw command with an instance range.
 *
 * Draws 'count' instances starting at 'offset' in the instance buffer.
 * Both 'offset' and 'count' are clamped to stay within [0, instances.capacity]:
 *   - offset is clamped to [0, capacity]
 *   - count is clamped to [0, capacity - offset]
 * Does nothing if the resulting count is <= 0.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawMeshInstancedEx(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int offset, int count);

/**
 * @brief As R3D_DrawMeshInstancedEx, but the camera draws only parts of the mesh (local patch 59).
 *
 * For a caller that knows which triangles can't be seen, e.g. those facing away. The geometry pass draws
 * the runs, in their order; every other pass (shadow maps, probes, unlit and blended draws) the whole mesh.
 * `runs` is copied. No runs: the whole mesh everywhere.
 */
R3DAPI void R3D_DrawMeshRuns(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int offset, int count,
                             const R3D_IndexRun* runs, int runCount);

/**
 * @brief A bank of fog: a soft patch of mist with a place and a size (local patch 62).
 *
 * Its footprint is an ellipse in size.x x size.z around `position`, the middle of its floor; it rises to
 * size.y, densest at the floor, and fades to nothing before its border.
 */
typedef struct R3D_FogBank {
    Vector3 position;           ///< Middle of the floor
    Quaternion rotation;        ///< Turn about `position`
    Vector3 size;               ///< Full size along its own axes (m)
    Color color;                ///< What the mist scatters (sRGB); alpha is unused
    float density;              ///< Extinction in its thickest part (1/m)
    float softness;             ///< Share of the radius its edge fades over, 0 to 1
    float noise;                ///< How far patches are eaten out of it, 0 to 1
    float noiseSize;            ///< Size of those patches (m)
    Vector3 noiseOffset;        ///< How far the patches have drifted (m); repeats every R3D_FogBankNoisePeriod()
} R3D_FogBank;

/**
 * @brief Queues fog banks for this frame (local patch 62).
 *
 * Call it between R3D_Begin() and R3D_End(); `banks` is copied. Any number, in any order: those out of view
 * cost nothing on the GPU. They are lit by the frame's first directional light, with its shadow, and by the
 * ambient light. `steps` is how many samples a view ray takes through them (the last call's counts).
 */
R3DAPI void R3D_PushFogBanks(const R3D_FogBank* banks, int count, int steps);

/** @brief The distance (m) after which a bank's noise repeats along each axis: wrap a drift by it. */
R3DAPI float R3D_FogBankNoisePeriod(float noiseSize);

/**
 * @brief Leaves draws the camera can't see for later (local patch 59).
 *
 * `draw(user)` is called at the start of R3D_End, and only when this frame renders something the camera's
 * frustum doesn't bound: a shadow map, a probe or the fog's sun volume. It then queues the draws the
 * caller left out (R3D_Draw*, clusters), at that frame's camera: those outside R3D_GetFrustum() and those
 * that only cast shadows. Lights and probes may be pushed before or after this call.
 */
R3DAPI void R3D_PushLateDraws(void (*draw)(void* user), void* user);

/**
 * @brief Queues an instanced mesh draw command with an instance range and an additional transform.
 *
 * Draws 'count' instances starting at 'offset' in the instance buffer.
 * Both 'offset' and 'count' are clamped to stay within [0, instances.capacity]:
 *   - offset is clamped to [0, capacity]
 *   - count is clamped to [0, capacity - offset]
 * Does nothing if the resulting count is <= 0.
 * The transform is applied to all instances.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawMeshInstancedPro(R3D_Mesh mesh, R3D_Material material, R3D_InstanceBuffer instances, int offset, int count, Matrix transform);

/**
 * @brief Queues a model draw command with position and uniform scale.
 * 
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawModel(R3D_Model model, Vector3 position, float scale);

/**
 * @brief Queues a model draw command with position, rotation and non-uniform scale.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawModelEx(R3D_Model model, Vector3 position, Quaternion rotation, Vector3 scale);

/**
 * @brief Queues a model draw command using a full transform matrix.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawModelPro(R3D_Model model, Matrix transform);

/**
 * @brief Queues an instanced model draw command.
 *
 * Draws multiple instances using the provided instance buffer.
 * Does nothing if the number of instances is <= 0.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawModelInstanced(R3D_Model model, R3D_InstanceBuffer instances, int count);

/**
 * @brief Queues an instanced model draw command with an instance range.
 *
 * Draws 'count' instances starting at 'offset' in the instance buffer.
 * Both 'offset' and 'count' are clamped to stay within [0, instances.capacity]:
 *   - offset is clamped to [0, capacity]
 *   - count is clamped to [0, capacity - offset]
 * Does nothing if the resulting count is <= 0.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawModelInstancedEx(R3D_Model model, R3D_InstanceBuffer instances, int offset, int count);

/**
 * @brief Queues an instanced model draw command with an instance range and an additional transform.
 *
 * Draws 'count' instances starting at 'offset' in the instance buffer.
 * Both 'offset' and 'count' are clamped to stay within [0, instances.capacity]:
 *   - offset is clamped to [0, capacity]
 *   - count is clamped to [0, capacity - offset]
 * Does nothing if the resulting count is <= 0.
 * The transform is applied to all instances.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawModelInstancedPro(R3D_Model model, R3D_InstanceBuffer instances, int offset, int count, Matrix transform);

/**
 * @brief Queues an animated model draw command.
 *
 * Uses the provided animation player to compute the pose.
 * 
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawAnimatedModel(R3D_Model model, R3D_AnimationPlayer player, Vector3 position, float scale);

/**
 * @brief Queues an animated model draw command with position, rotation and non-uniform scale.
 *
 * Uses the provided animation player to compute the pose.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawAnimatedModelEx(R3D_Model model, R3D_AnimationPlayer player, Vector3 position, Quaternion rotation, Vector3 scale);

/**
 * @brief Queues an animated model draw command using a full transform matrix.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawAnimatedModelPro(R3D_Model model, R3D_AnimationPlayer player, Matrix transform);

/**
 * @brief Queues an instanced animated model draw command.
 *
 * Draws multiple animated instances using the provided instance buffer.
 * Does nothing if the number of instances is <= 0.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawAnimatedModelInstanced(R3D_Model model, R3D_AnimationPlayer player, R3D_InstanceBuffer instances, int count);

/**
 * @brief Queues an instanced animated model draw command with an instance range.
 *
 * Draws 'count' animated instances starting at 'offset' in the instance buffer.
 * Both 'offset' and 'count' are clamped to stay within [0, instances.capacity]:
 *   - offset is clamped to [0, capacity]
 *   - count is clamped to [0, capacity - offset]
 * Does nothing if the resulting count is <= 0.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawAnimatedModelInstancedEx(R3D_Model model, R3D_AnimationPlayer player, R3D_InstanceBuffer instances, int offset, int count);

/**
 * @brief Queues an instanced animated model draw command with an instance range and an additional transform.
 *
 * Draws 'count' animated instances starting at 'offset' in the instance buffer.
 * Both 'offset' and 'count' are clamped to stay within [0, instances.capacity]:
 *   - offset is clamped to [0, capacity]
 *   - count is clamped to [0, capacity - offset]
 * Does nothing if the resulting count is <= 0.
 * The transform is applied to all instances.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawAnimatedModelInstancedPro(R3D_Model model, R3D_AnimationPlayer player, R3D_InstanceBuffer instances, int offset, int count, Matrix transform);

/**
 * @brief Queues a decal draw command with position and uniform scale.
 * 
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawDecal(R3D_Decal decal, Vector3 position, float scale);

/**
 * @brief Queues a decal draw command with position, rotation and non-uniform scale.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawDecalEx(R3D_Decal decal, Vector3 position, Quaternion rotation, Vector3 scale);

/**
 * @brief Queues a decal draw command using a full transform matrix.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawDecalPro(R3D_Decal decal, Matrix transform);

/**
 * @brief Queues an instanced decal draw command.
 *
 * Draws multiple instances using the provided instance buffer.
 * Does nothing if the number of instances is <= 0.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawDecalInstanced(R3D_Decal decal, R3D_InstanceBuffer instances, int count);

/**
 * @brief Queues an instanced decal draw command with an instance range.
 *
 * Draws 'count' instances starting at 'offset' in the instance buffer.
 * Both 'offset' and 'count' are clamped to stay within [0, instances.capacity]:
 *   - offset is clamped to [0, capacity]
 *   - count is clamped to [0, capacity - offset]
 * Does nothing if the resulting count is <= 0.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawDecalInstancedEx(R3D_Decal decal, R3D_InstanceBuffer instances, int offset, int count);

/**
 * @brief Queues an instanced decal draw command with an instance range and an additional transform.
 *
 * Draws 'count' instances starting at 'offset' in the instance buffer.
 * Both 'offset' and 'count' are clamped to stay within [0, instances.capacity]:
 *   - offset is clamped to [0, capacity]
 *   - count is clamped to [0, capacity - offset]
 * Does nothing if the resulting count is <= 0.
 * The transform is applied to all instances.
 *
 * The command is executed during R3D_End().
 */
R3DAPI void R3D_DrawDecalInstancedPro(R3D_Decal decal, R3D_InstanceBuffer instances, int offset, int count, Matrix transform);

#ifdef __cplusplus
} // extern "C"
#endif

/** @} */ // end of Draw

#endif // R3D_DRAW_H
