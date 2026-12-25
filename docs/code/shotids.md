# shotids.c: a colour per object

`src/shotids.c` / `.h`, used by [shotrun](shotrun.md) (`--shot-ids`) and [shotcut](shotcut.md).

`ShotIdsCamera` casts the ray of `--pick-at` (`DesignerPickAt`) through the middle of every pixel, rows shared among threads ([workers](../../src/workers.h)). `ShotIdsSave` counts the pixels per object, gives each a colour by its rank, no two the same, and writes the picture and the list. What a pick can't hit (lights, barriers, rain) isn't in it; glass is.
