// viewer -- fly through a monolith map with raylib + R3D and the scene runtime
//
//   viewer [package] [--view <n>] [--variation <n|name>] [--quality <preset>] [switches]
//                        package: a map package folder or its compiled map, <name>.mapb
//                        (default: the package this folder was exported with, next to the
//                        program or in the current folder)
//     --view <n>         start at the map's viewpoint n (1-based; default 1)
//     --variation <v>    start in the map's variation v: its number (0 is the map as written)
//                        or its name. Only for a map with `variation` lines
//     --quality <q>      potato, low, medium, high or ultra (default: the map as written).
//                        On a phone (the app, or the web page there) these are presets of their own,
//                        lighter ones (default there: low); desktop-<q> is the computer's, map the map
//                        as written. In a page phone-<q> is the phone's, anywhere
//     --render-scale <f> draw at this fraction of the window's size, 0.25 to 1, and scale up (default 1):
//                        what helps most where the GPU is too slow for its screen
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
//   gamepad                     sticks move and look, triggers down / up, shoulders for the
//                               viewpoints, the upper face button for the variation
//
// In a browser (./build.sh --web) the same file draws into the page page.html: the page turns its URL's
// parameters into the switches of the same names (?view=2&variation=1&quality=medium), and the browser calls
// Frame() for every frame. What only the page knows (its size, whether it stopped the viewer, the fingers) comes
// through the Page functions below. The window switches don't exist there. On a phone it is steered by touch, as
// the app is; the same page is what ./build.sh --android-web puts into an app.
//
// On Android (./build.sh --android) it is an app: android.c gives it its files, its screen and its start
// arguments, touch.c the controls (left thumb moves, right one looks, buttons for the rest). A keyboard
// or a gamepad works there too. BACK leaves it.
//
// The scene runtime (monolith_scene.h/.c) owns everything about the map: loading, the
// environment, lights, shadows and drawing. Everything else here (window, camera, input)
// is this program's and would be your game's.

#include "monolith_scene.h"
#include <raymath.h>
#include <rlgl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__) || defined(__ANDROID__)
#define TOUCH_DEVICE                // it may run on a phone: touch controls and the phone's presets
#include "touch.h"
#ifndef PHONE_QUALITY
#define PHONE_QUALITY "low"         // the preset it starts with there (./build.sh --android --quality <preset>)
#endif
#endif
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include <r3d/r3d_core.h>
#elif defined(__ANDROID__)
#include "android.h"
#include <r3d/r3d_profiler.h>
#include <GLES3/gl3.h>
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

// What the player asks for in a frame, whatever it came from
typedef struct {
    Vector2 look;       // radians, right and down
    Vector3 move;       // x right, y up, z forward; at most 1 long
    bool fast;
    int step;           // viewpoints forward (negative: back)
    int variations;     // variations forward
} Input;

// The keyboard and the mouse; look: radians per pixel of mouse movement
static Input ReadKeys(float look)
{
    Input in = { .fast = IsKeyDown(KEY_LEFT_SHIFT), .step = IsKeyPressed(KEY_RIGHT) - IsKeyPressed(KEY_LEFT),
                 .variations = IsKeyPressed(KEY_V) };
    if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) in.look = Vector2Scale(GetMouseDelta(), look);
    in.move = (Vector3){ (float)(IsKeyDown(KEY_D) - IsKeyDown(KEY_A)), (float)(IsKeyDown(KEY_E) - IsKeyDown(KEY_Q)),
                         (float)(IsKeyDown(KEY_W) - IsKeyDown(KEY_S)) };
    return in;
}

// A stick's way from its middle, nothing for the little that a resting one gives
static float Axis(int axis)
{
    float a = GetGamepadAxisMovement(0, axis);
    return fabsf(a) < 0.15f ? 0.0f : (a - copysignf(0.15f, a)) / 0.85f;
}

