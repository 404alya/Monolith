# `tools/stub-agent.c`: an AI program without an AI

`build/tools/stub-agent` stands in for `opencode` or `codex` in tests of the [request runner](request-runner.md) and of [`agent-run`](agent-run.md): `MONOLITH_AI_PROGRAM=build/tools/stub-agent`. No model, no network, no window. Built by `./build.sh --tools stub-agent`.

| Arguments | It plays |
|---|---|
| `run …` (`--session <id>`: the next turn) | OpenCode, and writes its JSON events |
| `exec …` (`resume <id>`) | Codex, and writes its JSON events |
| `mcp list` | Codex's list of MCP servers, with two in it |
| `app-server` | Codex's answer to `hooks/list`: the guard's hook, `trusted`, or `untrusted` while `<requests>/stub-untrusted` exists |

It finds the bundle in the prompt on stdin, has one harmless command allowed by the real guard (`run-sh.o --hook`, so the proof file is the guard's own), works `MONOLITH_STUB_WORK` seconds (default 1), writes `result.md` and replies `DONE`. Markers in the bundle's prompt change that:

| Marker | Effect |
|---|---|
| `[edit]` | adds a line to `stub-edit.txt` in the request's work copy (the `work` line of `claim.txt`; the package when there is none). Two at the same time on one package conflict there |
| `[parts:<k>]` | `k` turns, each with a file `stub-part-<i>.txt`; all but the last write a line to `parts.md` and reply `PART:` |
| `[merge-ask]`, `[merge-fail]` | how the merge session of this request ends: `QUESTION` until its prompt holds the answer, or `FAILED` |
| `[give-up]` | writes `result.md` as usual, but replies `FAILED:` |
| `[ask]` | a question first (with an escape sequence in it) |
| `[code]` | writes `needs-code.md` (with an escape sequence in line 1) and replies `NEEDS-CODE`; approved, it changes `src/engine.c` in `MONOLITH_CODE_REPO`; denied, it changes no code and its `result.md` starts with `Not done:` |
| `[nofile]`, `[again]` | with `[code]`: no `needs-code.md`; `NEEDS-CODE` again after a denial |
| `[break]`, `[breakfix]` | breaks the map; with `fix` the next turn repairs it |
| `[flicker]`, `[flickerfix]` | adds two surfaces that z-fight; likewise |
| `[chatty]`, `[noresult]` | a reply outside the rules, with or without `result.md` |
| `[wrapped]` | a command the model wrote with the guard around it |
| `[quiet]` | a command that runs for 4 seconds without output |
| `[offline]` | only ever tries to reach its server |
| `[nomodel]`, `[wrongmodel]` | ends with the program's error for no model, or a wrong name |
| `[moved]`, `[mcp]` | Codex's report of a moved file, or of a call to an MCP server |
| `[die]` | is killed before it replies |
| `[hang]` | never ends; its children ignore SIGTERM, and one leaves its session. Their pids: `<bundle>/stub-pids` |
| `[unproved]` | reports a command the guard never saw (it doesn't run it) |
| `[delete]`, `[outside]` | reports a file deleted, or changed outside the repo (it touches none) |

**A merge session** (a prompt that asks for `MERGED`): it keeps both sides of every file in `landing.txt`, writes `merge.md` and replies `MERGED:`.

**A helper's brief** (a prompt that names no bundle, from `agent-run`): its markers are in the brief or the message, its files go into the folder it runs in, and it replies `Stub helper brief-<pid> done: <first line of the prompt>` (`resumed:` on a later turn) with an escape sequence in it. `[die]`, `[hang]`, `[quiet]`, `[unproved]` work as above; `[fail]` ends with the program's own error; `[start]` runs `agent-run start` itself and adds its status and output to the reply.

While `<requests>/stub-logged-out` exists, every run ends with a login error. `MONOLITH_STUB_AGENT_LOG=<file>` gets a line per run: its arguments, the environment a session is given (`worker=` is `MONOLITH_AGENT_RUN_WORKER`), and the prompt.
