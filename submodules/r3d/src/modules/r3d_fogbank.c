/* r3d_fogbank.c -- Internal R3D fog bank module (local patch 62, see patches.md) */

#include "./r3d_fogbank.h"
#include <r3d/r3d_shape.h>
#include <raymath.h>
#include <string.h>
#include <float.h>

#include "../common/r3d_helper.h"
#include "../common/r3d_math.h"
#include "./r3d_shader.h"

#define BANK_TEXELS 6       //< RGBA32F texels per bank (BankTexel() in fogbank.frag)
#define NOISE_SIZE 64       //< voxels along the noise volume, which holds NOISE_CELLS patches
#define NOISE_CELLS 4

typedef struct {
    const R3D_FogBank* bank;
    R3D_OrientedBox box;
    float radius;
    Vector2 minNdc, maxNdc;
    int group;              //< while grouping: the parent in its set; then its group's number
} visible_t;

static struct {
    R3D_FogBank* banks;
    int count, capacity;
    int steps;

    // Scratch of prepare, `room` elements each
    visible_t* visible;
    r3d_fogbank_group_t* groups;
    int* done;              //< per bank that roots a group: already written out
    float* texels;
    int room;

    GLuint data, noise;
    int dataRows;
} BANKS;

/* --- Noise --- */

static uint32_t hash3(int x, int y, int z, uint32_t seed)
{
    uint32_t h = seed + (uint32_t)x * 0x8da6b343u + (uint32_t)y * 0xd8163841u + (uint32_t)z * 0xcb1ab31fu;
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15; h *= 0x27d4eb2du; h ^= h >> 13;
    return h;
}

static float gradient(uint32_t h, float x, float y, float z)
{
    // The twelve edges of a cube
    uint32_t k = h % 12;
    float a = k < 8 ? x : y, b = k < 4 ? y : z;
    return ((h & 0x1000) ? -a : a) + ((h & 0x2000) ? -b : b);
}

// Gradient noise with a period of `cells` lattice cells
static float tiling_noise(float x, float y, float z, int cells, uint32_t seed)
{
    int ix = (int)x, iy = (int)y, iz = (int)z;
    float fx = x - ix, fy = y - iy, fz = z - iz;
    float u = fx * fx * fx * (fx * (fx * 6 - 15) + 10);
    float v = fy * fy * fy * (fy * (fy * 6 - 15) + 10);
    float w = fz * fz * fz * (fz * (fz * 6 - 15) + 10);
    float c[8];
    for (int i = 0; i < 8; i++) {
        int dx = i & 1, dy = (i >> 1) & 1, dz = i >> 2;
        c[i] = gradient(hash3((ix + dx) % cells, (iy + dy) % cells, (iz + dz) % cells, seed), fx - dx, fy - dy, fz - dz);
    }
    float x0 = Lerp(Lerp(c[0], c[1], u), Lerp(c[2], c[3], u), v);
    float x1 = Lerp(Lerp(c[4], c[5], u), Lerp(c[6], c[7], u), v);
    return Lerp(x0, x1, w);
}

static void create_noise(void)
{
    const int n = NOISE_SIZE;
    const int count = n * n * n;
    enum { BINS = 4096 };
    unsigned char* voxels = r3d_zalloc((size_t)count);
    unsigned short* values = r3d_zalloc((size_t)count * sizeof(*values));
    int* below = r3d_zalloc(BINS * sizeof(*below));
    for (int z = 0; z < n; z++)
    for (int y = 0; y < n; y++)
    for (int x = 0; x < n; x++) {
        float sum = 0.0f, amplitude = 0.55f;
        int cells = NOISE_CELLS;
        for (int o = 0; o < 3; o++) {
            float s = (float)cells / n;
            sum += amplitude * tiling_noise((x + 0.5f) * s, (y + 0.5f) * s, (z + 0.5f) * s, cells, 17u + 101u * o);
            amplitude *= 0.5f;
            cells *= 2;
        }
        int bin = (int)(Clamp(0.5f + 0.5f * sum, 0.0f, 1.0f) * (BINS - 1));
        values[(z * n + y) * n + x] = (unsigned short)bin;
        below[bin]++;
    }

    // Gradient noise keeps close to its mean: every voxel gets its rank instead, so all values
    // from 0 to 1 are equally common and patches show at any amount
    for (int i = 1; i < BINS; i++) below[i] += below[i - 1];
    for (int i = 0; i < count; i++) voxels[i] = (unsigned char)((float)below[values[i]] / count * 255.0f);
    r3d_free(values);
    r3d_free(below);

    glGenTextures(1, &BANKS.noise);
    glBindTexture(GL_TEXTURE_3D, BANKS.noise);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, n, n, n, 0, GL_RED, GL_UNSIGNED_BYTE, voxels);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glGenerateMipmap(GL_TEXTURE_3D);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
    glBindTexture(GL_TEXTURE_3D, 0);
    r3d_free(voxels);
}

