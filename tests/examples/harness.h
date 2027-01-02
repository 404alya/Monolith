// harness.h -- test build of the examples: headless screenshots and benchmarks, no change to their source.
// Force-included (-include) by `./build.sh examples test|lsan`; a test binary runs only with --shot <file>
// or --bench <report> (a hidden window), never a visible one. Frame time is a fixed 1/60 s.
// Reference: docs/code/harness.md
#ifndef MONOLITH_TEST_HARNESS_H
#define MONOLITH_TEST_HARNESS_H

#include <raylib.h>
#include <r3d/r3d.h>
#include "monolith_scene.h"     // (declarations only: programs without the runtime never call it)
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#   include <sys/utsname.h>
#endif

#define HARNESS_FRAMES 30

// Bench mode: as monolith's --bench --headless (src/bench.h, src/main.c)
#define HARNESS_BENCH_W 1920
#define HARNESS_BENCH_H 1006
#define HARNESS_BENCH_WARMUP 60
#define HARNESS_BENCH_FRAMES 600
#define HARNESS_BENCH_LIMIT 1000000
#define HARNESS_STRESS_WARM_FRAME 120  // the warm paint burst: this many timed frames after the first (the cold one)
#define HARNESS_BENCH_NO_DRAW 600       // frames without an MS_Draw before the bench gives up

static struct {
    const char *path;       // --shot <file>
    RenderTexture target;   // where the frames go (made right after InitWindow)
    int frame;
    bool done;              // the shot is saved: WindowShouldClose returns true
} harness;

// Bench mode state; the tables are heap arrays sized by the scene's viewpoints
static struct {
    const char *report;     // --bench <report.md> (NULL: no bench)
    const char *note;       // --note
    int frames;             // timed frames per viewpoint
    int argc;               // the whole command line, for the report
    char **argv;
    MS_Scene *scene;        // the scene of the first MS_Draw (the one that is measured)
    int views;
    double *times;          // [view * frames + frame], seconds
    int *shadowUpdates;     // per view: timed frames whose MS_Draw re-rendered the sun's shadow
    int view, frame;        // frame < 0: warmup
    double last;            // GetTime() at the end of the previous frame
    bool failed;
    // --paint-stress <N> [--paint-stress-view <n>] (runtime paint, docs/painting.md 19): two bursts of N paints, a cold
    // one in the first timed frame of the view and a warm one HARNESS_STRESS_WARM_FRAME frames later
    int stressN;            // 0: off, -1: a bad value
    int stressView;         // the viewpoint (0-based) whose frames carry the bursts
    struct HarnessBurst {
        bool done;
        int frame;                  // the timed frame the burst ran in
        int cast, accepted;         // rays cast, hits kept
        int status[6];              // the N paint calls by MS_PaintStatus (ok, miss, off, not paintable, too large, full)
        double rayMs, paintMs, commitMs;    // CPU time: the raycasts, the N MS_PaintHit calls, the MS_PaintCommit after them
        int rects;                  // MS_PaintRuntimeStats.lastCommitRects / lastCommitTexels after that commit
        long long texels;
        int regions, atlases, growths;
    } burst[2];
} harnessBench = { .frames = HARNESS_BENCH_FRAMES };

// The calls below use the real functions: the
// macros that route the program's calls here are only defined at the end of this file
static inline void HarnessSetConfigFlags(unsigned int flags)
{
    SetConfigFlags((flags & ~(unsigned int)(FLAG_WINDOW_RESIZABLE | FLAG_FULLSCREEN_MODE | FLAG_VSYNC_HINT)) | FLAG_WINDOW_HIDDEN);
}

static inline void HarnessInitWindow(int width, int height, const char *title)
{
    (void)title;
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    if (harnessBench.report) InitWindow(HARNESS_BENCH_W, HARNESS_BENCH_H, "monolith-bench");
    else InitWindow(width, height, "monolith-shot");
    harness.target = LoadRenderTexture(GetScreenWidth(), GetScreenHeight());
}

