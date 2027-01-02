# Code reference

One page per source file whose reference text is too long for a comment at the top of the file: key and flag lists, file formats, rules, environment variables, exit codes. Each of these source files opens with a short comment (what the module is, its key invariants) that ends with `Reference: docs/code/<name>.md`. Where a page here and a user page (such as [command-line.md](../command-line.md) or [map-format.md](../map-format.md)) cover the same thing, the page here is the complete reference and the user page links to it. Where either disagrees with the code, the code decides.

These pages are not part of an export: the exported `monolith_scene.c` / `.h`, `nob.c` and `build.sh` name them as pages of the monolith repository.

## Editor (`src/`)

| Page | Documents |
|---|---|
| [main.md](main.md) | `src/main.c`: every key (walking, spectator, map designer, modes), every command-line flag, the environment variables, the view-only build |
| [launcher.md](launcher.md) | `src/launcher.c`: request bundles, the coordinator and per-request modes, terminals, permissions, models, workspaces |
| [mapedit.md](mapedit.md) | `src/mapedit.c`: manual edits as minimal text edits, entity ids, undo / redo and rebase, the edit-script language |
| [mapcode.md](mapcode.md) | `src/mapcode.c`, `src/mapids.c`: a package's own C code in the editor: accepting, building, loading and swapping it; the generated id header |
| [editmode.md](editmode.md) | `src/editmode.c`: the edit mode (**M**): how edits work, its keys, undo with open requests |
| [transform.md](transform.md) | `src/transform.c`: the transform modal (locks, typed values, snapping) and the rotate gizmo |
| [drawmode.md](drawmode.md) | `src/drawmode.c`: the draw mode: paint atlases, allocation and undo, unwrapping, strokes, saving |
| [modelpicker.md](modelpicker.md) | `src/modelpicker.c`: the model picker's list and thumbnails |
| [idpanel.md](idpanel.md) | `src/idpanel.c`: the id panel (F5) |
| [groupspanel.md](groupspanel.md) | `src/groupspanel.c`: the groups panel (F6) |
| [keyhints.md](keyhints.md) | `src/keytable.c`, `src/keyhints.c`: the one key table (panel, strip, [../keys.md](../keys.md)), the context, the HUD's key-hint strip |
| [hwlimit.md](hwlimit.md) | `src/hwlimit.c`: the temporary GPU and VRAM limits of `--shot` / `--bench --headless` and the VRAM numbers of the bench report |
| [vision.md](vision.md) | `src/vision.c`: the viewing aids, flashlight (L) and night vision (SHIFT+L): state, R3D objects, the screen shader |
| [varview.md](varview.md) | `src/varview.c`: the editor's view of a map's variations (Y, ALT+Y, SHIFT+O, the HUD line, the overlay) |
| [aiprogram.md](aiprogram.md) | `src/aiprogram.c`: the table of AI programs (`MONOLITH_AI`): argument lists, reading their output, prompt files |
| [classifier.md](classifier.md) | `src/classifier.c`: the AI classifier that picks a request's model |
| [input.md](input.md) | `src/input.c`: the keyboard / mouse shim and input scripts |
| [ui.md](ui.md) | `src/ui.c`: fonts, the atlas, shapes and text layout of the editor UI |
| [export.md](export.md) | `src/export.c`: what `--export` writes, its parts (`--export-only`), several exports and overwrite, the runtime without its editor parts |
| [bake.md](bake.md) | `src/bake.c`: `--bake-surface`, baking a surface shader into a tile |
| [dumpscene.md](dumpscene.md) | `src/dumpscene.c`: `--dump-scene`, `--dump-entities`, `--dump-scene-diff`, `--dump-boxes`, `--dump-collision` |
| [flatten.md](flatten.md) | `src/flatten.c`: `--flatten-variation`, a map's text with one variation written into it |

## Runtime and builds

| Page | Documents |
|---|---|
| [lod.md](../../submodules/mr3d/docs/lod.md) | MR3D's `r3d_lod.c` and `.h`: automatic mesh levels of detail (quadric edge collapse onto existing vertices), its API and limits |
| [occlusion.md](../../submodules/mr3d/docs/occlusion.md) | MR3D's `r3d_occlusion.c` and `.h`: which draws stand completely behind large boxes (a small depth buffer on the CPU), its rules and limits |
| [texture-pack.md](../texture-pack.md) | The texture pack `<name>.mapt`: what a map's pack holds, its keys and when an entry counts; `src/packtextures.c`, which writes it |
| [texture_pack.md](../../submodules/mr3d/docs/texture_pack.md) | MR3D's `r3d_texture_pack.c`/`.h` and `r3d_prepared_mesh.c`/`.h`: the pack's format, reader and writer, and stored simplified meshes |
| [texture_stream.md](../../submodules/mr3d/docs/texture_stream.md) | MR3D's `r3d_texture_stream.c` and `.h`: which levels of its textures a scene needs from where the camera is (texture streaming), and how the runtime loads them |
| [monolith_scene.md](monolith_scene.md) | `runtime/monolith_scene.c` and `.h`: overview, minimal use, and the complete `.map` format reference (authoritative) |
| [nob-export.md](nob-export.md) | `runtime/export/nob.c`: the build program shipped in every export (Linux, Windows, web, Android) |
| [nob.md](nob.md) | `nob.c` (repo root): monolith's build program: every `./build.sh` mode, its environment, timing and output |
| [nob-examples.md](nob-examples.md) | `examples/nob.c`: the examples' build program and its modes |

