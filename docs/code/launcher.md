# `src/launcher.c`: request bundles, the request queue and coordinator, polling for `result.md`

A submitted request becomes a self-contained folder `requests/<YYYY-MM-DD_HHMMSS>_<slug>/`: `view.png`, `view-marked.png`, `region-<n>.png` per screen region, `sketch.png` when strokes were drawn (format 9), `request.md`, `request.json` (bundle format 12, `.claude/skills/map-request/bundle-reference.md`). A request on a map with variations records the variation on screen (format 10, [variations.md](../variations.md) §8.4): `MdVariation` writes a line under the view in `request.md` (an italic sentence: which variation, and that its variant keys are for what changes in it only, the base line for what changes everywhere; in variation 0, that the map has variations), `WriteRequestJsonParts` a one-line `"variation": { "number", "name" }` after `images`, and the reproduce command (`shotCmd`, `reproduce.argv`) gets `--variation <n>`. Maps without variations write neither.

**Pivots and group ids** ([movable-objects.md](../movable-objects.md) §9) in `request.md`'s *Selection*: one line per selected object whose line writes a pivot (`MdPivot`: as written, and the world point), and a group's id / pivot after its name in a line's heading (`MdGroupKeys`); maps without them write exactly what they did. `request.json` has no field for them.

**Maps with imports** ([map-format.md](../map-format.md) §2.10). Every map line the bundle names is a *line key* (`LineKey`: the map-text file index in the high 32 bits, the line in the low ones), so objects are grouped per line of their own file (selection, region and volume tallies, a `repeat` line's copies) and a line of a part never meets the same number in the main file. `PutLine` writes a key as `41` for the main file (bundles of maps without imports are byte for byte what they were, apart from the format number and `map.files`) and `parts/lake.map:41` for a part; `request.json` keeps every `line` a number and adds `"mapFile"` for a part's line. The *Map* section (`WriteMapFilesMd`, only with imports; format 12) must not grow with the number of files: its table names the main file and the files of the request's objects (`RequestObjects`: hit, selection, regions, sketches, volumes) and of their groups, capped (`MD_FILE_ROWS`; a group over more than `MD_GROUP_FILES` further files is one line). `WriteMapFilesList` writes every file (own FNV-1a 64, bytes, path, importer) into the bundle's `map-files.txt`, and the one command in `request.md` checks hashes against it. Nearby and volume tallies count a group once per name (`GroupRecord`), not per `group` statement. The combined `scene->hash` follows the formula in [monolith_scene.md](monolith_scene.md).

The model is chosen per request (fast / default / heavy tier): by an override, else by the AI classifier, one run of the AI program per request in the background (regions "Model choice" and "Classifying", `src/classifier.c`, [classifier.md](classifier.md)). `request.md`, `request.json` and `state` are written once it has answered.

The user's prompt never goes on a command line: it only lives in the bundle (and on the classifier's stdin), and every process is started from an argv array (no shell).

Linux only: the other platforms' build is view-only and leaves this file out (`nob.c`; the stubs in `launcher.h`; `MONOLITH_EDITING` in `common.h`).

## The AI program

`MONOLITH_AI` picks it: `claude` (default), `opencode` or `codex` ([ai-programs.md](../ai-programs.md), the table in [aiprogram.md](aiprogram.md)). An unknown value starts nothing: `LauncherSubmit` refuses before it writes a bundle, `LauncherRestore` puts the same text into the event note at startup, and both list the names. Claude's command lines, flags and accounts are in `launcher.c`; everything below that names `claude`, its flags or its accounts applies to that program only.

With another program:
- **Coordinator mode:** the coordinator's terminal runs, inside the same wrapper (lock, pid file, title, mark, closing), `env <every MONOLITH_AI* and MONOLITH_MODEL* variable> MONOLITH_AI_PROGRAM=<the file found> build/tools/request-runner <requests folder>`. The variables are on the command line because a terminal daemon (`kitty --single-instance`) doesn't pass the editor's environment on. `ProgramArgs` checks the AI program and the runner first; a missing one is the usual `coordinator: not started: <why>`.
- **Per-request mode:** `env AI_AGENT=1 …` + `AiInteractiveArgs`. `AI_AGENT` makes monolith refuse visible windows in the session's shells; OpenCode also gets `OPENCODE_DISABLE_CLAUDE_CODE=1`.
- **Models:** with no name set for a tier, `ModelChoice.name` is empty, no model is passed, and `ModelChoiceName` gives the text for the HUD, the log and `request.md` (`OpenCode's own model`).