static inline void HarnessCloseWindow(void)
{
    if (harness.target.id) UnloadRenderTexture(harness.target);
    harness.target = (RenderTexture){ 0 };
    CloseWindow();
}

// #region Bench mode

// Only needed for glFinish(). Declared by hand rather than via <GL/gl.h> / <windows.h> (which
// clash with raylib); on Windows x64 there is a single calling convention (as src/main.c).
extern void glFinish(void);
#define HARNESS_GL_VENDOR   0x1F00
#define HARNESS_GL_RENDERER 0x1F01
#define HARNESS_GL_VERSION  0x1F02
extern const unsigned char *glGetString(unsigned int name);

// The camera of timed frame `frame` (< 0: warmup) at viewpoint `view`: monolith's spectator at the
// viewpoint's eye (src/spectator.c: LookAngles, SpectatorCamera), its yaw turned as src/main.c's
// bench loop turns it
static inline Camera3D HarnessBenchCamera(const MS_Scene *scene, int view, int frame, int frames)
{
    Vector3 eye = scene->viewpoints[view].eye, target = scene->viewpoints[view].target;
    Vector3 d = { target.x - eye.x, target.y - eye.y, target.z - eye.z };
    float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len > 0.0f) { d.x /= len; d.y /= len; d.z /= len; }
    float yaw = atan2f(d.x, d.z);
    float pitch = asinf(d.y < -1.0f ? -1.0f : d.y > 1.0f ? 1.0f : d.y);
    yaw += 2.0f * PI * (float)(frame > 0 ? frame : 0) / frames;
    Vector3 dir = { cosf(pitch) * sinf(yaw), sinf(pitch), cosf(pitch) * cosf(yaw) };
    return (Camera3D){
        .position = eye,
        .target = { eye.x + dir.x, eye.y + dir.y, eye.z + dir.z },
        .up = { 0, 1, 0 },
        .fovy = 70.0f,
        .projection = CAMERA_PERSPECTIVE,
    };
}

// The CPU's model name, as src/bench.c's CpuName: Linux the first "model name" of /proc/cpuinfo,
// Windows PROCESSOR_IDENTIFIER. False when unknown.
static inline bool HarnessCpuName(char *out, size_t size)
{
#ifdef _WIN32
    const char *id = getenv("PROCESSOR_IDENTIFIER");
    if (!id || !id[0]) return false;
    snprintf(out, size, "%s", id);
    return true;
#else
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) return false;
    char line[512];
    bool found = false;
    while (!found && fgets(line, sizeof(line), f)) {
        if (strncmp(line, "model name", 10) != 0) continue;
        const char *v = strchr(line, ':');
        if (!v) continue;
        v++;
        while (*v == ' ' || *v == '\t') v++;
        snprintf(out, size, "%s", v);
        out[strcspn(out, "\r\n")] = 0;
        found = out[0] != 0;
    }
    fclose(f);
    return found;
#endif
}

// Statistics of one viewpoint's frame times (or all of them): src/bench.c's ComputeBenchStats
// (average, 1 % low = the average of the slowest 1 % of frames, worst) plus nearest-rank
// percentiles of the sorted times
typedef struct {
    double avgMs, avgFps, lowFps, worstMs, medianMs, p95Ms, p99Ms;
} HarnessBenchStats;

