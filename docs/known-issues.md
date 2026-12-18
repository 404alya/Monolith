# Known issues

Short version for people: [docs-simple/troubleshooting.md](../docs-simple/troubleshooting.md).

Open questions that need a decision, and what automated checks can't cover. Limitations by design are in [architecture.md](architecture.md) §6, GPU memory costs in §7.

## Open decisions

Each open item below also has an entry in the AI's task list (`build/tools/ai-todo list`; [CONTRIBUTING.md](../CONTRIBUTING.md#bugs-and-tasks)).
1. **R3D's contrast step clips dark values to black.** `color.contrast` is applied in linear space after tonemapping (`submodules/r3d/shaders/post/output.frag`, `Adjustments()`): everything below 0.5·(1−1/c) becomes pure black. Fixing it in R3D (contrast around mid-grey in a perceptual space) would change the monolith map's look, so maps keep contrast 1 where it matters instead.
2. **R3D texture path overflow:** `r3d_importer_texture.c` joins the model folder and the texture path into a 256-byte stack buffer without a bounds check. The map loader rejects joins that would reach 256 bytes, so maps can't trigger it; R3D itself is unpatched.
3. **An assimp leak** of about 1.4 KB when a glTF buffer file is shorter than declared, in assimp's own glTF code; not patched.
4. **Not checked yet:** FBX / DAE external references; symlinks inside a package that point outside it.
5. An i3 / sway `for_window` rule for `monolith-claude:` terminals (avoids a brief flash before the window moves to its workspace); the Quaternius licence policy; the medium / low shadow map size.
6. **Exported viewer built with gcc differs by a few pixels.** An export's `build.sh` compiles with `cc`; where that is gcc, the viewer can differ from monolith by 1–67 px on some views (`tests/variations` view 1; `maps/pine_forest` 1 px), from float results, not from variations. `CC=clang ./build.sh` in the export matches exactly. Open: prefer clang in the export's build, or document it.
7. **Variations, open from the round of 2026-12-09** ([variations.md](variations.md)): the editor's variation overlay doesn't yet outline where a moved or resized object stands in variation 0 (it needs the base records kept); maps with a paint layer build each variation's set in full, without sharing pieces; the cross-set mesh copy `MS_MakeGroupMovable` makes on a map with built variations has no load-loop test of its own (the group-mix ground bug was in the same copy path).

8. **The web export is tested on one machine** ([web-export.md](web-export.md)): an RTX 4050 on Linux, in a Chromium browser and Firefox, headless. Other GPUs, Windows, macOS, phones and Safari are untested.

## Only testable by hand

 snip mode (C, drag, Shift+drag, Esc / right click / C, Enter); the edit mode (M: arrows / PgUp / PgDn with and without Ctrl, N, R / Shift+R, Delete, Ctrl+D, I and the model picker (typing, the list keys, Enter at the cursor, Esc, I to close), Ctrl+I and its id panel (typing, Enter, Esc, Backspace), Ctrl+Z / Ctrl+Shift+Z, Ctrl+S and the unsaved count, leaving the mode with unsaved edits, Ctrl+S in the prompt box, the rebase after an outside change and Ctrl+Shift+Delete, the unsaved/ file on close, the warning while a request runs on the map; its operations themselves are covered by `--apply-edits` and, live, by `--edit-script`); closing request terminals (K, Shift+K, Ctrl+K n); the F2 panel (presets, rows, Reset, a restart to check the settings stick); walking through the maps (collision, passing under tree crowns, steps); variations in the editor (**Y** / **Shift+Y**, the **Alt+Y** list with typing, **Shift+O** and its hover labels and clicks on absent objects, **Ctrl+Y** in the groups panel, the F2 *Variation* row, an edit while a variation is on screen) and **V** in an exported viewer; their effects are covered by `--variation`, `--switch-variation`, `--group-variation`, `--entity-variation` and the edit script's `variation`.
