// `./build.sh test occlusion`: the cover test (submodules/mr3d/src/r3d_occlusion.c) on made-up boxes: hidden, one pixel
// visible, a gap between two walls, the near plane, the camera in a box, an orthographic camera, a turned one; then
// random scenes, where every "hidden" is checked with exact rays. Runs under ASan + UBSan.
// Reference: submodules/mr3d/docs/occlusion.md
#include <r3d/r3d_occlusion.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { float min[3], max[3]; } Box;

static int fails;

static void Expect(const char *what, bool ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

// A camera at x y z that looks along yaw and pitch and leans by roll (radians)
static R3D_OcclusionView View(double x, double y, double z, double yaw, double pitch, double roll, bool ortho)
{
    R3D_OcclusionView v = { .eye = { x, y, z }, .halfWidth = 1.2, .halfHeight = 0.7, .nearPlane = 0.05, .farPlane = 1000.0 };
    double f[3] = { cos(pitch) * sin(yaw), sin(pitch), cos(pitch) * cos(yaw) };
    double r[3] = { -cos(yaw), 0.0, sin(yaw) };
    double u[3] = { r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0] };
    for (int a = 0; a < 3; a++) {
        v.forward[a] = f[a];
        v.right[a] = cos(roll) * r[a] + sin(roll) * u[a];
        v.up[a] = cos(roll) * u[a] - sin(roll) * r[a];
    }
    if (ortho) {
        v.orthographic = true;
        v.halfWidth = 12.0;
        v.halfHeight = 7.0;
    }
    return v;
}

// Is `target` hidden behind the walls?
static bool Hidden(R3D_OcclusionView v, const Box *walls, int count, Box target)
{
    R3D_OcclusionBuffer b = { 0 };
    if (!R3D_BeginOcclusion(&b, 256, 128, &v)) return false;
    for (int i = 0; i < count; i++) R3D_AddOcclusionBox(&b, walls[i].min, walls[i].max, R3D_OCCLUSION_ALL_FACES);
    bool hidden = R3D_IsOcclusionHidden(&b, target.min, target.max);
    R3D_FinishOcclusion(&b);
    if (R3D_IsOcclusionHidden(&b, target.min, target.max) != hidden) Expect("the same answer after R3D_FinishOcclusion", false);
    R3D_FreeOcclusion(&b);
    return hidden;
}

// Where the ray o + t d enters the box and leaves it; false: it misses
static bool Ray(const double o[3], const double d[3], Box box, double *in, double *out)
{
    *in = -INFINITY;
    *out = INFINITY;
    for (int a = 0; a < 3; a++) {
        if (d[a] == 0.0) {
            if (o[a] < box.min[a] || o[a] > box.max[a]) return false;
            continue;
        }
        double s = (box.min[a] - o[a]) / d[a], e = (box.max[a] - o[a]) / d[a];
        *in = fmax(*in, fmin(s, e));
        *out = fmin(*out, fmax(s, e));
    }
    return *in <= *out;
}

static double Random(double lo, double hi) { return lo + (hi - lo) * (rand() / (double)RAND_MAX); }

static Box RandomBox(double spread, double size)
{
    Box b;
    for (int a = 0; a < 3; a++) {
        double at = Random(-spread, spread), half = Random(0.02, size);
        b.min[a] = (float)(at - half);
        b.max[a] = (float)(at + half);
    }
    return b;
}

