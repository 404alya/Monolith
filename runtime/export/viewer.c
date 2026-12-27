// viewer -- fly through a monolith map with raylib + R3D and the scene runtime
//
//   viewer [package] [--view <n>] [--variation <n|name>] [--quality <preset>] [switches]
//                        package: a map package folder or its compiled map, <name>.mapb
//                        (default: the package this folder was exported with, next to the
//                        program or in the current folder)
//     --view <n>         start at the map's viewpoint n (1-based; default 1)
//     --variation <v>    start in the map's variation v: its number (0 is the map as written)
//                        or its name. Only for a map with `variation` lines
//     --quality <q>      potato, low, medium, high or ultra (default: the map as written)
//
//   The window is single-sampled: a 4x multisampled window is presented black on some drivers
//   (Intel HD Graphics Gen11 on Windows, 2026-11-21), and R3D anti-aliases its own image (FXAA),
//   so MSAA on the window would only smooth the text drawn on top.
//
//   Switches for a window that misbehaves on some GPU or driver (they go into the log):
//     --msaa             a 4x multisampled window (black on the driver above; --no-msaa: the
//                        single-sampled one, the default)
//     --vsync            wait for the display at each swap
//     --fps <n>          frame cap (default 144; 0: none)
//     --finish           glFinish before each swap
//     --gl-debug         the driver's GL debug output in the log, and a GL error check with
//                        the frame count every 10 s
//
//   mouse (right button held)   look around        W A S D   move
//   E / Q                       up / down          SHIFT     faster
//   LEFT / RIGHT                previous / next viewpoint of the map
//   V                           the map's next variation (a map with variations: its name
//                               is shown at the top)
//
// In a browser (./build.sh --web) the same file draws into the page page.html: the page turns its URL's
// parameters into the switches of the same names (?view=2&variation=1&quality=medium), and the browser calls
// Frame() for every frame. What only the page knows (its size, whether it stopped the viewer) comes through the
// Page functions below. The window switches don't exist there.
//
// The scene runtime (monolith_scene.h/.c) owns everything about the map: loading, the
// environment, lights, shadows and drawing. Everything else here (window, camera, input)
// is this program's and would be your game's.

#include "monolith_scene.h"
#include <raymath.h>
#include <rlgl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
// Declared by hand rather than via <GL/gl.h> / <windows.h> (which clash with raylib): glFinish
// is in every GL library, glfwGetProcAddress in raylib's window library (GLFW, desktop builds)
extern void glFinish(void);
extern void *glfwGetProcAddress(const char *name);
#endif

static const char *const MAP_NAME = "@MAP@";

// The map's own code (<map>/runtime/map.c), when the package has some: nob.c compiles it and names its entry
// point here. It moves, animates and draws through the calls named MS_...MapCode below
#ifdef MAP_CODE
const MS_MapCode *MAP_CODE(void);
#endif

typedef struct {
    Vector3 eye;
    float yaw, pitch;   // radians; yaw 0 looks toward +Z, pitch up
} FlyCamera;

static Camera3D ToCamera3D(FlyCamera c)
{
    Vector3 dir = { cosf(c.pitch) * sinf(c.yaw), sinf(c.pitch), cosf(c.pitch) * cosf(c.yaw) };
    return (Camera3D){ .position = c.eye, .target = Vector3Add(c.eye, dir), .up = { 0, 1, 0 },
                       .fovy = 70.0f, .projection = CAMERA_PERSPECTIVE };
}

static FlyCamera FromViewpoint(const MS_Viewpoint *v)
{
    Vector3 d = Vector3Normalize(Vector3Subtract(v->target, v->eye));
    return (FlyCamera){ v->eye, atan2f(d.x, d.z), asinf(Clamp(d.y, -1.0f, 1.0f)) };
}

