// The pictures of a run beside the shot itself.
// Reference: docs/code/shotrun.md

#include "shotrun.h"
#include "png.h"
#include "shotcheck.h"
#include "shotfind.h"
#include "shotsheet.h"
#include "spectator.h"

#define LIST_SETTLE  4      // frames drawn per camera, at least: the last one is saved
#define LIST_MOST    64     // ... and at most, while streaming still has something to draw again

// #region The clock of --shot-diff

// R3D gives shaders GLFW's time as a 32-bit float, read shortly after R3D_End begins. Near this value a
// float has steps of 1/128 s, so the few microseconds until then round to the same number every time
#define CLOCK_HELD  65537.0
#define CLOCK_EARLY 0.0035      // s: set this much earlier, so there are 7 ms until the next step

extern void glfwSetTime(double time);
static bool clockHeld;

void ShotRunHoldClock(void)
{
    if (clockHeld) glfwSetTime(CLOCK_HELD - CLOCK_EARLY);
}

// #endregion

// #region The cameras

bool ShotRunWanted(const ShotRun *run)
{
    return run->list.path || run->flags.count > 0 || run->oldMap || run->ids || run->columns > 0;
}

unsigned char ShotRunCheck(const ShotRun *run)
{
    if (run->flags.count > 1) {
        MS_SetError("monolith: one of --look-at, --look-at-line, --orbit, --plan and --section per run: for more use --shot-list");
        return 1;
    }
    if (run->flags.count > 0 && run->flags.cameras[0].width > 0 && run->flags.cameras[0].kind <= SHOT_LOOK_AT_LINE) {
        MS_SetError("monolith: --look-at and --look-at-line move the shot's own camera: its size is --shot-size");
        return 1;
    }
    for (int k = 0; k < 2; k++) {
        const ShotList *l = k == 0 ? &run->flags : &run->list;
        for (int i = 0; i < l->count; i++) {
            if (!l->cameras[i].old || run->oldMap) continue;
            if (l->cameras[i].line > 0) MS_SetError("%s:%d: \"old:\" is a line of the map --shot-diff names", l->path, l->cameras[i].line);
            else MS_SetError("monolith: --look-at-line: \"old:\" is a line of the map --shot-diff names");
            return 1;
        }
    }
    return 0;
}

static const char *NameOf(const ShotView *v)
{
    static const char *const FLAG[] = { "camera", "look-at", "look-at-line", "orbit", "plan", "section" };
    return v->name[0] ? v->name : v->from ? FLAG[v->from->kind] : "shot";
}

// Names a picture that isn't taken, with the last error, on stderr
static void Complain(ShotRun *run, const ShotView *v)
{
    if (v->line > 0) fprintf(stderr, "monolith: --shot-list: %s:%d: %s: no picture: %s\n", run->list.path, v->line, NameOf(v), MS_LastError());
    else fprintf(stderr, "monolith: %s: no picture: %s\n", NameOf(v), MS_LastError());
    run->status = 1;
}

static ShotView *AddView(ShotRun *run, const char *name, const ShotCamera *from, int width, int height)
{
    ShotView v = { .name = MS_StrDup(name), .line = from ? from->line : 0, .from = from,
                   .width = from && from->width ? from->width : width, .height = from && from->height ? from->height : height };
    ShotView *slot = v.name ? MS_PUSH(run->views, run->count, run->cap) : NULL;
    if (slot) {
        *slot = v;
        return slot;
    }
    free(v.name);
    fprintf(stderr, "monolith: out of memory (the list of pictures)\n");
    run->status = 1;
    return NULL;
}

// A camera monolith chose, as a list line that gives the same picture again
static void PrintCamera(const ShotView *v, const ShotPlace *p)
{
    printf("camera: %s %.10g %.10g %.10g %.10g %.10g %dx%d\n", NameOf(v), p->eye[0], p->eye[1], p->eye[2], p->yaw, p->pitch, v->width, v->height);
}

// " <f>" with as few digits as give the same float again
static void PrintFloat(float f)
{
    char text[32];
    for (int digits = 6; digits <= 9; digits++) {
        snprintf(text, sizeof(text), "%.*g", digits, f);
        if (strtof(text, NULL) == f) break;
    }
    printf(" %s", text);
}

