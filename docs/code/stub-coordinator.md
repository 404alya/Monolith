# `tools/stub-coordinator.c`: a fake request coordinator

`tools/stub-coordinator.c` is a fake request coordinator for tests: no Claude, no window. It is built by `./build.sh --tools stub-coordinator` into `build/tools/stub-coordinator`. It replaced `tools/stub-coordinator.sh` (2026-11-13). Overview of all the tools: [architecture.md §8](../architecture.md#8-tools).

## How it is used

The editor starts it in place of `claude`, with

```
MONOLITH_CLAUDE=build/tools/stub-coordinator
MONOLITH_TERMINAL=build/tools/stub-terminal
MONOLITH_STUB_RUN=<log>
```

(see `build/tools/test-coordinator`, [test-coordinator.md](test-coordinator.md)). It ignores its arguments.

## The scheduling rules

It applies the scheduling rules of the coordinator skill (`.claude/skills/coordinator/SKILL.md`, §4) through `build/tools/request-queue` ([request-queue.md](request-queue.md)), so the tests exercise the real queue:

- The oldest row with `ready=yes` starts while `load` says `working` < `suggest`; the listing and `load` are read again after each claim ([request-queue.md §4b](../request-queue.md#4b-requests-on-one-map-in-parallel-work-copies-and-landing)). A worker edits the row's `work=` copy, or the package when it has none.
- A worker's end runs `finish <id> done`, a part's `land <id>`. Exit 4: the same command again on the next pass. Exit 3: `merge <id>` and a merge agent, a child process too; `MERGED` runs the landing's command again, `FAILED` a second merge, and exit 5 `finish <id> failed`. A merge agent doesn't count towards the requests at once.
- A code request runs alone: it starts only when nothing else runs, and while it waits or runs nothing newer starts.
- A request that replied `NEEDS-CODE` (`[needs-code]`) goes into `approval` and waits for an answer, with its package taken and nothing else held back. Approved, it is a waiting code request and goes on once no other bundle is open but ones that wait for the same (the oldest first); denied, it goes on at once.
- Nothing new is claimed while the listing's first line is `paused=yes` ([request-queue.md §5c](../request-queue.md#5c-the-chat-session)); running ones go on.
- A `question` bundle with `answer=yes` (the chat session's `answer`) is set `claimed` and its worker resumed (`answered <id>`). An `approval` bundle with `decision=approved` / `denied` is approved or denied by that word, as for the `stub-approve` / `stub-deny` files.
- After every `finish <id> done` (a worker's `result.md`), the organize step ([request-queue.md §5a](../request-queue.md#5a-organize-requests-map-files-that-grow-too-large)): `request-queue organize <id>`, which makes an organize bundle when a map-text file of the package grew over the limit and checks on its own that the bundle is done and not itself an organize bundle. Never after a cancel. The organize bundle is then scheduled like any bundle of its package (it is queued, its `package=` is the package's); its "work" is the same as an edit bundle's (its prompt has no marker).

These rules are kept in step with the skill (the `large-engine-work` skill, §5): when the skill's rules change, this program changes with them.

## Workers

A "subagent" is a child process that sleeps `$MONOLITH_STUB_WORK` seconds and writes `result.md`. Markers in the prompt:

| Marker | Effect |
|---|---|
| `[code]` | A request that asks for code from the start: claimed with `claim <id> code`, no approval. |
| `[needs-code]` | The worker writes `needs-code.md` instead of a result. The answer is a file a test makes in the bundle: `stub-approve` (the next worker adds a line to `<MONOLITH_CODE_REPO>/src/engine.c` when that variable is set, then `result.md`) or `stub-deny` (`result.md` with `Not done:`, no code). Without one it waits. |
| `[question]` | The worker writes `question.md` and the bundle goes to `question` (`question <id>`); an answer (`answer=yes`) resumes it and the next worker writes `result.md`. |
| `[edit]` | The worker appends to `stub-edit.txt` in its copy right after the claim. Two of them on one package at the same time conflict there. |
| `[brief]` | It appends a line to the end of `MAP.md` (merged without an agent). |
| `[box:<n>]` | It replaces the line `# slot <n>` of the main map with a box and `# <id>`. Two with the same `n` conflict. |
| `[id:<k>]` | With `[box:<n>]`: the box gets `id <k>`. Two with the same `k` merge, but don't load. |
| `[parts:<k>]` | `k` turns: turn `i` fills slot `n + i - 1` and, but for the last, writes a line to `parts.md` and is landed. |
| `[merge-ask]` | The merge agent of this request writes `question.md`, until there is an `answer.md`. |
| `[merge-fail]` | The merge agent of this request fails. |

Without the last two, a merge agent keeps both sides of every conflict; when the merged map didn't load, it takes the `id` off this request's own box.

A cancel file stops the worker and finishes the bundle as cancelled.

## Output

On stdout, which the stub terminal appends to its `MONOLITH_STUB_RUN` file: one line per event, with the time of day in milliseconds.

```
HH:MM:SS.mmm stub-coordinator: started (pid <pid>), args: <count>
HH:MM:SS.mmm stub-coordinator: account=<MONOLITH_ACCOUNT or -> config=<CLAUDE_CONFIG_DIR or -> prompt-account-line=yes|no
HH:MM:SS.mmm stub-coordinator: --settings <json>          (only when it was given --settings)
(request-queue start's own output)
HH:MM:SS.mmm start <id> <package>[ [code]]
HH:MM:SS.mmm approval <id> (needs a code change)
HH:MM:SS.mmm approved <id> | denied <id>
HH:MM:SS.mmm question <id> | answered <id>
HH:MM:SS.mmm resume <id> [code]                            (approved, now alone)
HH:MM:SS.mmm end <id>
HH:MM:SS.mmm organize <id>: organize: <new-id> <package> | organize: not needed (<why>)   (after every end)
HH:MM:SS.mmm Organizing <package>: <n> file(s) over <limit> lines (CTRL+K to cancel).   (when it made one; a main file raised by main-cap: its limit; files with different limits: "over their line limits")
HH:MM:SS.mmm part <id> landed
HH:MM:SS.mmm landing <id>: exit <n>                         (not landed: 1, 3 or 4)
HH:MM:SS.mmm merge <id> start
HH:MM:SS.mmm merge <id>: MERGED | FAILED | QUESTION
HH:MM:SS.mmm failed <id> (two merges failed)
HH:MM:SS.mmm cancelled <id>[ (queued)]
HH:MM:SS.mmm wait <id> (code request: waits until it is alone)
HH:MM:SS.mmm stub-coordinator: usage limit reached (account <label>)
```

`request-queue`'s error messages (stderr) land there too.

## Environment

| Variable | Use |
|---|---|
| `MONOLITH_STUB_WORK` | Seconds a worker "works" (default 3; fractions allowed, like `sleep`'s). |
| `MONOLITH_REQUESTS_DIR` | The requests folder (also read by `request-queue`); default `<repo>/requests`. |
| `MONOLITH_STUB_LIMITED` / `MONOLITH_STUB_COORD_LIMIT` | The usage limit (the coordinator skill §6a): when its `MONOLITH_ACCOUNT` (`main` when unset) is in the comma-separated `MONOLITH_STUB_LIMITED`, `MONOLITH_STUB_COORD_LIMIT` seconds after its start it stops its workers, runs `request-queue limit --hook` with a StopFailure JSON on stdin (written to `<requests>/.coordinator/stub-hook.json`), and then only waits, holding the lock, as a session at its limit does, until it is killed. |

## Running and exit status

It runs until it is killed: the tests send SIGTERM to its process group, which ends its workers too. Exit status 1 when `build/tools/request-queue` is not built (with a message saying how to build it).