// dt: seconds since the last frame; look: radians per pixel of mouse movement
static void Fly(FlyCamera *c, float dt, float look)
{
    if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
        Vector2 md = GetMouseDelta();
        c->yaw -= md.x * look;
        c->pitch = Clamp(c->pitch - md.y * look, -1.55f, 1.55f);
    }
    Vector3 forward = { cosf(c->pitch) * sinf(c->yaw), sinf(c->pitch), cosf(c->pitch) * cosf(c->yaw) };
    Vector3 right = { -cosf(c->yaw), 0.0f, sinf(c->yaw) };
    Vector3 move = { 0 };
    if (IsKeyDown(KEY_W)) move = Vector3Add(move, forward);
    if (IsKeyDown(KEY_S)) move = Vector3Subtract(move, forward);
    if (IsKeyDown(KEY_D)) move = Vector3Add(move, right);
    if (IsKeyDown(KEY_A)) move = Vector3Subtract(move, right);
    if (IsKeyDown(KEY_E)) move.y += 1.0f;
    if (IsKeyDown(KEY_Q)) move.y -= 1.0f;
    float speed = IsKeyDown(KEY_LEFT_SHIFT) ? 24.0f : 6.0f;     // m/s
    if (Vector3Length(move) > 0.0f) c->eye = Vector3Add(c->eye, Vector3Scale(Vector3Normalize(move), speed * dt));
}

// The window's settings, from the command line
typedef struct {
    bool msaa, vsync, finish, glDebug;
    int fps;
} WindowOptions;

// The program while it runs
typedef struct {
    MS_Scene *scene;
    WindowOptions opt;
    bool hasQuality;        // --quality given: `quality` on top of the map's environment
    MS_Quality quality;
    FlyCamera cam;
    int view;               // the viewpoint last jumped to (0-based)
    double checkAt;         // --gl-debug: the next GL error check
    int frames;             // --gl-debug: frames since the last one
#ifdef __EMSCRIPTEN__
    int wantWidth, wantHeight;  // the page's size, when the canvas doesn't have it yet
    double resizeAt;            // when the canvas takes it, if it stays the same until then
    bool drawn;                 // the first frame is on the page
    int shotFrames;             // shot mode: frames to draw before a picture is sent (0: no shot mode)
    int shotFrame;              // ... and how many of them are drawn
    bool allViews, allVariations;   // ... view=all, variation=all: one picture after the other
#endif
} Viewer;

// How a switch is written in a message: --view 2, or view=2 in the page's URL
#ifdef __EMSCRIPTEN__
#define SWITCH(name) name "="
#else
#define SWITCH(name) "--" name " "
#endif

// The variation --variation names in the package (read without the GPU): its number, or -1 with a
// message when the map has no such variation
static int ResolveVariation(const MS_Scene *peek, const char *arg)
{
    int count = MS_VariationCount(peek);
    char *end = NULL;
    long n = strtol(arg, &end, 10);
    int v = end != arg && *end == 0 ? (n >= 0 && n < count ? (int)n : -1) : MS_FindVariation(peek, arg);
    if (v < 0) {
        fprintf(stderr, SWITCH("variation") "%s: the map has no such variation (by number 0 to %d, or by name:", arg, count - 1);
        for (int i = 0; i < count; i++) fprintf(stderr, " \"%s\"", MS_VariationName(peek, i));
        fprintf(stderr, ")\n");
    }
    return v;
}

// The viewpoint --view names (0-based), or -1 with a message when the map has no such viewpoint
static int ResolveView(const MS_Scene *peek, const char *arg)
{
    char *end = NULL;
    long n = strtol(arg, &end, 10);
    if (end != arg && *end == 0 && n >= 1 && n <= peek->viewpointCount) return (int)n - 1;
    fprintf(stderr, SWITCH("view") "%s: the map has viewpoints 1 to %d\n", arg, peek->viewpointCount);
    return -1;
}

// The environment of the variation shown (sky, ambient light, fog, SSAO, bloom, tonemap ...), then the
// quality preset: after the load and after every variation switch
static void ApplyLook(Viewer *v)
{
    MS_ApplyEnvironment(v->scene);
    if (!v->hasQuality) return;
    MS_ApplyQuality(v->scene, &v->quality);
    MS_ApplyRenderResolution(v->scene, GetScreenWidth(), GetScreenHeight());
}

// Shows another variation of the map; its first time builds it (a short pause)
static void ShowVariation(Viewer *v, int variation)
{
    if (MS_SetVariation(v->scene, variation)) ApplyLook(v);
    else TraceLog(LOG_WARNING, "viewer: %s", MS_LastError());
}

// #region The page (only in a browser)
#ifdef __EMSCRIPTEN__

