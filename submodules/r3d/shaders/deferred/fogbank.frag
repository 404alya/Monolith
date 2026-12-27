/* fogbank.frag -- March through the fog banks of one group (local patch 62)
 *
 * Local monolith patch 62 (see patches.md). Half resolution, scissored to the group's screen
 * rectangle. Writes premultiplied light and opacity, blended over the groups behind.
 */

#version 330 core

// ================================
// Extensions
// ================================

#ifndef GL_ES
#extension GL_ARB_texture_cube_map_array : enable
#endif

// ================================
// Includes
// ================================

#include <lib/cube_array.glsl>
#include <lib/math.glsl>
#include <wrap/fog.glsl>
#include <lib/color.glsl>
#include <ubo/env.glsl>
#include <lib/ibl.glsl>

// ================================
// In - Varyings
// ================================

noperspective in vec2 vTexCoord;

// ================================
// Out - Fragments
// ================================

layout(location = 0) out vec4 FragLight;    // rgb = light x opacity, a = opacity
layout(location = 1) out vec4 FragRange;    // (first, last, mean distance of what the ray met) x opacity, a = opacity

// ================================
// Samplers & Uniforms
// ================================

uniform sampler2D uDepthTex;
uniform sampler2D uRadianceTex;             // the volumetric fog's light (half resolution, C_Tonemap)
uniform sampler2D uBankTex;                 // a row per bank, see BankAt()
uniform sampler3D uNoiseTex;                // tiling fractal noise, evenly spread over 0 to 1
uniform CubeArray uIrradianceTex;

uniform sampler2DArrayShadow uShadowDirTex;
uniform sampler2DArrayShadow uShadowSpotTex;    //< unused, for wrap/light.glsl
uniform CubeArrayShadow uShadowOmniTex;         //< unused, for wrap/light.glsl
uniform sampler2DArray uShadowDirMinMaxTex;

uniform sampler3D uFogSunVolTex;            // baked sun visibility, see vfog_radiance.frag
uniform bool uFogSunVolEnabled;
uniform vec3 uFogSunVolMin;
uniform vec3 uFogSunVolInvExtent;
uniform vec3 uFogSunVolHalfTexel;

uniform int uFirst;                         // the group's rows
uniform int uCount;
uniform int uSteps;
uniform bool uSunEnabled;                   // uLight is the sun
uniform bool uVFogLight;                    // uRadianceTex holds this frame's volumetric fog

// ================================
// Helper Includes
// ================================

#define L_SHADOW_DIR_MINMAX
#define L_SUN_MINMAX_ON true
#define L_SUN_CASCADE_BLEND false
#define L_SUN_WIDE_TAPS 0
#include <wrap/light.glsl>
#include <wrap/view.glsl>

// ================================
// Banks
// ================================

// Bank space: the footprint is the unit circle in xz, y runs from 0 (floor) to 1 (top); a bank is
// the upper half of the unit sphere there. An affine map, so distances along a ray keep their metres.
vec4 BankTexel(int bank, int i)
{
    return texelFetch(uBankTex, ivec2(i, bank), 0);
}

void BankRay(int bank, vec3 origin, vec3 dir, out vec3 o, out vec3 d)
{
    vec4 r0 = BankTexel(bank, 0), r1 = BankTexel(bank, 1), r2 = BankTexel(bank, 2);
    o = vec3(dot(r0.xyz, origin) + r0.w, dot(r1.xyz, origin) + r1.w, dot(r2.xyz, origin) + r2.w);
    d = vec3(dot(r0.xyz, dir), dot(r1.xyz, dir), dot(r2.xyz, dir));
}

// The bank being marched: the pixel's ray and the way to the sun in its space, and its texels 3 to 5
vec3 gO, gD, gS, gOffset;
vec4 gP;        // density, softness, noise amount, 1 / noise period
vec4 gCol;      // colour, patch size (m)

