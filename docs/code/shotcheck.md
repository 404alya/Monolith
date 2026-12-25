# shotcheck.c: hidden pictures that can be trusted

`src/shotcheck.c` / `.h`, used by `src/main.c` (`--shot` and the other hidden runs).

## GPU slots

A hidden run (`--shot`, the dumps and `--tri-report` when they need the GPU, `--edit-script` with a dump; not `--bench`) takes one of **2** slots before it opens its window and holds it until its picture is saved (or it exits). More runs wait: `monolith: waiting for another hidden run to finish with the GPU`. The interactive editor takes none.

Why: a large map takes about 1.4 GB of video memory. On 2026-12-23 (RTX 4050 Laptop, 6 GB, driver 615.71.09, the editor open beside them) 4 shots at once filled it, the kernel logged `NVRM: ... Out of memory` / `can't alloc VA space`, and 12 of 150 pictures were wrong (black sky, missing walls, all black, or smaller differences): exit 0, no GL error, no GL debug message. The driver loses buffer and texture contents silently, so it can only be avoided, not detected.

The slots are `flock`s on `/tmp/monolith-shot-<uid>-<n>.lock` (freed by the kernel when the process ends, however it ends). A run that gets none in 900 s exits 1. Linux only.

**Waiting runs can be counted.** While a run waits, it locks one byte of `/tmp/monolith-shot-<uid>-wait.lock` (`fcntl`, the byte at its process id). The kernel frees that lock too, so a killed run is never counted. A reader asks with `F_GETLK` which bytes are locked; it takes no lock itself, so counting holds up nobody. A run that just got its slot can be counted for a moment longer; one that can't make the lock waits as usual and isn't counted. `build/tools/request-queue load` shows the number as `shots-waiting=`. With `MONOLITH_SHOT_SLOTS=0` nothing waits, so nothing is counted.

| Variable | Meaning |
|---|---|
| `MONOLITH_SHOT_SLOTS` | Number of slots (default 2). `1` if 2 still give wrong pictures (less video memory, other GPU programs), more on a large card, `0`: no waiting |
| `MONOLITH_SHOT_LOCKS` | Tests: the folder of the lock files instead of `/tmp`. Runs in different folders don't wait for each other |

## What fails a shot

`--shot` writes no picture and exits 1 (`monolith: <file> not saved: the picture could not be drawn completely: …`) when, up to the moment of the shot:

- anything was logged at `LOG_ERROR` (R3D's incomplete framebuffers, GL errors, shader failures, model textures that failed to load);
- the driver sent a GL debug message of type *error* (`GL_KHR_debug`), which also catches errors that other code reads away with `glGetError`;
- `glGetError` returned one (read every frame);
- the shot's framebuffer is incomplete.

A file that was at the path before is left as it was: check the exit status.

On NVIDIA a shot also warns `video memory is nearly full (N MB free)` under 128 MB free (`GL_NVX_gpu_memory_info`). A warning only: most such pictures are right. Look at the picture, or take it again.

The silent loss above is **not** covered by these checks. Memory filled by other programs can still cause it.
