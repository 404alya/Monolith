# Other AI models

monolith uses Claude Code unless you choose another program. With one, almost any AI model can carry out your requests.

| Set | Program | For |
|---|---|---|
| `MONOLITH_AI=claude` (default) | Claude Code | Claude |
| `MONOLITH_AI=opencode` | [OpenCode](https://opencode.ai/docs/) | OpenRouter, DeepSeek, Google, Mistral and most others, and local servers |
| `MONOLITH_AI=codex` | Codex | OpenAI models |

## What a model needs

- It can call tools.
- It has a context of at least 128 000 tokens.
- It should accept images. Without them it can't look at your screenshots.

Your text, the pictures and the map files go to the provider you choose.

## OpenCode

```bash
opencode auth login     # choose the provider, paste its key
opencode models         # the names to use
MONOLITH_AI=opencode MONOLITH_MODEL=<provider/model> ./build/linux/monolith --map maps/pine_forest
```

To use a small model for small requests and a strong one for large requests, set `MONOLITH_MODEL_FAST`, `MONOLITH_MODEL_DEFAULT` and `MONOLITH_MODEL_HEAVY` instead of `MONOLITH_MODEL`.

## Codex

```bash
codex login
codex                   # in the repo, once: trust the project, then /hooks and trust the hooks listed there
MONOLITH_AI=codex MONOLITH_MODEL=<model> ./build/linux/monolith --map maps/pine_forest
```

The hooks are monolith's safety rules for commands. Until you trust them, your requests wait.

## In use

Sending requests works as always. The terminal shows a small program instead of a Claude session. Type there:

| Type | To |
|---|---|
| `status` | see what runs |
| your answer | answer a question |
| `approve 2`, `deny 2` | allow or refuse a code change that request 2 asks for (after `deny 2` you can add why) |
| `cancel 2` | cancel request 2 |
| `pause`, `resume` | stop starting new requests, go on |

Helper agents and the commands (`/task-prompt` and the others) work with every program.

If the login fails or your credit runs out, the queue stops and the terminal says why. Fix it, then type `resume`.

Local models (Ollama, LM Studio) should work through OpenCode, but nobody has tested them yet.

Full reference: [docs/ai-programs.md](../docs/ai-programs.md).