// Random walls and targets: a point of a target that a ray reaches before any wall proves it visible
static void RandomScenes(bool ortho)
{
    int hidden = 0, wrong = 0;
    for (int scene = 0; scene < 300; scene++) {
        R3D_OcclusionView v = View(Random(-5, 5), Random(-5, 5), Random(-5, 5), Random(-3, 3), Random(-1.5, 1.5), Random(-3, 3), ortho);
        Box walls[12];
        int count = 1 + rand() % 12;
        R3D_OcclusionBuffer b = { 0 };
        if (!R3D_BeginOcclusion(&b, 64, 32, &v)) { Expect("memory", false); return; }
        for (int i = 0; i < count; i++) {
            walls[i] = RandomBox(12.0, 8.0);
            R3D_AddOcclusionBox(&b, walls[i].min, walls[i].max, R3D_OCCLUSION_ALL_FACES);
        }
        if (scene & 1) R3D_FinishOcclusion(&b);
        for (int k = 0; k < 60; k++) {
            Box target = RandomBox(ortho ? 14.0 : 40.0, ortho ? 1.0 : 3.0);
            if (!R3D_IsOcclusionHidden(&b, target.min, target.max)) continue;
            hidden++;
            for (int i = 0; i < 4000; i++) {
                double px = Random(-1, 1) * v.halfWidth, py = Random(-1, 1) * v.halfHeight, o[3], d[3], in, out, wallIn, wallOut;
                for (int a = 0; a < 3; a++) {
                    double side = px * v.right[a] + py * v.up[a];
                    o[a] = v.eye[a] + (ortho ? side : 0.0);
                    d[a] = v.forward[a] + (ortho ? 0.0 : side);
                }
                if (!Ray(o, d, target, &in, &out) || out < v.nearPlane) continue;
                bool covered = false;
                // (a wall shows its front only: from inside it, or cut by the near plane, it covers nothing)
                for (int w = 0; w < count && !covered; w++)
                    covered = Ray(o, d, walls[w], &wallIn, &wallOut) && wallIn >= v.nearPlane && wallIn < in;
                if (!covered) { wrong++; break; }
            }
        }
        R3D_FreeOcclusion(&b);
    }
    printf("     %s: %d hidden, %d of them wrong\n", ortho ? "orthographic" : "perspective", hidden, wrong);
    Expect("random scenes: enough hidden to mean something", hidden > 200);
    Expect("random scenes: no hidden box can be seen", wrong == 0);
}

