# pivots: test package

Not a level: a small package of pivots, group ids and movable objects (`docs/movable-objects.md`) for the
engine's tests. Its dumps (`--dump-scene`, `--dump-entities`) show every pivot, written and default, the
group records with their ids and the movable units; dumps from the text and from `--compile` must match;
edit scripts move, turn, scale, resize, duplicate and split its doors and check that their pivots follow;
`examples/06_doors` swings its doors. Keep it small and self-contained.

## Style and mood

Plain coloured blocks on the default daylight environment (the `--new-map` template): a stone wall
with doorways, brown doors, grey frames.

## Scale and walkability

- Player: radius 0.3 m, height 1.75 m, eye at 1.62 m; steps up to 0.45 m; jumps ~0.9 m.
- The wall stands at z −4.1 … −3.9, 3 m high, with doorways at x −0.5 … 0.5 and 5.5 … 6.5 (2.2 m high).

## Objects

- `id 21`: the single-line door in the west doorway, `pivot edge -x -z movable`.
- `id 23`: a door turned 30°, hinged at its own −x −z edge.
- `id 40 group "door: east"`: the door group (panel `id 41`, frame post `id 42`, handle model `id 43`,
  shadowed lamp `id 44`), its pivot the world point 5.5 0 −4 (the hinge).
- `id 50`: a row of three movable doors, each turning about its own copy of the world pivot.
- `id 60`–`63`: a pivot on a shape, a barrier, stairs and a model.
- `id 70 group "gate: north"`: a group of two statements, `pivot edge -x -z` (of the group's bounds).

## Groups and landmarks

`ground`, `walls`, `doors: single`, `door: east` (id 40), `doors: row`, `pivots: kinds`, `gate: north` (id 70).