void LoadBank(int bank, vec3 eye, vec3 dir, vec3 toSun)
{
    vec4 r0 = BankTexel(bank, 0), r1 = BankTexel(bank, 1), r2 = BankTexel(bank, 2);
    gO = vec3(dot(r0.xyz, eye) + r0.w, dot(r1.xyz, eye) + r1.w, dot(r2.xyz, eye) + r2.w);
    gD = vec3(dot(r0.xyz, dir), dot(r1.xyz, dir), dot(r2.xyz, dir));
    gS = vec3(dot(r0.xyz, toSun), dot(r1.xyz, toSun), dot(r2.xyz, toSun));
    gP = BankTexel(bank, 3);
    gCol = BankTexel(bank, 4);
    gOffset = BankTexel(bank, 5).xyz;
}

// Where a ray is inside the half sphere, in metres; y <= x: nowhere
vec2 HalfSphere(vec3 o, vec3 d)
{
    float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 1.0;
    float disc = b * b - a * c;
    if (disc <= 0.0) return vec2(0.0);
    float s = sqrt(disc);
    vec2 t = vec2(-b - s, -b + s) / a;
    if (abs(d.y) < 1e-7) return (o.y > 0.0) ? t : vec2(0.0);
    float floorT = -o.y / d.y;
    if (d.y > 0.0) t.x = max(t.x, floorT);
    else t.y = min(t.y, floorT);
    return t;
}

vec2 BankRange(int bank, vec3 origin, vec3 dir, float maxDist)
{
    vec3 o, d;
    BankRay(bank, origin, dir, o, d);
    vec2 t = HalfSphere(o, d);
    return vec2(max(t.x, 0.0), min(t.y, maxDist));
}

// Each bank's stretch along this pixel's ray, worked out once for the first few; the rest on demand
#define KEPT 6
vec2 gRange[KEPT];

vec2 RangeOf(int i, vec3 origin, vec3 dir, float maxDist)
{
    return (i < KEPT) ? gRange[i] : BankRange(uFirst + i, origin, dir, maxDist);
}

// The next stretch at or after `from` in which the ray is inside some bank, without gaps
bool NextStretch(vec3 origin, vec3 dir, float maxDist, float from, out vec2 stretch)
{
    stretch = vec2(1e30, -1.0);
    for (int i = 0; i < uCount; i++)
    {
        vec2 r = RangeOf(i, origin, dir, maxDist);
        if (r.y > max(r.x, from) && max(r.x, from) < stretch.x) stretch = vec2(max(r.x, from), r.y);
    }
    if (stretch.y < 0.0) return false;
    for (int pass = 1; pass < uCount; pass++)
    {
        float end = stretch.y;
        for (int i = 0; i < uCount; i++)
        {
            vec2 r = RangeOf(i, origin, dir, maxDist);
            if (r.y > r.x && r.x <= end) end = max(end, r.y);
        }
        if (end <= stretch.y) break;
        stretch.y = end;
    }
    return true;
}

// The bank's body: 1 in its core and 0 from the border on
float BankBody(vec3 q, float soft)
{
    float inside = clamp((1.0 - length(q)) / max(soft, 0.02), 0.0, 1.0);
    return inside * (2.0 - inside);
}

// Dense at the bottom, thinning out softly upwards; the lowest few per cent fade out, so the floor is no hard sheet
float BankHeight(float y)
{
    float up = 1.0 - clamp(y, 0.0, 1.0);
    return up * up * up * clamp(y * 25.0, 0.0, 1.0);
}

// Patches eaten out of the body, first where it is thin (its rim, its top), and swells several
// patches wide, between which the bank lies lower. Never outside the bank: all of it only takes away
float Erode(vec3 q, float soft, float noise, float swell, float amount)
{
    q.y *= 1.0 + 3.0 * amount * (1.0 - swell);
    float eaten = amount * (1.05 * (1.0 - noise) + 0.75 * (1.0 - swell));
    return clamp((BankBody(q, soft) - eaten) / (1.0 - 0.5 * amount), 0.0, 1.0);
}

// Mist lies in layers: its patches are flatter than wide. The noise volume holds 8 patches; every
// lookup repeats a whole number of times in it, so all of them tile
const vec3 STREAKS = vec3(1.0, 2.0, 1.0);

