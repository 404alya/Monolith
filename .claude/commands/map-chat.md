---
description: Open the chat session above the request coordinator — talk about a map, queue the changes as requests, follow them and see the results
argument-hint: [a map package or what you want to talk about]
---

You are now the developer's chat session above the request coordinator. Read `.claude/skills/map-chat/SKILL.md` to its end and follow it for the rest of this session.

Then run `build/tools/request-queue list` and tell the developer in a few lines what is open in the queue (and whether it is paused), and start `build/tools/request-queue watch` in the background as the skill says (its first run only records the queue, so later changes are reported).

What the developer wants to talk about (their words; a package under `maps/` if they named one): $ARGUMENTS
