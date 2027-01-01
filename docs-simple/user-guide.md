# User guide

How to move through a map, point at things, send requests and follow them, use the panels, and tune the graphics. First time here? Start with [getting started](getting-started.md). Terms: [glossary](glossary.md).

## Getting around

Keys depend on the mode: **R**, **G**, **S**, **1**–**6** and others mean one thing in walk and spectator mode, another in [edit mode](editor-tools.md) and [draw mode](painting.md). The Esc keybindings panel shows each mode's keys.

The editor starts in **walk mode** at the map's spawn point. The HUD shows state (mode, effects, selection, unsaved edits) at the top, and **key hints** at the bottom left: the keys that do something right now, in this mode, with this selection, on this map. Hold **Shift**, **Ctrl** or **Alt** to see only what that key adds. For every key press **Esc** with nothing to close and click **See keybindings** (one section per mode, type to search, ←/→ change section), or read [the key list](../docs/keys.md).

| Key | Action |
|---|---|
| **WASD** + mouse | walk and look; **Shift** runs, **Space** jumps |
| **F** | fly with no collision: Space up, Ctrl down, Shift ×4 |
| **Tab** | spectator mode and back |
| **1**–**6** | toggle volumetric fog, distance fog, SSAO, SSIL, bloom, sun (relative to what the map sets) |
| **L** / **Shift+L** | flashlight / night vision for dark places (not part of the map; not in edit or draw mode) |
| **F1** | the HUD with key hints → without them → hidden → back |
| **F2** | graphics settings |
| **F3**, **Shift+F3**, **F4** | render inspector (below) |
| **F5** / **F6** | id panel / groups panel (below) |
| **F7** | the map's own code: movement on or off ([map code](map-code.md)) |
| **F8** | accept the map's own code, so the editor runs it (**SHIFT+F8**: also its later changes) |
| **F9** | export the open map to `export/<map>-<stamp>/` ([export](export.md)) |
| **F12** | screenshot into `screenshots/` |

In **spectator mode** you fly freely: WASD + mouse, **E** / **Q** (or Space) up and down, the wheel sets the speed (1–400 m/s), Shift ×4, Alt ×0.25. **←** / **→** fly to the previous / next viewpoint of the map. **P** prints and copies the view as `--pos … --look …`, handy for a `viewpoint` line. **G** moves the walking player to the camera. **O** shows or hides barriers (invisible walls). **U** shows or hides the map's notes (editor-only text; see below).

On a map with **variations** (other looks of the same level: a winter, a night) the HUD names the one on screen. **Y** / **Shift+Y** show the next / previous one, **Alt+Y** a list to pick one by name (type to filter, **Enter**, **Esc**); with objects selected, **Alt+Y** shows just those objects in the variation you pick (or *follow* to undo it), while the rest of the map stays in its own. **Shift+O** tints what the variations change: orange geometry, blue look, violet shadow, green `only` lines, red `except` lines, a cyan outline for a changed material; objects missing from the variation on screen show as faint outlines and can still be selected. Point at an object for a label of what changes in which variation. The variation on screen is never saved to the map.

The map reloads whenever one of its files changes, whether you or Claude edited it. The HUD says `map reloaded (N boxes)`, or shows the parse error in red; the previous version stays loaded until the file is valid again.

## Pointing at things and sending a request

All of this happens in spectator mode.

| Input | Action |
|---|---|
| Crosshair | outlines the object under it; the HUD shows its group, material, map line, id and distance |
| Click / **Shift**+click | select the object / add or remove it |
| **Ctrl**+click | select the object's whole group |
| Right click | clear the selection |
| **C** | snip mode: the view freezes; drag a rectangle over the screen (Shift+drag adds one); **D** switches to the pen |
| **V** / **Shift+V** | volume mode: mark boxes in the world / a volume from the selection |
| **M** | edit mode: change the map by hand |
| **B** | draw mode: paint on surfaces |
| **U** / **Shift+U** | show or hide notes / in edit mode: a new note at the cursor, or the selected note's text |
| **Ctrl+Z** / **Ctrl+Shift+Z** | undo / redo a manual edit |
| **Ctrl+S** | save manual edits to the map file |
| **Enter** | open the prompt box |

**Notes** are text for whoever edits the map, at a point in the world (`note "…" x y z` lines: [map format](map-format.md)). They are never part of the game. In edit mode click a note to select it: **G** or the arrows move it, **Shift+U** changes its text, **Delete** removes it, **Ctrl+D** duplicates it, **Ctrl+I** gives it an id. With no note selected, **Shift+U** adds one at the cursor: type its text and press **Enter**.

