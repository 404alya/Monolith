# Codex

How a Codex session does what `AGENTS.md` and the skills ask for.

- **Skills:** the skill list may show names without descriptions. Choose with the table in `AGENTS.md`, then read the skill's `SKILL.md` to its end before you start.
- **Subagents** run through `build/tools/agent-run` (a brief or message is always a file, never text on the command line):

| To | Run |
|---|---|
| start one | write its brief to a file, then `build/tools/agent-run start <brief file> [--tier fast\|default\|heavy]` |
| in its own worktree | make one with `git worktree add`, then add `--dir <worktree>` |
| one that only reads | add `--read-only` |
| wait for it | `build/tools/agent-run wait <id>` with `yield_time_ms` 30000: its state, reply and folder; exit 3 means it still runs, wait again. `list` shows them all |
| continue it | write the message to a file, `build/tools/agent-run resume <id> <message file>`, then `wait` |
| stop it | `build/tools/agent-run stop <id>` |
| in your sandbox | run every `agent-run` command with `sandbox_permissions` `"require_escalated"` and `prefix_rule` `["build/tools/agent-run"]`: the developer approves it once |
| run the `time-estimator` | `build/tools/agent-run start <brief file> --agent time-estimator`, then `wait` |

  Don't call `spawn_agent`.
- **Commands:** when the developer's message starts with `/task-prompt`, `/simple-task-prompt`, `/finish-task` or `/map-chat`, read `.claude/commands/<name>.md` and do what it says; the rest of their line is its `$ARGUMENTS`.
- **Images:** look at a picture with `view_image`.
- **Files:** change them with `apply_patch`, but never delete or move a file with it: use `gio trash <path>` or `mv` in the shell.
- **Commands** run without a terminal, so nothing can be typed into one after it has started: pass all input on the command line or from a file.
- **Questions:** ask the developer in your reply and end your turn, unless your prompt names another way.
- **A one-line final reply:** when your prompt asks for one, your last message is that line and nothing else: no summary, no formatting. What you would add belongs in the file the prompt names.
