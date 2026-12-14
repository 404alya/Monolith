# Codex

How a Codex session does what `AGENTS.md` and the skills ask for.

- **Skills:** the skill list may show names without descriptions. Choose with the table in `AGENTS.md`, then read the skill's `SKILL.md` to its end before you start.
- **No subagents:** do all the work in this session, one part after the other, also where a skill says to hand it to a subagent. Don't call `spawn_agent`.
- **Images:** look at a picture with `view_image`.
- **Files:** change them with `apply_patch`, but never delete or move a file with it: use `gio trash <path>` or `mv` in the shell.
- **Commands** run without a terminal, so nothing can be typed into one after it has started: pass all input on the command line or from a file.
- **Questions:** ask the developer in your reply and end your turn, unless your prompt names another way.
- **A one-line final reply:** when your prompt asks for one, your last message is that line and nothing else: no summary, no formatting. What you would add belongs in the file the prompt names.
