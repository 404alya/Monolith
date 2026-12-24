# Measured round times

What tasks really took, on the developer's machine, for the `time-estimator` subagent (the `time-estimation` skill). Times are wall clock from logs and file mtimes; the developer's own waits are listed apart and not in the totals. Newest entry last.

## Rules of thumb (update when an entry shows a step off twice)

| Step | Measured | Notes |
|---|---|---|
| Fresh baseline build of HEAD in a scratch worktree (`R3D_DIR` = main checkout) | ~2 min | incremental R3D, monolith from scratch (~11 s of compiling) |
| Regression of every package (11 packages: dumps, compile, 47 viewpoint shots) | ~2–3 min per run | `--show-notes`-style variants are a second run |
| `./build.sh` after a change | < 1 min | incremental |
| `./build.sh --win` + `./build.sh examples` | ~2–3 min | |
| `./build.sh test` (all 12–18 unit tests) | ~10–35 min (11 min for 16 on 2026-12-11; 24 min once; 33 min for 18 on 2026-12-17) | the paint-grid test is most of it; run single tests (`./build.sh test parse_error`) while working |
| `--export` of a small package + `./build.sh` in it | ~2 min | prebuilt libraries |
| `build/tools/leakcheck` | ~9–13 min | once, at the end; first update its cases when a tool's rules changed |
| `build/tools/test-coordinator` | ~14–15 min in one run; a single part 1–6 min | 2026-12-22 (2026-12-19: 6–7 min); not beside a map regression or the leak check: the GPU load makes its timing cases fail |
| Independent verifier agent (dumps, shots, scripts, export) | ~5–20 min | it re-renders its own baseline; 18 min with a worktree build, 2 regressions and 20 scripts (2026-12-17) |
| Writing code for a new map statement end to end (parser, dumps, drawing, edit ops, keys) | ~15–20 min | the edit-mode keys and `mapedit.c` ops were the largest part |
| Agent stream: ~500–1000 lines of C plus tests and docs, in a worktree | ~20 min | 2026-12-11, streams A and B |
| A map split by `move-to-file` (organize request) plus its proof | ~3 min | 2026-12-11, one 4 329-line map |
| Docs and skills for a user-visible feature (`docs/` + `docs-simple/` + skills) | ~10 min | |

## 2026-12-06: editor-only notes (`note` statement)

