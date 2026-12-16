# `tools/agentproc.h`: one session of an AI program

`tools/agentproc.h` starts, reads, resumes and stops one session of an AI program that runs without a person. It is header-only, used by [`request-runner`](request-runner.md) and [`agent-run`](agent-run.md), on `tool.h` and the table of programs (`src/aiprogram.h`).

## Use

```c
AgentSession s = { .program = program, .path = file, .folder = folder, .dir = root, .model = "", .readOnly = false };
AgentStart(&s, prompt);             // a new session; again later: the next turn of the same one
while (!AgentPoll(&s)) ...;         // a few times a second; true: ended, and all its output is read
s.report.reply, s.report.error, s.fault, s.proc.status
AgentSessionFree(&s);
```

`readOnly` starts a helper that may only read (`AiReadOnlyArgs`, [aiprogram.md](aiprogram.md)) instead of a request session.

`AgentProc` below it is one process of any kind (the runner's checks use it): `AgentProcStart`, `AgentProcEnded`, `AgentProcStop`. Nothing here waits.

## The folder

Each session has a folder of its own. For a request it is `<bundle>/session/`. Every turn adds four files, numbered from 1:

| File | Content |
|---|---|
| `<n>-prompt.txt` | the prompt, given to the program on stdin |
| `<n>-output.jsonl` | its raw output |
| `<n>-errors.txt` | its stderr |
| `<n>-guard.txt` | the proof file: what the guard allowed and refused |

## Its environment

The caller's, plus `AI_AGENT=1`, `MONOLITH_GUARD_PROOF=<the proof file>` and, for OpenCode, `OPENCODE_DISABLE_CLAUDE_CODE=1`: its skills then come only from `.agents/skills`, and the developer's private ones are not offered. When no model's name is passed, OpenCode also gets `OPENCODE_DISABLE_FREE_MODELS=1`: without it, it picks a free hosted model by itself and sends the request there.

Codex's MCP servers are turned off on its command line (`AiServersOff`, [aiprogram.md](aiprogram.md)).

## The guard's proof

The guard writes `allowed<TAB><command>` (backslash, tab and newline escaped) before a command runs. `AgentPoll` compares this with the commands the program reports. Each needs an unused line of its own. Codex shows a command with the guard around it; the inner command and the whole both count, because the guard leaves a command alone that the model had already wrapped. One without it, a file deleted or moved outside `/tmp` and the scratch folder, a file changed outside `dir`, the scratch folder and `/tmp` with the program's own tools, or a call to an MCP server sets `fault` and stops the session. This happens after the fact: it catches a guard that isn't there, it doesn't replace it. It also isn't proof against a session that writes into the file itself.

## Is it doing something?

`active` is the time of its last sign of life. While a shell command runs (`running`), it is always now: Codex reports when a command starts and ends; OpenCode only reports the end, so there the guard's `allowed` line is the start. A `Reconnecting...` is no sign of life; it is kept in `notice` until something else happens.

A changed file is looked for as soon as its change is reported as made. A command that removes the file within the runner's next look (0.2 seconds) would be taken for a move.

## Nothing outlives the caller

A process group and `PR_SET_PDEATHSIG` reach only the program itself. A shell it started in a group of its own, or a server it detached, would go on editing a map. So `AgentProcStart` puts a small process of its own in between, the **keeper**:

- it is the parent of every orphan below it (`PR_SET_CHILD_SUBREAPER`), so nothing can leave its tree;
- it learns when the caller dies, SIGKILL included (`PR_SET_PDEATHSIG`), and then kills everything below it at once: the next runner may look at the map at any moment;
- on `AgentProcStop`, and for what is left when the program has ended, everything gets SIGTERM and after 2 seconds SIGKILL;
- it ends when nothing below it is left, with the program's exit status.

What a session asks another service to start (a D-Bus daemon, `gvfsd-trash`) isn't below it and stays.

## Codex and its hook

`AgentCodexTrusted(program, dir, folder)` asks Codex (`codex app-server`, `hooks/list`; no model is called) whether monolith's guard hook would run in `dir`: listed, enabled and `trusted`, from `.codex/hooks.json` of the repo, of `dir` or of the main checkout (Codex gives a worktree the main checkout's project hooks). Its answer goes to `<folder>/codex-hooks.jsonl`. The runner and `agent-run` ask before every turn of a Codex session.
