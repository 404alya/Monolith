# `src/main.c`: the editor's entry point, keys and command line

monolith is an AI-assisted map designer with deterministic edits, for 3D levels of any style (raylib + R3D).

The level is a map package (`maps/<name>/`): a plain-text `<name>.map` of boxes, models, materials, lights and environment, plus its design brief `MAP.md`, shaders, models, textures and `ASSETS.md`. The format is described in [monolith_scene.md](monolith_scene.md) (the scene runtime). The scene runtime (`runtime/monolith_scene.h`) loads, draws and hot-reloads the package while the editor runs. The default map is `maps/pine_forest/` (opened without `--map`).

In spectator mode you point at things, select boxes and models or drag out screen regions, and type a request. The editor writes `requests/<id>/` and queues it for the request coordinator: one Claude Code session (with another AI program, `MONOLITH_AI`: `build/tools/request-runner`) in its own terminal, which the editor starts when none runs (`.claude/skills/coordinator`) and which hands each request to a subagent (`.claude/skills/map-request`).

Engine reference: [architecture.md](../architecture.md).

## View-only build

The editor edits and reaches the AI only on Linux (+ i3 / sway). Built for any other platform (today `build/win/monolith.exe`, run on Windows or under wine: `./build.sh --win run`) it is a viewer, to benchmark, view and debug a map (`MONOLITH_EDITING 0`, `src/common.h`).

**Works:**

