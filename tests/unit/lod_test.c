// `./build.sh test lod`: the mesh levels of detail (submodules/mr3d/src/r3d_lod.c) on synthetic meshes: valid output,
// kept borders and seams, the reported error against the measured one, shading and texture that must not
// change unreported, determinism, refused input.
// Extra arguments are ignored. Reference: submodules/mr3d/docs/lod.md
#include <r3d/r3d_lod.h>

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...) \
    do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// A mesh under construction (position, uv per vertex)
// nrm: optional, 3 per vertex, set by the case once the vertices are there
typedef struct { float *p, *uv, *nrm; uint32_t *i; int v, vCap, n, nCap; } Build;

static uint32_t Vertex(Build *b, float x, float y, float z, float u, float w)
{
    if (b->v == b->vCap) {
        b->vCap = b->vCap ? b->vCap*2 : 256;
        b->p = realloc(b->p, (size_t)b->vCap*3*sizeof(float));
        b->uv = realloc(b->uv, (size_t)b->vCap*2*sizeof(float));
        if (!b->p || !b->uv) exit(2);
    }
    float *p = &b->p[b->v*3];
    p[0] = x; p[1] = y; p[2] = z;
    b->uv[b->v*2] = u; b->uv[b->v*2 + 1] = w;
    return (uint32_t)b->v++;
}

static void Triangle(Build *b, uint32_t x, uint32_t y, uint32_t z)
{
    if (b->n + 3 > b->nCap) {
        b->nCap = b->nCap ? b->nCap*2 : 768;
        b->i = realloc(b->i, (size_t)b->nCap*sizeof(uint32_t));
        if (!b->i) exit(2);
    }
    b->i[b->n++] = x; b->i[b->n++] = y; b->i[b->n++] = z;
}

static R3D_LodMesh Mesh(const Build *b)
{
    return (R3D_LodMesh){ .positions = b->p, .normals = b->nrm, .uvs = b->uv, .vertexCount = b->v, .indices = b->i, .indexCount = b->n };
}

static void FreeBuild(Build *b) { free(b->p); free(b->uv); free(b->nrm); free(b->i); *b = (Build){ 0 }; }

// n x n cells on y = 0 over [x0, x1] x [0, 1], uv u from u0 to u1
static void Grid(Build *b, int nx, int nz, float x0, float x1, float u0, float u1)
{
    int first = b->v;
    for (int z = 0; z <= nz; z++)
        for (int x = 0; x <= nx; x++) {
            float fx = (float)x/nx, fz = (float)z/nz;
            Vertex(b, x0 + (x1 - x0)*fx, 0, fz, u0 + (u1 - u0)*fx, fz);
        }
    for (int z = 0; z < nz; z++)
        for (int x = 0; x < nx; x++) {
            uint32_t a = (uint32_t)(first + z*(nx + 1) + x), c = a + (uint32_t)nx + 1;
            Triangle(b, a, c, a + 1);
            Triangle(b, a + 1, c, c + 1);
        }
}

static void Sphere(Build *b, int slices, int stacks)
{
    for (int s = 0; s <= stacks; s++)
        for (int i = 0; i <= slices; i++) {
            double th = 3.14159265358979*s/stacks, ph = 2*3.14159265358979*(i%slices)/slices;
            double r = (s == 0 || s == stacks) ? 0 : sin(th);
            Vertex(b, (float)(r*cos(ph)), s == 0 ? 1 : s == stacks ? -1 : (float)cos(th), (float)(r*sin(ph)),
                   (float)i/slices, (float)s/stacks);
        }
    for (int s = 0; s < stacks; s++)
        for (int i = 0; i < slices; i++) {
            uint32_t a = (uint32_t)(s*(slices + 1) + i), c = a + (uint32_t)slices + 1;
            Triangle(b, a, a + 1, c);           // the pole rows leave degenerate triangles on purpose
            Triangle(b, a + 1, c + 1, c);
        }
}

