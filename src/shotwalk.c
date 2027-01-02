// --shot-walk: one load, a camera moving in equal steps, and at every step the picture with
// the mesh levels against the one with every box drawn. A still shot can't show an object that
// comes or goes; the number of changed pixels jumping from one step to the next does.
// Reference: docs/code/shotwalk.md

#include "shotwalk.h"
#include "png.h"
#include "shotsheet.h"
#include "spectator.h"

#define WALK_VISIBLE 8      // a colour channel must differ by more than this to count as visible (of 255)
#define WALK_SETTLE  2      // frames drawn per picture: the last one is read

// One place's comparison
typedef struct {
    int any;                // pixels that differ at all
    int visible;            // ... by more than WALK_VISIBLE
    int blob;               // the largest connected patch of visible ones
} WalkDiff;

void SettleTextures(void)
{
    if (MS_GetRenderSettings(scene).textureStreaming || MS_GetStreamStats(scene).pending > 0) MS_StreamSettle(scene);
}

// The picture at `camera` with the levels at `lodPixels` (MS_RenderSettings.lodPixels; 0: off)
static Image Picture(Camera3D camera, RenderTexture target, float lodPixels, ShotWalkDraw draw, void *user)
{
    MS_RenderSettings rs = MS_GetRenderSettings(scene);
    rs.lodPixels = lodPixels;
    MS_SetRenderSettings(scene, rs);
    for (int i = 0; i < WALK_SETTLE; i++) {
        SettleTextures();
        draw(camera, target, user);
    }
    Image img = LoadImageFromTexture(target.texture);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8);     // drop alpha
    return img;
}

// Compares two pictures of one size. `mask` holds a byte and `stack` an int per pixel
static WalkDiff Compare(const Image *a, const Image *b, unsigned char *mask, int *stack)
{
    const unsigned char *pa = a->data, *pb = b->data;
    int w = a->width, n = a->width * a->height;
    WalkDiff r = { 0 };
    for (int i = 0; i < n; i++) {
        int most = 0;
        for (int c = 0; c < 3; c++) {
            int delta = abs(pa[3 * i + c] - pb[3 * i + c]);
            if (delta > most) most = delta;
        }
        r.any += most > 0;
        mask[i] = most > WALK_VISIBLE;
        r.visible += mask[i];
    }

    // The largest patch: a flood fill from every pixel still marked (each is pushed once)
    for (int i = 0; i < n; i++) {
        if (!mask[i]) continue;
        int top = 0, size = 0;
        stack[top++] = i;
        mask[i] = 0;
        while (top > 0) {
            int at = stack[--top], x = at % w;
            size++;
            const int next[4] = { x > 0 ? at - 1 : -1, x < w - 1 ? at + 1 : -1, at - w, at + w };
            for (int k = 0; k < 4; k++) {
                if (next[k] < 0 || next[k] >= n || !mask[next[k]]) continue;
                mask[next[k]] = 0;
                stack[top++] = next[k];
            }
        }
        if (size > r.blob) r.blob = size;
    }
    return r;
}

unsigned char ShotWalkRun(const ShotWalk *w, Camera3D camera, RenderTexture target, ShotWalkDraw draw, void *user)
{
    const float lodPixels = MS_GetRenderSettings(scene).lodPixels;
    const Vector3 look = Vector3Subtract(camera.target, camera.position);
    size_t pixels = (size_t)target.texture.width * (size_t)target.texture.height;
    unsigned char *mask = malloc(pixels);
    int *stack = malloc(pixels * sizeof(*stack));
    unsigned char status = 0;
    if (!mask || !stack) {
        MS_SetError("out of memory (the walk's pictures)");
        status = 1;
    }

    // jump: the change of `visible` since the step before
    int before = 0, worst = 0, worstStep = 0;
    long long jumps = 0;
    if (status == 0) printf("shot-walk: %d steps of %.3f m, lod pixels %g against 0, %d x %d\n"
                            "step       x       y       z  changed  visible     jump  largest\n",
                            w->steps, Vector3Distance(w->from, w->to) / (float)w->steps, lodPixels,
                            target.texture.width, target.texture.height);
    for (int i = 0; status == 0 && i <= w->steps; i++) {
        camera.position = Vector3Lerp(w->from, w->to, (float)i / (float)w->steps);
        camera.target = Vector3Add(camera.position, look);
        Image shown = Picture(camera, target, lodPixels, draw, user);
        Image all = Picture(camera, target, 0.0f, draw, user);
        if (shown.data && all.data) {
            WalkDiff r = Compare(&shown, &all, mask, stack);
            int jump = i > 0 ? abs(r.visible - before) : 0;
            before = r.visible;
            jumps += jump;
            if (jump > worst) { worst = jump; worstStep = i; }
            printf("%4d %7.2f %7.2f %7.2f %8d %8d %8d %8d\n", i, camera.position.x, camera.position.y, camera.position.z,
                   r.any, r.visible, jump, r.blob);
        } else {
            MS_SetError("a picture of the walk could not be read (step %d)", i);
            status = 1;
        }
        UnloadImage(shown);
        UnloadImage(all);
    }
    if (status == 0) printf("shot-walk: largest jump %d px at step %d, all jumps together %lld px\n", worst, worstStep, jumps);
    fflush(stdout);

    MS_RenderSettings rs = MS_GetRenderSettings(scene);
    rs.lodPixels = lodPixels;
    MS_SetRenderSettings(scene, rs);
    free(mask);
    free(stack);
    return status;
}

// The picture in `target` as `<shot path without .png>-<name>.png`. 0: saved; 1: not (MS_LastError())
static unsigned char SavePicture(RenderTexture target, const char *shotPath, const char *name)
{
    int stem = (int)strlen(shotPath);
    if (stem > 4 && strcmp(shotPath + stem - 4, ".png") == 0) stem -= 4;
    Image img = LoadImageFromTexture(target.texture);
    ImageFlipVertical(&img);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8);     // drop alpha
    char *path = MonoStrf("%.*s-%s.png", stem, shotPath, name);
    bool ok = path && img.data && PngWrite(img, path);
    if (ok) SheetAdd(&img, name);
    UnloadImage(img);
    if (!ok) MS_SetError("could not save %s", path ? path : "the picture (out of memory)");
    free(path);
    return ok ? 0 : 1;
}

#define VIEW_SETTLE  4      // frames drawn per viewpoint: the last one is saved

unsigned char ShotViewsRun(const char *shotPath, Camera3D camera, RenderTexture target, ShotWalkDraw draw, void *user)
{
    for (int i = 0; i < scene->viewpointCount; i++) {
        const MS_Viewpoint *v = &scene->viewpoints[i];
        float yaw, pitch;
        LookAngles(v->eye, v->target, &yaw, &pitch);
        camera.position = v->eye;
        camera.target = Vector3Add(v->eye, LookDir(yaw, pitch));
        for (int k = 0; k < VIEW_SETTLE; k++) {
            SettleTextures();
            draw(camera, target, user);
        }
        char number[16];
        snprintf(number, sizeof(number), "%d", i + 1);
        if (SavePicture(target, shotPath, number) != 0) return 1;
    }
    return 0;
}