// Calls to page.html, which keeps them in Module.page. The size: the canvas's on the page, in the screen's
// pixels (at least 64: R3D's smallest image levels need it, and a collapsed frame has none)
EM_JS(int, PageWidth, (void), { return Math.max(Module.page.width, 64); });
EM_JS(int, PageHeight, (void), { return Math.max(Module.page.height, 64); });
EM_JS(double, PagePixelRatio, (void), { return Module.page.ratio; });   // screen pixels per CSS pixel
EM_JS(int, PageStopped, (void), { return Module.page.stopped(); });     // it shows a message instead
EM_JS(void, PageFirstFrame, (void), { Module.page.firstFrame(); });
EM_JS(double, PageEffectTime, (void), { return Module.page.effectTime; });
EM_JS(int, PageShotFrames, (void), { return Module.page.shotFrames; });
EM_JS(void, PageSendShot, (int variation, int view), { Module.page.sendShot(variation, view); });
EM_JS(void, PageShotsDone, (void), { Module.page.shotsDone(); });

// The canvas follows the page. Every new size makes new render targets, so it is taken only when it has stayed
// the same for a moment: while a window edge is dragged, the page stretches the last picture instead.
static void FollowPage(Viewer *v)
{
    int w = PageWidth(), h = PageHeight();
    if (w == GetScreenWidth() && h == GetScreenHeight()) v->resizeAt = 0.0;
    else if (v->resizeAt == 0.0 || w != v->wantWidth || h != v->wantHeight) {
        v->wantWidth = w;
        v->wantHeight = h;
        v->resizeAt = GetTime() + 0.15;
    } else if (GetTime() >= v->resizeAt) {
        v->resizeAt = 0.0;
        SetWindowSize(w, h);
        MS_ApplyRenderResolution(v->scene, w, h);
    }
}

// Shot mode, after each frame: when enough are drawn, sends the canvas and goes on to the next viewpoint, then
// to the next variation, when the page asked for all of them
static void NextShot(Viewer *v)
{
    if (++v->shotFrame < v->shotFrames) return;
    v->shotFrame = 0;
    int variation = MS_GetVariation(v->scene);
    MS_LogGLErrors(LOG_WARNING, "in the frames of this shot");
    PageSendShot(variation, v->view + 1);
    if (v->allViews && v->view + 1 < v->scene->viewpointCount) v->view++;
    else if (v->allVariations && variation + 1 < MS_VariationCount(v->scene)) {
        if (v->allViews) v->view = 0;
        ShowVariation(v, variation + 1);
    } else {
        emscripten_cancel_main_loop();
        PageShotsDone();
        return;
    }
    v->cam = FromViewpoint(&v->scene->viewpoints[v->view]);
}

#endif
// #endregion

