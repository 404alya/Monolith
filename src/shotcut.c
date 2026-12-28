// --plan, --section: a straight view of the map cut open at a plane, in flat colours.
// Reference: docs/code/shotcut.md

#include "shotcut.h"
#include "designer.h"
#include "shotcheck.h"
#include "shotrun.h"
#include "workers.h"
#include <math.h>

#define SPAN        24.0f       // m a cut without an area shows from top to bottom
#define BELOW       0.0005f     // m behind the plane the cut really is: a face exactly in it is cut away
#define SETTLE      4           // frames that bring the meshes there into memory, at least
#define SETTLE_MOST 64
#define FINE_BOX    0.18f       // m: the smallest mesh level leaves out boxes smaller than this
#define JUMP        0.03f       // m of depth between two pixels that make a line, plus 3 pixels' width

static const Color CUT_COLOR = { 178, 58, 48, 255 };        // what is cut through
static const Color NOTHING_COLOR = { 46, 50, 72, 255 };      // no object behind the plane

// OpenGL's own (rlgl has no call for it)
extern void glEnable(unsigned int cap);
extern void glDisable(unsigned int cap);
#define CUT_GL_DEPTH_CLAMP 0x864F

// The cut's frame in the world: what is right, up and into the picture
typedef struct { Vector3 right, up, in, middle; float width, height; } CutFrame;

static CutFrame FrameOf(const ShotCut *c)
{
    const float a = 0.5f * (c->area[0] + c->area[2]), b = 0.5f * (c->area[1] + c->area[3]);
    CutFrame f = { .width = c->area[2] - c->area[0], .height = c->area[3] - c->area[1] };
    if (c->axis == 'y') {
        f.right = (Vector3){ 1, 0, 0 };
        f.up = (Vector3){ 0, 0, -1 };
        f.middle = (Vector3){ a, c->at, b };
    } else if (c->axis == 'x') {
        f.right = (Vector3){ 0, 0, 1 };
        f.up = (Vector3){ 0, 1, 0 };
        f.middle = (Vector3){ c->at, b, a };
    } else {
        f.right = (Vector3){ 1, 0, 0 };
        f.up = (Vector3){ 0, 1, 0 };
        f.middle = (Vector3){ a, b, c->at };
    }
    f.in = Vector3CrossProduct(f.up, f.right);
    f.middle = Vector3Add(f.middle, Vector3Scale(f.in, BELOW));
    return f;
}

ShotCut ShotCutFit(ShotCut c, bool hasArea, Vector3 middle, int width, int height)
{
    const float shape = (float)width / (float)height;
    if (!hasArea) {
        float a = c.axis == 'x' ? middle.z : middle.x, b = c.axis == 'y' ? middle.z : middle.y;
        // (round numbers: the printed line is the same view)
        a = roundf(a);
        b = roundf(b);
        c.area[0] = a - 0.5f * SPAN * shape;
        c.area[1] = b - 0.5f * SPAN;
        c.area[2] = a + 0.5f * SPAN * shape;
        c.area[3] = b + 0.5f * SPAN;
    }
    float w = c.area[2] - c.area[0], h = c.area[3] - c.area[1];
    if (w < h * shape * 0.9999f) {
        float more = 0.5f * (h * shape - w);
        c.area[0] -= more;
        c.area[2] += more;
    } else if (h < w / shape * 0.9999f) {
        float more = 0.5f * (w / shape - h);
        c.area[1] -= more;
        c.area[3] += more;
    }
    return c;
}

float ShotCutMetresPerPixel(const ShotCut *c, int width)
{
    return (c->area[2] - c->area[0]) / (float)width;
}

// #region What is cut through

// An object the plane goes through, with the pixels its bounds cover
typedef struct { MS_ObjRef obj; int x0, x1, y0, y1; } CutObject;

typedef struct {
    CutFrame f;
    const CutObject *objects;
    int count;
    ShotIds *px;
} CutJob;

