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

// Local patch 41: cascades of a sun blend over the outer fraction of each cascade's range
#define SHADOW_CASCADE_BAND 0.15
// Local patch 41: the includer may turn the cascade blend band off (the fog march does:
// it integrates many steps, so a hard cascade change is invisible there, and the band's
// second projection and tap set cost the march about 13 % of its time)
#ifndef L_SUN_CASCADE_BLEND
#define L_SUN_CASCADE_BLEND true
#endif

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

// Local patch 43: a sun cascade whose PCF radius is wide in its own texels (patch 42 keeps the
// radius in metres, so a near cascade's is ~12 texels) takes L_SUN_WIDE_TAPS taps from a
// larger Vogel disk: 8 taps that far apart leave the texel steps and the per-pixel rotation's
// cross-hatch in the penumbra. 32 (the developer's choice, 2026-12-12) or 16 (half the cost,
// some grain left); 0 = off (the fog march: its many steps average the taps). Patch 44: R3D
// defines R3D_SUN_WIDE_TAPS in every shader from R3D_HINT_SHADOW_DIR_WIDE_TAPS (the quality
// presets choose it); a shader that defines L_SUN_WIDE_TAPS itself keeps its own.
#ifndef L_SUN_WIDE_TAPS
#ifdef R3D_SUN_WIDE_TAPS
#define L_SUN_WIDE_TAPS R3D_SUN_WIDE_TAPS
#else
#define L_SUN_WIDE_TAPS 32
#endif
#endif
#define SHADOW_WIDE_TEXELS 3.0      // radii (texels of the layer) above this take the wide disk

#if L_SUN_WIDE_TAPS == 16
const vec2 VOGEL_WIDE[16] = vec2[16](
    vec2(0.176777, 0.000000),
    vec2(-0.225780, 0.206818),
    vec2(0.034587, -0.393769),
    vec2(0.284530, 0.371204),
    vec2(-0.522210, -0.092451),
    vec2(0.494753, -0.314594),
    vec2(-0.165602, 0.615488),
    vec2(-0.315405, -0.607676),
    vec2(0.684569, 0.250232),
    vec2(-0.712353, 0.293773),
    vec2(0.343624, -0.733602),
    vec2(0.253403, 0.809035),
    vec2(-0.764550, -0.443523),
    vec2(0.897228, -0.196804),
    vec2(-0.547908, 0.778490),
    vec2(-0.125948, -0.976159)
);
#elif L_SUN_WIDE_TAPS == 32
const vec2 VOGEL_WIDE[32] = vec2[32](
    vec2(0.125000, 0.000000),
    vec2(-0.159650, 0.146242),
    vec2(0.024457, -0.278436),
    vec2(0.201193, 0.262481),
    vec2(-0.369258, -0.065373),
    vec2(0.349843, -0.222451),
    vec2(-0.117098, 0.435216),
    vec2(-0.223025, -0.429692),
    vec2(0.484063, 0.176940),
    vec2(-0.503710, 0.207729),
    vec2(0.242979, -0.518735),
    vec2(0.179183, 0.572074),
    vec2(-0.540619, -0.313618),
    vec2(0.634436, -0.139161),
    vec2(-0.387429, 0.550476),
    vec2(-0.089059, -0.690249),
    vec2(0.548799, 0.463081),
    vec2(-0.738897, 0.030093),
    vec2(0.539310, -0.535976),
    vec2(-0.036603, 0.779766),
    vec2(-0.512365, -0.614904),
    vec2(0.812275, 0.109929),
    vec2(-0.688698, 0.478352),
    vec2(0.188793, -0.835902),
    vec2(0.434363, 0.759575),
    vec2(-0.850199, -0.272098),
    vec2(0.826467, -0.380890),
    vec2(-0.358737, 0.854800),
    vec2(-0.318493, -0.888362),
    vec2(0.849432, 0.447594),
    vec2(-0.944309, 0.247803),
    vec2(0.537547, -0.833918)
);
#endif