/* --- Geometry --- */

static R3D_OrientedBox bank_box(const R3D_FogBank* b)
{
    Quaternion q = QuaternionNormalize(b->rotation);
    R3D_OrientedBox box = {
        .axisX = Vector3RotateByQuaternion((Vector3){1, 0, 0}, q),
        .axisY = Vector3RotateByQuaternion((Vector3){0, 1, 0}, q),
        .axisZ = Vector3RotateByQuaternion((Vector3){0, 0, 1}, q),
        .halfExtents = Vector3Scale(b->size, 0.5f),
    };
    box.center = Vector3Add(b->position, Vector3Scale(box.axisY, box.halfExtents.y));
    return box;
}

static void screen_rect(visible_t* v, Matrix viewProj)
{
    v->minNdc = (Vector2){FLT_MAX, FLT_MAX};
    v->maxNdc = (Vector2){-FLT_MAX, -FLT_MAX};
    const R3D_OrientedBox* b = &v->box;
    for (int i = 0; i < 8; i++) {
        Vector3 c = b->center;
        c = Vector3Add(c, Vector3Scale(b->axisX, (i & 1) ? b->halfExtents.x : -b->halfExtents.x));
        c = Vector3Add(c, Vector3Scale(b->axisY, (i & 2) ? b->halfExtents.y : -b->halfExtents.y));
        c = Vector3Add(c, Vector3Scale(b->axisZ, (i & 4) ? b->halfExtents.z : -b->halfExtents.z));
        float x = viewProj.m0 * c.x + viewProj.m4 * c.y + viewProj.m8 * c.z + viewProj.m12;
        float y = viewProj.m1 * c.x + viewProj.m5 * c.y + viewProj.m9 * c.z + viewProj.m13;
        float w = viewProj.m3 * c.x + viewProj.m7 * c.y + viewProj.m11 * c.z + viewProj.m15;
        if (w < 1e-3f) {    // reaches behind the eye: the whole screen
            v->minNdc = (Vector2){-1, -1};
            v->maxNdc = (Vector2){1, 1};
            return;
        }
        v->minNdc = Vector2Min(v->minNdc, (Vector2){x / w, y / w});
        v->maxNdc = Vector2Max(v->maxNdc, (Vector2){x / w, y / w});
    }
    v->minNdc = Vector2Clamp(v->minNdc, (Vector2){-1, -1}, (Vector2){1, 1});
    v->maxNdc = Vector2Clamp(v->maxNdc, (Vector2){-1, -1}, (Vector2){1, 1});
}

static float extent_along(const R3D_OrientedBox* b, Vector3 axis)
{
    return fabsf(Vector3DotProduct(b->axisX, axis)) * b->halfExtents.x
         + fabsf(Vector3DotProduct(b->axisY, axis)) * b->halfExtents.y
         + fabsf(Vector3DotProduct(b->axisZ, axis)) * b->halfExtents.z;
}

typedef enum { OVERLAP, A_IN_FRONT, B_IN_FRONT, EITHER } relation_t;

// Two boxes that don't touch have a separating plane along one of these 15 axes; the box on the eye's
// side of it can cover the other, never the reverse. With the eye in the gap neither covers the other.
static relation_t relate(const visible_t* a, const visible_t* b, Vector3 eye)
{
    const Vector3 ax[3] = {a->box.axisX, a->box.axisY, a->box.axisZ};
    const Vector3 bx[3] = {b->box.axisX, b->box.axisY, b->box.axisZ};
    Vector3 delta = Vector3Subtract(b->box.center, a->box.center);

    relation_t found = OVERLAP;
    for (int i = 0; i < 15; i++) {
        Vector3 axis = i < 3 ? ax[i] : i < 6 ? bx[i - 3] : Vector3CrossProduct(ax[(i - 6) / 3], bx[(i - 6) % 3]);
        float len = Vector3Length(axis);
        if (len < 1e-4f) continue;
        axis = Vector3Scale(axis, 1.0f / len);

        float d = Vector3DotProduct(delta, axis);
        if (d < 0.0f) { axis = Vector3Negate(axis); d = -d; }
        float ea = extent_along(&a->box, axis), eb = extent_along(&b->box, axis);
        if (d <= ea + eb) continue;

        float e = Vector3DotProduct(Vector3Subtract(eye, a->box.center), axis);
        if (e >= ea && e <= d - eb) return EITHER;
        found = e < ea ? A_IN_FRONT : B_IN_FRONT;
        // (another axis may still have the eye in its gap, but both answers are right)
        return found;
    }
    return found;
}

