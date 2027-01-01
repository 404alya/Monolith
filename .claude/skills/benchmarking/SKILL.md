---
name: benchmarking
description: Measure monolith's frame time with --bench --headless — screening runs vs. full runs, interleaved A/B pairs of two binaries, GPU clock-state noise, the per-pass GPU table, reporting numbers, and the performance method (measure first, one step at a time, caches keyed on scene->version). Use for any performance claim, optimisation, regression check or bench run.
---

# Benchmarking

## 1. Rules

- **Results belong to one machine.** Frame times depend on the GPU, CPU, driver, power mode (laptops: plugged in or on battery), compositor and resolution, so the project's earlier numbers (`measurements.md`, other docs) are not a target or a baseline for your run. Measure base and change **on the same machine in the same session** (interleaved pairs, below), and state results as **relative changes** (ms and % against that baseline) together with the machine: the GPU, driver and CPU lines of the bench report's *Setup* table. Never compare your absolute numbers with those of another machine or another day, and don't call something a regression because it is slower than a number in the docs.
- **Before you start, look at the machine:** `nvidia-smi` / `glxinfo -B` (or the first bench report's *Setup* table) for the GPU and driver, and whether it is a laptop. If the machine is new to `measurements.md`, add it to its *Machines* table when you record results.
- **Never take over the developer's screen.** Automated runs are always `--bench --headless` (hidden window, offscreen 1920 × 1006, `glFinish` per frame). Without `--headless`, `--bench` opens a visible window that must actually be shown: on an undisplayed workspace it stalls at 100% CPU forever. Never switch the developer's workspace to "watch" a run. Ask before any visible-window run.
- **Headless only against headless:** visible runs differ (on machine A headless was ~10% slower; the gap depends on the machine and its compositor).
- **Only one benchmark at a time** (one GPU). In multi-agent work, serialise every `--bench` run through the lead or one bench-runner agent (the `large-engine-work` skill).
- **Short runs to screen, full runs to report.** Screen ideas with `--bench-frames 150` (~10 s); report only numbers from full runs (600 frames, the default), and say which.
- **Benchmarks are noisy, and how noisy depends on the machine:** laptop GPUs can flip between clock states from one run to the next (~10% on machine A of `measurements.md`, much more than the 1–2% between runs in one state); desktops are usually steadier, but don't assume it: if you haven't measured this machine's noise yet, run the base binary 3× first and look at the spread. A single run, even a 3× full A/B, can show a regression that isn't there. **Verify every claimed gain or regression with interleaved A/B pairs**: two binaries side by side (base and change), same flags, A, B, A, B, … ≥ 3 pairs, and compare the paired differences. If one viewpoint looks slower, rerun just it as tightly interleaved pairs (a viewpoint-subset build or map).
- **Every run:** vsync off and a note, e.g. `__GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --headless --note "what changed"` (`vblank_mode=0` for Mesa). The Bash tool may run zsh: an unquoted `$VAR` holding `A=1 B=2` does not word-split, so put env overrides inline or in an array.
- **Map edits never need a benchmark.**

```bash
__GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --headless --bench-frames 150 --note "screen: what changed"   # screening
__GL_SYNC_TO_VBLANK=0 ./build/linux/monolith --bench --headless --note "what changed"                            # full run
```

**Quick A/B on a slow laptop (~5–10 minutes):** `--bench-still --bench-views <the heaviest 2–3 viewpoints> --bench-frames 100`, base and change interleaved, 2–3 pairs, a short cool-down before each run, and compare the GPU time of the pass you changed (per-pass timers vary far less than frame time: on machine C the lights pass held ±0.1 ms while frames moved by 1–2 ms). Pixel identity is checked separately with shots; confirm a kept change with full runs once, at the end of the round. Rendering at another size than 1920 × 1006 (below) needs both binaries built that way.

Reports go to `benchmark/<stamp>_shadow-<size>-<range>.md` (gitignored, so they stay on the machine that made them; completed runs only). Their *Setup* table names the GPU, driver, CPU, system and resolution: quote it with any result you report or record. Other flags (`--bench-still`, `--bench-window`, `--no-profile`, `--shadow`, `--map`): `docs/command-line.md`. Window titles of automated runs are `monolith-bench` / `monolith-shot`; keep them.

**At another resolution** (the developer's own display, e.g. 1366 × 768 on an integrated-GPU laptop): `--bench --headless` has no size flag; build a scratch binary with the headless size in `InitWindow` (`src/main.c`) changed, copy it next to the real one (`build/linux/monolith-native…`), restore the source and rebuild. Never use `--render-scale` as a stand-in: it changes what is measured (upscale blit, FXAA path). Quote the size with every number.

**Splitting a pass's cost** without engine changes: bench scratch copies of the package (`--map <copy>`) with one thing switched off: an `env` key (e.g. `sun.fogEnergy 0`, the fade keys), a `fragment()` made flat, a group's boxes removed; or a settings copy with one key changed (`--settings <copy>`). For a cost inside an R3D shader: a scratch build with that shader line changed, copied aside, source restored (`git -C submodules/mr3d checkout <file>`) and rebuilt. Screening runs are enough to rank the parts.

**The exported game's frame time** (the runtime without the editor, as `--export` writes it): `build/tools/bench-export-ab <base export> <new export> --note "what changed" [--frames 150] [--pairs N]` compiles each export's `viewer.c` with the examples' test harness (`tests/examples/harness.h`, bench mode: the same hidden 1920 × 1006 window, warmup, spinning camera, `glFinish`, statistics and *Setup* table as `--bench --headless`, but no per-pass GPU table) against that export's own runtime and libraries, runs A, B, A, B, … and prints the paired differences (`--summarize <dir>` again from the reports). One harness bench by hand: `<test binary> --bench <report.md> [--bench-frames N] [--note …] <package>`. Compare harness numbers only with harness numbers. **An export takes the runtime source from the checkout, not from the binary that exports** (`PROJECT_PATH`): a "base" export made with an old binary while the checkout has the change gets the new `monolith_scene.c/.h` with the old binary's `.mapb` (it fails with "compiled map version N; this runtime reads …", or worse, measures the new code twice). Put the base commit's files in (`git show <base>:runtime/monolith_scene.c > <export>/monolith_scene.c`, and the `.h`), or export the base from a worktree of the base commit.

## 2. Performance method

- **Measure first.** `--bench --headless` has a per-pass GPU table (R3D patch 5); put the breakdown in front of any optimisation. The frame is fill-bound; vertex work is tiny. For the CPU side (draw submission, the editor UI, map loading and hot reload) profile first: "CPU profiling" below.
- **One step at a time,** each measured on its own with interleaved A/B pairs (§1), kept only if it helps. Order the candidates by expected gain ÷ risk.
- **Static work is done once per map load.** Every cache is keyed on `scene->version` (and the settings it depends on) and rebuilt on hot reload; prove it with `--reload-test`. Keep the rebuild short (< 1–2 s on the monolith map; log it) and track VRAM (the 8192² shadow array is ~256 MB).
- **No view-dependent terms in anything cached** (`.claude/skills/lighting-fog-shadows/r3d-pitfalls.md` §6): fix view dependence before a cache bakes it in.
- **A still camera** reuses the last frame (`FrameKey`); `--bench` spins the camera so it measures real rendering. Anything new that changes the image goes into `FrameKey`.
- Ideas tried, rejected or not yet done, with numbers: `.claude/skills/benchmarking/measurements.md`. Record new measurements there, not in a skill, in a section that names its machine.

### CPU profiling

`perf` on a headless run: a benchmark like any other (one at a time, never a visible window). It needs no sudo with `kernel.perf_event_paranoid` ≤ 2 (user space of your own processes; never lower it yourself, ask the developer). Kernel and driver-kernel time stay invisible: a sample whose IP is a kernel address is skid at a syscall boundary, not kernel work.

```bash
./build.sh profile        # build/linux-profile/: monolith (-O2 -g + frame pointers; R3D/raylib/assimp RelWithDebInfo) + profile
P=build/linux-profile/profile
$P spin -- --bench --headless --note "profile: spinning"                        # frames
$P still -- --bench --headless --bench-still --frame-reuse --note "profile: still"
$P hud -- --bench --headless --bench-window 4 --note "profile: HUD + overlay"
$P load -- --shot ~/tmp-work/x.png --view 1 --reload-test maps/<name>             # load + hot reload
$P --report benchmark/profile/<dir>          # the report again (same binary)
$P --report-only <perf.txt> [--bench REPORT.md] [--finish-site Run+0x…] [--all] [--top N]   # a report of any perf.txt, to stdout
```

Options of a run: `--period N` (cycles per sample), `--spin` (no `__GL_YIELD=USLEEP`), `--keep-data` (keep `perf.data`), `--out DIR`, `--bin PATH`. Output in `benchmark/profile/<stamp>_<name>/` (gitignored): `report.txt` (the functions that take the most CPU per frame, each charged with the driver and library work it calls; `--shot` runs include loads and shader compiles; bench runs add the R3D passes that take the most GPU, from the bench report's per-pass table), `perf.txt`, `run.log` (monolith's output), `perf-stats.txt`. The tool prints every command it runs (perf record, perf script, perf report --stats, nm, objdump), so a step can be rerun by hand. For anything deeper (call trees, call sites), `perf report` on a `--keep-data` run. The tool is our own, plain C (`tools/profile.c`, its header lists the steps; commands through fork + execvp, no shell); don't download FlameGraph or similar scripts (code from downloads never runs).

- **Call graphs: `--call-graph dwarf`.** The NVIDIA driver has no frame pointers, so `fp` stacks break inside it, but it has `.eh_frame` (driver 615.71: ~47k FDEs), so DWARF unwinding goes through it back to `main` (~91% of samples reach `_start`, almost all the rest stop in `Run`, whose locals fill the 16 KB stack copy). `--call-graph lbr` (the machine-B recipe) is Intel-only.
- **Event: `cycles:u` with a fixed period (`-c`), not `-F` or `task-clock`.** `task-clock` adds ~0.25 ms of CPU per frame (a perf hook on every context switch of the driver's wait loop); `-F` frequency mode gives samples that aren't proportional to CPU time here. Weight by period, i.e. cycles.
- **Stay under the kernel's sample-rate limit.** The kernel lowers `kernel.perf_event_max_sample_rate` by itself after slow sampling interrupts (dwarf stacks are slow: it read 2000/s on machine A). Above ~half of it perf is throttled, drops samples in bursts and biases every share. The tool picks the period from the CPU's top clock (40% of the limit) and writes the throttle count to `perf-stats.txt`; a run with throttle events doesn't count.
- **`__GL_YIELD=USLEEP`** (the tool sets it), so `glFinish`'s wait shows as sleep calls, not as driver work. Its polling (the driver reading the clock through the vdso) is found by the return address of the headless bench's `glFinish()` in `Run`. The report leaves both out (they are outside the bench's *CPU until finish*), and so one-time work (init, loads, shader compiles, cache bakes).
- **Two runs per configuration must agree on the top 10.**
- **The driver has no symbols:** the report charges its time to the first function of ours on the stack. Driver time with no function of ours on the stack (its own threads) is one row of its own.
- **Wall time:** the profile measures user cycles only. Load phases in ms come from the runtime's own log: every load and reload prints `monolith_scene: load|reload <total> ms: parse, models, geometry, collider BVH, entities, surface shaders (n compiled), textures (n), hidden faces, box meshes, sky, shadow maps, model draws, swap, rest` (a read without the GPU, such as the first look before the window opens: `monolith_scene: read without the GPU <total> ms: …`), and the first two frames after it `first frames after the load a + b ms` (the frames compile the shader variants they draw with; pine_forest's reload compiles in the second). Report the median of 3 `--shot <file> --view 1 --reload-test <same map>` runs per binary, interleaved with the other binary, with `__GL_SYNC_TO_VBLANK=0`, with and without `__GL_SHADER_DISK_CACHE=0` (NVIDIA's shader disk cache hides most compile time; a driver update empties it). Finer splits: a scratch build (`GetTime()` around the calls, `getrusage` for user vs. sys) that is never committed.

### GPU per draw: nsys

Nsight Systems (`nsys`) traces every GL call with GPU times. A capture is a benchmark like any other (headless, one at a time, vsync off, a note). Captures go to `benchmark/nsys/<stamp>_<name>/` (gitignored, next to `benchmark/profile/`), never into the repo root:

```bash
D=benchmark/nsys/$(date +%Y-%m-%d_%H%M%S)_<name>; mkdir -p "$D"
__GL_SYNC_TO_VBLANK=0 nsys profile --trace=opengl,osrt --sample=none --cpuctxsw=none -o "$D/capture" --export=sqlite \
  ./build/linux/monolith --bench --headless --bench-frames 150 --note "nsys: what" > "$D/run.log" 2>&1
sqlite3 -header -column "$D/capture.sqlite" < .claude/skills/benchmarking/nsys-segments.sql
```

Add a `notes.md` to the folder: the command, map, settings, binary (commit + changes), machine, the bench report of the same run and what the capture showed.

- **An OpenGL "workload" row isn't one draw.** It runs from the call it is named after up to the next framebuffer call (`endCorrelationId`), so nsys's summary names a whole pass after its first call. On the monolith map the "2.1 ms `glDrawElementsInstancedBaseVertex`" was the geometry pass (~250–415 draws: the depth pre-pass and the shading pass). `nsys-segments.sql` lists each segment by its position in the frame and the number of calls in it; match the positions against the pass order in `R3D_End()` (`submodules/mr3d/src/r3d_draw.c`), and check the result against the bench report's per-pass table of the same run.
- **For single draws,** use GPU timestamps in a scratch build that is never committed (`glQueryCounter` after each draw of the pass, keyed by instance buffer, instance offset and mesh vertex offset; the runtime writes the same keys with each range's material and map line), or KHR_debug groups, which nsys reports as GPU ranges (`nsys stats --report opengl_khr_gpu_range_sum`). Then confirm the finding with A/B full runs (e.g. a scratch copy of the map with the suspect shader made trivial, `--map <copy>`).
- **Intel GPUs (Mesa iris, Gen8+): nsys has no GPU times there** (`OPENGL_WORKLOAD` is NVIDIA-only, and with the API loaded through `glXGetProcAddress` it traces only `glFinish`). Use Mesa instead, in a headless bench like any other: `INTEL_MEASURE=draw,file=<abs path>.csv,start=40` (GPU time of every draw, clear and resolve, with the 32-bit hash of its vs/fs; `buffer_size` is capped at 1M) and, in a separate `--shot` run, `MESA_SHADER_DUMP_PATH=<dir>` (every compiled shader as `FS_<blake3>.glsl`; the CSV's hash is the first 4 bytes of the blake3, little-endian). Match the dumped sources against the package's `.glsl` files and R3D's uniform names to name each program. INTEL_MEASURE adds its own overhead: quote shares, take pass times from the bench report. Ubuntu's nsys 2022.4 package may also fail to import its own capture: run `/usr/lib/nsight-systems/host-linux-x64/QdstrmImporter -i <capture>.qdstrm`, then `nsys export --type sqlite`.
- **Windowed captures** include presentation and the compositor, and run at the window's size and the developer's settings file. Re-capture headless before quoting any share of the frame. Load-time work (`glCopyBufferSubData`, `glGenerateMipmap`, shader compiles) sits in the first frames: leave them out.

## Testing on weaker hardware

`build/tools/weakpc` (`docs/code/weakpc.md`) runs a bench or shot under limits; `--limit-gpu` / `--limit-vram` (`docs/code/hwlimit.md`) are monolith's own and go on any headless bench. Set `__GL_YIELD=USLEEP` on **both** sides of a comparison (weakpc sets it), and give both sides the same flags: the limits are a stress test, not a model of a particular computer, so compare base and change under the same limits.

```bash
__GL_SYNC_TO_VBLANK=0 __GL_YIELD=USLEEP ./build/linux/monolith --bench --headless --limit-gpu 2 --note "slow GPU"
__GL_SYNC_TO_VBLANK=0 build/tools/weakpc --profile low -- ./build/linux/monolith --bench --headless --bench-fly --note "weak PC"
```

| Limit | Simulates | Does not |
|---|---|---|
| `--limit-gpu f` | longer GPU time per frame: (f - 1) x the scene's time as extra fragment work | less memory bandwidth or a smaller cache: each pass keeps its speed, so a pass can't become relatively worse; lower clocks of the CPU side |
| `--limit-vram MB` | less free VRAM: the driver moves resources to system memory when the program needs more | allocation failures; a narrow memory bus |
| `--cpu p`, `--cores n` | less CPU time; fewer threads | a slower core (instructions per clock, cache sizes): a throttled core runs at full speed and then waits, so frame times also get uneven; the driver's code paths of older hardware |
| `--ram MB` | less memory, no swap (killed over it) | slow memory |

Proof it works (GTX 1660 Ti, i5-10400F, driver 620.85.02, caravan-game, 60 frames, views 1 and 2; other work was running on the machine, so read them as rough):

| Run | Frame time ms | CPU ms per frame | GPU total (R3D) ms |
|---|---:|---:|---:|
| no limit | 8.1 | 4.7 | 3.4 |
| `--limit-gpu 2` (+2.9 ms load) | 11.6 | 4.7 | 3.4 |
| `--limit-gpu 4` (+8.9 ms load) | 19.0 | 5.1 | 3.5 |
| no limit, `__GL_YIELD=USLEEP` | 12.8 | 8.0 | |
| `--cpu 100` | 12.8 | 7.8 | |
| `--cpu 50` | 19.2 | 13.8 | |
| `--cpu 25` | 38.7 | 32.7 | |

The image is pixel-identical with `--limit-gpu 4 --limit-vram 1500` (two views) and under weakpc.

## Android phones

`build/tools/phone-shot <apk> --view 1 --quality <preset> --size 2400 1080 --frames 4 --time 5` (`docs/code/phone-shot.md`): `n` frames, each until `glFinish`, on the developer's connected and unlocked phone.
- **Trust only the frame times.** A GPU that draws in tiles works on several passes at once: the profiler's numbers per pass overlap and add up to more than the frame. To see what a pass costs, build one app with it and one without.
- **The web page as an app** can't time its frames (`--time` is refused: a page can't wait for the GPU). Count what reaches the screen instead: `adb shell dumpsys SurfaceFlinger --latency` of the app's own layer over several seconds, for both kinds of app.
- **Heat:** note the battery's temperature (`dumpsys battery`), let the phone cool below about 35 °C between runs, alternate A and B.
- **Mind what a switch overrides:** `--render-scale` replaces the preset's own resolution, `desktop-<preset>` is the computer's preset.
- Rebuild the Android libraries (`./build.sh --android`) and export again before you time a change: an old library in `prebuilt/` gives the same number for every variant.

## 3. Reporting

The machine (GPU, driver, CPU, and laptop or desktop), before/after tables from full runs with the relative change, the number of interleaved pairs and their paired differences, the bench report paths, and the look: every change is either pixel-identical (prove it with `--shot` diffs) or presented as a trade-off with before/after images (`AGENTS.md`).
