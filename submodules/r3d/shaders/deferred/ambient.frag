/* ambient.frag -- Fragment shader for applying ambient lighting for deferred shading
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
#include <lib/sampling.glsl>
#include <lib/color.glsl>
#include <lib/math.glsl>
#include <lib/pbr.glsl>
#include <ubo/fx.glsl>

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
// Samplers & Uniforms
// ================================

uniform sampler2D uAlbedoTex;
uniform sampler2D uNormalTex;
uniform sampler2D uDepthTex;
uniform sampler2D uSsaoTex;
uniform sampler2D uSsgiTex;
uniform sampler2D uSsilTex;
uniform sampler2D uOrmTex;

uniform CubeArray uIrradianceTex;
uniform CubeArray uPrefilterTex;
uniform sampler2D uBrdfLutTex;

// Local patch 11: baked world-space occlusion (R3D_SetWorldOcclusion)
uniform sampler3D uWorldAoTex;      //< signed distance to the nearest surface, encoded in [0, 1]
uniform bool uWorldAoEnabled;
uniform vec3 uWorldAoMin;           //< volume corner (world)
uniform vec3 uWorldAoInvExtent;     //< 1 / volume size
uniform vec2 uWorldAoDecode;        //< distance (m) = value * x + y
uniform float uWorldAoIntensity;

// Local patch 52: baked sky visibility (R3D_SetSkyVisibility)
uniform sampler3D uSkyVisTex;       //< r: how much sky a voxel sees, 0 (none) to 1 (open sky)
                                    //  g, b: the low and high byte of its edge word (uSkyEdgeEnabled)
uniform bool uSkyVisEnabled;
uniform vec3 uSkyVisMin;            //< volume corner (world)
uniform vec3 uSkyVisInvExtent;      //< 1 / volume size
uniform vec3 uSkyVisParams;         //< offset along the normal (m: one voxel), floor, 1 / full
uniform bool uSkyEdgeEnabled;       //< local patch 53: the edge words are there: per voxel where geometry cuts the
                                    //  segments to its +x, +y, +z neighbours' centres (5 bits each, 0 = not cut).
                                    //  Local patch 66: in uSkyVisTex, not in a texture of their own (this pass
                                    //  has 16 samplers, the most a web browser on a Mac allows)

// Local patch 25: the sun (the first visible directional light, in uLight) is lit here, not
// in the lights pass, which saves its G-buffer read and its blend into both targets
uniform sampler2DArrayShadow uShadowDirTex;
uniform sampler2DArrayShadow uShadowSpotTex;    //< unused, for wrap/light.glsl
uniform CubeArrayShadow uShadowOmniTex;  //< unused, for wrap/light.glsl
uniform sampler2DArray uShadowDirMinMaxTex;     //< RG = min/max depth per 16x16 texels
uniform bool uSunEnabled;
uniform bool uSunMinMax;                        //< uShadowDirMinMaxTex is valid
uniform mat4 uSunFarViewProj;                   //< local patch 50: the sun's far map (uSunFar.w >= 0)
uniform vec4 uSunFar;                           //< depth bias, slope bias, softness (uv), layer (-1: none)
uniform float uSunFarFogDist;                   //< local patch 51: no sun shadow past it (the fog hides it)
uniform float uSunNormalOffset;                 //< local patch 54: the sun shadow is looked up this far out along N (m)

// Local patch 26: without SSR this pass also does compose.frag's work (scene = radiance +
// specular): it reads the two targets (emission and the lights pass) and writes the scene
uniform sampler2D uRadianceTex;
uniform sampler2D uSpecularTex;
uniform bool uCompose;

// ================================
// Helper Includes
// ================================

#include <wrap/view.glsl>
#include <wrap/env.glsl>

// The sun's min/max early-out runs where uSunMinMax says so (see wrap/light.glsl)
#define L_SHADOW_DIR_MINMAX
#define L_SUN_MINMAX_ON uSunMinMax
// Local patch 50: the sun's far map takes over past its range (L_SampleShadowDir)
#define L_SUN_FAR
#include <wrap/light.glsl>

// ================================
// World-space occlusion (local patch 11)
// ================================

// Distance-field ambient occlusion: how far the surface is from other surfaces at a few
// heights above it along its normal. A point h metres out from a surface with nothing else
// near is h from every surface; any nearer surface makes it less, and the shortfall is the
// occlusion. Static (a function of the world position and normal only), so it never
// changes when the camera turns, and it sees occluders that are off screen.
float WorldOcclusion(vec3 P, vec3 N)
{
    const vec4 H = vec4(0.15, 0.4, 0.9, 1.8);     // and 3.2 (local patch 67: not a float array, see lib/cube_array.glsl)

    vec3 uvw = (P - uWorldAoMin) * uWorldAoInvExtent;
    vec3 edge = min(uvw, 1.0 - uvw);
    float inside = clamp(min(edge.x, min(edge.y, edge.z)) * 32.0, 0.0, 1.0);
    if (inside <= 0.0) return 1.0;

    float occ = 0.0, wsum = 0.0, w = 1.0;
    for (int i = 0; i < 5; i++)
    {
        float h = (i < 4) ? H[i] : 3.2;
        vec3 q = (P + N * h - uWorldAoMin) * uWorldAoInvExtent;
        float d = texture(uWorldAoTex, q).r * uWorldAoDecode.x + uWorldAoDecode.y;
        occ += w * clamp((h - d) / h, 0.0, 1.0);
        wsum += w;
        w *= 0.75;
    }

    float ao = clamp(1.0 - uWorldAoIntensity * occ / wsum, 0.0, 1.0);
    return mix(1.0, ao, inside);
}

// ================================
// Sky visibility (local patch 52)
// ================================

// Local patch 53: the volume at uvw like a trilinear read, but each of the 8 voxels is weighted by
// how little geometry separates it from the point read. Per axis, the 4 voxel edges along it that
// geometry cuts (bilinear weights over the other two axes) shut out the voxels on the far side of
// the cut from the point; the rest are renormalised. A wall or a ceiling thinner than a voxel that
// lies between two rows of voxel centres then blends no light from its other side into the room.
// Where no voxel is left (a point between two close walls) it falls back to the trilinear value.
float SkyVisRead(vec3 uvw)
{
    ivec3 dim = textureSize(uSkyVisTex, 0);
    vec3 g = uvw * vec3(dim) - 0.5;
    vec3 b = floor(g);
    vec3 f = g - b;
    ivec3 i0 = ivec3(b), top = dim - 1;

    float val[8];
    uint code[8];
    for (int k = 0; k < 8; k++)
    {
        ivec3 c = clamp(i0 + ivec3(k & 1, (k >> 1) & 1, k >> 2), ivec3(0), top);
        vec3 voxel = texelFetch(uSkyVisTex, c, 0).rgb;
        val[k] = voxel.r;
        uvec2 bytes = uvec2(voxel.gb * 255.0 + 0.5);
        code[k] = (k == 7) ? 0u : (bytes.x | (bytes.y << 8u));   // (voxel 7 owns none of the 12 edges)
    }

    // shutLo[a] / shutHi[a]: how much of the low / high side along axis a the cuts hide from the point
    vec3 shutLo = vec3(0.0), shutHi = vec3(0.0);
    for (int k = 0; k < 8; k++)
    {
        ivec3 o = ivec3(k & 1, (k >> 1) & 1, k >> 2);
        for (int a = 0; a < 3; a++)
        {
            if (o[a] != 0) continue;    // the edge along a starts at the low voxel
            uint q = (code[k] >> uint(5 * a)) & 31u;
            if (q == 0u) continue;
            float w = 1.0;
            for (int e = 0; e < 3; e++)
            {
                if (e != a) w *= (o[e] != 0) ? f[e] : 1.0 - f[e];
            }
            float t = (float(q) - 0.5) / 31.0;
            if (f[a] < t) shutHi[a] += w;
            else shutLo[a] += w;
        }
    }

    float sum = 0.0, acc = 0.0, tri = 0.0;
    for (int k = 0; k < 8; k++)
    {
        ivec3 o = ivec3(k & 1, (k >> 1) & 1, k >> 2);
        float w = 1.0, open = 1.0;
        for (int a = 0; a < 3; a++)
        {
            w *= (o[a] != 0) ? f[a] : 1.0 - f[a];
            open *= 1.0 - clamp((o[a] != 0) ? shutHi[a] : shutLo[a], 0.0, 1.0);
        }
        tri += w * val[k];
        sum += w * open;
        acc += w * open * val[k];
    }
    return (acc + 1e-3 * tri) / (sum + 1e-3);
}

// The ambient light that reaches P: the volume read one voxel out along the normal (so the voxel
// that decides is in front of the surface, not behind a thin wall), mapped from [0, full] to
// [floor, 1]. Static (world position and normal only); outside the volume and near its border 1.
float SkyVisibility(vec3 P, vec3 N)
{
    vec3 uvw = (P + N * uSkyVisParams.x - uSkyVisMin) * uSkyVisInvExtent;
    vec3 edge = min(uvw, 1.0 - uvw);
    float inside = clamp(min(edge.x, min(edge.y, edge.z)) * 32.0, 0.0, 1.0);
    if (inside <= 0.0) return 1.0;
    float v = uSkyEdgeEnabled ? SkyVisRead(uvw) : texture(uSkyVisTex, uvw).r;
    float sky = mix(uSkyVisParams.y, 1.0, clamp(v * uSkyVisParams.z, 0.0, 1.0));
    return mix(1.0, sky, inside);
}

// ================================
// Sun (local patch 25)
// ================================

// The directional path of lighting.frag, unchanged (its own NoV, the unmodified ORM). Local
// patch 47: the shadow is returned apart (shadowValid 1 where it was looked up), unapplied,
// for main() to take its quad mean in uniform control flow
void SunLight(vec3 P, vec3 N, vec3 albedo, vec4 orm, out vec3 diffOut, out vec3 specOut, out float shadowOut, out float shadowValid)
{
    diffOut = vec3(0.0);
    specOut = vec3(0.0);
    shadowOut = 1.0;
    shadowValid = 0.0;

    if (any(lessThan(P, uLight.clipMin)) || any(greaterThan(P, uLight.clipMax))) return;

    vec3 L = -uLight.direction;
    float NoL = dot(N, L);
    if (NoL <= 0.0) return;

    vec3 V = normalize(uView.position - P);
    float NoV = max(dot(N, V), 1e-4);
    vec3 H = normalize(V + L);
    float LoH = max(dot(L, H), 0.0);
    float NoH = max(dot(N, H), 0.0);

    vec3 lightColE = uLight.color * uLight.energy;

    vec3 diff = L_Diffuse(orm.g, NoV, NoL, LoH);
    diff *= albedo * lightColE * (1.0 - orm.b);

    vec3 F0 = PBR_F0(orm.b, orm.w, albedo);
    vec3 spec = L_Specular(F0, orm.g, NoV, NoL, NoH, LoH);
    spec *= lightColE * uLight.specular;

    if (uLight.shadowLayer >= 0 && uLight.shadowOpacity != 0.0)
    {
        mat2 diskRot = L_ShadowDebandingMatrix(gl_FragCoord.xy);
        float eyeDist = length(P - uView.position);
        // Local patch 54: looked up uSunNormalOffset out along the normal (0: at P, as R3D does)
        shadowOut = L_SampleShadowDir(uLight, P + N * uSunNormalOffset, eyeDist, eyeDist, NoL, diskRot);
        shadowValid = 1.0;
    }

    diffOut = diff;
    specOut = spec;
}

// ================================
// Main Function
// ================================

void main()
{
    ivec2 pixCoord = ivec2(gl_FragCoord.xy);

    vec3 albedo = texelFetch(uAlbedoTex, pixCoord, 0).rgb;
    float depth = texelFetch(uDepthTex, pixCoord, 0).r;
    vec4 orm = texelFetch(uOrmTex, pixCoord, 0);

    vec3 P = V_GetWorldPosition(vTexCoord, depth);
    vec3 N = V_GetWorldNormal(uNormalTex, pixCoord);
    vec3 V = normalize(uView.position - P);
    float NoV = max(dot(N, V), 0.0);

    vec3 F0 = PBR_F0(orm.z, orm.w, albedo);
    vec3 kD = albedo * (1.0 - orm.z);

    vec3 sunDiff = vec3(0.0), sunSpec = vec3(0.0);
    if (uSunEnabled)    // (a uniform: the quad mean below runs in uniform control flow)
    {
        float sunShadow, sunShadowValid;
        SunLight(P, N, albedo, orm, sunDiff, sunSpec, sunShadow, sunShadowValid);   // before the AO changes orm
        sunShadow = L_ShadowQuadMean(sunShadow, sunShadowValid, length(P - uView.position), N);
        sunDiff *= sunShadow;
        sunSpec *= sunShadow;
    }

    vec4 io = vec4(0.0, 0.0, 0.0, 1.0);
    if (uSsil.enabled || uSsao.enabled || uSsgi.enabled)
    {
        if (uSsil.enabled || uSsgi.enabled)
        {
            const float kMinNdotV = 0.05;
            const float kDepthEdgeToleranceMeters = 0.05;
            float depthSharpness = max(NoV, kMinNdotV) / kDepthEdgeToleranceMeters;
            S_UpsampleWeights uw = S_ComputeUpsampleWeights(uDepthTex, vTexCoord, depth, depthSharpness);

            if (uSsil.enabled)
            {
                io = S_Upsample(uSsilTex, uw);
                io.rgb = C_UnTonemap(io.rgb);
                io.rgb *= uSsil.giIntensity;
                io.a = pow(io.a, uSsil.aoPower);
            }

            if (uSsgi.enabled)
            {
                vec3 gi = S_Upsample(uSsgiTex, uw).rgb;
                gi = C_UnTonemap(gi) * uSsgi.intensity;
                io.rgb += gi;
            }
        }

        if (uSsao.enabled)
        {
            float ao = texelFetch(uSsaoTex, pixCoord, 0).r;
            io.a *= pow(ao, uSsao.power);
        }

        orm.x *= io.a;
        io.rgb *= kD;
    }

    if (uWorldAoEnabled)
    {
        orm.x *= WorldOcclusion(P, N);
    }

    float sky = 1.0;    // (apart from the rest: local patch 64)
    if (uSkyVisEnabled)
    {
        sky = SkyVisibility(P, N);
    }

    vec3 diff = vec3(0.0);
    vec3 spec = vec3(0.0);
    E_ComputeAmbientAndProbes(diff, spec, kD, orm.rgb, sky, F0, P, N, V, NoV);

    vec3 outDiff = diff + io.rgb + sunDiff;
    vec3 outSpec = spec + sunSpec;

    if (uCompose)
    {
        // Local patch 26: compose.frag without SSR (its mix with a blank SSR is the specular)
        vec3 radiance = texelFetch(uRadianceTex, pixCoord, 0).rgb + outDiff;
        vec3 specular = texelFetch(uSpecularTex, pixCoord, 0).rgb + outSpec;
        FragRadiance = vec4(radiance + specular, 1.0);
        FragSpecular = vec4(0.0);   // no attachment
    }
    else
    {
        FragRadiance = vec4(outDiff, 1.0);
        FragSpecular = vec4(outSpec, 1.0);
    }
}