// The first gamepad, on top of the keys
static void AddGamepad(Input *in, float dt)
{
    if (!IsGamepadAvailable(0)) return;
    in->look.x += Axis(GAMEPAD_AXIS_RIGHT_X) * 2.5f * dt;       // radians per second at the edge
    in->look.y += Axis(GAMEPAD_AXIS_RIGHT_Y) * 2.0f * dt;
    in->move.x += Axis(GAMEPAD_AXIS_LEFT_X);
    in->move.z -= Axis(GAMEPAD_AXIS_LEFT_Y);
    in->move.y += (float)(IsGamepadButtonDown(0, GAMEPAD_BUTTON_RIGHT_TRIGGER_2) - IsGamepadButtonDown(0, GAMEPAD_BUTTON_LEFT_TRIGGER_2));
    in->fast |= IsGamepadButtonDown(0, GAMEPAD_BUTTON_LEFT_THUMB);
    in->step += IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_TRIGGER_1) - IsGamepadButtonPressed(0, GAMEPAD_BUTTON_LEFT_TRIGGER_1);
    in->variations += IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_FACE_UP);
}

// dt: seconds since the last frame
static void Fly(FlyCamera *c, const Input *in, float dt)
{
    c->yaw -= in->look.x;
    c->pitch = Clamp(c->pitch - in->look.y, -1.55f, 1.55f);
    Vector3 forward = { cosf(c->pitch) * sinf(c->yaw), sinf(c->pitch), cosf(c->pitch) * cosf(c->yaw) };
    Vector3 right = { -cosf(c->yaw), 0.0f, sinf(c->yaw) };
    Vector3 move = Vector3Add(Vector3Scale(forward, in->move.z), Vector3Scale(right, in->move.x));
    move.y += in->move.y;
    if (Vector3Length(move) > 1.0f) move = Vector3Normalize(move);
    c->eye = Vector3Add(c->eye, Vector3Scale(move, (in->fast ? 24.0f : 6.0f) * dt));     // m/s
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
    bool phone;                 // the page is on a phone
    int keptAgain;              // ... frames until everything the scene keeps is drawn again; 0: done
    bool touchShown;            // the touch controls are on the picture
    double tourSeconds;         // a test in an app: each viewpoint for so long, then the end (0: no test)
    double tourAt;              // ... when the next one is due (0: the first frame isn't drawn yet)
    int tourFrames;             // ... frames drawn at this one
#endif
#ifdef TOUCH_DEVICE
    TouchControls touch;
    float unit;                 // screen pixels per dp
    double layoutAt;            // when to look again for what the camera hole takes away
#endif
#ifdef __ANDROID__
    double effectTime;          // shot mode: the clock of the map's own effects
    int shotWidth, shotHeight;  // ... the picture's size
    int timeFrames;             // --time: frames to time after the pictures' ones (0: none)
#endif
#ifdef TOUCH_DEVICE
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

// Says why the program can't go on, on stderr (an app shows it on its screen, when it has its window); returns its exit code
static int Fail(const char *format, ...)
{
    char text[2048];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
#ifdef __ANDROID__
    return AndroidFail(text);
#else
    fprintf(stderr, "%s\n", text);
    return 1;
#endif
}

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
static bool ShowVariation(Viewer *v, int variation)
{
    if (!MS_SetVariation(v->scene, variation)) { TraceLog(LOG_WARNING, "viewer: %s", MS_LastError()); return false; }
    ApplyLook(v);
#ifdef __EMSCRIPTEN__
    if (v->phone) v->keptAgain = 3;         // (it may bring shaders of its own)
#endif
    return true;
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
EM_JS(int, PageIsPhone, (void), { return Module.page.phone; });
EM_JS(void, PageSetScale, (double scale), { Module.page.setScale(scale); });    // pixels to draw per pixel of the screen
EM_JS(int, PageWantsTouch, (void), { return Module.page.touching; });   // the last thing used was a finger
EM_JS(int, PageInset, (int side), { return Module.page.inset(side); }); // left, top, right, bottom, in the canvas's pixels
EM_JS(double, PageTourSeconds, (void), { return Module.page.tourSeconds; });
// The next thing a finger did since the last call: its TouchAction, or -1 for nothing more
EM_JS(int, PageNextTouch, (void), { return Module.page.nextTouch(); });
EM_JS(int, PageTouchId, (void), { return Module.page.touch.id; });
EM_JS(double, PageTouchX, (void), { return Module.page.touch.x; });
EM_JS(double, PageTouchY, (void), { return Module.page.touch.y; });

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
        v->layoutAt = 0.0;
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
        if (!ShowVariation(v, variation + 1)) {
            TraceLog(LOG_ERROR, "viewer: variation %d can't be shown: no more pictures", variation + 1);
            emscripten_cancel_main_loop();
            PageShotsDone();
            return;
        }
    } else {
        emscripten_cancel_main_loop();
        PageShotsDone();
        return;
    }
    v->cam = FromViewpoint(&v->scene->viewpoints[v->view]);
}