// One frame: the input, then the picture. Called by the loop in main(), in a page by the browser
static void Frame(void *user)
{
    Viewer *v = user;
    MS_Scene *scene = v->scene;
    float dt = GetFrameTime(), look = 0.003f;
    int text = 1;               // the text's scale
#ifdef __EMSCRIPTEN__
    if (PageStopped()) { emscripten_cancel_main_loop(); return; }
    FollowPage(v);
    dt = fminf(dt, 0.1f);       // (a page in the background gets no frames: no leap when it is back)
    look /= (float)PagePixelRatio();
    text = (int)fmaxf(roundf((float)PagePixelRatio()), 1.0f);
#else
    if (IsWindowResized()) MS_ApplyRenderResolution(scene, GetScreenWidth(), GetScreenHeight());
#endif
    int step = IsKeyPressed(KEY_RIGHT) - IsKeyPressed(KEY_LEFT);
    if (step) {
        v->view = (v->view + step + scene->viewpointCount) % scene->viewpointCount;
        v->cam = FromViewpoint(&scene->viewpoints[v->view]);
    }
    Fly(&v->cam, dt, look);
    if (IsKeyPressed(KEY_V) && MS_VariationCount(scene) > 1)
        ShowVariation(v, (MS_GetVariation(scene) + 1) % MS_VariationCount(scene));

    bool showText = true;
#ifdef __EMSCRIPTEN__
    showText = !v->shotFrames;
#endif
    MS_UpdateMapCode(scene, dt);    // the map's own code: its steps and its update (nothing without one)

    BeginDrawing();
        ClearBackground(BLACK);
        MS_Draw(scene, ToCamera3D(v->cam), (RenderTexture){ 0 });   // one whole R3D frame
        MS_DrawMapCode2D(scene);
        if (showText) {
            DrawText(TextFormat("viewpoint %d/%d: %s", v->view + 1, scene->viewpointCount, scene->viewpoints[v->view].name),
                     12 * text, 10 * text, 20 * text, RAYWHITE);
            DrawText(TextFormat("%d fps  |  LEFT/RIGHT viewpoints, right mouse look, WASD + E/Q move, SHIFT fast",
                                GetFPS()), 12 * text, 36 * text, 16 * text, LIGHTGRAY);
            if (MS_VariationCount(scene) > 1)
                DrawText(TextFormat("variation %d (0-%d): %s  |  V next", MS_GetVariation(scene),
                                    MS_VariationCount(scene) - 1, MS_VariationName(scene, MS_GetVariation(scene))),
                         12 * text, 58 * text, 20 * text, RAYWHITE);
        }
#ifndef __EMSCRIPTEN__
        if (v->opt.finish) {
            rlDrawRenderBatchActive();      // the text, then wait for the GPU before the swap
            glFinish();
        }
#endif
    EndDrawing();
    v->frames++;
#ifdef __EMSCRIPTEN__
    if (!v->drawn) PageFirstFrame();
    v->drawn = true;
    if (v->shotFrames) NextShot(v);
#else
    if (v->opt.glDebug && GetTime() >= v->checkAt) {
        TraceLog(LOG_INFO, "viewer: %d frames in the last 10 s", v->frames);
        MS_LogGLErrors(LOG_WARNING, "in the last 10 s");
        v->frames = 0;
        v->checkAt = GetTime() + 10.0;
    }
#endif
}

int main(int argc, char **argv)
{
    static Viewer viewer;               // (static: in a page the frames go on after main() has returned)
    Viewer *v = &viewer;
    v->opt = (WindowOptions){ .msaa = false, .fps = 144 };  // single-sampled: see the top comment
    const char *packageArg = NULL, *variationArg = NULL, *viewArg = "1", *qualityArg = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--msaa") == 0) v->opt.msaa = true;
        else if (strcmp(argv[i], "--no-msaa") == 0) v->opt.msaa = false;
        else if (strcmp(argv[i], "--vsync") == 0) v->opt.vsync = true;
        else if (strcmp(argv[i], "--finish") == 0) v->opt.finish = true;
        else if (strcmp(argv[i], "--gl-debug") == 0) v->opt.glDebug = true;
        else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) v->opt.fps = atoi(argv[++i]);
        else if (strcmp(argv[i], "--view") == 0 && i + 1 < argc) viewArg = argv[++i];
        else if (strcmp(argv[i], "--variation") == 0 && i + 1 < argc) variationArg = argv[++i];
        else if (strcmp(argv[i], "--quality") == 0 && i + 1 < argc) qualityArg = argv[++i];
        else if (argv[i][0] == '-' || packageArg) {
            fprintf(stderr, "usage: %s [package] [--view <n>] [--variation <n|name>] [--quality potato|low|medium|high|ultra] "
                    "[--msaa | --no-msaa] [--vsync] [--fps <n>] [--finish] [--gl-debug]\n", argv[0]);
            return 1;
        }
        else packageArg = argv[i];
    }
#ifdef __EMSCRIPTEN__
    v->shotFrames = PageShotFrames();
    if (v->shotFrames && strcmp(viewArg, "all") == 0) { v->allViews = true; viewArg = "1"; }
    if (v->shotFrames && variationArg && strcmp(variationArg, "all") == 0) { v->allVariations = true; variationArg = "0"; }
