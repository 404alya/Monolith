# notes: test package

Not a level: a small package of `note` lines (editor-only text, `docs/map-format.md` §2.11) for the
engine's tests. Notes are never part of the game: shots of it must be identical with and without
its `note` lines (they are drawn only with the editor's notes overlay, `--show-notes` in a shot);
dumps from `--compile` must equal the text's minus the `note` lines; the compiled map and an export
must not contain the marker `NOTEMARK-7f3a`; edit scripts move, retext, add, duplicate and remove
notes. Keep it small and self-contained (no external assets).

## Style and mood

Plain coloured blocks on the default daylight environment (the `--new-map` template).

## Scale and walkability

- Player: radius 0.3 m, height 1.75 m, eye at 1.62 m; steps up to 0.45 m; jumps ~0.9 m.
- The ledge (x 4 .. 10, z −6 .. 0, top y 2), a wall at x −6 .. −5, a post at (2, 0, −12), a door
  box in `parts/door.map` at x 12.

## Materials and palette

`stone` (the ledge, the wall, the door), `post` (green), `default` (the ground).

## Lighting and atmosphere

The built-in daylight environment, unchanged.

## Rules for new content

Boxes and notes only; no models, textures or shaders. One note of each case: plain, `size` and
`color`, `id`, odd text (`#`, quotes, UTF-8), imported, imported with `id`.