static int find_root(int i)
{
    while (BANKS.visible[i].group != i) i = BANKS.visible[i].group = BANKS.visible[BANKS.visible[i].group].group;
    return i;
}

static bool rects_overlap(const visible_t* a, const visible_t* b)
{
    return a->minNdc.x <= b->maxNdc.x && b->minNdc.x <= a->maxNdc.x &&
           a->minNdc.y <= b->maxNdc.y && b->minNdc.y <= a->maxNdc.y;
}

/* --- Frame --- */

void r3d_fogbank_clear(void)
{
    BANKS.count = 0;
}

void r3d_fogbank_push(const R3D_FogBank* banks, int count, int steps)
{
    if (banks == NULL || count <= 0) return;
    if (BANKS.count + count > BANKS.capacity) {
        BANKS.capacity = R3D_MAX(BANKS.count + count, 2 * BANKS.capacity);
        BANKS.banks = r3d_realloc(BANKS.banks, (size_t)BANKS.capacity * sizeof(*BANKS.banks));
    }
    memcpy(BANKS.banks + BANKS.count, banks, (size_t)count * sizeof(*banks));
    BANKS.count += count;
    BANKS.steps = steps > 0 ? steps : 24;
}

static void write_texels(float* t, const visible_t* v)
{
    const R3D_FogBank* b = v->bank;
    const Vector3 axes[3] = {v->box.axisX, v->box.axisY, v->box.axisZ};
    const float scale[3] = {2.0f / b->size.x, 1.0f / b->size.y, 2.0f / b->size.z};
    for (int i = 0; i < 3; i++) {
        t[4 * i + 0] = axes[i].x * scale[i];
        t[4 * i + 1] = axes[i].y * scale[i];
        t[4 * i + 2] = axes[i].z * scale[i];
        t[4 * i + 3] = -Vector3DotProduct(axes[i], b->position) * scale[i];
    }
    t[12] = b->density;
    t[13] = Clamp(b->softness, 0.0f, 1.0f);
    t[14] = Clamp(b->noise, 0.0f, 1.0f);
    t[15] = 1.0f / R3D_FogBankNoisePeriod(b->noiseSize);
    Vector3 color = r3d_color_srgb_to_linear_vec3(b->color);
    t[16] = color.x; t[17] = color.y; t[18] = color.z;
    t[19] = b->noiseSize;
    t[20] = b->noiseOffset.x * t[15];
    t[21] = b->noiseOffset.y * t[15];
    t[22] = b->noiseOffset.z * t[15];
    t[23] = 0.0f;
}