- walking / flying, the spectator camera (TAB, viewpoints, P, G);
- 1..6, L / SHIFT+L (flashlight, night vision), F1, F2 (without the Editor row; the settings file is saved), F3 / SHIFT+F3, F4 / SHIFT+F4;
- F5 and F6 read-only (filter; ENTER flies there and selects);
- F12;
- selecting with the mouse (the HUD shows the object's line);
- the ESC menu and keybindings panel (it lists only these keys);
- hot reload of a map edited elsewhere;
- the flags not listed below (`--shot`, `--bench [--headless]`, `--dump-*`, `--tri-report`, `--inspect-model`, `--input-script`, the graphics and debug flags).

**Refused:**

- keys: M (the edit mode and everything in it: the transform modal, the rotate gizmo, I, CTRL+D, DELETE, CTRL+I), B, ENTER, C, V / SHIFT+V, CTRL+S, CTRL+Z / CTRL+Y, F9, K / SHIFT+K / CTRL+K / CTRL+SHIFT+K, R, and DELETE / SHIFT+DELETE / CTRL+I in the id panel. The HUD says "view-only build: editing and requests need the Linux editor" (`MSG_VIEW_ONLY`, `src/msg.h`).
- flags: `--apply-edits`, `--edit-script`, `--paint-script`, `--runtime-paint`, `--runtime-paint-script`, `--runtime-paint-budget`, `--runtime-paint-atlas`, `--new-map`, `--submit`, `--submit-file`, `--submit-wait`, `--close-submitted`, `--type`, `--classify`, `--edit-mode`, `--edit-id`, `--edit-modal`, `--edit-save`, `--model-picker`, `--model-picker-key`, `--draw-mode`, `--draw-panel`, `--draw-state`, `--cursor`, `--region`, `--volume`, `--sketch`, `--work-plane`, `--bake-surface` (and its `--bake-*` options), `--export` (and `--export-only`, `--export-overwrite`) and `--compile` print that message and exit 1 before anything is written.

The launcher (`launcher.c`) is not in that build.

## Controls

Every key, in the words people read, is one table: `src/keytable.c` ([keyhints.md](keyhints.md)), which the keybindings panel (ESC), the HUD's key-hint strip and [../keys.md](../keys.md) (made from it by `./build.sh test keytable -- --write`) all read. The tables below are the code's reference: where they and the table disagree, the code decides.

**Key-hint strip** (`keyhints.c`): at the bottom left of the HUD, above the map message line, at most two lines in the left half of the screen, the keys that work in this frame's mode (walk, spectator, edit mode, the transform modal) with the current selection and map (`KeyHintsContext`: one mode, facts, the modifiers held); with SHIFT, CTRL or ALT held only that modifier's keys. It is not drawn while typing, in a panel, in draw mode, in snip / volume mode or barrier placement (their help bars), while a spectator toast is up, or with the keybindings menu open. Its state is `gfx.keyHints` (settings `key_hints`, default on); in a `--shot` only with `--key-hints`.

| Key | Action |
|---|---|
| WASD / mouse | walk & look |
| SHIFT | walk faster |
| SPACE | jump |
| F | toggle fly (noclip) |
| 1..6 | toggle effects (volumetric fog, fog, SSAO, SSIL, bloom, sun): each key flips that effect relative to the map's setting; flips survive hot reloads |
| L / SHIFT+L | flashlight / night vision ([vision.md](vision.md)): viewing aids for dark places, not part of the map, off at start, kept across hot reloads and renderer restarts; the HUD's top line shows `light` and `night` like the toggles. Walking and spectator mode; not while typing, in a panel, in edit mode (its L), draw mode (its L), snip mode's pen (its L) or a grab / rotate / scale. Request images and snips are rendered without them |
| F1 | steps through the HUD: with the key hints → without them (saves `key_hints`) → hidden (also hides the crosshair and selection overlay) → all of it again; in a `--shot` the hints' state is the run's own (`--key-hints`) |
| F2 | graphics settings panel (see below) |
| F3 | render inspector (see below) |
| SHIFT+F3 | the inspector panel (see below) |
| F4 / SHIFT+F4 | R3D buffer view: scene, albedo, normal, orm, radiance, specular, ssao, ssil, ssgi, ssr, bloom, dof (named in the HUD) |
| F5 | the id panel (see below) |
| F6 | the groups panel (see below) |
| F12 | screenshot into `screenshots/<date>_<time>.png` (`SCREENSHOTS_PATH`, else next to the executable) |
| TAB | toggle spectator camera |
| F7 | the map code's behaviour on / off (`fixed_update`, `update`). Off: the map is loaded again from its working text, so everything stands where it is written, and the code starts again |
| F8 / SHIFT+F8 | accept the package's code as it is now / and every change of it while this editor runs ([mapcode.md](mapcode.md)); refused in an AI agent's shell |
| F9 | export the open map as a self-contained folder (package, scene runtime, R3D, `build.sh`, README) into `export/<map>-<YYYY-MM-DD_HHMMSS>/` next to `requests/` (`export.c`, like `--export`) |
| ESC | closes the prompt box / leaves snip or volume mode / closes the panel (no quit: close the window); with nothing to close: the menu (see below) |

**F2, the graphics settings panel** (`settingspanel.c`): preset potato/low/medium/high/ultra, then the Display, Shadows, Ambient occlusion, Fog, Post, Performance and Editor rows (on a map with variations a last *Variation* row: the one on screen, `PANEL_VARIATION`, never saved). UP/DOWN select, LEFT/RIGHT (or the mouse: arrows, wheel) change. Changes apply at once (a shadow map size restarts the renderer, ~1 s). ESC / F2 close; the settings are saved to the settings file on close. Camera and editor keys are frozen and the cursor is free while it is open.

**"(cached)" after the fps:** nothing changed, and the frame reused the last R3D image.

**F3, the render inspector** (spectator mode; `inspector.c`): outlines of what is drawn, cycling off → by material → by shader → by draw kind (merged cell mesh / instanced / model), with labels of the draw under the crosshair and the 24 nearest ones.

**SHIFT+F3, the inspector panel:** materials, then shaders (draws, triangles). Type to filter, UP/DOWN select, SPACE hide / show (shadows too), I isolate (again: all back; CTRL+I while a filter is typed), ESC close. It takes the keys while open.

**F6, the groups panel** (spectator mode; `groupspanel.c`, [groupspanel.md](groupspanel.md)): every group by name (every `group` statement with that name, in any file), sorted by area with an area row for an area of several groups (name, objects, file, lines). Type to filter, UP/DOWN select, ENTER select the group (an area: its groups) and fly there, CTRL+R rename (a text field), DELETE twice within 3 s delete (an area: each of its groups), CTRL+D duplicate as a new group, CTRL+N a new group from the selection (a text field), CTRL+G the selection into the group, ESC / F6 close; on a map with variations a column of what each variation does to the group (its `in "<v>" group` swaps and keys; "view: <variation>" while the group is shown in one) and CTRL+Y / CTRL+SHIFT+Y the group's variation for viewing (`MS_SetGroupVariation`: follow the map, 0, 1, ...). Edits are live and undoable (CTRL+S saves). It takes the keys while open; a scripted shot (`--input-script`) drives it too.

**F5, the id panel** (spectator mode; `idpanel.c`): every `id N` line of the map (id, line, kind, objects, file or material, group; on a map with variations a column naming the variations that change the line and how). Type to filter, UP/DOWN select, ENTER fly there and select, DELETE remove the id prefix (the objects stay), SHIFT+DELETE remove the objects, CTRL+I id for the selection's line, ESC / F5 close. Edits are live and undoable (CTRL+S saves). It takes the keys while open.

**ESC menu:** with nothing to close, ESC shows the menu with one "See keybindings" button. ENTER or a click opens the keybindings panel (`keyspanel.c`): one section per mode with sub-headings for the state a key needs, the keys as caps and the descriptions wrapped (`UiListDrawVar`, `UiTextWrap`); LEFT / RIGHT or a tab change the section, typing searches all of them (keys, text, sub-headings, strip words and each row's extra search words), ESC / F1 close. The HUD's key-hint strip lists the keys that work now (above).

**Reload line:** the HUD's bottom line shows "map reloaded (N boxes)" after an edit to any file of the map package (map, shaders, textures), or the error (`file:line: message`) in red while the package is broken (the old map stays loaded).

## Spectator

| Key | Action |
|---|---|
| WASD / mouse | move & look |
| E/Q or SPACE | up/down |
| mouse wheel | base speed |
| SHIFT / ALT | speed x4 / x0.25 |
| LEFT/RIGHT | fly to previous/next viewpoint |
| P | print + copy current view as `--pos`/`--look` arguments (`--pos` = feet) |
| G | move the player here |
| O | the barrier overlay on / off (the map's invisible walls as red boxes; saved as `barrier_overlay`; never in walk mode) |
| U | the notes overlay on / off (the map's `note` lines as labels; saved as `notes_overlay`; never in walk mode; Shift+U is the edit mode's note key) |
| Y / SHIFT+Y | a map with variations: the next / previous variation on screen (`varview.c`, [varview.md](varview.md); also edit mode, not draw mode; CTRL+Y stays redo). `MS_SetVariation`, then `ApplyEnvironment` as after a reload; a refusal shows on the HUD's variation line |
| ALT+Y | the list of the map's variations (`UiList`; type to filter, ENTER show it, ESC close; takes every key while open); with objects selected the list is for them (*follow*, then the variations: `MS_SetEntityVariations`, a view setting) |
| SHIFT+O | the variation overlay on / off (saved as `variation_overlay`, default off; never in walk mode); O without SHIFT stays the barrier overlay |

## Map designer

Spectator mode; see `designer.c` / `launcher.c`.

### Selecting

| Key | Action |
|---|---|
| crosshair | the box or model under it is outlined (models: their rotated bounds); the HUD shows its group and map line (models: file and transform too) |
| LMB | select the object under the crosshair (replaces the selection) |
| SHIFT+LMB | add/remove that object |
| CTRL+LMB | select its whole group |
| CTRL+SHIFT+LMB | add the whole group |
| RMB | clear the selection |

The selection survives map hot reloads: objects are matched by identical geometry (models: world bounds), else by the same map line + index within it + group; the HUD says if any got lost.

### The prompt box (ENTER)

ENTER opens the request prompt box. In the box: type, BACKSPACE/DELETE (CTRL+BACKSPACE: a word), LEFT/RIGHT/UP/DOWN, HOME/END (with CTRL: the whole text), CTRL+V paste, SHIFT+ENTER new line, ENTER send, ESC cancel (discards the text). While the box is open every editor key and the camera are frozen and the mouse cursor is free. If sending fails, the box stays open with the text.

### Snip mode (C)

The camera freezes and the cursor is free.

- Drag: a screen region (replaces the others); SHIFT+drag: add one.
- ENTER: the prompt box with the regions (and the object selection made before C) attached.
- RMB / ESC / C: leave snip mode and drop the regions.
- ESC in the prompt box returns to snip mode with the regions; a successful submit ends it.
- D: the pen on / off (`designer.pen`; docs/editor-tools.md §4). With the pen, a LMB drag draws a stroke (`designer.sketches[]`, the one being drawn is the last); 1-4 colour (red, yellow, blue, white), F / L / A / O kind (free, line, arrow, circle), BACKSPACE removes the last stroke, SHIFT+BACKSPACE all. Strokes and regions go into one request; leaving snip mode drops both.

The bundle lists what each region shows and what each stroke passes over (`designer.c`: `DesignerAnalyzeRegion`, `DesignerAnalyzeSketch`); `Submit` draws the strokes into `view-marked.png` and alone into `sketch.png` (`DesignerDrawSketchesAlone` on the cleared target).

### Volume mode (V)

World-space boxes (the camera keeps flying).

- LMB on a surface: the first corner; LMB again: the opposite footprint corner; then mouse up / down or the wheel sets the height (camera frozen; SHIFT x4), and LMB / ENTER adds the volume.
- Points snap to N's step (0.1 / 0.25 / 0.5 / 1 / 2 m, default 0.5) on the axes along the clicked face; CTRL = no snap.
- Corners in the air: a click on the sky lands on the work plane (`DesignerWorldPoint`, docs/editor-tools.md §1), ALT+click on it even over a surface; x and z snap to N's step. Its height: after the first corner that corner's; before it `designer.workPlaneY` once PGUP / PGDN (while the next click would use the plane; ALT+PGUP / PGDN stay the active volume's grow) or `--work-plane` set it, else the last volume's base, else the eye minus `MS_DEFAULT_EYE_HEIGHT` on the snap grid. Drawn live only (a grid patch, a cross and a tick down to the ground); the HUD's volume line says `work plane y …`. Leaving volume mode forgets a PGUP / PGDN height (not `--work-plane`'s).
- RMB / ESC cancel the volume being made, else leave volume mode (as V does).
- In the mode: `[` `]` = the active volume; arrows / PGUP / PGDN move it one step (arrows along the world axes nearest to the view; they don't fly to viewpoints then); ALT + them grows that side, ALT+SHIFT shrinks it; DELETE removes it, SHIFT+DELETE clears all; ENTER = prompt box.

Volumes stay (through map reloads and submits too) until removed; they are never written to the map. The bundle lists what each volume holds (`designer.c`, `volumes[]`).

X marks the active volume as a 3D snip, or unmarks it (`DesignVolume.snip`; dashed edges, label `V<n> snip`). At submit `RenderSnips` (`main.c`) renders each snip's four cameras (`DesignerSnipViews`: view, front, side, top; fovy 40, 1024 x 768, far enough back for the box's bounding sphere) into an offscreen target with R3D's resolution set to its size, the scene clipped to the box (`MS_SetClipBox`, which also turns the depth pre-pass off), the sky a flat grey (128) and distance and volumetric fog off (set after `MS_PushLights`, which applies fog zones), then restores R3D's environment byte for byte and its resolution; the launcher writes `snip-<n>-<side>.png`.

SHIFT+V makes a volume from the selection's bounds (or the crosshair object's). H turns the active volume into a `barrier` line (EDIT_BARRIER_ADD through the edit mode's `BarrierAdd`; the volume stays).

### Barriers (O, H)

The barrier overlay (`DesignerDrawBarriers`, drawn after the scene and before every other overlay): in spectator mode while `gfx.barrierOverlay` is on (O toggles it and saves the settings file at once; default on), never in walk mode, in a `--shot` only with `--show-barriers` (then `DrawScene` keeps its depth for it). While it is on the designer's pick (`PickShown`) takes the nearest barrier in front of the visible hit (`MS_RaycastBarriers`), so barriers are pointed at, selected and edited like boxes; when it is off the pick passes through them as `MS_Raycast` does. H in edit mode starts the volume mode's three clicks with a barrier as the target (`designer.barrierPlace`: the edit mode stays on, the draft is drawn in the overlay's colour, RMB / ESC cancel back to the edit mode); the finished box waits in `designer.barrierBox` and the edit mode's next update writes it (`EDIT_BARRIER_ADD`, one undo step) and selects the new barrier.

The variation overlay (`varview.c`, [varview.md](varview.md)): spectator and edit mode while `gfx.variationOverlay` is on (SHIFT+O toggles it and saves the settings file; default off), never in walk mode, in a `--shot` only with `--show-variations` (SHIFT+O in an `--input-script` toggles the shot's own flag); only on a map with variations. `VarViewDrawOverlay` draws after the barrier and notes overlays (`DrawScene` keeps its depth for it); its hover label (`VarViewDrawLabel`) goes with the designer's overlay, over the gizmo and the crosshair. While it is on `DesignerShowAbsent` makes the designer's pick (`PickShown`) take the nearest absent object whose bounds the ray enters in front of the hit, so objects the variation on screen leaves out are selected and edited like others. The HUD's variation line (`VarViewDrawHud`) comes first under the status line on maps with variations; `FrameKey` holds `MS_GetVariation(scene)` and `VarView.generation` (+1 on every map or group switch that took).

The notes overlay (`DesignerDrawNotes`, 2D, drawn after the barrier overlay and before every other overlay): in spectator and edit mode while `gfx.notesOverlay` is on (U toggles it and saves the settings file at once; default on), never in walk mode, in a `--shot` only with `--show-notes`. Each note of `scene->notes` is a mark at its point and a label (`UiText` at the nearest UI text size to its `size`) on a backdrop with a 2 px bar in its colour (`UI_NOTE` without one); a note behind the camera, beyond 60 m (`NOTE_FAR`) or behind what `DesignerPick` sees from the camera is not drawn. `DesignerShowNotes` hands the designer the frame's camera; in edit mode an LMB press on a mark or label (`DesignerNoteAt`, the topmost) selects that note (`designer.noteSelected`, never together with objects). The edit mode's note keys (`editmode.c` `NoteKeys`, G's grab `NoteGrabUpdate`, Shift+U `NoteTextKey`) write `EDIT_NOTE_*` edits; Shift+U opens the prompt box for a note's text (`designer.promptNote`), whose Enter returns `DESIGNER_NOTE_TEXT` and main calls `EditModeNoteText`.

### Edit mode (M)

The edit mode (`editmode.c`, [editmode.md](editmode.md)) makes manual edits of the selection as minimal text edits (`mapedit.c`, [mapedit.md](mapedit.md)) of the working copy, the map text the scene shows. Each one goes live at once (`MS_EditSetText`: only what changed is rebuilt, nothing is read from disk); no request is made.

**Camera and cursor.** In the mode the camera flies only while RMB is held (mouse look, WASD / E / Q / SPACE, wheel speed, SHIFT x4, ALT x0.25; the cursor is hidden then). Otherwise the cursor is free: what is under it is outlined, LMB / SHIFT+LMB / CTRL+LMB select there, and an RMB click (released within 0.25 s, moved < 4 px) clears the selection.

**The transform modal (G / ALT+R / S)** grabs / rotates / scales the selection (`transform.c`, [transform.md](transform.md)):

- the mouse or a typed number drives it;
- X / Y / Z lock an axis, SHIFT+X / Y / Z a plane; the same key again uses the active object's own axes (the first selected box or model), a third time none;
- CTRL held snaps (N step, the angle snap, 0.1), SHIFT held x0.1;
- LMB / ENTER commit one edit, RMB / ESC cancel;
- ALT+R about a vertical axis seen from the side: drag right and the near side goes right, 0.5 deg / px;
- boxes follow the turns the edits accept, the others are named in red; a turn that changes nothing (a square box by 90 deg) is named in red and writes nothing;
- stairs / waffles can't turn or scale.

**R / SHIFT+R** turn the selection 90 / -90 deg about the vertical, each object about its own centre / origin or its line's written pivot (one edit, no modal; whole groups about the group's pivot when it has one). **ALT+SHIFT+R** resets its rotation. **J / SHIFT+J** set the selection's pivot at the snap point nearest the cursor (a whole group: the group's) / remove it; **T** toggles `movable` on the selected lines ([editmode.md](editmode.md), [movable-objects.md](../movable-objects.md) §9).

**The rotate gizmo** (with a box, block or model selected, no modal, RMB not held): X / Y / Z rings (red / green / blue, their front halves), a white view ring and a grey trackball disc at the pivot, 120 px.

- LMB drags a ring (the angle swept in its plane; edge-on: the turntable), the view ring (the dial) or the trackball (about the axis across the drag, 0.5 deg / px).
- CTRL snaps to the angle snap, SHIFT x0.1, digits type the angle.
- The release commits; a click keeps it open as the modal.
- L: the gizmo's axes global / local. SHIFT+N: the angle snap 1 / 5 / 15 / 45 / 90 deg (default 15).

**Other keys in the mode:**

| Key | Action |
|---|---|
| arrows / PGUP / PGDN | move the selection one snap step (N: 0.1 .. 2 m, shared with volume mode; the arrows follow the world axes nearest to the view and don't fly to viewpoints then; CTRL: no grid) |
| DELETE | remove it |
| CTRL+D | duplicate it |
| I | the model picker (`modelpicker.c`, [modelpicker.md](modelpicker.md)): the package's models listed in `ASSETS.md` with thumbnails, triangles, size and licence; type to filter, UP / DOWN select, ENTER places the model at the point under the cursor as one live edit and selects it, so G moves it; ESC, or I with nothing typed, closes; it takes every key while open |
| CTRL+I | give the selection's line an id (one line: a panel to type it, ENTER sets, ESC cancels; several lines: the next free ids; a whole group: the group's id) |
| G | the grab (in the mode, G is not "move the player here") |
| M / ESC (and V, C) | leave; with unsaved edits the first M / ESC only says so |

The HUD shows the snap step, the first selected object's map line and entity id, and the last edit. With a request of this run queued or running on the map, the first edit after the last save (and a save) only warns (again within 3 s: go ahead).

### Draw mode (B)

The draw mode (`drawmode.c`, `drawpanel.c`; [drawmode.md](drawmode.md), [painting.md](../painting.md)) paints on boxes and models, a layer over their material (its look stays wherever it isn't painted). The keys are Aseprite's (painting.md 18.3; the tool keys are one table, `src/drawkeys.c`). The cursor stays free and the mouse moves the camera (`Spectator.mouseNav`, painting.md 18.7): no keyboard flight, no mouse look; RMB no longer flies here (edit mode keeps RMB flight).

| Key | Action |
|---|---|
| B, E, S, G / SHIFT+G, L / SHIFT+L, U / SHIFT+U, D / SHIFT+D, M / SHIFT+M, Q / SHIFT+Q, W, V, R / SHIFT+R, I | the tool: pencil, eraser, spray, bucket / gradient, line / curve, rectangle / ellipse (again: filled), contour / polygon, marquee / elliptical marquee, lasso / polygonal lasso, magic wand, move, blur / jumble, eyedropper (again: screen ↔ paint) |
| LMB drag | the tool (pencil, eraser, bucket in whole-region mode paint; the others come with the tools' round) |
| ALT+LMB | pick the colour (an opaque paint texel, else the surface's albedo) |
| 1..5 | pencil round / square / soft, eraser, bucket in whole-region mode (the effect toggles wait) |
| `[` / `]` or CTRL+wheel | the size in texels (1..256) |
| SHIFT+wheel | the foreground alpha |
| wheel | toward / away from the point under the cursor (20 % of its distance per notch) |
| MMB drag | orbit around the point under the cursor at the press |
| SPACE + LMB drag, SHIFT + MMB drag | pan (nothing is painted while SPACE or MMB is down) |
| LEFT / RIGHT, P | fly to a viewpoint; print the view |
| X | swap foreground and background |
| CTRL+A / CTRL+D / CTRL+SHIFT+D / CTRL+SHIFT+I, ENTER | the selection and the shapes' ENTER (the tools' round) |
| TAB | hide the panel |
| ESC | cancel the shape in progress; else leave (with unsaved edits the first ESC only says so). M, V and C don't leave: leave first |

The wheel and new drags don't act while the cursor is on the draw panel (`Spectator.navBlocked`); B enters draw mode from spectator mode only.

The panel is docked left: target, pen, colour sliders / hex / recent colours, texels per metre + Resize to density + Pixel look + Clear paint (on a material with a paint grid: the grid line + Fit to grid + Clear paint, no slider; Pixel look moves up beside the brush), the box's face groups + Apply.

The first stroke on a face or model slot gives it a rectangle in its material's atlas (`textures/paint/<material>.png`): a `paint` statement, the material's `paint` key, the line's id, one live edit. A model whose UVs can't carry paint is unwrapped first (a `.paintuv` sidecar). Strokes are undone with CTRL+Z in the same history as the edits. CTRL+S writes the atlases and unwraps (and their `ASSETS.md` rows and sidecars), then the map.

### Saving, undo and redo

**CTRL+S** writes the working copy to the map file (spectator mode). With the settings' Editor row "Save edits" = auto, every edit, undo and redo is written at once instead. "N unsaved edits" shows in every spectator mode while there are any; ENTER in the prompt box then sends nothing (CTRL+S in the box saves and sends). Closing the editor with unsaved edits writes the working copy to the settings folder's `unsaved/<map>-<YYYYMMDD-HHMMSS>.map` (the map file is not touched).

**CTRL+Z / CTRL+SHIFT+Z (CTRL+Y)** undo / redo manual edits (spectator mode; live, like edits). When the map changes on disk (a request, another editor), unsaved edits are applied again on top of it by entity id; the ones that no longer apply are listed in red until CTRL+SHIFT+DELETE. Without unsaved edits the history is dropped.

### Requests in the HUD

**R** flies back to the camera of the last request seen finishing in this run (not to one that finished while the editor was closed).

The HUD lists the coordinator ("running", "starting", "not running") and every open request (order, room and landing states: [launcher.md](launcher.md), "The list in the HUD"): the open requests ("classifying": the AI classifier is picking its model; "queued", "running", "[?]" = a question waits in the coordinator terminal, "[code?]" = a code change waits for approval there) and, for 20 s, finished ones ([done] / [failed] / [cancelled]) with the first line of their `result.md`. Each has a number [n], kept while it is listed. At startup (coordinator mode; `LauncherRestore`, called once before the main loop in interactive runs, and in `--shot --shot-hud` runs only with `MONOLITH_REQUESTS_DIR` set, so other HUD shots don't depend on the real `requests/`) the list is rebuilt from `requests/*/state`: every queued, claimed, question or approval bundle and the ones finished in the last 20 s. On exit `LauncherCloseOnExit` closes the coordinator when nothing on disk is queued, claimed, question or approval (only in runs that restored the list or submitted).

| Key | Action |
|---|---|
| K | take the last finished request off the list |
| SHIFT+K | take all finished requests off the list |
| CTRL+K, n | request [n] (0 alone = 10): finished = off the list; classifying or queued = cancel it; running = type n again within 3 s to cancel it (the coordinator stops its subagent and lists what had changed). A digit acts at once unless a listed number goes on from it: then the next digit is awaited for 1 s (`CLOSE_DIGIT_WAIT`), and ENTER ends the number (that ENTER does nothing else). ESC cancels the pick; the digits don't toggle effects meanwhile. An `--input-script` shot takes these keys only with `MONOLITH_REQUESTS_DIR` set. Bundles always stay |
| CTRL+SHIFT+K | close the coordinator's terminal (press again within 3 s while requests are open; the next submit starts a new coordinator, which takes them up) |

With `MONOLITH_LAUNCH=per-request` (one terminal per request): K / SHIFT+K close the terminals of the last / all finished requests, CTRL+K n closes request [n]'s (running: press n twice); `launcher.c`, region "Closing request windows" ([launcher.md](launcher.md)): i3/sway mark + kill, else SIGTERM/SIGKILL.

## Command line

An unknown flag, a missing or unparsable value, a value that is itself a `--flag`, or a non-finite / out-of-range number prints a message and exits 1 before any window opens. The user-facing reference is [command-line.md](../command-line.md).

### Start position and view

| Flag | Meaning |
|---|---|
| `--pos x y z` | start position (feet; default: the map's spawn) |
| `--look yawDeg pitchDeg` | start view angles (default: the spawn's; with `--view`: override the viewpoint's) |
| `--eye x y z` | start position of the eye (= `--pos x y-1.62 z`); with `--view` it moves the spectator there instead (request bundles use it for their `--shot` command) |
| `--off <keys>` | start with these effects toggled off, e.g. `--off 34` (SSAO + SSIL) |
| `--view <n>` | start in spectator mode at the map's viewpoint n (1-based; a number beyond the map's viewpoints is ignored) |

### Shots

| Flag | Meaning |
|---|---|
| `--shot <file>` | render 30 frames offscreen (1600x900) in a hidden window (never mapped, so the window manager doesn't show it), save the image to `<file>` and exit. No hot reload or request polling during shots |
| `--shot-size <w> <h>` | size of the `--shot` image (default 1600 900); request bundles pass their window size so the reproduction matches `view.png` exactly |
| `--shot-list <cameras.txt>` | with `--shot`: after the picture one of every camera in the file, from the same load ([shotlist.md](shotlist.md)) |
| `--look-at`, `--look-at-line`, `--orbit`, `--plan`, `--section` | with `--shot`: the same words as in a list's line, for one camera ([shotlist.md](shotlist.md)) |
| `--shot-ids`, `--shot-diff <old map>`, `--sheet <columns>` | with `--shot`: objects by colour, before and after, all pictures on one ([shotrun.md](shotrun.md)); the old map's pictures are taken by `ShotOldPictures` before the map loads |
| `--effect-time <t>` | the clock of the map code's effects in seconds (`MS_SetEffectTime`); without it `--shot` uses 0 and the window runs on the clock. While `MS_MapCodeAnimated` the editor doesn't reuse the last R3D image |
| `--map-behaviour [steps]` | the map code's `fixed_update` and `update` run. With `--shot`: that many steps (default 60) at frame 10, then one `MS_FrameMapCode`; in a window the behaviour starts turned on (F7) |
| `--no-map-code` | the package's own code isn't built or loaded |
| `--accept-map-code` | alone with `--map`, no window: lists the files of the package's `runtime/` with their hash and accepts them. Refused in an AI agent's shell |
| `--write-ids` | brings `runtime/<ident>_ids.h` of the map up to date ([map-code.md](../map-code.md) §8), alone or before another windowless mode |
| `--show-barriers` | with `--shot`: the barrier overlay in the shot (and barriers pickable); without it no shot shows barriers |
| `--show-variations` | with `--shot`: the variation overlay (SHIFT+O; `varview.c`) in the shot, and absent objects pickable; its label and legend with `--shot-hud`. SHIFT+O in an `--input-script` toggles it. Nothing on a map without variations |
| `--show-notes` | with `--shot`: the notes overlay in the shot (and notes clickable in edit mode); without it no shot shows notes |
| `--key-hints` | with `--shot --shot-hud`: the HUD's key-hint strip (`keyhints.c`) in the shot; without it no shot shows it, so other HUD shots stay as they were. F1 in an `--input-script` steps through it |

### Graphics settings

| Flag | Meaning |
|---|---|
| `--ao <mode>` | screen-space AO / indirect light trade-off (`atmosphere.c`): full (default), ssao (SSIL off), lite (SSIL off, SSAO 8 samples), off (SSAO + SSIL off), baked (SSAO + SSIL off, the baked occlusion volume instead: `--ao-volume 0.5 0.6`) |
| `--ao-volume <voxel> <intensity>` | trade-off, off by default: bake a world-space occlusion volume of the boxes once per map load (voxel size in m, 0.25..4) and darken the ambient light with it (R3D patch 11; on top of SSAO/SSIL unless `--ao baked`) |
| `--bloom on\|off` | `off`: bloom pass off, exposure x the map's `env bloom.offExposure` instead (default 1.19: same mean brightness, no faint halo at bright openings; `atmosphere.c`); `on`: bloom on whatever the settings say. Default: the settings (on) |
| `--quality <potato\|low\|medium\|high\|ultra>` | graphics quality preset for this run (`MS_Quality` in `runtime/monolith_scene.h`; ultra = the map exactly). Default: the settings file's preset in the interactive editor, else ultra |
| `--settings <file>` | graphics settings file to read (and, from the panel, write) instead of `~/.config/monolith/settings.ini` (`$XDG_CONFIG_HOME`; Windows: `%APPDATA%\monolith\settings.ini`; else next to the executable) |
| `--no-settings` | neither read nor save a settings file |
| `--settings-set key=value` | change one setting as if in the panel (repeatable, after every other flag): applies to this run and is saved to the settings file (in the automated runs listed below only with `--settings <file>`). Keys = the file's (`settings.c`), e.g. `preset=medium`, `render_scale=0.75`, `ao=baked` |
| `--settings-change key=value` | with `--shot`: after 10 frames, apply this change through the panel's live path (repeatable; `shadow_size`, `shadow_cascades` and `shadow_taps` restart the renderer). The shot must equal a run started with `--settings-set key=value` |
| `--fx key=value` | override one effect setting, repeatable, e.g. `--fx ssil.radius=2.5` (keys: `ssao.`/`ssil.samples`, `.radius`; `ssao.intensity`/`.power`; `ssil.gi`/`.ao`; `bloom.levels`/`.intensity`; `exposure`; `vfog.step`/`.length`). Applied after the map's environment and the quality settings (`--quality`, `--ao`, `--bloom`, ...). Values must lie in the range of the matching env key (e.g. `bloom.levels` 0..1) |
| `--shadow <size> <range>` | sun shadow map size (px) and distance (m), overriding the map's `env shadow.size` / `sun.range` (the monolith map: 8192 100) |
| `--shadow-cascades <n>` | sun shadow cascades 1..4, overriding the map's `env shadow.cascades` (`MS_Quality.shadowCascades`, an R3D init hint) |
| `--shadow-taps <n>` | PCF taps of a wide sun cascade, 8 / 16 / 32 (`MS_Quality.shadowTaps`, R3D's `R3D_HINT_SHADOW_DIR_WIDE_TAPS`, patch 44) |
| `--shadow-camera` | sun shadow from R3D's camera-fitted map, re-rendered only when the cached map no longer covers the view (the pre-tile path; default: static world-fixed tiles drawn once per map load, see `monolith_scene.c`; A/B tests) |
| `--shadow-always` | camera-fitted map re-rendered every frame (A/B tests and debugging) |
| `--fog-cache <voxel> <sub>` | trade-off, off by default: bake the sun visibility of the volumetric fog into a 3D texture once per map load (voxel size in m, sub^3 samples per voxel, e.g. 0.5 2) and let the fog march fetch it instead of the shadow map (R3D patch 8); changes the light shafts slightly. Region: the map's `env fogCache.region`, else derived from its bounds |
| `--render-scale <s>` | trade-off, default 1: R3D renders at s (0.25..1) times the window / shot size and upscales the result (`--upscale nearest\|linear\|bicubic\|lanczos`, default bicubic). 0.75 renders 56% of the pixels |
| `--window-msaa` | 4x multisampled window (the default before 2026-10-11): smoother designer overlay lines for ~0.1 ms GPU per frame; the scene image is the same |
| `--no-prepass` | no depth pre-pass before the G-buffer pass (R3D patch 6; same image, for A/B tests: a material's surface shader then runs for every overdrawn fragment) |
| `--no-occlusion` | draw what stands completely behind large boxes too (`MS_RenderSettings.occlusion` off; same image, for A/B tests: [occlusion.md](../../submodules/mr3d/docs/occlusion.md)) |
| `--no-frame-reuse` | always render with R3D. By default the interactive window reuses the last R3D image while nothing that affects it changed (camera, effect toggles, sun, map version, window size): the frame is then only the cached image + HUD/overlay, and the HUD fps line says "(cached)". See the region "Frame reuse" in `src/main.c` |
| `--flashlight` / `--night-vision` | start with the flashlight (**L**) / night vision (**SHIFT+L**) on ([vision.md](vision.md)); for `--shot` and `--bench --headless` (and the editor). An `--input-script` can press `L` and `SHIFT+L` instead: the same image |
| `--frame-reuse` | turn frame reuse on where it is off by default: `--shot` (to check that a reused frame equals a fresh one; logs how many frames were reused) and `--bench-still` (times a reused frame; report suffix `_reuse`, no GPU profile) |

The two camera-fitted modes use one map: with `shadow.cascades` 2 or more it has the cascade layer size (a quarter of the area at 4), so it is coarser than the cascaded tiles.

The flags `--ao`, `--ao-volume`, `--bloom`, `--shadow`, `--shadow-cascades`, `--shadow-taps`, `--shadow-camera`/`-always`, `--fog-cache`, `--render-scale`, `--upscale`, `--window-msaa`, `--no-prepass` and `--(no-)frame-reuse` are graphics settings too: given, each overrides that one setting for this run (after `--quality`). None of them is saved.

Only the interactive editor reads the default settings file: `--shot`, `--bench`, `--dump-*` (`--dump-collision` too), `--ask`, `--apply-edits`, `--export`, `--compile`, `--classify`, `--bake-surface` and `--tri-report` (the `automated` runs in `main()`) never read or save settings unless `--settings` names a file, so their images and numbers stay deterministic.

### Panels and views in shots

| Flag | Meaning |
|---|---|
| `--settings-panel` | with `--shot --shot-hud`: draw the open settings panel into the shot |
| `--inspect <material\|shader\|draw>` | with `--shot`: the render inspector's outlines (F3) in the shot; its labels and HUD line with `--shot-hud` |
| `--output-mode <view>` | R3D buffer view (F4): scene (default), albedo, normal, orm, radiance, specular, ssao, ssil, ssgi, ssr, bloom, dof |
| `--inspector-panel` | with `--shot --shot-hud`: draw the open inspector panel (SHIFT+F3) |
| `--keys-panel [section]` | with `--shot --shot-hud`: draw the open keybindings panel at the first section whose name contains `section` (e.g. edit) |
| `--id-panel [filter]` | with `--shot --shot-hud`: draw the open id panel (F5), with this filter typed |
| `--groups-panel [filter]` | with `--shot --shot-hud`: draw the open groups panel (F6), with this filter typed; `--input-script` drives its keys |
| `--inspect-hide <name>` | hide a material (name) or shader (path) from every pass, as SPACE in the inspector panel (repeatable). A name the map has no material or shader for exits 1 |
| `--inspect-isolate <name>` | draw only what uses it (I). A name the map has no material or shader for exits 1 |

### Benchmarks

| Flag | Meaning |
|---|---|
| `--bench` | visit every viewpoint of the map, spin the camera, print frame time stats, write a Markdown report to `benchmark/<timestamp>_shadow-<size>-<range>.md` and exit |
| `--headless` | with `--bench`: hidden window + offscreen target + `glFinish` per frame, so nothing appears on screen (compare headless runs only with each other) |
| `--bench-frames <n>` | timed frames per viewpoint (at least 10, default 600); fewer = quick screening runs (the camera spins faster, so the shadow map updates more) |
| `--bench-views <list>` | with `--bench`: only these viewpoints, 1-based, comma-separated, in this order (e.g. `1,3,4`; default every viewpoint); exit 1 on a bad list |
| `--bench-still` | like `--bench`, but the camera doesn't spin (the still-camera ideal: no shadow-map re-renders); the report gets a `_still` suffix |
| `--bench-fly [m/s]` | with `--bench --headless`: fly a path through the viewpoints at constant speed (default 40), same frames every run; reports worst frame and its position ([../command-line.md](../command-line.md)) |
| `--limit-gpu <factor>`, `--limit-vram <MB>` | with `--shot` or `--bench --headless`: temporary GPU / VRAM limits ([hwlimit.md](hwlimit.md)) |
| `--bench-window <samples>` | with `--bench --headless`: render into an offscreen stand-in for the visible window (a framebuffer with `<samples>` samples per pixel: 4 = the window's `FLAG_MSAA_4X_HINT`, 0 = single-sample), draw the spectator HUD and overlay on top and resolve it like the swap does (`windowemu.c`), to time the window-only costs without a visible window |
| `--no-profile` | with `--bench`: no per-pass GPU timings (R3D profiler, on by default when R3D is built with `R3D_GPU_PROFILER`, as `build.sh` does) |
| `--note "text"` | free-form note added to the benchmark report |

### Maps, dumps and tools

| Flag | Meaning |
|---|---|
| `--map <path>` | load this map package (folder) or `.map` file instead of the default `maps/pine_forest/` (see below) |
| `--reload-test <path>` | with `--shot`: after 10 frames, load this map (package or file) through the hot-reload path (as if the map had changed), then render the remaining frames. The shot must equal a plain `--shot --map <path>` (proves that every static cache is rebuilt on reload) |
| `--pose <target> <yawDeg>` | with `--shot`, `--bench --headless` or a `--dump-*`: right after the load, turn a movable object about its pivot by `yawDeg` about the vertical (repeatable; [movable-objects.md](../movable-objects.md)). `<target>`: `<key>:<index>` (an entity id as `--dump-entities` prints it, decimal key: the unit of a `movable` line's copy, e.g. `21:0`), a group name (`"door: east"`: the group is made movable, `MS_MakeGroupMovable`, and turned), or a name prefix ending in `*` (every group whose name starts with it, e.g. `"door*"`). Exit 1 when it names nothing or the group is refused (it holds a `movable` line). For shots, dumps and benches of movable objects |
| `--swing <degPerSecond>` | with `--shot` or `--bench --headless`: every movable unit (the `movable` lines' and the groups `--pose` made movable) swings about the vertical through its pivot between 0 and 90 degrees, a new pose every frame (from the frame count at 60 per second, so a bench is the same on any machine): the swinging-door case of the movable objects' benches (`.claude/skills/benchmarking/measurements.md`) |
| `--dump-boxes <file>` | load the map, write every box as hex floats (`%a`) to `<file>` and exit without opening a window (see below) |
| `--dump-scene <file>` | like `--dump-boxes`, plus model files, model instances (transform and world bounds as hex floats), model colliders, materials and lights (format: `src/dumpscene.c`). Maps with models load them in a hidden window |
| `--dump-scene-diff <file>` | the same without object indices and map lines, references by name (group, material, model file): diff two of these to see only the objects an edit changed, even after inserted lines (`src/dumpscene.c`) |
| `--dump-entities <file>` | load the map (no window), write every entity (box, model, light, barrier) with its stable id, source line, copy and transform (`src/dumpscene.c`) and exit |
| `--tri-report <file>` | the map's triangles as the runtime draws them (hidden faces left out), per viewpoint the draws and triangles without and with the mesh levels and those hidden behind large boxes, then per group, material, map line and draw range (format: `src/trireport.c`); loads in a hidden window |
| `--dump-collision <file>` | the map's collision and ray queries over a fixed 48 × 48 grid of its bounds (probe boxes through `MS_FirstCollision`, `MS_ColliderTop`, `MS_ColliderBottom`; rays down and across through `MS_Raycast`), numbered as the other dumps (`src/dumpscene.c`, [dumpscene.md](dumpscene.md)); loads in a hidden window (the model files' triangles) |
| `--walk-to <x y z>`, `--walk-from <x y z>`, `--walk-via <x y z>`, `--walk-straight`, `--walk-jump`, `--walk-grid <m>`, `--walk-every <m>` | can the player walk there (`WalkTo`; [walkroute.md](walkroute.md)): done on the map as it loads, before any window, or after the GPU load when a model collides (`WalkNeedsModels`); alone or with `--shot` |
| `--ask <questions.txt>` | questions about the map, answered on stdout ([ask.md](ask.md)): read before anything loads, answered on the parsed scene of a map without models, else after the load, with `--shot` before the picture is saved |
| `--variation <n\|name>` | the map's variation to load (`MS_LoadOptions.variation`; [variations.md](../variations.md)): the peek load reads the map's names, then the map is loaded in it. For `--shot`, the dumps, `--tri-report` and `--bench --headless`; the dumps then list the scene as the flattened text's load does (`DumpScene` / `DumpEntities` get `variation` true). The interactive editor starts in it too: the variation on screen is a view setting (Y / SHIFT+Y / ALT+Y change it, a renderer restart reloads in the one on screen, hot reloads keep it in the runtime) |
| `--flatten-variation <n\|name>` + `--out <file.map>` | with `--map`: write the map's text with that variation resolved, line for line (`src/flatten.c`, [flatten.md](flatten.md)); no window, nothing else loads. Refused without both `--map` and `--out` |
| `--switch-variation <n\|name>[@frame]`, `--group-variation "<g>" <v>`, `--entity-variation <key>:<i> <v>` | variation changes (`VarArg`, `ApplyVariationArgs`): right after the load (and in the peek load), or at a frame of a `--shot` / bench run, each followed by `ApplyEnvironment`; runs without a window apply all of them after the load in order. The dumps then list the scene as the flattened text's load does |
| `--uncompressed-textures` | textures stored as the files hold them instead of BC7 (`MS_LoadOptions.uncompressedTextures`; `--bake-surface` always does) |
| `--texture-streaming <on\|off\|MB>` | `MS_Quality.textureStreaming` (and `textureBudgetMB`) for this run, before the map loads; not saved |
| `--no-texture-pack` | don't use a texture pack beside the map (`MS_LoadOptions.noTexturePack`) |
| `--variation-build prebuild\|on-switch`, `--variation-caches kept\|redraw` | the load options (`variationBuild`: automated runs prebuild, the interactive editor builds on switch) |
| `--switch-every <frames>` | a bench run switches to the map's next variation every that many frames |
| `--flatten-group "<g>" <v>`, `--flatten-entity <id>:0 <v>` | with `--flatten-variation`: a mix (`FlattenVariation`) |
| `--inspect-model <file>` | print what a model file contains and exit, without a window (see below) |
| `--new-map <name\|path>` | create a map package and exit without opening a window (see below) |
| `--export <dir>` | write the map as a self-contained folder and exit without opening a window (see below); repeatable |
| `--export-only <parts>` | only these parts (`map`, `runtime`, `viewer`, `r3d`, `licences`, comma list) of the `--export` before it |
| `--export-overwrite` | the `--export` before it may write into a non-empty folder, replacing only its own paths |
| `--texture-pack` | the `--export` before it (with the map part) also writes the map's texture pack, in a hidden window ([monolith_texpack.md](monolith_texpack.md)) |
| `--bake-surface <material> <out-prefix>` | bake a material of the map into a tile and exit (see below) |
| `--compile <out>` | compile the map's text (`--map` or the default) into the compiled map `<out>` (`<name>.mapb`, [compiled-map.md](../compiled-map.md)), the file games load, and exit without a window. Checks the package like `--dump-boxes`; the same text always gives the same bytes. Paths in it are package-relative: write it into the package folder |
| `--pack-textures <out.mapt>` | write the map's texture pack (`packtextures.c`) in a hidden window and exit: 0 written, 1 not |

**`--map <path>`.** The path is relative to the CWD; the default is the repo's `maps/` while it exists, else `maps/` next to the executable. A folder loads `<folder>/<name>.map`, else its only `.map` file (else a compiled `<name>.mapb`). The package is reloaded whenever one of its files changes (format: [monolith_scene.md](monolith_scene.md)). A compiled map (`.mapb`, `--compile`) loads too, for the `--shot` and `--dump-*` checks; it has no text, so `--apply-edits`, manual edits and requests refuse it, and a warning says when its `.map` has changed since it was compiled.

**`--dump-boxes <file>`.** For checking that edits to the loader or the map keep the exact box list. A turned box is written as its world AABB, then `" rot y p r center x y z size x y z"`. Any map that fails to parse (with or without this flag) prints `file:line: message` and exits with status 1. Model files are imported on the CPU (a missing, truncated or unreadable one fails), but nothing reaches the GPU (no window).

**`--inspect-model <file>`.** Prints bounds, size, origin, mesh/triangle/vertex counts, materials (= the slots for `material.N`) and their textures (embedded or external, sizes), up axis and unit hints, glTF extensions, warnings (unlit or fully metallic materials, > 50k triangles, textures > 2K, unsupported extensions, no meshes) and a placement line (`src/inspect.c`). A model whose glTF / OBJ / MTL references leave its folder is refused (exit 1) before anything is read.

**`--new-map <name|path>`.** Creates the map package `maps/<name>/`: `<name>.map` with a ground slab, the default material and the default environment written out, a `MAP.md` template, empty `shaders/`, `models/`, `textures/`, `gen/` (scripts and their data), `brief/` (the brief's topic files) and `ASSETS.md`. A path (anything with a `/`) creates the package in that folder instead (its parent must exist; the name is its last component), e.g. a scratch draft. It refuses to overwrite an existing folder.

**`--export <dir>`.** Writes the map (`--map` or the default) as a self-contained folder that builds and runs on its own: the package with every file it references, the scene runtime without its editor parts, `viewer.c`, `build.sh`, the bundled R3D (+ raylib, assimp), licences and a `README.md` (`export.c`). It refuses a non-empty `<dir>` and writes nothing when a referenced file is missing. It needs the repo (not a copied build folder). Each `--export` is an `ExportTarget` in a heap array (`mainHeap.exports`, `MS_PUSH`), a full export unless `--export-only <parts>` follows it (`ExportParseParts`; an unknown name, a second `--export-only` or `--export-overwrite` for the same `--export`, or either before any `--export`, exits 1). `--map` is one for the command. When no export has the `map` or `viewer` part (`ExportNeedsMap`), `main()` reads no map at all and calls `ExportScene(NULL, …)` right after the settings; otherwise the export runs after the map is parsed (`peek`). All exports are one all-or-nothing step ([code/export.md](export.md#nothing-partial)); `--export-overwrite` replaces only the paths an export writes and moves the old ones to `<dir>.replaced-<stamp>/`.

**`--bake-surface <material> <out-prefix>`.** Bakes a material of the map (`--map` or the default) into a tile and exits (hidden window; `src/bake.c`): one square quad of it rendered with an orthographic camera through R3D's albedo and ORM outputs into `<out-prefix>.png` (RGBA: `ALBEDO`, `ROUGHNESS` in A). Options:

| Option | Meaning |
|---|---|
| `--bake-face top\|side` | default top: the quad at y 0, u = x, v = z; side: z 0, u = x, v = y |
| `--bake-size <px>` | default 2048 |
| `--bake-texels <per m>` | default 24: the material's pixel grid; the tile repeats every size / texels m |
| `--bake-levels <n>` | 1..6, default 1: levels 0..n-1 of the pixel grid in one atlas (layout in `bake.c`) |

The material's shader gets `#define MS_BAKE 1`, `MS_BAKE_FACE`, `MS_BAKE_LEVEL`, `MS_BAKE_PERIOD`, `MS_BAKE_TEXELS` in front of its source; a map reads the tile with `data_sampler`.

### Edit and paint scripts

| Flag | Meaning |
|---|---|
| `--apply-edits <script>` | run an edit script (select / also / move / turn / rotation / scale / size / remove / duplicate / add / barrier-add / shape-add / id / paint-add / paint-set / paint-remove / material-set / the variation commands / undo / redo / print; format: [mapedit.md](mapedit.md#edit-script)) against the map file of `--map`, which is required (the script rewrites that file), and exit without a window; exit 1 at the first failing command. With `--variation` the map is loaded in that variation first; the script's `variation <v>` may load it again in another one (`MapEditRunScript` replaces the global `scene`: `main` takes `peek` back from it) |
| `--edit-script <script>` | the same language applied live, as the edit mode does (see below) |
| `--edit-save <manual\|auto>` | the edit save mode for this run (settings: `edit_save`) |
| `--paint-script <script>` | strokes of the draw mode (see below) |
| `--runtime-paint` | load the scene with `MS_LoadOptions.runtimePaint` (windowless runs: `--shot`, `--bench --headless`, `--dump-boxes`, `--dump-scene`, `--dump-entities`); draw mode is refused while it is on |
| `--runtime-paint-budget <MiB>`, `--runtime-paint-atlas <side>` | `--runtime-paint` with `MS_LoadOptions.runtimePaintBudgetMiB` (1..4096) / `runtimePaintAtlasSize` (a power of two, 256..4096) set, to script a full budget and an atlas growth |
| `--runtime-paint-script <script>` | `--runtime-paint` plus the runtime paint script of [painting.md](../painting.md) 19.9 (see below) |
| `--draw-mode` | with `--shot`: open the draw mode (B); with `--shot-hud` its HUD line and the brush cursor at `--cursor` (default: the middle of the shot) |
| `--draw-panel [all\|target\|tools\|color\|density\|faces]` | with `--shot --shot-hud`: the draw mode with the draw panel (or one section of it; `pen` is an alias of `tools`), for HUD images; with `--input-script` the clicks go to the panel |
| `--draw-state <file>` | the draw mode's kept state from and to this file (docs/painting.md 18.6) instead of `<package>/draw.ini`; with `--shot` (which otherwise reads and writes none) or the editor |
| `--cursor x y` | with `--draw-mode` / `--draw-panel`: where the cursor is (shot pixels) |

**`--edit-script <script>`.** The edit script language applied live, as the edit mode does (the working copy, `MS_EditSetText`; the map file is not written), plus:

- `save`: writes the `--map` file like CTRL+S;
- `disk <file>`: the map file becomes that file's bytes, reloaded as by the hot reload, unsaved edits rebased;
- `preview move dx dy dz` / `preview turn ...` / `preview scale ...` / `preview rotation ...` / `preview end` (`MS_EditPreview*`; turn, scale and rotation as the transform modal previews them).

It needs `--map` and `--shot` or a `--dump-boxes` / `--dump-scene(-diff)` / `--dump-entities` flag. With `--shot` it runs after 10 frames (every cache drawn once), so the shot shows what the caches make of the edits; with a dump it runs right after the load (hidden window), then the dump. The result must equal `--apply-edits` on a copy of the map. Exit 1 if a command failed.

**`--paint-script <script>`.** Strokes of the draw mode ([painting.md](../painting.md) 14; the commands: the header comment of `DrawModeRunScript` in `src/drawmode.c`). With `--shot` it runs after 10 frames, after `--edit-script`, live (nothing written unless it says `save`); with `--apply-edits` after that script, in a hidden window (its `save` writes the PNGs and the map). Exit 1 if a command failed.

**`--runtime-paint`, `--runtime-paint-script <script>`.** Runtime paint ([painting.md](../painting.md) 19; the script runner is `src/runtimepaint.c`, [runtimepaint.md](runtimepaint.md)). `--runtime-paint` sets `MS_LoadOptions.runtimePaint` in the load options `main()` keeps, so every load of the run has it: the first load, `--reload-test`, the renderer restart of a setting that needs one. With it `--dump-scene` loads on the GPU (no peek-only shortcut) and prints, after the dump file's line, the `runtime-paint: stats keys N ...` line (every surface that can take paint has a key). `--runtime-paint-script` implies it and is parsed before the window opens (a bad line exits 1 with `file:line: message`); it runs after 10 frames with `--shot` (every static cache drawn once), at the first measured frame with `--bench --headless`. Refused (exit 1, a message): without `--shot`, `--bench --headless` or a `--dump-*` flag; the script without `--shot` or `--bench --headless`; together with `--draw-mode`, `--draw-panel`, `--paint-script` or `--apply-edits` (runtime paint never reaches a saved atlas or the map); key B while it is on (the HUD says so). Without the flags nothing changes. The view-only build refuses all four runtime-paint flags.

## Designer debug flags

For testing without a visible window.

| Flag | Meaning |
|---|---|
| `--pick` | with `--shot`: print what the crosshair (screen centre) hits on the shot frame: box or model index, group, map line + its text, point, normal, distance (models: file, position, rotation, scale, origin, bounds); then a `pick: surface` line: the material it is drawn with, the box face or the model's slot, mesh and triangle, the position on the face / texture coordinate, the sampled `uv` and barycentric coordinates ([painting.md](../painting.md) §6) |
| `--pick-at x y` | with `--shot`: the same for the ray through pixel (x, y) of the shot (top-left origin, as `--region` and `view.png`), e.g. the edges of a gap; repeatable, each printed after a `pick-at x y` line |
| `--select [<file>:]<line>` | select every box / model made by this line of the main map file, or of a part it imports (`parts/lake.map:41`; repeatable) |
| `--region x y w h` | attach a screen region (pixels of the shot, top-left origin), as if dragged out in snip mode (repeatable); with `--shot-hud` the shot shows the snip-mode drawing, with `--submit` the bundle gets the regions |
| `--volume x0 y0 z0 x1 y1 z1 [snip]` | attach a volume: an axis-aligned box between two opposite corners in map coordinates, as if made in volume mode (repeatable); `snip`: a 3D snip (X in volume mode); `--shot-hud` draws it, `--submit` puts it into the bundle (`volumes[]`, and for a snip `snip-<n>-<side>.png`, `RenderSnips`) |
| `--sketch <free\|line\|arrow\|circle> <colour 1-4> x0 y0 …` | attach a pen stroke (pixels of the shot), as if drawn with the pen in snip mode (repeatable; snip mode starts as for `--region`); the x y pairs run to the next `--` word. `DesignerAddSketch`: a line / arrow keeps the first and last point, a circle is centre then rim (made 64 rim points), a free stroke is closed when it ends within 16 px of its start. `--shot-hud` draws it, `--submit` puts it into the bundle (`sketch.png`, `sketches[]`) |
| `--work-plane <y>` | the work plane's height (docs/editor-tools.md §1.2) for the run: `designer.workPlaneY` with `workPlaneSet` and `workPlaneFixed` (leaving volume mode keeps it); an `--input-script` volume or barrier click on the sky, or with `down ALT`, lands on it |
| `--submit "text"` | with `--shot`: run the real submit path (see below) |
| `--type "text"` | open the prompt box with this text (cursor at the end) |
| `--shot-hud` | with `--shot`: draw the HUD, crosshair, selection overlay, regions, volumes and prompt box into the shot (to look at the UI; plain shots never contain it) |
| `--edit-mode` | with `--shot --shot-hud`: open the edit mode (M), to see its HUD |
| `--edit-id <digits>` | with `--edit-mode` and `--select`: open its id panel (CTRL+I) for the selection with these digits typed (`""` for an empty field), to see it |
| `--edit-modal "<g\|r\|s> [x\|y\|z\|X\|Y\|Z] [typed] [commit\|cancel]"` | with `--shot` and `--select`: drive the transform modal (see below) |
| `--input-script <file>` | with `--shot`: the run's keyboard and mouse come from this script (see below) |
| `--model-picker [filter]` | with `--shot`: open the edit mode and its model picker (see below) |
| `--model-picker-key <enter\|close>` | with `--model-picker`: once the thumbnails are rendered, press ENTER or ESC (see below) |
| `--submit-file <path>` | `--submit` with the text from a file (see below) |
| `--submit-wait <s>` | with `--submit`: keep polling the request (state, `result.md`, terminal process) for `<s>` seconds before exiting; state changes are logged |
| `--close-submitted` | with `--submit`: then close the submitted request like CTRL+K n (twice if it is still running; coordinator mode: cancels it) and wait up to 10 s for its terminal process to go; prints `close [n]: ...` and `close: terminal process gone after X s` |
| `--classify "text"` | run the launcher's model choice for this prompt and print it, then exit without opening a window (see below) |

In `--submit`, `--type` and `--classify` text, a literal `\n` becomes a new line.

**`--submit "text"`.** After saving the shot, runs the real submit path: render view + view-marked offscreen, `LauncherSubmit` with the centre pick, the `--select` objects, the `--region` regions, the `--sketch` strokes (and `sketch.png`, rendered on a transparent frame) and the `--volume` volumes, and print the launcher's message. This writes a real bundle into `requests/` and queues it (and may start a real coordinator: terminal + Claude Code). For tests, set `MONOLITH_REQUESTS_DIR` to a scratch folder and `MONOLITH_TERMINAL` to a stub script that only logs its arguments (`build/tools/stub-terminal`; `build/tools/test-coordinator` runs the queue end to end with a stub coordinator). It is refused (nothing written) while `--edit-script` left unsaved edits, as ENTER is.

**`--submit-file <path>`** (the chat session's submit, [request-queue.md](../request-queue.md) §5c). `ReadSubmitFile` reads the text once, right after the arguments are parsed and before any window opens: at most 64 KiB, valid UTF-8 (`ValidUtf8`), no NUL byte, not only blanks; a refusal prints `submit: failed: <path>: <why>` on stdout and exits 1, as does `--submit` together with it. The text is kept as is (no `\n` unescaping) in `submitFileText` until the submit block takes it. The block calls `LauncherSetFromChat(true)` (the bundle's marker lines, and the coordinator's terminal may open from an agent's shell) and runs the same path as `--submit`. Without `--submit-wait` or `--close-submitted` it then waits while `LauncherClassifying()` (a submitted request still being classified), printing `submit: classified: …` from `LauncherEventNote`, and exits as soon as the bundle is queued; the classifier's own limit (`MONOLITH_CLASSIFIER_TIMEOUT`) normally ends it, a cap of 180 s behind that says `submit: classified: failed: no answer after 180 s`. An override tier (`@fast`) or no classifier leaves nothing to wait for. With `--submit-wait` the full wait runs, as for `--submit`.

**`--edit-modal`.** After 10 frames, opens the edit mode and the transform modal (G / ALT+R / S) on the selection with that lock (capitals: plane locks; doubled, e.g. `xx`: local axes) and typed value, as with `--shot-hud`, to see its HUD. `commit` / `cancel` end it after 20 frames (one edit, as LMB; or everything back, as RMB). Exit 1 if it can't open or the commit is refused (or writes nothing: a value that changes nothing). Other forms:

| Form | Meaning |
|---|---|
| `ring <x\|y\|z\|xx\|yy\|zz\|view> <deg>` | a gizmo ring drag of that many degrees (doubled: local axes) |
| `ball <dx> <dy>` | a trackball drag of that many px |
| `ctrl` (optional, after `ring` / `ball`) | CTRL held |
| `step <deg>` | the angle snap |
| `type <v>` | a typed value |
| `r90` / `r-90` | R / SHIFT+R |
| `reset` | ALT+SHIFT+R |
| `rot <y> <p> <r>` | the rotation set |
| `gizmo [hover <x\|y\|z\|view\|ball>]` | only draw the gizmo, that part hovered |

`r90`, `r-90`, `reset` and `rot` are applied at once (nothing with `cancel`).

**`--input-script <file>`.** With `--shot`, the run's keyboard and mouse come from this script from frame 10 on, through the same code paths as in the window (`src/input.c`: every module reads input through it; cursor show / hide / warp behave as raylib's GLFW platform). One step per line: `wait n`, `at x y`, `move dx dy [n]`, `press <key>`, `down <key>`, `up <key>`, `click left|right` (format: [input.md](input.md#the-script)). The interactive input handling runs as in the window (edit mode clicks, G / ALT+R / S with the mouse, CTRL+S); the shot is taken 10 frames after the last step. Exit 1 on a bad line.

**`--model-picker [filter]`.** With `--shot`, opens the edit mode and its model picker (I) with this filter typed (an optional value: the next argument unless it starts with `--`); `--shot-hud` draws it. The thumbnails render a few per frame, timed so that the last ones render in the shot's own frame (before its scene draw; from the first frame with `--reload-test` or `--settings-change`, so the reload or the renderer restart frees them and they render again); the shot waits until every listed row has one. Without `--shot-hud` the shot must equal a plain one (a thumbnail render changes nothing).

**`--model-picker-key <enter|close>`.** Once the thumbnails are rendered, presses ENTER (place the selected model at the crosshair's point, as at the cursor; the shot follows 20 frames later, so it must equal `--apply-edits` of the `add` the log prints) or ESC (closed; the shot is that frame). Exit 1 if ENTER is refused.

**`--classify "text"`.** Runs the launcher's model choice for this prompt and prints it (tier, model, classifier, classifier model, `program` only with another AI program than `claude`, `classifier account` only with `MONOLITH_CLAUDE_FALLBACK`, reason, seconds, source), then exits without opening a window: the overrides, else the AI classifier (one run of the AI program, for `claude` `claude -p` on Fable, Opus as fallback; `launcher.c` "Model choice", `classifier.c`, [classifier.md](classifier.md)), run to its end. Context: the loaded map (its objects, `MAP.md`), the `--select` lines, the `--region`, `--sketch` and `--volume` counts and a crosshair hit.

## Environment

Read by `launcher.c` ([launcher.md](launcher.md)), except the driver variables at the end; `MONOLITH_ALLOW_WINDOW` is also read by `src/main.c`.

| Variable | Meaning |
|---|---|
| `MONOLITH_AI` | the AI program: `claude` (default), `opencode`, `codex` ([ai-programs.md](../ai-programs.md), [aiprogram.md](aiprogram.md)). Another value starts nothing: a note at the start and at each request lists the names. The `MONOLITH_CLAUDE*` variables below apply to `claude` only |
| `MONOLITH_AI_PROGRAM` | the program file for `opencode` / `codex` (default: `PATH` as `opencode`, then `opencode2` (OpenCode only), then `~/.opencode/bin/opencode` or `~/.local/bin/codex`; a file that doesn't run `--version` is skipped, and if none works the message names what was tried) |
| `MONOLITH_LAUNCH` | `coordinator` (default: one coordinator session takes every request from a queue, [request-queue.md](../request-queue.md)) or `per-request` (a new terminal with its own AI session per request, as before) |
| `MONOLITH_COORDINATOR_MODEL` | the coordinator's model (`claude` only, default sonnet) |
| `MONOLITH_CLAUDE_FALLBACK` / `MONOLITH_CLAUDE_ENV` / `MONOLITH_LIMIT_RETRY` | the usage-limit fallback accounts, the main account's assignments, the seconds an unknown reset counts ([command-line.md](../command-line.md), [request-queue.md](../request-queue.md) "Usage limit") |
| `MONOLITH_TERMINAL` | terminal to open for the AI program: program name or path + optional args, e.g. `"kitty --single-instance"` |
| `TERMINAL` | used if `MONOLITH_TERMINAL` is unset; else the first of alacritty, kitty, foot, wezterm, xterm in `PATH`. In an AI agent's shell (`CLAUDECODE` / `AI_AGENT`) no terminal opens unless `MONOLITH_TERMINAL` is set (a stub) or `MONOLITH_ALLOW_WINDOW`: the request stays queued |
| `MONOLITH_CLAUDE_ARGS` | extra Claude Code flags, split on whitespace (default none), after `--allow-dangerously-skip-permissions --dangerously-skip-permissions --model <name>`, on the coordinator's (per-request: the request's) command line; a `--model` in them replaces the chosen model (both the coordinator's and the one recorded for each request) |
| `MONOLITH_TMP` | the scratch folder for temporary files (default `~/tmp-work`, made with mode 0700; an error when it can't be made, never a fallback to `/tmp`; `src/scratch.h`) |
| `MONOLITH_MODEL` | one model for every request (an override: no classifier runs) |
| `MONOLITH_MODEL_FAST` / `_DEFAULT` / `_HEAVY` | model of each tier, in the AI program's own names (`claude`: default haiku / sonnet / opus; the others: none passed, the program's own model). Without an override the AI classifier picks the tier per request (one run of the AI program, [request-queue.md](../request-queue.md) "Models"); a leading `@fast` / `@default` / `@heavy` (or `@haiku` / `@sonnet` / `@opus`) in the prompt picks it instead and is stripped from the bundle's prompt. A leading `@after`, before or after the tier word, is stripped too and writes `"afterOlder": true` into `request.json` ([request-queue.md §4b](../request-queue.md#4b-requests-on-one-map-in-parallel-work-copies-and-landing)); a prompt of these words alone is sent as typed |
| `MONOLITH_CLASSIFIER` | the classifier's program file (default: the AI program), or `off` (every request without an override runs on the default tier). In an AI agent's shell it is off unless this names a program (tests: `build/tools/stub-classifier`) |
| `MONOLITH_CLASSIFIER_MODEL` / `_FALLBACK` | its model and the fallback when that one is overloaded or not available (`claude`: default fable / opus; the others: the fast tier's model, no fallback) |
| `MONOLITH_CLASSIFIER_TIMEOUT` | seconds before the classifier is stopped (default 30); its failure or timeout gives the default tier |
| `MONOLITH_CLAUDE_SAFE=1` | drop those two permission flags (also dropped when the working folder has no `CLAUDE.md` or no `AGENTS.md`) |
| `MONOLITH_ALLOW_WINDOW=1` | open the editor window even in an AI agent's shell (`CLAUDECODE` or `AI_AGENT` set), where it otherwise refuses every mode that would show it |
| `MONOLITH_WORKSPACE` | i3/sway workspace for the terminal (default 10, empty = don't move) |
| `MONOLITH_CLOSE_ON_EXIT` | coordinator mode: unless `0`, the coordinator's terminal closes when the editor quits and no bundle in `requests/` is queued, claimed, question or approval (whichever run started it). Per-request mode: `1` (non-empty, not `0`) closes the finished requests' terminals |
| `MONOLITH_CLAUDE` | the claude program to run (tests: `build/tools/stub-coordinator`) |
| `MONOLITH_REQUESTS_DIR` | requests folder instead of `<repo>/requests` (tests only: bundles, queue and coordinator lock in a scratch folder) |
| `MONOLITH_CLOSE_METHOD` | `wm` / `signal`: close terminals only through i3/sway or only by signals (tests; default both, WM first) |
| `__GL_SYNC_TO_VBLANK=0` (NVIDIA) / `vblank_mode=0` (Mesa) | driver vsync off, for `--bench` |
