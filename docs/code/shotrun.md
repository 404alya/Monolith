# shotrun.c: the pictures of a run

`src/shotrun.c` / `.h`, used by `src/main.c`. Takes the pictures of [`--shot-list`](shotlist.md) and of the flags with the same words, each with what `--shot-ids`, `--shot-diff` and `--sheet` add. All of them go with `--shot <file>`.

`ShotRunCheck` refuses options that don't go together before anything loads. `ShotRunResolve` finds every camera before the first picture. `ShotRunPictures` takes them after the shot is saved. A size whose picture can't be made (video memory) fails only that picture.

## `--shot-ids`: which object is where

A second picture per picture, `<picture>-ids.png`: every object in a colour of its own, black where there is none. `<picture>-ids.txt` lists them, largest first:

```
# color  share of the picture  map line  copy and part of the line  object  group  material
#ff8891   16.515 %  voxel-test.map:207  copy 0 part 0  box 0  group "ground"  material "cobbles"
```

The first 12 also go to stdout. A pixel's object is what `--pick-at` finds at its middle ([shotids](shotids.md)).

## `--sheet <columns>`

All pictures of the run on one, `out-sheet.png`, 1 to 16 columns, each with its name; besides the single files ([shotsheet](shotsheet.md)).

## `--shot-diff <old map>`: before and after

Every camera of the run on both maps: `--map` is the new one, `<old map>` a package or `.map` file.

| Camera | Files |
|---|---|
| Of the list, or an orbit's side | `out-<name>-before.png`, `out-<name>.png`, `out-<name>-diff.png` |
| The shot's own (also `--look-at`, `--look-at-line`) | `out-before.png`, `out-after.png`, `out-diff.png`; `out.png` is the ordinary shot |
| `--plan`, `--section` | `out-before.png`, `out.png`, `out-diff.png` |

`shot-diff: door: 377 px changed (0.026 %), 377 of them visibly, those within 615 686 .. 660 727`: *visibly* is more than 8 of 255 in a colour channel. A moved object also changes the light around it faintly. How the difference is drawn: [shotsheet](shotsheet.md).

**The order.** Two maps are never loaded at once, and the run holds one drawing slot throughout:

1. The new map is read as text (as in every run) and the cameras are chosen on it.
2. The old map is loaded and drawn (`-before`), then freed, with the renderer closed behind it.
3. The new map is read again, loaded and drawn.

- **Models** are only their bounds in step 1, so a camera near a model can differ from the one a run without `--shot-diff` chooses. To compare from that one, put its printed `camera:` line into the list.
- **`look-at-line`** with a line that makes no object in the new map is looked for in the old map; `old:` in front of the line asks for the old map at once. The output says which map it was.
- **The time is fixed:** while these pictures are drawn, every frame gives shaders the same `TIME` (65537 s), so water stands in the same place before and after. The effects of the map's own code stand still as in every shot (`--effect-time`). Everything else runs on the ordinary clock, which goes on afterwards from where it was. `ShotRunHoldClock` sets GLFW's clock just before `R3D_End`, which reads it. Without `--shot-diff` nothing is changed.
- `--view`, `--eye`, `--look`, `--off`, `--variation` and the graphics settings hold for both maps.
- An old map that can't be loaded ends the run with exit 1, without pictures.