float NoiseAt(vec3 uvw, float lod, bool detail)
{
    // The finer lookup swizzles the axes, so the two never line up
    float n = textureLod(uNoiseTex, uvw * 2.0, lod + 1.0).r;
    if (detail) n = 0.66 * n + 0.34 * textureLod(uNoiseTex, uvw.zxy * 6.0 + 0.37, lod + 2.58).r;
    return n;
}

float SwellAt(vec3 uvw, float lod)      // the same at every height
{
    return textureLod(uNoiseTex, vec3(uvw.x, 0.31, uvw.z), lod).r;
}

// ================================
// Light and haze
// ================================

float Phase(float cosTheta, float g)   // Henyey-Greenstein over the isotropic phase
{
    float k = 1.0 + g * g - 2.0 * g * cosTheta;
    return (1.0 - g * g) / (k * sqrt(k));
}

// As VFog_SunVisibility in vfog_radiance.frag, the shadow fading out by the step's own distance
float SunVisibility(vec3 P, float t, inout int k, mat2 diskRot)
{
    vec3 uvw = (P - uFogSunVolMin) * uFogSunVolInvExtent;
    if (uFogSunVolEnabled && all(greaterThanEqual(uvw, uFogSunVolHalfTexel)) && all(lessThanEqual(uvw, 1.0 - uFogSunVolHalfTexel)))
    {
        float shadow = textureLod(uFogSunVolTex, uvw, 0.0).r;
        return mix(1.0, shadow, smoothstep(uLight.range, uLight.range * 0.75, t) * uLight.shadowOpacity);
    }
    if (uLight.shadowCascades <= 1) return L_SampleShadowDir(uLight, P, t, t, 1.0, diskRot);
    while (k < uLight.shadowCascades - 1 && t > L_CascadeEnd(uLight, k)) k++;
    return L_SampleShadowDirCascade(uLight, P, t, t, k, 1.0, diskRot);
}

// The volumetric fog's transmittance over the first t metres (vfog_compose.frag)
float HazeTransmittance(float t)
{
    t = min(t, uVFog.maxDistance);
    float len = t;
    if (uVFog.fadeEnd > 0.0)
    {
        float w = max(uVFog.fadeEnd - uVFog.fadeStart, 1e-3);
        float u = clamp((t - uVFog.fadeStart) / w, 0.0, 1.0);
        len = min(uVFog.fadeStart, t) + w * (u - (u * u * u - 0.5 * u * u * u * u));
    }
    if (uVFog.fadeNear > 0.0)
    {
        float n = uVFog.fadeNear;
        float v = clamp(t / n, 0.0, 1.0);
        len = max(len - n * (v - (v * v * v - 0.5 * v * v * v * v)), 0.0);
    }
    return exp(-(uVFog.scatteringDensity + uVFog.absortionDensity) * len);
}

// ================================
// Main Function
// ================================

