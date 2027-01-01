# shotwalk.c: how much the mesh levels show while walking

`src/shotwalk.c` / `.h`, used by `src/main.c` (`--shot-walk`).

A still picture can't show an object that comes or goes. `--shot-walk` loads the map once, moves the camera along a straight line in equal steps, and at every place draws the scene twice: with the mesh levels (the scene's *LOD pixels*), and with *LOD pixels* 0 (every box drawn). The two pictures are compared.

```bash
monolith --map <package> --view 1 --look 180 0 --shot out.png --shot-walk x0 y0 z0 x1 y1 z1 <steps>
```

`x0 y0 z0` and `x1 y1 z1` are eye positions, `<steps>` is 1 to 10000 (`steps` + 1 places). The view direction is the shot's (`--view`, `--look`), and so are the size, the settings and `--off`. `--shot` is needed: its picture is taken first, from its own camera, then the table goes to stdout.

| Column | Meaning |
|---|---|
| `step`, `x`, `y`, `z` | The place |
| `changed` | Pixels that differ at all between the two pictures |
| `visible` | Pixels where a colour channel differs by more than 8 of 255 |
| `jump` | How much `visible` changed since the step before |
| `largest` | The largest connected patch of visible pixels: about the size of the largest object missing |

The last line has the largest jump, its step, and the sum of all jumps.

- With `--settings-set lod_pixels=0` both pictures are the same: every number must be 0. Anything else means the map draws differently from frame to frame (a shader that reads `TIME`).
- The effects of the map's own code stand still, as in every shot (`--effect-time`).
- Each picture is the second of two frames drawn at its place.
- `SettleTextures`: with texture streaming every frame drawn for a picture (here, in `walkshots.c`, a 3D snip, the eyedropper) first waits for the textures its camera needs. Without it nothing changes.
- Exit status 1: a picture could not be read, or something failed that fails a shot ([shotcheck](shotcheck.md)).

## Every viewpoint from one load

`--shot out.png --shot-views` saves `out-1.png`, `out-2.png`, … after the shot itself: one picture per viewpoint, the fourth frame drawn there. For comparing two builds over a whole map without loading it once per picture. Compare such pictures only with pictures made the same way.

For other cameras: `--shot-list` ([shotlist](shotlist.md)).
