/* texture_bc7.frag -- Compresses one mip level of a texture to BC7, one 4x4 block per fragment
 *
 * Local monolith patch 57 (see patches.md; the CPU side is r3d_image_compress in r3d_image.c).
 * The output texel is the 128-bit block, lowest bits in x. Blocks use three of BC7's eight modes:
 *   mode 6: one line of 16 RGBA colours (7 bits + p-bit per channel): smooth blocks, any alpha
 *   mode 5: a line of 4 colours of three channels, and 4 values of the fourth on its own (any of the
 *           four): normal maps, and an alpha that has nothing to do with the colour
 *   mode 1: two lines of 8 RGB colours, split by one of 64 partitions: opaque blocks with two hues
 * The one with the smallest squared error wins. Errors are measured on the stored 8-bit values
 * (sRGB for a colour texture), as the block stores them.
 */

#version 330 core

uniform sampler2D uSourceTex;
uniform int uLevel;     // the mip level to compress
uniform bool uColor;    // an sRGB texture: the sampler decodes it, the block stores it encoded

out uvec4 FragBlock;

// The 2-subset partitions of BC7 (bit i: texel i belongs to subset 1) and the texel of subset 1
// whose index is stored without its top bit (subset 0's is always texel 0)
const uint PARTITION[64] = uint[64](
    0xCCCCu, 0x8888u, 0xEEEEu, 0xECC8u, 0xC880u, 0xFEECu, 0xFEC8u, 0xEC80u,
    0xC800u, 0xFFECu, 0xFE80u, 0xE800u, 0xFFE8u, 0xFF00u, 0xFFF0u, 0xF000u,
    0xF710u, 0x008Eu, 0x7100u, 0x08CEu, 0x008Cu, 0x7310u, 0x3100u, 0x8CCEu,
    0x088Cu, 0x3110u, 0x6666u, 0x366Cu, 0x17E8u, 0x0FF0u, 0x718Eu, 0x399Cu,
    0xAAAAu, 0xF0F0u, 0x5A5Au, 0x33CCu, 0x3C3Cu, 0x55AAu, 0x9696u, 0xA55Au,
    0x73CEu, 0x13C8u, 0x324Cu, 0x3BDCu, 0x6996u, 0xC33Cu, 0x9966u, 0x0660u,
    0x0272u, 0x04E4u, 0x4E40u, 0x2720u, 0xC936u, 0x936Cu, 0x39C6u, 0x639Cu,
    0x9336u, 0x9CC6u, 0x817Eu, 0xE718u, 0xCCF0u, 0x0FCCu, 0x7744u, 0xEE22u
);
const int ANCHOR[64] = int[64](
    15, 15, 15, 15, 15, 15, 15, 15,   15, 15, 15, 15, 15, 15, 15, 15,
    15,  2,  8,  2,  2,  8,  8, 15,    2,  8,  2,  2,  8,  8,  2,  2,
    15, 15,  6,  8,  2,  8, 15, 15,    2,  8,  2,  2,  2, 15, 15,  6,
     6,  2,  6,  8, 15, 15,  2,  2,   15, 15, 15, 15, 15,  2,  2, 15
);

// The squared error of a block that is good enough: about one 8-bit step per texel and channel
#define GOOD_ERROR 48.0

vec4 texels[16];    // the block's texels, 0..255
mat4 fitted;        // picks the channels being fitted out of a texel (mode 5: some, in their stored place)
uint block[4];      // the block being written
int cursor;         // its next free bit

void put(uint value, int bits)
{
    int word = cursor >> 5, shift = cursor & 31;
    block[word] |= value << uint(shift);
    if (shift + bits > 32) block[word + 1] |= value >> uint(32 - shift);
    cursor += bits;
}

// The interpolation weight of index i of n (BC7's tables for 4, 8 and 16 colours, as a formula)
float weightOf(int i, int n)
{
    return floor((float(i) * 64.0 + float(n - 1) * 0.5) / float(n - 1));
}

