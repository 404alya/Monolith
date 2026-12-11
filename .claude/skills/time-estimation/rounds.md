# Measured round times

What tasks really took, on the developer's machine, for the `time-estimator` subagent (the `time-estimation` skill). Times are wall clock from logs and file mtimes; the developer's own waits are listed apart and not in the totals. Newest entry last.

## Rules of thumb (update when an entry shows a step off twice)

| Step | Measured | Notes |
|---|---|---|
| Fresh baseline build of HEAD in a scratch worktree (`R3D_DIR` = main checkout) | ~2 min | incremental R3D, monolith from scratch (~11 s of compiling) |
| Regression of every package (11 packages: dumps, compile, 47 viewpoint shots) | ~2–3 min per run | `--show-notes`-style variants are a second run |
| `./build.sh` after a change | < 1 min | incremental |
| `./build.sh --win` + `./build.sh examples` | ~2–3 min | |
| `./build.sh test` (all 12 unit tests) | ~10–15 min | the paint-grid test is most of it; run single tests (`./build.sh test parse_error`) while working |
| `--export` of a small package + `./build.sh` in it | ~2 min | prebuilt libraries |
| `build/tools/leakcheck` | ~9 min | once, at the end |
| Independent verifier agent (dumps, shots, scripts, export) | ~5 min | it re-renders its own baseline |
| Writing code for a new map statement end to end (parser, dumps, drawing, edit ops, keys) | ~15–20 min | the edit-mode keys and `mapedit.c` ops were the largest part |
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