void main()
{
    FragLight = vec4(0.0);
    FragRange = vec4(0.0);

    ivec2 pixCoord = ivec2(gl_FragCoord.xy);
    float depth = texelFetch(uDepthTex, pixCoord, 0).r;
    bool sky = depth >= uView.far;

    vec3 eye = uView.position;
    vec3 toFrag = V_GetWorldPosition(vTexCoord, depth) - eye;
    float fragDist = length(toFrag);
    vec3 dir = toFrag / max(fragDist, 1e-6);
    float maxDist = sky ? 1e9 : fragDist;

    /* --- The stretches inside banks: their total length --- */

    for (int i = 0; i < min(uCount, KEPT); i++) gRange[i] = BankRange(uFirst + i, eye, dir, maxDist);

    float total = 0.0, last = 0.0;
    vec2 stretch, next;
    if (!NextStretch(eye, dir, maxDist, 0.0, stretch)) return;
    next = stretch;
    for (int i = 0; i < uCount; i++)
    {
        total += next.y - next.x;
        last = next.y;
        if (uCount == 1 || !NextStretch(eye, dir, maxDist, next.y, next)) break;
    }
    if (total < 1e-4) return;

    /* --- What is the same for every step --- */

    float jitter = M_HashIGN(gl_FragCoord.xy);
    mat2 diskRot = L_ShadowDebandingMatrix(gl_FragCoord.xy);

    vec3 toSun = vec3(0.0, 1.0, 0.0), sunLight = vec3(0.0);
    bool sunShadow = false;
    if (uSunEnabled)
    {
        toSun = -uLight.direction;
        // Mist scatters light many times over: much of it comes out evenly, some keeps on ahead
        sunLight = uLight.color * uLight.energy * M_INV_PI * (0.44 + 0.12 * Phase(dot(dir, toSun), 0.5));
        sunShadow = uLight.shadowLayer >= 0 && uLight.shadowOpacity != 0.0;
    }

    vec3 skyUp = uAmbient.color.rgb, skyDown = skyUp;
    if (uAmbient.irradiance >= 0)
    {
        skyUp = IBL_SampleIrradiance(uIrradianceTex, uAmbient.irradiance, vec3(0.0, 1.0, 0.0), uAmbient.rotation);
        skyDown = IBL_SampleIrradiance(uIrradianceTex, uAmbient.irradiance, vec3(0.0, -1.0, 0.0), uAmbient.rotation);
    }
    skyUp *= uAmbient.energy;
    skyDown *= uAmbient.energy;

    // The volumetric fog's light up to the surface behind; at a step, its share by the haze passed
    vec3 hazeLight = vec3(0.0);
    if (uVFog.enabled)
    {
        float fragHaze = 1.0 - HazeTransmittance(fragDist);
        if (uVFogLight && (!sky || uVFog.skyAffect > 0.01) && fragHaze > 1e-4)
        {
            hazeLight = C_UnTonemap(texelFetch(uRadianceTex, pixCoord, 0).rgb) / fragHaze;
            if (sky) hazeLight /= uVFog.skyAffect;
        }
        else if (sky && uSunEnabled)
        {
            // The fog's light isn't kept in front of the sky: the sun's, unshadowed
            float g = uVFog.anisotropy, k = 1.0 - g * dot(dir, toSun);
            float phase = (1.0 - g * g) / (4.0 * M_PI * k * k);
            hazeLight = uVFog.scatteringColor.rgb * uLight.color * (uLight.energy * uLight.fogEnergy * phase *
                uVFog.scatteringDensity / max(uVFog.scatteringDensity + uVFog.absortionDensity, 1e-6));
        }
        hazeLight += uVFog.emissionColor.rgb * uVFog.emissionEnergy;
    }

    /* --- March --- */

    // Cells grow along the ray (the far ones count less), each sampled once at the pixel's offset;
    // the pixel's cells cover the stretches exactly, whatever the offset
    if (uCount == 1) LoadBank(uFirst, eye, dir, toSun);
    int cascade = 0;
    float s = 0.0, x = 0.0, gone = 0.0;     // length marched, its parameter, length of the stretches passed
    float T = 1.0;
    vec3 light = vec3(0.0);
    float firstT = stretch.x, meanT = 0.0;
    float pixel = 2.0 * uView.proj[1][1];

    for (int i = 0; i < uSteps; i++)
    {
        x = float(i + 1) / float(uSteps);
        float s1 = total * x * (0.4 + 0.6 * x);
        float cell = s1 - s;
        float at = s + cell * jitter;
        s = s1;

        while (at - gone > stretch.y - stretch.x)
        {
            vec2 after;
            if (uCount == 1 || !NextStretch(eye, dir, maxDist, stretch.y, after)) break;
            gone += stretch.y - stretch.x;
            stretch = after;
        }
        float t = min(stretch.x + (at - gone), stretch.y);
        vec3 P = eye + dir * t;

        /* The banks' density here, summed; colour and self-shadow weighted by it */

        float sigma = 0.0, shade = 0.0, up = 0.0;
        vec3 albedo = vec3(0.0);
        for (int b = 0; b < uCount; b++)
        {
            vec2 r = RangeOf(b, eye, dir, maxDist);
            if (t < r.x || t > r.y) continue;

            if (uCount > 1) LoadBank(uFirst + b, eye, dir, toSun);      // (a lone bank is loaded already)
            vec3 q = gO + gD * t, qs = gS;
            if (q.y <= 0.0 || dot(q, q) >= 1.0) continue;

            vec4 p = gP, col = gCol;
            vec3 offset = gOffset;
            float body = BankBody(q, p.y);
            if (body <= 0.0) continue;

            float lod = 0.0;
            vec3 uvw = (P * p.w - offset) * STREAKS;
            float dens = body, swell = 1.0;
            if (p.z > 0.0)
            {
                float grain = max(cell * 0.5, t * 2.0 / (pixel * 0.5 * float(textureSize(uDepthTex, 0).y)));
                lod = max(log2(grain * p.w * 64.0), 0.0);
                swell = SwellAt(uvw, lod);
                if (Erode(q, p.y, 1.0, swell, p.z) <= 0.0) continue;    // (empty whatever the patches are)
                dens = Erode(q, p.y, NoiseAt(uvw, lod, true), swell, p.z);
            }
            dens *= p.x * BankHeight(q.y);
            if (dens <= 0.0) continue;

            // Toward the sun: the patch next to this point, then the body up to its border
            float selfShade = 1.0;
            if (uSunEnabled)
            {
                float exitT = max(HalfSphere(q, qs).y, 0.0);
                float near = min(exitT, col.w * 0.5);
                vec3 qNear = q + qs * near * 0.7, qFar = q + qs * mix(near, exitT, 0.4);
                float nearDens = BankBody(qNear, p.y);
                if (p.z > 0.0) nearDens = Erode(qNear, p.y, NoiseAt(uvw + toSun * STREAKS * (near * 0.7 * p.w), lod, false), swell, p.z);
                nearDens *= BankHeight(max(qNear.y, 0.05));
                float farDens = BankBody(qFar, p.y) * BankHeight(max(qFar.y, 0.05)) * (1.0 - 0.3 * p.z);
                float tau = p.x * (nearDens * near + farDens * (exitT - near) * 0.6);
                selfShade = 0.55 * exp(-tau * 0.7) + 0.45 * exp(-tau * 0.12);
            }

            sigma += dens;
            shade += dens * selfShade;
            up += dens * q.y;
            albedo += dens * col.rgb;
        }
        if (sigma <= 0.0) continue;
        shade /= sigma;
        up /= sigma;
        albedo /= sigma;

        /* Light toward the eye, then the haze in front of it */

        vec3 L = mix(skyDown, skyUp, 0.55 + 0.35 * up);
        if (uSunEnabled)
        {
            // (at every step: at every second one, the jitter shows as stripes in a thick bank)
            float visible = (sunShadow && t < uLight.range) ? SunVisibility(P, t, cascade, diskRot) : 1.0;
            // (what is scattered in from the lit mist around fills a shadow)
            L += sunLight * (shade * mix(0.3, 1.0, visible));
        }
        L *= albedo;

        float keep = 1.0;
        vec3 haze = vec3(0.0);
        if (uFog.mode != FOG_DISABLED)
        {
            float f = FogFactor(t);
            keep = 1.0 - f;
            haze = uFog.color.rgb * f;
        }
        if (uVFog.enabled)
        {
            float through = HazeTransmittance(t);
            keep *= through;
            haze = haze * through + hazeLight * (1.0 - through);
        }

        float through = exp(-sigma * cell);
        float w = T * (1.0 - through);
        light += w * (L * keep + haze);
        meanT += w * t;
        T *= through;
        if (T < 0.01) { last = t; break; }
    }

    float opacity = 1.0 - T;
    if (opacity <= 0.0) return;
    if (T < 0.01)
    {
        // Stopped early: what is left would look the same
        light /= opacity;
        meanT /= opacity;
        opacity = 1.0;
    }

    FragLight = vec4(light, opacity);
    FragRange = vec4(firstT * opacity, last * opacity, meanT, opacity);
}