// The 16 indices of a block, 4 bits each (an array would be copied through memory at every trial)
int indexAt(uvec2 indices, int i) { return int(((i < 8 ? indices.x : indices.y) >> uint((i & 7) * 4)) & 15u); }

// The two ends of the line that fits the texels of `mask` best (their projections' extremes)
void fitLine(uint mask, out vec4 lo, out vec4 hi)
{
    vec4 mean = vec4(0.0), small = vec4(255.0), large = vec4(0.0);
    float count = 0.0;
    for (int i = 0; i < 16; i++)
    {
        if (((mask >> uint(i)) & 1u) == 0u) continue;
        vec4 t = fitted * texels[i];
        mean += t;
        small = min(small, t);
        large = max(large, t);
        count += 1.0;
    }
    mean /= max(count, 1.0);

    mat4 cov = mat4(0.0);
    for (int i = 0; i < 16; i++)
    {
        if (((mask >> uint(i)) & 1u) == 0u) continue;
        vec4 d = fitted * texels[i] - mean;
        cov += outerProduct(d, d);
    }

    // The covariance's largest eigenvector, by power iteration from the column of the widest channel
    vec4 size = large - small;
    vec4 axis = cov[0];
    float widest = size.x;
    if (size.y > widest) { widest = size.y; axis = cov[1]; }
    if (size.z > widest) { widest = size.z; axis = cov[2]; }
    if (size.w > widest) { widest = size.w; axis = cov[3]; }
    lo = mean;
    hi = mean;
    if (widest <= 0.0) return;
    axis = normalize(axis);
    for (int k = 0; k < 4; k++) axis = normalize(cov * axis);

    float tMin = 0.0, tMax = 0.0;
    for (int i = 0; i < 16; i++)
    {
        if (((mask >> uint(i)) & 1u) == 0u) continue;
        float t = dot(fitted * texels[i] - mean, axis);
        tMin = min(tMin, t);
        tMax = max(tMax, t);
    }
    lo = clamp(mean + axis * tMin, 0.0, 255.0);
    hi = clamp(mean + axis * tMax, 0.0, 255.0);
}

// The squared distance of a subset's RGB texels from their best line, from their count, sum, and the
// sums of their squares and of their products (rg, gb, br)
float lineResidual(float n, vec3 sum, vec3 squares, vec3 products)
{
    if (n < 2.0) return 0.0;
    vec3 d = squares - sum * sum / n, o = products - sum * sum.yzx / n;
    mat3 cov = mat3(d.x, o.x, o.z,  o.x, d.y, o.y,  o.z, o.y, d.z);
    vec3 axis = d.x > d.y ? (d.x > d.z ? cov[0] : cov[2]) : (d.y > d.z ? cov[1] : cov[2]);
    float l = length(axis);
    if (l < 1e-3) return 0.0;
    axis /= l;
    for (int k = 0; k < 2; k++) axis = normalize(cov * axis + vec3(1e-6));
    return max(d.x + d.y + d.z - dot(axis, cov * axis), 0.0);
}

// An end point as the block stores it, widened to 8 bits; n: the number of colours (the mode)
vec4 snap(vec4 e, int n, float p)
{
    // mode 6: 7 bits per channel, the p-bit the lowest bit of all four
    if (n == 16) return clamp(floor((e - p) * 0.5 + 0.5), 0.0, 127.0) * 2.0 + p;

    // mode 1: 6 bits per channel and a p-bit for both ends of a subset; mode 5: 7 bits, its single
    // channel (alone in w) 8 bits
    vec3 q = n == 8 ? clamp(floor((e.rgb * (127.0 / 255.0) - p) * 0.5 + 0.5), 0.0, 63.0) * 2.0 + p
                    : floor(e.rgb * (127.0 / 255.0) + 0.5);
    return vec4(q * 2.0 + floor(q / 64.0), floor(e.a + 0.5));
}

