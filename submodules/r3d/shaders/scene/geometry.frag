/* geometry.frag -- Fragment shader used for rendering in G-buffers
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
#if defined(GEOMETRY_FADE)
#include <ubo/view.glsl>
#endif
#include <lib/math.glsl>

// ================================
// In - Varyings
// ================================

smooth in vec3 vPosition;       //< For custom shaders
smooth in vec2 vTexCoord;
flat   in vec3 vEmission;
smooth in vec4 vColor;
smooth in mat3 vTBN;

smooth in float vLinearDepth;

// ================================
// Out - Fragments
// ================================

// Local patch 67: WebGL 2 promises only 4 targets, and many Android phones have no more. There the
// G-buffer is filled in two rounds by the same program, so that both have the same depths.
#if defined(R3D_FOUR_TARGETS)
layout(location = 0) out vec4 FragPart0;
layout(location = 1) out vec4 FragPart1;
layout(location = 2) out vec4 FragPart2;
layout(location = 3) out vec4 FragPart3;
uniform bool uSecondPart;
#else
layout(location = 0) out vec3  FragAlbedo;
layout(location = 1) out vec2  FragNormal;
layout(location = 2) out vec2  FragGeomNormal;
layout(location = 3) out vec4  FragORM;
layout(location = 4) out float FragDepth;
layout(location = 5) out vec3  FragRadiance;
#endif

// ================================
// Samplers & Uniforms
// ================================

uniform sampler2D uAlbedoMap;
uniform sampler2D uNormalMap;
uniform sampler2D uEmissionMap;
uniform sampler2D uOrmMap;

uniform float uAlphaCutoff;
uniform float uNormalScale;
uniform float uOcclusion;
uniform float uRoughness;
uniform float uMetalness;
uniform float uSpecular;

#if defined(GEOMETRY_PREPASS)
// Monolith patch (depth pre-pass): this variant is used both for the depth-only
// pre-pass (uDepthOnly, colour writes masked) and for the shading pass after it,
// so gl_Position, and thus the depth tested with GL_EQUAL, comes from the same
// program. It has no alpha test (R3D_NO_ALPHA_TEST): without any `discard` the
// driver can keep early depth/stencil tests while the shading pass writes stencil.
uniform bool uDepthOnly;
#endif

#if defined(GEOMETRY_FADE)
// Local patch 58: a draw that dissolves over a band of distances from the camera: x = where the
// band starts, y = 1 / its length. The pattern is the pixel's own (interleaved gradient noise), so
// it is the same every frame.
uniform vec2 uFade;
#endif

// ================================
// User Override
// ================================

#include <user/scene.frag>

// ================================
// Main Function
// ================================

void main()
{
#if defined(GEOMETRY_PREPASS)
    if (uDepthOnly) return;
#endif

#if defined(GEOMETRY_FADE)
    float gone = clamp((distance(vPosition, uView.position) - uFade.x) * uFade.y, 0.0, 1.0);
    float pattern = fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(0.06711056, 0.00583715))));
    if (pattern < gone) discard;
#endif

    SceneFragment(vTexCoord, vTBN, uAlphaCutoff, 1.0);

    mat3 TBN = mat3(TANGENT, BITANGENT, NORMAL);
    vec3 N = normalize(TBN * M_NormalScale(NORMAL_MAP * 2.0 - 1.0, uNormalScale));
    vec3 gN = NORMAL;

    // Flip for back facing triangles with double sided meshes
    if (!gl_FrontFacing) N = -N, gN = -gN;

#if defined(R3D_FOUR_TARGETS)
    if (uSecondPart)
    {
        FragPart0 = vec4(vLinearDepth, 0.0, 0.0, 1.0);
        FragPart1 = vec4(EMISSION, 1.0);
        FragPart2 = FragPart3 = vec4(0.0);
        return;
    }
    FragPart0 = vec4(ALBEDO, 1.0);
    FragPart1 = vec4(M_EncodeOctahedral(N), 0.0, 1.0);
    FragPart2 = vec4(M_EncodeOctahedral(gN), 0.0, 1.0);
    FragPart3 = vec4(OCCLUSION, ROUGHNESS, METALNESS, SPECULAR);
#else
    FragAlbedo     = ALBEDO;
    FragNormal     = M_EncodeOctahedral(N);
    FragGeomNormal = M_EncodeOctahedral(gN);
    FragORM        = vec4(OCCLUSION, ROUGHNESS, METALNESS, SPECULAR);
    FragDepth      = vLinearDepth;
    FragRadiance   = EMISSION;
#endif
}
