/* ssao_blur.frag -- 1D separable edge-aware SSAO blur matched to 2x2 rotation
 *
 * Covers a 3x3 full-res footprint across two passes (uDirection = (1, 0) then (0, 1))
 * with axis weights (0.5, 1.0, 0.5) so the 2x2 rotation pattern cancels on smooth
 * surfaces while staying tight at corners and silhouettes.
 */

#version 330 core

// ================================
// Includes
// ================================

#include <wrap/view.glsl>

// ================================
// In - Varyings
// ================================

noperspective in vec2 vTexCoord;

// ================================
// Out - Fragments
// ================================

out vec4 FragColor;

// ================================
// Samplers & Uniforms
// ================================

uniform sampler2D uSourceTex;
uniform sampler2D uNormalTex;
uniform sampler2D uDepthTex;
uniform vec2 uDirection;

// ================================
// Constants
// ================================

const float NORMAL_SHARPNESS = 20.0;

// ================================
// Main Function
// ================================

void main()
{
    ivec2 resolution = textureSize(uSourceTex, 0);
    ivec2 pixCoord = ivec2(gl_FragCoord.xy);
    ivec2 dir = ivec2(uDirection);

    float centerDepth = texelFetch(uDepthTex, pixCoord, 0).r;
    vec3 cp = V_GetViewPosition(vTexCoord, centerDepth);
    // Monolith patch 49: one fetch and decode of the centre normal; the view normal is
    // V_GetViewNormal's own transform of it
    vec3 cnWorld = V_GetWorldNormal(uNormalTex, pixCoord);
    vec3 cn = V_GetViewNormal(cnWorld);

    float invPlaneTol = 1.0 / (0.05 + 0.005 * centerDepth);

    float result = texelFetch(uSourceTex, pixCoord, 0).r;
    float weightSum = 1.0;

    for (int k = -1; k <= 1; k += 2)
    {
        ivec2 sc = pixCoord + dir * k;
        if (any(lessThan(sc, ivec2(0))) || any(greaterThanEqual(sc, resolution))) continue;

        float planeTerm = dot(V_GetViewPosition(uDepthTex, sc) - cp, cn) * invPlaneTol;
        float normalDiff = 1.0 - dot(cnWorld, V_GetWorldNormal(uNormalTex, sc));
        float w = 0.5 * exp(-planeTerm * planeTerm - normalDiff * normalDiff * NORMAL_SHARPNESS);

        result += texelFetch(uSourceTex, sc, 0).r * w;
        weightSum += w;
    }

    FragColor = vec4(result / weightSum);
}