// The colour between two stored end points nearest to each texel of `mask`. Returns the squared error.
float pick(uint mask, vec4 a, vec4 b, int n, inout uvec2 indices)
{
    vec4 line = b - a;
    float scale = float(n - 1) / max(dot(line, line), 1e-6), total = 0.0;
    for (int i = 0; i < 16; i++)
    {
        if (((mask >> uint(i)) & 1u) == 0u) continue;
        vec4 t = fitted * texels[i];
        int k = int(clamp(floor(dot(t - a, line) * scale + 0.5), 0.0, float(n - 1)));
        float w = weightOf(k, n);
        vec4 d = floor((a * (64.0 - w) + b * w + 32.0) / 64.0) - t;
        uint shift = uint((i & 7) * 4), keep = ~(15u << shift), put4 = uint(k) << shift;
        if (i < 8) indices.x = (indices.x & keep) | put4;
        else indices.y = (indices.y & keep) | put4;
        total += dot(d, d);
    }
    return total;
}

// The end points that fit the chosen indices best (least squares); false: every index is the same
bool refit(uint mask, int n, uvec2 indices, out vec4 lo, out vec4 hi)
{
    float aa = 0.0, ab = 0.0, bb = 0.0;
    vec4 av = vec4(0.0), bv = vec4(0.0);
    for (int i = 0; i < 16; i++)
    {
        if (((mask >> uint(i)) & 1u) == 0u) continue;
        vec4 t = fitted * texels[i];
        float b = weightOf(indexAt(indices, i), n) / 64.0, a = 1.0 - b;
        aa += a * a; ab += a * b; bb += b * b;
        av += a * t; bv += b * t;
    }
    float det = aa * bb - ab * ab;
    if (abs(det) < 1e-4) return false;
    lo = clamp((av * bb - bv * ab) / det, 0.0, 255.0);
    hi = clamp((bv * aa - av * ab) / det, 0.0, 255.0);
    return true;
}

// One subset's end points and indices for n colours (16: mode 6, 8: mode 1, 4: mode 5). Returns the error.
float encodeSubset(uint mask, int n, bool opaque, out vec4 a, out vec4 b, inout uvec2 indices)
{
    vec4 lo, hi;
    fitLine(mask, lo, hi);
    float best = 1e20;
    uvec2 trial = indices;
    for (int pass = 0; pass < 3; pass++)
    {
        float before = best;
        for (int p = 0; p < 4; p++)
        {
            float pa = float(p & 1), pb = float(p >> 1);
            // (mode 6: alpha 255 needs both p-bits set; mode 1: one p-bit for both ends; mode 5: none)
            if (n == 16 ? (opaque && p != 3) : n == 8 ? (pa != pb) : (p != 0)) continue;
            vec4 ta = snap(lo, n, pa), tb = snap(hi, n, pb);
            float e = pick(mask, ta, tb, n, trial);
            if (e < best) { best = e; a = ta; b = tb; indices = trial; }
        }
        if (best >= before || best == 0.0 || !refit(mask, n, indices, lo, hi)) break;
    }
    return best;
}

