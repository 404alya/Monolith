# `tools/request-runner.c`: the request queue without a coordinator session

`build/tools/request-runner <requests folder>` runs the request queue for every AI program but Claude Code ([ai-programs.md](../ai-programs.md)). It sits in the coordinator's terminal, under the same lock, and does what the coordinator session does for Claude: it starts the oldest request with `ready=yes` while `request-queue load` says `working` < `suggest` ([request-queue.md §4b](../request-queue.md#4b-requests-on-one-map-in-parallel-work-copies-and-landing)), one session of the AI program per request, several on one map package at the same time, shows questions and code changes that wait for approval, and changes state only through [`request-queue`](request-queue.md). Because the rules are fixed, no model is needed for them. Built by `./build.sh --tools request-runner`.

## What it needs

| Needed | When it is missing |
|---|---|
| `MONOLITH_AI` names a program other than `claude`, and the program is found | exit 1, the message naming the file or every name and folder tried |
| The three prompts for sessions (a request: the section's first `text` block; an organize request and a merge: the block after the line that starts with `**The organize prompt**` / `**The merge prompt**`), the paragraph after `**The going on paragraph**`, and the sentence that replaces "Do not change code" for a code request, in `.claude/skills/coordinator/SKILL.md` §7 (the only copy) | exit 1, nothing started |
| `gio` (sessions delete only with `gio trash`) | exit 1 |
| The coordinator lock: held by the editor's wrapper, whose pid is in `.coordinator/pid` and which is this program's parent; started by hand, the runner takes the lock itself | exit 1 when another coordinator has it |

`stop` ends it with exit 0. A wrong argument: exit 2.

## What it types on the terminal, and what you can type

Each request has a number, in the order the runner saw them (not the editor's numbers).

| Typed | Effect |
|---|---|
| `status` | the open requests and what each is doing |
| `pause` / `resume` | start nothing new / go on: runs `request-queue pause` / `resume`, so the editor and the chat session see it. `resume` also ends a hold (below), but not a `stop` |
| `stop` | start nothing new; the runner ends when the claimed requests have. On hold it waits only for sessions that still run; the next runner takes up the rest |
| `cancel <n>` | cancels a request, as CTRL+K in the editor does |
| `answer <n> <text>` | answers a question. With one open question, any line that isn't a command is its answer |
| `approve <n>` | lets a request change the code; it goes on once it runs alone |
| `deny <n> [text]` | it goes on without the code change; the text reaches the session |

**The chat session** ([request-queue.md §5c](../request-queue.md#5c-the-chat-session)) reaches the runner through the queue, read with the listing once a second: `answer=yes` on a request that asked answers its session with the text below line 1 of `answer.md`, as a typed `answer <n> <text>` (`[n] <slug>: answered from the chat session`); `decision=approved` / `denied` decides as a typed `approve <n>` / `deny <n> <text>` (`… approved from the chat session` / `… denied from the chat session`, the words below line 2 reaching the session); the pause file sets the pause (`Paused (by the pause file): …`, `Resumed (by the pause file): …`). A typed answer or decision before it wins. Text from those files is data, cleaned like any other.

A bare `yes` approves nothing: an approval always names its request. Text from questions, `needs-code.md`, results and errors is data: control characters are removed before it is printed. When stdin isn't a terminal and ends, the runner goes on without it.

**Desktop notes.** The sessions have no terminal, so the runner says when the developer is needed: `notify-send "monolith" "<text>"` when a question or a code change waits, when nothing new starts because of an error (login, usage limit, no connection, no model), and when Codex doesn't run the guard. The text is fixed, plus at most the bundle's slug. `MONOLITH_NOTIFY` names another program; empty turns the notes off. A missing program is ignored, one that hangs is ended after 5 seconds, and the runner never waits for it.

## One request

1. **Claim** (`request-queue claim`), which makes the request's work copy, then a `--dump-scene` of the copy as it is (`session/scene-before.txt`). The checks below look at the copy too. A package without a copy is edited in place, one request at a time.
2. **Session** ([agentproc.md](agentproc.md)), in the repo root, with the prompt of the skill's §7 on stdin (`<copy>` and `<package>` filled in; without a copy the paragraphs that start with `Your copy: ` and `If the request has separable steps` are left out; with landed parts the going on paragraph comes before `Your final reply`), on the listing's `agent-model=`.
3. **The reply**: the last line counts, else the first; `**` and similar marks don't matter.

| Reply | What happens |
|---|---|
| `FAILED` | `failed`: nothing (more) goes into the map; its `result.md` stays |
| `DONE`, or anything outside the rules | by `result.md`: there, the checks below and then `done`; missing, `failed` |
| `PART` (from a request with a copy that isn't an organize or code request) | the checks, then `request-queue land`: the part goes into the map, and the session is resumed in its copy, which then holds the map as it is now. Its line in `parts.md` is written from the reply when the session forgot it |
| `QUESTION` (with a `question.md`) | state `question`, line 1 on the terminal; the answer goes to the resumed session through stdin |
| `NEEDS-CODE` | state `approval`, line 1 of `needs-code.md` on the terminal (without the file, the reply becomes it); newer requests go on ([request-queue.md §5b](../request-queue.md#5b-code-changes-need-the-developers-approval)). `approve`: `claimed`, nothing new starts, resumed with code allowed once no other request is open (other approved ones that wait don't count; the oldest goes first). `deny`: resumed at once, told to change no code; its result is checked as any map request's, without a build. `NEEDS-CODE` again after that: by `result.md`, else `failed` |
| the program ends with an error | `failed`, with the program's own message on line 1 (the error it reported, else the last line of its stderr) |

**The hold.** An error that the next request would run into as well also holds the queue: nothing new starts until `resume`, and the terminal says what to do. These are a login error, a usage limit, a server that can't be reached, and no model at all (OpenCode without `MONOLITH_MODEL*` and without one in its own configuration). A wrong model *name* doesn't hold, since it may be one tier's only; line 1 then says to check `MONOLITH_MODEL*`.

4. **Checks** of what changed since the claim:

| Changed | Check |
|---|---|
| code, by an approved request (it runs alone) | `./build.sh` ends without an error and without `warning:`. The changed sources under `src/`, `runtime/` and `submodules/mr3d/` get a new time first, so they are compiled again: the session has usually built them already, and the compiler warns only about what it compiles |
| the map, or the code | the map loads (`--dump-scene`), then `check_zfight.py <after> --before <before>` finds no new pair |

A fault: the session is resumed **once** with the check's output. A second one: `failed`, the output in `result.md`; the map never gets the change (it is in `unlanded.patch`; without a copy it stays in the package), and a code change is taken back with `git apply -R` and the bundle's `code.patch`. A check that can't run (`check_zfight.py` exit 2, no `python3`, no dump from before) is noted in `result.md` and doesn't fail the request. A check that takes longer than 10 minutes counts as one that can't run, except the build, where it is a fault. For `check_zfight.py` that time includes waiting for other runs of it on a large map: one run with `--before` or `--area` at a time (seconds each), beside one run over a whole map. Code that changed under a request that does *not* run alone is the developer's own work: only noted, since a build there would disturb the other requests.

5. `finish done`, which lands the change, then `request-queue organize <id>`, as the coordinator does.

**When it doesn't land.** Exit 4 (another request's merge holds the map): the same command again every second. Exit 3 (a conflict, or the merged map doesn't load): `request-queue merge <id>` and a **merge session**, a fresh one on the heavy model with the skill's third prompt, its files in the bundle's `merge/`. It doesn't count towards the requests at once. `MERGED`: the same command again. `QUESTION`: asked like any question, while other requests land; after the answer the landing starts over, and the next merge session's prompt holds the answer. Anything else is a failed merge; after two the request is `failed` and its change is in `unlanded.patch`.

**A session is stopped at once** and its request fails when

- a command it reports has no line in its proof file, so it didn't go through the guard;
- it deleted a file outside the scratch folder, or changed one outside the repo, the scratch folder and `/tmp`, with its own file tools, or a file it changed is gone right after (Codex reports a move as a change of the old path, without the new one);
- it called a tool of an MCP server;
- it runs longer than `MONOLITH_AI_TIMEOUT`, or does nothing for `MONOLITH_AI_IDLE`. While a shell command runs, the idle clock stands still, however long and quiet it is. `Reconnecting...` and the like count as nothing; the first one is shown on the terminal, and a session that ends this way holds the queue. Each turn of a session counts on its own.

## Codex and its hook

Codex skips a hook that isn't trusted, without a word. Before every turn the runner asks `codex app-server` for `hooks/list` (no model is called) and goes on only when the project's own `PreToolUse` hook from `.codex/hooks.json`, the one that runs `run-sh.o --hook codex`, is listed, enabled and `trusted`. Otherwise the request stays queued and the terminal says what to do: open `codex` in the repo once, trust the project, type `/hooks` and trust monolith's hooks, then type `resume` here. There is no switch that turns this off. The app server ends without an answer when its stdin ends, so the runner keeps the pipe open until the answer is there.

## When the queue can't write

Every change of state is checked on disk and tried twice. If the end of a request can't be written, the terminal says so and the request stays open, with its package taken; the runner tries again every 30 seconds and on `resume`. If only `question`, `approval` or the `claimed` after an answer can't be written, it says so and goes on. An approval or denial that can't be recorded doesn't count: the request still waits, and the terminal says to type it again.

## When the runner ends

However it ends, its sessions and everything they started are killed ([agentproc.md](agentproc.md)). The next runner's `request-queue start` recovers the claimed requests ([request-queue.md §4](../request-queue.md#4-recovery)). One that already had a `result.md` is landed and becomes `done`, with a line saying that it was not checked; when that takes a merge, the new runner starts it. One that was still at work runs again from a fresh copy; parts that had landed stay.

## Environment

| Variable | Use |
|---|---|
| `MONOLITH_AI` | the AI program (`opencode`, `codex`) |
| `MONOLITH_AI_PROGRAM` | another file for it (tests: [stub-agent.md](stub-agent.md)) |
| `MONOLITH_AI_PARALLEL` | the most requests that work at once (`request-queue`'s, default 6); how many of them start is `load`'s `suggest` |
| `MONOLITH_AI_TIMEOUT` | minutes one turn may take (default 60; fractions allowed) |
| `MONOLITH_AI_IDLE` | minutes without a sign of life, shell commands not counted (default 10) |
| `MONOLITH_NOTIFY` | the program for desktop notes (default `notify-send`; empty: none) |
| `MONOLITH_CODE_REPO` | tests only: the repository whose `build.sh` is run |

It sets `AI_AGENT=1` for everything it starts, so monolith refuses to open a window.

## Files

In the bundle, besides the queue's own: `merge/` with the merge sessions' files, `session/` with each turn's files ([agentproc.md](agentproc.md)), `scene-before.txt`, `scene-after.txt`, `build-log.txt`, `zfight-log.txt`, and the dumps' `-log.txt`. In `.coordinator/`: `codex-hooks.jsonl`, Codex's last answer.

Tested by [`test-coordinator`](test-coordinator.md), sections 12 and 14.6.
