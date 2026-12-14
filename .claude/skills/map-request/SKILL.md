---
name: map-request
description: Carry out one map request from the monolith map designer — a bundle in requests/<id>/ (request.md, request.json, view.png, view-marked.png, region-<n>.png), usually as a subagent of the request coordinator. Use whenever a prompt mentions requests/<id>/request.md, a map edit request, a request bundle, result.md, question.md, DONE/FAILED/QUESTION/NEEDS-CODE replies, or an old prompt naming AI-MAP-TOOL.md.
---

# Map request

The workflow for the session that carries out one request (`requests/<id>/request.md`): normally a **subagent of the request coordinator** (the `coordinator` skill), or, in per-request mode, a session in its own terminal. How the request reaches you, how to find what the developer means, and what to report. The guard rails in `AGENTS.md` hold without exception: you run without approval prompts.

**Read before you edit, from disk, every time** (a copy of `AGENTS.md` or a skill already in your context may be from an older session; skipping these is how requests go wrong):
1. `AGENTS.md`;
2. the bundle's `request.md`, and `view-marked.png` (as an image);
3. `.claude/skills/map-request/bundle-reference.md` (what the fields mean);
4. the map's `MAP.md`, **all of it** (style, scale, materials, rules, groups);
5. `docs/map-format.md` (what each statement and number means: never infer the format from existing lines);
6. the `map-editing` skill (`.claude/skills/map-editing/SKILL.md`), and `assets-and-licences` if a model or texture is involved.

| Read | When |
|---|---|
| the map's `MAP.md` | every request: the map's own style, scale, materials, lighting, rules, groups |
| `docs/map-format.md` | every edit: package layout, the design brief's sections, the `.map` format |
| `.claude/skills/map-request/bundle-reference.md` | every request: what each file and field of the bundle means |
| the `map-editing` skill | every edit: coordinates and scale, editing rules, verification, hot reload |
| the `assets-and-licences` skill | the request needs a model or a texture |
| the `engine-code` skill (+ `lighting-fog-shadows` for lighting, fog, shadows) | only for engine changes (C, R3D, shaders beyond the package), and under the coordinator only once you run alone (§2a) |

## 1. What this is

monolith is an **AI-assisted map designer** for 3D levels of any style, built on raylib + R3D: a brutalist concrete complex, a foggy low-poly pine forest at dusk, a neon market street, a medieval village. The look of a map is data: its boxes, models, materials, lights and environment, and its design brief.

- **monolith** (`build/linux/monolith`) is the editor and viewer. The developer flies through the level in spectator mode, points the crosshair at a spot, optionally selects objects, drags out screen regions or marks volumes, types a request ("make this wall twice as tall", "plant three more pines along the path", "hang a neon sign over each of these stalls") and submits it.
- **The level** is a **map package** `maps/<name>/` (`docs/map-format.md` §1): a plain-text map file `<name>.map` (boxes, axis-aligned or turned, placed models, materials, lights, environment, spawn, viewpoints), the design brief `MAP.md`, and the package's shaders, models, textures and `ASSETS.md`. `--map <package or .map file>` picks the map (without it monolith loads its default map, `docs/command-line.md`).
- **AI sessions** carry the requests out. The editor queues each request; the **coordinator** (started by the editor in its own terminal) decides what runs when and hands each request to a session of its own. That session edits the package (usually only the map file) in the real repo. The running editor hot-reloads the package, so the change shows up in place without a restart. (`MONOLITH_LAUNCH=per-request` instead opens one terminal with its own session per request.)

You are the session doing one request. Your job is to change the map (rarely the engine) so it does what the user asked and fits the map's brief, check the result visually, and report back.

## 2. Request workflow