static inline int HarnessCompareTimes(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static inline HarnessBenchStats HarnessComputeStats(const double *times, int n)
{
    HarnessBenchStats st = { 0 };
    double *sorted = malloc(sizeof(double) * (size_t)(n > 0 ? n : 1));
    if (!sorted || n <= 0) { free(sorted); return st; }
    double sum = 0.0;
    for (int i = 0; i < n; i++) { sum += times[i]; sorted[i] = times[i]; }
    qsort(sorted, (size_t)n, sizeof(double), HarnessCompareTimes);      // ascending
    int lowCount = n / 100 > 0 ? n / 100 : 1;
    double slow = 0.0;
    for (int a = 0; a < lowCount; a++) slow += sorted[n - 1 - a];
    slow /= lowCount;
    double avg = sum / n;
    int p95 = (int)ceil(0.95 * n) - 1, p99 = (int)ceil(0.99 * n) - 1;
    st.avgMs = avg * 1000.0;
    st.avgFps = 1.0 / avg;
    st.lowFps = 1.0 / slow;
    st.worstMs = sorted[n - 1] * 1000.0;
    st.medianMs = (n % 2 ? sorted[n / 2] : 0.5 * (sorted[n / 2 - 1] + sorted[n / 2])) * 1000.0;
    st.p95Ms = sorted[p95 < 0 ? 0 : p95] * 1000.0;
    st.p99Ms = sorted[p99 < 0 ? 0 : p99] * 1000.0;
    free(sorted);
    return st;
}

// --paint-stress <N>: N paints in one frame, deterministic. The points: a grid of about 4N rays through the screen of
// the view's first timed frame's camera (walked in a stride order so the first hits spread over the screen); a hit is
// kept when it is nearer than 100 m and its object is no wall-sized face (the second largest extent of its bounds is
// under 30 m: a 500 m ground plane is `too large` by design), until N are kept (fewer: they are cycled). Each paint is
// MS_PaintHit of a kept hit with a small disc (8 cm, colour by index). `shift` (0 or 1) moves the grid by a quarter
// cell: the warm burst paints near the cold one's points, in regions that exist by then. The burst is timed in parts:
// raycasts, paint calls, then an explicit MS_PaintCommit (the next draw has nothing to upload).
static inline void HarnessPaintBurst(MS_Scene *scene, Camera3D camera, int which)
{
    struct HarnessBurst *bu = &harnessBench.burst[which];
    int n = harnessBench.stressN, w = GetScreenWidth(), h = GetScreenHeight();
    int total = 4 * n;
    int cols = (int)ceilf(sqrtf((float)total * (float)w / (float)h));
    if (cols < 1) cols = 1;
    int rows = (total + cols - 1) / cols;
    int cells = cols * rows;
    MS_SurfaceHit *kept = malloc(sizeof(MS_SurfaceHit) * (size_t)n);
    if (!kept) { fprintf(stderr, "bench: out of memory (paint stress)\n"); harnessBench.failed = harness.done = true; return; }
    int stride = 7919;          // (a prime: the walk visits every cell once when cells isn't a multiple of it)
    while (stride < cells && cells % stride == 0) stride += 2;
    int keptN = 0;
    double t0 = GetTime();
    for (int k = 0; k < cells && keptN < n; k++) {
        int cell = (int)(((long long)k * stride) % cells);
        Vector2 at = { ((float)(cell % cols) + 0.5f + 0.25f * (float)which) * (float)w / (float)cols,
                       ((float)(cell / cols) + 0.5f + 0.25f * (float)which) * (float)h / (float)rows };
        Ray ray = GetScreenToWorldRay(at, camera);
        MS_SurfaceHit hit;
        bu->cast++;
        if (!MS_RaycastSurface(scene, ray.position, ray.direction, 100.0f, &hit)) continue;
        BoundingBox bb = MS_ObjectBounds(scene, hit.hit.obj);
        float e[3] = { bb.max.x - bb.min.x, bb.max.y - bb.min.y, bb.max.z - bb.min.z };
        float big = fmaxf(e[0], fmaxf(e[1], e[2])), small = fminf(e[0], fminf(e[1], e[2]));
        float mid = e[0] + e[1] + e[2] - big - small;
        if (mid > 30.0f) continue;
        kept[keptN++] = hit;
    }
    bu->rayMs = (GetTime() - t0) * 1000.0;
    bu->accepted = keptN;
    t0 = GetTime();
    for (int i = 0; i < n && keptN > 0; i++) {
        MS_PaintBrush brush = { .size = 0.08f, .rotation = 0.0f, .blend = MS_PAINT_OVER, .shape = MS_PAINT_DISC,
                                .color = { (unsigned char)(i * 37 + which * 90), (unsigned char)(i * 91), (unsigned char)(i * 13 + 60), 255 } };
        MS_PaintStatus st = MS_PaintHit(scene, &kept[i % keptN], &brush);
        bu->status[st <= MS_PAINT_FULL ? st : MS_PAINT_MISS]++;
    }
    bu->paintMs = (GetTime() - t0) * 1000.0;
    t0 = GetTime();
    MS_PaintCommit(scene);
    bu->commitMs = (GetTime() - t0) * 1000.0;
    MS_PaintRuntimeStats st;
    if (MS_GetPaintRuntimeStats(scene, &st)) {
        bu->rects = st.lastCommitRects;
        bu->texels = st.lastCommitTexels;
        bu->regions = st.regions;
        bu->atlases = st.atlases;
        bu->growths = st.growths;
    }
    free(kept);
}

// The stress run's lines (stdout, and with f the report): per burst the statuses and CPU parts, the burst frame's
// whole time, the next 10 frames, and what the commit uploaded; `times` are the stress view's frame times
static inline void HarnessStressReport(FILE *f, const double *times, int frames)
{
    if (f) fprintf(f, "\n## Paint stress (view %d, N = %d)\n\n", harnessBench.stressView + 1, harnessBench.stressN);
    for (int w = 0; w < 2; w++) {
        const struct HarnessBurst *bu = &harnessBench.burst[w];
        char line[900];
        if (!bu->done) {
            snprintf(line, sizeof(line), "paint stress %s burst: not run (needs %d timed frames)", w ? "warm" : "cold",
                     HARNESS_STRESS_WARM_FRAME + 12);
        } else {
            double burstMs = times[bu->frame] * 1000.0, next = 0.0, nextMax = 0.0;
            int nNext = frames - 1 - bu->frame < 10 ? frames - 1 - bu->frame : 10;
            for (int i = 1; i <= nNext; i++) {
                double t = times[bu->frame + i] * 1000.0;
                next += t;
                if (t > nextMax) nextMax = t;
            }
            snprintf(line, sizeof(line),
                     "paint stress %s burst (frame %d): %d paints (ok %d, miss %d, off %d, not paintable %d, too large %d, full %d) on %d kept hits of %d rays; "
                     "raycasts %.2f ms, paint calls %.2f ms, MS_PaintCommit %.2f ms (uploaded %d rects, %lld texels); the burst frame %.2f ms; "
                     "the next %d frames avg %.2f ms max %.2f ms; regions %d, atlases %d, growths %d",
                     w ? "warm" : "cold", bu->frame, harnessBench.stressN, bu->status[0], bu->status[1], bu->status[2], bu->status[3],
                     bu->status[4], bu->status[5], bu->accepted, bu->cast, bu->rayMs, bu->paintMs, bu->commitMs, bu->rects, bu->texels,
                     burstMs, nNext, nNext > 0 ? next / nNext : 0.0, nextMax, bu->regions, bu->atlases, bu->growths);
        }
        if (f) fprintf(f, "%s\n\n", line);
        else printf("%s\n", line);
    }
}

// Prints the results and writes the Markdown report (the layout of src/bench.c's WriteBenchReport,
// without the GPU pass table); false when it can't be written
static inline bool HarnessWriteBenchReport(void)
{
    const MS_Scene *scene = harnessBench.scene;
    int views = harnessBench.views, n = harnessBench.frames;
    HarnessBenchStats *stats = calloc((size_t)views + 1, sizeof(HarnessBenchStats));
    if (!stats) { fprintf(stderr, "bench: out of memory\n"); return false; }
    for (int v = 0; v < views; v++) stats[v] = HarnessComputeStats(harnessBench.times + (size_t)v * n, n);
    stats[views] = HarnessComputeStats(harnessBench.times, views * n);     // all frames together
    int rw = 0, rh = 0;
    R3D_GetResolution(&rw, &rh);
    int shadowSize = scene->sun.shadowSize;
    float shadowRange = scene->sun.light.range;

    // stdout (as monolith's)
    printf("\nbench: %dx%d (R3D %dx%d), shadow %d px / %.0f m, %d frames per view, spinning camera, harness\n",
           harness.target.texture.width, harness.target.texture.height, rw, rh, shadowSize, shadowRange, n);
    printf("%-16s %9s %9s %9s %9s %9s %9s %9s\n", "view", "avg ms", "avg fps", "1% low", "median", "p95", "p99", "sh.upd");
    for (int v = 0; v < views; v++)
        printf("%-16s %9.3f %9.1f %9.1f %9.3f %9.3f %9.3f %9d\n", scene->viewpoints[v].name, stats[v].avgMs,
               stats[v].avgFps, stats[v].lowFps, stats[v].medianMs, stats[v].p95Ms, stats[v].p99Ms,
               harnessBench.shadowUpdates[v]);
    printf("%-16s %9.3f %9.1f %9.1f %9.3f %9.3f %9.3f\n", "ALL", stats[views].avgMs, stats[views].avgFps,
           stats[views].lowFps, stats[views].medianMs, stats[views].p95Ms, stats[views].p99Ms);
    if (harnessBench.stressN > 0) HarnessStressReport(NULL, harnessBench.times + (size_t)harnessBench.stressView * n, n);

    FILE *f = fopen(harnessBench.report, "w");
    if (!f) { perror(harnessBench.report); free(stats); return false; }
    time_t now = time(NULL);
    char when[32];
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", localtime(&now));
    const char *vsyncEnv = getenv("__GL_SYNC_TO_VBLANK"), *vblankEnv = getenv("vblank_mode");
    R3D_Environment *env = R3D_GetEnvironment();

    fprintf(f, "# Benchmark %s\n\n", when);
    if (harnessBench.note && harnessBench.note[0]) fprintf(f, "> %s\n\n", harnessBench.note);
    fprintf(f, "## Setup\n\n");
    fprintf(f, "| | |\n|---|---|\n");
    fprintf(f, "| GPU | %s |\n", (const char *)glGetString(HARNESS_GL_RENDERER));
    fprintf(f, "| Driver | %s / %s |\n", (const char *)glGetString(HARNESS_GL_VENDOR), (const char *)glGetString(HARNESS_GL_VERSION));
    char cpu[256];
    if (HarnessCpuName(cpu, sizeof(cpu))) fprintf(f, "| CPU | %s |\n", cpu);
#ifdef _WIN32
    fprintf(f, "| System | Windows (x86_64, MinGW-w64 build) |\n");
#else
    struct utsname un;
    if (uname(&un) == 0) fprintf(f, "| System | %s %s (%s) |\n", un.sysname, un.release, un.machine);
#endif
    fprintf(f, "| Resolution | %d x %d (R3D %d x %d) |\n", harness.target.texture.width, harness.target.texture.height, rw, rh);
    fprintf(f, "| Map | `%s` (format %d, %d boxes, %d materials, %d lights) |\n", scene->path, scene->formatVersion,
            scene->boxCount, scene->materialCount, scene->lightCount);
    fprintf(f, "| Program | `%s`: the scene runtime as this program builds it (tests/examples/harness.h bench mode) |\n",
            harnessBench.argv[0]);
    fprintf(f, "| Sun shadow | %d px, range %.0f m |\n", shadowSize, shadowRange);
    fprintf(f, "| Effects | volFog %s, fog %s, SSAO %s, SSIL %s, bloom %s, exposure %.3g |\n",
            env->volumetricFog.enabled ? "on" : "off", env->fog.mode ? "on" : "off",
            env->ssao.enabled ? TextFormat("on (%d samples, radius %.2g)", env->ssao.sampleCount, env->ssao.radius) : "off",
            env->ssil.enabled ? TextFormat("on (%d samples, radius %.2g)", env->ssil.sampleCount, env->ssil.radius) : "off",
            env->bloom.mode ? TextFormat("on (intensity %.2g, levels %.2g)", env->bloom.intensity, env->bloom.levels) : "off",
            env->tonemap.exposure);
    fprintf(f, "| Vsync | app off; `__GL_SYNC_TO_VBLANK=%s`, `vblank_mode=%s` |\n",
            vsyncEnv ? vsyncEnv : "(unset)", vblankEnv ? vblankEnv : "(unset)");
    fprintf(f, "| Window | headless: hidden window, offscreen target, glFinish per frame (no presentation) |\n");
    fprintf(f, "| Method | per viewpoint: %d warmup frames, then %d timed frames while the camera spins 360 deg "
               "(the camera passed to MS_Draw is replaced) |\n", HARNESS_BENCH_WARMUP, n);
    fprintf(f, "| GPU profiler | off (the harness doesn't enable it) |\n");
    fprintf(f, "| Command |");
    for (int i = 0; i < harnessBench.argc; i++) fprintf(f, " `%s`", harnessBench.argv[i]);
    fprintf(f, " |\n\n");

    fprintf(f, "## Results\n\n");
    fprintf(f, "| View | Avg ms | Avg FPS | 1%% low FPS | Worst ms | Median ms | p95 ms | p99 ms | Shadow updates |\n"
               "|---|---:|---:|---:|---:|---:|---:|---:|---:|\n");
    int allUpdates = 0;
    for (int v = 0; v < views; v++) {
        fprintf(f, "| %s | %.3f | %.1f | %.1f | %.2f | %.3f | %.3f | %.3f | %d / %d |\n", scene->viewpoints[v].name,
                stats[v].avgMs, stats[v].avgFps, stats[v].lowFps, stats[v].worstMs, stats[v].medianMs, stats[v].p95Ms,
                stats[v].p99Ms, harnessBench.shadowUpdates[v], n);
        allUpdates += harnessBench.shadowUpdates[v];
    }
    fprintf(f, "| **All** | **%.3f** | **%.1f** | %.1f | %.2f | %.3f | %.3f | %.3f | %d / %d |\n", stats[views].avgMs,
            stats[views].avgFps, stats[views].lowFps, stats[views].worstMs, stats[views].medianMs, stats[views].p95Ms,
            stats[views].p99Ms, allUpdates, views * n);
    if (harnessBench.stressN > 0) HarnessStressReport(f, harnessBench.times + (size_t)harnessBench.stressView * n, n);
    bool ok = fclose(f) == 0;
    free(stats);
    printf("report: %s\n", harnessBench.report);
    fflush(stdout);
    return ok;
}

// After every frame: wait for the GPU, time the frame, step the viewpoint; the report after the last
static inline void HarnessBenchEndFrame(void)
{
    glFinish();
    double now = GetTime();
    if (!harnessBench.scene) {      // nothing measured yet: the program hasn't drawn a scene
        if (++harness.frame >= HARNESS_BENCH_NO_DRAW) {
            fprintf(stderr, "bench: no MS_Draw in %d frames (bench mode measures a scene drawn with MS_Draw)\n", harness.frame);
            harnessBench.failed = harness.done = true;
        }
        return;
    }
    int n = harnessBench.frames;
    if (harnessBench.frame >= 0) harnessBench.times[(size_t)harnessBench.view * n + harnessBench.frame] = now - harnessBench.last;
    harnessBench.last = now;
    if (++harnessBench.frame < n) return;
    harnessBench.frame = -HARNESS_BENCH_WARMUP;
    if (++harnessBench.view < harnessBench.views) return;
    if (!HarnessWriteBenchReport()) harnessBench.failed = true;
    harness.done = true;
}

// #endregion

static inline void HarnessEndDrawing(void)
{
    EndDrawing();
    if (harnessBench.report) {
        if (!harness.done) HarnessBenchEndFrame();
        return;
    }
    if (harness.done || ++harness.frame < HARNESS_FRAMES) return;
    Image img = LoadImageFromTexture(harness.target.texture);
    ImageFlipVertical(&img);                                // GL textures are bottom-up
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8);     // no alpha, like monolith --shot
    bool ok = ExportImage(img, harness.path);
    UnloadImage(img);
    printf("%s %s\n", ok ? "saved" : "failed to save", harness.path);
    fflush(stdout);
    harness.done = true;
}

