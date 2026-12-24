# weakpc (`tools/weakpc.c`)

`build/tools/weakpc` runs a monolith bench or shot run as if on a weaker computer. Build: `./build.sh --tools weakpc`.

```bash
build/tools/weakpc [--profile low|mid] [--cpu <percent of one core>] [--cores <n>] [--ram <MB>] \
                   [--gpu <factor>] [--vram <MB>] -- <monolith command...>
build/tools/weakpc --profile low -- ./build/linux/monolith --bench --headless --bench-fly --map maps/<name>
```

The command must be a `monolith` binary with `--shot`, or with a bench flag and `--headless`; anything else is refused (exit 2), since a window would open.

| Option | Limit | How |
|---|---|---|
| `--cpu p` | CPU time: `p` % of one core, all threads together | systemd user scope, `CPUQuota=p%` with a short `CPUQuotaPeriodSec` |
| `--cores n` | `n` logical CPUs, one per physical core first | `AllowedCPUs` |
| `--ram MB` | memory of the process, no swap (over it: killed) | `MemoryMax`, `MemorySwapMax=0` |
| `--gpu f` | `--limit-gpu f` | [hwlimit.md](hwlimit.md) |
| `--vram MB` | `--limit-vram MB` | [hwlimit.md](hwlimit.md) |

| Profile | CPU | cores | RAM | GPU | VRAM |
|---|---:|---:|---:|---:|---:|
| `low` | 40 % | 2 | 4096 MB | 3 x | 1536 MB |
| `mid` | 70 % | 4 | 8192 MB | 1.5 x | 3072 MB |

Single options override the profile's. The limits are written into the bench report (*Limit: scope*). The scope needs cgroup v2 with `cpu`, `cpuset` and `memory` delegated to the user manager; it ends with the program. `__GL_YIELD=USLEEP` is set (unless already set): without it the NVIDIA driver spins while it waits for the GPU and that spinning eats the CPU quota. Set it on the base side of a comparison too.

`p` % is a share of one core's *time*, not a slower core: how much a run slows down depends on how many threads it keeps busy (driver threads count), and a throttled frame waits for the next period.
