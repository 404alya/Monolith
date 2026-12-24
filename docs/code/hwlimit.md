# hwlimit (`src/hwlimit.c`)

Temporary hardware limits for test runs: `--limit-gpu`, `--limit-vram` and the VRAM numbers of the bench report. Only `--shot` and `--bench --headless` accept the flags (any other run exits 1). Everything is GL objects of the run; nothing outlives the process and no system or driver setting changes. The CPU and memory limits are [weakpc.md](weakpc.md).

## `--limit-gpu <factor>` (1..16)

After each rendered scene, a fragment-shader load is drawn into a private 512 x 512 target until it has taken (factor - 1) times the scene's GPU time. Both times come from `GL_TIMESTAMP` queries, read a few frames later and smoothed (weight 0.2); the cost of a load row is measured the same way, so the load follows the GPU's clock state.

- The image is unchanged (the load never touches the scene's target) and it is outside `R3D_End()`, so the per-pass table and *GPU total (R3D)* don't include it. *Frame time* does.
- The scene time is the span from the first to the last command of the scene: in a CPU-bound frame it can include time the GPU waited for commands, so the added load can be somewhat more than (factor - 1) x the pure GPU work.
- A frame that is composited from the frame reuse cache gets no load.

## `--limit-vram <MB>` (>= 64)

At start (before R3D and the scene allocate anything) textures of up to 64 MB are allocated and cleared until only `MB` of VRAM are free; every frame samples one pixel of each, so the driver keeps them in VRAM. Freed at exit. Needs `GL_NVX_gpu_memory_info` or `GL_ATI_meminfo`, else exit 1. If less than `MB` is free already, no ballast is allocated (a message says so).

It does not make allocations fail: when the program needs more than is free, the driver moves textures or buffers to system memory, so the effect is slower frames (bandwidth over PCIe), not a crash. It does not limit bandwidth.

## VRAM numbers

The bench report's *Run* table shows the VRAM used since the baseline (taken after the window, before R3D and the scene) at the end and the peak (one sample per frame). The driver reports the free memory of the whole GPU, so other programs that allocate or free during the run shift the numbers.