## Tools (`tools/`)

| Page | Documents |
|---|---|
| [run-sh.md](run-sh.md) | `tools/run-sh.c`: the guarded shell: every rule, the hook, the log, its limits |
| [leakcheck.md](leakcheck.md) | `tools/leakcheck.c`: the leak check: what it runs, how leaks are classified |
| [tool.md](tool.md) | `tools/tool.h`: what every tool shares |
| [request-queue.md](request-queue.md) | `tools/request-queue.c`: the request queue on disk |
| [request-queue.md §5a](../request-queue.md#5a-organize-requests-map-files-that-grow-too-large) | `tools/map-lines.c`, `tools/mapsize.h`: the line limit of map-text files |
| [request-runner.md](request-runner.md) | `tools/request-runner.c`: runs the queue for every AI program but Claude Code |
| [agent-run.md](agent-run.md) | `tools/agent-run.c`: helper agents for OpenCode and Codex sessions: start, wait, resume, stop; and its test `tools/test-agent-run.c` |
| [agentproc.md](agentproc.md) | `tools/agentproc.h`: one session of an AI program: start, read, resume, stop |
| [stub-agent.md](stub-agent.md) | `tools/stub-agent.c`: a fake AI program |
| [test-coordinator.md](test-coordinator.md) | `tools/test-coordinator.c`: end-to-end test of the request queue |
| [stub-coordinator.md](stub-coordinator.md) | `tools/stub-coordinator.c`: a fake request coordinator |
| [stub-classifier.md](stub-classifier.md) | `tools/stub-classifier.c`: a fake AI classifier |
| [stub-model.md](stub-model.md) | `tools/stub-model.c`: a stand-in for an AI model, answering from a script |
| [test-guards.md](test-guards.md) | `tools/test-guards.c`: the guard and the prompts of OpenCode and Codex, checked with the real programs |
| [ai-prompt.md](ai-prompt.md) | `tools/ai-prompt.c`: prints an AI program's own prompt |
| [stub-terminal.md](stub-terminal.md) | `tools/stub-terminal.c`: a fake terminal |
| [profile.md](profile.md) | `tools/profile.c`: CPU profile of a monolith run |
| [bench-export-ab.md](bench-export-ab.md) | `tools/bench-export-ab.c`: A/B benchmark of two exports |
| [shotcheck.md](shotcheck.md) | `src/shotcheck.c`: hidden runs take turns on the GPU; what fails a `--shot` |
| [shotwalk.md](shotwalk.md) | `src/shotwalk.c`: more pictures from a `--shot`'s load: `--shot-walk`, how much the mesh levels show while walking, and `--shot-views` |
| [walkroute.md](walkroute.md) | `src/walkroute.c`, `walksearch.c`, `walkshots.c`: `--walk-to`, can a player walk there |
| [ask.md](ask.md) | `src/ask.c`: `--ask`, questions about the map answered as text |
| [shotlist.md](shotlist.md) | `src/shotlist.c`: `--shot-list` and the flags with the same words (`--look-at`, `--look-at-line`, `--orbit`, `--plan`, `--section`) |
| [shotrun.md](shotrun.md) | `src/shotrun.c`: takes those pictures; `--shot-ids`, `--shot-diff`, `--sheet` |
| [shotfind.md](shotfind.md) | `src/shotfind.c`: a camera with a clear view of a place or an object |
| [shotcut.md](shotcut.md) | `src/shotcut.c`: plans and sections |
| [shotids.md](shotids.md) | `src/shotids.c`: a colour per object |
| [shotsheet.md](shotsheet.md) | `src/shotsheet.c`: the sheet, and the difference of two pictures |
| [web-shot.md](web-shot.md) | `tools/web-shot.c`: pictures of a web export from a headless browser |
| [phone-shot.md](phone-shot.md) | `tools/phone-shot.c`: pictures of an Android export (either kind of app) from a phone connected by USB |
| [weakpc.md](weakpc.md) | `tools/weakpc.c`: a bench or shot run under CPU, memory, GPU and VRAM limits |
| [old-monolith.md](old-monolith.md) | `tools/old-monolith.c`: build an older monolith |
| [todo.md](todo.md) | `tools/todo.c`: the developer's task list |
| [ai-todo.md](ai-todo.md) | `tools/ai-todo.c`: the AI's task list |
| [library.md](library.md) | `tools/library.c`: the model catalog: ingest, embed, search, show, pin, check, dump, eval |
| [fetch_asset.md](fetch_asset.md) | `tools/fetch_asset.py`: licence-safe asset downloads |
| [record_asset.md](record_asset.md) | `tools/record_asset.py`: recording an asset's provenance |
| [normalize_model.md](normalize_model.md) | `tools/normalize_model.py`: normalising a model in Blender |

## Tests (`tests/`)

| Page | Documents |
|---|---|
| [harness.md](harness.md) | `tests/examples/harness.h`: the examples' test build: `--shot` and `--bench` without changing their source |
| [export_strip_test.md](export_strip_test.md) | `tests/unit/export_strip_test.c`: an export's runtime has no map-text parser |
| [run_sh_test.md](run_sh_test.md) | `tests/unit/run_sh_test.c`: the test of run-sh: rules, `-c`, lock, log, hook |
