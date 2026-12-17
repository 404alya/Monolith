# `src/runtimepaint.c`

The script runner of `--runtime-paint-script <file>` ([painting.md](../painting.md) §19.9): runtime paint driven from text, for tests (`tests/runtime-paint/scripts/`) and for checking by hand. It calls only the public API of the scene runtime (`MS_PaintAt`, `MS_RaycastSurface` + `MS_PaintHit`, `MS_PaintRead`, `MS_PaintClearRuntime`, `MS_PaintCommit`, `MS_GetPaintRuntimeStats`, `MS_GetPaintRuntimeAtlas`), so a script exercises what a game does.

```c
bool RtpLoad(RtpScript *s, const char *path);      // parse the whole file first
int  RtpRun(const RtpScript *s, MS_Scene *scene);  // run it, print one line per command
int  RtpPrint(const MS_Scene *scene);              // the `print` command; also after --dump-scene
void RtpFree(RtpScript *s);
```

- **Parsing** (`RtpLoad`) happens before the window opens. Commands are heap records (`MS_PUSH`), lines are read into a heap string of any length, stamp images are loaded with `LoadImage` (as given, else relative to the script's folder) and converted to RGBA8. A bad line prints `file:line: message` and the load fails: `main()` exits 1.
- **Commands**: `paint`, `stamp`, `ray`, `read`, `clear`, `frame`, `print` (the grammar: §19.9). A size is metres, or texels with a trailing `t`; colours are 0..255; `<rot>` degrees about the normal. `paint` and `stamp` call `MS_PaintAt` (the normal is normalised); `ray` casts `MS_RaycastSurface` (100 km) and calls `MS_PaintHit` on the hit (a miss prints `miss`); `read` casts 5 cm above the point along the normal and calls `MS_PaintRead`; `frame` calls `MS_PaintCommit` (the upload a draw would make, so the following `print` shows `lastCommit`); `clear` calls `MS_PaintClearRuntime`.
- **Output** (stdout, one line per command): `runtime-paint: <line>: <ok|miss|off|not-paintable|too-large|full>`; `read`: `ok r g b a`; `print`: the stats line (`keys`, `materials`, `refused`, `regions`, `atlases`, `created`, `growths`, `bytesAdded`, `paints`, `lastCommit rects texels`) and per atlas `atlas <i> material <m> "<name>" <w>x<h> created <yes|no> regions <n> hash <FNV-1a 64 of its pixels>`. A scene loaded without runtime paint prints `off`.
- **Where it runs**: `main()` calls `RtpRun` once, at frame 10 of a `--shot` run, at the first measured frame of a `--bench --headless` run (`docs/code/main.md`).
- `RtpPrint` is also called after `--dump-scene` when `--runtime-paint` is on (the evidence that every surface got its key).

Memory: nothing fixed-size holds content; the only stack buffer formats one path.
