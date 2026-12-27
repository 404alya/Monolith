# gate: the scene of examples/09_map_code

Not a level: a small yard that shows a map's own code (`runtime/map.c`, [docs/map-code.md](../../../docs/map-code.md)).

- `id 40 group "gate"`: opens and closes, turned about its left edge by the code.
- `id 50 … macro LIFT`: a movable platform the code moves up and down.
- Variation `busy`: one more crate, so that the code sees a change of the scene.
- `shaders/signal.glsl`: a screen shader the code adds, a band of light that crosses the picture.
