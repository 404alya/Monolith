---
description: Draft a task prompt for a round of larger monolith engine or feature work
argument-hint: <what the developer wants>
---

Draft a task prompt for this round of monolith engine or feature work: $ARGUMENTS

Skim what the goal touches first (`AGENTS.md`, the `large-engine-work` skill, the sources), as far as needed for the prompt to name real files and flags. Show the draft to the developer; don't start the round itself.

**This session is for drafting:** by default it changes nothing in the repo, and things spotted while reading go into the draft. If the developer asks for a change during the session, make it, under the usual rules of `AGENTS.md`.

**Store the draft in a file** too: `~/tmp-work/monolith-task-prompts/<YYYY-MM-DD>_<short-slug>.md` (a revised draft updates the same file), and give the developer the full path.

A task prompt only needs what is new; the hard rules (`AGENTS.md`), the skills and `docs/` are already the agent's knowledge. These parts are a guide, not a form: merge, shorten or leave out what the task doesn't need, and match the length to the task.

1. **Goal**: what the developer wants, as numbered outcomes, and why.
2. **Scope**: what may change (files, R3D, a map's look: normally not) and what must not.
3. **Phases** with their own "verify" step, in dependency order; the interfaces the phases share.
4. **Agents** (if wanted): the suggested split and which streams must be sequential.
5. **Done**: the deliverables and how to tell that each works.
6. **The developer's calls**: which choices to make with a default and report, and which to ask about.

**Plain words:** say what happens ("Migrate the repo's maps with the skill"), not slang for it ("Dogfood"), and use the project's own terms.

When a round is finished, move what it taught into the matching skill (and the full page in `docs/`, plus its short page in `docs-simple/` when something a user sees changed) and its reasons into the `project-history` skill; don't keep the task prompt as an instruction file.
