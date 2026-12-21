# OpenCode

How an OpenCode session does what `AGENTS.md` and the skills ask for.

- **Skills:** load one with the `skill` tool. One that isn't in its list: `read` its `SKILL.md`.
- **Subagents** run through `build/tools/agent-run` (a brief or message is always a file, never text on the command line):

| To | Run |
|---|---|
| start one | write its brief to a file, then `build/tools/agent-run start <brief file> [--tier fast\|default\|heavy]` |
| in its own worktree | make one with `git worktree add`, then add `--dir <worktree>` |
| one that only reads | add `--read-only` |
| wait for it | `build/tools/agent-run wait <id>`: its state, reply and folder; exit 3 means it still runs, wait again. `list` shows them all |
| continue it | write the message to a file, `build/tools/agent-run resume <id> <message file>`, then `wait` |
| stop it | `build/tools/agent-run stop <id>` |
| run the `time-estimator` | `build/tools/agent-run start <brief file> --agent time-estimator`, then `wait` |

  Don't call `subagent`.
- **Commands:** when the developer's message starts with `/task-prompt`, `/simple-task-prompt`, `/finish-task` or `/map-chat`, read `.claude/commands/<name>.md` and do what it says; the rest of their line is its `$ARGUMENTS`.
- **Images:** look at a picture with `read`.
- **Questions:** ask the developer with the `question` tool; without it, in your reply, and end your turn. If your prompt names another way, use that.
- **A one-line final reply:** when your prompt asks for one, your last message is that line and nothing else: no summary, no formatting. What you would add belongs in the file the prompt names.