static double PointTriangle(const float *p, const float *a, const float *b, const float *c)
{
    // nearest point by sampling the barycentric plane projection and the three edges
    double ab[3], ac[3], ap[3], best = 1e300;
    for (int k = 0; k < 3; k++) { ab[k] = b[k] - a[k]; ac[k] = c[k] - a[k]; ap[k] = p[k] - a[k]; }
    double aa = 0, ac2 = 0, cc = 0, pa = 0, pc = 0;
    for (int k = 0; k < 3; k++) {
        aa += ab[k]*ab[k]; ac2 += ab[k]*ac[k]; cc += ac[k]*ac[k]; pa += ap[k]*ab[k]; pc += ap[k]*ac[k];
    }
    double den = aa*cc - ac2*ac2;
    if (den > 0) {
        double s = (cc*pa - ac2*pc)/den, t = (aa*pc - ac2*pa)/den;
        if (s >= 0 && t >= 0 && s + t <= 1) {
            double d = 0;
            for (int k = 0; k < 3; k++) { double q = ap[k] - s*ab[k] - t*ac[k]; d += q*q; }
            return sqrt(d);
        }
    }
    const float *edge[3][2] = { { a, b }, { b, c }, { c, a } };
    for (int e = 0; e < 3; e++) {
        double len = 0, along = 0, d = 0;
        for (int k = 0; k < 3; k++) {
            double v = edge[e][1][k] - edge[e][0][k];
            len += v*v;
            along += v*(p[k] - edge[e][0][k]);
        }
        double t = len > 0 ? along/len : 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        for (int k = 0; k < 3; k++) {
            double q = p[k] - edge[e][0][k] - t*(edge[e][1][k] - edge[e][0][k]);
            d += q*q;
        }
        if (sqrt(d) < best) best = sqrt(d);
    }
    return best;
}

// The farthest used input vertex from the level's surface
static double Deviation(const Build *b, const R3D_LodLevel *l)
{
    double worst = 0;
    for (int i = 0; i < b->n; i++) {
        const float *p = &b->p[b->i[i]*3];
        double best = 1e300;
        for (int t = 0; t < l->indexCount && best > 1e-6; t += 3) {
            double d = PointTriangle(p, &b->p[l->indices[t]*3], &b->p[l->indices[t + 1]*3], &b->p[l->indices[t + 2]*3]);
            if (d < best) best = d;
        }
        if (best > worst) worst = best;
    }
    return worst;
}

// Builds the levels and checks what holds for every mesh; measure: compare the error with the deviation
static int Check(const char *name, const Build *b, const R3D_LodOptions *opt, R3D_LodLevel *out, bool measure)
{
    R3D_LodMesh m = Mesh(b);
    int n = R3D_BuildLodLevels(&m, opt, out, R3D_LOD_MAX_LEVELS);
    CHECK(n >= 0, "%s: R3D_BuildLodLevels returned %d", name, n);
    int previous = b->n;
    float error = 0;
    printf("%s: %d triangles ->", name, b->n/3);
    for (int i = 0; i < n; i++) {
        const R3D_LodLevel *l = &out[i];
        CHECK(l->indexCount > 0 && l->indexCount%3 == 0, "%s level %d: %d indices", name, i, l->indexCount);
        CHECK(l->indexCount <= previous*0.8 + 0.5, "%s level %d cuts less than 20 %%", name, i);
        CHECK(l->error >= error, "%s level %d: the error shrinks", name, i);
        previous = l->indexCount;
        error = l->error;
        for (int t = 0; t < l->indexCount; t += 3) {
            const unsigned *x = &l->indices[t];
            bool inRange = x[0] < (unsigned)b->v && x[1] < (unsigned)b->v && x[2] < (unsigned)b->v;
            CHECK(inRange, "%s level %d: index out of range", name, i);
            if (!inRange) continue;
            float *p = &b->p[x[0]*3], *q = &b->p[x[1]*3], *r = &b->p[x[2]*3];
            double u[3], v[3];
            for (int k = 0; k < 3; k++) { u[k] = q[k] - p[k]; v[k] = r[k] - p[k]; }
            double cx = u[1]*v[2] - u[2]*v[1], cy = u[2]*v[0] - u[0]*v[2], cz = u[0]*v[1] - u[1]*v[0];
            CHECK(cx*cx + cy*cy + cz*cz > 1e-20, "%s level %d: degenerate triangle", name, i);
        }
        printf("  %d (error %.4g", l->indexCount/3, l->error);
        if (measure) {
            double dev = Deviation(b, l);
            printf(", measured %.4g", dev);
            CHECK(dev <= l->error*2 + 1e-5, "%s level %d: measured %g, reported %g", name, i, dev, l->error);
        }
        printf(")");
    }
    printf("\n");
    R3D_LodLevel again[R3D_LOD_MAX_LEVELS];
    int n2 = R3D_BuildLodLevels(&m, opt, again, R3D_LOD_MAX_LEVELS);
    CHECK(n2 == n, "%s: not deterministic (%d, %d levels)", name, n, n2);
    for (int i = 0; i < n && i < n2; i++)
        CHECK(again[i].indexCount == out[i].indexCount && again[i].error == out[i].error &&
              !memcmp(again[i].indices, out[i].indices, (size_t)out[i].indexCount*sizeof(unsigned)),
              "%s level %d: not deterministic", name, i);
    R3D_FreeLodLevels(again, n2 > 0 ? n2 : 0);
    return n;
}

