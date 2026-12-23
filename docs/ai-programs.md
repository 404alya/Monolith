# AI programs and models

Short version for people: [docs-simple/ai-programs.md](../docs-simple/ai-programs.md).

monolith doesn't talk to model APIs. It starts an **AI program**, a command-line coding agent, and the program talks to the model. `MONOLITH_AI` picks the program:

| `MONOLITH_AI` | Program | Models |
|---|---|---|
| `claude` (default) | Claude Code | Claude |
| `opencode` | OpenCode | hosted providers (OpenRouter, DeepSeek, Google, Mistral, ...), any OpenAI-compatible address, local servers |
| `codex` | Codex | OpenAI models; local ones with its `--oss` setting |

## 1. Design

**One table** (`src/aiprogram.h`, `src/aiprogram.c`; used by the editor and the tools) holds everything that differs between the programs: how each is found, its arguments for a request, an interactive session and the classifier, how to resume a session, how to read its output, its prompt files. Claude Code's own command lines stay in `src/launcher.c` and `src/classifier.c`, unchanged.

**Who schedules.** With `claude`, the coordinator session, as before ([request-queue.md](request-queue.md)). With every other program, `build/tools/request-runner` ([code/request-runner.md](code/request-runner.md)): the scheduling rules are fixed, so a C program applies them and a model never has to. How many requests run at once, which the coordinator session decides by the situation, is `request-queue load`'s suggestion there. It runs in the coordinator's terminal under the same lock and changes state only through `build/tools/request-queue`.