// A test in an app (./build.sh --android-web), after each frame: every viewpoint of every variation for a few
// seconds, then the end
static void NextOnTour(Viewer *v)
{
    v->tourFrames++;
    if (v->tourAt == 0.0) v->tourAt = GetTime() + v->tourSeconds;
    if (GetTime() < v->tourAt) return;
    int variation = MS_GetVariation(v->scene);
    MS_LogGLErrors(LOG_ERROR, "in the test loop");
    TraceLog(LOG_INFO, "viewer: test loop: variation %d, viewpoint %d: %d frames in %.0f s", variation, v->view + 1,
             v->tourFrames, v->tourSeconds);
    if (v->view + 1 < v->scene->viewpointCount) v->view++;
    else if (variation + 1 < MS_VariationCount(v->scene)) {
        v->view = 0;
        if (!ShowVariation(v, variation + 1)) {
            TraceLog(LOG_ERROR, "viewer: test loop: variation %d can't be shown", variation + 1);   // (ends the app as a crash)
            emscripten_cancel_main_loop();
            return;
        }
    } else {
        TraceLog(LOG_INFO, "viewer: test loop done");
        emscripten_cancel_main_loop();
        PageShotsDone();
        return;
    }
    v->cam = FromViewpoint(&v->scene->viewpoints[v->view]);
    v->tourFrames = 0;
    v->tourAt = GetTime() + v->tourSeconds;
}

static float ScreenUnit(void) { return (float)PagePixelRatio(); }      // (a CSS pixel is Android's dp)
static TouchInsets ScreenInsets(void) { return (TouchInsets){ PageInset(0), PageInset(1), PageInset(2), PageInset(3) }; }

#endif
// #endregion

// #region Touch (in a browser and on Android)
#ifdef TOUCH_DEVICE

#ifdef __ANDROID__
static float ScreenUnit(void) { return AndroidUnit(); }
static TouchInsets ScreenInsets(void) { return AndroidInsets(); }
#endif

// Where everything on the screen goes; again when the screen changes
static void LayOut(Viewer *v)
{
    v->unit = ScreenUnit();
    v->layoutAt = GetTime() + 1.0;
    TouchLayout(&v->touch, GetScreenWidth(), GetScreenHeight(), v->unit, ScreenInsets(), MS_VariationCount(v->scene) > 1);
}

static void AddTouch(Viewer *v, Input *in)
{
    TouchCommands c = TouchTake(&v->touch);
    in->look = Vector2Add(in->look, Vector2Scale(c.look, 0.006f / v->unit));    // radians per dp
    in->move = Vector3Add(in->move, (Vector3){ c.move.x, c.rise, c.move.y });
    in->fast |= c.fast;
    in->step += c.step;
    in->variations += c.variations;
}

#endif
// #endregion

// #region The app (only on Android)
#ifdef __ANDROID__

