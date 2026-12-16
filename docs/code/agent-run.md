# `tools/agent-run.c`: helper agents for OpenCode and Codex sessions

`build/tools/agent-run` lets a session of OpenCode or Codex work with helper agents, the way a Claude Code session uses its Agent tool: start one in the background, wait for it, continue it, stop it, give it a worktree of its own. The session runs it in its own shell. Built by `./build.sh --tools agent-run`; the design is in [ai-programs.md](../ai-programs.md).

## Usage

```
agent-run start <brief file> [--tier fast|default|heavy] [--dir <folder>] [--read-only] [--agent <name>]
agent-run list
agent-run wait <id> [--timeout <seconds>]
agent-run resume <id> <message file>
agent-run stop <id>
```

| Command | Does |
|---|---|
| `start` | queues a helper with the brief file's text as its first prompt and prints its id (`1`, `2`, ... per session). It runs at once unless 4 already run |
| `list` | one line per helper: id, state, tier, the folder it runs in, age, the first line of its reply |
| `wait` | waits until the helper's turn has ended, then prints its state (and why, when it isn't `done`), its final reply and the path of its files |
| `resume` | sends the message file's text as the helper's next turn, in the same session of the program. Only for a helper whose turn has ended |
| `stop` | ends the helper and everything it started (SIGTERM, SIGKILL after 2 seconds) and prints its state |

**How long `wait` waits** by default fits the calling program's shell tool: 25 seconds under Codex (its `exec_command` returns after 10 seconds, 30 at most with `yield_time_ms`, and the model would then have to poll), 100 seconds under OpenCode (its shell tool gives up after about 2 minutes). `--timeout` sets another.

Briefs and messages are files, never text on a command line. What a helper writes is data: control characters are removed before it is printed.

