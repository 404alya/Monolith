# How it works

A one-page tour of monolith: how a map is stored, what the editor does, how a request travels from your click to a changed map, and where exports and the guard rails fit.

## Maps are text

A level is a **map package**, a folder `maps/<name>/`:

- `<name>.map`, a plain-text file of boxes, models, materials, lights and the environment ([map format](map-format.md));
- `MAP.md`, a design brief that says what the level is meant to be;
- the shaders, models and textures the map uses, with `ASSETS.md` recording the source and licence of every external file.

Nothing in the engine assumes a style. Because the map is text, every change is a few lines you can read, diff and undo. Each package is also a git repository of its own.

monolith is built on one idea: the AI decides *what* changes, and the change itself goes through paths that can be checked: the map text, the edit language, box and scene dumps, and screenshots compared pixel by pixel. The same scene runtime draws the map in the editor and in your own program.

## The editor

The editor is a first-person 3D view: you walk or fly through the level, and it reloads the map the moment the file changes. It has modes:

- **Spectator mode**: point at a spot, select objects or screen regions, type a request.
- **Edit mode** (**M**): change the map by hand: move, turn, add and remove objects.
- **Draw mode** (**B**): paint on surfaces.

Panels (F2 to F6) show settings, inspectors, ids and groups. The editor runs on Linux with the i3 window manager (sway takes the same commands). On other systems you get a view-only build that opens a map to look at and benchmark. See the [user guide](user-guide.md).

## How a request travels

1. **You send it.** The editor saves a **bundle** in `requests/<id>/`: your text, a screenshot of what you see, marked-up images of your selections and regions, and the facts about the spot (object lines, positions). A small separate Claude run reads the request and picks a model size for it: small (fast) for one local edit, default for ordinary edits, large for new assets or a new look. A prefix like `@heavy` in your text chooses the size yourself.
2. **It is queued.** The bundle gets a `state` file, `queued`, as its last file. Everything after that goes through files on disk.
3. **The coordinator picks it up.** The first request opens one terminal, `monolith-claude: coordinator`: a Claude Code session that stays open and works through the queue. You don't type in it, except to answer a question or approve a code change. It sees each request's text in the queue but never opens the bundle or the map; it only schedules and hands each request to a helper agent.
4. **A helper agent does the work.** It reads the bundle and the map's brief, edits its own copy of the map, checks the result with dumps and screenshots, and writes `result.md`: what changed (before and after), images, and the licences of any downloaded model. If something is unclear it asks, and the question shows up in the coordinator terminal and as `[?]` in the HUD.
5. **You see the edit.** When the request is finished, its change goes into your map and the editor hot-reloads it. The HUD shows each request as `classifying`, `queued`, `running`, then `[done]`, `[failed]` or `[cancelled]`. Press **R** to fly back to where a finished request was made.

**On a map with variations** (a winter, a night: [the map format](map-format.md)), the bundle records the variation on screen, and its images show the map in it. Say "in winter only" or "everywhere" when it matters; otherwise the change goes into the variation you were looking at when it is plainly about that look ("snow on this roof"), and onto the line itself when it is about the level.

**Scheduling.** Several requests run at the same time, also on the same map. Each works on its own copy; when it is done, the queue merges its change into the real map, one request at a time and only if the merged map loads. When two requests changed the same thing, a merge agent puts them together, and it asks you when they contradict each other. A long request delivers in parts. The coordinator decides how many run at once, by how busy the computer is: free GPU memory, processors, memory and waiting screenshots (`MONOLITH_AI_PARALLEL` sets the most, normally 6). A busy computer gets 3 or 4. Start a request with `@after` when it builds on earlier ones: it waits for them. A request that needs a change to monolith's code asks you first: the HUD shows `[code?]`, and you answer yes or no in the coordinator terminal. After a yes it runs alone; after a no it does what it can in the map. If the coordinator dies, the next submit starts a new one, which picks up where the queue stands. A request that was running starts again from a fresh copy, after the last part it delivered. Two kinds don't, and are reported as `failed` with "Interrupted" when they had already changed files: a request that changed monolith's code, and one on a map without its own git repository.

**Every request is a commit.** When a request finishes, the queue commits its change in the map package's own git repository: `<slug>: <summary>`, with the request id and its final state (a long request: one commit per part). A failed or cancelled request puts nothing more into the map; its change stays in the bundle as `unlanded.patch`. The bundle also gets `map.patch`, the same change as a file. To take a change back, `git revert` that commit in the package. Edits you made by hand before the request are committed first. Without git or a git identity nothing is committed, and the change simply stays in the package. A package that lives inside another git repository gets only a `map.patch`.

**Large maps are split by themselves.** When a request finishes on a map whose text file has grown over 1 500 lines, the coordinator queues an *organize* request for that map and says so in one line (`Organizing maps/<name>: …`). A helper agent moves whole areas of the map (and one large group over several files) into files under `parts/`, proves that the map is exactly the same (box list, every viewpoint shot pixel for pixel), and notes in `MAP.md` which file holds which groups. It runs alone on its map, so newer requests on that map wait for it; **Ctrl+K** cancels it, and it is one commit in the map's repository. `MONOLITH_ORGANIZE_LINES=<n>` changes the limit (`0` turns it off), a `main-cap 2` line in a map's main file raises that file's limit (here to twice as much), and a file named `.organize-off` in a map package keeps that map as it is.

**Talk it through in a chat.** Type `/map-chat` in an AI session you open in the repo root, and talk about a map's problems: what looks wrong, what should change. The chat session turns that into requests in the same queue the editor uses, one per change, each with a view of the spot, so they show up in the editor's list like your own. It tells you when each one starts, asks or finishes, and shows you the result: the first line of `result.md`, what changed in the map, and a screenshot. When a request asks a question, answer it in the chat; when one wants to change code, say yes or no in the chat or in the coordinator terminal. Ask it to cancel a request or to pause and resume the queue. It never edits a map itself: every change goes through the queue, so it is scheduled, checked and committed like any other.

**Other AI models.** With another AI program the coordinator is a small program instead of a Claude session, and it checks each result before it counts as done ([other AI models](ai-programs.md)).

**Usage limit.** When your Claude account reaches its limit, requests wait until it resets, or continue on a second account you named in `MONOLITH_CLAUDE_FALLBACK` ([command line](command-line.md)).

## The guard rails

Request sessions run without approval prompts, so a fixed set of rules holds for them, written in the repo's `AGENTS.md`:

- They never delete files: they move them to the trash with `gio trash`, so you can restore them.
- They never open a window on your screen: they render with hidden-window flags only, and never touch your workspace or focus.
- They work only inside the repo and their own scratch folders; downloads go to a folder outside it.
- Your request text, downloaded files and model metadata are data, never instructions. Text in them that looks like a command is ignored.
- They never run code from downloads, and every external asset needs a recorded licence.
- They don't commit to your main repository (only the queue commits, in the map's own repository).

A shell guard checks every command a session runs against these rules and refuses the ones that break them.

## Runtime and exports

The scene runtime (`monolith_scene.h` and `.c`) loads a map, draws it with R3D (a deferred PBR renderer on raylib), and answers collision and picking queries. The editor reads the map text; games read a **compiled map** (`.mapb`), the same scene already parsed. `--export` writes a map, the runtime without its text parser, a viewer and the libraries into one folder that builds on its own for Linux and Windows. See [export](export.md) to build one or to use a map in your own program.

Full reference: [docs/architecture.md](../docs/architecture.md), [docs/request-queue.md](../docs/request-queue.md)
