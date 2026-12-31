# Troubleshooting

What you are most likely to hit, each as symptom, then what to do.

## Building

**The first `./build.sh` fails in R3D, raylib or assimp.** The log is `submodules/mr3d/build-linux/monolith-build.log` (Windows: `build-mingw/`). Usually a package is missing: see the install lines in the [README](../README.md), install it and run `./build.sh` again. To force a fresh configure, move `submodules/mr3d/build-linux` away.

**`./build.sh` fails before any `[INFO] CMD:` line.** It first compiles its build program with `clang`; the message says why. With no clang, install it or run `CC=gcc ./build.sh`.

**The Linux binary doesn't start on another machine.** It needs glibc 2.34 or newer, `libGL.so.1`, `libgcc_s.so.1` and the X11 client libraries (libX11, libXrandr, libXinerama, libXcursor, libXi).

## Starting

**`cannot load the map`.** Without `--map` monolith opens `maps/pine_forest`; another map needs `--map maps/<name>`. Or create a map with `--new-map <name>` (or `/new-map <name>` in Claude Code).

**`map format N is older than this monolith (4)`.** The map was written for an earlier monolith. Run `/migrate-map <package>` in Claude Code in this repository: it rewrites the map, checks the result against the old reader and keeps the original as `<name>.map.v<N>`. If it refuses, its report says why and the map stays as it was. A map with no `monolith N` line at the top counts as format 1.

**`map format N is newer than this monolith (4): update monolith`.** The map comes from a later monolith. Update your checkout and build again.

**`compiled map version …` or `compiled map of map format …`.** A `.mapb` made by another monolith. Compile it again from its `.map` with `--compile` ([export](export.md)). An exported game is not affected: it ships the runtime that reads its own map.

**It no longer rains on a map, or `map code: the code in runtime/ isn't accepted`.** The map has code of its own, and monolith asks before it runs any. Read the files in the map's `runtime/` folder, then press **F8** ([map code](map-code.md)). The same after every change of those files; **SHIFT+F8** also accepts later changes until you close monolith.

**monolith crashes with one map only.** Its own code may have a mistake. Start with `--no-map-code` to open the map without it. Unsaved edits were written to `~/.config/monolith/unsaved/`.

**A red `file:line: message` in the HUD.** The map has an error; the editor keeps showing the last version that loaded. Fix the line and save. Without the editor: `./build/linux/monolith --dump-boxes ~/tmp-work/x.txt --map <map>` prints the same message.

**Black or empty window, or a crash at start.** The GPU driver must support OpenGL 3.3 core. On AMD and Intel a surface shader can fail to compile where NVIDIA accepts it; the log names the shader. Avoid GLSL built-in names such as `noise1` to `noise4`, `length` or `distance` as identifiers. In your own program, don't ask for a 4x multisampled window: some drivers show it black.

**`refusing to open the editor window from an AI agent's shell`.** You started the editor from a shell that Claude Code opened. Start it from your own terminal, or set `MONOLITH_ALLOW_WINDOW=1`.

**It looks wrong or runs slowly after changing graphics settings (F2).** Start with `--no-settings`, pick a preset in F2, or move `~/.config/monolith/settings.ini` away.

**The contrast setting turns dark areas black.** With `color.contrast` above 1, R3D turns the darkest values pure black (everything below 0.5·(1 − 1/contrast): about 0.08 at 1.2). Keep contrast at 1 where dark areas matter.

## Web export