// Local patch 47: fine derivatives where the driver has them: a coarse dFdx is the same for
// both rows of a 2x2 quad, which would hand a pixel the other row's neighbour
#if defined(GL_ARB_derivative_control) && defined(R3D_DERIVATIVE_CONTROL)
#define L_DFDX dFdxFine
#define L_DFDY dFdyFine
#else
#define L_DFDX dFdx
#define L_DFDY dFdy
#endif

// Local patch 47: the mean of a pixel's sun shadow with the other three pixels of its 2x2
// quad, read through the derivatives (no extra lookups; the diagonal one through the mixed
// derivative dFdx(dFdy(v)) = v11 - v01 - v10 + v00). Each pixel rotates its taps by its own
// noise, so the quad's four pixels together hold four times the taps: the cross-hatch of a few
// taps over a wide radius fades without TAA. A neighbour counts only where it took the lookup too (valid) and
// lies on the same surface (eye distance and normal close; the diagonal one only where both
// edge neighbours do). Call it in uniform control flow, after every branch that sets v has closed.
float L_ShadowQuadMean(float v, float valid, float eyeDist, vec3 N)
{
    vec2 sgn = vec2(1.0) - 2.0 * mod(floor(gl_FragCoord.xy), 2.0);   // +1: the neighbour is at +1
    float sxy = sgn.x * sgn.y;

    float dvx = L_DFDX(v), dvy = L_DFDY(v), dvxy = L_DFDX(L_DFDY(v));
    float dax = L_DFDX(valid), day = L_DFDY(valid), daxy = L_DFDX(L_DFDY(valid));
    float dex = L_DFDX(eyeDist), dey = L_DFDY(eyeDist), dexy = L_DFDX(L_DFDY(eyeDist));
    vec3 nx = L_DFDX(N), ny = L_DFDY(N);

    float tol = 0.03 * eyeDist + 0.02;
    float wx = step(0.5, valid + sgn.x * dax) * step(abs(dex), tol) * step(dot(nx, nx), 0.01);
    float wy = step(0.5, valid + sgn.y * day) * step(abs(dey), tol) * step(dot(ny, ny), 0.01);
    float wd = wx * wy * step(0.5, valid + sgn.x * dax + sgn.y * day + sxy * daxy)
             * step(abs(sgn.x * dex + sgn.y * dey + sxy * dexy), tol);

    // Tent weights (the pixel 4, its edge neighbours 2, the diagonal 1): an equal mean gives
    // all four pixels one value, and the noise turns into 2x2 blocks
    wx *= 2.0; wy *= 2.0;
    float sum = 4.0 * v + wx * (v + sgn.x * dvx) + wy * (v + sgn.y * dvy) + wd * (v + sgn.x * dvx + sgn.y * dvy + sxy * dvxy);
    return valid > 0.5 ? sum / (4.0 + wx + wy + wd) : v;
}

mat2 L_ShadowDebandingMatrix(vec2 fragCoord)
{
    float r = M_TAU * M_HashIGN(fragCoord);
    float sr = sin(r), cr = cos(r);
    return mat2(vec2(cr, -sr), vec2(sr, cr));
}