static inline bool HarnessWindowShouldClose(void) { return harness.done || WindowShouldClose(); }
static inline float HarnessGetFrameTime(void) { return 1.0f / 60.0f; }
static inline void HarnessNoInt(int v) { (void)v; }
static inline void HarnessNoArgs(void) { }

static inline void HarnessBeginPro(R3D_View view)
{
    if (view.target.id == 0) view.target = harness.target;
    R3D_BeginPro(view);
}

static inline void HarnessBeginEx(R3D_Camera camera)
{
    HarnessBeginPro((R3D_View){ .camera = camera, .target = harness.target });
}

static inline void HarnessBegin(Camera3D camera)
{
    HarnessBeginPro((R3D_View){ .camera = R3D_CameraFromRL(camera), .target = harness.target });
}

static inline bool HarnessDraw(MS_Scene *scene, Camera3D camera, RenderTexture target)
{
    static const MS_Scene *settled;
    if (scene != settled) MS_StreamSettle(scene);       // (pictures and times of the finished scene, not of its first frames)
    settled = scene;
    if (!harnessBench.report || harness.done) return MS_Draw(scene, camera, target.id ? target : harness.target);

    // Bench mode: the first scene drawn is the one measured, with the bench's camera
    if (!harnessBench.scene) {
        int views = scene->viewpointCount;
        harnessBench.times = calloc((size_t)(views > 0 ? views : 1) * (size_t)harnessBench.frames, sizeof(double));
        harnessBench.shadowUpdates = calloc((size_t)(views > 0 ? views : 1), sizeof(int));
        if (views <= 0 || !harnessBench.times || !harnessBench.shadowUpdates) {
            fprintf(stderr, "bench: %s\n", views <= 0 ? "the scene has no viewpoints" : "out of memory");
            harnessBench.failed = harness.done = true;
            return MS_Draw(scene, camera, target.id ? target : harness.target);
        }
        if (harnessBench.stressN > 0 && harnessBench.stressView >= views) {
            fprintf(stderr, "bench: --paint-stress-view %d: the scene has %d viewpoints\n", harnessBench.stressView + 1, views);
            harnessBench.failed = harness.done = true;
            return MS_Draw(scene, camera, target.id ? target : harness.target);
        }
        harnessBench.scene = scene;
        harnessBench.views = views;
        harnessBench.view = 0;
        harnessBench.frame = -HARNESS_BENCH_WARMUP;
    }
    if (scene == harnessBench.scene)
        camera = HarnessBenchCamera(scene, harnessBench.view, harnessBench.frame, harnessBench.frames);
    if (harnessBench.stressN > 0 && scene == harnessBench.scene && harnessBench.view == harnessBench.stressView &&
        (harnessBench.frame == 0 || harnessBench.frame == HARNESS_STRESS_WARM_FRAME)) {
        int which = harnessBench.frame == 0 ? 0 : 1;
        if (!harnessBench.burst[which].done && (which == 0 || harnessBench.frames >= HARNESS_STRESS_WARM_FRAME + 12)) {
            harnessBench.burst[which].done = true;
            harnessBench.burst[which].frame = harnessBench.frame;
            // (the first timed frame's camera for both: the warm burst paints the same surfaces, wherever the camera has turned)
            HarnessPaintBurst(scene, HarnessBenchCamera(scene, harnessBench.view, 0, harnessBench.frames), which);
        }
    }
    bool shadow = MS_Draw(scene, camera, target.id ? target : harness.target);
    if (scene == harnessBench.scene && shadow && harnessBench.frame >= 0) harnessBench.shadowUpdates[harnessBench.view]++;
    return shadow;
}