static void PrintCut(const ShotView *v)
{
    const ShotCut *c = &v->cut;
    const bool plan = c->axis == 'y';
    if (plan) printf("camera: %s plan", NameOf(v));
    else printf("camera: %s section %c", NameOf(v), c->axis);
    PrintFloat(c->at);
    printf(" area");
    for (int k = 0; k < 4; k++) PrintFloat(c->area[k]);
    printf(" %dx%d\n", v->width, v->height);
    printf("%s: %s: %.5g m per pixel, %s to the right, %s\n", plan ? "plan" : "section", NameOf(v), ShotCutMetresPerPixel(c, v->width),
           c->axis == 'x' ? "z" : "x", plan ? "z down" : "y up");
}

// The camera of a look-at-line on the scene that is loaded. mayWait: a line that makes nothing here is
// looked for in the old map later. 0: found; 1: not (MS_LastError()); 2: wait
static unsigned char FindLine(const ShotRun *run, const ShotView *v, bool mayWait, ShotPlace *place)
{
    const ShotCamera *c = v->from;
    if (c->old && mayWait) return 2;
    int file = c->mapFile ? MS_MapFileFind(scene, c->mapFile) : 0, copy = -1;
    unsigned char status = 2;
    if (file < 0) MS_SetError("the map has no text file %s", c->mapFile);
    else status = ShotFindLine(file, c->mapLine, c->copy, (float)v->width / (float)v->height, place, &copy);
    if (status == 2) return mayWait ? 2 : 1;
    if (status == 0) {
        const MS_MapFile *f = MS_MapFileAt(scene, file);
        printf("look-at-line: %s: %s:%d", NameOf(v), f ? f->path : "?", c->mapLine);
        if (copy >= 0) printf(" copy %d", copy);
        printf("%s\n", run->oldMap && !mayWait ? " of the old map" : "");
    }
    return status;
}

// Finds the camera of a look-at or look-at-line. mayWait: as FindLine
static void FindCamera(ShotRun *run, ShotView *v, bool mayWait)
{
    ShotPlace place;
    unsigned char status = v->from->kind == SHOT_LOOK_AT ? ShotFindPoint(v->from->point, (float)v->width / (float)v->height, &place)
                                                         : FindLine(run, v, mayWait, &place);
    v->pending = status == 2;
    v->failed = status == 1;
    if (v->failed) Complain(run, v);
    if (status != 0) return;
    v->camera = ShotPlaceCamera(&place, run->shot);
    PrintCamera(v, &place);
    if (v->name[0]) return;
    run->shot = v->camera;
    run->shotFound = true;
    run->shotYaw = (float)(place.yaw * DEG2RAD);
    run->shotPitch = (float)(place.pitch * DEG2RAD);
}

// The pictures of one list line or flag
static void AddCamera(ShotRun *run, const ShotCamera *c, int width, int height)
{
    if (c->kind == SHOT_ORBIT) {
        for (int k = 0; k < c->sides; k++) {
            char *name = c->name[0] ? MonoStrf("%s-%d", c->name, k + 1) : MonoStrf("%d", k + 1);
            ShotView *v = name ? AddView(run, name, c, width, height) : NULL;
            free(name);
            if (!v) return;
            ShotPlace place;
            float azimuth = 360.0f * (float)k / (float)c->sides;
            if (ShotFindSide(c->point, c->distance, azimuth, (float)v->width / (float)v->height, &place) == 0) {
                v->camera = ShotPlaceCamera(&place, run->shot);
                PrintCamera(v, &place);
                continue;
            }
            // (a blocked side is no failure while another one is free)
            printf("orbit: %s: side %d of %d skipped: %s\n", v->name, k + 1, c->sides, MS_LastError());
            v->failed = true;
        }
        bool any = false;
        for (int i = run->count - c->sides; i < run->count; i++) any = any || !run->views[i].failed;
        if (any) return;
        MS_SetError("every side is blocked");
        Complain(run, &run->views[run->count - c->sides]);
        return;
    }
    ShotView *v = AddView(run, c->name, c, width, height);
    if (!v) return;
    v->camera = run->shot;
    if (c->kind == SHOT_PLAIN) {
        v->camera.position = c->point;
        v->camera.target = Vector3Add(c->point, LookDir(c->yaw, c->pitch));
    } else if (c->kind == SHOT_PLAN || c->kind == SHOT_SECTION) {
        ShotCut cut = { .axis = c->axis, .at = c->at };
        memcpy(cut.area, c->area, sizeof(cut.area));
        v->isCut = true;
        v->cut = ShotCutFit(cut, c->hasArea, run->shot.position, v->width, v->height);
        PrintCut(v);
    } else FindCamera(run, v, run->oldMap != NULL);
}

