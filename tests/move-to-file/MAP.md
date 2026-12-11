# move-to-file: test package

Not a level: a small package of groups with comment blocks above, inside and away from their `group`
lines, for the edit-script command `move-to-file` (`docs/code/mapedit.md` "move-to-file") and its
test (`./build.sh test move_to_file`, the cases in `tests/move-to-file-cases/`). Keep it small and
self-contained (no external assets); a change to its map files changes every case's expected files.
`parts/tail.map` (imported near the top) ends with an empty `group "crates"` line.

## Style and mood

Plain grey and stone blocks on the default daylight environment.

## Scale and walkability

- A 40 x 40 m slab at y 0; the blocks are 1 to 3 m tall.
- The groups "piers" and "docks" (at the end) hold comments, blank lines and notes inside their blocks.
- "yard" has a `use` line with an end-of-line comment; "run a" .. "run c" are blocks in a row with blank lines between them.