static Vector3 PixelPoint(const CutFrame *f, const ShotIds *px, int x, int y)
{
    float u = (((float)x + 0.5f) / (float)px->width - 0.5f) * f->width, v = (0.5f - ((float)y + 0.5f) / (float)px->height) * f->height;
    return Vector3Add(f->middle, Vector3Add(Vector3Scale(f->right, u), Vector3Scale(f->up, v)));
}

static bool InTurned(const MS_TurnedBox *t, Vector3 p)
{
    Vector3 d = Vector3Subtract(p, t->center);
    return fabsf(Vector3DotProduct(d, t->axis[0])) < 0.5f * t->size.x && fabsf(Vector3DotProduct(d, t->axis[1])) < 0.5f * t->size.y &&
           fabsf(Vector3DotProduct(d, t->axis[2])) < 0.5f * t->size.z;
}

// How many of the model's triangles the ray meets
static int Crossings(int model, Vector3 p, Vector3 dir)
{
    int n = 0;
    MS_Hit h;
    while (n < 256 && MS_RaycastModel(scene, model, p, dir, 0.0f, &h)) {
        n++;
        p = Vector3Add(h.point, Vector3Scale(dir, 1e-4f));
    }
    return n;
}

// Whether p is inside the object. A shape is convex: inside when both rays through p that come from
// outside meet it before p. A model: when both rays from p leave it (an odd number of its triangles),
// so a sheet of leaves is no solid
static bool Inside(MS_ObjRef o, Vector3 p, Vector3 in)
{
    if (o.kind == MS_OBJ_BOX) {
        const BoundingBox b = scene->boxes[o.index];
        if (!(p.x > b.min.x && p.x < b.max.x && p.y > b.min.y && p.y < b.max.y && p.z > b.min.z && p.z < b.max.z)) return false;
        const int t = scene->boxTurned ? scene->boxTurned[o.index] : -1;
        return t < 0 || InTurned(&scene->turnedBoxes[t], p);
    }
    const Vector3 out = Vector3Negate(in);
    if (o.kind == MS_OBJ_MODEL) return Crossings(o.index, p, in) % 2 == 1 && Crossings(o.index, p, out) % 2 == 1;
    BoundingBox b = scene->shapes[o.index].box;
    float far = Vector3Distance(b.min, b.max) + 1.0f;
    MS_Hit h;
    return MS_RaycastShape(scene, o.index, Vector3Add(p, Vector3Scale(out, far)), in, far, &h) &&
           MS_RaycastShape(scene, o.index, Vector3Add(p, Vector3Scale(in, far)), out, far, &h);
}

static void CutRow(void *ctx, int y)
{
    const CutJob *j = ctx;
    ShotIds *px = j->px;
    const size_t row = (size_t)y * (size_t)px->width;
    for (int k = 0; k < j->count; k++) {
        const CutObject *c = &j->objects[k];
        if (y < c->y0 || y > c->y1) continue;
        for (int x = c->x0; x <= c->x1; x++) {
            if (px->cut[row + (size_t)x] || !Inside(c->obj, PixelPoint(&j->f, px, x, y), j->f.in)) continue;
            px->cut[row + (size_t)x] = 1;
            px->obj[row + (size_t)x] = c->obj;
        }
    }
    for (int x = 0; x < px->width; x++) {
        if (px->cut[row + (size_t)x]) continue;
        DesignerHit h = DesignerPick(PixelPoint(&j->f, px, x, y), j->f.in);
        px->obj[row + (size_t)x] = h.obj;
        px->depth[row + (size_t)x] = h.dist;
    }
}

// Glass and water stay open: one looks through them
static bool SeeThrough(int material)
{
    return material >= 0 && material < scene->materialCount &&
           scene->materials[material].material.transparencyMode != R3D_TRANSPARENCY_OPAQUE;
}

