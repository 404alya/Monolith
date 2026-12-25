# `src/walkroute.c`, `src/walksearch.c`, `src/walkshots.c`: `--walk-to`

Can a player walk from here to there? `--walk-to` answers with the player's real movement: `PlayerStep` (`src/player.c`), driven without a window, at 60 steps a second. The same command on the same map always gives the same answer.

```bash
monolith --map <package> --walk-to 0 -6 -20                      # from the map's spawn; monolith finds the way
monolith --map <package> --walk-from 2 0 5 --walk-to 9 3 5       # from another place
monolith --map <package> --walk-to 9 3 5 --walk-via 4 0 5 --walk-via 9 0 5    # along these points, straight from one to the next
monolith --map <package> --walk-to 9 3 5 --shot out.png          # and pictures along the way
```

It is not `--shot-walk` ([shotwalk.md](shotwalk.md)): that moves a camera along a straight line, through walls too, and measures the mesh levels.

## Flags

| Flag | Meaning |
|---|---|
| `--walk-to <x y z>` | the target: where the **feet** stand (up to 1 m above the floor is fine) |
| `--walk-from <x y z>` | the start; without it the map's spawn (whatever is under it) |
| `--walk-via <x y z>` | a point on the way, repeatable, in order. With one of these nothing is searched: the player walks straight from point to point and comes to a stand at each |
| `--walk-straight` | walk straight to the target, without a search |
| `--walk-jump` | the player may jump (0.84 m up): onto what stops it, and, walking straight, over a gap |
| `--walk-grid <m>` | the search's cell, 0.05 to 0.5 (default 0.25). A smaller one finds ways through openings under about 0.85 m that don't lie on the grid, and takes longer |
| `--walk-every <m>` | with `--shot`: metres between two pictures (default 5) |

`--walk-to` goes alone or with `--shot`, and with `--variation`, `--pose` and the like, which it respects. `--edit-script`, `--input-script`, `--bench`, the dumps and the other modes are refused beside it.

**Window:** none, unless `--shot` is given or a model of the map collides (`collide none` on every model: no window). A model's size is known only from its file, which is loaded through the GPU: then it runs in a hidden window and takes a drawing slot, as `--dump-scene` does.

## Output

One line per fact, on stdout, each beginning with `walk-to:`. **Exit status** 0: arrived. 1: not arrived, or an error; an error is a line on stderr that begins with `monolith:` and names the flag (a point inside something, with the nearest free place; above no floor; too high above its floor).

```
walk-to: way found, the same again: --walk-from 0.000 0.001 20.000 --walk-via ... --walk-to 0.000 -5.937 -20.000
walk-to: arrived: 85.02 m in 38.5 s, 5 points
```

The first line's flags walk the same way without a search: keep it to check that way again after an edit.

```
walk-to: stuck at 2.693 0.000 0.000, 3.34 m before point 1 of 1 (after 2.69 m): step too high (0.46 m, the player takes 0.45 m): parts/a.map:4 (box, copy 0)
```

| What stopped it | When |
|---|---|
| `wall (h m high)` | higher than 1 m; named after what stands at the feet |
| `step too high (h m, …)` | up to 1 m; named after what makes its top |
| `step of h m that the player's step up doesn't take` | low enough, but several objects in one step: `PlayerStep` climbs one at a time |
| `too steep` | a turned box without a face the player may walk on |
| `headroom too low (h m, …)` | something hangs too low, over the floor or over the step ahead |
| `opening too narrow (w m, …)` | a wall with an opening straight ahead, narrower than the player |
| `a drop (h m)` | the player fell and the point is up where it fell from: the place is the edge |
| `the point is on another floor` | right over or under the point |

`walk-to: 1 drop of more than a step, …` beside `arrived` means that the player fell somewhere on the way: it can't walk back there. Hops down a stair don't count.

When no way is found:

```
walk-to: no way found: nothing leads into the place round the target (700000 places on a 0.25 m grid; no proof that there is none)
walk-to: nearest place reached: -32.125 -7.749 -43.625, 4.48 m from the target
walk-to: from there toward -32.125 -5.937 -44.625: headroom too low (1.35 m, …): parts/x.map:1250 (box, copy 0, group "…")
```

"Nearest" is where the places the player reaches come nearest to the places that lead to the target, so a closed room names its wall, not the point in its middle. A `movable` object (a door) that is the reason is named as such: `a movable object is in the way at …; with it moved away there is a way`. Doors count as the map (and `--pose`) places them; every one that stopped the search is moved away, the search made again, and all are put back.

**It is no proof that no way exists.** The search doesn't know: ways that need a run or a jump over a gap, openings between the grid's cells, diagonal squeezes. The other direction is certain: a way that is reported was walked.

## The player

0.6 m wide, 1.75 m high, steps of 0.45 m, 3.2 m/s (`src/player.h`). It doesn't crouch. A game with other numbers gets other answers: a package's own reach check (its `MAP.md` names it) stays the one that counts for its game.

An opening must be higher than 1.75 m: stepping up puts the player a millimetre above the step, so exactly 1.75 m over a stair stops it.

A slab tilted about one axis is walkable however steep it is: `MS_ColliderTop` goes by the most upward of all the box's faces, which at 60 degrees is its end. That is how the player in monolith moves, so `--walk-to` says so too.

## With `--shot`

After the shot itself: `<shot without .png>-walk-<n>.png` every `--walk-every` metres (at most about 40: on a long way the distance grows), at eye height, looking where the walk goes, and `…-walk-stuck.png` from the place where it got stuck, or from the nearest place reached, toward the target. Each is drawn 4 times (as `--shot-views`): compare them only with pictures made the same way.

## How it works

**The walk** (`WalkLeg`): a direction toward the point, or none to stop. The key is let go where the glide ends at the point; the last centimetres are single short taps. Less than 1 cm of way in half a second is stuck. `Obstacle` then asks the scene's colliders what is there.

**The search** (`walksearch.c`): A* over places to stand (a grid cell and a floor's height; a column has as many places as floors), made when the search gets to them, so a short way never looks at the rest of the map. A move to the next cell is plain if the body fits along it at the same height; anything else is made by `PlayerStep` itself. A fall costs more than a way round. The way found is walked: each leg as far as it holds straight, then the whole. Where the walk gets stuck between two cells, that move is closed and the search goes on, up to 50 times.

**No way:** after 200 000 places the search asks the other way round: every place that leads to the target, up to 100 000. When that ends without the start, nothing leads in; the search then looks at 500 000 more, heading straight for the target, to say where the player comes nearest. When the target can be entered from a large area, only the whole map answers "no": a line on stderr every 500 000 places shows the progress, and at 24 million it gives up and says so.

## Tests

`./build.sh test walkroute` (`tests/unit/walkroute_test.c`): a small map per kind of obstacle, a spiral stair, rooms, stairs beside a drop, a closed door. With arguments it walks in a real package: `./build.sh test walkroute -- <package> <from x y z> <to x y z> [straight] [jump]`.
