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
