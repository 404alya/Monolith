# shotfind.c: a clear view of a place or an object

`src/shotfind.c` / `.h`, used by [shotrun](shotrun.md) for `look-at`, `look-at-line` and `orbit`. Needs only the parsed scene and its ray casts, no GPU.

**What should be seen** is a set of points: a grid on each side of the object that nothing covers. For a place it is the point itself and up to six around it. An object of more than 12 m radius, or one that is hidden as a whole, is looked at in one open spot instead: the nearest to its middle, undersides last.

**The places tried:** 16 directions, 7 heights and 7 distances around it. A place counts only when 15 cm around the eye are free (`MS_Collides`) and at least 30 % of the points that face it are in the picture and not hidden. The best one shows the most of the object, from a little above, not too steep, close enough to fill the picture, and with nothing right in front of the lens.

The places are rated by several threads ([workers](../../src/workers.h)), and the first of the best ones wins: the same map and size give the same camera every time. Eye and angles are rounded to 1 cm and 0.1 degrees before they are rated, so the printed line is exactly the camera used.

`orbit` keeps its direction and tries 20, 35, 8 and 52 degrees above the place, then the same from 80, 64, 50, 40 and 30 % of the distance, before it gives a side up.

**Limits:** glass counts as in the way, as for `--pick`. A dark place stays dark. An object inside others (the lowest sheet of a stack) has no clear view, and the message names what covers it. Lights and barriers are invisible: use `look-at` with their position.
