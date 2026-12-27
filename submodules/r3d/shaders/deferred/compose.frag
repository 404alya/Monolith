/* compose.frag -- Deferred pipeline composition fragment shader
 *
 * Composes the final scene by combining the outputs from
 * the deferred rendering pipeline.
 *
 * Copyright (c) 2025-2026 Victor Le Juez
 *
 * This software is distributed under the terms of the accompanying LICENSE file.
 * It is provided "as-is", without any express or implied warranty.
 */

#version 330 core

// ================================
// Includes
// ================================

#include <wrap/view.glsl>
#include <lib/color.glsl>
#include <lib/pbr.glsl>

// ================================
// In - Varyings
// ================================

noperspective in vec2 vTexCoord;

// ================================
// Out - Fragments
// ================================

layout(location = 0) out vec4 FragColor;

// ================================
// Samplers & Uniforms
// ================================

uniform sampler2D uAlbedoTex;
uniform sampler2D uRadianceTex;
uniform sampler2D uSpecularTex;
uniform sampler2D uOrmTex;
uniform sampler2D uSsrTex;

uniform float uSsrNumLevels;

// Local patch 64: with box probes the reflection found on the screen weighs what the probe's does, or it would
// change its brightness where one takes over from the other
uniform sampler2D uNormalTex;
uniform sampler2D uDepthTex;
uniform sampler2D uBrdfLutTex;
uniform bool uProbeBoxes;

// ================================
// Main Function
// ================================

void main()
{
    vec3 albedo = texelFetch(uAlbedoTex, ivec2(gl_FragCoord.xy), 0).rgb;
    vec3 radiance = texelFetch(uRadianceTex, ivec2(gl_FragCoord.xy), 0).rgb;
    vec3 specular = texelFetch(uSpecularTex, ivec2(gl_FragCoord.xy), 0).rgb;

    vec4 orm = texelFetch(uOrmTex, ivec2(gl_FragCoord).xy, 0);
    vec4 ssr = C_UnTonemap(textureLod(uSsrTex, vTexCoord, orm.y * uSsrNumLevels));

    vec3 F0 = PBR_F0(orm.z, orm.w, albedo);
    vec3 kS_approx = F0 * (1.0 - orm.y * 0.5);

    if (uProbeBoxes)
    {
        vec3 N = V_GetViewNormal(uNormalTex, ivec2(gl_FragCoord.xy));
        vec3 V = -normalize(V_GetViewPosition(vTexCoord, texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r));
        vec2 brdf = texture(uBrdfLutTex, vec2(max(dot(N, V), 1e-4), orm.y)).xy;
        kS_approx = F0 * brdf.x + brdf.y;
    }

    specular = mix(specular, kS_approx * ssr.rgb, ssr.a);

    FragColor = vec4(radiance + specular, 1.0);
}
