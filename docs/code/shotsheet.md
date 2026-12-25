# shotsheet.c: pictures made from pictures

`src/shotsheet.c` / `.h`, used by [shotrun](shotrun.md).

**The sheet** (`--sheet`): `SheetBegin`, then a smaller copy of every saved picture (`SheetAdd`), then `SheetSave`. At most 1920 px wide, a picture at most 640 px, never enlarged. Pictures of `--shot-ids` are left out. With `--shot-diff` a camera's before, after and difference follow each other: 3 columns give a row per camera.

**The difference** (`ShotDiffMake`): the new picture pale and grey; pixels that differ visibly (more than 8 of 255 in a channel) magenta, fainter ones orange. A red frame around every patch of visible changes; without a visible one, around the faint ones.
