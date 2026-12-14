# `src/classifier.c`: the AI classifier

One run of the AI program per request that picks its tier ([request-queue.md](../request-queue.md), "Models"). The launcher decides when to run it (`launcher.c` region "Model choice", [launcher.md](launcher.md)).

Linux only, like the launcher (`waitpid`, `kill`): left out of the view-only build (`nob.c`).

## The run

The run is a plain child process started through nob.h (`src/vendor/nob/nob.h`, vendored, only its `va_list` names changed; this is the only monolith source that implements it): a `Nob_Cmd` built with `nob_cmd_append` (an argument list: no shell, nothing quoted by hand) and `nob_cmd_run(.async, .stdin_path, .stdout_path, .stderr_path)`, so the call returns at once.

The caller fills a `ClassifierTool`: the program (`AiProgram`), its file, the words before it, the model, the prompt file. The arguments are fixed per program:

| Program | Arguments | Runs in |
|---|---|---|
| `claude` | `claude -p …`, in `Run` | the editor's folder |
| `opencode`, `codex` | `AiClassifyArgs` ([aiprogram.md](aiprogram.md)), the model only when one is set | `env -C <folder>`: OpenCode in the repo root, where its agent `classify` is defined (`.opencode/opencode.json`: no tools, the classifier's prompt), with `OPENCODE_DISABLE_CLAUDE_CODE=1`; Codex in the bundle's folder |

For the last two the answer's schema is written to `classifier-schema.json` next to the input (Codex takes it as `--output-schema`; OpenCode has no such option). OpenCode loads `AGENTS.md` and its own prompt along with the agent, so its classifier input is larger than the others'.

The request text is data: it goes to the child's stdin (`classifier-input.txt`), never on its command line.

## Polling

`waitpid(pid, &status, WNOHANG)` on the POSIX `Nob_Proc` (a pid), once per call, never sleeping. Not nob's `nob__proc_wait_async(proc, 0)`: it doesn't sleep either, but it only says done / running / failed and logs every non-zero exit as an error, and the failure reason here wants the exit status ("exit 1", "killed by signal 9"), as `tools/tool.h` keeps it.

nob.h has no kill: a timeout sends SIGTERM, then SIGKILL `KILL_GRACE` seconds later; the next poll reaps it.

## The answer

**`claude`**: `classifier.json` is Claude Code's `--output-format json` result object. Only `is_error`, `structured_output {tier, reason}` and `modelUsage` (which model answered) are read, by the small JSON reader in the file. `tier` must be exactly `"fast"`, `"default"` or `"heavy"`; anything else is a failure (the launcher then uses the default tier). The reason is cut to plain ASCII.

**The others** (`ReadEvents`): `classifier.json` holds their events, one JSON object per line, read with `AiReadLine`. The model's last text must be exactly the JSON object: text around it, another key, another tier or no text at all is a failure. An error event is a failure with the program's own message, e.g. `AI classifier failed (OpenCode: invalid api key)`. Their usage limits switch no account. They don't report which model answered, so `Classifier.model` is the one that was passed.

**The usage limit.** A failed `claude -p` still prints its result object, so `classifier.json` is read whatever the exit status. Its error text (`result`, and the strings of `errors[]`) is checked by `IsLimitText`: a `usage` / `session` / `weekly` / `Opus` / `Sonnet` / `rate limit`, or `limit` with `resets`, as in `You've hit your session limit · resets 3:45pm`. Such a run fails with `limited` set and the text in `limitText`, and the reason is `AI classifier failed (the account's usage limit was reached)`. The launcher can then run it again on another account with `ClassifierRestart`, on the same `classifier-input.txt` (`launcher.c` region "Accounts", `ClassifierFallback`). The account's `env NAME=value …` words come in as the `pre` words before the program in `ClassifierStart` / `ClassifierRestart`.