static float *Normals(Build *b)
{
    b->nrm = calloc((size_t)b->v*3, sizeof(float));
    if (!b->nrm) exit(2);
    return b->nrm;
}

// Of the level's area that faces up (within 25 degrees), the share whose corner normals do too (5 degrees)
static double FlatShare(const Build *b, const R3D_LodLevel *l)
{
    double all = 0, flat = 0;
    for (int t = 0; t < l->indexCount; t += 3) {
        const unsigned *x = &l->indices[t];
        const float *p = &b->p[x[0]*3], *q = &b->p[x[1]*3], *r = &b->p[x[2]*3];
        double u[3], v[3];
        for (int k = 0; k < 3; k++) { u[k] = q[k] - p[k]; v[k] = r[k] - p[k]; }
        double cx = u[1]*v[2] - u[2]*v[1], cy = u[2]*v[0] - u[0]*v[2], cz = u[0]*v[1] - u[1]*v[0];
        double area = sqrt(cx*cx + cy*cy + cz*cz);
        if (cy < 0.9*area) continue;
        all += area;
        if (b->nrm[x[0]*3 + 1] > 0.996f && b->nrm[x[1]*3 + 1] > 0.996f && b->nrm[x[2]*3 + 1] > 0.996f) flat += area;
    }
    return all > 0 ? flat/all : 0;
}

static double Area(const Build *b, const unsigned *indices, int count)
{
    double all = 0;
    for (int t = 0; t < count; t += 3) {
        const float *p = &b->p[indices[t]*3], *q = &b->p[indices[t + 1]*3], *r = &b->p[indices[t + 2]*3];
        double u[3], v[3];
        for (int k = 0; k < 3; k++) { u[k] = q[k] - p[k]; v[k] = r[k] - p[k]; }
        double cx = u[1]*v[2] - u[2]*v[1], cy = u[2]*v[0] - u[0]*v[2], cz = u[0]*v[1] - u[1]*v[0];
        all += 0.5*sqrt(cx*cx + cy*cy + cz*cz);
    }
    return all;
}

