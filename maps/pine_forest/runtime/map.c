// pine_forest's own code: moving things, effects, weather, text. It runs in the editor, in exports and in games.
// It does nothing yet. Fill in what the map needs and delete the rest; a map without this file works too.
// Every function a map's code can have, and the calls it can use: monolith's docs/map-code.md
//
// More files: put them next to this one and #include them here (only map.c is compiled).
// Lines and groups with a `macro` in the map get a name in a generated header, pine_forest_ids.h.

#include "monolith_scene.h"

// Once, when the map is loaded. *state: whatever the other functions need (NULL: nothing)
static bool Init(MS_Scene *scene, void **state)
{
    return true;
}

// Behaviour: called in steps of the same length, whatever the frame rate
static void Step(MS_Scene *scene, void *state, float step)
{
}

// Effects: every frame, after the scene's own geometry. The same time gives the same picture
static void Draw(MS_Scene *scene, void *state, double time)
{
}

// Frees what Init made
static void Shutdown(MS_Scene *scene, void *state)
{
}

MS_MAP_CODE(pine_forest, .init = Init, .fixed_update = Step, .draw3d = Draw, .shutdown = Shutdown);
