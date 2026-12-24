// Temporary hardware limits for --shot and --bench --headless (docs/code/hwlimit.md): a synthetic GPU load
// that makes the GPU look slower (--limit-gpu), VRAM ballast (--limit-vram) and the VRAM use of the run.
#ifndef MONOLITH_HWLIMIT_H
#define MONOLITH_HWLIMIT_H

#include <stdbool.h>

#define HWLIMIT_GPU_MAX 16.0
#define HWLIMIT_VRAM_MIN 64      // MB

// Once, after the window (GL context) exists and before R3D_Init: allocates the VRAM ballast
// (vramMB > 0: leave about that much free) and takes the VRAM baseline. gpuFactor <= 1: no GPU load.
// False (message printed) when a limit was asked for that this GL can't do.
bool HwLimitInit(double gpuFactor, int vramMB);
// Frees ballast, load target and queries (before CloseWindow). Safe without HwLimitInit.
void HwLimitShutdown(void);

// Around the frame's scene render. rendered: false when the scene wasn't rendered (a reused frame).
void HwLimitSceneBegin(void);
void HwLimitSceneEnd(bool rendered);

// One VRAM sample (updates the peak); call once per frame.
void HwVramSample(void);
// VRAM used since the baseline (MB, all processes: the driver reports free memory of the whole GPU).
// False where the GL has no memory-info extension.
bool HwVramUsage(double *nowMB, double *peakMB);

double HwLimitGpuFactor(void);      // 1 = no limit
int HwLimitVramMB(void);            // 0 = no limit
double HwLimitBallastMB(void);      // ballast actually allocated
// Smoothed times of the load loop, ms (0 before the first result): the measured scene and load.
void HwLimitGpuTimes(double *sceneMs, double *loadMs);

#endif