int r3d_fogbank_prepare(const R3D_Frustum* frustum, Matrix viewProj, Vector3 eye)
{
    if (BANKS.count == 0) return 0;

    if (BANKS.count > BANKS.room) {
        BANKS.room = R3D_MAX(BANKS.count, 2 * BANKS.room);
        size_t room = (size_t)BANKS.room;
        BANKS.visible = r3d_realloc(BANKS.visible, room * sizeof(*BANKS.visible));
        BANKS.groups = r3d_realloc(BANKS.groups, room * sizeof(*BANKS.groups));
        BANKS.done = r3d_realloc(BANKS.done, room * sizeof(*BANKS.done));
        BANKS.texels = r3d_realloc(BANKS.texels, room * BANK_TEXELS * 4 * sizeof(*BANKS.texels));
    }

    /* --- Cull --- */

    int n = 0;
    for (int i = 0; i < BANKS.count; i++) {
        const R3D_FogBank* b = &BANKS.banks[i];
        if (!(b->density > 0.0f && b->size.x > 0.0f && b->size.y > 0.0f && b->size.z > 0.0f && b->noiseSize > 0.0f)) continue;
        visible_t v = {.bank = b, .box = bank_box(b), .group = n};
        if (!R3D_FrustumIntersectsOrientedBox(frustum, v.box)) continue;
        v.radius = Vector3Length(v.box.halfExtents);
        screen_rect(&v, viewProj);
        BANKS.visible[n++] = v;
    }
    if (n == 0) return 0;

    /* --- Banks that touch form a group --- */

    for (int i = 0; i < n; i++)
    for (int j = i + 1; j < n; j++) {
        const visible_t *a = &BANKS.visible[i], *b = &BANKS.visible[j];
        if (Vector3Distance(a->box.center, b->box.center) > a->radius + b->radius) continue;
        if (relate(a, b, eye) == OVERLAP) BANKS.visible[find_root(j)].group = find_root(i);
    }

    /* --- Farthest first: a group comes when no other one left lies behind it --- */

    // Groups that cover each other in a ring have no such
    // order: all of those left are marched as one, which shows the same picture.
    int groupCount = 0, rows = 0;
    for (int i = 0; i < n; i++) BANKS.done[i] = 0;
    while (rows < n) {
        int pick = -1;
        for (int r = 0; r < n && pick < 0; r++) {
            if (find_root(r) != r || BANKS.done[r]) continue;
            bool covers = false;
            for (int i = 0; i < n && !covers; i++) {
                if (find_root(i) != r) continue;
                for (int j = 0; j < n && !covers; j++) {
                    int other = find_root(j);
                    if (other == r || BANKS.done[other]) continue;
                    covers = rects_overlap(&BANKS.visible[i], &BANKS.visible[j]) &&
                             relate(&BANKS.visible[i], &BANKS.visible[j], eye) == A_IN_FRONT;
                }
            }
            if (!covers) pick = r;
        }

        r3d_fogbank_group_t g = {.first = rows, .minNdc = {1, 1}, .maxNdc = {-1, -1}};
        for (int i = 0; i < n; i++) {
            int root = find_root(i);
            if (BANKS.done[root] || (pick >= 0 && root != pick)) continue;
            const visible_t* v = &BANKS.visible[i];
            write_texels(BANKS.texels + rows * BANK_TEXELS * 4, v);
            g.minNdc = Vector2Min(g.minNdc, v->minNdc);
            g.maxNdc = Vector2Max(g.maxNdc, v->maxNdc);
            rows++;
        }
        if (pick >= 0) BANKS.done[pick] = 1;
        g.count = rows - g.first;
        BANKS.groups[groupCount++] = g;
    }

    /* --- Upload --- */

    glActiveTexture(GL_TEXTURE0);
    if (BANKS.noise == 0) create_noise();

    if (BANKS.data == 0) {
        glGenTextures(1, &BANKS.data);
        glBindTexture(GL_TEXTURE_2D, BANKS.data);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindTexture(GL_TEXTURE_2D, BANKS.data);
    if (n > BANKS.dataRows) {
        BANKS.dataRows = R3D_MAX(n, 2 * BANKS.dataRows);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, BANK_TEXELS, BANKS.dataRows, 0, GL_RGBA, GL_FLOAT, NULL);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, BANK_TEXELS, n, GL_RGBA, GL_FLOAT, BANKS.texels);
    glBindTexture(GL_TEXTURE_2D, 0);

    return groupCount;
}

const r3d_fogbank_group_t* r3d_fogbank_groups(void) { return BANKS.groups; }
int r3d_fogbank_steps(void) { return BANKS.steps; }
GLuint r3d_fogbank_data_texture(void) { return BANKS.data; }
GLuint r3d_fogbank_noise_texture(void) { return BANKS.noise; }

void r3d_fogbank_quit(void)
{
    if (BANKS.data) glDeleteTextures(1, &BANKS.data);
    if (BANKS.noise) glDeleteTextures(1, &BANKS.noise);
    r3d_free(BANKS.banks);
    r3d_free(BANKS.visible);
    r3d_free(BANKS.groups);
    r3d_free(BANKS.done);
    r3d_free(BANKS.texels);
    memset(&BANKS, 0, sizeof(BANKS));
}

/* --- Public --- */

void R3D_PushFogBanks(const R3D_FogBank* banks, int count, int steps)
{
    r3d_fogbank_push(banks, count, steps);
}

float R3D_FogBankNoisePeriod(float noiseSize)
{
    return noiseSize * NOISE_CELLS * 2;     // (the shader reads the patches at twice the volume's rate, the swells at once)
}
