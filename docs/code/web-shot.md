# `tools/web-shot.c`: pictures of a web export

`tools/web-shot.c` renders a web export ([export.md](../export.md#in-a-browser)) in a headless browser and saves the page's own canvas as PNGs, with the page's log. It is the only way a browser is started in this repo: always headless, with a fresh profile in the scratch folder (`$MONOLITH_TMP`, else `~/tmp-work`) that is removed afterwards, never the developer's. Overview of all the tools: [architecture.md §8](../architecture.md#8-tools).

## Usage

```
build/tools/web-shot <export>/build/web [--out <png>] [--view <n>] [--variation <n|name>]
build/tools/web-shot <export>/build/web --all [--out <folder>]
```

| Option | Meaning |
|---|---|
| `--out <path>` | Where the picture goes. With several pictures a folder (created): `variation-<v>-view-<n>.png`, v = 0 for the map as written. Without it only the log and the checks. |
| `--all` | Every viewpoint of every variation in one run of the browser, which is most of a run's time (pine_forest: 15 pictures in 13 s). `--view all` or `--variation all` alone also work. |
| `--view <n>`, `--variation <n\|name>`, `--quality <preset>` | As the viewer's switches (default: viewpoint 1, the map as written). |
| `--size <w> <h>` | The canvas in pixels (default 1600 × 900, as `monolith --shot`); with `--visitor` the browser window. |
| `--log <file>` | A copy of the log. |
| `--query <a=b&c=d>` | More URL parameters, e.g. `without=EXT_texture_norm16`, or `time=1.4` for the effects of the map's own code. |
| `--browser <program>` | `brave`, `chromium`, `firefox` ... (default: the first found of chromium, google-chrome-stable, brave, firefox). |
| `--timeout <seconds>` | The whole run's limit (default 180). |
| `--script <file.js>` | Runs this JavaScript before anything of the page: to take a browser feature away (`WebAssembly.validate = () => false`) or to make an error, and see what the page says. |
| `--visitor` | The page as a visitor gets it, without `shot=1`; the `--script` drives it and reports (`fetch("_shot/log", { method: "POST", body: … })`, at the end `_shot/done`). For input, resizing, the loading texts. |
| `--scale <f>` | With `--visitor`: screen pixels per CSS pixel (0.5 to 4). |

## What it does

1. It serves the folder on a free port of 127.0.0.1, and nothing outside it.
2. It starts the browser headless on `index.html?shot=1&width=…&height=…` with its output in a pipe. Chromium browsers get no `DISPLAY` / `WAYLAND_DISPLAY` and reach no other host; Firefox needs the display connection to find the GPU, so it is told to be headless twice (`--headless`, `MOZ_HEADLESS`).
3. The page's shot mode draws 30 frames per picture, without the viewer's text, and posts to its own server:

| Address | Content |
|---|---|
| `_shot/log` | one line of the page's log |
| `_shot/error` | one line; it fails the run |
| `_shot/frame?variation=<v>&view=<n>` | a picture (PNG) |
| `_shot/done` | the end |

4. WebGL's own messages about rejected calls reach only the browser's console; they are read from its output and fail the run too. Firefox's advice (pipeline stalls, lazy initialization, depth filtering) is only logged.
5. The run ends at `_shot/done` (the page also sends it after its plain message), when the browser ends, at the timeout, or after 10 s of silence that follow an error. Then the browser's process group is stopped and the profile removed.

**16 textures.** Before anything of the page (and before a `--script`) runs a script of web-shot's own: the page is told that a fragment shader may read 16 textures, what WebGL 2 guarantees and all a Mac has, whatever the GPU here takes. So R3D picks the programs it picks there ([web-export.md](../web-export.md) §6), and a program whose fragment shader uses more is an error that names its textures and fails the run: on a Mac nothing would be drawn.

The line `renderer: …` names the GPU. For a software renderer (SwiftShader, llvmpipe ...) a warning follows the log: its pictures and times say little about a real GPU.

## Comparing pictures

Two runs of one build give identical pictures. Brave changes about 500 pixels of every canvas a page reads by 1/255, against fingerprinting: the profile turns that off. Against the desktop (`monolith --shot`, same size) a few thousand pixels differ, nearly all by 1 or 2/255 ([web-export.md](../web-export.md) §8).

## Exit codes

| Code | Meaning |
|---|---|
| 0 | every picture arrived, no error in the log |
| 1 | an error in the page, a rejected WebGL call, a shader error, a fragment shader with more than 16 textures, a timeout, no browser, no picture |
| 2 | usage |
