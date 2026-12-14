# `tools/ai-prompt.c`: an AI program's own prompt

`build/tools/ai-prompt` prints what only one AI program's sessions need to know: `prompts/<program>/MODEL.md`, then the file of the model's family if there is one ([ai-programs.md](../ai-programs.md), "Prompts"). Built by `./build.sh --tools ai-prompt`. Overview of all the tools: [architecture.md §8](../architecture.md#8-tools).

## Usage

```
ai-prompt <program> [--family] [--model <name> | --hook]
```

| Argument | Meaning |
|---|---|
| `<program>` | `opencode` or `codex`: the folder under `prompts/` |
| `--model <name>` | The model in use. Its family file is `prompts/<program>/<start of the name>.md`, the longest match on the name after its last `/`: `ollama/qwen3-coder` matches `qwen3.md`. |
| `--hook` | Takes the model's name from a start hook's JSON on stdin (`{"model": "...", ...}`) |
| `--family` | Prints only the family's file |

A file that doesn't exist prints nothing. The files are those of the checkout the program was built in, so a session in a worktree gets the main checkout's.

Exit codes: 0, also when there was nothing to print; 2 for a usage error.

## Callers

- Codex: the `SessionStart` and `SubagentStart` hooks in `.codex/hooks.json` run `ai-prompt codex --hook`, and Codex adds the output to the conversation. Both also run in a session started by hand.
- OpenCode doesn't need it: `.opencode/opencode.json` names `prompts/opencode/MODEL.md` in its `instructions`.
