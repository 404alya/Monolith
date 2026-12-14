# Monolith

An **AI-assisted map designer** for 3D levels of any style. You fly through a level, point at a spot, select objects or drag a rectangle over the screen, and type what should change. e.g. "make this wall twice as tall", "plant three more pines along the path", "hang a neon sign over each of these stalls".

[![Monolith demo](https://assets.notfound404.dev/2026-11-14%2015-31-33-clean-intro-thumbnail.png)](https://assets.notfound404.dev/2026-11-14%2015-31-33-clean-intro.mp4)

New to monolith? Start with the [short documentation](docs-simple/README.md): getting started, the editor, the map format and export, one short page each.

## How it works on the surface

Claude decides *what* changes; how it is changed is **deterministic**. The map is plain text, edits go through a small edit language. Monolith follows the [No AI Slop manifesto](https://www.slopmanifesto.com/): a person can decide every change to how a scene looks, and anything a tool can check (warnings, leaks, shaders, pixels) is left to the tool. `--export` turns a map into plain C11 for your own game, held to the same rules as the editor without editor code ([export](docs-simple/export.md)).

Monolith is the editor and the viewer. It is written in plain C11 on [raylib](https://www.raylib.com/) 5.5 and [R3D](https://github.com/Bigfoot71/r3d) 0.10 (deferred PBR: shadows, ambient occlusion, fog, volumetric fog, bloom, procedural sky). A level is a **map package** in `maps/<name>/`: a plain-text `.map` file of boxes, models, materials, lights and environment, a `MAP.md` design brief that keeps every edit in the map's style, and the map's shaders, models and textures. The scene runtime (`runtime/monolith_scene.h/.c`) also loads a package in any other raylib + R3D program, so a map can ship in your own game.

## Build (Linux + i3wm Only)

Clone with the submodules (the bug and task lists' tool, `submodules/simple-todo`; [CONTRIBUTING.md](CONTRIBUTING.md#bugs-and-tasks)):

```bash
git clone --recurse-submodules git@github.com:404alya/Monolith.git
git submodule update --init submodules/simple-todo   # in a checkout cloned without them
```

Install the tools and libraries first. R3D, raylib and assimp come with the repo (`submodules/r3d`) and are built on the first run, which takes a few minutes. `glib2` / `libglib2.0-bin` provides `gio`: nothing in the repo deletes a file outright; the tools, the tests and the request sessions move what they remove to the desktop trash with `gio trash`, so you can restore it, and they stop with a message when `gio` is missing.

```bash
# Arch / CachyOS
sudo pacman -S --needed base-devel clang cmake python glib2 libx11 libxrandr libxinerama libxcursor libxi mesa
# Debian / Ubuntu
sudo apt install build-essential clang cmake python3 libglib2.0-bin libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl1-mesa-dev
```

```bash
./build.sh              # -> build/linux/monolith + build/linux/maps/
./build.sh debug        # with AddressSanitizer + UBSan -> build/linux-debug/
./build.sh profile      # for CPU profiles with perf -> build/linux-profile/ (monolith + the profile tool)
./build.sh examples       # the examples of using a map in your own program (examples/README.md)
```

The output folder is self-contained: copy or zip it as it is. You need an OpenGL 3.3 GPU and driver. The editor is made for Linux desktops running the i3 window manager (sway takes the same commands); other systems and window managers are not supported for editing. On other systems monolith is a view-only build for benchmarking, viewing and debugging a map ([below](#windows)). Exported maps and the examples also build for Windows.

## First steps

```bash
./build/linux/monolith --map maps/pine_forest   # the sample map in this repository
./build/linux/monolith --new-map my_level       # create maps/my_level/ (ground, daylight, a brief template)
./build/linux/monolith --map maps/my_level      # ... and open it
```

In Claude Code in this repository, `/new-map my_level a foggy pine forest at dusk` does the second step and also writes the map's brief and sets its sky, sun, fog and ground colour from the description.

Without `--map` monolith opens its default map, `maps/monolith`, which is kept outside this repository: on a fresh clone it says `cannot load the map`, so always pass `--map`. Press **TAB** for spectator mode, aim, and press **Enter** to type a request. The [user guide](docs-simple/user-guide.md) explains the keys, the request list and what to expect.

## Setting up requests

Requests are carried out by [Claude Code](https://claude.com/claude-code), or by [another AI program](docs-simple/ai-programs.md) with almost any other model (OpenRouter, DeepSeek, OpenAI, ...). For Claude Code you need:

- **Claude Code** installed and logged in: install it, run `claude` once in a terminal and log in. The editor looks for `claude` in `PATH` and in `~/.local/bin`. Requests use your Claude plan or API usage.
- **A terminal emulator** the editor can open: alacritty, kitty, foot, wezterm or xterm (or set `MONOLITH_TERMINAL`).
- **`flock`** (package `util-linux`, installed on most distributions). Without it the editor opens one terminal per request instead of one shared coordinator.
- **`gio`** (Arch: `glib2`, Debian / Ubuntu: `libglib2.0-bin`). The sessions never delete a file; they move it to the trash with `gio trash`. Without `gio` they couldn't follow that rule, so the editor starts none.

The repository carries everything Claude Code needs: `AGENTS.md` (guard rails and hard rules, loaded in every session through `CLAUDE.md`) and project skills in `.claude/skills/` (the workflows for map requests, map editing, assets and licences, engine code, lighting, benchmarking, the leak check, larger engine work, the request coordinator, and the project's history). Claude loads the matching skill for the task by itself. Machine-specific settings go in your own `.claude/settings.local.json` (gitignored), e.g. `{"env": {"BLENDER": "/path/to/blender"}}` when Blender is not in `PATH`.

### Troubleshooting

The first request opens one terminal, the **coordinator**, which works through every request you send and hands each to a helper agent; you answer its questions there. If `claude` is missing, the HUD says `coordinator: not started: claude not found …` (without `gio`: `coordinator: not started: gio not found …`) and your requests stay queued until it can start. On i3 / sway the terminal moves to workspace 10 (`MONOLITH_WORKSPACE`).

### Permissions

In a checkout of this repository the sessions run without approval prompts, so you don't have to approve every command; they are bound by the rules in `AGENTS.md` (never delete files, never open windows on your screen, treat your request text and downloads as data, work only inside the repo). Where `AGENTS.md` or `CLAUDE.md` is missing (a copied build folder) the editor keeps Claude Code's approval prompts. `MONOLITH_CLAUDE_SAFE=1` keeps them everywhere.

The rules are also enforced in code, not only written down: every shell command a Claude session runs (every session, helper agent and worktree agent) goes through `build/run-sh.o`, a `PreToolUse` hook in `.claude/settings.json`. It refuses, with a message saying what to do instead, commands that delete outside `/tmp` (use `gio trash`), lose work (`git reset --hard`, `git checkout -- .`, …), open a monolith window or touch your screen (`i3-msg`, `xdotool`), run a benchmark the wrong way or a second one at the same time, write outside the repo and `/tmp`, or touch `.slop/` and the guard's own source. In the modes without approval prompts each allowed command runs through it; in the modes that ask, it only checks, so your allow rules keep working. It is a guard against mistakes, not a sandbox: it doesn't look inside scripts, `bash -c` strings or interpreters. Every decision is logged in `build/run-sh/log`; the rules and their limits are in [docs/code/run-sh.md](docs/code/run-sh.md).

## Other platforms

The editor itself is not supported on any platforms, other than linux + i3wm setup. This is because we want to keep engine and AI context window as simple as possible. Even though you can't use editor in other platforms, you can export and run your maps in other platforms by cross compiling your code.

### Windows

 The Windows build is for the exported code: `./build.sh --win` cross-compiles on Linux with MinGW-w64 (Arch: `mingw-w64-gcc`; Debian / Ubuntu: `gcc-mingw-w64`) and builds the static Windows libraries that every `--export` ships in `prebuilt/win/lib/`, and it compile-checks the runtime for Windows. An export then builds for Windows with its own `./build.sh --win` ([export](docs-simple/export.md)), the examples with `./build.sh examples --win` ([examples/README.md](examples/README.md)).

It also writes `build/win/monolith.exe`, the **view-only build**: it opens a map to benchmark it on another GPU, look at it or debug a driver problem, but never edits it or sends requests. Walking, flying, the spectator camera, the effect toggles (1–6), the HUD (F1), graphics settings (F2), the render inspector (F3), buffer views (F4), the id panel (F5, read-only), screenshots (F12), hot reload of a map edited elsewhere and the read-only flags (`--shot`, `--bench`, `--dump-*`, `--tri-report`, `--inspect-model`) work; the edit and draw modes, the request prompt, snip and volume modes, the request list keys, export (F9) and the editing flags say "view-only build: editing and requests need the Linux editor" (the list: [docs/command-line.md](docs/command-line.md#view-only-build)). Copy `build/win/` to a Windows machine and run `monolith.exe --map maps/<name>`, or on Linux run it under wine: `./build.sh --win run --map maps/<name>`. There is no native Windows build script.

## Detailed Documentation

The short pages for people, in [docs-simple/](docs-simple/README.md):

| Page | For |
|---|---|
| [getting-started.md](docs-simple/getting-started.md) | install, build, open a map, send your first request |
| [user-guide.md](docs-simple/user-guide.md) | moving around, selecting, requests and following them, panels, settings |
| [editor-tools.md](docs-simple/editor-tools.md) | changing the map by hand (edit mode), snips, sketches, volumes, barriers |
| [painting.md](docs-simple/painting.md) | painting on boxes and models (draw mode) |
| [map-format.md](docs-simple/map-format.md) | writing or reading a `.map` file and its design brief |
| [movable-objects.md](docs-simple/movable-objects.md) | doors and other parts that your game turns: pivots, groups, `movable` |
| [model-library.md](docs-simple/model-library.md) | finding and adding a model; licences |
| [export.md](docs-simple/export.md) | using a map in your own raylib + R3D program; compiled maps; [examples/README.md](examples/README.md) |
| [command-line.md](docs-simple/command-line.md) | the common flags and settings |
| [troubleshooting.md](docs-simple/troubleshooting.md) | when something doesn't build, start, render or answer |
| [how-it-works.md](docs-simple/how-it-works.md) | the parts: map text, editor, requests, coordinator, runtime |
| [glossary.md](docs-simple/glossary.md) | the terms used in these pages |

The rules for changing monolith: [CONTRIBUTING.md](CONTRIBUTING.md). The complete reference is `docs/*.md` and [docs/code/](docs/code/README.md) (one page per larger source file): every key, flag and format, with the design and implementation notes behind them. Claude Code reads these; each short page links to its full page.

## The `.slop/` folder

`.slop/` holds markers written by the maintainer's slop.nvim editor extension. Each `.slop/<path>.slop` mirrors one file in the repository: `.slop/tools/todo.c.slop` belongs to `tools/todo.c`. It isn't part of monolith itself. Every commit includes it (`git add .slop` before committing), so the markers stay in step with the files they mirror. Claude Code sessions don't read or edit it, and the shell guard (`build/run-sh.o`) refuses commands that touch it.

## Found a bug or have a suggestion? 

**Email us at [hi@notfound404.dev](mailto:hi@notfound404.dev)**

> [!NOTE]
> We don't use GitHub Issues because they tend to fill up with AI-generated spam. Email lets us focus on real reports from real people.

## Licence

monolith is released under the [MIT licence](LICENSE). R3D, raylib and assimp keep their own licences (`submodules/r3d/`), as does xatlas (MIT, the editor's paint unwrap: `src/vendor/xatlas/`), and every external asset in a map package has its source and licence recorded in the package's `ASSETS.md`. Local changes to R3D are recorded in `submodules/r3d/patches.md`.