// A Game Loop test: every viewpoint of every variation on the screen for a few seconds, then the end. An error
// that the log gets on the way crashes the app, and so fails the test (android.c)
#define TOUR_SECONDS 3.0
static void Frame(void *user);
static void TestTour(Viewer *v)
{
    int variations = MS_VariationCount(v->scene) > 1 ? MS_VariationCount(v->scene) : 1;
    for (int i = 0; i < variations; i++) {
        if (i > 0) ShowVariation(v, (MS_GetVariation(v->scene) + 1) % variations);
        for (v->view = 0; v->view < v->scene->viewpointCount; v->view++) {
            v->cam = FromViewpoint(&v->scene->viewpoints[v->view]);
            int frames = 0;
            for (double end = GetTime() + TOUR_SECONDS; GetTime() < end; frames++) {
                if (WindowShouldClose() || IsKeyPressed(KEY_BACK)) return;
                Frame(v);
            }
            MS_LogGLErrors(LOG_ERROR, "in the test loop");
            TraceLog(LOG_INFO, "viewer: test loop: variation %d, viewpoint %d: %d frames in %.0f s", MS_GetVariation(v->scene),
                     v->view + 1, frames, TOUR_SECONDS);
        }
        v->view = 0;
    }
    TraceLog(LOG_INFO, "viewer: test loop done");
}

static int CompareTimes(const void *a, const void *b)
{
    double d = *(const double *)a - *(const double *)b;
    return (d > 0.0) - (d < 0.0);
}

// --time: the same view again and again into the picture, each frame until the GPU is done
static void TimeFrames(Viewer *v, RenderTexture target)
{
    double *ms = malloc((size_t)v->timeFrames * sizeof(double)), sum = 0.0;
    if (!ms) return;
    for (int i = 0; i < v->timeFrames; i++) {
        double start = GetTime();
        MS_Draw(v->scene, ToCamera3D(v->cam), target);
        glFinish();
        ms[i] = (GetTime() - start) * 1000.0;
        sum += ms[i];
        PollInputEvents();      // (the system's messages)
    }
    qsort(ms, (size_t)v->timeFrames, sizeof(double), CompareTimes);
    TraceLog(LOG_INFO, "viewer: time: variation %d view %d: mean %.2f median %.2f best %.2f worst %.2f ms, %d frames",
             MS_GetVariation(v->scene), v->view + 1, sum / v->timeFrames, ms[v->timeFrames / 2], ms[0], ms[v->timeFrames - 1], v->timeFrames);
    free(ms);

    // What each pass takes on the GPU, as its driver counts it, in frames of their own (counting costs time)
    double pass[R3D_PROFILER_PASS_COUNT] = { 0 }, total = 0.0;
    int frames = 0;
    R3D_ProfilerFrame f;
    R3D_SetProfilerEnabled(true);
    for (int i = 0; i < 5; i++) MS_Draw(v->scene, ToCamera3D(v->cam), target);
    R3D_FlushProfiler();
    for (; R3D_PopProfilerFrame(&f); frames++) {
        total += f.totalMs;
        for (int p = 0; p < R3D_PROFILER_PASS_COUNT; p++) pass[p] += f.passMs[p];
    }
    R3D_SetProfilerEnabled(false);
    for (int p = 0; p < R3D_PROFILER_PASS_COUNT && frames > 0; p++)
        if (pass[p] > 0.0) TraceLog(LOG_INFO, "viewer: pass: %-20s %8.2f ms", R3D_GetProfilerPassName((R3D_ProfilerPass)p), pass[p] / frames);
    if (frames > 0) TraceLog(LOG_INFO, "viewer: pass: %-20s %8.2f ms, %d frames", "whole frame", total / frames, frames);
}