// Min/max early-out (see patches.md) of one layer, when the including shader defines
// L_SHADOW_DIR_MINMAX and L_SUN_MINMAX_ON is true: where the reference depth is in front
// of (or behind) every texel the PCF taps can touch, each tap returns exactly 1 (or 0),
// so the taps are skipped. The texels come from the min/max depth tiles of
// uShadowDirMinMaxTex; 2x2 tiles cover the footprint, 3x3 a near cascade's wider one (local
// patch 45). done = false: the taps are needed.
float L_ShadowDirMinMax(vec3 projCoords, float compareDepth, int layer, float softness, out bool done)
{
    done = false;
#ifdef L_SHADOW_DIR_MINMAX
    if (!L_SUN_MINMAX_ON) return 0.0;

    const int TILE_SIZE = 16;   // must match R3D_SHADOW_MINMAX_TILE
    float mapSize = float(textureSize(uShadowDirTex, 0).x);
    float radius = softness * mapSize + 2.0;
    vec2 center = projCoords.xy * mapSize - 0.5;
    ivec2 last = ivec2(textureSize(uShadowDirTex, 0).xy) - 1;
    ivec2 t0 = clamp(ivec2(floor(center - radius)), ivec2(0), last) / TILE_SIZE;
    ivec2 t1 = clamp(ivec2(floor(center + radius)) + 1, ivec2(0), last) / TILE_SIZE;
    // Local patch 45: up to 3 x 3 tiles. Cascade 0's radius (~9 texels of its layer at
    // sun.softness 3 with 4 cascades, + 2) spans ~23 texels, which 2 x 2 tiles of 16 cover only
    // about half the time: lit and shadowed pixels there paid every tap (32 in the ambient pass,
    // 8 per fog step), on an Intel HD 5500 most of the cascades' +23 % GPU (2026-12-13)
    bool covered = all(lessThanEqual(t1 - t0, ivec2(2)));
#if L_SUN_WIDE_TAPS > 0
    // Local patch 44: a footprint wider than the tiles fetched can't take the early-out: return
    // before the fetches (the result is the same). Only with the wide disk: without it (the fog
    // march, 8 taps) the footprint is almost always covered, and this branch ahead of the
    // fetches cost the march ~5 % (GTX 1660 Ti, 2026-12-13)
    if (!covered) return 0.0;
#endif

    vec2 a = texelFetch(uShadowDirMinMaxTex, ivec3(t0.x, t0.y, layer), 0).rg;
    vec2 b = texelFetch(uShadowDirMinMaxTex, ivec3(t1.x, t0.y, layer), 0).rg;
    vec2 c = texelFetch(uShadowDirMinMaxTex, ivec3(t0.x, t1.y, layer), 0).rg;
    vec2 d = texelFetch(uShadowDirMinMaxTex, ivec3(t1.x, t1.y, layer), 0).rg;
    float dMin = min(min(a.x, b.x), min(c.x, d.x));
    float dMax = max(max(a.y, b.y), max(c.y, d.y));

    // Local patch 45: a span of 3 tiles adds the middle row and column (where the span is 2 on
    // one axis only, tm repeats t1 there: the fetches repeat a corner, the result is the same)
    if (covered && any(greaterThan(t1 - t0, ivec2(1))))
    {
        ivec2 tm = min(t0 + 1, t1);
        vec2 e = texelFetch(uShadowDirMinMaxTex, ivec3(tm.x, t0.y, layer), 0).rg;
        vec2 f = texelFetch(uShadowDirMinMaxTex, ivec3(tm.x, t1.y, layer), 0).rg;
        vec2 g = texelFetch(uShadowDirMinMaxTex, ivec3(t0.x, tm.y, layer), 0).rg;
        vec2 h = texelFetch(uShadowDirMinMaxTex, ivec3(t1.x, tm.y, layer), 0).rg;
        vec2 m = texelFetch(uShadowDirMinMaxTex, ivec3(tm.x, tm.y, layer), 0).rg;
        dMin = min(dMin, min(min(min(e.x, f.x), min(g.x, h.x)), m.x));
        dMax = max(dMax, max(max(max(e.y, f.y), max(g.y, h.y)), m.y));
    }

    const float EPS = 2.0 / 65535.0;
    float ref = clamp(compareDepth, 0.0, 1.0);
    if (covered && ref <= dMin - EPS) { done = true; return 1.0; }
    if (covered && ref > dMax + EPS) { done = true; return 0.0; }
#endif
    return 0.0;
}

// The plain PCF loop of one layer (SHADOW_SAMPLES taps)
float L_ShadowDirTaps(vec3 projCoords, float compareDepth, int layer, float softness, mat2 diskRot)
{
    float shadow = 0.0;
    for (int i = 0; i < SHADOW_SAMPLES; ++i)
    {
        vec2 offset = diskRot * VOGEL_DISK[i] * softness;
        shadow += texture(uShadowDirTex, vec4(projCoords.xy + offset, layer, compareDepth));
    }
    return shadow / float(SHADOW_SAMPLES);
}

