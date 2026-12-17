// 08_runtime_paint -- a game paints on the level while it runs: marks, scorches, footprints, pixel art
//
// A scene loaded with MS_LoadOptions.runtimePaint = true gives every surface that can take paint a paint
// key at load. MS_PaintAt / MS_PaintHit then paint a brush onto a surface (a wall, a floor, a shape, a
// model) by changing memory only; the changed texels reach the GPU once at the start of the next
// MS_Draw. The mark is on its surface (cut at its edges, lit and shadowed with it, in its draws: no new
// geometry), on the material's paint grid where it has one, and stays for the session until
// MS_PaintClearRuntime. Built like an exported game: the runtime without its editor parts. See README.md.
//
//   runtime_paint [package] [--view <n>] [--auto]
//     package   default: scene/ next to the executable (monolith's tests/runtime-paint, compiled)
//     --view    start at viewpoint n (1-based)
//     --auto    paint a sweep of marks over the first 20 frames without any input (a still shot of the
//               example: the test build's --shot has no mouse)
//   Interactive: LEFT mouse button paints where the cross hair points (hold it to drag a line), 1 blood,
//   2 scorch (multiply), 3 smiley stamp, 4 pixel (one paint-grid cell), 5 erase; C clears all paint;
//   LEFT/RIGHT viewpoints; right mouse button + WASD/QE flies.

#include "monolith_scene.h"
#include <raymath.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    MS_PaintBrush brush;
} Tool;

// The brushes: what the game decides per mark. Size is in metres along the surface (or texels).
static Tool tools[] = {
    { "blood",    { .size = 0.45f, .color = { 150, 20, 28, 255 }, .blend = MS_PAINT_OVER, .shape = MS_PAINT_DISC } },
    { "scorch",   { .size = 0.9f, .color = { 70, 60, 55, 255 }, .blend = MS_PAINT_MULTIPLY, .shape = MS_PAINT_DISC } },
    { "smiley",   { .size = 0.6f, .color = { 255, 255, 255, 255 }, .blend = MS_PAINT_OVER } },    // .stamp is set at run time
    { "pixel",    { .size = 1.0f, .sizeInTexels = true, .color = { 40, 200, 90, 255 }, .blend = MS_PAINT_REPLACE, .shape = MS_PAINT_SQUARE } },
    { "erase",    { .size = 0.5f, .color = { 0, 0, 0, 255 }, .blend = MS_PAINT_ERASE, .shape = MS_PAINT_DISC } },
};
#define TOOL_COUNT ((int)(sizeof(tools) / sizeof(tools[0])))

// A 16 x 16 smiley made in code: the game's own image (a stamp is any Image)
static Image MakeSmiley(void)
{
    Image img = GenImageColor(16, 16, BLANK);
    ImageDrawCircle(&img, 8, 8, 7, (Color){ 255, 215, 40, 255 });
    ImageDrawRectangle(&img, 5, 5, 2, 3, (Color){ 30, 30, 30, 255 });
    ImageDrawRectangle(&img, 9, 5, 2, 3, (Color){ 30, 30, 30, 255 });
    ImageDrawRectangle(&img, 5, 10, 6, 1, (Color){ 30, 30, 30, 255 });
    ImageDrawRectangle(&img, 4, 9, 1, 1, (Color){ 30, 30, 30, 255 });
    ImageDrawRectangle(&img, 11, 9, 1, 1, (Color){ 30, 30, 30, 255 });
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    return img;
}

// Paints with `tool` at the point the ray from the camera through screen point `at` hits. What the game
// does with the result is its own business: here a status other than OK is only counted.
static MS_PaintStatus PaintThrough(MS_Scene *scene, Camera3D camera, Vector2 at, const Tool *tool, float rotation)
{
    Ray ray = GetScreenToWorldRay(at, camera);
    MS_SurfaceHit hit;
    if (!MS_RaycastSurface(scene, ray.position, ray.direction, 200.0f, &hit)) return MS_PAINT_MISS;
    MS_PaintBrush brush = tool->brush;
    brush.rotation = rotation;
    return MS_PaintHit(scene, &hit, &brush);     // (no second raycast)
}

static Camera3D ViewpointCamera(const MS_Scene *s, int i)
{
    return (Camera3D){ .position = s->viewpoints[i].eye, .target = s->viewpoints[i].target, .up = { 0, 1, 0 },
                       .fovy = 70.0f, .projection = CAMERA_PERSPECTIVE };
}