// The two of the 64 partitions whose lines lie closest to the (opaque) texels
ivec2 closestPartitions()
{
    // (sums over a partition as products of matrices of four texels with its bits)
    mat4x3 colour[4], square[4], product[4];
    vec3 sum = vec3(0.0), squares = vec3(0.0), products = vec3(0.0);
    for (int r = 0; r < 4; r++)
    {
        for (int i = 0; i < 4; i++)
        {
            vec3 t = texels[r * 4 + i].rgb;
            colour[r][i] = t;
            square[r][i] = t * t;
            product[r][i] = t * t.yzx;
            sum += t; squares += t * t; products += t * t.yzx;
        }
    }

    ivec2 best = ivec2(0);
    vec2 residual = vec2(1e20);
    for (int s = 0; s < 64; s++)
    {
        vec3 sum1 = vec3(0.0), squares1 = vec3(0.0), products1 = vec3(0.0);
        float n1 = 0.0;
        uint bits = PARTITION[s];
        for (int r = 0; r < 4; r++)
        {
            vec4 on = vec4((uvec4(bits) >> (uvec4(0u, 1u, 2u, 3u) + uint(r * 4))) & 1u);
            n1 += dot(on, vec4(1.0));
            sum1 += colour[r] * on;
            squares1 += square[r] * on;
            products1 += product[r] * on;
        }
        float d = lineResidual(n1, sum1, squares1, products1)
                + lineResidual(16.0 - n1, sum - sum1, squares - squares1, products - products1);
        if (d < residual.x) { residual = vec2(d, residual.x); best = ivec2(s, best.x); }
        else if (d < residual.y) { residual.y = d; best.y = s; }
    }
    return best;
}

