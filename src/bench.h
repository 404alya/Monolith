// Benchmark report
#ifndef MONOLITH_BENCH_H
#define MONOLITH_BENCH_H

#include "common.h"
#include <r3d/r3d_profiler.h>

#define BENCH_WARMUP 60
#define BENCH_FRAMES 600     // timed frames per viewpoint by default; --bench-frames changes it
#define BENCH_FRAMES_LIMIT 1000000  // sanity cap of --bench-frames (the tables are heap arrays)

extern int benchFrames;
extern bool benchStill;      // --bench-still: the camera doesn't spin
extern bool benchFrameReuse; // --frame-reuse: timed frames composite the cached scene image
extern bool benchProfile;    // per-pass GPU timings (R3D profiler), default on if compiled in
extern const char *benchQuality;    // quality preset name of the run (settings.c), for the report
extern const char *benchViewsArg;   // --bench-views: 1-based viewpoints to visit, "1,3,4" (NULL = all)

// --bench-fly: instead of standing at viewpoints the camera flies a path through them, one step of
// speed / BENCH_FLY_FPS per frame. BenchInit then sets benchFrames to the path's frames (at most
// benchFlyCap) and benchViewCount to 1.
#define BENCH_FLY_FPS 60
#define BENCH_FLY_FRAMES_CAP 3600
#define BENCH_FLY_SPEED 40.0f       // m/s
extern bool benchFly;
extern float benchFlySpeed;
extern int benchFlyCap;             // --bench-frames when given, else BENCH_FLY_FRAMES_CAP
// The camera of timed frame `frame` (warmup frames < 0: the path's start)
Vector3 BenchFlyPose(int frame, float *yaw, float *pitch);

// Once per frame of the bench loop (view, frame: frame < 0 in warmup): the place for per-frame
// counters (VRAM peak now; chunk streaming later)
void BenchFrameHook(int view, int frame);

// The viewpoints the bench visits, in order: indices into scene->viewpoints (BenchInit).
// Bench view v (tables, profiler tags, report columns) is viewpoint benchViewList[v].
extern int *benchViewList;
extern int benchViewCount;

// Profiler tag of a timed bench frame (warmup frames use -1)
#define BENCH_TAG(view, frame) ((view) * benchFrames + (frame))

// The view list (from benchViewsArg and the loaded scene) and the per-view profile tables
// (heap). Returns 0, 1 out of memory, 2 a bad --bench-views list (MS_LastError says why).
// BenchFree releases them.
unsigned char BenchInit(void);
void BenchFree(void);

// Accumulates finished R3D profiler frames of timed bench frames; call once per frame
// (results arrive a few frames late, so also once after the run with flush = true).
void BenchCollectProfile(bool flush);
// CPU times of a timed frame: loop start until just before the headless glFinish, and
// the R3D_End() call alone (command submission; the GPU runs asynchronously meanwhile)
void BenchAddCpuTime(int view, double frameSeconds, double r3dEndSeconds);

// times[view * benchFrames + frame]
void WriteBenchReport(const double *times, const int *shadowUpdates, int shadowSize,
                      float shadowRange, bool shadowReuse, bool headless, const char *note, int argc, char **argv);

#endif
