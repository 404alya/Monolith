/* env.glsl -- Env helpers wrapping UBO and LIB for direct use in shaders.
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

#include "../ubo/env.glsl"
#include "../lib/ibl.glsl"
#include "../lib/probe_box.glsl"

// The split-sum BRDF table. Local patch 38: a WebGL variant without a texture unit left for it
// (forward_brdf_define in r3d_shader.c) uses Karis' fit of the same function ("Physically Based
// Shading on Mobile")
#ifndef R3D_NO_BRDF_LUT
#define E_BRDF(NoV, roughness) texture(uBrdfLutTex, vec2(NoV, roughness)).xy
#else
vec2 E_BRDF(float NoV, float roughness)
{
    vec4 r = roughness * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float a = min(r.x * r.x, exp2(-9.28 * NoV)) * r.x + r.y;
    return vec2(-1.04, 1.04) * a + r.zw;
}
#endif

vec4 E_SampleIlluminationProbe(E_Probe probe, vec3 P, vec3 N)
{
    float dist   = length(P - probe.position);
    float weight = pow(clamp(1.0 - dist / probe.range, 0.0, 1.0), probe.falloff);

    if (weight < 1e-4) return vec4(0.0);

    vec3 irradiance = IBL_SampleIrradiance(uIrradianceTex, probe.layer, N);

    return vec4(irradiance * weight, weight);
}

vec4 E_SampleReflectionProbe(E_Probe probe, float roughness, vec3 P, vec3 N, vec3 V)
{
    float dist = length(P - probe.position);
    float weight = pow(clamp(1.0 - dist / probe.range, 0.0, 1.0), probe.falloff);

    if (weight < 1e-4) return vec4(0.0);

    vec3 prefilter = IBL_SamplePrefilter(uPrefilterTex, probe.layer, V, N, roughness, uNumPrefilterLevels, uPrefilterBase);

    return vec4(prefilter * weight, weight);
}

// Local patch 64: a reflection probe with a box. Its weight is 1 inside the box and falls to 0 over `fade`
// outside it. The reflected ray is followed to the probe's walls and the picture is read toward that point,
// so what is on the walls shows where it is
vec4 E_SampleProbeBox(E_ProbeBox probe, float roughness, vec3 P, vec3 R)
{
    vec3 axisZ = cross(probe.axisX.xyz, probe.axisY.xyz);
    vec3 p = E_ProbeBoxLocal(probe, P);
    float weight = E_ProbeBoxWeight(probe, p);
    if (weight < 1e-4) return vec4(0.0);

    vec3 r = vec3(dot(R, probe.axisX.xyz), dot(R, probe.axisY.xyz), dot(R, axisZ));
    r = mix(r, vec3(1e-6), vec3(lessThan(abs(r), vec3(1e-6))));
    p = clamp(p, probe.wallMin.xyz, probe.wallMax.xyz);
    vec3 toWall = (mix(probe.wallMin.xyz, probe.wallMax.xyz, vec3(greaterThan(r, vec3(0.0)))) - p) / r;
    float t = min(toWall.x, min(toWall.y, toWall.z));
    vec3 dir = probe.center.xyz + probe.axisX.xyz * p.x + probe.axisY.xyz * p.y + axisZ * p.z + R * t - probe.eye.xyz;

    float level = roughness * float(uNumProbeBoxLevels - 1);
    return vec4(CubeArrayTextureLod(uPrefilterTex, vec4(dir, probe.eye.w), level).rgb * weight, weight);
}

// Local patch 64: NO_PROBE_BOXES is the program for scenes without box probes, which cost it nothing
#ifdef NO_PROBE_BOXES
#define E_PREFILTER_BASE 0
#else
#define E_PREFILTER_BASE uPrefilterBase
#endif

// skyOcclusion: how much of the sky reaches the surface; it dims the ambient map, not what a box probe saw
void E_ComputeAmbientAndProbes(inout vec3 outDiff, inout vec3 outSpec, vec3 kD, vec3 orm, float skyOcclusion, vec3 F0, vec3 P, vec3 N, vec3 V, float NoV)
{
    float occlusion = orm.x * skyOcclusion;
    float roughness = orm.y;
    float metalness = orm.z;

    vec4 diff = vec4(0.0);
    vec4 spec = vec4(0.0);

    for (int i = 0; i < uNumIlluminationProbes; ++i)
    {
        diff += E_SampleIlluminationProbe(uIlluminationProbes[i], P, N);
    }

    if (diff.w < 1.0)
    {
        float weight = 1.0 - diff.w;

        if (uAmbient.irradiance >= 0)
        {
            diff.rgb += weight * IBL_SampleIrradiance(uIrradianceTex, uAmbient.irradiance, N, uAmbient.rotation);
        }
        else
        {
            diff.rgb += weight * uAmbient.color.rgb;
        }
    }
    else
    {
        diff.rgb /= diff.w;
    }

    for (int i = 0; i < uNumReflectionProbes; ++i)
    {
        spec += E_SampleReflectionProbe(uReflectionProbes[i], roughness, P, N, V);
    }

    if (spec.w < 1.0)
    {
        if (uAmbient.irradiance >= 0)
        {
            spec.rgb += (1.0 - spec.w) * IBL_SamplePrefilter(uPrefilterTex, uAmbient.prefilter, V, N, uAmbient.rotation, roughness, uNumPrefilterLevels, E_PREFILTER_BASE);
        }
    }
    else
    {
        spec.rgb /= spec.w;
    }

    diff.rgb *= occlusion * uAmbient.energy;
    spec.rgb *= IBL_GetSpecularOcclusion(NoV, occlusion, roughness);

#ifndef NO_PROBE_BOXES
    // Local patch 64: box probes in front of all of it
    if (uNumProbeBoxes > 0)
    {
        vec4 box = vec4(0.0);
        vec3 R = reflect(-V, N);
        // (in their order: each covers those after it)
        for (int i = 0; i < uNumProbeBoxes && box.w < 0.999; ++i)
        {
            box += E_SampleProbeBox(uProbeBoxes[i], roughness, P, R) * (1.0 - box.w);
        }
        spec.rgb = spec.rgb * (1.0 - box.w) + box.rgb * IBL_GetSpecularOcclusion(NoV, orm.x, roughness);
    }
#endif

    vec2 brdf = E_BRDF(NoV, roughness);
    IBL_MultiScattering(diff.rgb, spec.rgb, kD, F0, brdf, NoV);

    outDiff += diff.rgb;
    outSpec += spec.rgb;
}

void E_ComputeAmbientOnly(inout vec3 outDiff, inout vec3 outSpec, vec3 kD, vec3 orm, vec3 F0, vec3 P, vec3 N, vec3 V, float NoV)
{
    float occlusion = orm.x;
    float roughness = orm.y;
    float metalness = orm.z;

    vec3 diff = vec3(0.0);
    vec3 spec = vec3(0.0);

    if (uAmbient.irradiance >= 0)
    {
        diff = IBL_SampleIrradiance(uIrradianceTex, uAmbient.irradiance, N, uAmbient.rotation).rgb;
        diff *= occlusion * uAmbient.energy;
    }
    else
    {
        diff = uAmbient.color.rgb * uAmbient.energy * occlusion;
    }

    if (uAmbient.prefilter >= 0)
    {
        spec  = IBL_SamplePrefilter(uPrefilterTex, uAmbient.prefilter, V, N, uAmbient.rotation, roughness, uNumPrefilterLevels, uPrefilterBase).rgb;
        spec *= IBL_GetSpecularOcclusion(NoV, occlusion, roughness);
    }

    vec2 brdf = E_BRDF(NoV, roughness);
    IBL_MultiScattering(diff, spec, kD, F0, brdf, NoV);

    outDiff += diff;
    outSpec += spec;
}

void E_ComputeAmbientColor(inout vec3 outDiff, vec3 kD, float occlusion)
{
    outDiff += kD * uAmbient.color.rgb * uAmbient.energy * occlusion;
}
