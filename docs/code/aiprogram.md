# `src/aiprogram.c`: the table of AI programs

Everything that differs between the AI programs monolith can start (`MONOLITH_AI=claude|opencode|codex`): how each is found, its argument lists, what its output says, its prompt files. The design and the setup are in [ai-programs.md](../ai-programs.md).

Plain C on libc. The editor compiles it ([launcher.md](launcher.md), [classifier.md](classifier.md)); a tool includes the `.c` file itself. Linux only: left out of the view-only build (`nob.c`). The formats were checked against OpenCode 2.5.0 and Codex 0.177.3.

Claude Code's command lines are not here: they stay in `launcher.c` and `classifier.c`, and the argument functions refuse `claude` (`AiArgs.failed`).

## The table

`AI_PROGRAMS`, one `AiProgram` per program:

| Field | Meaning |
|---|---|
| `name`, `title` | the value of `MONOLITH_AI` and the folder `prompts/<name>/`; the name in texts for people |
| `command`, `alt`, `home`, `pathEnv` | how `AiFind` finds it: the file `pathEnv` names, else `command` in `PATH`, then `alt` (`opencode2`, OpenCode only), then `$HOME/<home>`. A candidate counts only if it is a regular executable file and runs `--version` with exit status 0; one that doesn't is skipped, and the walk goes on to the next `PATH` folder (a broken npm shim is skipped this way). A `pathEnv` that names no program is an error, not a reason to look further |
| `tierModels` | the models of the fast, default and heavy tier without `MONOLITH_MODEL_*`. Only `claude` has some; the others use the model of their own configuration |
| `startsReported` | its output says when a shell command starts (Codex); OpenCode only reports one that has ended |
| `runner` | its requests go through `build/tools/request-runner` instead of a coordinator session |
| `sessionEnv` | the variable the program sets in its sessions' shells, to the session's id (`OPENCODE_SESSION_ID`, `CODEX_THREAD_ID`): how [`agent-run`](agent-run.md) finds the calling session. NULL for `claude` |

`AiCurrent()` is the program `MONOLITH_AI` names: `claude` when unset or empty, NULL for a name that isn't in the table.

`AiNotFound` is the sentence for people when `AiFind` finds nothing: the file `pathEnv` names is not an executable file, or it lists every `command`, `alt` and `home` candidate tried (a file that doesn't run `--version` doesn't count) and says to install it or set `pathEnv`.

**A fourth program** needs an entry here, a branch in the three argument functions and in `AiReadLine`, its prompt folder, and a guard that blocks when it fails.

## Argument lists

| Function | For | OpenCode | Codex |
|---|---|---|---|
| `AiRequestArgs` | one request without a person; prompt on stdin, events on stdout | `run --standalone --format json --auto --agent request` | `exec --json -s danger-full-access` + the limits below |
| `AiReadOnlyArgs` | the same for a helper that may only read ([agent-run.md](agent-run.md)) | `… --agent readonly` (read, glob, grep, skill) | `exec --json -s read-only` + the limits below |
| `AiInteractiveArgs` | a session in a terminal | `mini --standalone --prompt …` | `-s workspace-write -a on-request` |
| `AiClassifyArgs` | the classifier: one answer, no tools | `run … --agent classify --title classify` | `exec --json --ephemeral -s read-only` + the limits, no shell tool, the prompt as the model's instructions, `--output-schema` |

Why some of them are there:
- **OpenCode `--standalone`**: its shared background service has neither this environment nor this process group.
- **OpenCode `--title`** (classifier): without one it asks the model for a title, a second call per request.
- **Codex limits** (`CodexLimits`, `CodexUnattended`): no terminal for commands, because text typed into an open shell doesn't pass the guard; no apps or plugins of the account; without a person also no questions, no web search and no subagents. For the subagents `agents.enabled=false` is the setting that counts: Codex's current models (`gpt-6.2-sol`) get the tools for them even with both `multi_agent` features off.
- **Codex's MCP servers** (`AiServersOff`, called after an argument function): they come from the developer's own configuration, and an unattended session would call them without asking. `-c mcp_servers={}` is merged and changes nothing, so the names are read from `codex mcp list` (the plain listing, which hides keys) and each is turned off with `-c mcp_servers.<name>.enabled=false`, at the front of the arguments. If the list can't be had, the arguments stay as they were; the runner still stops a session that calls one.
- **Codex interactive keeps its sandbox and its approval prompts**: nothing checks there that the developer has trusted the guard's hook. Codex shows "Hooks need review" at the start, but Esc goes on without the hooks. The cost: commands that need the GPU (`--shot`) or `gio trash` ask for approval.
- **Codex `project_root_markers=[]`** (classifier): a bundle's folder is inside the repo, so Codex would go up to the repo root and load `AGENTS.md` and the list of skills.

## Reading the output

`AiReadLine` takes one line of stdout at a time and keeps in an `AiReport` the session id, the model's last text (`reply`), the error that ended the run and, for that line only, a command that ran, that one has ended, the files the program's own tools changed (`done`: the change is made), a call to an MCP server, and a passing problem (`notice`). Lines that aren't events are ignored.

- **Commands** come back as the model wrote them, so they can be compared with the guard's proof file. Codex shows `bash -lc "<root>/build/run-sh.o -c '<command>'"`; both layers of quotes are removed. `commandWhole` keeps the form with the guard, for a command the model had wrapped itself. A command without the guard around it stays as it is shown.
- **Errors**: `AI_ERROR_LOGIN`, `AI_ERROR_LIMIT`, `AI_ERROR_CONNECTION`, `AI_ERROR_MODEL` (none chosen, or none of that name) or `AI_ERROR_OTHER`, from OpenCode's error type, else from words in the message. Codex's `Reconnecting...` lines and OpenCode's `retry` events are notices, not errors yet. A server's JSON object as the message is reduced to the text in it.

## Prompt files

| Function | File |
|---|---|
| `AiPromptFile` | `prompts/<program>/MODEL.md` |
| `AiFamilyFile` | `prompts/<program>/<start of the model's name>.md`: the longest match on the name after the last `/`, in any case |
| `AiClassifierFile` | `prompts/<program>/classifier.md`, else `tools/classifier-prompt.md`. OpenCode takes its classifier prompt from the agent `classify` in `.opencode/opencode.json`, so a file of its own must be named there too |

## The JSON reader

`AiJsonMember`, `AiJsonElement`, `AiJsonString` and `AiJsonIs` read values out of a text without building a tree; pointers go into the text. It is lenient (a broken text gives NULL, not an error), which is right for events. The classifier's answer goes through the strict reader in `classifier.c`.

## Test

`./build.sh test aiprogram` (`tests/unit/aiprogram_test.c`): every argument list, recorded output of both programs, the error kinds, the prompt files, the JSON reader. It starts no AI program.