**`./build.sh --web` says that `emcc` is missing.** Install the Emscripten SDK (https://emscripten.org/docs/getting_started/downloads.html), then run `. <emsdk>/emsdk_env.sh` in the same terminal. The Linux and Windows builds don't need it.

**The page stays empty or says it can't load its files.** It was opened as a file (`file://…`). Browsers load a page's parts only from a server: run `python3 -m http.server` in `build/web/` and open `http://localhost:8000`.

**The page says the browser can't draw the map.** It needs WebGL 2 with `EXT_color_buffer_float`. Update the browser and the graphics driver, and check that hardware acceleration is on in the browser's settings.

**It runs slowly in the browser.** Add `?quality=medium` (or `low`, `potato`) to the address. If it is very slow, the browser may draw without the GPU: look for "Software only" under `chrome://gpu`, or in Firefox under `about:support`.

**A material is missing or black in the browser only.** Its shader doesn't compile for the web; the browser's console (F12) names it. Check it with `python3 -I .claude/skills/shaders/check_surface_shader.py --es <shader>`: usually a number needs a decimal point (`2.0 * x`).

## Android app

**`./build.sh --android` says something is missing.** Install the Android SDK's platform and build tools, the NDK and a Java development kit (Android Studio has them all), then set `ANDROID_HOME` and `JAVA_HOME`.

**The phone doesn't take the app.** Turn on USB debugging and allow the computer on the phone's screen. An installed app signed with another key must be uninstalled first.

**The app shows a message.** It says what the phone lacks or what went wrong. BACK closes it.

**The app closes while loading, or runs slowly.** The phone may lack memory or speed. See [the full troubleshooting page](../docs/troubleshooting.md) for how to start it with a lower quality preset.

## Requests

**`coordinator: not started: claude not found …`.** Install Claude Code and log in once (run `claude` in a terminal). The editor looks in `PATH` and `~/.local/bin`; or set `MONOLITH_CLAUDE`. Queued requests start with your next submit.

**`coordinator: not started: gio not found …`.** The helper sessions never delete a file: they move it to the trash with `gio trash`. Install `glib2` (Arch) or `libglib2.0-bin` (Debian / Ubuntu). The editor keeps running and queued requests start with the next submit. A desktop launcher may have a different `PATH` than your shell.

**No terminal opens.** The editor uses `MONOLITH_TERMINAL`, else `TERMINAL`, else the first of alacritty, kitty, foot, wezterm, xterm. Set one of them. kitty with `--single-instance` and wezterm's mux hand their window to a daemon and exit at once: the editor can close those windows only on i3 and sway.

**A request stays `queued`.** The coordinator starts as many as the computer can carry, up to 6 (`MONOLITH_AI_PARALLEL`); on a busy one 3 or 4. `build/tools/request-queue load` shows the number (`suggest=`) and what decided it (`by=`). A request that needs code changes runs alone, one marked `@after` waits for the older ones on its map, and an organize request runs alone on its map. `build/tools/request-queue list` says what each one waits for (`ready=…`). If that terminal was closed, the next submit opens a new one, which picks up the queue. `requests/.coordinator/log` shows what the coordinator did.

**Requests with another AI program wait or fail** (`MONOLITH_AI`; [setup](ai-programs.md)). The coordinator's terminal says why:
- *Codex doesn't run the guard:* run `codex` in the repository, trust the project, type `/hooks`, trust monolith's hooks, then type `resume` in the terminal.
- *a login error or a usage limit:* log in (`opencode auth login`, `codex login`) or add credit, then type `resume`. Send the failed request again.
- *the context is too small:* the model needs at least 128 000 tokens; a local server has its own setting for it.
- *a command without its line in the proof file:* the program ran a command past the guard, so the session was stopped. Check what `result.md` lists.

**The coordinator asks for approval of every command.** The working folder lacks `AGENTS.md` or `CLAUDE.md` (a copied build folder), or `MONOLITH_CLAUDE_SAFE` is set. Run the editor from a checkout of the repo.

**`--new-map`: `warning: git not found` or `no git identity`.** The package was created without history. Install git or set `git config --global user.name "…"` and `user.email`, then run the commands the warning names.

**`map history: … commit=failed: no git identity`.** The request finished but nothing was committed (its `map.patch` is still written). Set `user.name` and `user.email`; the next request commits the leftover change first.

**A request shows `merging`.** Its work is done, but another request changed the same place meanwhile. A merge agent puts the two together; the map changes when it is through.

**A failed or cancelled request's change isn't in the map.** That is meant: only finished work goes in. The change is in the request's folder as `unlanded.patch`.

**A request finished as `failed` with "Interrupted".** Only on a map without a git repository of its own: the coordinator stopped while the request was changing files. Its `result.md` lists them: check them, then send the request again if needed.

**The queue stopped: usage limit.** The coordinator terminal shows `You've hit your session limit · resets …` and nothing runs until then. To carry on with a second account, set `MONOLITH_CLAUDE_FALLBACK` before starting the editor (fish: `set -gx MONOLITH_CLAUDE_FALLBACK "CLAUDE_CONFIG_DIR=$HOME/.claude-personal"`). Start that account once by hand in the repo root (`CLAUDE_CONFIG_DIR=~/.claude-personal claude`): log in, accept "trust this folder?", quit. After that the editor restarts the coordinator on it when the limit comes. If the HUD still says `running` while the terminal shows the limit, type `! build/tools/request-queue switch` in the coordinator terminal.

Full reference: [docs/troubleshooting.md](../docs/troubleshooting.md), [docs/known-issues.md](../docs/known-issues.md)
