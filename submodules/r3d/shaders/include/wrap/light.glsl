/* light.glsl -- Light helpers wrapping UBO and LIB for direct use in shaders.
 *
 * Copyright (c) 2025-2026 Le Juez Victor
 *
 * This software is provided 'as-is', without any express or implied warranty.
 * For conditions of distribution and use, see accompanying LICENSE file.
 */

#include "../ubo/light.glsl"
#include "../lib/pbr.glsl"

/* === Lighting === */

vec3 L_Diffuse(float roughness, float NoV, float NoL, float LoH)
{
    return vec3(PBR_Fd_Burley(roughness, NoV, NoL, LoH) * NoL);
}

vec3 L_Specular(vec3 F0, float roughness, float NoV, float NoL, float NoH, float LoH)
{
    roughness = max(roughness, 0.045);
    float alpha = roughness * roughness;

	float D = PBR_D_GGX(NoH, alpha);
	float V = PBR_V_SmithGGXCorrelated(NoV, NoL, alpha);
	vec3  F = PBR_F_Schlick(F0, LoH);

	return (D * V) * F * NoL;
}

/* === Shadows === */

#define SHADOW_SAMPLES 8

// Directional shadows fade out over this outer fraction of the map (x, y and depth).
// Upstream: 0.05. Local patch (see patches.md): 0.01, so a world-fixed map (monolith's
// static sun tiles) loses less of its area to the fade. Wherever shadows are weighted,
// both the camera-fitted and the tiled maps keep every point far inside the map, so
// the fade is exactly 1 there either way and the image doesn't change.
#define SHADOW_DIR_EDGE_FADE 0.01

const vec2 VOGEL_DISK[8] = vec2[8](
    vec2(0.250000, 0.000000),
    vec2(-0.319290, 0.292496),
    vec2(0.048872, -0.556877),
    vec2(0.402444, 0.524918),
    vec2(-0.738535, -0.130636),
    vec2(0.699605, -0.445031),
    vec2(-0.234004, 0.870484),
    vec2(-0.446271, -0.859268)
);

mat2 L_ShadowDebandingMatrix(vec2 fragCoord)
{
    float r = M_TAU * M_HashIGN(fragCoord);
    float sr = sin(r), cr = cos(r);
    return mat2(vec2(cr, -sr), vec2(sr, cr));
}

float L_SampleShadowDir(Light light, vec3 Pws, float Zvs, float NoL, mat2 diskRot)
{
    vec4 Pls = light.viewProj * vec4(Pws, 1.0);
    vec3 projCoords = Pls.xyz / Pls.w * 0.5 + 0.5;
    float bias = light.shadowDepthBias + light.shadowSlopeBias * (1.0 - NoL);
    float compareDepth = projCoords.z - bias;

    float shadow = 0.0;
    for (int i = 0; i < SHADOW_SAMPLES; ++i)
    {
        vec2 offset = diskRot * VOGEL_DISK[i] * light.shadowSoftness;
        shadow += texture(uShadowDirTex, vec4(projCoords.xy + offset, light.shadowLayer, compareDepth));
    }
    shadow /= float(SHADOW_SAMPLES);

    vec3 distToBorder = min(projCoords, 1.0 - projCoords);
    float edgeFade = smoothstep(0.0, SHADOW_DIR_EDGE_FADE, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
    float distFade = smoothstep(light.range, light.range * 0.75, Zvs);

    return mix(1.0, shadow, edgeFade * distFade * light.shadowOpacity);
}

float L_SampleShadowSpot(Light light, vec3 Pws, float NoL, mat2 diskRot)
{
    vec4 Pls = light.viewProj * vec4(Pws, 1.0);
    vec3 projCoords = Pls.xyz / Pls.w * 0.5 + 0.5;
    float bias = light.shadowDepthBias + light.shadowSlopeBias * (1.0 - NoL);
    float compareDepth = projCoords.z - bias;

    float shadow = 0.0;
    for (int i = 0; i < SHADOW_SAMPLES; ++i)
    {
        vec2 offset = diskRot * VOGEL_DISK[i] * light.shadowSoftness;
        shadow += texture(uShadowSpotTex, vec4(projCoords.xy + offset, light.shadowLayer, compareDepth));
    }
    shadow /= float(SHADOW_SAMPLES);

    return mix(1.0, shadow, light.shadowOpacity);
}

// Local patch 34: omni maps come in four cube sizes, one array each. The per-light passes
// (lighting, fog) get the light's array bound to uShadowOmniTex; the forward pass loops
// over its lights, so it picks the tier's sampler here
#ifdef MAX_LIGHTS_FORWARD
float L_ShadowOmniTap(int tier, vec4 coord, float compareDepth)
{
    if (tier == 1) return CubeArrayTextureShadow(uShadowOmniTex1, coord, compareDepth);
    if (tier == 2) return CubeArrayTextureShadow(uShadowOmniTex2, coord, compareDepth);
    if (tier == 3) return CubeArrayTextureShadow(uShadowOmniTex3, coord, compareDepth);
    return CubeArrayTextureShadow(uShadowOmniTex, coord, compareDepth);
}
#else
#define L_ShadowOmniTap(tier, coord, compareDepth) CubeArrayTextureShadow(uShadowOmniTex, coord, compareDepth)
#endif

float L_SampleShadowOmni(Light light, vec3 Pws, float NoL, mat2 diskRot)
{
    vec3 lightToFrag = Pws - light.position;
    float currentDepth = length(lightToFrag);

    float bias = light.shadowDepthBias + light.shadowSlopeBias * (1.0 - NoL);
    float compareDepth = (currentDepth - bias) / light.shadowFar;

    mat3 OBN = M_OrthonormalBasis(lightToFrag / currentDepth);

    float shadow = 0.0;
    for (int i = 0; i < SHADOW_SAMPLES; ++i)
    {
        vec2 diskOffset = diskRot * VOGEL_DISK[i] * light.shadowSoftness;
        shadow += L_ShadowOmniTap(light.shadowTier, vec4(OBN * vec3(diskOffset.xy, 1.0), light.shadowLayer), compareDepth);
    }
    shadow /= float(SHADOW_SAMPLES);

    return mix(1.0, shadow, light.shadowOpacity);
}