void main()
{
    ivec2 size = max(textureSize(uSourceTex, 0) >> uLevel, ivec2(1));
    ivec2 origin = ivec2(gl_FragCoord.xy) * 4;
    bool opaque = true;
    for (int i = 0; i < 16; i++)
    {
        vec4 c = texelFetch(uSourceTex, min(origin + ivec2(i & 3, i >> 2), size - 1), uLevel);
        if (uColor) c.rgb = mix(c.rgb * 12.92, 1.055 * pow(max(c.rgb, vec3(1e-6)), vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c.rgb));
        texels[i] = floor(c * 255.0 + 0.5);
        opaque = opaque && texels[i].a == 255.0;
    }

    // The ways to store the block, the best kept: 0 mode 6; 1 to 4 mode 5 with channel 0 to 3 apart;
    // 5 and 6 mode 1 with the two closest partitions. One loop, so the fit is compiled once: written out
    // for each mode it took a driver seconds.
    vec4 a0 = vec4(0.0), b0 = vec4(0.0), a1 = vec4(0.0), b1 = vec4(0.0);
    uvec2 indices = uvec2(0u), single = uvec2(0u);
    float error = 1e20;
    int split = -1, apart = -1;
    ivec2 partitions = ivec2(0);
    for (int way = 0; way < 7; way++)
    {
        // (good enough: the rest is only for blocks one line doesn't fit; an alpha of 255 costs the colour
        // nothing in mode 6 and is all mode 1 can hold)
        if (error <= GOOD_ERROR) break;
        if (way == 4 && opaque) continue;
        if (way >= 5 && !opaque) break;
        if (way == 5) partitions = closestPartitions();

        bool one = way == 0, lines = way >= 5;
        int s = way == 6 ? partitions.y : partitions.x, n = one ? 16 : lines ? 8 : 4;

        // Mode 5: the block holds the texel with the channel apart and alpha swapped
        vec4 on = vec4(way == 1, way == 2, way == 3, way == 4);
        mat4 kept = mat4(1.0 - on.x, 0.0, 0.0, 0.0,  0.0, 1.0 - on.y, 0.0, 0.0,  0.0, 0.0, 1.0 - on.z, 0.0,  on.xyz, 0.0);
        mat4 alone = mat4(0.0, 0.0, 0.0, on.x,  0.0, 0.0, 0.0, on.y,  0.0, 0.0, 0.0, on.z,  0.0, 0.0, 0.0, on.w);

        vec4 ta0 = vec4(0.0), tb0 = vec4(0.0), ta1 = vec4(0.0), tb1 = vec4(0.0);
        uvec2 ti0 = uvec2(0u), ti1 = uvec2(0u);
        float e = 0.0;
        for (int part = 0; part < (one ? 1 : 2) && e < error; part++)
        {
            fitted = one || lines ? mat4(1.0) : part == 0 ? kept : alone;
            uint mask = !lines ? 0xFFFFu : part == 0 ? PARTITION[s] ^ 0xFFFFu : PARTITION[s];
            vec4 ta, tb;
            uvec2 ti = uvec2(0u);
            e += encodeSubset(mask, n, opaque, ta, tb, ti);
            if (part == 0) { ta0 = ta; tb0 = tb; ti0 = ti; }
            else { ta1 = ta; tb1 = tb; ti1 = ti; }
        }
        if (e >= error) continue;

        error = e;
        split = lines ? s : -1;
        apart = one || lines ? -1 : way - 1;
        a0 = ta0; b0 = tb0; a1 = ta1; b1 = tb1;
        indices = lines ? ti0 | ti1 : ti0;
        single = ti1;
        if (apart >= 0) { a0.a = ta1.a; b0.a = tb1.a; }
    }

    // An anchor's index is stored without its top bit: where that is set, the ends are swapped
    int colours = split >= 0 ? 8 : apart >= 0 ? 4 : 16;
    uint second = split < 0 ? 0u : PARTITION[split];
    int anchor = split < 0 ? 0 : ANCHOR[split];
    bool swap0 = indexAt(indices, 0) >= colours / 2, swap1 = split >= 0 && indexAt(indices, anchor) >= colours / 2;
    bool swapSingle = colours == 4 && indexAt(single, 0) >= 2;
    if (swap0)
    {
        vec4 t = a0; a0 = b0; b0 = t;
        if (colours == 4) { float w = a0.a; a0.a = b0.a; b0.a = w; }    // (its single channel swaps on its own)
    }
    if (swapSingle) { float w = a0.a; a0.a = b0.a; b0.a = w; }
    if (swap1) { vec4 t = a1; a1 = b1; b1 = t; }
    block = uint[4](0u, 0u, 0u, 0u);
    cursor = 0;
    uvec4 e[4] = uvec4[4](uvec4(a0), uvec4(b0), uvec4(a1), uvec4(b1));
    if (colours == 16)
    {
        put(64u, 7);
        for (int c = 0; c < 4; c++) { put(e[0][c] >> 1u, 7); put(e[1][c] >> 1u, 7); }
        put(e[0].x & 1u, 1);
        put(e[1].x & 1u, 1);
        for (int i = 0; i < 16; i++) put(uint((((second >> uint(i)) & 1u) != 0u ? swap1 : swap0) ? colours - 1 - indexAt(indices, i) : indexAt(indices, i)), i == 0 ? 3 : 4);
    }
    else if (colours == 4)
    {
        put(32u, 6);
        put(uint((apart + 1) & 3), 2);      // the rotation: 0 alpha, 1..3 red, green, blue
        for (int c = 0; c < 3; c++) { put(e[0][c] >> 1u, 7); put(e[1][c] >> 1u, 7); }
        put(e[0].a, 8);
        put(e[1].a, 8);
        for (int i = 0; i < 16; i++) put(uint((((second >> uint(i)) & 1u) != 0u ? swap1 : swap0) ? colours - 1 - indexAt(indices, i) : indexAt(indices, i)), i == 0 ? 1 : 2);
        for (int i = 0; i < 16; i++) put(uint(swapSingle ? 3 - indexAt(single, i) : indexAt(single, i)), i == 0 ? 1 : 2);
    }
    else
    {
        put(2u, 2);
        put(uint(split), 6);
        for (int c = 0; c < 3; c++)
            for (int k = 0; k < 4; k++) put(e[k][c] >> 2u, 6);
        put((e[0].x >> 1u) & 1u, 1);
        put((e[2].x >> 1u) & 1u, 1);
        for (int i = 0; i < 16; i++) put(uint((((second >> uint(i)) & 1u) != 0u ? swap1 : swap0) ? colours - 1 - indexAt(indices, i) : indexAt(indices, i)), i == 0 || i == anchor ? 2 : 3);
    }
    FragBlock = uvec4(block[0], block[1], block[2], block[3]);
}