unsigned char ShotRunResolve(ShotRun *run, Camera3D shot, int width, int height)
{
    if (run->resolved) return run->status;
    run->resolved = true;
    run->shot = shot;
    if (run->columns > 0) SheetBegin(run->columns);
    // The shot's own camera, or what takes its place, comes first
    const ShotCamera *flag = run->flags.count > 0 ? &run->flags.cameras[0] : NULL;
    if (flag && flag->kind != SHOT_ORBIT) {
        AddCamera(run, flag, width, height);
    } else {
        if (run->oldMap || run->ids) {
            ShotView *own = AddView(run, "", NULL, width, height);
            if (own) own->camera = shot;
        }
        if (flag) AddCamera(run, flag, width, height);
    }
    for (int i = 0; i < run->list.count; i++) AddCamera(run, &run->list.cameras[i], width, height);
    fflush(stdout);
    return run->status;
}

bool ShotRunReplacesShot(const ShotRun *run)
{
    return run->flags.count > 0 && run->flags.cameras[0].kind != SHOT_ORBIT && run->count > 0 && (run->views[0].isCut || run->views[0].failed);
}

// Whether the picture is the shot's own file, taken by the normal frames already
static bool IsShot(const ShotView *v) { return !v->name[0] && !v->isCut; }

// #endregion

// #region The pictures

// Makes the renderer forget the cameras before, or a list's pictures would depend on their order
static void ForgetCamera(Camera3D camera, RenderTexture target, ShotWalkDraw draw, void *user)
{
    const MS_RenderSettings own = MS_GetRenderSettings(scene);
    MS_RenderSettings rs = own;

    // A mesh level stays chosen a little past its distance: after a frame with levels too fine to be
    // chosen the boxes' are chosen as if seen for the first time. (No sun shadows in that frame: they
    // would have the full meshes of everything in their range built.) A model's may stay, which shows in
    // a few hundred pixels at most; a flat camera would drop it, but R3D's lamps fail with one
    rs.lodPixels = 0.1f;
    rs.sunShadow = false;
    MS_SetRenderSettings(scene, rs);
    draw(camera, target, user);

    // The sun's shadow maps stay in use while they reach: a change of the mode drops them
    rs = own;
    rs.shadowMode = own.shadowMode == MS_SHADOW_TILES ? MS_SHADOW_CAMERA : MS_SHADOW_TILES;
    MS_SetRenderSettings(scene, rs);
    MS_SetRenderSettings(scene, own);

    // R3D's screen-space reflections show something of the frames before, however often the new camera is
    // drawn, until their targets are made anew (another size and back)
    if (R3D_GetEnvironment()->ssr.enabled) {
        MS_ApplyRenderResolution(scene, SHOT_SIZE_MIN, SHOT_SIZE_MIN);
        MS_ApplyRenderResolution(scene, target.texture.width, target.texture.height);
    }
}

// What a camera's picture is drawn into, and what draws it
typedef struct {
    RenderTexture shot;             // the shot's own target
    RenderTexture own;              // one for another size: kept while the size stays
    ShotWalkDraw draw;
    void *user;
} Easel;

// The target for a size, with the renderer set to it. 0: ready; 1: it can't be made (MS_LastError())
static unsigned char TargetFor(Easel *e, int width, int height, RenderTexture *target)
{
    if (width == e->shot.texture.width && height == e->shot.texture.height) *target = e->shot;
    else {
        if (e->own.id && (e->own.texture.width != width || e->own.texture.height != height)) {
            UnloadRenderTexture(e->own);
            e->own = (RenderTexture){ 0 };
        }
        if (!e->own.id) e->own = LoadRenderTexture(width, height);
        if (!e->own.id || !e->own.texture.id) {
            if (e->own.id) UnloadRenderTexture(e->own);
            e->own = (RenderTexture){ 0 };
            MS_SetError("no picture of %d x %d can be made (video memory?)", width, height);
            return 1;
        }
        *target = e->own;
    }
    MS_ApplyRenderResolution(scene, width, height);
    return 0;
}