// Shot mode: every picture asked for into AndroidPictureFolder(), as the desktop's are made: at a fixed size, the
// map's own code standing still
static int TakeShots(Viewer *v)
{
    const char *folder = AndroidPictureFolder();
    RenderTexture target = LoadRenderTexture(v->shotWidth, v->shotHeight);
    if (!folder || !target.id) return Fail("There is nowhere to put the pictures.");
    MS_ApplyRenderResolution(v->scene, v->shotWidth, v->shotHeight);
    MS_SetEffectTime(v->scene, v->effectTime);
    for (;;) {
        v->cam = FromViewpoint(&v->scene->viewpoints[v->view]);
        for (int i = 0; i < v->shotFrames; i++) {
            MS_Draw(v->scene, ToCamera3D(v->cam), target);
            BeginTextureMode(target);
            MS_DrawMapCode2D(v->scene);
            EndTextureMode();
            glFinish();
            PollInputEvents();
            if (WindowShouldClose()) AndroidEnd(1);
        }
        int variation = MS_GetVariation(v->scene);
        MS_LogGLErrors(LOG_ERROR, "in the frames of this shot");
        Image image = LoadImageFromTexture(target.texture);
        ImageFlipVertical(&image);
        ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
        if (!ExportImage(image, TextFormat("%s/variation-%d-view-%d.png", folder, variation, v->view + 1)))
            TraceLog(LOG_ERROR, "viewer: the picture could not be written");
        UnloadImage(image);
        TraceLog(LOG_INFO, "viewer: shot: variation-%d-view-%d.png", variation, v->view + 1);
        if (v->timeFrames > 0) TimeFrames(v, target);
        if (v->allViews && v->view + 1 < v->scene->viewpointCount) v->view++;
        else if (v->allVariations && variation + 1 < MS_VariationCount(v->scene)) {
            if (v->allViews) v->view = 0;
            ShowVariation(v, variation + 1);
            MS_ApplyRenderResolution(v->scene, v->shotWidth, v->shotHeight);
        } else break;
    }
    TraceLog(LOG_INFO, "viewer: shots done");
    return 0;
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
    // The touch controls come and go with what is used: a finger, or the mouse and the keyboard
    bool touch = PageWantsTouch() && !v->shotFrames;
    if (touch != v->touchShown) TouchReset(&v->touch);
    v->touchShown = touch;
    if (touch && (GetTime() >= v->layoutAt || v->unit != ScreenUnit())) LayOut(v);
    for (int action; (action = PageNextTouch()) >= 0; )
        if (touch) TouchEvent(&v->touch, (TouchAction)action, PageTouchId(), (Vector2){ (float)PageTouchX(), (float)PageTouchY() });
#else
    if (IsWindowResized()) {
        MS_ApplyRenderResolution(scene, GetScreenWidth(), GetScreenHeight());
#ifdef __ANDROID__
        LayOut(v);
#endif
    }
#endif
    Input in = ReadKeys(look);
    AddGamepad(&in, dt);
#ifdef __ANDROID__
    dt = fminf(dt, 0.1f);       // (an app in the background gets no frames either)
    if (GetTime() >= v->layoutAt) LayOut(v);    // (turned upside down the size is the same, the hole on the other side)
    AddTouch(v, &in);
#elif defined(__EMSCRIPTEN__)
    if (v->touchShown) AddTouch(v, &in);
#endif
    if (in.step) {
        int n = scene->viewpointCount;
        v->view = ((v->view + in.step) % n + n) % n;
        v->cam = FromViewpoint(&scene->viewpoints[v->view]);
    }
    Fly(&v->cam, &in, dt);
    if (in.variations && MS_VariationCount(scene) > 1)
        ShowVariation(v, (MS_GetVariation(scene) + in.variations) % MS_VariationCount(scene));

    bool showText = true;
#ifdef __EMSCRIPTEN__
    showText = !v->shotFrames;
    if (showText)                   // (a picture is of the map standing still: the same one every time)
#endif
    MS_UpdateMapCode(scene, dt);    // the map's own code: its steps and its update (nothing without one)

    BeginDrawing();
        ClearBackground(BLACK);
        MS_Draw(scene, ToCamera3D(v->cam), (RenderTexture){ 0 });   // one whole R3D frame
        MS_DrawMapCode2D(scene);
#ifdef __ANDROID__
        showText = false;
        TouchDraw(&v->touch, scene->viewpoints[v->view].name, MS_VariationName(scene, MS_GetVariation(scene)));
        (void)text;
#elif defined(__EMSCRIPTEN__)
        if (v->touchShown) {
            showText = false;
            TouchDraw(&v->touch, scene->viewpoints[v->view].name, MS_VariationName(scene, MS_GetVariation(scene)));
        }
#endif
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
    if (v->keptAgain > 0) {
        // Shadow maps and the like are drawn once and kept. Android's web view loses some of what is drawn while
        // shaders are still being compiled, without an error (seen on a Mali-G52: a dark patch near the camera, trees
        // without a shadow, until the app was started again). So a phone draws them a second time, two frames later
        if (--v->keptAgain == 1) MS_DrawKeptAgain(v->scene);    // (in the next frame, the one the page shows)
        if (v->keptAgain > 0) return;
    }
    if (!v->drawn) PageFirstFrame();
    v->drawn = true;
    if (v->shotFrames) NextShot(v);
    else if (v->tourSeconds > 0.0) NextOnTour(v);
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
#ifdef __ANDROID__
    AndroidBegin();
    argc = AndroidArguments(&argv);
#endif
    static Viewer viewer;               // (static: in a page the frames go on after main() has returned)
    Viewer *v = &viewer;
    v->opt = (WindowOptions){ .msaa = false, .fps = 144 };  // single-sampled: see the top comment
    const char *packageArg = NULL, *variationArg = NULL, *viewArg = "1", *qualityArg = NULL;
    float renderScale = 0;              // --render-scale; 0: not given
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
        else if (strcmp(argv[i], "--render-scale") == 0 && i + 1 < argc) {
            renderScale = strtof(argv[++i], NULL);
            if (!(renderScale >= 0.25f && renderScale <= 1.0f)) return Fail(SWITCH("render-scale") "%s: 0.25 to 1", argv[i]);
        }
#ifdef __ANDROID__
        // Shot mode: pictures of <frames> frames each into a folder instead of the flight (--view all, --variation all)
        else if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) v->shotFrames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--size") == 0 && i + 2 < argc) { v->shotWidth = atoi(argv[++i]); v->shotHeight = atoi(argv[++i]); }
        else if (strcmp(argv[i], "--effect-time") == 0 && i + 1 < argc) v->effectTime = atof(argv[++i]);
        else if (strcmp(argv[i], "--time") == 0 && i + 1 < argc) v->timeFrames = atoi(argv[++i]);