#endif
    if (qualityArg) {
        MS_QualityLevel level;
        if (!MS_QualityFromName(qualityArg, &level) || level == MS_QUALITY_CUSTOM) {
            fprintf(stderr, SWITCH("quality") "%s: the presets are potato, low, medium, high and ultra\n", qualityArg);
            return 1;
        }
        v->hasQuality = true;
        v->quality = MS_QualityPreset(level);
    }

    char package[1024];
    if (packageArg) snprintf(package, sizeof(package), "%s", packageArg);
    else {
        snprintf(package, sizeof(package), "%s%s", GetApplicationDirectory(), MAP_NAME);
        if (!DirectoryExists(package)) snprintf(package, sizeof(package), "%s", MAP_NAME);
    }

    // Read the package without the GPU: errors show before a window opens, and the sun's shadow map
    // size, cascades and taps (R3D init hints) are set before R3D_Init. MS_Upload below goes on from here.
    // Only the starting variation is built at the load (less memory, a shorter load); each other one is
    // built at its first switch (V: a short pause the first time), then kept, so later switches only show it.
    // A game that wants every switch instant leaves .variationBuild at its default, MS_VARIATIONS_PREBUILD.
    MS_LoadOptions load = { .noGpu = true, .variationBuild = MS_VARIATIONS_ON_SWITCH };
    MS_QualityLoadOptions(&v->quality, &load);
    v->scene = MS_Load(package, &load);
    if (!v->scene) { fprintf(stderr, "%s\n", MS_LastError()); MS_ClearError(); return 1; }
    load.variation = variationArg ? ResolveVariation(v->scene, variationArg) : 0;
    v->view = ResolveView(v->scene, viewArg);
    if (v->view < 0 || load.variation < 0) { MS_Unload(v->scene); MS_ClearError(); return 1; }

#ifdef __EMSCRIPTEN__
    // Not resizable for raylib: it would take the page's size in CSS pixels at every step of a drag (FollowPage
    // does it instead). The browser sets the pace: no frame cap.
    InitWindow(PageWidth(), PageHeight(), MAP_NAME);
#else
    SetConfigFlags((v->opt.msaa ? FLAG_MSAA_4X_HINT : 0) | (v->opt.vsync ? FLAG_VSYNC_HINT : 0) | FLAG_WINDOW_RESIZABLE);
    InitWindow(1600, 900, MAP_NAME);
    SetTargetFPS(v->opt.fps > 0 ? v->opt.fps : 0);
    TraceLog(LOG_INFO, "viewer: window: MSAA %s, vsync %s, fps cap %d (0: none), glFinish before the swap %s, "
             "GL debug %s", v->opt.msaa ? "4x" : "off", v->opt.vsync ? "on" : "off", v->opt.fps > 0 ? v->opt.fps : 0,
             v->opt.finish ? "on" : "off", v->opt.glDebug ? "on" : "off");
#endif
    MS_LogGLErrors(LOG_INFO, "after InitWindow");
#ifndef __EMSCRIPTEN__
    if (v->opt.glDebug) MS_BeginGLDebugOutput(glfwGetProcAddress);
#endif
    MS_SetInitHints(v->scene);
    if (!R3D_Init(GetScreenWidth(), GetScreenHeight())) {
        fprintf(stderr, "the renderer could not start on this graphics driver (the reason is in the log above)\n");
        MS_Unload(v->scene);
        CloseWindow();
        return 1;
    }
    R3D_SetAntiAliasingMode(R3D_ANTI_ALIASING_MODE_FXAA);
    MS_InitRenderer();                  // depth clamp for the sun's shadow (see monolith_scene.h)

    // The rest of the load: the scene that was read gets its models, textures and meshes
    if (!MS_Upload(v->scene, &load)) {
        fprintf(stderr, "%s\n", MS_LastError());
        MS_Unload(v->scene);
        MS_ClearError();
        MS_EndGLDebugOutput();
        R3D_Close();
        CloseWindow();
        return 1;
    }
    ApplyLook(v);
#ifdef MAP_CODE
    if (!MS_AttachMapCode(v->scene, MAP_CODE())) TraceLog(LOG_WARNING, "viewer: %s", MS_LastError());
#endif
#ifdef __EMSCRIPTEN__
    if (v->shotFrames) MS_SetEffectTime(v->scene, PageEffectTime());
#endif
    v->cam = FromViewpoint(&v->scene->viewpoints[v->view]);
    v->checkAt = GetTime() + 10.0;

#ifdef __EMSCRIPTEN__
    // The browser calls Frame from now on; nothing is freed, the browser drops a closed page whole
    emscripten_set_main_loop_arg(Frame, v, 0, false);
#else
    while (!WindowShouldClose()) Frame(v);

    MS_Unload(v->scene);
    MS_ClearError();                    // frees the last error message, if a call failed
    MS_EndGLDebugOutput();
    R3D_Close();
    CloseWindow();
#endif
    return 0;
}