int main(void)
{
    // The camera at the origin looks along +z; a wall 10 m away, 20 x 10 m
    R3D_OcclusionView v = View(0, 0, 0, 0, 0, 0, false);
    Box wall = { { -10, -5, 10 }, { 10, 5, 11 } };
    Box behind = { { -2, -2, 20 }, { 2, 2, 24 } };
    Expect("nothing covers: visible", !Hidden(v, NULL, 0, behind));
    Expect("completely behind a wall: hidden", Hidden(v, &wall, 1, behind));
    Expect("in front of the wall: visible", !Hidden(v, &wall, 1, (Box){ { -2, -2, 5 }, { 2, 2, 6 } }));
    Expect("reaches through the wall: visible", !Hidden(v, &wall, 1, (Box){ { -2, -2, 9 }, { 2, 2, 24 } }));
    Expect("a wall doesn't hide itself", !Hidden(v, &wall, 1, wall));
    Expect("a face on the wall's own: visible", !Hidden(v, &wall, 1, (Box){ { -2, -2, 10 }, { 2, 2, 10.5f } }));
    Expect("a hair behind the wall's face: visible", !Hidden(v, &wall, 1, (Box){ { -2, -2, 10.0005f }, { 2, 2, 10.5f } }));

    // Its top at 20 m: seen over the wall from y > 10
    Expect("just under the wall's edge: hidden", Hidden(v, &wall, 1, (Box){ { -2, -2, 20 }, { 2, 9.7f, 24 } }));
    Expect("one pixel over the edge: visible", !Hidden(v, &wall, 1, (Box){ { -2, -2, 20 }, { 2, 10.1f, 24 } }));
    Expect("past the wall's end: visible", !Hidden(v, &wall, 1, (Box){ { 18, -2, 20 }, { 21, 2, 24 } }));

    // Two walls side by side, with a gap of 5 cm in front of the target; then a third one behind the gap
    Box halves[3] = { { { -10, -5, 10 }, { -0.025f, 5, 11 } }, { { 0.025f, -5, 10 }, { 10, 5, 11 } }, { { -1, -5, 12 }, { 1, 5, 13 } } };
    Expect("a gap between two walls: visible", !Hidden(v, halves, 2, behind));
    Expect("the gap closed by a wall behind it: hidden", Hidden(v, halves, 3, behind));
    Expect("beside the gap: hidden", Hidden(v, halves, 2, (Box){ { 1, -2, 20 }, { 3, 2, 24 } }));
    // Several walls add up over a wide target
    Box wide = { { -15, -2, 20 }, { 15, 2, 24 } };
    Expect("wide, behind three walls together: hidden", Hidden(v, halves, 3, wide));
    Expect("wide, one of them missing: visible", !Hidden(v, halves, 1, wide));

    // Sides that aren't drawn cover nothing. From above, a slab shows its front and its top
    R3D_OcclusionView down = View(0, 12, 0, 0, -0.5, 0, false);
    Box slab = { { -10, 0, 10 }, { 10, 4, 20 } };
    Box under = { { -2, 0.5f, 21 }, { 2, 1, 22 } };
    R3D_OcclusionBuffer b = { 0 };
    for (int k = 0; k < 3; k++) {
        // (all faces; without the top; without the front, which covers nothing of `under` anyway)
        unsigned faces = k == 0 ? R3D_OCCLUSION_ALL_FACES : k == 1 ? R3D_OCCLUSION_ALL_FACES & ~(1u << 2) : R3D_OCCLUSION_ALL_FACES & ~(1u << 5);
        bool ok = R3D_BeginOcclusion(&b, 256, 128, &down) && R3D_AddOcclusionBox(&b, slab.min, slab.max, faces);
        bool hidden = ok && R3D_IsOcclusionHidden(&b, under.min, under.max);
        Expect(k == 0 ? "behind a slab's top: hidden" : k == 1 ? "its top isn't drawn: visible" : "only its front isn't drawn: hidden",
               ok && hidden == (k != 1));
    }
    R3D_FreeOcclusion(&b);

    // The near plane and the camera
    Expect("bounds around the camera: visible", !Hidden(v, &wall, 1, (Box){ { -50, -50, -50 }, { 50, 50, 50 } }));
    Expect("bounds that cross the near plane: visible", !Hidden(v, &wall, 1, (Box){ { 1, -2, -1 }, { 2, 2, 24 } }));
    Expect("behind the camera: not hidden (out of the picture)", !Hidden(v, &wall, 1, (Box){ { -2, -2, -24 }, { 2, 2, -20 } }));
    Expect("beside the picture: not hidden", !Hidden(v, &wall, 1, (Box){ { 90, -2, 20 }, { 95, 2, 24 } }));
    Box around = { { -1, -1, -1 }, { 1, 1, 1 } };
    Expect("the camera in a box: it covers nothing", !Hidden(v, &around, 1, behind));
    Box touching = { { -1, -1, 0.04f }, { 1, 1, 1 } };
    Expect("a wall before the near plane covers nothing", !Hidden(v, &touching, 1, behind));
    // A long wall beside the camera reaches behind it and still covers what is ahead
    Box corridor = { { 1, -5, -30 }, { 2, 5, 60 } };
    Expect("a wall alongside covers what is behind it", Hidden(v, &corridor, 1, (Box){ { 8, -1, 20 }, { 12, 1, 24 } }));
    Expect("a wall alongside doesn't cover the way ahead", !Hidden(v, &corridor, 1, (Box){ { -1, -1, 20 }, { 0.5f, 1, 24 } }));

    // Orthographic: the picture is 24 x 14 m, so what stands beside the wall's edge shows at any distance
    R3D_OcclusionView o = View(0, 0, 0, 0, 0, 0, true);
    Expect("orthographic, behind the wall: hidden", Hidden(o, &wall, 1, (Box){ { -9, -4, 20 }, { 9, 4, 24 } }));
    Expect("orthographic, over its edge: visible", !Hidden(o, &wall, 1, (Box){ { -9, -4, 20 }, { 9, 5.5f, 24 } }));
    Expect("orthographic, before the wall: visible", !Hidden(o, &wall, 1, (Box){ { -9, -4, 5 }, { 9, 4, 6 } }));
    Expect("orthographic, a wall cut by the near plane covers nothing",
           !Hidden(o, &(Box){ { -10, -5, -1 }, { 10, 5, 11 } }, 1, behind));

    // Straight down (no yaw to speak of) and leaning
    Expect("looking straight down: hidden under a floor",
           Hidden(View(0, 0, 0, 0, -1.5707963, 0, false), &(Box){ { -10, -11, -10 }, { 10, -10, 10 } }, 1, (Box){ { -2, -24, -2 }, { 2, -20, 2 } }));
    Expect("a leaning camera: hidden", Hidden(View(0, 0, 0, 0, 0, 0.6, false), &wall, 1, behind));

    srand(1);
    RandomScenes(false);
    RandomScenes(true);
    printf(fails ? "occlusion_test: %d FAILED\n" : "occlusion_test: OK\n", fails);
    return fails != 0;
}
