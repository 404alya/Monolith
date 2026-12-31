# Glossary

Short version for people: [docs-simple/glossary.md](../docs-simple/glossary.md).

Terms used across these pages, in alphabetical order.

**AI program:** the command-line coding agent that does the work and talks to the model: Claude Code, OpenCode or Codex (`MONOLITH_AI`, [ai-programs.md](ai-programs.md)).

**AO volume, baked AO** (`--ao baked`): ambient occlusion computed once per map load into a 3D texture around the boxes, instead of per frame (SSAO / SSIL). Cheaper and stable when the camera turns; a quality trade-off used by the high and medium presets.

**Sky light, sky-visibility volume** (`env skyLight.*`): a volume of how much sky each spot of the map sees (directly or over one bounce), baked from the boxes when the map loads and after every box edit; the ambient light is dimmed by it, so closed rooms and deep corridors are dark while the street keeps its light. A map setting, off unless the map turns it on (R3D patch 52).

**Barrier:** an invisible wall, a `barrier x0 y0 z0 x1 y1 z1 [rot y p r]` line: it stops the player exactly like a box of that shape but is never drawn, casts no shadow and changes nothing in the look. Spectator mode shows the barriers as a red overlay (**O**); **H** in edit mode places one ([map-format.md](map-format.md) §2.1, [user-guide.md](user-guide.md#barriers-h-o)). The opposite of a `collide off` material (drawn, but not blocking).

**Brief, design brief:** a map's `MAP.md`: its style, scale, materials, lighting, rules for new content and named groups. Every request on the map is carried out in its style ([map-format.md](map-format.md) §1.2).

**Bundle:** the folder the editor writes for one request, `requests/<date>_<slug>/`: the prompt, screenshots, the camera, what the crosshair hit, the selection, the regions and the volumes, and later the result.

**Cascade, shadow cascade:** one of the shells the sun's shadow is split into around the eye (`env shadow.cascades`, 1..4, default 4). Each shell has its own shadow map tile pair, so the near shells are sharper and the far one softer; outside the blend band a pixel reads one cascade, chosen by its distance from the eye; in the last 15 % of a cascade it mixes that cascade with the next (8 shadow fetches in all; the fog march has no band). With `shadow.cascades 1` there is one cascade, the old single-map look.

**Catalog, model catalog** (`library/library.db`): a SQLite database in the repo with one row per model from Poly Haven, Kenney, Polyfork and Poly Pizza: its links, licence, file hash, measured facts and three short descriptions (shape, style, use) with their embeddings. Request sessions search it with `build/tools/library search` instead of searching the web; the model files stay at their sources until a map uses one ([model-library.md](model-library.md)).

**Classifier, AI classifier:** a small one-shot Claude run (`claude -p` on Fable, Opus as fallback, no tools) the editor starts for each request without an override, before it queues the bundle: it reads the request and its context and picks the tier ([request-queue.md](request-queue.md) "Models"). Not the coordinator and not one of its subagents.

**Compiled map** (`<name>.mapb`): a map's text compiled by `monolith --compile` (and by `--export`) into fixed-size binary records. Games and the game-style examples load it; their runtime has no text parser. The `.map` text stays the source: edit it and compile again ([compiled-map.md](compiled-map.md)).

**Chat session:** the developer's own interactive AI session, opened with `/map-chat` in the repo root (the `map-chat` skill). It turns a conversation about a map into requests (`monolith --shot … --submit-file`), follows them (`request-queue watch`, `list`), shows the results and passes on the developer's answers, yes or no to a code change, cancels and pauses through the queue. It never edits a map itself ([request-queue.md](request-queue.md) §5c).

**Coordinator:** the one Claude Code session the editor opens in its own terminal. It takes requests from the queue and hands each to a subagent ([request-queue.md](request-queue.md)).

**Draw mode:** key B in spectator mode: paint on boxes and models with a brush, the colour picker and the draw panel. The first stroke on a face or model part gives it a rectangle in its material's paint atlas; strokes are undoable with the edits and saved with Ctrl+S ([painting.md](painting.md), [user-guide.md](user-guide.md)).

**Edit mode, manual edit:** key M in spectator mode: move, turn, remove, duplicate or add the selected objects yourself. Each edit is a minimal text edit to the map file (with undo / redo); no request is made ([user-guide.md](user-guide.md)).

**Entity, entity id:** every box, model instance, light, barrier, shape, fog bank and probe of a loaded map, with its data (transform, source line, model file) attached as components. Its id stays the same across reloads: the line's `id n` (or a key from the line's text) plus the object's index within the line ([map-format.md](map-format.md) §2.9).

**Face groups** (`uv_faces`): which of a box's six faces share texture space. Faces with the same number share one cell of the material's texture; without the key every face shows the whole texture ([map-format.md](map-format.md)). In draw mode the faces of one `paint` entry share one rectangle of the paint atlas (the draw panel's Faces section; [painting.md](painting.md)).

**Fog bank:** one soft patch of mist with a place and a shape, a `fogbank x y z sx sy sz density d` line, lit by the sun and the sky, with clear air around it ([fog-banks.md](fog-banks.md)). Distance fog and volumetric fog fill the whole view instead.

**Fog cache** (`--fog-cache`): the volumetric fog's sun visibility baked once per load into a 3D texture, so the fog doesn't sample the shadow map every frame. A quality trade-off used by the high, medium and low presets.

**Flashlight** (**L**, `--flashlight`): the editor's small spot light from the camera, with its own shadow, for looking around dark places. A viewing aid like night vision: never part of the map, the settings, a request or an export ([code/vision.md](code/vision.md)).

**Frame reuse:** when the camera and everything else that affects the image stand still, the editor shows the last rendered frame again instead of rendering a new one.

**Group:** a named set of boxes, models, lights and barriers in a map (`group "clearing: camp"`). Requests and the HUD refer to things by group; Ctrl+click selects one.

**Group id:** a stable number for a group, written on its `group` line (`id 40 group "door: east"`): game code finds the group by it (`MS_FindGroupById`), so a rename never breaks the game. Group ids and line ids share one number space, so an id names exactly one line or group ([map-format.md](map-format.md) §2.3).

**Group (in the editor):** the group tools (the groups panel, **F6**, the `group-*` edit-script commands, whole-group **R** / **Ctrl+D**) take a group by its **name**: every `group "<name>"` statement with that name, in any file of the map, is one group. An **area** is the part of a name before `": "` (`"plain: house"` is in area `plain`) ([user-guide.md](user-guide.md), [editor-tools.md](editor-tools.md) §3).

**Hot reload:** the editor watches the map package's files and reloads the map when one changes, keeping the old version loaded while a new one has errors.

**IBL, ambient map:** image-based lighting: the soft light from the sky that reaches every surface, computed from a (procedural) sky image.

**Import, part:** a map's text can be split over several files: the main `<name>.map` names the others with `import "parts/<name>.map"`, and each is read in place of its import line. An imported file is a *part*; it starts with its own `monolith N` line, with no `use` and no `group`, and may not hold `env`, `spawn` or `viewpoint` lines. Edits land in the file that holds the line, and the compiled map is still one `<name>.mapb`. Only the AI splits a map, with the edit script's `move-to-file` ([map-format.md](map-format.md) §2.10)

**Landing:** moving a finished request's change (or a finished part of a long one) from its work copy into the real map package, merged with what landed meanwhile, as one commit, and only when the merged map loads ([request-queue.md](request-queue.md) §4b).

**Merge agent:** a subagent that merges a request with those that landed meanwhile when git can't, or when the merged map doesn't load. It never chooses between requests that contradict each other: it asks.

**Organize request:** a bundle the request queue makes by itself, not the developer. When a request on a map package finishes and one of the package's map-text files has more than 1 500 lines (for the main file: more than its `main-cap` allows), the queue asks a subagent to split the map into parts by area, or one group over several files (`move-to-file`), and to prove that nothing changed. `MONOLITH_ORGANIZE_LINES` sets the limit (`0` turns it off), and a `.organize-off` file in the package opts it out ([request-queue.md](request-queue.md) §5a).

**`main-cap`:** a line the developer writes in a map's main file that multiplies that file's line limit (`main-cap 2`: 3 000 lines instead of 1 500). Imported files keep 1 500 ([map-format.md](map-format.md) §2.10).

**Map package:** a folder `maps/<name>/` with the `.map` file, `MAP.md`, `ASSETS.md` and the map's shaders, models and textures. Paths inside it are relative, so it can be copied or exported as a whole.

**Movable object, movable line, movable unit:** objects game code moves and turns at run time about their pivot (`MS_SetMovablePose`, `MS_SetGroupPose`): each copy of a line marked `movable`, and any group once a game turns it. They stay out of the merged box meshes and the static caches and cast their shadows dynamically ([movable-objects.md](movable-objects.md)).

**Night vision** (**Shift+L**, `--night-vision`): the editor's green, monochrome view that amplifies the light there is and gives unlit surfaces a faint fill, so a dark place shows its shapes; an R3D screen shader. A viewing aid like the flashlight: never part of the map ([code/vision.md](code/vision.md)).

**Note:** a `note "text" x y z` line: text for whoever edits the map at a point in the world, drawn only by the editor (**U** shows or hides them; **Shift+U** in edit mode adds or retexts one). No object and never part of a game: the compiled map and an export's program hold no notes ([map-format.md](map-format.md) §2.11, [user-guide.md](user-guide.md#notes-u-shiftu)).

**Paint atlas:** the image a material's paint lives in (`textures/paint/<material>.png`; a model part's own material: `textures/paint/<file>_s<N>.png`): each painted box face or model part has a rectangle there, named by a `paint` line of the map; drawn over the material by its paint stage ([painting.md](painting.md)).

**MR3D:** monolith's own version of R3D (https://github.com/404alya/MR3D, the git submodule `submodules/mr3d`).

**Patch N, R3D patch N:** what older notes call a change of ours to R3D, from when they were numbered. Each is a commit of MR3D now: [the table](../.claude/skills/project-history/r3d-patch-numbers.md). Features marked so don't work with upstream R3D.

**Pivot:** the point an object or a group turns about, written in the map as a world point (`pivot x y z`) or a point of the object's own box (`pivot edge -x -z`: a door's hinge edge, which follows the door when it is resized, moved or turned); without one, the object's centre (a model: its position) or the group's bounds centre ([map-format.md](map-format.md) §2.2).

