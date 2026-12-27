# Map code

A map can have a C file of its own for what the map text can't say: things that move (doors, platforms, lifts) and effects (rain, snow, heat haze). The same file runs in monolith, in an exported viewer and in your own game, without changes.

The file is `maps/<name>/runtime/map.c`. A new map has one that does nothing yet, with comments. A map without it works too. (The folder `runtime/` at the top of the repo is something else: the program part that draws maps.)

## Running it

Map code is a real program, so monolith asks before it runs any. Until you accept it, the map opens without its code and a line on the screen says so. Read the files in the map's `runtime/` folder first.

| Key | Action |
|---|---|
| **F8** | accept the code as it is now |
| **SHIFT+F8** | accept it, and also every change until you close monolith (useful while you write code) |
| **F7** | turn the movement on or off. Off puts everything back where the map has it. Effects always run |

Without a window: `./build/linux/monolith --map maps/<name> --accept-map-code`. An AI session can't accept code for you.

You need a C compiler (clang or gcc). When you save a file, monolith builds it again in the background and swaps it in. If there is a mistake in it, the old code keeps running and the screen shows the first error.

## Writing it

```c
#include "monolith_scene.h"
#include <raymath.h>
#include "harbour_ids.h"

// 60 times a second: the gate turns slowly
static void Step(MS_Scene *scene, void *state, float step)
{
    static float angle;
    angle += 20.0f * step;
    MS_SetGroupPose(scene, MS_FindGroupById(scene, GRP_GATE_1A2B),
                    QuaternionFromAxisAngle((Vector3){ 0, 1, 0 }, angle * DEG2RAD), Vector3Zero());
}

MS_MAP_CODE(harbour, .fixed_update = Step);
```

The last line lists the functions you use. All of them can be left out:

| Function | Runs |
|---|---|
| `init`, `shutdown` | once at the start and once at the end |
| `changed` | after the map changed: prepare things again |
| `fixed_update` | 60 times a second, for everything that moves |
| `update` | once a picture, for reading keys |
| `draw3d` | in every picture, for effects |
| `draw2d` | in every picture, for text |
| `animated` | says that the picture moves while you stand still |

**Finding objects.** Give the group or line an `id` in the map. monolith writes the file `runtime/<name>_ids.h` with a name for each: `id 40 group "gate"` becomes `GRP_GATE_1A2B`. A single line needs the word `macro` too: `id 50 box … movable macro LIFT` becomes `LINE_LIFT_1A2B`. Don't edit that file.

**Rain.** `maps/liminal_voxel/runtime/rain.c` and its `shaders/rain.glsl` are a complete example. To let it rain on your map, copy both and call them from your `map.c` as that map does. The strength, slant, direction and wetness are four numbers at the top of `rain.c`.

A small game with a gate and a lift is in `examples/09_map_code`. Every detail is in [docs/map-code.md](../docs/map-code.md).
