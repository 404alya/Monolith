# shotcut.c: the map cut open

`src/shotcut.c` / `.h`, used by [shotrun](shotrun.md) for `plan` and `section`. A picture without perspective, in flat surface colours: no light, shadows, fog or sky.

| Cut | Shows | Right | The other way |
|---|---|---|---|
| `plan <y>` | everything below the height, from above | +x | +z down |
| `section x <at>` | everything beyond it toward +x | +z | +y up |
| `section z <at>` | everything beyond it toward -z | +x | +y up |

- What the plane cuts through is solid red-brown, except see-through materials. Dark blue-grey: nothing there. Thin dark lines separate objects at different depths.
- **Area:** without one, 24 m high around the shot's camera. It is widened to the picture's shape, never cropped; the `camera:` line has the result.
- `plan: <name>: 0.026667 m per pixel, x to the right, z down`: with the area, a pixel `(px, py)` of a plan is at `x0 + (px + 0.5) * m`, `z0 + (py + 0.5) * m`. In a section `py` counts from `y1` down.

**How it works.** A ray per pixel starts at the plane: an object it starts in is cut, otherwise the first one it meets is seen (`ShotCutIds`, which is also the cut's `--shot-ids`). A few ordinary frames from the middle of the cut bring the area's meshes into memory; GL errors of those frames appear in the log but don't count, as nothing of them is in the picture. Then one frame with a flat camera whose near plane is the cut draws the colours. R3D's lamps fail with a flat camera, so that frame is drawn without lamps, and environment, output mode and depth clamp are put back after it.