**R3D:** the renderer monolith uses, a deferred PBR renderer on top of raylib; monolith builds with its own version, MR3D.

**R3D pitfall N:** a numbered R3D behaviour found by debugging (fog in shadow turning black, clipped shadow casters, …), in `.claude/skills/lighting-fog-shadows/r3d-pitfalls.md`. Read it before changing lighting, fog or shadows.

**Reflection probe:** a picture of its surroundings in all directions, taken by the runtime from the eye point of a `probe x y z sx sy sz` line. Surfaces inside its box reflect it; screen-space reflections (SSR) add only what stands right at them, so a wet street keeps its signs when the camera looks down ([reflection-probes.md](reflection-probes.md)).

**Regions, snip mode:** rectangles dragged over the screen (key C in spectator mode) to point at an area rather than an object.

**Rotate gizmo:** in edit mode, the rings drawn at the selection's pivot (X red, Y green, Z blue, a white view ring, a grey trackball disc inside), as in Blender: drag one to turn the selection about that axis ([user-guide.md](user-guide.md)).

**RRF, reciprocal rank fusion:** how the catalog search merges its rankings (one per description vector, one by keywords): each model scores the sum of 1 / (60 + its rank) over the lists it appears in, so a model ranked well by several lists comes first ([model-library.md](model-library.md) §6).

