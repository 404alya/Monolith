# Troubleshooting

Short version for people: [docs-simple/troubleshooting.md](../docs-simple/troubleshooting.md).

## Building

**The first `./build.sh` fails in R3D, raylib or assimp.** The full log is in `submodules/mr3d/build-linux/monolith-build.log` (Windows: `build-mingw/`). Usually a missing package: see the install lines in the [README](../README.md). After installing it, run `./build.sh` again; to force a fresh configure, move `submodules/mr3d/build-linux` out of the way.

**`./build.sh` fails before any `[INFO] CMD:` line.** It first compiles the build program `nob.c` into `build/nob` with `${CC:-clang}`; the compiler's message says why (usually no C compiler: install clang, or run `CC=gcc ./build.sh`). A `build/nob` from a broken `nob.c` is replaced on the next run once `nob.c` compiles again.

**`` gio not found in PATH: the repo deletes only with `gio trash` (AGENTS.md); install it (Arch: glib2, Debian / Ubuntu: libglib2.0-bin) and run again ``.** Printed by `build/tools/leakcheck`, `build/tools/test-coordinator` or `./build.sh test export_strip` (after the program's name, e.g. `leakcheck: `), which stop before doing anything. They clean up after themselves by moving their scratch files to the trash with `gio trash`, never deleting them; without `gio` they would leave them behind. Install the package the message names and run again. Claude Code's refused deletions add `gio not found in PATH: install it (…)` for the same reason. The build itself doesn't need `gio`.

**The Linux binary doesn't start on another machine.** It needs glibc 2.34 or newer, `libGL.so.1`, `libgcc_s.so.1`, and the X11 client libraries (libX11, libXrandr, libXinerama, libXcursor, libXi), which GLFW loads at start-up; `readelf -d build/linux/monolith | grep NEEDED` lists only the first ones.

## Starting

**`cannot load the map`.** Without `--map` monolith opens `maps/pine_forest`; another package needs `--map maps/<name>` (`maps/monolith` is not in this repository). Or create a map with `--new-map <name>` (or `/new-map <name> [description]` in Claude Code).

**`map format N is older than this monolith (4)`.** The map was written for an earlier monolith, which read another map format; this one reads only the current format. Run `/migrate-map <package>` in Claude Code in this repository (the message names the map): it rewrites the map to the current format, proves the result identical against a build of the last monolith that read the old format, and keeps the original as `<name>.map.v<N>`. If it refuses, its report says why, and the map is left as it was ([map-format.md](map-format.md) §1.3). A map without a `monolith N` line at the top counts as format 1.

**`map format N is newer than this monolith (4): update monolith`.** The map comes from a later monolith: update your checkout and build again.

**`compiled map version …` or `compiled map of map format …`.** A `.mapb` compiled by another monolith, or from an older map format. Compile it again from its `.map` (`--compile`, or `--export`), migrating the `.map` first if it is older ([compiled-map.md](compiled-map.md)). An exported game is not affected: it ships the runtime that reads its own compiled map ([export.md](export.md)).

**It no longer rains on a map, or `map code: the code in runtime/ isn't accepted`.** The map has code of its own, and monolith asks before it runs any. Read the files in the map's `runtime/` folder, then press **F8** ([map code](map-code.md)). The same after every change of those files; **SHIFT+F8** also accepts later changes until you close monolith.

**monolith crashes with one map only.** Its own code may have a mistake. Start with `--no-map-code` to open the map without it. Unsaved edits were written to `~/.config/monolith/unsaved/`.

**A red `file:line: message` in the HUD.** The map file has an error; the editor keeps showing the last version that loaded. Fix the line and save; to see the error without the editor, run `./build/linux/monolith --dump-boxes ~/tmp-work/x.txt --map <map>`.

**Black or empty window, or a crash at start.** The GPU driver must support OpenGL 3.3 core. On AMD and Intel drivers a surface shader can fail to compile where NVIDIA accepts it; the log names the shader. Check shaders with `glslangValidator` and avoid GLSL built-in names such as `noise1`–`noise4`, `length` or `distance` as identifiers.

**A window that is black on Windows (seen on Intel HD Graphics Gen11), but shows while it is dragged.** The whole window is black, the text overlay too, and the picture comes back while the window is moved (or by itself at times). The cause is a **4x multisampled window**: that driver (Intel HD Graphics Gen11, driver 31.0.101.2140, GL 3.3) presents a multisampled window black while it stands still, although the frame is rendered and no GL call fails. Found on 2026-11-21 with the exported viewer's switches: every run with a 4x multisampled window went black, every run with a single-sampled one stayed visible, and vsync, a 60 fps cap and `glFinish` before the swap changed nothing. GL reported no error in any run, and the driver's own debug output (`--gl-debug`) reported nothing during the frames. **The fix:** the exported viewer and the examples open a single-sampled window, as the editor does. R3D anti-aliases its own image (FXAA), so MSAA on the window only smoothed the edges of the text drawn on top. If your own program on the scene runtime asks for `FLAG_MSAA_4X_HINT`, drop it. The viewer keeps the multisampled window as an opt-in (`--msaa`, black on that driver) and its other window switches for the next driver report: `--vsync`, `--fps <n>`, `--finish` and `--gl-debug` (the driver's debug messages and a GL error check every 10 s). Run it as `viewer.exe > log.txt 2>&1`, leave the window still and compare. The log always says which window was opened (`viewer: window: …`, `monolith_scene: window framebuffer: …`) and whether GL reported errors in the load and first frames.

**`refusing to open the editor window from an AI agent's shell`.** You started the editor from a shell that Claude Code (or another agent) opened: `CLAUDECODE` or `AI_AGENT` is set there. Start it from your own terminal, or set `MONOLITH_ALLOW_WINDOW=1`. Agents themselves use `--shot` and the other windowless flags.

**It looks wrong or runs slowly after playing with F2.** The settings are saved in `~/.config/monolith/settings.ini`. Start with `--no-settings` to ignore it, choose a preset in F2, or move the file away.

## Web export

**`./build.sh --web` says that `emcc` is missing.** Install the Emscripten SDK (https://emscripten.org/docs/getting_started/downloads.html), then run `. <emsdk>/emsdk_env.sh` in the same terminal. The Linux and Windows builds don't need it.

**The page stays empty or says it can't load its files.** It was opened as a file (`file://…`). Browsers load a page's parts only from a server: run `python3 -m http.server` in `build/web/` and open `http://localhost:8000`.

**The page says the browser can't draw the map.** It needs WebGL 2 with `EXT_color_buffer_float`. Update the browser and the graphics driver, and check that hardware acceleration is on in the browser's settings.

**It runs slowly in the browser.** Add `?quality=medium` (or `low`, `potato`) to the address. If it is very slow, the browser may draw without the GPU: look for "Software only" under `chrome://gpu`, or in Firefox under `about:support`.

**A material is missing or black in the browser only.** Its shader doesn't compile for the web; the browser's console (F12) names it. Check it with `python3 -I .claude/skills/shaders/check_surface_shader.py --es <shader>`: usually a number needs a decimal point (`2.0 * x`).

## Android export

**`./build.sh --android` says that the NDK, the build tools, the platform or a Java development kit is missing.** Install them (Android Studio: Settings, Android SDK: a platform 35 or newer, the build tools 35 or newer, "NDK (Side by side)" r27 or newer), then set `ANDROID_HOME` to the SDK's folder and `JAVA_HOME` to a JDK (Android Studio has one in `jbr/`).

**`./build.sh --android-web` says that Emscripten is missing.** It builds the web page first. Install Emscripten ([export.md](export.md)), or copy a finished `build/web/` of the same map into the export: then it packs that one.

**The app says that Android System WebView is missing or too old.** Only the app around the web page (`--android-web`) needs it. Update or enable "Android System WebView" in Google Play; on some phones Chrome does this job.

**The phone doesn't take the app.** `adb devices` must show it as `device` (USB debugging on, this computer allowed on its screen); some phones also ask before each install. An app signed with another key can't replace an installed one: uninstall it first (`adb uninstall <package>`; its unpacked files go with it). The app needs a 64-bit ARM processor and Android 8.0 or newer.

**The app shows a message and doesn't start.** The message says why; BACK closes it. `adb logcat -s viewer raylib` has the whole log ([android-export.md](android-export.md) §10).

**The app closes while the map loads.** Most likely the system stopped it for want of memory. The next start logs `the last start ended while the map was loading`. Try a lower preset: `adb shell am start -n <package>/android.app.NativeActivity --es args '--quality|low'` (close the app first).

**It runs slowly.** The app starts with `low`. Build it with `./build.sh --android --quality potato`, or start it once with `--quality|potato` as above. How fast a phone can be: [android-export.md](android-export.md) §14.

**`phone-shot` exits 3.** The phone's screen is off or it is locked. Switch it on and unlock it.

## Requests

**`coordinator: not started: claude not found …`.** Install Claude Code and log in once (`claude` in a terminal). The editor looks in `PATH` and `~/.local/bin`, or set `MONOLITH_CLAUDE` to the program. Queued requests start with the next submit.

**`coordinator: not started: gio not found in PATH (the sessions delete only with gio trash): install glib2 / libglib2.0-bin (the requests stay queued)`.** The sessions never delete a file; they move it to the trash with `gio trash` (`AGENTS.md`), so without `gio` the editor starts none (in per-request mode the request fails with the same reason, and the bundle is kept). Install `glib2` (Arch) or `libglib2.0-bin` (Debian / Ubuntu); the editor keeps running, and queued requests start with the next submit. The editor searches the `PATH` it was started with: from a desktop launcher that may differ from your shell's.

**No terminal opens.** The editor uses `MONOLITH_TERMINAL`, else `TERMINAL`, else the first of alacritty, kitty, foot, wezterm, xterm. kitty with `--single-instance` and wezterm's mux exit at once, so the editor can only close those windows on i3 / sway.

**A request stays `queued`.** `build/tools/request-queue list` says why at the end of its row: `ready=full` (as many run as the coordinator or `MONOLITH_AI_PARALLEL` allows), `after` (it is marked `@after` and an older request on its map is open), `organize` (an organize request runs alone on its map, and newer requests wait for it), `code` (a code request runs alone), `single` (the map has no git repository of its own, e.g. `maps/pine_forest`: one request at a time, and one that asks a question or waits for your approval holds the next), `paused`. `ready=yes` and still not started: the coordinator holds it back, because GPU memory or memory is short, the processors are busy or shots wait for their turn (`build/tools/request-queue load`: `suggest=` is the number it goes by, `by=` what decided); ask it with `status`. An approved code request also waits for every other open request, those two kinds included, and holds back newer ones until it has run. If the coordinator's terminal was closed, the next submit starts a new one, which picks up the queue. `requests/.coordinator/log` shows what the coordinator did (starts, claims, state changes, requeues); a request that never appears there was never claimed.

**The coordinator's terminal stayed open after quitting the editor (or closed when you wanted it).** The editor closes it on exit only when no bundle in `requests/` is `queued`, `claimed`, `question` or `approval`: a request still running, or a question or a code change waiting for your answer in that terminal, keeps it open. The editor's log says which (`monolith: on exit: coordinator closed (idle)` or `… n requests still queued or running, the coordinator stays open`). With work open and no coordinator running (it died, or was closed by hand) the line says `no coordinator runs (the next submit starts one)`. Without i3 / sway and without `requests/.coordinator/pid` the log says no route reaches it: close it by hand. `MONOLITH_CLOSE_ON_EXIT=0` keeps it open always.

**Requests with another AI program wait or fail** (`MONOLITH_AI`; [setup](ai-programs.md)). The coordinator's terminal says why:
- *Codex doesn't run the guard:* run `codex` in the repository, trust the project, type `/hooks`, trust monolith's hooks, then type `resume` in the terminal.
- *a login error or a usage limit:* log in (`opencode auth login`, `codex login`) or add credit, then type `resume`. Send the failed request again.
- *the context is too small:* the model needs at least 128 000 tokens; a local server has its own setting for it.
- *a command without its line in the proof file:* the program ran a command past the guard, so the session was stopped. Check what `result.md` lists.

**The coordinator asks for approval of every command.** The working folder lacks `AGENTS.md` or `CLAUDE.md` (a copied build folder), or `MONOLITH_CLAUDE_SAFE` is set. Run the editor from a repository checkout to work without prompts.

**`--new-map`: `warning: git not found` / `no git identity` / `inside another git repository's work tree`.** The package was created, without its history. Install git (Arch `git`, Debian / Ubuntu `git`), or set an identity (`git config --global user.name "…"`, `git config --global user.email …`), then run the commands the warning names. In another repository's work tree (e.g. `--new-map tests/foo`) a nested repository would become an embedded one: create the package under `maps/` (ignored by the main repo) to give it a history. Requests on a package inside another work tree get a `map.patch` only, never a commit; a package under `maps/` made without git becomes a repository at its first request.

**`map history: … commit=failed: no git identity`.** The request finished, but nothing was committed: the request queue commits with your configured git identity only. Its `map.patch` is still written (a plain diff), and the change stays uncommitted in the package. Set `user.name` and `user.email`; the next request commits the leftover change first (as `Hand edits before request …`, or `Start the history of …` in a repository without a commit yet, e.g. a `--new-map` without an identity).

**`map history: none: git not found (no commit, no patch; install git)`.** Without git the requests run as before, with no commit and no patch. Install git.

**A request's screenshot is black or far too dark, or parts are missing, while the editor shows the place correctly.** The video memory ran out while several programs drew at once: the driver then loses content without any error. Hidden runs take turns (2 at once), which ended it on a 6 GB card; with less memory or other programs using the GPU set `MONOLITH_SHOT_SLOTS=1` (or `MONOLITH_AI_PARALLEL=2` for fewer requests). A `video memory is nearly full` warning in the shot's output means: look at that picture before trusting it. `journalctl -k | grep NVRM` shows the out-of-memory lines. Details: [shotcheck](code/shotcheck.md).

**A request shows `merging` or `landing` for a while.** Its work is done, and its change is on the way into the map. `merging`: it conflicts with another request that landed meanwhile, or the merged map doesn't load, and a merge agent works on it (`landing.md` in its bundle says what collided). `landing`: it waits for another request's merge on the same map. The map doesn't change until that is through.

**"a git merge is not finished in maps/<name>"** (or rebase, cherry-pick, revert). You have one of those half done in the map's own repository. The queue never ends it for you, so nothing lands there: finish it or take it back (`git -C maps/<name> merge --abort`), then the coordinator lands the request.

**A finished request's change isn't in the map.** A `failed` or `cancelled` request puts nothing into the map (parts that had landed stay; `result.md` lists their commits). Its change is in the bundle as `unlanded.patch`: `git -C maps/<name> apply --3way "$PWD"/requests/<id>/unlanded.patch` tries it, or send the request again.

**A request finished as `failed` with "Interrupted".** Only for a map without a git repository of its own; a request on any other map simply runs again from a fresh copy. The coordinator stopped while that request was changing files. Its `result.md` lists the changed files; check them, then send the request again if needed. `Interrupted: the account's usage limit was reached; restarted on <account>` means the stop was a switch to the fallback account (below).

**The queue stopped: usage limit.** The coordinator's terminal shows `You've hit your session limit · resets …` (or the weekly limit), and nothing runs until the reset. To continue on a second Claude account, set it as the fallback before starting the editor (fish: `set -gx MONOLITH_CLAUDE_FALLBACK "CLAUDE_CONFIG_DIR=$HOME/.claude-personal"`; see [command-line.md](command-line.md)). Then start that account once by hand in the repo root (`CLAUDE_CONFIG_DIR=~/.claude-personal claude`): log in if asked, accept "trust this folder?", and quit. From then on the editor restarts the coordinator on the fallback when the limit comes. The HUD shows `coordinator: running (fallback account .claude-personal), …` and `main account limited until 15:45`. Requests that were running go back to the queue, or are reported as `Interrupted:` if they had changed files. The editor goes back to main at the first coordinator start after main's reset.
- *The HUD still says `running` on main while the terminal shows the limit:* the limit wasn't detected (the coordinator's `StopFailure` hook didn't fire). Type `! build/tools/request-queue switch` in the coordinator terminal: the editor restarts it on the next account within a few seconds. Check `requests/.coordinator/limit` (one line per limit: time, account, reset, how it was reported) and the editor's log (`monolith: usage limit on …`).
- *`… uses the same config dir as main: it is the same account`:* the editor's shell already has that `CLAUDE_CONFIG_DIR`. Set the main account explicitly with `MONOLITH_CLAUDE_ENV="CLAUDE_CONFIG_DIR=$HOME/.claude"`, or start the editor from a shell without it.
- *`coordinator: usage limit on main; can't stop it from here`:* the coordinator wasn't started by a wrapper this editor can find (`requests/.coordinator/pid`). Close its terminal with CTRL+SHIFT+K or by hand; the next submit starts one on the fallback.
- *`all accounts limited; <account> resets <time>`:* every account is at its limit; the requests wait.