Snips, the pen, volumes and the 3D snip are described in [editor tools](editor-tools.md#pointing-in-more-ways-snips-sketches-volumes).

Press **Enter**, type what you want ("plant three more pines along the path", "hang a neon sign over each of these stalls") and press **Enter** to send. **Shift+Enter** starts a new line, **Esc** cancels. "This" and "here" mean what the crosshair points at, "these" the selection, a rectangle "this area", a volume "this space" (V1, V2, ...). Start with `@after` when the request builds on earlier ones (it waits for them), and with `@fast`, `@default` or `@heavy` to choose the Claude model tier; otherwise a small classifier picks it (`MONOLITH_CLASSIFIER=off` turns it off).

A request needs the map file to show what you see. With unsaved manual edits, **Enter** sends nothing and says so; **Ctrl+S** in the prompt box saves and sends.

## What happens next

The editor saves the request, with screenshots and what it knows about the spot, into `requests/<id>/` and queues it. The first request opens the **coordinator**, a Claude Code terminal that hands each request to a helper agent, several at the same time, also on the same map. When a request is finished, its change is merged into your map and the running editor reloads it; a long one delivers in parts.

The HUD numbers your requests: `classifying`, `queued`, `running`, `[?]` (a question waits for you in the coordinator's terminal; answer there), `[code?]` (a request wants to change monolith's code; type yes or no there), then `[done]`, `[failed]` or `[cancelled]` for 20 seconds. A running request shows the last part it has put into the map; `merging` or `landing` means its work is going in now. All open requests are listed (what waits for you first); if they don't fit, the last line counts the rest. The list survives an editor restart.

| Key | Action |
|---|---|
| **R** | fly back to where the last finished request was made |
| **K** / **Shift+K** | take the latest / all finished requests off the list |
| **Ctrl+K**, then a number | finished: off the list; queued: cancel; running: type the number again within 3 s to cancel. Two digits work too (**Enter** ends the number; `0` alone is 10) |
| **Ctrl+Shift+K** | close the coordinator's terminal |

In the coordinator's terminal you can also type `status`, `pause` / `resume`, `cancel <name>` or `stop`. Each finished request leaves a `result.md` in its folder. A request that changed C code says "restart needed".

**Every request is a commit** in the map package's own git repository, `<slug>: <summary>` (a long request: one per part); your hand edits before it are committed first. Read one with `git -C maps/<name> log -p -1`; take it back with `git -C maps/<name> revert <commit>`. If Claude's usage limit is reached, a second account can take over (`MONOLITH_CLAUDE_FALLBACK`, [command line](command-line.md)). How it works inside: [how it works](how-it-works.md).

## Render inspector (F3, Shift+F3, F4)

Off by default; shows what the renderer draws. **F3** cycles outlines: by material, by shader, by draw kind, off. **Shift+F3** opens a panel of every material and shader with its draws and triangles: type to filter, **Space** hides or shows the selected one, **I** shows it alone. **F4** cycles buffer views (albedo, normal, SSAO, bloom, ...); **Shift+F4** goes back.

## Id panel (F5) and groups panel (F6)

**F5** lists every map line with an `id n` prefix: type to filter, **Enter** flies to the line's objects and selects them, **Delete** removes the id only, **Shift+Delete** removes the objects. **Ctrl+I** gives the selected line an id.

**F6** lists every group by name, sorted by area (the text before `": "`). **Enter** selects the group and flies to it; **Ctrl+R** renames, **Delete** twice deletes, **Ctrl+D** duplicates, **Ctrl+N** makes a group from the selection, **Ctrl+G** puts the selection into the highlighted group. These are manual edits like any other (undo, **Ctrl+S**). On a map with variations both panels show what each variation changes, and **Ctrl+Y** in the groups panel shows the group in another variation. More in [editor tools](editor-tools.md#groups-as-units).

## Graphics settings (F2)

Use the arrow keys or the mouse; values that differ from the preset are pink. **Esc** or **F2** closes and saves to `~/.config/monolith/settings.ini`. **The map is the source of the look:** every setting is relative to it, **ultra** shows the map exactly, and an effect the map turns off stays off.

| Preset | What it trades |
|---|---|
| ultra | nothing |
| high | baked ambient occlusion instead of SSAO + SSIL, baked fog lighting, 3 sun cascades, 16 shadow taps |
| medium | high + half the fog steps, 4096 shadow map, 2 sun cascades |
| low | no AO (SSAO turned back on uses 8 samples), no bloom, no SSR, half the fog steps, 2048 shadow map, 2 sun cascades, 8 shadow taps |
| potato | for very slow computers: low without volumetric fog and reflection probes, 1024 shadow map, 1 sun cascade |

**Far shadows** keeps the sun's shadows past the shadow range, coarser (off: no shadows there). **Compact sun shadows** halves the video memory of the sun's shadows; far shadow edges can look very slightly different. **Sun cascades** (fewer: cheaper, coarser near shadows) and **Shadow taps** (8 / 16 / 32: grainier to smoother soft edges) restart the renderer, about a second.

**LOD pixels** sets how early far boxes and models are drawn simplified (off: never); **Streaming** keeps only the nearby detail in video memory (**Stream budget** caps it); **Texture streaming** does the same for textures when the map has a texture pack (**Texture budget** caps it); **Render scale** is lowered by hand. The panel also has **Save edits** (manual, or auto: every edit written at once) **Barrier overlay**, **Notes overlay** and **Key hints**. `--settings`, `--no-settings` and `--quality` change settings for one run ([command line](command-line.md)).

**Effect detail** (1 to 3) trades details of a map's own effects for speed: in a map with rain the splashes, drips and far drops.

**Reflection probes** lets maps with `probe` lines reflect what is off the screen, so reflections stay when you look down.

## The view-only build

On any system but Linux (`build/win/monolith.exe`, built with `./build.sh --win`) monolith only opens a map to benchmark, look at and debug it: walking, flying, viewpoints, 1–6, L / Shift+L, F1–F6 (read-only), F12, selecting and hot reload work. Editing, painting, requests and export say "view-only build: editing and requests need the Linux editor".

## Making maps

A map is a folder in `maps/` ([map format](map-format.md)). Create one with `./build/linux/monolith --new-map <name>` or `/new-map <name> <description>` in Claude Code, then open it with `--map maps/<name>`; describe it in your first request and Claude builds to the brief. You can also edit the `.map` file in any editor; it reloads on save. A map from an older monolith won't load: run `/migrate-map <package>` in Claude Code. To use a map in your own program: F9 or `--export` ([export](export.md)).

Full reference: [docs/user-guide.md](../docs/user-guide.md)