**Shadow tiles:** the sun's shadow map rendered for fixed tiles of the world and then only sampled, instead of every frame. Each cascade (see **Cascade**) has its own tile pair around the eye; the tiles are drawn once per load, and moving far away draws a new one. Which tile is used depends only on the camera position, so turning never re-renders them (`--shadow-camera` switches back to R3D's per-view shadow map).

**Shape:** an untextured primitive, a `shape <kind> cx y0 cz sx sy sz [rot y p r]` line: a cube, sphere, cylinder, cone, capsule or plane drawn inside the box a `block` with the same numbers makes, with its material, colliding as that (turned) box. Its paint regions are its *parts* (a cylinder's `side`, `top`, `bottom`). Added in the editor from the model picker (**I**) ([map-format.md](map-format.md) §2.1, [editor-tools.md](editor-tools.md) §2).

**Sketch:** freehand lines, arrows and circles the developer draws over the frozen frame in snip mode (**C**, then **D** for the pen), numbered S1, S2, …; sent with the request as `sketch.png`, drawn into `view-marked.png`, and in `request.json` with the world points each stroke passes over ([user-guide.md](user-guide.md)).

**Skill:** a Claude Code instruction file in `.claude/skills/<name>/SKILL.md`. Claude loads the matching one for its task (map requests, engine code, benchmarking, …).

**3D snip:** a volume marked with **X** in volume mode: the request gets four images (view, front, side, top) of only what is inside it, every surface cut at the volume's faces, besides the object list every volume has ([editor-tools.md](editor-tools.md) §5).

**Spawn, viewpoint:** where the walking player starts (feet position), and the named camera positions you fly between with ← / → and that `--view n` and `--bench` use.

**SSAO, SSIL, SSGI, SSR:** screen-space ambient occlusion (contact shadows in corners), indirect lighting (light bouncing off nearby surfaces), global illumination and reflections. Computed per frame from what is on screen.

**Subagent:** a helper Claude Code agent the coordinator starts for one request. It edits its own work copy of the map, checks the result with screenshots and writes `result.md`.

**Task lists:** the repo's two lists of open bugs and future work, one entry per line, titles starting `bug:`, `task:` or `idea:`: the maintainer's `TODOs` (`build/tools/todo`) and the AI's `.claude/TODOs` (`build/tools/ai-todo`), where Claude Code sessions note what they found or deferred ([CONTRIBUTING.md](../CONTRIBUTING.md#bugs-and-tasks)).

**Tier:** the size of Claude model a request gets (fast, default, heavy), chosen by the AI classifier; `@fast` / `@default` / `@heavy` at the start of a prompt overrides it.

**Turned box:** a `box` or `block` line with `rot yaw pitch roll`: the box turned about its own centre. It draws, collides and is picked as its turned shape; the runtime keeps its world AABB in `boxes[]` and the shape in `turnedBoxes` ([map-format.md](map-format.md) §2).

**Variation:** another look of the same map (a winter version, night), declared with `variation <n> "<name>" [parent "<p>"]` in the map and made of `in "<v>" …` lines (environment, materials, swaps, group keys), `variant "<v>" …` keys on object lines and `only` / `except` prefixes. Variation 0 is the map as written. A game picks one at load (`MS_LoadOptions.variation`) and switches the map's, a group's or an entity's at run time; the scene in a variation is what the map's text with it written in (`--flatten-variation`) would load ([variations.md](variations.md)).

**Volumes, volume mode:** axis-aligned boxes marked in world space (key V in spectator mode, or Shift+V from the selection) to point at a space rather than at what the screen shows: a room behind a wall, an empty spot to fill. Sent with requests as V1, V2, ...; never saved into the map.

**Volumetric fog:** fog that is lit by the sun and lights, so light shafts show through gaps. Distance fog is the plain haze that fades far geometry.

**Work plane:** the horizontal plane a volume corner, barrier click or new shape lands on when nothing is under the cursor (the sky) or **Alt** is held: at the first corner's height, else the last volume's base or the camera's feet; **PgUp / PgDn** move it by the snap step ([user-guide.md](user-guide.md), [editor-tools.md](editor-tools.md) §1).

**Work copy:** a request's own copy of the map package (a git worktree in `<scratch folder>/request-work/<id>/`), so that several requests can work on one map at the same time ([request-queue.md](request-queue.md) §4b).