// Local patch 43: the taps first, first + stride, ... of the wide disk (stride 2: one half, the band)
float L_ShadowDirTapsWide(vec3 projCoords, float compareDepth, int layer, float softness, mat2 diskRot, int first, int stride)
{
#if L_SUN_WIDE_TAPS > 0
    float shadow = 0.0;
    float n = 0.0;
    for (int i = first; i < L_SUN_WIDE_TAPS; i += stride)
    {
        vec2 offset = diskRot * VOGEL_WIDE[i] * softness;
        shadow += texture(uShadowDirTex, vec4(projCoords.xy + offset, layer, compareDepth));
        n += 1.0;
    }
    return shadow / n;
#else
    return 1.0;     // (never called: L_SunWide is false)
#endif
}

// Local patch 43: does a cascade's radius (uv units) take the wide disk
bool L_SunWide(float softness)
{
    return L_SUN_WIDE_TAPS > 0 && softness * float(textureSize(uShadowDirTex, 0).x) > SHADOW_WIDE_TEXELS;
}

// Local patch 41: the two halves of the taps, a 4-tap mean each (the cascade blend band)
float L_ShadowDirTapsEven(vec3 projCoords, float compareDepth, int layer, float softness, mat2 diskRot)
{
    float shadow = 0.0;
    for (int i = 0; i < SHADOW_SAMPLES; i += 2)
    {
        vec2 offset = diskRot * VOGEL_DISK[i] * softness;
        shadow += texture(uShadowDirTex, vec4(projCoords.xy + offset, layer, compareDepth));
    }
    return shadow / 4.0;
}

float L_ShadowDirTapsOdd(vec3 projCoords, float compareDepth, int layer, float softness, mat2 diskRot)
{
    float shadow = 0.0;
    for (int i = 1; i < SHADOW_SAMPLES; i += 2)
    {
        vec2 offset = diskRot * VOGEL_DISK[i] * softness;
        shadow += texture(uShadowDirTex, vec4(projCoords.xy + offset, layer, compareDepth));
    }
    return shadow / 4.0;
}

// Local patch 41: cascade c's matrix (c = 0: viewProj), its projected coords and its
// reference depth (its own biases)
int L_CascadeLayer(Light light, int c)
{
    return c == 0 ? light.cascadeLayer.x : (c == 1 ? light.cascadeLayer.y : (c == 2 ? light.cascadeLayer.z : light.cascadeLayer.w));
}

// Local patch 42: cascade c's PCF radius (uv units of its layer; the app keeps it constant in metres)
float L_CascadeSoftness(Light light, int c)
{
    return c == 0 ? light.cascadeSoftness.x : (c == 1 ? light.cascadeSoftness.y : (c == 2 ? light.cascadeSoftness.z : light.cascadeSoftness.w));
}

float L_CascadeEnd(Light light, int c)
{
    return c == 0 ? light.cascadeEnd.x : (c == 1 ? light.cascadeEnd.y : (c == 2 ? light.cascadeEnd.z : light.cascadeEnd.w));
}

vec3 L_CascadeProj(Light light, int c, vec3 Pws, float NoL, out float compareDepth)
{
    // Constant indices only: no dynamic indexing of the UBO arrays (the fog march runs this per step)
    vec4 Pls;
    float db, sb;
    if (c == 0)      { Pls = light.viewProj * vec4(Pws, 1.0);                  db = light.cascadeDepthBias.x; sb = light.cascadeSlopeBias.x; }
    else if (c == 1) { Pls = light.cascadeViewProj[0] * vec4(Pws, 1.0);        db = light.cascadeDepthBias.y; sb = light.cascadeSlopeBias.y; }
    else if (c == 2) { Pls = light.cascadeViewProj[1] * vec4(Pws, 1.0);        db = light.cascadeDepthBias.z; sb = light.cascadeSlopeBias.z; }
    else             { Pls = light.cascadeViewProj[2] * vec4(Pws, 1.0);        db = light.cascadeDepthBias.w; sb = light.cascadeSlopeBias.w; }
    vec3 projCoords = Pls.xyz / Pls.w * 0.5 + 0.5;
    compareDepth = projCoords.z - (db + sb * (1.0 - NoL));
    return projCoords;
}