#endif
        else if (argv[i][0] == '-' || packageArg)
            return Fail("usage: %s [package] [--view <n>] [--variation <n|name>] [--quality potato|low|medium|high|ultra] [--render-scale <0.25..1>] "
                        "[--msaa | --no-msaa] [--vsync] [--fps <n>] [--finish] [--gl-debug]"
#ifdef __ANDROID__
                        " [--shot <frames> [--size <w> <h>] [--effect-time <s>] [--time <n>]]"
#endif
                        , argv[0]);
        else packageArg = argv[i];
    }
#ifdef __EMSCRIPTEN__
    v->shotFrames = PageShotFrames();
    v->tourSeconds = PageTourSeconds();
#endif
#ifdef TOUCH_DEVICE
    if (v->shotFrames && strcmp(viewArg, "all") == 0) { v->allViews = true; viewArg = "1"; }
    if (v->shotFrames && variationArg && strcmp(variationArg, "all") == 0) { v->allVariations = true; variationArg = "0"; }
#endif
#ifdef TOUCH_DEVICE
    // A phone's own presets, and one of them from the start: a map as written is made for a computer's GPU
#ifdef __EMSCRIPTEN__
    const bool phone = v->phone = PageIsPhone();
    if (phone) v->keptAgain = 3;
#else
    const bool phone = true;
#endif
    bool mobile = phone;
    if (!qualityArg) qualityArg = phone ? PHONE_QUALITY : "map";
    if (strncmp(qualityArg, "desktop-", 8) == 0) { mobile = false; qualityArg += 8; }
    else if (strncmp(qualityArg, "phone-", 6) == 0) { mobile = true; qualityArg += 6; }
    else if (strcmp(qualityArg, "map") == 0) qualityArg = NULL;