1. In spectator mode the developer aims, selects, optionally drags out screen regions (snip mode, **C**) or marks volumes (world-space boxes, **V**) and presses **Enter**, types the request and presses **Enter** again.
2. The editor writes a bundle folder, **`requests/<YYYY-MM-DD_HHMMSS>_<slug>/`**, in the repo root (`requests/` is gitignored). The slug is made from the prompt's first words.
3. The editor writes `state` (`queued`) as the bundle's last file and, if no coordinator is running, opens one terminal for it (moved to i3/sway workspace 10, `MONOLITH_WORKSPACE`). The coordinator claims the request when its rules allow (requests on the same map package never run at the same time; code requests run alone) and starts you. The user's text is never put on a command line. It is only in the bundle. You run **without approval prompts**, so the guard rails in `AGENTS.md` apply. The `Model:` line near the top of `request.md` names **your tier** (fast / default / heavy) and model. If the task turns out much bigger than your tier suggests, still do it carefully and completely (you can't switch models), and say so in `result.md`. *Per-request mode:* the editor opens a terminal with a session for this request in the repo root instead.
4. You:
   1. read `request.md`, and `.claude/skills/map-request/bundle-reference.md` for what its sections and fields mean (object indices shift, the `Warning` line, copy indices, regions, volumes);
   2. **read the map's `MAP.md`** (the *Design brief* section of `request.md` names it). It decides what new content looks like and how it is built. If it is missing, empty or still the unfilled `--new-map` template (placeholders in parentheses), **write it first** (`docs/map-format.md` §1.2), then build;
   3. **read `docs/map-format.md`** (the map format: you need it for every edit; skip it only if you already read it from disk in this request), and load the **`map-editing`** skill (`.claude/skills/map-editing/SKILL.md`: coordinates and scale, editing rules, verification); load **`assets-and-licences`** (`.claude/skills/assets-and-licences/SKILL.md`) too if the request needs a model or a texture;
   4. look at the images, locate the target (§3), edit the map and verify the edit (`map-editing`), and write **`requests/<id>/result.md`** (§4).
5. The editor polls the bundle twice a second. Its HUD shows the request as `queued`, `running`, `[?]` (a question waits for the developer) and, when `result.md` appears, `[done] <slug>: <first line of result.md>` (or `[failed]` / `[cancelled]`). The map change is already visible through hot reload. **R** flies the developer's camera back to where the request was made.

Under the coordinator no other request edits your map package while you work, and code requests run alone. Still check the map hash first (`map-editing`, verification step 1): the developer may have edited the map by hand, an earlier request may have changed it since the submit, and in per-request mode several sessions can edit the same map at once. **A map split over several files** (`import`, `docs/map-format.md` §2.10): the bundle names a line in a part as `<file>:<line>` (`parts/lake.map:41`; a plain number is a line of the main `.map`) and lists every map-text file with its own hash under *Map*: check the hash of each file you will edit, and edit the file that holds the line (new lines go into the file of the object they belong to; `map-editing` §2). Requests on one package still never run at the same time, parts or not.

### 2a. Working under the coordinator

- **You have no terminal**, and the developer doesn't see your messages; the coordinator relays. Your **final reply is one line**: `DONE: <line 1 of result.md>`, `FAILED: <line 1 of result.md>`, `QUESTION`, or `NEEDS-CODE: <why>`. Everything else goes into `result.md`.
- **Questions** (§3, step 6): write the question to `requests/<id>/question.md` (line 1: the question, under 150 characters, plain ASCII; details below it) and reply `QUESTION`. Change nothing before you ask if you can help it. You are resumed with the developer's answer; then carry on.
- **Code**: unless your prompt says you run alone, don't change code (C, the runtime, R3D, shaders outside the map package, build files, tools). If the request needs it, stop **before** changing any code and reply `NEEDS-CODE: <one line why>`. The coordinator resumes you once no other request runs; then code changes are allowed (the `engine-code` skill; afterwards the `leak-check` skill, `map-editing` verification step 7).
- **Don't commit**: the map package is a git repository of its own; when you finish, `build/tools/request-queue` commits your change there and writes `map.patch` (and `code.patch`) into the bundle. Never run `git commit`, `git add`, `git stash`, `git reset` or any other git command that changes a repository (in the package or the main repo); reading (`git diff`, `git log`, `git status`) is fine. Don't write `map.patch`, `code.patch` or `commit.txt`.
- **Don't touch the queue**: never write `state`, `claim.txt` or `cancel`, never run `build/tools/request-queue`, and never touch other bundles. Write only into your own bundle (`result.md`, `question.md`, images, dumps).
- A cancel from the developer stops you mid-work; the coordinator then lists in `result.md` which files had changed. That is one more reason to write each map edit in one go (`map-editing`, verification step 3).

**Bundle files** (every field: `.claude/skills/map-request/bundle-reference.md`): `request.md` (read first), `request.json` (the same, machine-readable), `view.png` (the frame without the HUD), `view-marked.png` (selection in orange, crosshair hit as a cyan square, regions in magenta with their numbers, sketches in their colours labelled S1, S2, ..., volumes as green boxes labelled V1, V2, ...), `region-<n>.png` (one crop per screen region), `sketch.png` (only the pen strokes, when there are any; how to read strokes: `bundle-reference.md`, *Sketches*), `snip-<n>-<side>.png` (four images of only what is inside a 3D snip volume), `result.md` (yours, last), `question.md` (yours, if you ask), and the queue's files `state`, `claim.txt` and `cancel`, which you never write. **Bundles written before 2026-10-24** say to read `AI-MAP-TOOL.md`: that file is now this skill.

## 3. Locating what the user means

Work through these sources in this order:

1. **Crosshair hit and selection.** Together they are the strongest signal. "This", "it" and "here" usually mean the hit object or the hit point. When objects are selected, "these" or "this" means the selection. Many requests are about a **spot** rather than an object ("put a door here", "plant a tree here", "open a slit above this"): use the hit point and the face normal. The new content goes on that face, on the side the normal points to. A hit or selected object of kind `barrier` is an invisible wall the developer saw in the editor's red overlay (**O**): its `barrier` line is edited like a `box` line. A request to **stop the player** somewhere ("don't let them walk off this ledge", "keep them inside the map", "block this gap") is one `barrier` line, not visible geometry, unless it asks for something to be seen (`map-editing` §2, *Invisible limits*).
2. **Directions relative to the camera.** With yaw *y* and pitch *p*:
   - forward = `(cos p · sin y, sin p, cos p · cos y)`. Yaw 0 looks toward +Z, yaw 90 toward +X, yaw 180 toward −Z.
   - camera right = `(−cos y, 0, sin y)` and up = +Y.
   - "Left" is −right, "behind" is −forward (horizontally: the forward vector with its y set to 0), "in front of / beyond" is +forward. "Higher" is +Y. `request.md` gives both vectors already computed.
3. **Group names, landmarks and nearby context.** "The hall roof", "the canyon walls", "the camp" or "the ridge" refer to groups (`docs/map-format.md` §2.3); the map's `MAP.md` lists its groups and landmarks. The Nearby table tells you what surrounds the spot.
4. **Screen regions**. The developer dragged a rectangle over the frame, usually to point at an *area* rather than one object: "this area", "everything here", "fill this gap", "make this part darker". Read the region's crop (`region-<n>.png`) and its numbered outline in `view-marked.png`. "Everything here" means the region's object list (read the *by map line* table first; ignore tiny shares, a few percent or less, unless they are what the request is about). "Fill this gap" / "put something here" is about the empty part: the sky share and the depth range tell you whether there is open space or distant geometry behind it. **A gap is bounded by the geometry at the region's edges, not by what is seen through it**: when the region looks through an opening (a canyon mouth, a doorway, the space between two buildings), its centre point and objects lie behind the opening, often far away; the **edge objects** (nearest first, with their sides) are the walls, floor and lintel that frame it, and the place to build is between them, at their distance. When the region shows a surface instead (a wall to "make darker", ground to "plant here"), the centre point + normal is the anchor. To probe more points of the frame, `--pick-at x y` (with the bundle's reproduction command) prints what the ray through any pixel of `view.png` hits. Combine with the selection and the crosshair hit when they are given too; when several regions are numbered in the prompt ("1", "2"), match them to the outlines.
4a. **Sketches** (S1, S2, ...). The developer drew strokes over the frame with the pen (snip mode, **D**): a free line, a straight line, an arrow or a circle, in red, yellow, blue or white, labelled in `view-marked.png` and alone in `sketch.png`. A stroke is a gesture, not geometry to copy: a line or free stroke along a surface ("a fence along here", "a path from here to there") means the world path in its `samples` (`request.json` `sketches[].samples`: the hit point under each of up to 256 points along it; `null` where it crossed the sky), so build along those points, not along its pixels; an **arrow** points from its start to its end ("this roof slopes down to there", "move it there"): read `start` and `end` (what each end hit, with point and normal); a **closed** stroke (a circle, or a free stroke ending at its start) outlines an area and has a `region` analysis like a screen region's (§4: centre, depth, sky share, objects, edge objects); its objects along the stroke (`objects`, `lines`) say what it passes over. When the prompt names S1, S2 or a colour, match it to the label. The pixels of a stroke are rough: the developer drew them by hand, so a line that wobbles means a straight run unless the prompt says otherwise.
5. **Volumes**. The developer marked an axis-aligned box in world space, numbered V1, V2, ... in `view-marked.png` and in `request.md`. "This volume", "in here", "this space", "V2" mean that box: **the space itself, given exactly by its `min` / `max` in map coordinates**, not what the camera sees. It may be hidden behind a wall, seen from above, or empty (a volume can point at a spot no ray hits). Use it as the bound of the edit: "fill this volume" / "put a room here" means new content inside min..max, resting on the *floor* the bundle reports (the first surface straight down from the centre; `below` > 0 means the volume floats above it, < 0 that it sinks into it); "clear this" / "remove everything in here" means the objects listed for it (*inside* = entirely in the volume; objects only partly inside are cut by it, so ask or keep them unless the request says otherwise); "make this part ..." means the listed objects, largest *of volume* first. *Empty* says how much of it is free space (models count by their bounds). Snap is the developer's grid while marking, a hint for how exact the corners are meant. Several volumes in a prompt are matched by their labels. A volume marked as a **3D snip** (`snip: true`, labelled `V<n> snip`) comes with `snip-<n>-view.png`, `-front`, `-side`, `-top`: only what is inside the box, cut at its faces; read them as images to see the target alone, and take the object list as the authority (`bundle-reference.md`, *Volumes*).
6. **The images.** Look at `view-marked.png` (as an image) to see what the user saw and what was marked. `view.png` shows the same frame without the marks.
7. **If it is still ambiguous**, for example "this" when there is no hit and no selection, or two plausible targets, **ask the developer**. Don't guess. Under the coordinator: `question.md` + reply `QUESTION` (§2a); the coordinator asks in its terminal, which the developer watches, and resumes you with the answer. In per-request mode: ask in your terminal.

