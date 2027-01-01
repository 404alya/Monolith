# Command line

The flags and environment variables you are likely to use. Run the editor as `./build/linux/monolith [flags]`; without `--map` it opens `maps/pine_forest`.

## Flags by task

| Task | Flag | What it does |
|---|---|---|
| Open | `--map <path>` | a package folder, a `.map` or a compiled `.mapb` (hot-reloaded) |
| | `--view <n>` | start in spectator mode at viewpoint *n* (1-based) |
| | `--pos x y z`, `--look yaw pitch` | start position (feet) and angles |
| | `--quality potato\|low\|medium\|high\|ultra` | graphics preset for this run |
| Create | `--new-map <name>` | make `maps/<name>/` (ground, default material, two viewpoints, `MAP.md`, own git repository) |
| Check, no window | `--shot <file>` | render a picture in a hidden window (`--shot-size w h` sets the size). Two draw at a time, others wait; a picture that fails gives exit status 1 |
| | `--shot <file> --shot-list <cameras.txt>` | many pictures from one load: a line `name eye-x eye-y eye-z yaw pitch` per camera, the pictures are `<file>-<name>.png` |
| | `--ask <questions.txt>` | questions about the map, answered as text: what is near a place, what a map line made, what it rests on, whether a player fits |
| | `--shot <file> --look-at <x> <y> <z>` | a clear view of a place; monolith finds the camera |
| | `--shot <file> --look-at-line <file>:<line>` | a clear view of what a map line made |
| | `--shot <file> --orbit <x> <y> <z> <distance> <n>` | a place from several sides |
| | `--shot <file> --plan <y>` / `--section x\|z <at>` | the map cut open, from above or from the side |
| | `--shot <file> --shot-ids` | also a picture with a colour per object, and a list with their map lines |
| | `--shot <file> --shot-diff <old map>` | before, after, and what changed |
| | `--shot <file> … --sheet <columns>` | also all pictures on one |
| | `--shot-hud`, `--key-hints` | the HUD in the picture; with `--key-hints` its key hints too |
| | `--flashlight`, `--night-vision` | the picture (or `--bench`) with the flashlight or night vision on (**L**, **Shift+L**) |
| | `--dump-boxes <file>` | every box, and a full check of the map (exit 1 with `file:line: message` on an error) |
| | `--dump-scene <file>`, `--dump-entities <file>` | models, lights, materials; every object with its id |
| | `--inspect-model <file>` | bounds, meshes, materials of a model file |
| | `--variation <n\|name>` | with `--shot`, the dumps or `--bench`: the map in that [variation](variations.md) (the editor starts in it too) |
| | `--uncompressed-textures` | textures stored as the files hold them, to compare: normally those of 128 pixels and more are compressed on load (a quarter of the video memory, a loss you can hardly see) |
| | `--texture-streaming on` | load only the texture detail you can see, for this run; for maps too large for the graphics card. `off`, or a limit in MB, works too |
| | `--no-texture-pack` | ignore the map's texture pack, to compare |
| | `--flatten-variation <n\|name> --out <file.map>` | write the `--map` text with that variation written into its lines (to check it) |
| | `--dump-collision <file>` | collision and ray probes over the map, as text (compare two variations or builds) |
| | `--walk-to x y z` | can a player walk there from the start (or from `--walk-from x y z`)? Finds a way and walks it, or says what is in the way; with `--shot` also pictures along the way |
| Map code | `--accept-map-code` | accept the map's [own code](map-code.md), as **F8** does; no window |
| | `--no-map-code` | open the map without its code (when the code crashes) |
| | `--shot <file> --effect-time <t>` | the picture with the effects, such as rain, at that second (0 without it) |
| | `--shot <file> --map-behaviour <steps>` | the picture after the map's code moved things for that many steps (60 are one second) |
| Request, no window | `--shot <file> --submit-file <text file>` | send a request from a script or the chat session: the text from a file, the view from `--view` or `--pos`/`--look` ([how it works](how-it-works.md)) |
| Edit, no window | `--apply-edits <script>` | run an edit script on the `--map` file (it rewrites the map) |
| Export, compile | `--export <dir>` | write a self-contained folder ([export](export.md)); with `--export-only <parts>` and `--export-overwrite`; with `--texture-pack` it loads faster |
| | `--compile <out.mapb>` | compile the `--map` text into a compiled map |
| | `--pack-textures <out.mapt>` | write the map's textures ready for the graphics card; as `<name>.mapt` beside the map they make it load faster |
| Benchmark | `--bench --headless` | frame times per viewpoint (`--bench-frames <n>`, `--note "…"`); run one at a time on a quiet machine |

Flags that never open a visible window are `--shot`, the `--dump-*` flags, `--tri-report`, `--apply-edits`, `--inspect-model`, `--new-map`, `--export`, `--compile`, `--pack-textures`, `--classify`, `--bake-surface`, `--walk-to`, and `--bench` with `--headless`. Anything else opens the editor. In a shell started by Claude Code (or another agent) the editor refuses to open a window unless you set `MONOLITH_ALLOW_WINDOW=1`.

The view-only build (Windows) refuses the flags that edit a map or reach the AI (`--apply-edits`, `--new-map`, `--submit`, and similar); each prints a message and exits 1.

## Environment variables

Set these before starting the editor.

| Variable | Meaning |
|---|---|
| `MONOLITH_TERMINAL` | terminal for the coordinator, e.g. `"kitty --single-instance"`; else `TERMINAL`, else the first of alacritty, kitty, foot, wezterm, xterm found |
| `MONOLITH_AI` | the AI program: `claude`, `opencode` or `codex` ([other AI models](ai-programs.md)) |
| `MONOLITH_CLAUDE` | path of the `claude` program (else `PATH`, then `~/.local/bin/claude`) |
| `MONOLITH_CLAUDE_FALLBACK` | a second Claude account for when the first hits its usage limit, e.g. `CLAUDE_CONFIG_DIR=~/.claude-personal` (several accounts separated by `;`) |
| `MONOLITH_ORGANIZE_LINES` | the line limit per map-text file above which the queue organizes a map into parts (default 1500; `0` turns it off; `main-cap` in a map raises it for the main file) |
| `MONOLITH_LAUNCH` | `coordinator` (default) or `per-request` (one terminal per request) |
| `MONOLITH_MODEL` | one model for every request (no automatic choice) |
| `MONOLITH_WORKSPACE` | i3 / sway workspace for the terminal (default `10`; empty stays where it is) |
| `MONOLITH_CLOSE_ON_EXIT` | `0` keeps the coordinator terminal open when you quit |

## Settings file

Graphics settings (F2) are saved in `~/.config/monolith/settings.ini` (under `$XDG_CONFIG_HOME` if set), one `key = value` per line. `--settings <file>` uses another file, and `--no-settings` reads and saves none: use it when the editor looks wrong or runs slowly after changing settings. `--settings-set key=value` changes and saves one setting. Shots, dumps and exports ignore the default file.

Full reference: [docs/command-line.md](../docs/command-line.md), [docs/code/main.md](../docs/code/main.md)