**Prompts.** Every session reads `AGENTS.md`, the only copy of the shared rules, and one short prompt of its own program, `prompts/<program>/MODEL.md` (Claude Code's is `CLAUDE.md`, which imports `AGENTS.md`). A file `prompts/<program>/<start of a model's name>.md` adds lines for a model family. No prompt says anything about another program. The skills have one copy, `.claude/skills/`; `.agents/skills` is a link to it.

| Program | `AGENTS.md` | Its own prompt | Skills | Guard |
|---|---|---|---|---|
| OpenCode | by itself | `instructions` in `.opencode/opencode.json` | `.claude/skills` by itself | plugin `.opencode/plugins/guard.js`, plus permission rules |
| Codex | by itself | start hook in `.codex/hooks.json` (runs `build/tools/ai-prompt`) | `.agents/skills` | `PreToolUse` hook in `.codex/hooks.json` |

## 2. The guard

Every shell command goes through `build/run-sh.o` ([code/run-sh.md](code/run-sh.md)), whichever program starts it. The adapter of each program asks `run-sh.o --hook` about a command, refuses it or replaces it with `run-sh.o -c '<command>'`. If the guard is missing or fails, the command is blocked.

**A program can skip its adapter without a word**, so three things back it up:

- **OpenCode** skips a plugin that doesn't load. `.opencode/opencode.json` therefore denies every shell command that isn't wrapped in `run-sh.o -c`: without the plugin nothing is wrapped, and everything is denied.
- **Codex** skips a hook the developer hasn't trusted. Before each session the runner asks Codex (`codex app-server`, `hooks/list`; no model is called) and starts nothing unless the project's guard hook is there, enabled and trusted.
- **The proof file.** The runner gives each session a file (`MONOLITH_GUARD_PROOF`) into which `run-sh.o --hook` writes a line per command, and compares it with the commands the program reports. A command without its line stops the session, and the request fails.

**Codex's request sessions run without its own sandbox** (`-s danger-full-access`), behind this guard only, as Claude Code's do. Inside the sandbox monolith's work isn't possible: there are no GPU devices, so `--shot` can't open its hidden window, and `gio trash` can't move a file across the sandbox's mounts.

**What stays open.** The guard sees shell commands, not the programs' file tools:

- Codex's `apply_patch` can delete or move a file and write anywhere the user can. The runner sees these changes in Codex's output and stops a session that deletes or moves a file or writes outside the repo, `~/tmp-work` and `/tmp`, after it happened.
- OpenCode's `edit` and `write` can't delete. Request sessions may use them only in the repo, `~/tmp-work` and `/tmp`.
- Commands typed into a shell that is already open never reach a hook. Codex could do that with `write_stdin`; `.codex/config.toml` and the runner turn off terminals for commands, after which a shell has no input to type into.

**What request sessions don't get:** subagents, web search, the account's connected apps and plugins, and the MCP servers of your own configuration. Sessions you start by hand keep your MCP servers.

**Helper agents** (`build/tools/agent-run`) are sessions of the same program with the same guard, prompts and proof file. A helper can't start helpers, at most 4 run at once, and they end with the session that started them. `--read-only` helpers run in OpenCode's agent `readonly` (read, search, skills only) or in Codex's read-only sandbox. Codex doesn't report a read-only helper's shell commands, so the proof file can't be checked there; the sandbox and the trust check still hold.

## 3. What was checked

`build/tools/test-guards` ([code/test-guards.md](code/test-guards.md)) repeats the checks of the guard and the prompts; run it after an update of OpenCode or Codex. The first check, by hand:

2026-12-14, with OpenCode 2.5.0 and Codex 0.177.3 against `build/tools/stub-model` ([code/stub-model.md](code/stub-model.md)), a stand-in for a model that answers from a script. The refused command was `xdotool version`, harmless if it got through.

| Question | OpenCode | Codex |
|---|---|---|
| An allowed command runs through `run-sh.o` | yes | yes |
| A refused command doesn't run, and the model reads why | yes (the plugin throws) | yes |
| In a subagent | yes | yes, also with its current models' "code mode" |
| In a resumed session | yes | yes |
| In a git worktree | yes | yes |
| `run-sh.o` missing | every command blocked | every command blocked |
| The adapter broken or skipped | every command denied by the permission rules | **commands run**; the runner's check before the start and the proof file catch it |
| Text typed into an open shell | no such tool | **passes the guard**, until terminals are turned off (they are) |
| `AGENTS.md`, its own prompt, each skill once; nothing of `CLAUDE.md` | yes | yes |
| The `coordinator` skill is not offered | yes (`disable-model-invocation`) | yes (`agents/openai.yaml` in the skill's folder) |
| An image reaches the model | yes (`read`) | yes (`view_image`) |
| Subagents and questions can be turned off | yes (the agent `request`) | yes (`--disable`) |
| Network, GPU, `gio trash` | the program has no sandbox | not inside its sandbox (above) |
| A login error, a usage limit, a context that is too small | exit 1 and an `error` event with a type | exit 1 and `turn.failed` with the server's text |

OpenCode normally runs its tools in a background service shared by all its sessions, which doesn't have the caller's environment. monolith always starts it with `--standalone`.

## 4. Setting one up

Every program uses its own login. monolith never reads, stores or prints a key. The variables go in front of the editor's command, or into your shell's profile; all of them are in [command-line.md](command-line.md).

**What a model needs:**

- **Tool calls.** Without them it can't read or change anything.
- **A context of at least about 128 000 tokens.** Before its first edit a map request reads the rules, the skills, the map format and the map's brief: about 43 000 tokens with the smallest brief in `maps/` and 70 000 with the largest, without pictures and its own work.
- **Image input, if possible.** Without it the model works from the numbers in `request.md` and can't check a screenshot by eye.

**Your data.** The request's text, its pictures and the map files it reads go to the provider you choose.

### OpenCode (OpenRouter, DeepSeek and most others)

1. Install it: Arch `sudo pacman -S opencode`, others see [opencode.ai](https://opencode.ai/docs/).
   monolith looks for `opencode`, then `opencode2` (some installs register it that way) in `PATH`, skipping any file that doesn't run `--version`; to use another file set `MONOLITH_AI_PROGRAM`. If nothing is found the runner and the editor say "OpenCode not found: tried ..." at once.
2. Log in to the provider: `opencode auth login`, choose it and paste its key.
3. Find the model's name: `opencode models`. It is always `provider/model`.
4. Start the editor:

```bash
MONOLITH_AI=opencode MONOLITH_MODEL_FAST=<small model> MONOLITH_MODEL_DEFAULT=<model> MONOLITH_MODEL_HEAVY=<best model> \
  ./build/linux/monolith --map maps/pine_forest
```

The fast model also picks the tier of each request. `MONOLITH_MODEL=<model>` uses one model for everything. With none of them set, OpenCode uses the model of its own configuration. Without one there either, monolith stops instead of letting OpenCode pick one of its free hosted models: your requests go only to a provider you chose.

### Codex (OpenAI)

1. Install it: `npm install -g @openai/codex`, or Arch `sudo pacman -S openai-codex` on an up-to-date system (the package of 2026-12-12 needs OpenSSL 4).
2. Log in: run `codex login`.
3. **Trust monolith's guard, once:** run `codex` in the repository, trust the project when it asks, type `/hooks` and trust the hooks of `.codex/hooks.json`. Until then requests wait in the queue and the terminal says so. Codex asks again when that file changes.
4. Start the editor with `MONOLITH_AI=codex` and the model names as above (`gpt-...`, without a provider in front).

In the one-terminal-per-request mode (`MONOLITH_LAUNCH=per-request`) Codex keeps its sandbox and asks before a command leaves it, because it lets you go on without trusting the hooks.

### Local models (not tested)

Supported, but nobody has tried one here. For OpenCode, add the server to `~/.config/opencode/opencode.json`:

```json
{ "providers": { "local": {
  "name": "Local", "package": "@opencode/ai/providers/openai-compatible",
  "settings": { "baseURL": "http://localhost:11434/v1", "apiKey": "none" },
  "models": { "<model>": { "name": "<model>", "limit": { "context": 131072, "output": 16000 } } } } } }
```

The address above is Ollama's; LM Studio's is `http://localhost:1234/v1`. Then use `MONOLITH_MODEL=local/<model>`.

- **Set the server's own context size too.** Ollama's default is far smaller than a request needs, and it cuts off the start of a longer one without an error. The rules are at the start.
- Set `MONOLITH_AI_PARALLEL=1`, and raise `MONOLITH_AI_IDLE` when the model is slow.

## 5. What is different from Claude Code

- The terminal shows the request runner, not a session: type `status`, `pause`, `resume`, `stop`, `cancel <n>`, the answer to a question, or `approve <n>` / `deny <n> [text]` when a request wants to change code.
- The runner checks a result before it counts as done: the map must load and have no new flickering faces, a code change must build without warnings. The model gets one try to fix a fault.
- A session ends after 60 minutes, or 10 without any output.
- Helper agents (rounds with several agents, the `time-estimator`) run through `build/tools/agent-run` ([code/agent-run.md](code/agent-run.md)) instead of Claude Code's Agent tool. Each program's prompt has the table of its commands.
- The commands `/task-prompt`, `/simple-task-prompt`, `/finish-task` and `/map-chat` stay in `.claude/commands/` (`.opencode/commands` is a link to it). When the developer types one, the session reads its file; it isn't confirmed that OpenCode's own interface expands them.
- The chat session (`/map-chat`, [request-queue.md](request-queue.md) §5c) is the same: the request runner takes its answers, yes / no and pause from the queue as if typed. A program that can't be woken by a background job follows the queue with `request-queue watch --timeout 30` at the end of each turn.
- No switch to a second account at a usage limit: the queue stops, says why, and goes on after `resume`.

## 6. Models tried

Maps and engine work are listed apart: a model can be good enough for one and not for the other.

| Model | Program | Map request | Engine change |
|---|---|---|---|
| none yet | | | |

Every model is **untested** until it is in this table.
