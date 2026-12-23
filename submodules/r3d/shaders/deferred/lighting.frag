/* lighting.frag -- Fragment shader for applying direct lighting for deferred shading
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

#version 330 core

// ================================
// Extensions
// ================================

#ifndef GL_ES   // (local patch 38: the ES prelude has the extensions)
#extension GL_ARB_texture_cube_map_array : enable
#endif

// ================================
// Includes
// ================================

#include <lib/cube_array.glsl>
#include <lib/math.glsl>
#include <lib/pbr.glsl>

// ================================
// In - Varyings
// ================================

noperspective in vec2 vTexCoord;

// ================================
// Out - Fragments
// ================================

layout(location = 0) out vec4 FragRadiance;
layout(location = 1) out vec4 FragSpecular;

// ================================
// Uniforms
// ================================

uniform sampler2D uAlbedoTex;
uniform sampler2D uNormalTex;
uniform sampler2D uDepthTex;
uniform sampler2D uOrmTex;

uniform sampler2DArrayShadow uShadowDirTex;
uniform sampler2DArrayShadow uShadowSpotTex;
uniform CubeArrayShadow uShadowOmniTex;

// Local patch 31: the LIGHT_DISCARD variant discards unlit pixels instead of adding 0. The
// variant without it (a light whose clip box marked the stencil, patch 23) has no discard
// at all: a discard in the program costs even where it never runs (late stencil test).
#ifdef LIGHT_DISCARD
#   define UNLIT() discard
#else
#   define UNLIT() { FragRadiance = vec4(0.0); FragSpecular = vec4(0.0); return; }
#endif

// ================================
// Helper Includes
// ================================

#include <wrap/light.glsl>
#include <wrap/view.glsl>

// ================================
// Main Function
// ================================

void main()
{
    ivec2 pixCoord = ivec2(gl_FragCoord.xy);

    /* Get position and normal in world space */

    float depth = texelFetch(uDepthTex, pixCoord, 0).r;
#ifndef LIGHT_DISCARD
    vec3 N = V_GetWorldNormal(uNormalTex, pixCoord);
#endif
    vec3 P = V_GetWorldPosition(vTexCoord, depth);

    /* Outside the light's clip box: no light (local patch 16, keeps unshadowed lights out of the floor below) */

    if (any(lessThan(P, uLight.clipMin)) || any(greaterThan(P, uLight.clipMax))) UNLIT();

    /* Compute light direction */

    vec3 Ldelta = uLight.position - P;
    float Ldist = length(Ldelta);
    vec3 L = (uLight.type == LIGHT_DIR) ? -uLight.direction : Ldelta / max(Ldist, 1e-4);

    /* Local patch 31: where Ldist / range >= 1 (the same expression as the attenuation
       below, so the same value) the attenuation is pow(0, falloff) = 0 (falloff > 0) and
       the light adds exactly 0: write nothing, before the normal, albedo and ORM reads.
       Most of a near light's screen rect lies outside its sphere. Outside a spot's outer
       cone the cone factor below, smoothstep(0, 1, x) with x <= 0 (the same expression),
       is exactly 0 too; a NaN x (inner == outer and theta == outer) is not discarded. */

#ifdef LIGHT_DISCARD
    if (uLight.type != LIGHT_DIR && uLight.falloff > 0.0 && Ldist / uLight.range >= 1.0) discard;
    if (uLight.type == LIGHT_SPOT &&
        (dot(L, -uLight.direction) - uLight.outerCutOff) / (uLight.innerCutOff - uLight.outerCutOff) <= 0.0) discard;
    vec3 N = V_GetWorldNormal(uNormalTex, pixCoord);
#endif

    /* Compute the dot product of the normal and light direction */

    float NoL = dot(N, L);

    /* Local patch 55: a light with a fill also reaches what it doesn't hit directly */

    if (NoL <= 0.0 && uLight.fill <= 0.0) UNLIT();

    /* Sample albedo and ORM buffers */

    vec3 albedo = texelFetch(uAlbedoTex, pixCoord, 0).rgb;
    vec4 orm = texelFetch(uOrmTex, pixCoord, 0);

    if (NoL <= 0.0) // only with a fill (local patch 55)
    {
        float reach = pow(1.0 - clamp(Ldist / uLight.range, 0.0, 1.0), uLight.falloff);
        if (uLight.type == LIGHT_SPOT)
        {
            float theta = dot(L, -uLight.direction);
            float epsilon = (uLight.innerCutOff - uLight.outerCutOff);
            reach *= smoothstep(0.0, 1.0, (theta - uLight.outerCutOff) / epsilon);
        }
        FragRadiance = vec4(albedo * (uLight.color * uLight.energy) * (1.0 - orm.b) * (uLight.fill * reach), 1.0);
        FragSpecular = vec4(0.0);
        return;
    }

    /* Compute view direction and the dot product of the normal and view direction */

    vec3 V = normalize(uView.position - P);
    float NoV = max(dot(N, V), 1e-4);

    /* Compute the halfway vector between the view and light directions */

    vec3 H = normalize(V + L);

    float LoH = max(dot(L, H), 0.0);
    float NoH = max(dot(N, H), 0.0);

    /* Compute light color energy */

    vec3 lightColE = uLight.color * uLight.energy;

    /* Compute diffuse lighting */

    vec3 diff = L_Diffuse(orm.g, NoV, NoL, LoH);
    diff *= albedo * lightColE * (1.0 - orm.b);

    /* Compute specular lighting */

    vec3 F0 = PBR_F0(orm.b, orm.w, albedo);
    vec3 spec = L_Specular(F0, orm.g, NoV, NoL, NoH, LoH);
    spec *= lightColE * uLight.specular;

    /* Compute shadow factor */

    float shadow = 1.0;

    if (uLight.type != LIGHT_DIR)
    {
        float atten = pow(1.0 - clamp(Ldist / uLight.range, 0.0, 1.0), uLight.falloff);
        shadow *= atten;
    }

    if (uLight.type == LIGHT_SPOT)
    {
        float theta = dot(L, -uLight.direction);
        float epsilon = (uLight.innerCutOff - uLight.outerCutOff);
        shadow *= smoothstep(0.0, 1.0, (theta - uLight.outerCutOff) / epsilon);
    }

    float reach = shadow; // attenuation and cone, without the shadow map (local patch 55)

    if (uLight.shadowLayer >= 0 && uLight.shadowOpacity != 0.0 && shadow > 1e-4)
    {
        mat2 diskRot = L_ShadowDebandingMatrix(gl_FragCoord.xy);
        // Fade by distance from the eye, not view depth: view depth changes when the
        // camera only turns (local patch 4, see patches.md)
        float eyeDist = length(P - uView.position);
        switch (uLight.type)
        {
        case LIGHT_DIR:  shadow *= L_SampleShadowDir(uLight, P, eyeDist, eyeDist, NoL, diskRot); break;
        case LIGHT_SPOT: shadow *= L_SampleShadowSpot(uLight, P, NoL, diskRot); break;
        case LIGHT_OMNI: shadow *= L_SampleShadowOmni(uLight, P, NoL, diskRot); break;
        }
    }

    /* Compute final lighting contribution */

    FragRadiance = vec4(diff * shadow, 1.0);

    /* Local patch 55: the fill, strongest where the light strikes least (at a grazing angle or in shadow);
       it joins the value of the faces turned away above at NoL = 0 */

    if (uLight.fill > 0.0)
        FragRadiance.rgb += albedo * lightColE * (1.0 - orm.b) * (uLight.fill * (reach - NoL * shadow));
    FragSpecular = vec4(spec * shadow, 1.0);
}