// Edge and distance fades of the sun shadow, then the blend with the lit value (1)
float L_ShadowDirFade(Light light, vec3 projCoords, float fadeDist, float shadow)
{
    vec3 distToBorder = min(projCoords, 1.0 - projCoords);
    float edgeFade = smoothstep(0.0, SHADOW_DIR_EDGE_FADE, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
    float distFade = smoothstep(light.range, light.range * 0.75, fadeDist);

    return mix(1.0, shadow, edgeFade * distFade * light.shadowOpacity);
}

// Cascade k at eyeDist: the number of cascades j (0 .. C-2) whose end is closer than eyeDist
int L_CascadeIndex(Light light, float eyeDist)
{
    int k = 0;
    for (int j = 0; j < 3; ++j)
    {
        if (j <= light.shadowCascades - 2 && eyeDist > light.cascadeEnd[j]) k++;
    }
    return k;
}

float L_SampleShadowDirCascade(Light light, vec3 Pws, float fadeDist, float eyeDist, int k, float NoL, mat2 diskRot);
float L_SampleShadowDirNear(Light light, vec3 Pws, float fadeDist, float eyeDist, float NoL, mat2 diskRot);

#ifdef L_SUN_FAR
// Local patch 50: the sun's far map at Pws (the includer declares uSunFarViewProj and uSunFar: depth
// bias, slope bias, PCF radius in uv units, layer; patch 51: uSunFarFogDist), faded out over its own
// edge, without the opacity
float L_SampleShadowFar(vec3 Pws, float NoL, mat2 diskRot)
{
    vec4 Pls = uSunFarViewProj * vec4(Pws, 1.0);
    vec3 projCoords = Pls.xyz / Pls.w * 0.5 + 0.5;
    float compareDepth = projCoords.z - (uSunFar.x + uSunFar.y * (1.0 - NoL));
    int layer = int(uSunFar.w + 0.5);

    bool done;
    float shadow = L_ShadowDirMinMax(projCoords, compareDepth, layer, uSunFar.z, done);
    if (!done) shadow = L_ShadowDirTaps(projCoords, compareDepth, layer, uSunFar.z, diskRot);

    vec3 distToBorder = min(projCoords, 1.0 - projCoords);
    float edgeFade = smoothstep(0.0, SHADOW_DIR_EDGE_FADE, min(distToBorder.x, min(distToBorder.y, distToBorder.z)));
    return mix(1.0, shadow, edgeFade);
}
#endif

// Sun shadow at Pws: the near shadow (the cascades, or the single map) faded out between 75 % and 100 %
// of the range; with a far map (local patch 50, includers that define L_SUN_FAR) the far map is faded in
// over the same band, so it alone shadows past the range. The fade d is the near shadow's distance fade
// (L_ShadowDirFade): near = 1 - d e o (1 - s), so near - (1 - d)(1 - far) = mix(far, 1 - e o (1 - s), d),
// the crossfade of the edge-faded near shadow and the far one. Past the range the near lookups are skipped.
// Past uSunFarFogDist (local patch 51: the distance fog leaves less than 1/1024 of the surface there, so no
// shadow can show) it is 1 without a lookup: the near path past the range still samples the last cascade
// before its fade makes it 1, which cost more than the far map.
float L_SampleShadowDir(Light light, vec3 Pws, float fadeDist, float eyeDist, float NoL, mat2 diskRot)
{
#ifdef L_SUN_FAR
    if (uSunFar.w >= 0.0 && fadeDist > light.range * 0.75 && eyeDist > uSunFarFogDist) return 1.0;
    if (uSunFar.w >= 0.0 && fadeDist > light.range * 0.75)
    {
        float d = smoothstep(light.range, light.range * 0.75, fadeDist);
        float far = mix(1.0, L_SampleShadowFar(Pws, NoL, diskRot), light.shadowOpacity);
        if (d <= 0.0) return far;
        return L_SampleShadowDirNear(light, Pws, fadeDist, eyeDist, NoL, diskRot) - (1.0 - d) * (1.0 - far);
    }
#endif
    return L_SampleShadowDirNear(light, Pws, fadeDist, eyeDist, NoL, diskRot);
}

// The near sun shadow at Pws, shared by every caller. fadeDist: the distance of the range fade.
// eyeDist: the distance from the eye to Pws, which picks the cascade. Cascades are
// spherical shells around the eye, so the choice doesn't depend on the view direction:
// a camera turn doesn't move the cascade borders or the shadow in them. Across the outer
// SHADOW_CASCADE_BAND of a cascade the two cascades are mixed, each side a 4-tap mean,
// so the pixel still fetches 8 taps (L_SUN_CASCADE_BLEND false: no band, cascade k alone). Each
// side takes its own min/max early-out (local patch 45: its tile fetches cost less than its taps).
// Unless cascaded (shadowCascades <= 1), the old single-map path.
float L_SampleShadowDirNear(Light light, vec3 Pws, float fadeDist, float eyeDist, float NoL, mat2 diskRot)
{
    if (light.shadowCascades <= 1)
    {
        vec4 Pls = light.viewProj * vec4(Pws, 1.0);
        vec3 projCoords = Pls.xyz / Pls.w * 0.5 + 0.5;
        float bias = light.shadowDepthBias + light.shadowSlopeBias * (1.0 - NoL);
        float compareDepth = projCoords.z - bias;

        bool done;
        float shadow = L_ShadowDirMinMax(projCoords, compareDepth, light.shadowLayer, light.shadowSoftness, done);
        if (!done) shadow = L_ShadowDirTaps(projCoords, compareDepth, light.shadowLayer, light.shadowSoftness, diskRot);
        return L_ShadowDirFade(light, projCoords, fadeDist, shadow);
    }

    return L_SampleShadowDirCascade(light, Pws, fadeDist, eyeDist, L_CascadeIndex(light, eyeDist), NoL, diskRot);
}

// Local patch 46: the cascaded part of L_SampleShadowDir with the cascade k given (shadowCascades > 1),
// so the fog march can carry k along its ray instead of choosing it at every step
float L_SampleShadowDirCascade(Light light, vec3 Pws, float fadeDist, float eyeDist, int k, float NoL, mat2 diskRot)
{
    float compareA;
    vec3 projA = L_CascadeProj(light, k, Pws, NoL, compareA);
    float shadow;

    float bandStart = L_CascadeEnd(light, k) * (1.0 - SHADOW_CASCADE_BAND);
    if (L_SUN_CASCADE_BLEND && k < light.shadowCascades - 1 && eyeDist > bandStart)
    {
        float b = smoothstep(bandStart, L_CascadeEnd(light, k), eyeDist);
        float compareB;
        vec3 projB = L_CascadeProj(light, k + 1, Pws, NoL, compareB);
        float softA = L_CascadeSoftness(light, k), softB = L_CascadeSoftness(light, k + 1);
        // Local patch 45: a side whose min/max test decides it returns exactly its taps' mean (0 or 1)
        bool doneA, doneB;
        float visA = L_ShadowDirMinMax(projA, compareA, L_CascadeLayer(light, k), softA, doneA);
        if (!doneA) visA = L_SunWide(softA) ? L_ShadowDirTapsWide(projA, compareA, L_CascadeLayer(light, k), softA, diskRot, 0, 2)
                                            : L_ShadowDirTapsEven(projA, compareA, L_CascadeLayer(light, k), softA, diskRot);
        float visB = L_ShadowDirMinMax(projB, compareB, L_CascadeLayer(light, k + 1), softB, doneB);
        if (!doneB) visB = L_SunWide(softB) ? L_ShadowDirTapsWide(projB, compareB, L_CascadeLayer(light, k + 1), softB, diskRot, 1, 2)
                                            : L_ShadowDirTapsOdd(projB, compareB, L_CascadeLayer(light, k + 1), softB, diskRot);
        shadow = mix(visA, visB, b);
    }
    else
    {
        bool done;
        float softness = L_CascadeSoftness(light, k);
        shadow = L_ShadowDirMinMax(projA, compareA, L_CascadeLayer(light, k), softness, done);
        if (!done) shadow = L_SunWide(softness) ? L_ShadowDirTapsWide(projA, compareA, L_CascadeLayer(light, k), softness, diskRot, 0, 1)
                                                : L_ShadowDirTaps(projA, compareA, L_CascadeLayer(light, k), softness, diskRot);
    }

    return L_ShadowDirFade(light, projA, fadeDist, shadow);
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
