/* env.glsl -- Env data structures and uniform block.
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

struct E_Probe {
    vec3  position;
    float falloff;
    float range;
    int   layer;
};

// Local patch 64: a reflection probe with a box
struct E_ProbeBox {
    vec4 eye;       //< where its picture was taken; w: layer
    vec4 center;    //< middle of the box; w: 1 / fade
    vec4 halfSize;  //< w: strength, 0 to 1
    vec4 axisX;     //< the box's own axes in the world (z = x cross y)
    vec4 axisY;
    vec4 wallMin;   //< where the walls are, from the center along those axes
    vec4 wallMax;
};

struct E_Ambient {
    vec4  rotation;
    vec4  color;
    float energy;
    int   irradiance;
    int   prefilter;
};

layout(std140) uniform EnvBlock {
    E_Probe   uIlluminationProbes[MAX_ILLUMINATION_PROBES];
    E_Probe   uReflectionProbes[MAX_REFLECTION_PROBES];
    E_Ambient uAmbient;

    int uNumIlluminationProbes;
    int uNumReflectionProbes;
    int uNumPrefilterLevels;

    // Local patch 64
    int uPrefilterBase;     //< level of the prefilter array the ambient map's chain starts at
    E_ProbeBox uProbeBoxes[MAX_REFLECTION_PROBES];
    int uNumProbeBoxes;
    int uNumProbeBoxLevels;
};