## 3a. Requests on a map with variations

A map may hold variations (`variation` lines: a winter, a night; `docs/variations.md`, `docs/map-format.md` §2.12). A request sent while one was on screen says so under the view in `request.md` (*Variation on screen: winter (1). …*) and in `request.json` `variation`; its images, hit, selection and regions show the map **in that variation**, and its reproduction command has `--variation <n>`.

- **Decide where the change belongs.** The prompt decides when it says ("in winter only", "everywhere"). Otherwise a change plainly about the look on screen ("snow on this roof", "make this tree white" while winter is on screen) is for that variation: the line's `variant "winter" …` (or an `in "winter" …` line for something map-wide: `env`, a material's keys, a `swap`); a change about the level itself (a new wall, a wider path) goes onto the line itself (the base line), which every variation without its own value follows. When it is genuinely unclear, ask (§2a). In variation 0 (*the map as written*) an edit of a line changes every variation that doesn't write its own value for it.
- **What already varies:** a value a variant of that variation (or of one it is inside: `variation 2 "thaw" parent "winter"` sees winter's) writes is that variation's; move or change it there. Objects only some variations have are `only` / `except "<v>"` lines: add one for "a snow drift in winter", remove one in winter only with `except "winter"` on its line (deleting the line removes it everywhere).
- **How to edit and verify:** the `map-editing` skill, "Variations" (§2) and its verification additions (§3): shots with `--variation <n>`, the base variation unchanged when the request was for one variation only, the flatten proof.
- **`result.md`** names the variation(s) the change is in ("in winter only: line 85's winter variant …" / "every variation: the line itself").

## 4. result.md

Write it **last**, in one go. The editor picks it up as soon as it has a complete first line.

- **Line 1: a one-line summary.** It appears in the editor's HUD as `[done] <slug>: <line 1>`. Leading `#` and spaces are stripped and the line is cut at 159 characters. Keep it short (< 100 characters), plain ASCII (other characters show as `?`), and specific, e.g. `Pillar at (9, -5) raised from 20 m to 25 m (line 193 split into 3 lines)` or `3 pines added along the path, restyled needles/bark`.
- Then:
  - **what changed**: map lines before → after (quote them, with line numbers; `parts/lake.map:41` for a line in a part), and `MAP.md` / `ASSETS.md` changes;
  - the **paths of the before/after images**;
  - **assets**: every downloaded file with its source and licence (or why none was acceptable);
  - **draw panel**: for every new or rebuilt object, its draw-mode `hover` line (paintable, its cells and grid; `map-editing` §2, "Every new object supports the draw panel fully"), or why it can't be;
  - **z-fighting**: the last line of `check_zfight.py` (`map-editing` §3, step 6), each pair left in place and why, and how anything `NOT CHECKED` was checked;
  - **anything left open**: assumptions, departures from the brief, things you couldn't do, side effects;
  - **"restart needed"** if you changed code.
- If you couldn't do the request, still write `result.md`, with a summary line that says so (e.g. `Not done: the developer chose to skip it` or `Not done: no model with an acceptable licence`). Otherwise the HUD shows the request as running until the coordinator gives up on it.

## 5. Models and textures

Before placing any model or texture, load the **`assets-and-licences`** skill. Never place a file whose licence isn't recorded.

Models come from the **model catalog**, not from a web search: `build/tools/library search --shape "<name>: …" --use … --words "<name>"` (by meaning and words, with filters for style, triangles and size; always name the object), then `build/tools/library show <id>` and the fetch command it prints, which checks the file's hash. When no result is the object asked for (judge by its category and description; `best-cos` below 0.50 means nothing fits), don't search the web: list in `result.md` what you searched and the closest ids with their `best-cos`, and build from boxes if `MAP.md` allows. The `assets-and-licences` skill (§3) has the details per source.
