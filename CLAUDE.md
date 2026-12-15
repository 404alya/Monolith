@AGENTS.md

# Claude Code

The rules are in `AGENTS.md` (above). This file holds only how a Claude Code session does what they and the skills ask for.

| To | Use |
|---|---|
| start a subagent | the Agent tool; in its own worktree: `isolation: "worktree"` |
| continue a subagent | `SendMessage` (load it with ToolSearch if it isn't loaded); stop one with `TaskStop` |
| ask the developer | `AskUserQuestion` |
| load a skill | the Skill tool, or Read its file. The `coordinator` skill can't be loaded with the Skill tool: Read it |
| choose a model (the Agent tool's `model`) | fast `haiku`, default `sonnet`, heavy `opus` |
| run an agent of `.claude/agents/` (the `time-estimator`) | the Agent tool with its name as `subagent_type` |
| wait for a job in the background | `run_in_background`; you are told when it ends |
| run a command the developer types (`/task-prompt`) | `.claude/commands/` loads by itself |

- **Shell commands** pass the `PreToolUse` hook in `.claude/settings.json` (Bash and Monitor; every session, subagent and worktree agent), which runs them through `build/run-sh.o`. In the permission modes that ask for approval it only checks the command, so allow rules keep matching.
- **Machine-specific settings** go into your own gitignored `.claude/settings.local.json` (`"env": {…}`).