#else
    const bool mobile = false;
#endif
    if (qualityArg) {
        MS_QualityLevel level;
        if (!MS_QualityFromName(qualityArg, &level) || level == MS_QUALITY_CUSTOM) {
            return Fail(SWITCH("quality") "%s: the presets are potato, low, medium, high and ultra", qualityArg);
        }
        v->hasQuality = true;
        v->quality = mobile ? MS_QualityPresetMobile(level) : MS_QualityPreset(level);
    }
    if (renderScale > 0) {
        if (!v->hasQuality) v->quality = MS_QualityPreset(MS_QUALITY_ULTRA);
        v->hasQuality = true;
        v->quality.renderScale = renderScale;
    }

#ifdef __ANDROID__
    // An app opens its window first: that shows how the unpacking goes, and what went wrong
    if (v->shotWidth < 64 || v->shotHeight < 64) { v->shotWidth = 1600; v->shotHeight = 900; }
    // A picture that is only stretched linearly: the window itself gets fewer pixels, and the display stretches it
    int windowWidth = 0, windowHeight = 0;
    if (!v->shotFrames && v->hasQuality && v->quality.renderScale < 1.0f && v->quality.upscale == R3D_UPSCALE_LINEAR) {
        AndroidWindowSize(v->quality.renderScale, &windowWidth, &windowHeight);
        if (windowWidth > 0) v->quality.renderScale = 1.0f;
    }
    InitWindow(windowWidth, windowHeight, MAP_NAME);
    if (!IsWindowReady()) return Fail("This phone's graphics driver has no OpenGL ES 3.0, which this app needs.");
    AndroidKeepAwake();
    if (!AndroidHasFloatTargets()) return Fail("This phone's graphics driver can't draw into the image formats this app needs "
                                               "(EXT_color_buffer_float is missing).");
    if (!AndroidUnpack()) return Fail("%s", AndroidError());
    if (!AndroidLoadBegins()) TraceLog(LOG_WARNING, "viewer: the last start ended while the map was loading: too little memory?");
    AndroidShowLoading("Loading ...");
#endif

    char package[1024];
    if (packageArg) snprintf(package, sizeof(package), "%s", packageArg);
#ifdef __ANDROID__
    else snprintf(package, sizeof(package), "%s", MAP_NAME);        // (in the working folder: AndroidUnpack)
#else
    else {
        snprintf(package, sizeof(package), "%s%s", GetApplicationDirectory(), MAP_NAME);
        if (!DirectoryExists(package)) snprintf(package, sizeof(package), "%s", MAP_NAME);
    }
#endif

    // Read the package without the GPU: errors show before a window opens, and the sun's shadow map
    // size, cascades and taps (R3D init hints) are set before R3D_Init. MS_Upload below goes on from here.
    // Only the starting variation is built at the load (less memory, a shorter load); each other one is
    // built at its first switch (V: a short pause the first time), then kept, so later switches only show it.
    // A game that wants every switch instant leaves .variationBuild at its default, MS_VARIATIONS_PREBUILD.
    MS_LoadOptions load = { .noGpu = true, .variationBuild = MS_VARIATIONS_ON_SWITCH };
    MS_QualityLoadOptions(&v->quality, &load);
    v->scene = MS_Load(package, &load);
    if (!v->scene) { int code = Fail("%s", MS_LastError()); MS_ClearError(); return code; }
    load.variation = variationArg ? ResolveVariation(v->scene, variationArg) : 0;
    v->view = ResolveView(v->scene, viewArg);
    if (v->view < 0 || load.variation < 0) {
        MS_Unload(v->scene);
        MS_ClearError();
#ifdef __ANDROID__
        return Fail("The map has no viewpoint \"%s\" or no variation \"%s\".", viewArg, variationArg ? variationArg : "0");
#endif
        return 1;
    }

