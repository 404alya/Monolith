# `tools/stub-agent.c`: an AI program without an AI

`build/tools/stub-agent` stands in for `opencode` or `codex` in tests of the [request runner](request-runner.md): `MONOLITH_AI_PROGRAM=build/tools/stub-agent`. No model, no network, no window. Built by `./build.sh --tools stub-agent`.

| Arguments | It plays |
|---|---|
| `run …` (`--session <id>`: the next turn) | OpenCode, and writes its JSON events |
| `exec …` (`resume <id>`) | Codex, and writes its JSON events |
| `mcp list` | Codex's list of MCP servers, with two in it |
| `app-server` | Codex's answer to `hooks/list`: the guard's hook, `trusted`, or `untrusted` while `<requests>/stub-untrusted` exists |

It finds the bundle in the prompt on stdin, has one harmless command allowed by the real guard (`run-sh.o --hook`, so the proof file is the guard's own), works `MONOLITH_STUB_WORK` seconds (default 1), writes `result.md` and replies `DONE`. Markers in the bundle's prompt change that:

| Marker | Effect |
|---|---|
| `[edit]` | adds a line to `<package>/stub-edit.txt` |
| `[ask]` | a question first (with an escape sequence in it) |
| `[code]` | `NEEDS-CODE` first, then changes `src/engine.c` in `MONOLITH_CODE_REPO` |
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

While `<requests>/stub-logged-out` exists, every run ends with a login error. `MONOLITH_STUB_AGENT_LOG=<file>` gets a line per run: its arguments, the environment a session is given, and the prompt.
