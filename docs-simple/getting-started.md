# Getting started

Build monolith, open a map, and send your first request. The editor runs on Linux with the i3 window manager (sway takes the same commands). On other systems monolith opens maps as a view-only build, see [user guide](user-guide.md#the-view-only-build).

## 1. Install and build

Get the code with its submodules, and run every command on these pages from the repo folder:

```bash
git clone --recurse-submodules git@github.com:404alya/Monolith.git   # or https://github.com/404alya/Monolith.git
cd Monolith
```

Install the build tools and libraries (you need an OpenGL 3.3 GPU and driver):

```bash
# Arch / CachyOS
sudo pacman -S --needed base-devel clang cmake python glib2 libx11 libxrandr libxinerama libxcursor libxi mesa
# Debian / Ubuntu
sudo apt install build-essential clang cmake python3 libglib2.0-bin libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl1-mesa-dev
```

Build:

```bash
./build.sh              # build/linux/monolith and build/linux/maps/
./build.sh examples     # optional: examples of using a map in your own program
```

The first build also compiles raylib, R3D and assimp (a few minutes). The output folder is self-contained.

## 2. Open a map

A level is a **map package**: a folder `maps/<name>/` with a plain-text `.map` file, a `MAP.md` design brief, and its models and textures. Open the sample map that comes with the repo:

```bash
./build/linux/monolith --map maps/pine_forest
```

Without `--map` monolith opens `maps/pine_forest`. To make your own:

```bash
./build/linux/monolith --new-map my_level      # creates maps/my_level/ (ground, daylight, a brief template)
./build/linux/monolith --map maps/my_level
```

Inside Claude Code, `/new-map my_level a foggy pine forest at dusk` does the same and also writes the brief and sets the sky, sun, fog and ground colour to match.

The map reloads whenever its files change, so you can edit the `.map` text in any editor meanwhile.

## 3. Set up requests

[Claude Code](https://claude.com/claude-code) carries out requests ([other AI models](ai-programs.md) work too). You need:

- **Claude Code**, installed and logged in: run `claude` once in a terminal. The editor looks for it in `PATH` and in `~/.local/bin`. Requests use your Claude plan or API usage.
- **A terminal** the editor can open: alacritty, kitty, foot, wezterm or xterm (or set `MONOLITH_TERMINAL`).
- **`flock`** (package `util-linux`, on most systems already). Without it you get one terminal per request instead of one shared one.
- **`gio`** (Arch: `glib2`, Debian / Ubuntu: `libglib2.0-bin`). Claude never deletes a file: it moves it to the trash with `gio trash`. Without `gio` the editor starts none.

In a checkout of this repository Claude runs without approval prompts, bound by the rules in `AGENTS.md` (never delete files, never open windows on your screen, work only inside the repo). A copied build folder without `AGENTS.md` or `CLAUDE.md` keeps the approval prompts, as does `MONOLITH_CLAUDE_SAFE=1`.

## 4. First walk

The editor starts in **walk mode** at the map's spawn point.

| Key | Action |
|---|---|
| **WASD** + mouse | walk and look; **Shift** runs, **Space** jumps |
| **F** | fly through walls: Space up, Ctrl down |
| **Tab** | spectator mode (free flight) and back |
| **Esc** | with nothing to close, a button that lists every key |

In spectator mode you fly with WASD and the mouse, **E** / **Q** go up and down, the wheel sets the speed, and **←** / **→** jump to the map's viewpoints.

## 5. First request

1. In spectator mode, aim the crosshair at something. It is outlined, and the HUD names it.
2. Click to select it (**Shift**+click adds more). Selections are orange.
3. Press **Enter** and type what you want, for example "make this wall twice as tall". "This" is what the crosshair points at, "these" is the selection.
4. Press **Enter** again to send. **Shift+Enter** starts a new line, **Esc** cancels.

Start the text with `@fast`, `@default` or `@heavy` to pick the model size yourself (small, default, large); otherwise a small classifier picks one. Terms: [glossary](glossary.md).

**C** (a rectangle over the screen) and **V** (a box in the world) point at areas and spaces: [user guide](user-guide.md#pointing-at-things-and-sending-a-request).

## 6. See the result

Your first request opens one extra terminal, the **coordinator**. It hands each of your requests to a helper agent, several at the same time. You don't have to do anything there, except answer a question if it asks one, or say yes or no when a request wants to change monolith's code. On i3 and sway it moves to workspace 10 (`MONOLITH_WORKSPACE`).

The HUD lists your requests: `classifying`, `queued`, `running`, `[?]` (a question waits in the coordinator's terminal), `[code?]` (a code change waits for your yes or no there), and for 20 seconds after the end `[done]`, `[failed]` or `[cancelled]` with a one-line summary.

When the request is finished the map reloads in the running editor and the change appears. Press **R** to fly back to where you made the request. Each request leaves a folder `requests/<id>/` with a `result.md` (what changed, before and after pictures, sources and licences of any downloaded model), and every finished request is one commit in the map's own git repository, so you can take it back with `git -C maps/<name> revert <commit>`.

If the HUD says `coordinator: not started: claude not found`, install or log in to Claude Code; your requests stay queued until it can start. Other problems: [troubleshooting](troubleshooting.md).

## Next
- [User guide](user-guide.md), [editor tools](editor-tools.md) (change the map by hand), [painting](painting.md).
- [Map format](map-format.md), [export](export.md), [command line](command-line.md).

Full reference: [README.md](../README.md), [docs/user-guide.md](../docs/user-guide.md), [docs/command-line.md](../docs/command-line.md)
