---
name: time-estimation
description: Estimate how long a monolith task will take, from measured times of earlier rounds instead of intuition — show the estimate a task prompt carries (made by /task-prompt) or run the time-estimator subagent when a task starts without one, show its table, and record the real times when the task ends (rounds.md). Use at the start of every task prompt, round of engine work or other multi-step task, when the developer asks how long something takes, and when a task ends (to record its times).
---

# Time estimation

Estimates come from **measured times** (`rounds.md` in this folder), never from a feeling of how long such work "usually" takes. The first estimate made without data (the editor-only notes round, 2026-12-06) said ~7 hours; the work took ~40 minutes. Intuition is calibrated on people typing and reading; a session edits several files per step and reads large files in seconds. What really takes the wall time are the **tool waits**: builds, shot regressions, unit tests, the leak check, benchmarks, exports, and the developer's answers.

## 1. When a task starts

**A task prompt drafted by `/task-prompt` carries its estimate** in a last section, *Time estimate*: the drafting session ran the `time-estimator` subagent on the draft (`.claude/commands/task-prompt.md`), so the developer saw it before starting the round. The session that runs such a prompt **doesn't run the estimator again**: it shows that section to the developer with its first message about the plan (if its own plan differs from the prompt's, it says how), and records the real times at the end (§3).

Every other task: an older task prompt or a file without a *Time estimate* section, a task given in a few lines, every round of engine work and every other task of more than a handful of steps. Before the first edit, the main agent runs the **`time-estimator` subagent** (`.claude/agents/time-estimator.md`). Not for a map request bundle, a one-line fix, a question, or a simple task (`/simple-task-prompt`).

- **Run it in the background** (`Agent` with `subagent_type: "time-estimator"`) and go on reading the code: the estimate must not delay the start. Brief it with the path of the task prompt (or the task in a few lines), the plan you intend (phases, agents, which checks run how often) and what you already know about the tree (packages to regress, whether the runtime, R3D or shaders change). It reads `rounds.md` itself.
- **Show its table to the developer** with your first message about the plan (or with the questions the task prompt says to ask), as it returns it: steps, estimated minutes, the tool waits in each, the points where the developer decides, the total, and the leaner / faster plan with what each gives up. Say which rows rest on measured data and which are guesses (no matching row in `rounds.md`).
- Don't wait for approval of the estimate unless the developer asked for that or the task prompt says so; it is information, not a gate. When the estimate goes over what the developer said the task may take, ask before starting.

## 2. While it runs

Note the clock time when each phase ends (`date +%H:%M`, or the mtime of the phase's last log: `ls -l --time-style=+%H:%M`). Note every tool wait longer than about a minute: what it was and how long it took (a background task's start and end).

## 3. When the task ends

Append one entry to `rounds.md`, in its format: the task, the plan (agents or none), per phase the estimate and the measured time, the tool waits measured, the developer's waits left out (say how long they were), the total, and one line on why the estimate was off. Then, if a kind of step went over or under its estimate twice, update the rules of thumb at the top of `rounds.md`. This is the only way the estimates get better: keep it short, and keep the numbers real (clock times, not memory).

## 4. Rules for the estimator

- Wall time = work steps + tool waits + developer waits. Estimate the three apart; the developer's waits are not in the total (list them as decision points).
- Tool waits come from `rounds.md` (scaled by the number of packages, viewpoints and runs), never from the docs of another machine; a step not measured yet is marked *guess*.
- Count how often each wait repeats: a regression after every phase is 3–5 regressions, not one.
- Several agents add briefing, worktree builds and merges (`large-engine-work` §3) and save only what runs in parallel: estimate both plans from the same rows.
- Round to 5 minutes below an hour and to 15 minutes above it; give a range when a step depends on something unknown (a bug to find, a look to approve).