Task prompt: `/tmp/monolith-task-prompts/2026-12-06_editor-only-notes.md`. Plan: the lead alone, one verifier agent at the end.

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Phase 1: design note, questions | (not estimated) | ~5 min, then the developer's answers | — |
| Baseline (worktree, build, reference dumps / shots) | 25 min | ~4 min (14:40–14:44) | build ~2 min, regression ~2 min |
| Phase 2: parser, scene, compile, dumps, `tests/notes`, parse-error cases | 1.5 h | ~2 min of code + regression (to 14:46) | regression ~2 min |
| Phase 3: drawing, toggle, setting, `--show-notes` | 1 h | ~3 min (to 14:49) | regression with the overlay ~3 min |
| Phase 4: edit ops, script, picking, keys, prompt box | 2 h | ~6 min (to 14:55) | edit-script vs apply-edits shots ~1 min |
| Phase 5: export proof, tests, docs, skills | 1.5 h | ~13 min (to 15:08, the leak check ending it) | export build ~2 min, all unit tests ~15 min (in the background), leak check ~9 min |
| Verifier agent | 45 min (with the leak check) | ~4.5 min | its own regressions |
| **Total** | **~7 h** | **~40 min** (plus the developer's answer to 4 questions) | |

Why it was off: the estimate was intuition at a person's pace and padded for failures that didn't come (every check passed the first or second time); the real wall time was mostly tool waits, several of them in the background while the next phase was written.

## 2026-12-09: R3D shadow-sampler fallbacks and custom shader free (patches 36, 37)

Task prompt: `/tmp/monolith-task-prompts/2026-12-09_r3d-shadow-samplers-and-shader-free.md`. Plan: the lead alone, no verifier agent.

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Reading the code, the estimate | (not estimated) | ~5 min (to ~11:56) | — |
| Phase 0: worktree, baseline build, 2 regressions, 2 harness exports with `--gl-debug` | 15–18 min | ~3 min (11:56–11:59) | build ~0.5 min; regression (5 maps + `tests/models`, 83 shots with `xargs -P4`, 6 dumps) **26 s** each; two exports + harness builds 16 s |
| Phase 1 + 2 code (written together, Phase 2 held back as a patch for the Phase 1 checks) | 14–18 min | ~4 min | — |
| Phase 1 checks (R3D rebuild, regression, exports) | 7–8 min | ~1 min (12:00–12:01) | build 2 s (incremental R3D) |
| Phase 2 checks + unit test (sky/screen, written, fixed once, shown to fail on the old R3D) | 15–18 min | ~4 min (12:01–12:08 with the layout probe) | each test run ~3 s |
| Finish: `--win` + examples, leak check, docs, TODOs | 17–20 min | ~11 min (12:04–12:15: docs written while the leak check ran) | `--win` + examples 17 s; leak check 8 min 11 s |
| **Total** | **65–75 min** | **~25 min** | |

Why it was off: the regression and export rows were scaled from larger rounds (11 packages, export `./build.sh`), but here 6 packages rendered 4 at a time in 26 s, and a harness build against `prebuilt/` takes seconds. The leak check (8 min) was a third of the total, and the docs were written while it ran.

## 2026-12-09: map variations (winter / night, switched at run time; 6 streams)

Task prompt: `/tmp/monolith-task-prompts/2026-12-09_map-variations.md`. Plan: the lead (design note, merges, checks, benches, docs) and 6 streams by worktree agents (A runtime data, B switching (A's agent continued), C editor view, D edits and requests, E export and example, F map variations), C+D in parallel with B, E+F in parallel. Clock times are approximate (from file mtimes and the session).

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Phase 0: design note, header, both builds | 20–25 min | ~25 min (to ~12:35), then the developer's approval and a nested-variations change (~10 min) | builds ~2 min |
| Baseline (worktree, build, references) | 5 min | ~4 min (12:40–12:44) | build ~1.5 min, regression 11 s |
| Phase 1 (stream A) | 45–65 min | ~70 min (agent), merge + checks ~10 min | its proofs, unit tests |
| Phase 2 (stream B) | 90–130 min | ~45 min first version (no sharing: sent back), ~90 min Phase 2b (the sharing), ~60 min a GPU-timing bug (ground mesh missing in 1 of 20–40 runs under GPU load), ~20 min a parser rule | `test variations` ~12 min a run (20% more after the warm-up frame) |
| Phase 3 (streams C, D, in parallel with B) | 40–60 min | C ~18 min, D ~37 min; merges ~15 min (one doc conflict each, 8 test diffs after B's id change) | `./build.sh test` ~15 min |
| Phase 4 (stream E, parallel with F) | 25–35 min | ~27 min | export builds |
| Phase 5 (stream F) | 35–55 min | ~19 min + the developer's look approval | its proofs |
| Lost scratch (the developer cleaned /tmp: baseline, scripts, evidence) | — | ~20 min to rebuild on disk (`build/variations-round/`) | baseline build + 2 regressions |
| Phase 2 / 5 benches (A/B pairs: 5 maps, 3 variations vs flattened, switching, a recheck; loads) | 25–45 min | ~35 min (full runs ~12 s each: 4 pairs per comparison) | — |
| Viewer on-switch (the developer's memory decision), export + harness check | — | ~15 min | export build ~2 min |
| Phase 6: docs (glossary, docs-simple page, history, known issues), final builds, all unit tests, leak check | 30–35 min | ~45 min (docs written while streams and benches ran) | unit tests ~15 min, leak check ~9 min |
| **Total** | **5.5–8 h** | **~8 h** (12:10–~20:15), plus the developer's answers to 6 questions | |

Why it was off: within the range in total, but not where expected. The design note, Phase 1, Phase 3 and the map work were as estimated or faster; Phase 2 took ~3.5 h instead of ~2 h, because the first version skipped the sharing the developer had asked for (the brief said it plainly, but the agent took the simpler full-load route and reported it as a deviation) and a GPU-timing bug showed only under parallel GPU load. Lessons: a brief for the core of a round names the one requirement that must not be traded away and asks the agent to stop and report rather than deviate from it; run a stream's own test once under the parallel load the merged tree will see; keep the lead's scratch on disk (a gitignored folder in the repo), not in `/tmp` (a RAM tmpfs the developer may clean). Benchmarks were cheaper than estimated (12 s full runs on these maps).

## 2026-12-11: key hints on the HUD, one key table, the keybindings panel rewritten

Task prompt: `/tmp/monolith-task-prompts/2026-12-11_key-hints.md`. Plan: the lead alone; a read-only survey agent (every key's real condition) in parallel with Phases 0–1; at the end a fresh-reader agent (10 rows from the panel images) and a verifier agent, both while the unit tests and the leak check ran.

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Reading, estimate, agents started | (not estimated) | ~4 min (to 12:22) | — |
| Phase 0: worktree, build, references, compare scripts | 8–10 min | ~4 min (12:22–12:26) | build 17 s; regression (9 packages, 48 shots, `xargs -P4`) 42 s; HUD shots found non-deterministic (fps line), masked |
| Phase 1: table moved, test, interface, panel identical | 15–20 min | ~4 min (to 12:30) | builds < 1 min; `--win` ~1 min (background) |
| Phase 1b wording (220 rows from the survey) + the list for the developer | 12–18 min | ~7 min (to 12:37) | survey agent ~7 min, in parallel |
| Developer's answers | — | ~29 min (not in the total) | |
| Phase 1b panel code (caps, wrap, variable rows in `ui.c`, headings) + shots | 25–35 min | ~6 min | builds, 18 panel shots ~1 min |
| Phase 2 strip + context + F1 cycle + 12 context shots | 25–35 min | ~8 min (to ~13:17) | shots ~1 min |
| Phase 3 help bars / list panels identical, regression | 5–8 min | ~3 min (to 13:19; a live map edit by the developer forced a frozen copy of the packages) | regression 2 × 42 s |
| Phase 4 docs, `docs/keys.md` generated by the test, todos | 15–20 min | ~10 min (to 13:26, written while tests ran) | — |
| Tests + leak check (background), verifier, fresh reader, last fixes | +8–12 min beyond docs | 13:24–13:57: `./build.sh test` 24 min, leak check 8 min | |
| **Total** | **~2–2.5 h** | **~1 h 10 min** wall (12:18–13:57) minus the 29 min wait ≈ **~70 min** of work and tool waits | |

Why it was off: as on 2026-12-06/09, the writing and code steps took a fraction of the guess; the full unit-test run (24 min, longer than the ~15 min row) and the leak check were most of the tail. The `--shot-hud` fps line makes HUD shots non-deterministic: mask the top 40 px when comparing.

## 2026-12-11: organize requests (the queue splits large maps), comments move with a group, the estimate moves into `/task-prompt`

Task prompt: `/tmp/monolith-task-prompts/2026-12-11_organize-large-maps.md` (the first with a *Time estimate* section made while drafting). Plan:
- the lead: the design note and the skills and docs;
- agents A (queue, stub, test, HUD) and B (`move-to-file` comments) in worktrees, in parallel;
- agent C (Sonnet, only the organize prompt) splits hysteria-whitespace;
- agent D verifies the split while the leak check runs (the "faster plan").

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Reading, plan + estimate shown | 8–10 min | ~1 min (15:00) | — |
| Phase 1: design note, briefs A and B | 10–15 min | ~3 min (to ~15:03) | — |
| Phase 4: skills, docs, time-estimate move (while A and B ran) | 10–15 + 5 min | ~8 min (to ~15:11) | — |
| Phase 2 (agent A) | 20–30 min | ~18 min (to 15:20; its own estimate ~105 min of parts) | `test-coordinator` ~3.5 min, ×2 (first run broken by its own edits during the run) |
| Phase 3 (agent B, parallel) | 15–25 min | ~19 min (to ~15:22) | box dumps of 5 maps ×2, `./build.sh test` |
| Merge A: builds, `--win`, `test-coordinator` | 5–8 min | 15:20–15:25 | `test-coordinator` ~3 min |
| Merge B: builds, `./build.sh test` (16 tests), box dumps of every map | 5–8 min | 15:26–15:37 | `./build.sh test` ~11 min |
| Phase 5 prep (status, bundle, claim) | 3 min | ~1 min | — |
| Agent C: the split (8 parts, 17 views × 2 variations) | 20–30 min | **~3 min** (15:38–15:40) | its own shots < 1 min |
| Agent D: fresh baseline + 34 shots + dumps | 8–12 min | ~3 min (15:41–15:43) | baseline build 19 s, shots and dumps 80 s |
| Leak check, then `./build.sh test run_sh` | 11–12 min | 15:41–15:50 leak check (8 min 44 s, beside D), run_sh 20 s | |
| **Total** | **2 h 05 – 2 h 50** (faster plan 1 h 50 – 2 h 15) | **~52 min** (15:00–15:52), no developer waits | |

Why it was off: the work steps were again a fraction of the guess.
- The design note and the docs took minutes.
- The map split took 3 min instead of 20–30: `move-to-file` and its self-check did the work, and the subagent wrote one edit script.
- The verifier took 3 min instead of 8–12, because its baseline build was incremental (19 s).
- The wall time was the two agent streams (~20 min each, in parallel), the full unit-test run (11 min) and the leak check (9 min, run beside the verifier).

Rules for next time:
- An agent stream that writes ~500–1000 lines of C with tests takes ~20 min.
- A map split by `move-to-file` takes ~3 min plus its proof.

Follow-up on the same day (the developer: comments inside a group move too, redo the split), 16:55–~17:25 (~30 min, not estimated):
- agent B extended `move-to-file`: ~5 min;
- revert and split run 2, with Sonnet: ~3 min;
- the verifier found two end-of-line comments of removed `use` lines lost (an older bug) and runs of blank lines: ~3 min;
- B fixed both and added a comment-count guard: ~4 min;
- split run 3: ~2.5 min;
- the verifier: ~2 min;
- the `--win` build and the leak check in the background.

Lesson: the verifier's strict comment check (the multiset of comment texts before and after) found what the dumps can't see. Keep it in every split's verification.

## 2026-12-12: web export (WebGL 2, R3D patch 38)

Task prompt: `/tmp/monolith-task-prompts/2026-12-12_web-export.md`. Plan: the lead (R3D, runtime, checkers, guard rule, measurements, docs), one agent for the viewer, page, build, `--export` and `web-shot`, one verifier; the prompt suggested 5 agents.

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Phase 0: baseline, comparison script | 5–10 min | ~8 min (13:17–13:29, beside Phase 1) | build 12 s; 146 shots and box lists ~2 min a run, 3 at a time |
| Phase 1: design note, first box, and most of the R3D port | 35–60 min | ~35 min (13:17–13:51) | Emscripten builds ~30 s; a browser shot 5–20 s |
| Rest of streams A, C, D: fallbacks, effects, checkers, skills | 105–165 min | ~13 min (13:52–14:05) | as above |
| Stream B: viewer, page, builds, export, `web-shot` | 25–40 min | ~30 min (one agent, in parallel) | export + web build ~10 s a map |
| Verifier | 10–15 min | ~22 min (in parallel) | from-source build 1 min |
| Comparison of 92 pictures | 10–25 min for 3 runs | ~8 min a run, 2 runs | |
| Benchmarks: browser, desktop A/B and the hunt for 0.04 ms | 30–50 min | ~35 min (14:52–~15:20) | full run ~8 s |
| Final evidence, merge, builds, unit tests, leak check | 35–45 min | ~50 min (15:10–16:20: leak check twice) | |
| **Total** | **~5.5 h (4.5–7.5 h)** | **~3 h (13:17–16:20)**, with two short developer waits | |

Why it was off: the browser side was the great unknown and went well: R3D compiled almost at once, and each WebGL error named its cause. The port was one connected piece of reading and editing, which an agent split would only have slowed. The verifier paid for itself (a broken page for a texture named like a licence), and so did a like-for-like control in the A/B (a base built in its own tree).

## 2026-12-14: AI work on almost any AI model, round 1 (OpenCode, Codex, the request runner)

Task prompt: `/tmp/monolith-task-prompts/2026-12-14_any-ai-model.md`. Plan: the lead (checks of both programs, shared program table, guard, merges, docs), streams A (editor), B (runner) and C (guards, instructions) in worktrees, one verifier, stream B again for the fixes.

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Reading, stand-in model | 15–23 min | ~3 min (14:08–14:11) | the developer installed the programs meanwhile |
| Checking both programs, adapters, program table, design note | 25–48 min | ~14 min (14:11–14:25) | about 60 short runs of 1–8 s |
| Three worktrees with builds, briefs | 8–13 min | ~4 min (14:25–14:29) | 3 builds, 3 min |
| Streams in parallel | 35–55 min | 30 min (14:29–14:59): C 14, A 25, B 30 | `test-coordinator` 5 min a run, now with the runner's cases |
| Three merges and their faults | 18–26 min | ~19 min (14:55–15:18, partly beside B) | `test-coordinator` 3 times |
| Verifier | 12–18 min | 20 min, beside the unit tests and the docs | |
| Unit tests (17) | 11–24 min | 15 min, beside the verifier | |
| Documentation | 25–40 min | ~5 min beside the verifier | |
| Fixes of the verifier's 10 findings | not estimated | ~15 min (15:39–15:55) | |
| Final tree: builds, guards, shots, `test-coordinator` | 5–7 min | 8 min (15:55–16:03) | |
| Leak check | 9 min | 8 min (16:03–16:11) | |
| **Total** | **158–255 min** | **~125 min (14:08–16:13)** | |

Why it was off: checking the programs was the great unknown and went fast, because the stand-in model answers in a second and every question became one small script. The phases after the streams ran beside each other. What was missing in the estimate: the fixes after the verifier (10 findings, 2 of them serious), as in every round with one.

## 2026-12-15: AI work on almost any AI model, round 2 (`agent-run`, commands, the estimator)

Plan: the lead (pull and rebase, design of `agent-run`, wording of the skills, commands and prompts, merge, docs), stream D (`agent-run`, its test, a scripted round per program), one verifier, stream D again for the fixes.

| Phase | Estimated | Measured (clock, from file times) | Tool waits in it |
|---|---|---|---|
| Pull, rebase, rebuild; reading; Codex reinstalled (the scratch folder was gone after a restart); brief for D, worktree | 6–9 min | ~3 min (08:50–08:53) | rebuild after the R3D changes ~1 min |
| Stream D | 20–35 min | ~25 min (08:53–~09:18) | its test ~30 s; scripted rounds of both programs |
| Merge D, wording, prompts, docs | 6–9 min + 10–15 min docs | ~4 min (09:18–09:22), the wording partly beside D | builds |
| Verifier | 10–15 min | ~18 min (09:23–~09:41), with checks of Claude Code's estimator and worktree agents beside it | |
| Fixes of the verifier's findings | not estimated | ~14 min (09:41–09:55) | `test-agent-run` ~1 min, real runs |
| Final tree: builds, tests, shots, leak check | 25–40 min | ~45 min (09:58–10:43): unit tests 15 min, leak check 9 min, `test-coordinator` twice (the first run failed because the lead edited this file meanwhile, which the queue rightly saw as a code change) | |
| **Total** | **77–123 min** | **~115 min (08:50–10:45)** | |

Why it was off: one stream of ~1500 lines in ~25 min fits the agent-stream row. The fixes after the verifier again took about as long as the verifier itself (2 serious findings of 9); the final checks are most of the round.

## 2026-12-15: the sun's far shadow map (R3D patch 50) and the cascade split past range 100

One session, no streams; code reading by Haiku subagents (two read-only maps of the code, one review).

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Split change (option 1) + build | in the total | done before 21:27 | |
| R3D patch 50 + runtime + settings | ~60 min | ~10 min (21:27–21:37) | build ~1 min |
| Shots (3 x 32), review beside them, docs | ~30 min | ~10 min (21:37–21:47) | shots in the background |
| Bench (12 screening runs), leak check | ~25 min | ~10 min (21:47–21:57) | bench ~3 min, leak check ~6 min |
| **Total from the choice** | **~105 min (2–3 h with debugging)** | **~30 min (21:27–21:57)** | |

Why it was off: no seam or bias round was needed (the far map's biases follow the cascades' formula, and its first shots showed no acne), and the design was settled before the clock started; the estimate counted two rounds of look fixes that never came.

## 2026-12-16: scratch files go to `~/tmp-work` instead of `/tmp`

Plan: the lead (phase 1 `MonoScratchDir` + design note, phase 2 run-sh and its tests, merges, final checks), agent A (sonnet, tools / tests / launcher), agent B (sonnet, instructions and docs, text only).

| Phase | Estimated | Measured (clock, from file times) | Tool waits in it |
|---|---|---|---|
| Reading, the developer's two answers | 4–6 min | ~5 min (~16:50–16:55) | |
| Phase 1: `src/scratch.h`, Python twin, design note, unit test | 6–10 min | ~7 min (16:55–17:02) | `./build.sh` + `--win` ~30 s |
| Phase 2: run-sh, `run_sh_test`, `test-guards` case, leak check cases | 12–18 min | ~20 min (17:02–17:22) | `test run_sh` ~20 s twice, `test-guards` ~1 min |
| Agent A (beside phase 2) | 15–25 min | ~25 min (17:02–~17:27) | its `test-coordinator` |
| Agent B (beside, after phase 2) | 10–15 min | ~2 min of agent time (17:23–17:25), 33 files | none |
| Merges B, then A | 8–12 min | ~3 min (17:25–17:28) | |
| Phase 5: builds, `test-guards`, leak check, grep list | 12–14 min | ~14 min (17:28–17:42) | leak check ~9 min |
| Fixes after the merge | 5–10 min | ~18 min (17:42–18:00): `test-guards` under `~/tmp-work` read the developer's `~/.claude/skills` (OpenCode searches every folder above the session's), so its folder stayed under `/tmp`; deletes by a session's own file tools limited to the scratch folder; second leak check | `test-agent-run`, `test-coordinator` ~4 min, leak check ~9 min |
| **Total** | **55–85 min** | **~70 min (16:50–18:00)** | |

Why it was off: the phases fit their rows; agent B was much faster than the docs row (mechanical edits with a precise brief). The one surprise was environmental: moving a test folder under `$HOME` changed what the AI programs it starts can see. Agent A built `test-guards` but its brief said not to run it, so the failure showed up only in phase 5, and the second leak check doubled the final wait.

## 2026-12-17: runtime paint (games paint surfaces at run time)

Task prompt: `~/tmp-work/monolith-task-prompts/2026-12-17_runtime-paint.md`. Plan: lead + agent A (opus, phases 1, 2, 4) + agent B (sonnet, tools and test package) as the prompt had it; then, from the developer's answer to the opted-in cost, agent C (opus, a cheaper stage, then the cold first-paint frame) and an opt-out key (A); a verifier (sonnet).

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Phase 0: §19, header and stubs, 3 builds, baseline | 20–30 min | 11 min (12:53–13:04) | baseline build 16 s, regression of 5 maps (113 files, 5 parallel jobs) 6 min in the background |
| B phase 3 (beside A) + 3 additions | 25–35 min | ~46 min agent time (two rounds) | its builds |
| A phase 1 | 30–50 min | 54 min (13:04–13:58) | its regressions |
| Merges B and A1 (4 builds, maps both ways) | 12–18 min | ~30 min | builds ~4 min, check (regression + solo re-renders) ~6–8 min per pass |
| Bench after phase 1 (5 maps, 25 full runs) | 12–18 min | 25 min, then the variation-set bug it found (A ~15 min, merge 10 min), then a re-bench of 20 runs (16 min) | full run 50–80 s each |
| A phase 2 | 30–60 min | ~17 min after the go (its code was mostly written during the variation fix) | |
| Developer decision on the opted-in cost | (decision point) | a few minutes | |
| Opt-out key (A, not in the estimate) | — | ~25 min + merge 11 min | compiled round trip, unit tests compiled / parse_error |
| Cheaper stage (C, not in the estimate) | — | ~30 min + bench 15 min (one aborted: a regression still running) + merge 11 min | |
| A phase 4 | 20–35 min | ~42 min | |
| Merge A4 + web export check | 15–25 min (with the stress bench) | ~20 min (web needed `EMSDK`, an export build and two web-shots) | web libs ~2 min, web export ~3 min |
| Stress bench | (in the row above) | 12 min, then a redesign of the harness (B, 2 min) and a re-run (8 runs, 5 min) | |
| Paint-call perf (A) + cold first-paint frame (C), in parallel (not in the estimate) | — | A 6 min, C 40 min, merge and checks 10 min, final stress 8 min, a clock-state check 5 min | |
| Verifier | 15–25 min | 18 min | its own worktree build and regressions |
| Fixes of its findings (docs, two comments: lead) | 10–20 min | 8 min | none |
| Unit tests (all 18) | in the final tree row | 33 min in the background (beside the verifier) | |
| Final tree: 5 builds + leak check | 30–40 min | 23 min for builds + leak check (11 min), then a fix of one leak-check entry (a stamp path B's untested entry got wrong) and its re-run (10 min) | leak check ~10–11 min per run |
| **Total** | **~3.5–5 h (likely ~4 h)** | **~6 h 15 min** (12:53–19:07) | |

Why it was off: four steps were added during the round (the opt-out key and the cheaper stage at the developer's request, then the cold first-paint frame and the paint-call cost found by the stress bench), and the phase-1 bench found a real bug (variation sets built in full under the option) that cost a fix, a merge and a re-bench; the planned steps themselves ran near their estimates. The laptop changed clock state twice, which made un-paired comparisons useless and cost two extra check runs. All unit tests took 33 min (the table says 11–24).

## 2026-12-19: a code change waits for the developer's approval (`approval` state)

Task prompt: `~/tmp-work/monolith-task-prompts/2026-12-19_needs-code-approval.md`. Plan: the lead alone, no verifier agent (the lead reread the skill, runner and stub against the design instead).

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| 0 Baseline build in a worktree, reading | 2 min | ~2 min (10:29–10:31) | build 12 s |
| 1–5 Design, queue, skills, runner, HUD | 46 min | ~2 min (to 10:33) | both builds under 1 min |
| 6 Stub, tests, splitting `test-coordinator` into parts | 15 min | ~8 min (to 10:41) | approval part 53 s, two runs of all parts 3.7 and 1.7 min |
| 7 Docs | 10 min | ~2 min (to 10:43) | none |
| 8 Final checks, a fault found by rereading, its fix | 23 min | ~8 min (to 10:51), then the leak check in the background | map comparison 4 min under load, all test parts 80 s |
| **Total without the leak check** | **~115 min with it** | **~22 min** | |

Why it was off: the writing steps were estimated several times too long, and the parts of `test-coordinator` now run side by side. One round of checks was lost by running the leak check, the map shots and the test at once (6 timing cases failed; they pass without that load).

## 2026-12-21: the chat session above the request coordinator (`/map-chat`)

Task prompt: `~/tmp-work/monolith-task-prompts/2026-12-21_map-chat-session.md`. Plan: the lead (design note, skill, docs, merges, final checks), two `sonnet` streams in worktrees (A: queue, runner, stub, tests; B: `--submit-file`, the marker, the pickup), two verifiers.

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Reading, design note §5c, the developer's three calls | 5 min | ~18 min (13:00–13:18; 9 min of it waiting for the answers) | none |
| Briefs, baseline worktree and build | 4 + 5 min | ~2 min | build 24 s |
| Baseline shots of every map (6 packages, 112 shots: `liminal_voxel` has 76 viewpoints) | 2–3 min | ~10 min (beside the streams) | |
| Stream B (with one follow-up: wait for the classifier) | 15–20 min | ~8 min, then ~10 min | builds |
| Stream A | 20–30 min | ~26 min (13:18–13:44) | `test-coordinator` once in full, its section 13 twice |
| Coordinator skill, map-chat skill, command, docs (lead, beside the streams) | 6 + 10–15 min | ~25 min | none |
| Merge (disjoint files: a copy) and three builds | 8 min | ~2 min | builds ~1 min |
| Verifier 1 | 10–18 min | ~25 min | full `test-coordinator` and a re-run, the regression ~10 min |
| Verifier 2 (read-only, names against the code) | 4 min | ~1 min | none |
| Fixes: `--close-submitted` closing a picked-up bundle, `watch` one pass, skill names; re-run of the failing parts | 8–15 min | ~6 min | parts ~3.5 min |
| Final tree: Windows build, full `test-coordinator`, base + new regression, `run_sh`, leak check | 18–22 min | ~45 min | `test-coordinator` 9 min, two regressions ~10 min each, a flakiness check 3 min, leak check ~9 min |
| **Total** | **~1 h 45 min – 2 h 45 min (likely ~2 h)** | **~2 h 5 min** (13:00–~15:05) | |

Why steps were off: the regression of every map now takes ~10 min a run, not 2–3 (`liminal_voxel`'s 76 viewpoints), and a live request edited that map during the round, so the reference had to be rendered again from the same map files; the first verifier's `test-coordinator` run failed partly because the lead edited tracked docs meanwhile (the code hash). Stream A's tests ran without stream B's change, so the bug the merge brought in (a picked-up bundle counted as the newest) showed only in the verifier's run: run the merged tree's `test-coordinator` before handing it to a verifier.

## 2026-12-21: flashlight and night vision (editor viewing aids)

Task prompt: `~/tmp-work/monolith-task-prompts/2026-12-21_flashlight-night-vision.md`. Plan: the lead alone (phases 0–5), one `sonnet` verifier at the end, beside the leak check (the prompt's faster plan).

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| 0 Baseline worktree, build, reference render, scripts | 12 min | ~5 min of work (17:44–17:49), render ~5 min in the background | build 13 s; 113 shots ~4 min 46 s (4 at a time) |
| 1 Design note, `vision.h` | 5 min | ~3 min (beside the render) | none |
| 2 Flashlight: module, `main.c`, shots, wall test | 10 min | ~8 min | builds < 5 s; shots ~1 min |
| 3 Night vision: shader, `ASPECT` bug, fill tuning, checker `--screen` | 10 min | ~10 min | shots ~2 min |
| 4 Keys, flags, HUD, keytable, docs, skills | 20 min | ~12 min | keytable test 1 s |
| 5 Builds, regression (twice: `TIME` flakes, then a frozen copy), reload / restart, bench, records | 30 min | ~30 min (to 18:22) | Windows build ~2 min; regressions ~10 min each (base + new); bench ~2 min |
| Verifier (`sonnet`) and leak check side by side | 20–25 min | ~17 min (18:22–18:39) | leak check 17 min with the verifier's shots beside it |
| Fixes of the verifier's findings | 5–15 min | 0 (none) | an extra LSan shot with both aids, 1 min |
| **Total** | **~1 h 45 min – 2 h 15 min** | **~1 h** (17:44–18:42) | |

Why it was off: the writing steps were shorter than estimated again (one module, one file of wiring), the verifier found nothing to fix, and the leak check ran beside it. What cost time was not on the plan: the regression flaked on `liminal_voxel` and `hysteria-whitespace` because R3D's `TIME` is the wall clock; the cure was a scratch copy of the maps with `TIME` frozen in their two shaders, which every later regression should use from the start.

## 2026-12-22: requests on one map in parallel (work copies, landing, merge agent, parts; the editor's request list)

Task prompt: `~/tmp-work/monolith-task-prompts/2026-12-22_parallel-requests-per-map.md`. Plan: the lead (design note, skills, docs, merges, checks), stream A (`opus`: queue, runner, stub, tests), stream B (`sonnet`: editor), two `sonnet` verifiers.

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| 0, 1: reproduction, design note, GPU measurement, briefs | 30–43 min | ~9 min (20:31–20:40) | build, shots < 1 min each |
| Stream A | 75–130 min | ~59 min (20:39–21:38) | full `test-coordinator` 15 min, single parts 1–6 min |
| Stream B | 25–45 min | ~18 min | pickup test 2 min |
| 4: skills and docs (beside the streams) | 40–55 min | ~5 min for the first version, corrections later | none |
| Baseline of every map (116 shots, `liminal_voxel` 80 of them) | 5–10 min | 14 min beside the streams, 11 min alone (new build) | |
| Merges and three builds | 8–15 min | ~2 min | builds ~20 s |
| Verifier 1 | 25–45 min | ~17 min | full test 14 min beside its own attempts |
| Verifier 2 (read-only) | 1–5 min | ~3 min | none |
| Fixes (2 faults from verifier 2, 5 from verifier 1), cases for them, failing parts again | 25–60 min | ~30 min (21:57–22:27) | `--parallel` 5–6 min, three times; the full run was stopped by low memory, the rest of its parts 11 min |
| Final: every map, leak check | 21–31 min | ~41 min (22:27–23:08) | shots 11 min; leak check 13 min, twice (its own case expected the old rule) |
| Merge into the main checkout, builds, `run_sh` | 5 min | ~1 min | |
| **Total** | **3 h 30 – 5 h 45, likely 4 h 30** | **~2 h 40 min** (20:31–23:08, and a few minutes on 12-23), without the wait for a paused queue (7 h, overnight) | |

Why it was off: writing took far less than estimated again, the lead's part most of all. The independent tester was worth its time: the whole suite had passed, and it still found five ways to lose work. What cost time: a tool change that alters a rule also has to go through `tools/leakcheck.c`'s cases before the leak check starts (13 min lost), and two baseline shots were wrong because they were rendered beside the streams (render a baseline alone, or render differing views again with the old code first).

## 2026-12-24: loading time, draw distance, `main-cap`

Task prompt: `~/tmp-work/monolith-task-prompts/2026-12-24_load-time-draw-distance.md`. Plan: the lead (baseline, sky light, merges, timings, checks), streams A (loading), B (far objects, then work per frame) and C (`main-cap`) on `opus`, two `sonnet` verifiers.

| Phase | Estimated | Measured (clock) | Tool waits in it |
|---|---|---|---|
| Waiting for a running request (it set the baseline) | not in it | ~1 h (07:55-08:56) | - |
| 0, 1: baseline, profile, design note | 85 min | ~19 min (08:56-09:15) | shots, walks < 1 min each |
| Stream A, beside it the sky light (lead) and stream C (18.5 min) | 75 min | ~47 min | |
| Merge of A, phase 3 | 15 min and more | to ~10:15 | builds ~1 min |
| Verifier 1, beside stream B | 20 min | ~30 min | `test variations` ran with it |
| Phase 4: far objects | not split here | ~2 h 35 (to 12:50) | |
| Merge, look pictures, approval | 15 min | ~1 h 10 (to 14:03), most of it the developer's walk | builds ~3 min |
| Phase 5: work per frame | 30 min | ~1 h 20 (to 15:23) | noisy pairs on a busy machine |
| Quiet-machine timings | 35 min | 9 min (15:35-15:44) | one script |
| `test-coordinator` | ~15 min | 14 min | alone |
| Leak check, beside verifier 2 | 9-17 min | 15 min | run twice: fixes came after the first |
| Verifier 2 | 20 min | ~45 min | |

Why it was off: planning and merging were much shorter than estimated, the two parts of stream B longer. Pairs on a busy machine spread from -21 to +46 % and settled nothing; nine quiet minutes did (within 2.5 points). Ask for the quiet machine once, with one script ready.
