/* unlit.frag -- Fragment shader used for unlit objects
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

#version 330 core

// ================================
// Includes
// ================================

#include <ubo/frame.glsl>
#include <wrap/fog.glsl>
#if defined(FOG_BANKS)
#include <wrap/fogbank.glsl>
#endif

// ================================
// In - Varyings
// ================================

smooth in vec3 vPosition;       //< For custom shaders
smooth in vec2 vTexCoord;
smooth in vec4 vColor;

smooth in float vLinearDepth;

// ================================
// Out - Fragments
// ================================

layout(location = 0) out vec4 FragColor;

// ================================
// Samplers & Uniforms
// ================================

uniform sampler2D uAlbedoMap;
uniform float uAlphaCutoff;
uniform float uCutoffSign;

// Local patch 58: the band of distances the draw dissolves over (see geometry.frag); y = 0: none
uniform vec2 uFade;
uniform vec3 uViewPosition;

// ================================
// User Override
// ================================

#include <user/scene.frag>

// ================================
// Main Function
// ================================

void main()
{
    if (uFade.y > 0.0)
    {
        float gone = clamp((distance(vPosition, uViewPosition) - uFade.x) * uFade.y, 0.0, 1.0);
        float pattern = fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(0.06711056, 0.00583715))));
        if (pattern < gone) discard;
    }

    SceneFragment(vTexCoord, mat3(1.0), uAlphaCutoff, uCutoffSign);

    FragColor = vec4(ALBEDO, ALPHA);
    FragColor = FogColorMix(FragColor, vLinearDepth);
#if defined(FOG_BANKS)
    FragColor = FogBankMix(FragColor, gl_FragCoord.xy * uFrame.texelSize, distance(vPosition, uViewPosition));   // (local patch 62)
#endif
}
