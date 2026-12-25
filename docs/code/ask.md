# ask.c: questions about the map, answered as text

`src/ask.c` / `.h`, used by `src/main.c` (`--ask`).

```bash
monolith --map <package> --ask questions.txt | grep '^ask'
```

One question per line; `#` starts a comment, blank lines are skipped. All are answered from one load. The whole file is checked before the map loads: the first wrong line ends the run with `file:line: message` and exit 1.

| Question | Answer |
|---|---|
| `near <x> <y> <z> <radius>` | The objects at most `radius` away, nearest first |
| `in <x0> <y0> <z0> <x1> <y1> <z1>` | The objects that touch an area, nearest to its middle first |
| `line [<file>:]<line>` | What a map line made: kind, count, size, where, group, material. A `group` line: everything in that group (all its blocks). Another line, such as a `material`: its text |
| `around <x> <y> <z>` | The first surface up, down and to the four sides, with its distance: a roof, a floor, how far the walls are |
| `ray <x0> <y0> <z0> <x1> <y1> <z1>` | What is hit first between two points, or `free` |
| `under [<file>:]<line>` | What each object of the line rests on, or how far below it the next surface is and what it touches instead. What floats comes first |
| `fits <x> <y> <z>` | Whether a player can stand there: the floor's height, the headroom, or what is in the way |

`<file>` is a map-text file of the package as messages name it (`parts/lake.map:41`); without it the main file.

## The answers

They go to stdout. Every line starts with `ask: `: first the question with its line number in the file, then its answer, indented. Everything else on stdout (`INFO: …`) is not part of them.

```
ask: line 2: near 0 1 0 2.5
ask:   3 objects of 2 map lines, nearest first
ask:   1.428 m  room.map:19  2 x box  size 1 0.8 2  nearest at 1 0 1 .. 2 0.8 3  group "things"  material "blue"
ask:   1.500 m  room.map:26  light  at 0 2.5 0  group "lights"
ask: line 3: under 20
ask:   1.500 m above room.map:11 (box, group "room", material "floor"); touches nothing: it floats
ask: line 4: fits 0 0 0
ask:   yes: floor at y 0.000, room.map:11 (box, group "room", material "floor"); headroom 3.000 m under room.map:17 (box, group "room", material "wall")
```

- Objects of one map line (the copies of a `repeat`, the steps of `stairs`) are one row; the row describes the nearest one, the first one for `line`. At most 20 rows, then `... and 12 more map lines (40 objects)`: ask about a smaller area.
- `at <x0 y0 z0> .. <x1 y1 z1>` are the world bounds. `size` is along the object's own axes, as written.
- Exit 1 when a question names a file or a line that doesn't exist (`error: …`); the others are still answered. A line that makes no object is an ordinary answer.

## How exact

- **Boxes, turned boxes and barriers** are exact everywhere. A **shape** is the box around it, and a **model** its bounds, in `near`, `in` and in what `under` says something touches (`(its bounds)`). In `ray`, `around` and for what lies below something, both are their triangles.
- **`ray` and `around`** see what `--pick` sees: glass counts, barriers don't. A box the point is in is looked out of, and the answer says so.
- **`under`:** two straight boxes are compared exactly, anything else at 25 places of the underside, so a support thinner than the gaps between them can be missed. Contact is up to 1.5 mm. `stands 0.200 m deep in …`: the underside lies that far below the other object's top there, as for a post in the ground or a beam in a wall. At most 500 objects of a line are looked at.
- **`fits`** uses what the player collides with (barriers too, no `collide none`) and the player's own size: 0.6 x 0.6 m, 1.75 m high. The floor is the highest one a step (0.45 m) above the point reaches, or the next below.

## With other flags

- Alone it opens no window, and on a map without models it needs no GPU and no drawing slot. A map with models is loaded in a hidden window, as their triangles come with the GPU load.
- With `--shot`, and all that goes with it (`--shot-list`, …), pictures and answers cost one load. The answers come before the shot is saved. With `--edit-script` they are about the edited map; with `--shot-diff` about the map `--map` names.
- `--variation` holds: what the variation leaves out isn't there.
- Not with `--bench`, `--dump-*`, `--apply-edits`, `--export` and the other runs that do one thing.