`request.md`'s `Model:` line has only the session's model and tier. `request.json` `model` has the rest: `program`, the reason, who chose, the classifier's model, account and time.

## Two ways to hand the bundle to the AI program

`MONOLITH_LAUNCH` picks one.

### Coordinator (default)

Region "Coordinator and queue"; [request-queue.md](../request-queue.md).

The editor writes `requests/<id>/state` = `queued` as the bundle's last file. Unless a coordinator holds `requests/.coordinator/lock`, one terminal titled "monolith-claude: coordinator" runs a small `/bin/sh` wrapper that holds the lock (`flock`) around:

```
claude <permission flags> --model $MONOLITH_COORDINATOR_MODEL (default sonnet) [MONOLITH_CLAUDE_ARGS]
  "You are the monolith request coordinator. Read .claude/skills/coordinator/SKILL.md ... Requests folder: <path>"
```

Later requests only go into the queue; they never open a window. The coordinator (`build/tools/request-queue`) claims bundles, hands each to a subagent on the request's model and writes every later state (claimed, question, approval, done, failed, cancelled). The HUD follows `state` + `result.md`. Without `flock` (util-linux) the editor falls back to per-request mode.

`Launch` checks, in this order, the terminal, `claude` (`FindClaude`) and `gio` (`FindProgram("gio")`: the sessions delete only with `gio trash`, `AGENTS.md`, so a session without it couldn't follow the rules). When one is missing no terminal opens; for the coordinator the HUD shows `coordinator: not started: <why> (the requests stay queued)` (e.g. `gio not found in PATH (the sessions delete only with gio trash): install glib2 / libglib2.0-bin`), the note and the log say the same (`monolith: coordinator not started: …`), and the request starts with the next submit once the program is there. The editor keeps running.

### Per-request

A new terminal per request runs, in the repo root (no state file):

```
claude <permission flags> --model <name> [MONOLITH_CLAUDE_ARGS]
  "Map edit request: read requests/<id>/request.md and carry it out."
```

This is the behaviour before 2026-10-24.

## Where things go

### `requests/` and the working directory

`requests/` and the working directory of Claude Code are the repo root baked in by `build.sh` (`PROJECT_PATH`) while it exists, i.e. in a repo checkout; otherwise the directory of the executable (a copied `build/linux` folder). `MONOLITH_REQUESTS_DIR` (tests only) moves `requests/` (bundles, queue, lock) elsewhere.

### Terminal

`$MONOLITH_TERMINAL`, else `$TERMINAL`, else the first of alacritty, kitty, foot, wezterm, xterm found in `PATH`. The variables may hold a program name or path plus extra arguments (`"kitty --single-instance"`); the program's basename picks the syntax from `TERMINALS` in the source, and unknown terminals get `-e <command>`.

### claude

`$MONOLITH_CLAUDE` (tests: `build/tools/stub-coordinator`), else searched in `PATH`, then `~/.local/bin/claude` (where the native installer puts it, which monolith started from a desktop launcher may not have in `PATH`). It is passed to the terminal as an absolute path, so a terminal daemon with another environment (`kitty --single-instance`) still finds it.

### Permissions

Every session starts with `--allow-dangerously-skip-permissions --dangerously-skip-permissions`, so the developer isn't asked to approve each command; the guard rails live in `AGENTS.md` (which `CLAUDE.md` loads) and the coordinator / map-request skills (`.claude/skills/`) instead. `MONOLITH_CLAUDE_SAFE=1` (any value but empty or `0`) drops the two flags. So does a working directory without `CLAUDE.md` or without `AGENTS.md` (a copied build folder): with no guard rails to read, the session keeps Claude Code's approval prompts.

### Model

Per request the AI classifier (`MONOLITH_CLASSIFIER*`, [request-queue.md](../request-queue.md) "Models"), or the overrides `MONOLITH_MODEL` and an `@tier` prompt prefix; `MONOLITH_MODEL_FAST` / `_DEFAULT` / `_HEAVY` name the tiers (region "Model choice"). The coordinator passes it to the request's subagent. The coordinator's own model: `MONOLITH_COORDINATOR_MODEL`.

### Accounts (usage-limit fallback)

Region "Accounts"; [request-queue.md](../request-queue.md) "Usage limit and the fallback account". `AccountsInit` reads `MONOLITH_CLAUDE_ENV` (main) and `MONOLITH_CLAUDE_FALLBACK` (the fallbacks; `;` between accounts) once into a heap list of `Account`s: label (`main`, else the last part of its `CLAUDE_CONFIG_DIR`, else `fallback-<n>`), its `NAME=value` words (`~/` expanded), `program=`, its config dir (only for the same-account warning: nothing is read from it). A malformed variable is dropped as a whole, with `accountWarn` as the HUD line. While a fallback exists (`AccountsActive`):
- `AccountChoose` picks the first account whose newest line in `requests/.coordinator/limit` has a reset time in the past (`AccountsRefresh`; unknown reset = `MONOLITH_LIMIT_RETRY` s), else the one that resets first. Used by `StartCoordinator`, per-request `Launch` and `StartClassifier`.
- `Launch` and the classifier put `env MONOLITH_ACCOUNT=<label> NAME=value …` before `claude` (`AccountWords`, in the argv built before the fork), and `Launch` adds `--settings` with the `StopFailure` hook (`LIMIT_HOOK_SETTINGS`), which runs `build/tools/request-queue limit --hook`.
- `StartCoordinator` writes `requests/.coordinator/account` (`<label> <time>`) and adds `Account: <label> (…)` as the prompt's last line.
- `CoordinatorLimitCheck` (from `CoordinatorCheck`, every 2 s): a limit line for the running coordinator's account that is newer than its start → SIGTERM to the wrapper's process group (pid from `requests/.coordinator/pid`, written by `COORDINATOR_WRAPPER`, checked against `/proc/<pid>/cmdline`), SIGKILL after 3 s, `StartCoordinator` once the lock is free.
- `ClassifierFallback`: a classifier run that failed on the limit (`Classifier.limited`) marks its account (`error=classifier`, the reset from `ParseReset`) and runs again on the next account (`ClassifierRestart`); `ModelChoice.classifierAccount` records the account (`request.json` `model.classifierAccount`).

### Extra Claude Code flags

`$MONOLITH_CLAUDE_ARGS`, split on whitespace (no quoting), after `--model`, on the coordinator's (or the request's) command line. Default none. A `--model` in them replaces the chosen one (and the coordinator's).

### Workspace (i3 / sway)

The new terminal is moved to workspace `$MONOLITH_WORKSPACE` (default 10; empty = leave it where it opens) with `i3-msg` (`swaymsg` when `$SWAYSOCK` is set) and the criteria `[title="^<its title>$"]`.

- A detached `/bin/sh` helper retries every 0.1 s for up to 10 s until the window exists, so the editor never waits.
- A criteria `move container to workspace` doesn't switch the visible workspace; focus returns to the previously focused window.
- The window may still flash up for a moment where it opened: an i3 `for_window` rule on the title (terminals set it before the window is mapped) avoids that, and the IPC move then finds it already there.
- Other window managers: `i3-msg` finds no i3 (exit 1) and the helper stops at once.
- The same command also gives the window an i3 mark, `_monolith_coordinator` or `_monolith_<id>` (also with `MONOLITH_WORKSPACE` empty), for closing it later.

### Closing

Region "Closing request windows". The HUD list numbers the requests. `main.c` collects the digits after CTRL+K; `LauncherNumberContinues(prefix)` says whether a listed request has a longer number that starts with them.

- **Coordinator mode:** K / SHIFT+K take finished requests off the list, CTRL+K n cancels request n (a running one on a second press: the coordinator stops its subagent), CTRL+SHIFT+K closes the coordinator's terminal.
- **Per-request mode:** K / SHIFT+K / CTRL+K n close a request's terminal.

Closing goes through the mark (`i3-msg [con_mark=...] kill`), else SIGTERM / SIGKILL to the terminal's process group.

**On exit** (`LauncherCloseOnExit`): coordinator mode, by default, closes the coordinator when `QueueBusy()` (a scan of `requests/*/state` for `queued`, `claimed`, `question`, `approval`, or a state file without its word yet) finds nothing, checked twice, the second time right before closing. `CloseIdleCoordinator`: the WM route on the fixed mark, else `SignalCoordinator(CoordinatorPid(), SIGTERM)` (the wrapper's group, also for a coordinator an earlier run started), else `CloseTerm` on our own terminal child; no escalation. Only when `launcherActive` (this run called `LauncherRestore` or `LauncherSubmit`), so a request session's `--shot` never closes its coordinator. `MONOLITH_CLOSE_ON_EXIT=0` turns it off. Per-request mode: `MONOLITH_CLOSE_ON_EXIT=1` (opt-in) closes the finished requests' terminals.

### The list in the HUD

`LauncherDrawHud(x, y, right, bottom, crosshair)` draws the coordinator's line, the accounts' line and then the requests, inside that area (`main.c` sets it: below the other HUD lines, right of the draw panel, above the key hints, toasts and map message, or above the prompt box while it is open).

- **Order** (`RowClassOf`, `RowCompare`): waiting for the developer (`question`, `approval`; per-request mode also a request whose terminal didn't open), running (also classifying, merging, landing), just finished, queued; the older submit first in each. When they don't all fit, the last row counts the rest by state (`RowMissing`), so nothing that waits or runs is left out while a queued one shows.
- **Rows** are built in one reused heap buffer (`rowText`) and cut to the window's width with `...` (`RowFit`; a row level with the crosshair stops short of it). The text after a question or approval ("answer in the coordinator terminal") is never cut.
- **When a queue request is finished:** its `state` alone says so (`done`, `failed`, `cancelled`), with every AI program; `result.md` is read then, for the summary. Per-request mode: `result.md`.
- **Claimed requests** (`ReadProgress`, at the poll and in `RestoreBundle`, never while drawing; [request-queue.md §4b](../request-queue.md#4b-requests-on-one-map-in-parallel-work-copies-and-landing)): line 1 of `landing.txt` starting with `merging`, `conflict` or `load-failed` shows as `merging`, with `waiting` as `landing`; else it is running, with `part <n>: <text>` from the last line of `parts.txt` (read again when its size or time changes; control characters become blanks).

### The list after a restart

`LauncherRestore` (coordinator mode, once from `main.c` before the main loop: interactive runs, and `--shot --shot-hud` runs with `MONOLITH_REQUESTS_DIR` set) rebuilds `reqs[]` from disk:
- `ListBundles`: `DirScan` (recursive, files only) over `requestsDir`, keeping `<id>/state` one level down, dot folders left out; the ids sorted, which is submit order. `QueueBusy` shares it.
- `ReadStateFile(dir, …)`: the first word and the time of a `state` file (`ReadState` on an `OpenRequest` uses it too).
- Per bundle (`RestoreBundle`): `queued`, `claimed`, `question`, `approval`, plus `done` / `failed` / `cancelled` whose `state` time is under `DONE_SHOW_TIME` old. An entry through `NewSlot` (numbers in id order, oldest [1]) with `queue = true`; `slug`, `map.path` (made absolute) and `camera` (eye, yaw, pitch) from `request.json` by `ReadBundleInfo` (line by line through `getline`, stopping once found: `request.json` can be megabytes, the hit and selection tables come before `map`); `submitTime` = `clockTime` minus the age of the id's stamp; `cancelAsked` from a `cancel` file; finished ones get `done` and a `doneTime` by their age (they fade as usual) and their `result.md` line. A restored finished request doesn't set `lastDoneSeq`: R flies only to requests seen finishing in this run (a restored unfinished one that finishes later does), and only to those with a view (`hasView`: set on submit, and on restore when `camera` was read; an organize bundle has none, so R never flies to the origin for it).
- Then one lock test (`coord.alive`), so the coordinator line is right before the first poll. `CoordinatorLine`, `CoordinatorCheck`, `LauncherOpenOnMap` and CTRL+K n work on restored entries unchanged.

Per-request mode restores nothing: its bundles have no `state` file and its terminals aren't children of the new run.

### Bundles another process wrote: chat submits and organize bundles

`build/tools/request-queue organize` writes a bundle the editor never submitted ([request-queue.md §5a](../request-queue.md#5a-organize-requests-map-files-that-grow-too-large)): `request.json` with the line `  "kind": "organize",`, `request.md` and `state`, and no `view.png`, selection, regions or camera. The editor takes it like any restored bundle:
- **A running editor** picks up every bundle another process wrote (a chat session's `--submit-file`, an organize bundle, an editor in another process; [request-queue.md §5c](../request-queue.md#5c-the-chat-session)) in `PickUpForeignBundles`, called from `CoordinatorCheck` every `COORD_CHECK_INTERVAL` = 2 s in coordinator mode, also in an editor that has submitted nothing (the lock test and the accounts' checks still run only while the queue is in use, or once a pickup made it so). It reads the requests folder one level deep (`readdir`, no recursion) and, for each id that is neither in the list (`used`: a closed entry still knows its id) nor settled, its `state`: every bundle with a state goes through `RestoreBundle`, which lists the open ones (`queued`, `claimed`, `question`, `approval`: the coordinator may claim it before the next test) and those finished less than `DONE_SHOW_TIME` ago (log: `monolith: request <id> picked up [n]: <state>`). Every id with a state is then *settled* (`pickedUpSettled`, a heap list freed by `LauncherShutdown`) and never read again, so a test costs one `readdir` plus a few reads for new bundles, and a bundle cancelled and closed from the list isn't added again (rarely, when its list slot is reused by a newer request, a closed bundle finished under 20 s ago can be listed once more); an id without a `state` file is settled once its folder is a minute old and has `request.json`, the last file written before the state (a per-request bundle). Without it the id is looked at again: the folder's time stands still while a classifier runs (longer than a minute with `MONOLITH_CLASSIFIER_TIMEOUT` above 60) or the submitting process is stopped.
- **After a restart**, `LauncherRestore` lists it as any bundle (`restored [n]`): `ReadBundleInfo` finds `slug` and `map.path` and no `camera` (`hasCamera` false, the eye stays zero and `hasView` false). Nothing reads `view.png` or another image of a bundle after the submit: they are only written, by `LauncherSubmit` (`PngWrite`), so their absence breaks nothing.
- **The chat marker.** `LauncherSetFromChat(true)` (from `--submit-file`) sets `chatSubmit`: the bundle (`Bundle.fromChat`, carried in `BundleText.fromChat` while the classifier runs) gets `  "from": "chat",` right after `"format"` in `request.json` (`WriteRequestJsonParts`) and the paragraph `CHAT_MD_LINE` under `request.md`'s title (`WriteBundleFiles`), and `AgentShellRefuses` lets the coordinator's terminal open from an AI agent's shell. Editor bundles are unchanged. `LauncherClassifying()` says whether a submitted request is still being classified (`pendingCount`), for `--submit-file`'s wait.
- **The newest request** (`LauncherNewestNumber`, for `--close-submitted` and the HUD) is the listed one with the greatest id (its submit time), then the greatest `seq`: a picked-up bundle gets its `seq` when it is found, so by `seq` alone an older bundle of another process would count as newer than this run's own submit.
- The HUD line, the timer (from the id's stamp), `LauncherOpenOnMap` (`map.path` is the main file) and CTRL+K n (`CancelRequest`: the `cancel` file, or `cancelled` + `result.md` itself when no coordinator holds the lock) work on it unchanged.
