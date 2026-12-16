# Check: sun shadow cost per preset on machine C (R3D patch 44)

Patch 44 (`submodules/r3d/patches.md`) makes the quality presets scale the sun's cascades and wide-edge PCF taps: ultra the map's cascades / 32 taps, high 3 / 16, medium 2 / 16, low 2 / 8. Before it, every preset ran the map's 4 cascades with 32 taps. On machine B (GTX 1660 Ti) GPU total fell 13–16 % on low / medium / high and ultra stayed the same (`measurements.md`, "Sun shadow per preset"). This check repeats it on machine C (`measurements.md` machine table: the Intel HD Graphics 5500 laptop, Mesa), where the per-pixel cost weighs more and the shader path is Mesa's. Rules: the `benchmarking` skill (one bench at a time, `--bench --headless`, `__GL_SYNC_TO_VBLANK=0`, `--note`, plugged in, interleaved pairs).

Base = commit `2e8452f` (the cascades with 32 taps, before patch 44); new = the commit that adds this file or later.

## 1. Build and shader compile

1. `./build.sh`: zero warnings.
2. `build/tools/old-monolith 2e8452f`: prints the base binary's path (call it `$BASE`; a first build takes a while).
3. `./build/linux/monolith --map maps/hysteria-whitespace --view 5 --quality <q> --shot ~/tmp-work/<q>.png` for low, medium, high, ultra. Each must exit 0 with no shader compile error in its output and a normal picture (not black). This proves the injected `#define R3D_SUN_WIDE_TAPS` (after the `#version` line, `hint_defines` in `r3d_shader.c`) compiles on Mesa at 0, 16 and 32.

## 2. Look

Same machine, base against new, `--shot` at the hysteria-whitespace repro view `--pos -5 0 4 --look 45 -55` and viewpoints 2, 5, 8, for each preset:

- **ultra:** byte-identical (`cmp`). A difference is a bug: stop and report it.
- **high, medium:** almost the same (on machine B 0.02 % of the pixels on average).
- **low:** a little grain in the soft shadow edges near the camera; there must be no parallel stripes in them (those are the single-map look that 2 cascades avoid).

Put base / new of the low and medium repro view side by side and show them to the developer.

## 3. Cost

The slow-laptop A/B of the `benchmarking` skill (§1 "Quick A/B on a slow laptop"): `--map maps/hysteria-whitespace --quality <q> --bench --headless --bench-still --bench-views <the 2–3 heaviest viewpoints> --bench-frames 100`, base and new interleaved with the order alternating each round (base, new / new, base), 3 pairs per preset, a short cool-down before each run. Take the heaviest viewpoints from one base run's per-viewpoint table first. Compare per preset:

- GPU total, and the `ambient` pass (the sun lookup lives there): expected lower on low / medium / high;
- `vfog radiance` at ultra: must not be slower (patch 44 keeps the min/max reorder out of the fog march because, written for every shader, it cost the march ~5 % on machine B).

If low / medium / high are not cheaper, or ultra is slower, rerun just that preset as tightly interleaved pairs before calling it.

Optional, if time allows: medium with `--shadow-taps 8` against medium (16 taps), to see whether 16 taps are worth it on an integrated GPU.

## 4. Record

- A section in `measurements.md` ("Sun shadow per preset on machine C", the bench report's *Setup* table, relative changes per preset, the look result).
- `build/tools/ai-todo list`: remove the entry `task: check sun shadow presets on machine C` (`build/tools/ai-todo rm <id>`).
- Anything wrong (ultra not identical, a shader error, a preset slower): a note in `submodules/r3d/patches.md` under patch 44 and a report to the developer; don't change the presets without the developer's approval.