// One camera's picture. ids: what a cut shows (NULL: no cut). 0: *out is an RGB picture; 1: not (MS_LastError())
static unsigned char Take(Easel *e, const ShotView *v, const ShotIds *ids, Image *out)
{
    RenderTexture target;
    ShotCheckForget();
    if (TargetFor(e, v->width, v->height, &target) != 0) return 1;
    if (v->isCut) return ShotCutPicture(&v->cut, ids, target, e->draw, e->user, out);
    ForgetCamera(v->camera, target, e->draw, e->user);
    for (int k = 0; k < LIST_SETTLE || (k < LIST_MOST && MS_GetStreamStats(scene).pending > 0); k++) {
        MS_StreamSettle(scene);
        e->draw(v->camera, target, e->user);
        ShotCheckPoll();
    }
    if (ShotCheckResult(target.id) != 0) return 1;
    *out = LoadImageFromTexture(target.texture);
    ImageFlipVertical(out);
    ImageFormat(out, PIXELFORMAT_UNCOMPRESSED_R8G8B8);     // drop alpha
    if (out->data) return 0;
    MS_SetError("the picture could not be read");
    return 1;
}

// The file of a picture: <shot without .png>[-<name>][-<end>]<ext>. Heap string, NULL when out of memory
static char *PathOf(const ShotRun *run, const ShotView *v, const char *end, const char *ext)
{
    int stem = (int)strlen(run->shotPath);
    if (stem > 4 && strcmp(run->shotPath + stem - 4, ".png") == 0) stem -= 4;
    return MonoStrf("%.*s%s%s%s%s%s", stem, run->shotPath, v->name[0] ? "-" : "", v->name, end[0] ? "-" : "", end, ext);
}

// Saves a picture and puts it on the sheet (one of the old map: when its difference is made, so that a
// camera's three pictures are neighbours). 0: saved; 1: not (MS_LastError())
static unsigned char Save(const ShotRun *run, const ShotView *v, const char *end, const Image *img)
{
    char *path = PathOf(run, v, end, ".png"), *label = MonoStrf("%s%s%s", NameOf(v), end[0] ? " " : "", end);
    bool ok = path && label && PngWrite(*img, path);
    if (ok && strcmp(end, "before") != 0) SheetAdd(img, label);
    else if (!ok) MS_SetError("could not save %s", path ? path : "the picture (out of memory)");
    free(path);
    free(label);
    return ok ? 0 : 1;
}

// The ids picture and its list. 0: saved; 1: not (MS_LastError())
static unsigned char SaveIds(const ShotRun *run, const ShotView *v, const ShotIds *px)
{
    char *png = PathOf(run, v, "ids", ".png"), *list = PathOf(run, v, "ids", ".txt");
    unsigned char status = 1;
    if (png && list) status = ShotIdsSave(px, NameOf(v), png, list);
    else MS_SetError("out of memory (the objects of a picture)");
    free(png);
    free(list);
    return status;
}

