# doors: the scene of examples/06_doors

Not a level: `tests/pivots` (the doors of `docs/movable-objects.md`: a movable box door hinged at its edge,
a door group with a group id, a turned movable door, a row of movable doors, a pivot on each kind of line)
plus one static shadowed lamp in front of the single-line door, so the example shows a door's shadow
following it in the sun and in a shadowed point light's range. Keep it in step with `tests/pivots/pivots.map`.

## Objects

- `id 21`: the single-line door in the west doorway, `pivot edge -x -z movable`.
- `id 40 group "door: east"`: the door group (panel, frame post, handle model, shadowed lamp), pivot 5.5 0 −4.
- `id 25` (group `lamps`): the static shadowed lamp in front of door 21.
- The model `models/rock_largeA.glb` (the door group's handle) is copied from `tests/pivots/models` by
  `examples/nob.c` (one copy of the file in the repo; its licence row is in `ASSETS.md`).