int main(int argc, char **argv)
{
    const char *package = NULL;
    int view = 0;
    bool autoPaint = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--view") == 0 && i + 1 < argc) view = atoi(argv[++i]) - 1;
        else if (strcmp(argv[i], "--auto") == 0) autoPaint = true;
        else if (argv[i][0] != '-') package = argv[i];
    }
    if (!package) package = TextFormat("%sscene", GetApplicationDirectory());

    // The peek (no GPU) gives the shadow map size before R3D_Init
    MS_Scene *peek = MS_Load(package, &(MS_LoadOptions){ .noGpu = true });
    if (!peek) { fprintf(stderr, "%s\n", MS_LastError()); MS_ClearError(); return 1; }
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(1280, 720, "runtime paint");
    SetTargetFPS(60);
    MS_SetInitHints(peek);
    MS_Unload(peek);
    R3D_Init(GetScreenWidth(), GetScreenHeight());
    R3D_SetAntiAliasingMode(R3D_ANTI_ALIASING_MODE_FXAA);
    MS_InitRenderer();

    // The load option: every surface that can take paint gets a paint key here. A game that never paints
    // leaves it off and loads exactly as before.
    MS_Scene *scene = MS_Load(package, &(MS_LoadOptions){ .runtimePaint = true });
    if (!scene) { fprintf(stderr, "%s\n", MS_LastError()); MS_ClearError(); return 1; }
    MS_ApplyEnvironment(scene);
    MS_PaintRuntimeStats stats;
    if (MS_GetPaintRuntimeStats(scene, &stats))
        printf("runtime paint: %d surfaces can take paint (%d materials, %d refused)\n", stats.keys, stats.paintableMaterials,
               stats.refusedMaterials);

    Image smiley = MakeSmiley();
    tools[2].brush.stamp = &smiley;     // (the brush only points at it: kept alive for the session)

    if (view < 0 || view >= scene->viewpointCount) view = 0;
    Camera3D camera = ViewpointCamera(scene, view);
    int tool = 0, frames = 0, painted = 0;
    Vector2 last = { -1, -1 };
    while (!WindowShouldClose()) {
        int step = IsKeyPressed(KEY_RIGHT) - IsKeyPressed(KEY_LEFT);
        if (step) {
            view = (view + step + scene->viewpointCount) % scene->viewpointCount;
            camera = ViewpointCamera(scene, view);
        }
        for (int t = 0; t < TOOL_COUNT; t++)
            if (IsKeyPressed(KEY_ONE + t)) tool = t;
        if (IsKeyPressed(KEY_C)) { MS_PaintClearRuntime(scene); painted = 0; }
        if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) UpdateCamera(&camera, CAMERA_FREE);
        if (IsWindowResized()) MS_ApplyRenderResolution(scene, GetScreenWidth(), GetScreenHeight());

        // Paint: where the cross hair points (the middle of the window) while the button is down, a mark
        // every 12 pixels of mouse travel when the cursor is used instead; --auto: a sweep of marks
        Vector2 centre = { GetScreenWidth() * 0.5f, GetScreenHeight() * 0.5f };
        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) && !IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
            Vector2 m = GetMousePosition();
            if (Vector2Distance(m, last) >= 12.0f) {
                painted += PaintThrough(scene, camera, m, &tools[tool], 0.0f) == MS_PAINT_OK;
                last = m;
            }
        } else last = (Vector2){ -1, -1 };
        if (autoPaint && frames < 20) {
            // a deterministic Lissajous path across the middle of the screen, one mark of each tool in turn
            float a = (float)frames * 0.33f;
            Vector2 at = { centre.x + sinf(a * 1.3f) * centre.x * 0.55f, centre.y + 40.0f + sinf(a * 2.1f) * centre.y * 0.30f };
            painted += PaintThrough(scene, camera, at, &tools[frames % 4], 15.0f * (float)frames) == MS_PAINT_OK;
        }
        frames++;

        BeginDrawing();
            ClearBackground(BLACK);
            MS_Draw(scene, camera, (RenderTexture){ 0 });     // (the changed texels upload at its start)
            DrawLine((int)centre.x - 8, (int)centre.y, (int)centre.x + 8, (int)centre.y, RAYWHITE);
            DrawLine((int)centre.x, (int)centre.y - 8, (int)centre.x, (int)centre.y + 8, RAYWHITE);
            DrawText(TextFormat("brush: %s  |  marks: %d  |  view %d \"%s\"", tools[tool].name, painted, view + 1,
                                scene->viewpoints[view].name), 12, 10, 20, RAYWHITE);
            DrawText("LMB paint  |  1 blood  2 scorch  3 smiley  4 pixel  5 erase  |  C clear  |  LEFT/RIGHT viewpoints  |  RMB+WASD fly",
                     12, 36, 18, LIGHTGRAY);
        EndDrawing();
    }

    if (MS_GetPaintRuntimeStats(scene, &stats))
        printf("runtime paint: %d paint calls, %d regions, %d atlases\n", stats.paints, stats.regions, stats.atlases);
    UnloadImage(smiley);
    MS_Unload(scene);
    MS_ClearError();
    R3D_Close();
    CloseWindow();
    return 0;
}