int main(void)
{
    R3D_LodLevel out[R3D_LOD_MAX_LEVELS];
    Build b = { 0 };

    Sphere(&b, 64, 48);
    int n = Check("sphere", &b, NULL, out, true);
    CHECK(n == 4, "sphere: %d levels", n);
    R3D_FreeLodLevels(out, n);
    FreeBuild(&b);

    Grid(&b, 40, 40, 0, 1, 0, 1);
    n = Check("flat grid", &b, NULL, out, true);
    CHECK(n > 0 && out[n - 1].indexCount/3 <= 160 && out[n - 1].error < 1e-5f, "flat grid: %d levels", n);
    R3D_FreeLodLevels(out, n);
    R3D_LodOptions few = { .ratios = { 0.0001f }, .ratioCount = 1 };
    n = Check("flat grid to the end", &b, &few, out, true);
    CHECK(n == 1 && out[0].indexCount/3 <= 4 && out[0].error < 1e-5f, "flat grid: not down to the corners");
    R3D_FreeLodLevels(out, n);
    FreeBuild(&b);

    // two grids side by side sharing the line x = 1 in position only: uv jumps there
    Grid(&b, 20, 20, 0, 1, 0, 1);
    Grid(&b, 20, 20, 1, 2, 5, 6);
    n = Check("uv seam", &b, &few, out, true);
    CHECK(n == 1 && out[0].indexCount/3 <= 8 && out[0].error < 1e-5f, "uv seam: %d triangles", n ? out[0].indexCount/3 : -1);
    for (int t = 0; n == 1 && t < out[0].indexCount; t += 3) {
        int right = 0;
        for (int k = 0; k < 3; k++) right += b.uv[out[0].indices[t + k]*2] >= 5;
        CHECK(right == 0 || right == 3, "uv seam: a triangle crosses the seam");
    }
    R3D_FreeLodLevels(out, n);
    FreeBuild(&b);

    // a cube, flat faces with their own uvs: nothing to gain, nothing damaged
    static const int face[6][4] = { {0,2,3,1}, {4,5,7,6}, {0,1,5,4}, {2,6,7,3}, {0,4,6,2}, {1,3,7,5} };
    for (int f = 0; f < 6; f++) {
        uint32_t v[4];
        for (int k = 0; k < 4; k++) {
            int c = face[f][k];
            v[k] = Vertex(&b, (float)(c & 1), (float)(c >> 1 & 1), (float)(c >> 2), (float)(k == 1 || k == 2), (float)(k >= 2));
        }
        Triangle(&b, v[0], v[1], v[2]);
        Triangle(&b, v[0], v[2], v[3]);
    }
    R3D_LodOptions all = { .minTriangles = 1 };
    n = Check("cube", &b, &all, out, true);
    CHECK(n == 0, "cube: %d levels", n);
    R3D_FreeLodLevels(out, n);
    R3D_LodMesh bare = Mesh(&b);
    bare.uvs = NULL;
    n = R3D_BuildLodLevels(&bare, &all, out, R3D_LOD_MAX_LEVELS);
    CHECK(n == 0, "smooth cube: %d levels", n);
    R3D_FreeLodLevels(out, n > 0 ? n : 0);
    FreeBuild(&b);

    // 400 small separate quads
    for (int z = 0; z < 20; z++)
        for (int x = 0; x < 20; x++) {
            uint32_t a = Vertex(&b, (float)x, 0, (float)z, 0, 0), c = Vertex(&b, (float)x, 0, z + 0.2f, 0, 1);
            uint32_t d = Vertex(&b, x + 0.2f, 0, z + 0.2f, 1, 1), e = Vertex(&b, x + 0.2f, 0, (float)z, 1, 0);
            Triangle(&b, a, c, d);
            Triangle(&b, a, d, e);
        }
    n = Check("small quads", &b, NULL, out, false);
    CHECK(n >= 2, "small quads: %d levels", n);
    for (int i = 0; i < n; i++) CHECK(out[i].error < 0.3f, "small quads: error %g is above a quad's size", out[i].error);
    if (n >= 2) CHECK(out[0].indexCount/3 >= 350, "small quads: level 0 lost too much (%d)", out[0].indexCount/3);
    R3D_FreeLodLevels(out, n);
    FreeBuild(&b);

    // 300 blades of grass, 0.3 high and 8 mm wide at most: far away a blade is thinner than a pixel, so what it
    // covers counts. A level that covers a tenth more or less must say so in its error
    for (int g = 0; g < 300; g++) {
        uint32_t first = (uint32_t)b.v;
        for (int k = 0; k <= 6; k++) {
            float t = k/6.0f, half = 0.004f*(1 - t*t), x = (float)(g%20), z = (float)(g/20) + 0.1f*t*t;
            Vertex(&b, x - half, 0.3f*t, z, 0, t);
            if (k < 6) Vertex(&b, x + half, 0.3f*t, z, 1, t);
        }
        for (uint32_t k = 0; k < 5; k++) {
            Triangle(&b, first + k*2, first + k*2 + 1, first + k*2 + 2);
            Triangle(&b, first + k*2 + 1, first + k*2 + 3, first + k*2 + 2);
        }
        Triangle(&b, first + 10, first + 11, first + 12);
    }
    double full = Area(&b, b.i, b.n);
    n = Check("grass", &b, NULL, out, false);
    CHECK(n > 0, "grass: no levels");
    for (int i = 0; i < n; i++) {
        double part = Area(&b, out[i].indices, out[i].indexCount)/full;
        CHECK(fabs(part - 1) < 0.1 || out[i].error > 0.02f, "grass level %d: covers %.0f %%, error %g", i, part*100,
              out[i].error);
    }
    R3D_FreeLodLevels(out, n);
    FreeBuild(&b);

    // the sphere with smooth normals: they follow the surface, so the levels stay as useful as without
    Sphere(&b, 64, 48);
    memcpy(Normals(&b), b.p, (size_t)b.v*3*sizeof(float));
    n = Check("smooth sphere", &b, NULL, out, true);
    CHECK(n >= 3 && out[1].error < 0.05f, "smooth sphere: %d levels, level 2 error %g", n, n > 1 ? out[1].error : -1);
    R3D_FreeLodLevels(out, n);
    FreeBuild(&b);

    // a flat slab with a rounded rim, smooth normals: folding the rim onto the top's border moves the surface
    // by millimetres, but would shade the whole top round. The top stays flat, or the error says so
    enum { RINGS = 6, AROUND = 64 };
    for (int k = 0; k <= RINGS; k++)
        for (int i = 0; i < AROUND; i++) {
            double ph = 2*3.14159265358979*i/AROUND, th = 0.5*3.14159265358979*k/RINGS;
            double rad = 1 + 0.02*sin(th);
            Vertex(&b, (float)(rad*cos(ph)), (float)(0.02*(cos(th) - 1)), (float)(rad*sin(ph)), 0, 0);
        }
    uint32_t centre = Vertex(&b, 0, 0, 0, 0, 0);
    float *nrm = Normals(&b);
    nrm[centre*3 + 1] = 1;
    for (int k = 0; k <= RINGS; k++)
        for (int i = 0; i < AROUND; i++) {
            double ph = 2*3.14159265358979*i/AROUND, th = 0.5*3.14159265358979*k/RINGS;
            float *o = &nrm[(k*AROUND + i)*3];
            o[0] = (float)(sin(th)*cos(ph)); o[1] = (float)cos(th); o[2] = (float)(sin(th)*sin(ph));
        }
    for (int i = 0; i < AROUND; i++) {
        uint32_t j = (uint32_t)(i + 1)%AROUND;
        Triangle(&b, centre, j, (uint32_t)i);
        for (uint32_t k = 0; k < RINGS; k++) {
            Triangle(&b, k*AROUND + (uint32_t)i, k*AROUND + j, (k + 1)*AROUND + (uint32_t)i);
            Triangle(&b, k*AROUND + j, (k + 1)*AROUND + j, (k + 1)*AROUND + (uint32_t)i);
        }
    }
    n = Check("rounded rim", &b, NULL, out, true);
    CHECK(n > 0, "rounded rim: no levels");
    for (int i = 0; i < n; i++) {
        double flat = FlatShare(&b, &out[i]);
        CHECK(flat > 0.85 || out[i].error > 0.05f, "rounded rim level %d: %.0f %% of the top is flat, error %g",
              i, flat*100, out[i].error);
    }
    R3D_FreeLodLevels(out, n);
    FreeBuild(&b);

    // flat, with a texture stretched unevenly: the surface doesn't move, the texture on it does
    Grid(&b, 40, 40, 0, 1, 0, 1);
    for (int i = 0; i < b.v; i++) b.uv[i*2] = b.uv[i*2]*b.uv[i*2];
    R3D_LodOptions one = { .ratios = { 0.02f }, .ratioCount = 1 };
    n = Check("stretched uv", &b, &one, out, true);
    CHECK(n == 0 || out[0].error > 0.001f, "stretched uv: the shift isn't in the error (%g)", n ? out[0].error : -1);
    R3D_FreeLodLevels(out, n);
    FreeBuild(&b);

    // degenerate triangles only
    for (int i = 0; i < 200; i++) {
        uint32_t a = Vertex(&b, (float)i, 0, 0, 0, 0), c = Vertex(&b, i + 1.0f, 0, 0, 1, 0);
        Triangle(&b, a, c, c);
        Triangle(&b, a, a, a);
    }
    n = Check("degenerate", &b, NULL, out, false);
    CHECK(n == 0, "degenerate: %d levels", n);
    FreeBuild(&b);

    R3D_LodMesh empty = { 0 };
    CHECK(R3D_BuildLodLevels(&empty, NULL, out, R3D_LOD_MAX_LEVELS) == 0, "empty input");
    Grid(&b, 10, 10, 0, 1, 0, 1);
    b.i[7] = (uint32_t)b.v;
    R3D_LodMesh bad = Mesh(&b);
    CHECK(R3D_BuildLodLevels(&bad, NULL, out, R3D_LOD_MAX_LEVELS) == R3D_LOD_ERR_INPUT, "out-of-range index not refused");
    b.i[7] = 0;
    b.p[4] = NAN;
    CHECK(R3D_BuildLodLevels(&bad, NULL, out, R3D_LOD_MAX_LEVELS) == R3D_LOD_ERR_INPUT, "NaN position not refused");
    bad.indexCount = 4;
    CHECK(R3D_BuildLodLevels(&bad, NULL, out, R3D_LOD_MAX_LEVELS) == R3D_LOD_ERR_INPUT, "count not a multiple of 3");
    FreeBuild(&b);

    CHECK(fabsf(R3D_GetLodSwitchDistance(0.1f, 1, 1080, 60) - 93.53f) < 0.1f, "switch distance");

    printf(failures ? "lod: %d FAILED\n" : "lod: all passed\n", failures);
    return failures ? 1 : 0;
}
