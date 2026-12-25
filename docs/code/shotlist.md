# shotlist.c: many pictures from one load

`src/shotlist.c` / `.h` read the list and the flags with the same words (`src/words.c`: numbers, map lines and the `file:line:` errors, shared with [`--ask`](ask.md)); [shotrun](shotrun.md) takes the pictures. Used by `src/main.c`.

```bash
monolith --map <package> --shot out.png --shot-list cameras.txt
```

The shot itself is taken and saved first, from its own camera. Then one picture per line of the list, in the order of the list: `out-<name>.png` (the shot's path without `.png`, a `-` and the camera's name).

## The list

```
# a camera of your own: eye x y z, yaw, pitch
stairs-north  12.5 1.62 -30  180 -10
stairs-top    12.5 5.12 -34  0 -25  1280x720
# cameras monolith finds
door    look-at 4 1 -7.2
bench   look-at-line parts/square.map:120 copy 2
statue  orbit 0 1.5 0  6 8
# the map cut open
floor1  plan 1.2 area -20 -15 20 10
stairs  section x 12.5
```

| Line | Picture |
|---|---|
| `<name> <ex> <ey> <ez> <yaw> <pitch> [<w>x<h>]` | From the eye (not the feet, as `--pos` takes them), degrees as for `--look` |
| `<name> look-at <x> <y> <z> [<w>x<h>]` | A clear view of a place; of the box around it when the point is inside one ([shotfind](shotfind.md)) |
| `<name> look-at-line [<file>:]<line> [copy <c>] [<w>x<h>]` | A clear view of what a map line made. `<file>` is a map-text file of the package as messages name it (`parts/square.map`); without it the main file. `copy`: of a `repeat` line, from 0; without it the first copy with a clear view, which is printed |
| `<name> orbit <x> <y> <z> <distance> <n> [<w>x<h>]` | The place from `n` sides (1 to 64), `out-<name>-1.png` … `-<n>.png`; the first from +z, then toward +x |
| `<name> plan <y> [area <x0> <z0> <x1> <z1>] [<w>x<h>]` | The map cut open at a height, from above ([shotcut](shotcut.md)) |
| `<name> section x\|z <at> [area <a0> <y0> <a1> <y1>] [<w>x<h>]` | The map cut open at an x (the area in z and y) or a z (in x and y), from the side |

- **Name:** letters, digits, `_` and `-`, at most 100, each name once (an orbit takes `<name>-1` … `<name>-<n>`). Names that another option of the run gives are refused: a number alone with `--shot-views`, and `-ids`, `-sheet`, `-before`, `-after`, `-diff` at the end with `--shot-ids`, `--sheet`, `--shot-diff`.
- **Size:** `<w>x<h>`, each side 64 to 8192. Without it the picture has the shot's size (`--shot-size`).
- `old:` before a map line (`old:parts/square.map:120`) means that line of the map `--shot-diff` compares with.
- `#` starts a comment, blank lines are skipped.

The whole list is checked before the map loads. The first wrong line ends the run with `file:line: message` on stderr and exit 1; so does a list without a camera.

## As flags

`--look-at`, `--look-at-line`, `--orbit`, `--plan` and `--section` take the words of a list line without the name. One of them per run; for more, a list.

| Flag | Files |
|---|---|
| `--look-at`, `--look-at-line` | Set the shot's own camera: `out.png` is that view, with everything a shot can do (`--pick-at`, overlays, a submit). Its size is `--shot-size` |
| `--plan`, `--section` | `out.png` is the cut. `--pick-at` still means the shot's normal camera; a submit is refused |
| `--orbit` | `out-1.png` … `out-<n>.png` beside the ordinary `out.png`; not with `--shot-views`, which uses the same names |

## Output

- stdout, one line per picture saved, flushed at once: `shot-list: 7/20 stairs-north`. Before the first picture, every camera monolith chose: `camera: <a list line>`, which gives the same picture again.
- A picture that can't be drawn completely or saved is named on stderr (`monolith: --shot-list: cameras.txt:7: stairs-north: no picture: …`). The others are still taken, and the run ends with exit 1. What counts as a failure: [shotcheck](shotcheck.md); each picture is checked for its own errors. A file that was at its path before is left as it was.
- No clear view of a place or object, a line that makes no object, an orbit with every side blocked: no picture, the message names what is in the way, exit 1. A single blocked side of an orbit is only named on stdout (`orbit: … skipped`).
- When the shot itself fails its check, no list picture is taken: what failed may be in the load.

The pictures show the scene with the run's settings (`--quality`, `--off`, `--variation`, `--inspect-hide`, `--output-mode`, …). Overlays and the HUD (`--shot-hud`, `--show-barriers`, `--inspect`, …) are only in the shot itself.

## Are they the same as single shots?

A list picture doesn't depend on the cameras before it: a list forwards and backwards gives the same pictures. The renderer remembers earlier cameras in three places, and `ForgetCamera` clears them before every picture: a mesh level stays chosen a little past its distance, the sun's shadow maps are kept while they reach, and screen-space reflections (`env ssr.enabled on`) show something of the frames before. Then at least 4 frames are drawn, more while streaming still has something to do; more frames than that change nothing.

They also equal single `--shot` pictures of the same eye, angles and size, but for these:

- **A model** can be drawn with the next coarser mesh level (it is kept until 0.9 of the distance it was chosen at): a few hundred pixels that hardly differ.
- **A shader that reads `TIME`** (water) shows another moment in every run, single shots included.
- **In a lamp-lit room** with many small objects a few pixels can change from run to run, single shots included.

A cut leaves nothing behind: a camera after a plan gives the same picture as without the plan.

For before and after pictures: `--shot-diff` ([shotrun](shotrun.md)), or the same list for both.
