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