// Bench mode: the render resolution follows the bench window, whatever size the program asks for
static inline void HarnessApplyRenderResolution(MS_Scene *scene, int width, int height)
{
    if (harnessBench.report) { width = GetScreenWidth(); height = GetScreenHeight(); }
    MS_ApplyRenderResolution(scene, width, height);
}

// The example's main, renamed (HARNESS_MAIN_NO_ARGS: it is `int main(void)`)
#ifdef HARNESS_MAIN_NO_ARGS
int HarnessExampleMain(void);
#define HARNESS_CALL_MAIN(argc, argv) ((void)(argc), (void)(argv), HarnessExampleMain())
#else
int HarnessExampleMain(int argc, char **argv);
#define HARNESS_CALL_MAIN(argc, argv) HarnessExampleMain((argc), (argv))
#endif

// --shot <file>, --bench <report.md>, --bench-frames <n>, --note <text>, --paint-stress <n> and --paint-stress-view <n> are the harness's;
// every other argument goes to the example
int main(int argc, char **argv)
{
    char **args = malloc(sizeof(char *) * (size_t)(argc + 1));
    if (!args) return 1;
    int n = 0;
    bool framesSet = false;
    for (int i = 0; i < argc; i++) {
        if (i > 0 && strcmp(argv[i], "--shot") == 0 && i + 1 < argc) harness.path = argv[++i];
        else if (i > 0 && strcmp(argv[i], "--bench") == 0 && i + 1 < argc) harnessBench.report = argv[++i];
        else if (i > 0 && strcmp(argv[i], "--bench-frames") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            harnessBench.frames = v < 10 ? 10 : v > HARNESS_BENCH_LIMIT ? HARNESS_BENCH_LIMIT : (int)v;
            framesSet = true;
        }
        else if (i > 0 && strcmp(argv[i], "--note") == 0 && i + 1 < argc) harnessBench.note = argv[++i];
        else if (i > 0 && strcmp(argv[i], "--paint-stress-view") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            harnessBench.stressView = v < 1 ? -1 : v > 100000 ? 100000 : (int)v - 1;
        }
        else if (i > 0 && strcmp(argv[i], "--paint-stress") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            harnessBench.stressN = v < 1 ? -1 : v > 100000 ? 100000 : (int)v;
        }
        else args[n++] = argv[i];
    }
    args[n] = NULL;
    const char *refuse = NULL;
    if (harness.path && harnessBench.report) refuse = "--shot and --bench can't be combined";
    else if (!harness.path && !harnessBench.report)
        refuse = "test build: needs --shot <file> or --bench <report.md> (it never opens a visible window; the plain "
                 "example is examples/build/<platform>/)";
    else if (!harnessBench.report && (framesSet || harnessBench.note)) refuse = "--bench-frames and --note need --bench";
    else if (harnessBench.stressView != 0 && harnessBench.stressN == 0) refuse = "--paint-stress-view goes with --paint-stress <N>";
    else if (harnessBench.stressView < 0) refuse = "--paint-stress-view <n> takes a viewpoint number (1-based)";
    else if (harnessBench.stressN != 0 && (!harnessBench.report || harnessBench.stressN < 0))
        refuse = "--paint-stress <N> (1..100000) needs --bench; the example must load its scene with runtimePaint";
    if (refuse) {
        fprintf(stderr, "%s: %s\n", argv[0], refuse);
        free(args);
        return 1;
    }
    harnessBench.argc = argc;
    harnessBench.argv = argv;
    int status = HARNESS_CALL_MAIN(n, args);
    free(args);
    free(harnessBench.times);
    free(harnessBench.shadowUpdates);
    return harnessBench.failed && status == 0 ? 1 : status;
}

#define main                HarnessExampleMain
#define SetConfigFlags      HarnessSetConfigFlags
#define InitWindow          HarnessInitWindow
#define CloseWindow         HarnessCloseWindow
#define EndDrawing          HarnessEndDrawing
#define WindowShouldClose   HarnessWindowShouldClose
#define GetFrameTime        HarnessGetFrameTime
#define SetTargetFPS        HarnessNoInt
#define DisableCursor       HarnessNoArgs
#define EnableCursor        HarnessNoArgs
#undef R3D_Begin
#undef R3D_BeginEx
#undef R3D_BeginPro
#define R3D_Begin           HarnessBegin
#define R3D_BeginEx         HarnessBeginEx
#define R3D_BeginPro        HarnessBeginPro
#define MS_Draw             HarnessDraw
#define MS_ApplyRenderResolution HarnessApplyRenderResolution

#endif
