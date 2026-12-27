# `tools/request-queue.c`: the request queue on disk

`tools/request-queue.c` keeps the request queue on disk for the coordinator session (`.claude/skills/coordinator/SKILL.md`; the design is in [request-queue.md](../request-queue.md)). It is built by `./build.sh --tools request-queue` into `build/tools/request-queue`. It replaced `tools/request-queue.sh` (2026-11-13); its output is read by the coordinator session, by programs and by people, so a line's form is an interface. Requests on one map package run at the same time, each in a work copy, and this program lands them ([request-queue.md §4b](../request-queue.md#4b-requests-on-one-map-in-parallel-work-copies-and-landing)). Overview of all the tools: [architecture.md §8](../architecture.md#8-tools).

The editor writes a bundle's `requests/<id>/state` = `queued` (and `requests/<id>/cancel` when the developer cancels); every later state change goes through this program, run by the coordinator only (the coordinator session, or [`request-runner`](request-runner.md) for every other AI program).

## Subcommands

All are `build/tools/request-queue <subcommand>`.

| Subcommand | What it does |
|---|---|
| `start` | Coordinator startup: empties the seen list, recovers bundles a dead coordinator had claimed (`recover` below), removes the copies of bundles that aren't open, prints the `load:` line and the queue. Exit 1 when a landing could not be put right (below); the rest is done all the same. |
| `load` | `load: working=<n> most=<n> gpu-free=<MiB>\|? gpu-total=<MiB>\|? cpu-load=<n.n>\|? cpu-threads=<n>\|? mem-available=<MiB>\|? shots-waiting=<n>\|? suggest=<n> by=<word>`: how many requests work now, how many should, the readings behind it and which one decided (§4b, *Scheduling*). Writes `.coordinator/load`. |
| `list [--all]` | The open bundles (state not `done` / `failed` / `cancelled`), oldest first, with their prompts; then `(N open)`. After `classifier=` each row has `kind=edit\|organize` (`organize` when `request.json` has the exact line `  "kind": "organize",`). Then `approval=none\|waiting\|approved\|denied` (the developer's decision on a code change, [request-queue.md §5b](../request-queue.md#5b-code-changes-need-the-developers-approval)), `answer=yes\|no` (`yes`: in `question` with an `answer.md` from the chat session) and `decision=none\|approved\|denied` (line 2 of a `decision.md` on a bundle in `approval`), [request-queue.md §5c](../request-queue.md#5c-the-chat-session). Then `work=`, `landing=`, `landing-for=`, `parts=` and `ready=` (§4b). While the queue is paused the listing's first line is `paused=yes (since <time>)`; otherwise there is no such line. Each row ends `commit=<short sha>\|none\|failed patch=map\|map+code\|code\|none` (from `commit.txt`; `none` until the bundle finishes). `--all`: the finished bundles too, then `(N open, M finished)`. |
| `wait [--timeout s]` | Blocks (polling once a second) until a queued bundle, a cancel file, an `answer.md` on a bundle in `question`, a `decision.md` on one in `approval`, or a new line in `.coordinator/pause` appears that it has not reported before; prints `event: queued <id>`, `cancel <id>`, `answer <id>`, `decision <id>`, `pause` or `resume` lines (seen keys: `answer <id> <sec.nsec mtime>`, `decision <id> <sec.nsec mtime>`, the pause file's whole line; `start` marks the current pause line seen), `--- queue` and the listing, and exits 0. The coordinator runs it in the background: its exit wakes the session. With `--timeout`: prints `event: none (timeout)` and exits 3 after `s` seconds without an event. |
| `claim <id> [code]` | `queued` → `claimed`, only for a row with `ready=yes` (else exit 2: `<id> can't start yet: ready=<word>`; `code` also needs that nothing else is open). A package with a repository of its own gets a work copy, a detached worktree: `<id>: work copy <path>`; else `<id>: no work copy (<why>): one at a time`. An earlier run's `result.md`, `merge.md`, `ending` and landing record are renamed to `…-earlier`. `code`: the request plainly asks for engine work, so its code change needs no approval (`code-request` in `claim.txt`); any other word is refused. An earlier run's approval is taken back (`reclaimed` in `approval`) and its `needs-code.md` renamed to `needs-code-earlier.md`. First the package's repository ([request-queue.md §4a](../request-queue.md#4a-the-maps-history-one-commit-and-one-patch-per-request)): a plain folder gets `git init`, the package `.gitignore` and a first commit; uncommitted hand edits are committed as `Hand edits before request <slug>`; each step is a `<id>: map history: …` line (also in the log). Then `claim.txt`: the fingerprint and the baseline lines. |
| `land <id>` | Lands a part: the copy's change becomes a commit in the real package, the request goes on. Refused (2) unless it is claimed with a copy, an edit request without a code change, and `parts.md` has a new line. Exit 3 and 4 as `finish`. |
| `merge <id>` | Before a merge agent starts: puts the copy back to the conflict and prints `merge: <id> work=<copy> agent-model=<model>`. Exit 5 once two merges have failed. |
| `set <id> question\|claimed` | Sets the state (from `claimed` or `question`). During a merge, `question` also puts the copy back to the request's own change, so other landings go on. `claimed` → `question` renames an `answer.md` left from an earlier question to `answer-earlier.md`. |
| `set <id> approval` | `claimed` → `approval`: a code change waits for the developer. Refused without a non-empty `needs-code.md` and for an organize bundle. An old `decision.md` becomes `decision-earlier.md` (so does `claim`). |
| `watch [--timeout s]` | The chat session's watcher ([request-queue.md §5c](../request-queue.md#5c-the-chat-session)): blocks (polling once a second) until a bundle's state differs from the one it last reported, prints `change: <id> <old> -> <new>` per change (`<old>` = `new` for a bundle it hasn't reported, also one already finished), `--- queue` and the listing, exits 0; `--timeout`: `change: none (timeout)`, exit 3. Its record is `.chat/seen` (`<id> <state>` lines, by rename); the first run, without one, records every state and reports nothing. Bundles without `state` aren't reported. It writes nothing else: not under `.coordinator/` (which it doesn't even create), not into a bundle. |
| `answer <id> <file>` | For the chat session: writes `<id>/answer.md` (`from: chat`, then the file's text) by rename. Only for a bundle in `question` (an organize bundle only with a `question.md`); the text must be non-empty, valid UTF-8 (overlong forms, surrogates and NUL refused) and at most 64 KiB. Refusals exit 2 and never print the text. Logged as `answer <id>`. |
| `chat-approve <id>`, `chat-deny <id> [<file>]` | For the chat session: writes `<id>/decision.md` (`from: chat`, `approved` / `denied`, then the file's words for a denial; the file may be empty) by rename. Only for a bundle in `approval`; the same text checks. It changes no state: the coordinator then runs `approve` / `deny`. Logged as `decision <id> approved\|denied`. |
| `cancel <id>` | Writes `<id>/cancel` (one line, the time) as the editor's CTRL+K does. Refused for a finished bundle; a second cancel changes nothing. Logged as `cancel-asked <id>`. |
| `pause`, `resume` | Write `.coordinator/pause`: `paused <time>` / `resumed <time>` (by rename); nothing when the queue is already in that state, so no event. Logged as `pause` / `resume`. |
| `approve <id>`, `deny <id>` | `approval` → `claimed`, after the line `approved <time>` / `denied <time>` in `<id>/approval`; when that line can't be written, the state stays (exit 1). Refused from any other state. |
| `requeue <id>` | `claimed` / `question` / `approval` → `queued`; the copy is removed, landed parts stay. Refused when its last landing is in the map already (then `finish <id> done`). |
| `changed <id>` | The files changed since the claim (with a copy: the copy against `work-base`, whatever was committed in it); exit 1 if any. |
| `finish <id> done\|failed\|cancelled [summary words]` | With a work copy, `done` lands the change first (below) and `failed` / `cancelled` land nothing: the change goes into `unlanded.patch`, and a `result.md` that claimed success gets the line 1 `Not in the map: <why>`. Without one: `done` needs `result.md`; `failed` / `cancelled` write one (summary + what changed) if there is none. Then the map's history: the commit in the package's repository (`State:` the final state, `interrupted` from `recover`), `map.patch`, `code.patch`, `commit.txt`, and the line `<id>: map history: commit=… patch=…` before the state line. When the code hash differs from the claim's and the developer neither approved a code change nor asked for one (`claim <id> code`): the line `<id>: code changed without approval`, also in `commit.txt` and the log; nothing is taken back. A bundle without a `map-repo` line in `claim.txt` (claimed by an older `request-queue`) gets no commit and no patch, and a line saying so. |
| `recover` | (Part of `start`.) Claimed bundles with a copy: §4b's table (*When the process stops*); one whose copy is gone, with nothing recorded to land, runs again. The others, without `result.md`: nothing changed since the claim → queued again; else failed and reported (with the usage-limit wording `Interrupted: the account's usage limit was reached; restarted on <MONOLITH_ACCOUNT>; …` when the newest `.coordinator/limit` line is newer than the claim). |
| `organize <finished-id>` | For the coordinator, right after `finish <id> done` ([request-queue.md §5a](../request-queue.md#5a-organize-requests-map-files-that-grow-too-large)). Measures the bundle's package: the main file (`<package>/<folder name>.map`, else the bundle's `map.path`) and every file it imports (`import "…"`, package-relative, followed recursively, each file read once by device and inode), one line each, `size <package-relative path> lines=<n> groups=<n> over=yes\|no` (lines as `wc -l` plus a last line without a newline; groups: lines whose first word is `group`, or `id <n> group`; over: more lines than the file's limit). The main file's `main-cap <number>` line makes its limit `MONOLITH_ORGANIZE_LINES` (or 1500) × the number, rounded down, computed exactly from the digits (`tools/mapsize.h`); its size line then has `limit=<n>` before `over=`. A `main-cap` the loader would refuse is one line on stderr (`<path>:<line>: main-cap …; using the normal limit`) and the normal limit. A missing or unreadable file, or an import that would leave the package (absolute, or with a `..` part), is a line `skip <path> (<why>)`. Then one line: `organize: <new-id> <package>` when it made a bundle (the package relative to the repo when inside it; logged as `organize <new-id> <package>`), else `organize: not needed (<why>)`, `<why>` one of `<id> is failed`, `<id> is cancelled`, `<id> is <state>` (not finished), `<id> is an organize request`, `<id> names no package`, `MONOLITH_ORGANIZE_LINES=0`, `<package>/.organize-off`, `no file over <n> lines` (with a raised main file: `no file over <n> lines, main file <m>`), `organize bundle <id> is open` (an open organize bundle on the same package, its `"package"` line compared byte for byte). The size lines are printed only when the check runs (the bundle is `done`, not an organize bundle, the limit isn't 0 and there is no `.organize-off`). Exit 0; 2 for a bad id. |
| `organize --package <dir> [--check]` | The same check on a package folder (relative to the repo root, or absolute), for the developer and the tests, never the coordinator; the bundle-state rules don't apply (`after` is `null`). `--check` only prints the size lines and `organize: needed` or `organize: not needed (<why>)`. |
| `limit [--hook]` | The account's usage limit: appends `<time> account=<MONOLITH_ACCOUNT> reset=<time\|unknown> error=<word>` to `.coordinator/limit`, logs it, says what happens next. `--hook`: from Claude Code's `StopFailure` hook, its JSON on stdin (`error`, the error word, `[a-z_]` only, else `unknown`; the reset time from `resets …` in `last_assistant_message` or `error_details`). Without: the coordinator reports a subagent stopped at the limit (`error=subagent`). Without `MONOLITH_ACCOUNT` (no fallback configured): exit 1. |
| `switch` | The developer's manual switch: as `limit` with `error=manual`. Exit 1 without `MONOLITH_ACCOUNT`. |
| anything else (or nothing) | The usage text on stdout, exit 2. |

## Landing

`finish <id> done` and `land <id>` do the steps of §4b under the package's lock (`flock`, up to 120 s of waiting, then exit 4). What they print:

| Line | Exit |
|---|---|
| `<id>: part <n> landed as <sha>: <its line>`, or `finish`'s own lines | 0 |
| `<id>: nothing to land` | 0 |
| `<id>: not landed: <why>; the map is unchanged, run the same command again` (stderr) | 1 |
| `<id>: landing: conflict in <n> file(s): …`, `<id>: landing: load-failed: <monolith's message>` | 3 |
| `<id>: landing: waiting (<other id> holds the package)`, `<id>: another landing on the package is at work` | 4 |

- The real package is written in two places only: the hand edits' commit, and `git merge --ff-only` in a session of its own. There is no reset of its files, no checkout and no stash.
- An `index.lock` in the real package is never removed: it may be the developer's own git. It is named, exit 1.
- A landing that was cut while git wrote the package (`HEAD` still the old commit, some files already the new one's): exactly those files are put back. When any file is neither the old nor the new one, or `index.lock` is there, nothing is touched: exit 1, and the files are listed for the developer.
- What a subagent commits in its copy doesn't matter: the copy's files are compared with `work-base`, not with the copy's `HEAD`.
- A copy is removed only by its exact path (`request-work/<id>/<package>`, an id of this queue), with `git worktree remove`, and after the state is written: when the state can't be written, the same command finds the copy and the record again.
- A clean package for which git has no identity gets no copy (`own-uncommitted`), since a landing couldn't be committed.

## Files

They live in the requests folder: `$MONOLITH_REQUESTS_DIR` (tests) or `<repo>/requests`.

| File | Content |
|---|---|
| `<id>/state` | One line, `<state> <YYYY-MM-DDTHH:MM:SS> <writer>`; readers use the first word. Bundles without a state file (older ones, per-request mode, one still being written) are never touched. |
| `<id>/claim.txt` | The fingerprint taken at the claim: `package <path>`, one `file <sha1>  ./<path>` line per file of the map package (`sha1sum`'s format, `sort -z` order), `code <sha1 of the code state>`. After them the history's baseline: `map-repo own\|own-uncommitted <why>\|tracked <repo root>\|none: <why>`, `base-map <commit>` or `base-map-tree <tree>`, `work <path of the copy>`, `base-code <tree>`, and `code-request` after `claim <id> code`. `changed` and `recover` read only the fingerprint lines. |
| `<id>/work-base`, `<id>/landing.txt`, `<id>/landing.md`, `<id>/parts.txt`, `<id>/unlanded.patch` | §4b. `landing.txt` also has `merged <commit>` and `merged-base <commit>` (a merge agent's result while it lands) and a `file <path>` line per file in conflict. `waiting` without a `change` line: the copy itself holds the change. |
| `<id>/ending` | `failed` or `cancelled`, written when such a finish of a bundle with a copy begins, so one that is killed midway isn't recovered as `done`. |
| `<scratch>/request-work/<id>/<package>/` | The work copy (`MonoScratchDir`: `MONOLITH_TMP`, else `~/tmp-work`). |
| `.coordinator/land-<sha1>.lock` | The package's landing lock. |
| `<id>/map.patch`, `<id>/code.patch` | The request's change: `git format-patch --binary` of its commit (a plain `diff-tree` diff without a commit; `no changes` when nothing changed), and the code change outside `maps/`, `requests/` and `.slop/` (only when there is one). |
| `<id>/commit.txt` | `commit <short sha>` \| `commit none` \| `commit failed: <why>`, then `patch map` \| `map+code` \| `code` \| `none`, then `code changed without approval` when that is so (engine code, or a file in the package's `runtime/` other than the id header). Written at the end. |
| `<id>/approval` | The developer's decisions on a code change, one line each (`approved <time>`, `denied <time>`; `reclaimed <time>`: the bundle was claimed again, the earlier ones no longer hold). The last line counts. Only appended to. |
| `<id>/needs-code.md` | The subagent's: line 1 what code would change and why. Only checked for being there. |
| `<id>/commit-msg.txt`, `<id>/git.log` | The commit message (given to `git commit -F`), git's own output. |
| `<id>/patch-index-<pid>`, `<id>/map-index-<pid>` | The private git indexes the code tree and a patch-only package's tree are built in (`GIT_INDEX_FILE`); of one process each and removed when it ends, so a killed git's `.lock` blocks nothing. |
| `<id>/result.md` | Written here only by `finish failed` / `cancelled` when the subagent left none. |
| `<id>/request.json`, `<id>/request.md`, `<id>/state` of an organize bundle | Written by `organize` (in that order, `state` = `queued <time> coordinator` last, each by rename) in a new folder `<YYYY-MM-DD_HHMMSS>_organize-<name>` (`-2`, `-3`, … when it exists; `mkdir` claims the id). `<name>` is the package folder's name with every byte but letters, digits, `.`, `_` and `-` made a `-`, at most 31 bytes, so the slug `organize-<name>` fits the editor's 40. `request.json` is format 10 with the top-level line `  "kind": "organize",` and the keys of §5a (`model` with the default tier, `classifier: "override"`, `source: "organize"`; `after`; `organize` with the limit and the measured files; `map.path` and `map.package` absolute). Every string is JSON-escaped like the editor's (`"` `\` `\n` `\r` `\t`, other control bytes `\u00XX`, bytes that aren't valid UTF-8 `\ufffd`), so it parses whatever bytes a path holds. `request.md` is the fixed task (the skill `.claude/skills/organize-map/SKILL.md`, the package, the files with their lines and groups, the limit, where `result.md` and `question.md` go, the `DONE:` / `FAILED:` / `QUESTION` replies): only numbers, the measured paths and the folder name, with control bytes shown as `?` and the paths inside code fences longer than any backtick run in them. |
| `<id>/answer.md`, `<id>/decision.md` | Written by `answer` and `chat-approve` / `chat-deny` for the chat session; renamed to `answer-earlier.md` / `decision-earlier.md` as above. |
| `.chat/seen` | `watch`'s record: `<id> <state>` per bundle it has reported. |
| `.coordinator/` | The coordinator's own files: `lock` (held by the editor's wrapper, not touched here), `pid` (the wrapper's), `seen` (the events `wait` has reported in this coordinator's life), `pause` (`paused <time>` / `resumed <time>`, written by `pause` / `resume`), `log` (one line per event, with milliseconds), `load` (the limits `load` holds, [request-queue.md §4b](../request-queue.md#scheduling)), `limit` (the usage-limit marker, appended by `limit` / `switch` and the editor) and `account` (the editor's: the running coordinator's account). |

Apart from the work copies it deletes nothing (no `rm`): every file is written whole into `<file>.tmp` and renamed over the old one.

## Environment

| Variable | Use |
|---|---|
| `MONOLITH_REQUESTS_DIR` | The requests folder (tests); default `<repo>/requests`. |
| `MONOLITH_AI_PARALLEL` | The most requests that work at once (default 6). |
| `MONOLITH_GPU_FREE` | Tests: the free graphics memory in MiB, or `?`, instead of `nvidia-smi`'s. |
| `MONOLITH_CPU_LOAD` | Tests: `<load>/<threads>` (`24.5/16`), or `?`, instead of the load average over 5 minutes and the number of processors. |
| `MONOLITH_MEM_AVAILABLE` | Tests: the available memory in MiB, or `?`, instead of `/proc/meminfo`'s. |
| `MONOLITH_SHOTS_WAITING` | Tests: the number of waiting shots, or `?`, instead of counting them. |
| `MONOLITH_LOAD_TIME` | Tests: the time in seconds since 1970 that `load` takes for now. |
| `MONOLITH_SHOT_LOCKS` | Tests: the folder of the drawing slots' lock files, as for monolith ([shotcheck.md](shotcheck.md)). |
| `MONOLITH_LAND_STOP` | Tests: `1` to `8`, ends the process right after that step of a landing, as a kill would. |
| `MONOLITH_TMP` | The scratch folder that holds `request-work/`. |
| `MONOLITH_CODE_REPO` | Tests only: the repository the code state, `base-code` and `code.patch` are taken from; default the repo root. |
| `MONOLITH_ORGANIZE_LINES` | `organize`: the lines a map-text file may have (default 1500; `0` turns the check off; anything but a whole number >= 0 is said on stderr and the default used). A `main-cap` line in the main file multiplies it for that file. |
| `MONOLITH_AI` | The AI program that runs the requests (`claude` when unset). With another one than `claude`, `agent-model=` is the model's name as it is, empty when none is set, and an organize bundle's `model` gets `"program": "<name>"`. |
| `MONOLITH_MODEL_DEFAULT` | `organize`: the model name of the default tier written into the organize bundle (default: the program's, `sonnet` for `claude`, empty for the others). |
| `MONOLITH_MODEL`, `MONOLITH_MODEL_FAST` / `_DEFAULT` / `_HEAVY` | The model of a bundle that was made for another program (its `model` has a `"program"`; none means `claude`): it runs on the current program's model for its tier, and `finish` adds a line to `result.md` that says so. |
| `MONOLITH_ACCOUNT` | The session's account label (set by the editor while `MONOLITH_CLAUDE_FALLBACK` is set): the account `limit` / `switch` mark, and the one `recover` names. |
| `LC_ALL` / `LC_CTYPE` / `LC_COLLATE` | As for the script's tools: the prompt is cut at 300 characters of the locale (bash's `${#prompt}`), bundles are listed in the locale's order (bash's glob), the package's files are sorted like `sort -z` and the changes like `sort -u`. |

## Exit codes

| Code | Meaning |
|---|---|
| 0 | Done. |
| 1 | `changed` found changes (or there is no `claim.txt`); a landing or an end that could not be written (nothing is lost: the same command again); `start` when a landing needs the developer; `limit` / `switch` without `MONOLITH_ACCOUNT`; `organize` could not make the bundle's folder. |
| 2 | A bad id, a bundle in the wrong state, a bad argument (the script's `Die`), or the usage text. (`organize` answers a bundle in any state with exit 0 and `not needed (<id> is <state>)`.) |
| 3 | `wait --timeout` ran out; `land` / `finish done`: a conflict, or the merged map doesn't load. |
| 4 | `land` / `finish done`: another request's landing holds the package. |
| 5 | `merge`: two merges have failed. |

## Callers

- The coordinator session (the `coordinator` skill); `src/launcher.c`'s start prompt names the skill.
- Claude Code's `StopFailure` hook (`limit --hook`), added by the editor with `--settings` while a fallback is configured; the developer (`! build/tools/request-queue switch`).
- `build/tools/stub-coordinator` (the coordinator's rules without Claude, for `build/tools/test-coordinator`), `organize <id>` after each `finish <id> done` included.
- The developer and `build/tools/test-coordinator`: `organize --package <dir> [--check]`.

## External programs

They are run exactly as the script ran them, so the fingerprint's bytes stay the same:

- `sha1sum`, for the package's files and the untracked code files: its output format, escapes included, is what `claim.txt` holds;
- `git` (`status`, `diff`, `ls-files`), for the code state.

`git` also keeps the map's history ([request-queue.md §4a](../request-queue.md#4a-the-maps-history-one-commit-and-one-patch-per-request)), always as an argument list (`git -C <dir> …`, no shell; the commit message as a file, `-F`): `init`, `status --porcelain`, `add -A`, `config` (`user.name` / `user.email`, to word a failed commit), `commit` (with `-c user.useConfigOnly=true`), `reset -q` (only to unstage after a failed commit), `rev-parse`, `ls-files`, `check-ignore`, `format-patch`, `diff-tree`, and `read-tree` / `add` / `write-tree` with `GIT_INDEX_FILE` set to a private index in the bundle. Landings add `worktree add` / `remove` / `prune`, `commit-tree`, `merge-tree --write-tree`, `merge-file --diff3`, `merge --ff-only`, `merge-base`, `cat-file` and `hash-object`; `build/linux/monolith --dump-scene` is the load check. It never commits, stages or resets in the main repo (a package tracked by it gets a patch only), and never pushes. Without git in `PATH` the history is skipped: `claim.txt` gets `map-repo none: git not found`, the claim prints `<id>: map history: none: git not found (no commit, no patch; install git)` and the finish `commit=none (none: git not found) patch=none`.

The final hash of the code state is computed in the program (`Sha1`) from the same bytes the script piped into `sha1sum`.