// The saved picture of the old map, which goes on the sheet now. 0: loaded; 1: not (MS_LastError())
static unsigned char LoadBefore(const ShotRun *run, const ShotView *v, Image *out)
{
    char *path = PathOf(run, v, "before", ".png"), *label = MonoStrf("%s before", NameOf(v));
    if (path && label) *out = LoadImage(path);
    if (out->data) {
        ImageFormat(out, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
        SheetAdd(out, label);
    } else MS_SetError("could not read %s", path ? path : "the picture of the old map (out of memory)");
    free(path);
    free(label);
    return out->data ? 0 : 1;
}

// The difference to the picture of the old map. 0: saved; 1: not (MS_LastError())
static unsigned char SaveDiff(const ShotRun *run, const ShotView *v, const Image *before, const Image *after)
{
    Image marked = { 0 };
    ShotDiff d;
    unsigned char status = ShotDiffMake(before, after, &d, &marked);
    if (status == 0) status = Save(run, v, "diff", &marked);
    if (status == 0) {
        printf("shot-diff: %s: %d px changed (%.3f %%), %d of them visibly", NameOf(v), d.changed,
               100.0 * d.changed / ((double)after->width * after->height), d.visible);
        if (d.changed > 0) printf(", %s within %d %d .. %d %d", d.visible > 0 ? "those" : "all", d.x0, d.y0, d.x1, d.y1);
        printf("\n");
        fflush(stdout);
    }
    UnloadImage(marked);
    return status;
}

// Everything of one camera. 0: saved; 1: not (MS_LastError())
static unsigned char TakeAll(const ShotRun *run, Easel *e, const ShotView *v, bool before)
{
    ShotIds px = { 0 };
    Image img = { 0 };
    unsigned char status = 0;
    const bool ids = run->ids && !before;
    if (v->isCut) status = ShotCutIds(&v->cut, v->width, v->height, &px);
    else if (ids) status = ShotIdsCamera(v->camera, v->width, v->height, &px);
    // (the shot's own file is there already: it is only drawn again to be compared)
    if (status == 0 && (!IsShot(v) || run->oldMap)) {
        Image old = { 0 };
        const bool compare = !before && v->before;
        status = Take(e, v, &px, &img);
        if (status == 0 && compare) status = LoadBefore(run, v, &old);
        if (status == 0) status = Save(run, v, before ? "before" : IsShot(v) ? "after" : "", &img);
        if (status == 0 && compare) status = SaveDiff(run, v, &old, &img);
        UnloadImage(old);
    }
    if (status == 0 && ids) status = SaveIds(run, v, &px);
    UnloadImage(img);
    ShotIdsFree(&px);
    return status;
}

static void HoldClock(bool on)
{
    static double running;
    if (on) running = GetTime();
    clockHeld = on;
    if (!on) glfwSetTime(running);      // (it goes on from where it was: nothing sees it jump back)
}

static void EaselDone(Easel *e)
{
    if (e->own.id) UnloadRenderTexture(e->own);
    MS_ApplyRenderResolution(scene, e->shot.texture.width, e->shot.texture.height);     // (what follows draws the shot's size again)
    ShotCheckForget();
}

void ShotRunBefore(ShotRun *run, RenderTexture target, ShotWalkDraw draw, void *user)
{
    Easel e = { .shot = target, .draw = draw, .user = user };
    HoldClock(true);
    for (int i = 0; i < run->count; i++) {
        ShotView *v = &run->views[i];
        if (v->pending) FindCamera(run, v, false);
        if (v->failed) continue;
        v->before = TakeAll(run, &e, v, true) == 0;
        if (!v->before) Complain(run, v);
        else printf("shot-diff: before: %d/%d %s\n", i + 1, run->count, NameOf(v));
        fflush(stdout);
    }
    HoldClock(false);
    EaselDone(&e);
}

unsigned char ShotRunPictures(ShotRun *run, RenderTexture target, ShotWalkDraw draw, void *user)
{
    Easel e = { .shot = target, .draw = draw, .user = user };
    if (run->oldMap) HoldClock(true);
    for (int i = 0; i < run->count; i++) {
        const ShotView *v = &run->views[i];
        if (v->failed) continue;
        if (TakeAll(run, &e, v, false) != 0) {
            Complain(run, v);
            continue;
        }
        printf("shot-list: %d/%d %s\n", i + 1, run->count, NameOf(v));
        fflush(stdout);
    }
    if (run->oldMap) HoldClock(false);
    EaselDone(&e);
    if (run->columns > 0) {
        char *path = PathOf(run, &(ShotView){ .name = (char[]){ "" } }, "sheet", ".png");
        if (!path || SheetSave(path) != 0) {
            fprintf(stderr, "monolith: --sheet: %s\n", path ? MS_LastError() : "out of memory");
            run->status = 1;
        } else printf("sheet: %s\n", path);
        free(path);
        fflush(stdout);
    }
    return run->status;
}

void ShotRunFree(ShotRun *run)
{
    for (int i = 0; i < run->count; i++) free(run->views[i].name);
    free(run->views);
    ShotListFree(&run->list);
    ShotListFree(&run->flags);
    SheetFree();
    *run = (ShotRun){ 0 };
}

// #endregion
