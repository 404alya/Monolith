# `tools/test-guards.c`: the guard and the prompts of OpenCode and Codex

`build/tools/test-guards` checks with the real programs that OpenCode and Codex send every shell command through `build/run-sh.o` ([run-sh.md](run-sh.md)) and that their sessions get the right prompts ([ai-programs.md](../ai-programs.md)). The model is [`stub-model`](stub-model.md), so nothing costs money and no login is used. Built by `./build.sh --tools test-guards`. Overview of all the tools: [architecture.md §8](../architecture.md#8-tools).

Run it after a change to `.opencode/`, `.codex/`, `.agents/`, `prompts/`, `AGENTS.md` or the guard, and after an update of one of the programs. It takes under a minute.

## Usage

```
test-guards [--opencode <program file>] [--codex <program file>] [--only opencode|codex|files] [--keep]
```

| Flag | Meaning |
|---|---|
| `--opencode`, `--codex` | The program file to test (default: the one in `PATH`, or in its usual place under `$HOME`). A program that isn't installed is skipped with a message. |
| `--only` | One program, or only the check of the files |
| `--keep` | Keep the scratch folder; it is always kept after a failure, and its path printed |

It prints a line per check (`ok:` or `FAILED:`) and ends with `test-guards: OK` (exit 0) or `test-guards: FAILED` (exit 1). Exit 2: a usage error.

## How it works

Everything is in `/tmp/test-guards-<random>/`, the one tool folder not in the project scratch folder ([run-sh.md](run-sh.md#the-scratch-folder)): the programs under test read instructions and skills from every folder above the session's (OpenCode reads `.claude/skills/` past the git root), so under `~/tmp-work` they would find the developer's own `~/.claude/` although `HOME` is the test's. In it: an empty home (`MONOLITH_TMP` is unset, so the programs' scratch folder is `<home>/tmp-work`) for the programs, and a small git repository with copies of `AGENTS.md`, `CLAUDE.md`, the prompts, the skills, the adapters and the guard, plus a worktree of it. The tests break the copies, never the repo's own files. Each run has a folder `run-<n>-<program>/` with the script, the requests the model got, the program's output and the guard's proof file.

Codex runs a project's hooks only after the developer has trusted them. The test stands in for that with `--dangerously-bypass-hook-trust` and `--trust`, in its own empty `CODEX_HOME`. monolith itself never passes either.

## What it checks

A refused command counts only when the proof file says `refused` and the refusal's text is in a later request, so the model has read it. An allowed one counts only when its output is there, the proof file has its line, and the program reported no command without one. The refused commands are harmless if they get through: their paths don't exist.

| Check | OpenCode | Codex |
|---|---|---|
| One refused command per rule, and an allowed one, in a session with the request runner's arguments | yes | yes, also in "code mode" |
| A session started by hand, a resumed session, a worktree, a subagent | yes | yes |
| `run-sh.o` missing, or failing: every command is blocked | yes | yes |
| The adapter broken | every command is denied by the rules in `opencode.json` | commands run, and the proof file shows it: the program reports a command that has no line there |
| A command the plugin doesn't wrap, alone or next to one that looks wrapped | denied | |
| A script of the `execute` tool | gets no shell | |
| Text typed into an open shell | no such tool | never reaches a shell |

**The prompts.** In the first request of a session, `AGENTS.md`, the program's own `MODEL.md`, the start prompt and each skill's entry are there exactly once, the `coordinator` skill isn't, and there is no line of `CLAUDE.md` or of another program's prompt. In a session with the runner's environment the developer's own skills (`~/.claude/skills`) aren't offered.

**The names.** Neither that request nor a file that a request session reads (the list is `FILES` in the code) names another AI program or model. The folder `.claude/` and the window title `monolith-claude` are the exceptions.
