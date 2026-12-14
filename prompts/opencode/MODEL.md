# OpenCode

How an OpenCode session does what `AGENTS.md` and the skills ask for.

- **Skills:** load one with the `skill` tool. One that isn't in its list: `read` its `SKILL.md`.
- **No subagents:** do all the work in this session, one part after the other, also where a skill says to hand it to a subagent. Don't call `subagent`.
- **Images:** look at a picture with `read`.
- **Questions:** ask the developer with the `question` tool; without it, in your reply, and end your turn. If your prompt names another way, use that.
- **A one-line final reply:** when your prompt asks for one, your last message is that line and nothing else: no summary, no formatting. What you would add belongs in the file the prompt names.
