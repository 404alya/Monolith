/* light.glsl -- Light data structures and uniform block.
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

#define LIGHT_DIR   0
#define LIGHT_SPOT  1
#define LIGHT_OMNI  2

struct Light {
    mat4 viewProj;
    vec3 color;
    vec3 position;
    vec3 direction;
    float energy;
    float specular;
    float range;
    float falloff;
    float innerCutOff;
    float outerCutOff;
    float fogEnergy;
    float shadowSoftness;
    float shadowOpacity;
    float shadowDepthBias;
    float shadowSlopeBias;
    float shadowFar;
    int shadowLayer;        //< less than zero if no shadows
    int type;
    int shadowTier;         //< omni cube tier, 0 = full size (local patch 34)
    int shadowCascades;     //< cascades of a sun, 0 or 1 = not cascaded (local patch 41)
    float fill;             //< diffuse fill on what the light doesn't hit directly (local patch 55)
    vec3 clipMin;           //< world-space clip box (local patch 16); +-1e30 without one
    vec3 clipMax;
    mat4 cascadeViewProj[3]; //< cascade k (1..3) = [k-1]; cascade 0 is viewProj
    ivec4 cascadeLayer;      //< array layer of cascade k
    vec4 cascadeEnd;         //< cascade k is used up to this eye distance (m)
    vec4 cascadeDepthBias;
    vec4 cascadeSlopeBias;
    vec4 cascadeSoftness;    //< PCF radius of cascade k (uv units of the layer)
};

#ifdef MAX_LIGHTS_FORWARD
layout(std140) uniform LightArrayBlock {
    Light uLights[MAX_LIGHTS_FORWARD];
    int uNumLights;
};
#else
layout(std140) uniform LightBlock {
    Light uLight;
};
#endif