#ifdef __EMSCRIPTEN__
    // A phone's picture that is only stretched linearly: the canvas gets fewer pixels, and the page stretches it
    if (mobile && !v->shotFrames && v->hasQuality && v->quality.renderScale < 1.0f && v->quality.upscale == R3D_UPSCALE_LINEAR) {
        PageSetScale(v->quality.renderScale);
        v->quality.renderScale = 1.0f;
    }
    // Not resizable for raylib: it would take the page's size in CSS pixels at every step of a drag (FollowPage
    // does it instead). The browser sets the pace: no frame cap.
    InitWindow(PageWidth(), PageHeight(), MAP_NAME);
#elif !defined(__ANDROID__)
    SetConfigFlags((v->opt.msaa ? FLAG_MSAA_4X_HINT : 0) | (v->opt.vsync ? FLAG_VSYNC_HINT : 0) | FLAG_WINDOW_RESIZABLE);
    InitWindow(1600, 900, MAP_NAME);
    SetTargetFPS(v->opt.fps > 0 ? v->opt.fps : 0);
    TraceLog(LOG_INFO, "viewer: window: MSAA %s, vsync %s, fps cap %d (0: none), glFinish before the swap %s, "
             "GL debug %s", v->opt.msaa ? "4x" : "off", v->opt.vsync ? "on" : "off", v->opt.fps > 0 ? v->opt.fps : 0,
             v->opt.finish ? "on" : "off", v->opt.glDebug ? "on" : "off");
#endif
    MS_LogGLErrors(LOG_INFO, "after InitWindow");
#if defined(__ANDROID__)
    if (v->opt.glDebug) MS_BeginGLDebugOutput(AndroidGLProc);
#elif !defined(__EMSCRIPTEN__)
    if (v->opt.glDebug) MS_BeginGLDebugOutput(glfwGetProcAddress);
#endif
    MS_SetInitHints(v->scene);
#if defined(__EMSCRIPTEN__)
    R3D_SetHint(R3D_HINT_PHONE_GPU, phone);     // (the same picture, by the way that is fast there)
#endif
    if (!R3D_Init(GetScreenWidth(), GetScreenHeight())) {
        Fail("the renderer could not start on this graphics driver (the reason is in the log above)");
        MS_Unload(v->scene);
        CloseWindow();
        return 1;
    }
    R3D_SetAntiAliasingMode(R3D_ANTI_ALIASING_MODE_FXAA);
    MS_InitRenderer();                  // depth clamp for the sun's shadow (see monolith_scene.h)

    // The rest of the load: the scene that was read gets its models, textures and meshes
    if (!MS_Upload(v->scene, &load)) {
        Fail("%s", MS_LastError());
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
#ifdef TOUCH_DEVICE
    if (v->shotFrames) MS_StreamSettle(v->scene);   // (its pictures are of the finished scene)
#endif
    v->cam = FromViewpoint(&v->scene->viewpoints[v->view]);
    v->checkAt = GetTime() + 10.0;

#ifdef __EMSCRIPTEN__
    TouchReset(&v->touch);
    // The browser calls Frame from now on; nothing is freed, the browser drops a closed page whole
    emscripten_set_main_loop_arg(Frame, v, 0, false);
#elif defined(__ANDROID__)
    // Two frames compile the shaders that the map draws with: still loading, and what the driver refuses shows here
    for (int i = 0; i < 2 && !v->shotFrames; i++) MS_Draw(v->scene, ToCamera3D(v->cam), (RenderTexture){ 0 });
    if (v->shotFrames) {
        int code = TakeShots(v);
        AndroidLoaded();
        AndroidEnd(code);
    }
    AndroidLoaded();
    if (AndroidLoggedError()) return Fail("This phone can't draw the map:\n%s", AndroidLoggedError());
    LayOut(v);
    TouchReset(&v->touch);
    AndroidTouch(&v->touch);
    if (AndroidTestLoop()) TestTour(v);
    else while (!WindowShouldClose() && !IsKeyPressed(KEY_BACK)) Frame(v);
    AndroidEnd(0);              // the process ends with it: nothing to free, and nothing left for the next start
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
