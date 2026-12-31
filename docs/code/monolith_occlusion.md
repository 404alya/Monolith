# monolith_occlusion

`runtime/monolith_occlusion.h` / `.c`: which draws stand completely behind large boxes. A small depth buffer on the CPU is filled with the boxes that cover the most of the picture; then the bounds of each draw are compared with it. Plain C11 on libc and libm: no raylib, no R3D, no editor, no global state. The scene runtime is its only user (region "Draws behind large boxes" in `runtime/monolith_scene.c`, [monolith_scene.md](monolith_scene.md)).

## API

| Call | Does |
|---|---|
| `MO_Begin(b, width, height, view)` | Empties the buffer for a view (`MO_View`: eye, axes, half extents, clip planes, perspective or orthographic). Allocates only when the size changes. False: out of memory |
| `MO_AddBox(b, min, max, faces)` | Adds a solid box. `faces`: which of its six faces are drawn (+x -x +y -y +z -z; `MO_ALL_FACES`). False when it covers no whole pixel or can't be used |
| `MO_Finish(b)` | After the last box: notes the least cover of every 8 x 8 pixels, which makes the questions many times faster. Without it the answers are the same |
| `MO_Hidden(b, min, max)` | Whether everything within the bounds is certainly behind the boxes added so far. It changes nothing: the same question gets the same answer until the next `MO_Begin` or `MO_AddBox` |
| `MO_Free(b)` | Frees it (`{ 0 }` afterwards) |

## How it decides

A pixel of the buffer holds how near its cover is: 1 / depth for a perspective view, `far - depth` for an orthographic one. Both are linear over the picture for a plane, so a plane's least and greatest value within a pixel are at its corners, and nothing has to be sampled.

- **A box covers** the pixels that lie completely in its outline (the convex hull of its projected corners), with the farthest point its front has in the pixel. Boxes don't add up within one pixel: a pixel two boxes share stays open, and a gap between two walls stays open however thin it is.
- **A draw is hidden** only when in every pixel its bounds touch the cover is nearer than the nearest point the bounds can have there. Bounds that reach the near plane, or are out of the picture, are never hidden.
- **Every rounding goes to "visible".** Outlines shrink for a cover and grow for a question by 0.05 pixels, the rows' floats are rounded away from "hidden", and a cover has to be nearer by 8 steps of a 24-bit depth buffer plus 2 mm.
- **The near plane.** A box the near plane could cut open within the picture (the camera in it or right at it) covers nothing. A long wall beside the camera reaches behind it, but the near plane cuts it outside the picture: it counts, with the part in front.
- **Faces that aren't drawn.** Where another box covers a face it isn't in the mesh, and one sees the other box there. Where the two meet along an edge they don't share corner for corner, the graphics card can leave single pixels open, and what stands behind shows in them. So such a box covers with each of its drawn faces alone, never across the edge to the missing one.

## How it stays cheap

Most questions are settled without looking at pixels: hidden when every 8 x 8 tile the bounds' rectangle touches is covered nearer than the nearest point of the bounds; seen when the middle of the bounds, or one of their corners moved a little inward, isn't covered. Only the others go pixel by pixel, and only over the tiles that are left open.

## Limits

Boxes turned by an angle, shapes and models cover nothing. A draw is judged by its bounds: a wide, thin or L-shaped draw has much larger bounds than itself and is drawn more often than needed. Two boxes that together cover a pixel leave it open.

## Test

`./build.sh test occlusion` (`tests/unit/occlusion_test.c`): made-up boxes (hidden, one pixel visible, a gap between two walls, the near plane, the camera in a box, missing faces, an orthographic and a leaning camera), then random scenes in which every "hidden" is checked with exact rays, with the address and undefined behaviour sanitizers.