unsigned char ShotCutIds(const ShotCut *cut, int width, int height, ShotIds *px)
{
    if (ShotIdsMake(px, width, height) != 0) return 1;
    CutJob j = { .f = FrameOf(cut), .px = px };
    const Vector3 mid = j.f.middle;
    CutObject *objects = NULL;
    int count = 0, cap = 0;
    for (int e = 0; e < scene->entityCount; e++) {
        MS_ObjRef o = scene->entityObjects[e];
        if (o.kind != MS_OBJ_BOX && o.kind != MS_OBJ_MODEL && o.kind != MS_OBJ_SHAPE) continue;
        BoundingBox b = MS_ObjectBounds(scene, o);
        // Its bounds from the middle of the picture: right, up and in, in metres
        Vector3 c = Vector3Subtract(Vector3Scale(Vector3Add(b.min, b.max), 0.5f), mid), h = Vector3Scale(Vector3Subtract(b.max, b.min), 0.5f);
        float in = Vector3DotProduct(c, j.f.in), hin = fabsf(Vector3DotProduct(h, j.f.in));
        if (fabsf(in) >= hin) continue;
        float u = Vector3DotProduct(c, j.f.right), hu = fabsf(Vector3DotProduct(h, j.f.right));
        float v = Vector3DotProduct(c, j.f.up), hv = fabsf(Vector3DotProduct(h, j.f.up));
        CutObject one = {
            .obj = o,
            // (both ends clamped as floats: an object far off the picture fits no int; x0 > x1 says it is outside)
            .x0 = (int)fminf((float)width, fmaxf(0.0f, floorf(((u - hu) / j.f.width + 0.5f) * (float)width))),
            .x1 = (int)fmaxf(-1.0f, fminf((float)width - 1.0f, ceilf(((u + hu) / j.f.width + 0.5f) * (float)width))),
            .y0 = (int)fminf((float)height, fmaxf(0.0f, floorf((0.5f - (v + hv) / j.f.height) * (float)height))),
            .y1 = (int)fmaxf(-1.0f, fminf((float)height - 1.0f, ceilf((0.5f - (v - hv) / j.f.height) * (float)height))),
        };
        if (one.x0 > one.x1 || one.y0 > one.y1 || !MS_EntityPresent(scene, e) || SeeThrough(MS_ObjectRef(scene, o)->material)) continue;
        CutObject *slot = MS_PUSH(objects, count, cap);
        if (!slot) {
            free(objects);
            ShotIdsFree(px);
            MS_SetError("out of memory (what is cut through)");
            return 1;
        }
        *slot = one;
    }
    j.objects = objects;
    j.count = count;
    WorkersRun(height, CutRow, &j);
    free(objects);
    return 0;
}

// #endregion

// #region The picture

// The meshes of the area in memory: normal frames from the middle of the cut, which also draw the
// lamps' shadow maps again that need it. Its lens is so narrow that no box larger than a pixel of the
// cut is left out within the area
static void LoadArea(const ShotCut *cut, const CutFrame *f, RenderTexture target, ShotWalkDraw draw, void *user)
{
    const float reach = 0.5f * sqrtf(f->width * f->width + f->height * f->height);
    Camera3D c = { .position = f->middle, .target = Vector3Add(f->middle, f->in), .up = f->up, .projection = CAMERA_PERSPECTIVE };
    c.fovy = fminf(70.0f, 2.0f * atanf(0.5f * f->height / fmaxf(reach, 0.1f)) * RAD2DEG);
    if (ShotCutMetresPerPixel(cut, target.texture.width) > FINE_BOX) c.fovy = 70.0f;
    for (int k = 0; k < SETTLE || (k < SETTLE_MOST && MS_GetStreamStats(scene).pending > 0); k++) {
        MS_StreamSettle(scene);
        draw(c, target, user);
        ShotCheckPoll();
    }
}