| Exit | Meaning |
|---|---|
| 0 | done (`wait`), or the command worked |
| 1 | failed or stopped (`wait`); refused (no session, a helper calling `start`, `--read-only` where it can't be held) |
| 2 | a usage error, an unknown id, a missing brief |
| 3 | `wait`: still queued or running after the timeout; wait again |

| Option | Meaning |
|---|---|
| `--tier` | the model: `MONOLITH_MODEL_FAST` / `_DEFAULT` / `_HEAVY`, else `MONOLITH_MODEL`, else none (the program's own; OpenCode then gets no free hosted model, [agentproc.md](agentproc.md)). Default: `default` |
| `--dir` | the folder the helper runs in: a checkout of the repo the session works in (the one of the folder `agent-run` is called in), such as a worktree the session made with `git worktree add`; where it lies doesn't matter. Any other folder is refused (exit 2): the guard, the prompts and OpenCode's agents come from the checkout. Default: the top of the git checkout `agent-run` is called in |
| `--read-only` | a helper that may only read: OpenCode's agent `readonly` in `.opencode/opencode.json` (read, glob, grep, skill; no shell, no edits), Codex's own sandbox `-s read-only`. A program that can't hold a helper to that refuses the option |
| `--agent <name>` | `.claude/agents/<name>.md` of the session's repo (the only copy; CRLF line ends are read too): its body goes before the brief, `model: haiku / sonnet / opus` picks the tier fast / default / heavy (an explicit `--tier` wins), and one whose `tools:` lack `Write`, `Edit` and `Bash` runs read-only. A file without readable front matter is refused. `--agent time-estimator` is the estimator |

A brief or message that holds a NUL byte is refused, as is a repeated option with a wrong value.

## Which session

The calling session is found in the shell: `OPENCODE_SESSION_ID` or `CODEX_THREAD_ID` (`sessionEnv` in the [table of programs](aiprogram.md)), together with the nearest process above `agent-run` that runs that program (its `comm`). Without both it refuses: a Claude Code session has its own Agent tool, and a person's shell has no session the helpers could belong to.

**Codex's sandbox** (`-s workspace-write`, how monolith opens Codex for a person): its shell is in a PID namespace of its own, so the session's process can't be seen, and it has no network, so a helper couldn't reach a model either. `agent-run` sees this (`CODEX_SANDBOX_NETWORK_DISABLED`, or a pid 1 that isn't an init) and says what to do: run the command outside the sandbox, with `sandbox_permissions: "require_escalated"` and `prefix_rule: ["build/tools/agent-run"]`, which Codex asks the developer once to approve. Such a command sees the real process tree and has the network (checked with Codex 0.177.3 through its app server, the approval given there); it still has `CODEX_SANDBOX_NETWORK_DISABLED=1`, which the supervisor takes out of the helpers' environment. The session's id is the key of its folder. The program file is the one `MONOLITH_AI_PROGRAM` names (tests), else that process's own (`/proc/<pid>/exe`), else the one in `PATH`.

## The supervisor

The helpers outlive the shell command that started them, but not the session. The first `start` (or `resume`, or `wait` on a queued helper) starts one **supervisor** per session, `agent-run supervise <folder> <pid> <start time> <program> <file>`, in a session of its own (`setsid`, forked twice), so the end of the tool call doesn't end it. It holds none of the calling shell's descriptors (everything above 2 is closed), and the keepers and helpers below it get only their three streams. It keeps what the `start` that launched it gave it: the session's pid and start time (in memory, never read back from a file a helper could write), the program's file and the environment, so `MONOLITH_AI_PARALLEL`, `MONOLITH_AI_TIMEOUT`, `MONOLITH_AI_IDLE` and the models are that `start`'s while it runs. It runs each helper's turns with [`agentproc.h`](agentproc.md): a keeper between it and the program, the guard's proof file, every turn's files in the helper's folder. It holds a write lock (`fcntl`) on `<folder>/lock` while it lives; keepers don't inherit it.

It ends

- **when the session's process is gone** (its pid and start time, looked at 5 times a second): every helper and everything below it is ended, and what was queued becomes `stopped` ("the calling session ended"). This takes about 2 to 3 seconds;
- **when nothing is queued or running**: the next `start` or `resume` starts a new one. (Before it ends it lets go of the lock and looks once more, so a helper queued meanwhile isn't left without one.) So `stop` of the last helper also ends it;
- on SIGTERM, SIGINT or SIGHUP, like the first case.

Killed with SIGKILL, its keepers end the helpers at once. A helper still `running` without a supervisor (none holds the lock) is then set to `failed` ("its supervisor ended while it ran") by whichever comes first: `wait`, `list`, `resume`, `stop` or the next supervisor.

**Old sessions:** when a supervisor starts, every other session's folder whose helpers have all ended, the last more than 7 days ago, goes to the trash (`gio trash`; its log says which). `test-agent-run` points `XDG_DATA_HOME` into its own folder, so the trash it checks is its own.

**OpenCode without `--standalone`:** with `opencode run` the helpers were seen to end with the session, as with `--standalone`. Not tested: the full-screen interface, whose shell commands may run in OpenCode's background service, which lives on after the session; there the helpers would end only with `stop` or with the service.

## A helper

The same program as the session, through the table of programs, with the request runner's arguments (`AiRequestArgs`, or `AiReadOnlyArgs` for a reader): the same guard, and a command without its line in the proof file stops it. Its prompts are the ones every session gets: `AGENTS.md` and its program's own, which load by themselves in the folder it runs in (worktrees too). Its environment is the session's (the supervisor's), plus what `agentproc.h` adds and `MONOLITH_AGENT_RUN_WORKER=1`, without the session's id variables. With that variable set, or with an `agent-run` process (its keeper, its supervisor) above it, `start` and `resume` refuse: a helper can't start helpers.

- **Limits:** at most 4 run at once (`MONOLITH_AI_PARALLEL`); more wait as `queued`. Each turn has the request runner's limits ([request-runner.md](request-runner.md)): `MONOLITH_AI_TIMEOUT` minutes in all (default 60), `MONOLITH_AI_IDLE` minutes without a sign of life (default 10; the clock stands still while a shell command runs). Both make it `failed`.
- **Codex's hook:** before each turn Codex is asked for `hooks/list` (as the runner does, `AgentCodexTrusted`); when monolith's guard isn't trusted the helper fails with the runner's text. A worktree's project hooks are the main checkout's to Codex (checked with Codex 0.177.3), so trusting them once covers every worktree.
- **States:** `queued`, `running`, `done` (the program ended normally), `failed` (an error it reported, a non-zero exit, a check of the guard, a time limit, an untrusted hook), `stopped` (`stop`, or the session ended).

**What stays open.** A Codex reader (`-s read-only`) runs its shell commands through the guard (the proof file has their lines) and its sandbox refuses every write, but Codex's JSON output doesn't report those commands, so the proof check has nothing to compare there. An OpenCode reader has no shell tool at all.

## Files

`build/agent-run/<session key>/` of the main checkout, also when `agent-run` runs in a worktree (gitignored; it survives a restart, a supervisor doesn't). `MONOLITH_AGENT_RUN_DIR` names another folder (tests).

| File | Content |
|---|---|
| `lock`, `supervisor.log` | the supervisor's lock, and its stderr |
| `<id>/brief.txt` | the first prompt: the agent's body and the brief |
| `<id>/settings` | tier, model, folder, read-only, agent, start time |
| `<id>/state`, `<id>/why.txt`, `<id>/reply.txt` | the state, why it isn't `done`, the last turn's final reply |
| `<id>/<n>-prompt.txt`, `-output.jsonl`, `-errors.txt`, `-guard.txt` | each turn's files ([agentproc.md](agentproc.md)) |
| `<id>/session-id`, `<id>/next.txt`, `<id>/next.sent` | the program's session id; a message `resume` left; the last one sent |
| `<id>/stop`, `<id>/stop.handled` | a stop `stop` asked for; one that was carried out (so a later `resume` isn't stopped by it) |
| `<id>/codex-hooks.jsonl`, `<id>/codex-hooks.err` | Codex's answer to `hooks/list` before the last turn |

Helpers can write these files. What `list` and `wait` print from them is cleaned, and a state that isn't one of the five words shows as `unknown`.

## Tests

`build/tools/test-agent-run` (`tools/test-agent-run.c`, about a minute) runs it on [`stub-agent`](stub-agent.md) in both output formats. A session there is a bash under the program's name (a link named `opencode` or `codex`) that runs the test's commands, in a small git repository of its own with worktrees for `--dir`. It covers start, list, wait (done, failed, timeout), resume, stop, a helper that dies, one that runs a command the guard never saw, one that tries `start` (with and without `MONOLITH_AGENT_RUN_WORKER`), the limit (5 started: 4 run, 1 waits), the reader's and `--agent`'s arguments, an untrusted Codex hook, Codex's 25-second `wait`, `--dir` outside the repo, a NUL in a brief, a repeated wrong `--tier`, CRLF and missing front matter in an agent file, cleaned bookkeeping, the end of the session (all helpers, their children and the supervisor gone), a supervisor killed with SIGKILL (its helper gone; `list`, `wait`, `stop` and `resume` see `failed`, and `wait` writes it), descriptors of the calling shell (none reach the supervisor or the keepers), and which old session goes to the trash. The real programs were tried against [`stub-model`](stub-model.md) in a scratch clone: a session started by hand made two worktrees, ran a helper in each that changed and built a tool, merged both, ran a unit test and got a table from `--agent time-estimator` (OpenCode 2.5.0, Codex 0.177.3 also in its "code mode").
