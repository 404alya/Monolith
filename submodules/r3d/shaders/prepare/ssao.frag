/* ssao.frag -- Scalable Ambient Occlusion fragment shader
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

// Adapted from the method proposed by Morgan McGuire et al. in "Scalable Ambient Obscurance"
// SEE: https://research.nvidia.com/publication/2012-06_scalable-ambient-obscurance

#version 330 core

// ================================
// Includes
// ================================

#include <wrap/view.glsl>
#include <lib/math.glsl>
#include <ubo/fx.glsl>

// ================================
// Constants
// ================================

// The 2x2 quad shares one stratified pattern: each pixel takes a quarter of the radii, and the
// four +- pairs of a ring point in 8 even directions. The 3x3 blur averages the quad exactly.
const int   PHASE_2X2[4]  = int[4](0, 2, 3, 1);
// Local patch 67: not a float array, which the compiler of some Mali phones refuses (S0032)
const vec4  PHASE_SPIN    = vec4(0.0, 0.5 * M_PI, 0.25 * M_PI, 0.75 * M_PI);

// Rotation by PI / golden ratio: decorrelates direction from radius between rings
const mat2 GOLDEN_ROT = mat2(-0.3623748, 0.9320324, -0.9320324, -0.3623748);

// ================================
// In - Varyings
// ================================

noperspective in vec2 vTexCoord;

// ================================
// Out - Fragments
// ================================

out float FragOcclusion;

// ================================
// Samplers & Uniforms
// ================================

uniform sampler2D uNormalTex;
uniform sampler2D uDepthTex;

// ================================
// Helper Functions
// ================================

float EvalTap(ivec2 rawOffset, ivec2 depthTexSize, vec2 depthTexInv, vec3 position, vec3 normal, float radiusSq, float bias)
{
    ivec2 pixelOffset = clamp(rawOffset, ivec2(0), depthTexSize - 1);
    if (!all(equal(pixelOffset, rawOffset))) return 0.0;

    float sampleDepth = texelFetch(uDepthTex, pixelOffset, 0).r;
    vec3 samplePos = V_GetViewPosition((vec2(pixelOffset) + 0.5) * depthTexInv, sampleDepth);
    vec3 v = samplePos - position;

    float vv = dot(v, v);
    float vn = dot(v, normal);

    const float epsilon = 0.02;
    float f = max(radiusSq - vv, 0.0);
    return f * f * f * max((vn - bias) / (epsilon + vv), 0.0);
}

// ================================
// Main Function
// ================================

void main()
{
    ivec2 depthTexSize = textureSize(uDepthTex, 0);
    vec2 depthTexInv = 1.0 / vec2(depthTexSize);

    ivec2 pixelCoord = ivec2(gl_FragCoord.xy);

    float depth = texelFetch(uDepthTex, pixelCoord, 0).r;
    vec3 position = V_GetViewPosition(vTexCoord, depth);
    vec3 normal = V_GetViewNormal(uNormalTex, pixelCoord);

    float projScale = abs(uView.proj[1][1]) * float(depthTexSize.y) * 0.5;
    float ssRadius = projScale * uSsao.radius / max(depth, 1e-4);

    float distFade = smoothstep(1.5, 4.5, ssRadius);
    if (distFade <= 0.0)
    {
        FragOcclusion = 1.0;
        return;
    }

    float radiusSq = uSsao.radius * uSsao.radius;
    int pairs = max(2, (uSsao.sampleCount + 1) / 2);

    // Fades to one shared pattern when the radius is only a few pixels
    ivec2 cell = pixelCoord & 1;
    int phase = PHASE_2X2[cell.y * 2 + cell.x];
    float phaseScale = smoothstep(3.0, 10.0, ssRadius);
    float jitter = mix(0.5, (float(phase) + 0.5) * 0.25, phaseScale);
    float spin = phaseScale * PHASE_SPIN[phase];
    vec2 dir = vec2(cos(spin), sin(spin));

    float aoSum = 0.0;
    for (int i = 0; i < pairs; i++)
    {
        // r = R * alpha^2 is dense near the contact; dr = 2 * alpha keeps the integral unchanged
        float alpha = (float(i) + jitter) / float(pairs);
        float rPx = max(ssRadius * alpha * alpha, 1.0);
        ivec2 o = ivec2(round(dir * rPx));

        float tap = EvalTap(pixelCoord + o, depthTexSize, depthTexInv, position, normal, radiusSq, uSsao.bias)
                  + EvalTap(pixelCoord - o, depthTexSize, depthTexInv, position, normal, radiusSq, uSsao.bias);
        aoSum += 2.0 * alpha * tap;
        dir = GOLDEN_ROT * dir;
    }

    float r3 = radiusSq * uSsao.radius;
    aoSum /= r3 * r3 * float(2 * pairs);

    FragOcclusion = max(0.0, 1.0 - distFade * aoSum * uSsao.intensity);
}