// One frame of the bare surface colours through a flat camera at the plane. No lamp and no sun is given
// to the renderer (it can't place a lamp's light on the screen for a flat camera), so nothing it keeps
// about them changes
static void DrawFlat(const CutFrame *f, RenderTexture target)
{
    R3D_Environment *env = R3D_GetEnvironment();
    const R3D_Environment own = *env;
    const R3D_OutputMode ownMode = R3D_GetOutputMode();
    env->ssao.enabled = env->ssil.enabled = env->ssgi.enabled = env->ssr.enabled = false;
    env->volumetricFog.enabled = env->autoExposure.enabled = false;
    env->fog.mode = R3D_FOG_DISABLED;
    env->bloom.mode = R3D_BLOOM_DISABLED;
    env->dof.mode = R3D_DOF_DISABLED;
    R3D_SetOutputMode(R3D_OUTPUT_ALBEDO);

    // The near plane is the cut. The runtime clamps what is in front of it (for the shadows): off here
    const float near = (float)rlGetCullDistanceNear();
    Camera3D c = { .up = f->up, .fovy = f->height, .projection = CAMERA_ORTHOGRAPHIC };
    c.position = Vector3Subtract(f->middle, Vector3Scale(f->in, near));
    c.target = Vector3Add(c.position, f->in);
    MS_FitClipPlanes(scene, c);
    glDisable(CUT_GL_DEPTH_CLAMP);
    R3D_BeginPro((R3D_View){ .camera = R3D_CameraFromRL(c), .target = target });
        MS_DrawGeometry(scene);
    ShotRunHoldClock();
    R3D_End();
    MS_EndFrame(scene);
    glEnable(CUT_GL_DEPTH_CLAMP);

    R3D_SetOutputMode(ownMode);
    *env = own;
}

unsigned char ShotCutPicture(const ShotCut *cut, const ShotIds *ids, RenderTexture target, ShotWalkDraw draw, void *user, Image *out)
{
    const CutFrame f = FrameOf(cut);
    LoadArea(cut, &f, target, draw, user);
    ShotCheckForget();      // (nothing of those frames is in the picture)
    DrawFlat(&f, target);
    ShotCheckPoll();
    if (ShotCheckResult(target.id) != 0) return 1;

    Image img = LoadImageFromTexture(target.texture);
    ImageFlipVertical(&img);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
    if (!img.data || img.width != ids->width || img.height != ids->height) {
        UnloadImage(img);
        MS_SetError("the picture could not be read");
        return 1;
    }
    unsigned char *rgb = img.data;
    const int w = ids->width, h = ids->height;
    const float jump = JUMP + 3.0f * ShotCutMetresPerPixel(cut, w);
    // (the renderer's surface colours are linear: as they are they look far too dark)
    unsigned char screen[256];
    for (int k = 0; k < 256; k++) screen[k] = (unsigned char)lroundf(255.0f * powf((float)k / 255.0f, 1.0f / 2.2f));
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const size_t at = (size_t)y * (size_t)w + (size_t)x;
            unsigned char *p = rgb + 3 * at;
            for (int c = 0; c < 3; c++) p[c] = screen[p[c]];
            if (ids->cut[at]) memcpy(p, &CUT_COLOR, 3);
            else if (ids->obj[at].kind == MS_OBJ_NONE) memcpy(p, &NOTHING_COLOR, 3);
            // A line where the next pixel to the right or below is cut and this one isn't, or lies deeper
            bool line = false;
            for (int k = 0; k < 2 && !line; k++) {
                if (k == 0 ? x + 1 >= w : y + 1 >= h) continue;
                const size_t next = k == 0 ? at + 1 : at + (size_t)w;
                const bool nothing = ids->obj[at].kind == MS_OBJ_NONE, nextNothing = ids->obj[next].kind == MS_OBJ_NONE;
                line = ids->cut[at] != ids->cut[next] || nothing != nextNothing || fabsf(ids->depth[at] - ids->depth[next]) > jump;
            }
            if (line) for (int c = 0; c < 3; c++) p[c] = (unsigned char)(p[c] / 4);
        }
    *out = img;
    return 0;
}

// #endregion
