// --walk-to (src/walkroute.c, src/walksearch.c): the player's own walk along given points and the search for a
// way, each case on a small map it writes into build/unit/walkroute/ and loads without a GPU.
//   ./build.sh test walkroute                                  (builds it with ASan + UBSan and runs it)
//   ./build.sh test walkroute -- <package> <from x y z> <to x y z> [straight] [jump]     walks there instead
// Reference: docs/code/walkroute.md
#include "walkroute.h"
#include "walksearch.h"
#include <time.h>

MS_Scene *scene;
char benchmarkDir[1024];

// player.c reads the keys through the input shim: nothing is pressed here
bool InputIsKeyPressed(int key) { (void)key; return false; }
bool InputIsKeyDown(int key) { (void)key; return false; }
Vector2 InputGetMouseDelta(void) { return (Vector2){ 0 }; }

static int fails;
static const char *outDir;

static void Check(bool ok, const char *what, double got, double want)
{
    printf("%s %-66s got %.4f, want %.4f\n", ok ? "ok  " : "FAIL", what, got, want);
    if (!ok) fails++;
}

#define GROUND "monolith 3\nbox -20 -1 -20 20 0 20\nspawn 0 0 0 0\n"

// The scene of this map text. The process ends when it doesn't load
static void Load(const char *name, const char *text)
{
    printf("== %s\n", name);
    char *path = MonoStrf("%s/%s.map", outDir, name);
    FILE *f = path ? fopen(path, "w") : NULL;
    if (!f || fputs(text, f) < 0 || fclose(f) != 0) { fprintf(stderr, "walkroute_test: cannot write %s\n", path); exit(1); }
    scene = MS_Load(path, &(MS_LoadOptions){ .noGpu = true });
    if (!scene) { fprintf(stderr, "walkroute_test: %s\n", MS_LastError()); exit(1); }
    free(path);
}

static void Unload(void) { MS_Unload(scene); scene = NULL; }

// --walk-to from the spawn, straight or searched
static WalkResult result;
static unsigned char Walk(Vector3 to, bool straight, bool jump)
{
    WalkArgs a = { .on = true, .straight = straight, .jump = jump, .to = to, .grid = 0.25f, .every = 5.0f };
    unsigned char s = WalkRun(&a, &result);
    if (s == 2) printf("walk-to: %s\n", MS_LastError());
    return s;
}

static int BlockLine(void)
{
    int c = result.block.collider;
    return c >= 0 && c < scene->boxCount ? scene->boxRefs[c].line : -1;
}

// A straight walk that must be stopped by this kind of obstacle, of this size, made by this map line
static void Stopped(const char *what, Vector3 to, WalkBlockKind kind, double size, int line)
{
    unsigned char s = Walk(to, true, false);
    Check(s == 1, what, s, 1);
    Check(result.block.kind == kind, "  the kind of obstacle", result.block.kind, kind);
    if (size >= 0) Check(fabs(result.block.size - size) < 0.005, "  its size", result.block.size, size);
    if (line > 0) Check(BlockLine() == line, "  its map line", BlockLine(), line);
}

static void Arrives(const char *what, Vector3 to, bool straight, bool jump)
{
    unsigned char s = Walk(to, straight, jump);
    Check(s == 0, what, s, 0);
    if (s == 0) Check(hypotf(result.at.x - to.x, result.at.z - to.z) <= 0.05f && fabsf(result.at.y - to.y) < 0.05f,
                      "  stands on the point (distance)", Vector3Distance(result.at, to), 0);
}

static void PhaseOne(void)
{
    const Vector3 to = { 6, 0, 0 };
    Load("free", GROUND);
    Arrives("a free way", to, true, false);
    Check(fabs(result.length - 6.0) < 0.05, "  its length", result.length, 6);
    Check(result.seconds > 1.9 && result.seconds < 3.0, "  its time", result.seconds, 2.3);
    Arrives("a free way, askew", (Vector3){ -5.3f, 0, 7.77f }, true, false);
    WalkArgs via = { .on = true, .to = to, .grid = 0.25f, .every = 5.0f, .viaCount = 2,
                     .via = (Vector3[]){ { 0, 0, 4 }, { 6, 0, 4 } } };
    unsigned char s = WalkRun(&via, &result);
    Check(s == 0 && fabs(result.length - 14.0) < 0.2, "along two points (length)", result.length, 14);
    s = Walk((Vector3){ 30, 0, 0 }, true, false);
    Check(s == 2 && strstr(MS_LastError(), "above no floor"), "a point above no floor is named", s, 2);
    s = Walk((Vector3){ 6, 3, 0 }, true, false);
    Check(s == 2 && strstr(MS_LastError(), "3.00 m above its floor"), "a point high above its floor is named", s, 2);
    Unload();

    Load("wall", GROUND "box 3 0 -5 3.25 2.5 5\n");
    Stopped("a wall", to, WALK_BLOCK_WALL, 2.5, 4);
    Check(fabs(result.at.x - 2.7) < 0.06 && fabs(result.left - 3.3) < 0.06, "  stands before it (still to go)", result.left, 3.3);
    s = Walk((Vector3){ 3.1f, 0, 0 }, true, false);
    Check(s == 2 && strstr(MS_LastError(), "inside something: wall.map:4"), "a point inside it is named", s, 2);
    Unload();

    Load("step44", GROUND "box 3 0 -5 9 0.44 5\n");
    Arrives("a step of 0.44 m", (Vector3){ 6, 0.44f, 0 }, true, false);
    Unload();
    Load("step46", GROUND "box 3 0 -5 9 0.46 5\n");
    Stopped("a step of 0.46 m", (Vector3){ 6, 0.46f, 0 }, WALK_BLOCK_STEP, 0.46, 4);
    Arrives("  with a jump", (Vector3){ 6, 0.46f, 0 }, true, true);
    s = Walk((Vector3){ 6, 0.46f, 0 }, false, false);
    Check(s == 1 && result.block.kind == WALK_BLOCK_STEP, "  searched: no way, the step is named", result.block.kind, WALK_BLOCK_STEP);
    Arrives("  searched with jumps", (Vector3){ 6, 0.46f, 0 }, false, true);
    Unload();

    Load("headroom", GROUND "box 3 1.7 -5 5 2.5 5\n");
    Stopped("headroom of 1.70 m", to, WALK_BLOCK_HEADROOM, 1.7, 4);
    Unload();
    Load("headroom-step", GROUND "box 3 0 -5 9 0.25 5\nbox 3 1.9 -5 5 2.5 5\n");
    Stopped("headroom of 1.65 m over a step", (Vector3){ 6, 0.25f, 0 }, WALK_BLOCK_HEADROOM, 1.65, 5);
    Unload();

    Load("gap55", GROUND "box 3 0 -5 3.5 3 -0.275\nbox 3 0 0.275 3.5 3 5\n");
    Stopped("an opening 0.55 m wide", to, WALK_BLOCK_GAP, 0.55, 0);
    Unload();
    Load("gap65", GROUND "box 3 0 -5 3.5 3 -0.325\nbox 3 0 0.325 3.5 3 5\n");
    Arrives("an opening 0.65 m wide", to, true, false);
    Unload();

    // A box turned 45 degrees on the way: its corner (its AABB reaches 0.29 m further than the face at z 0.6)
    Load("turned", GROUND "block 4 0 0 2 2 2 rot 45 0 0\n");
    Stopped("a turned box", (Vector3){ 8, 0, 0 }, WALK_BLOCK_WALL, 2.0, 4);
    Arrives("  searched: round it", (Vector3){ 8, 0, 0 }, false, false);
    Unload();
    Load("ramps", GROUND "box 4 -0.5 -2 9 0 2 rot 0 0 30\nblock 7 -1.5 5 3 3 3 rot 0 35 45\n");
    s = Walk((Vector3){ 7, 0.55f, 0 }, true, false);
    Check(s == 0, "up a ramp of 30 degrees", s, 0);
    // (a box on its corner: every face is 55 degrees steep. A slab tilted 60 degrees about one axis is no such
    // case: MS_ColliderTop goes by the box's most upward face, there its end, and the player walks up)
    WalkArgs steep = { .on = true, .straight = true, .fromSet = true, .from = { 0, 0, 5 }, .to = { 12, 0, 5 }, .grid = 0.25f };
    s = WalkRun(&steep, &result);
    Check(s == 1 && result.block.kind == WALK_BLOCK_STEEP, "not up a box on its corner", result.block.kind, WALK_BLOCK_STEEP);
    Unload();

    // A drop: down is a way, and where the point is on this side's height the edge is named
    Load("drop", "monolith 3\nbox -20 -1 -20 20 0 20\nspawn 0 3 0 0\nbox -5 0 -5 3 3 5\nbox 8 0 -5 14 3 5\n");
    Arrives("down a drop of 3 m", to, true, false);
    Check(result.drops == 1 && fabs(result.dropMost - 3.0) < 0.05, "  it is counted, with its height", result.dropMost, 3);
    Stopped("over a drop", (Vector3){ 10, 3, 0 }, WALK_BLOCK_DROP, 3.0, 0);
    Check(fabs(result.at.x - 3.3) < 0.1 && fabs(result.at.y - 3.0) < 0.01, "  at its edge (x)", result.at.x, 3.3);
    Unload();
    Load("void", "monolith 3\nbox -5 -1 -5 3 0 5\nbox 8 -1 -5 14 0 5\nspawn 0 0 0 0\n");
    Stopped("over a drop with no floor", (Vector3){ 10, 0, 0 }, WALK_BLOCK_DROP, 0.0, 0);
    s = Walk((Vector3){ 10, 0, 0 }, false, false);
    Check(s == 1, "  searched: no way", s, 1);
    Unload();
    Load("jumpgap", "monolith 3\nbox -5 -1 -5 3 0 5\nbox 4.5 -1 -5 14 0 5\nspawn 0 0 0 0\n");
    Arrives("a jump over a gap of 1.5 m", (Vector3){ 10, 0, 0 }, true, true);
    Unload();
}

// A square spiral stair round a pillar: `turns` turns of 4 x 8 steps, 0.25 m each, 1.5 m wide
static char *Spiral(int turns)
{
    MonoMsg m = { 0 };
    MsgSetf(&m, "%s", GROUND "box -1 0 -1 1 30 1\n");
    double y = 0.25;
    for (int t = 0; t < turns; t++)
        for (int side = 0; side < 4; side++)
            for (int k = 0; k < 8; k++, y += 0.25) {
                // along the side from the corner before it: 7 treads of 0.5 m, then the corner's landing
                double a = k < 7 ? -2.5 + 1.5 + 0.2857 * k : 1.0, b = k < 7 ? a + 0.2857 : 2.5;
                double x0, x1, z0, z1;
                if (side == 0) { x0 = a; x1 = b; z0 = -2.5; z1 = -1; }
                else if (side == 1) { x0 = 1; x1 = 2.5; z0 = a; z1 = b; }
                else if (side == 2) { x0 = -b; x1 = -a; z0 = 1; z1 = 2.5; }
                else { x0 = -2.5; x1 = -1; z0 = -b; z1 = -a; }
                MsgAppendf(&m, "box %.4f %.4f %.4f %.4f %.4f %.4f\n", x0, y - 0.25, z0, x1, y, z1);
            }
    return m.owned;
}

static void PhaseTwo(void)
{
    char *text = Spiral(2);
    Load("spiral", text);
    free(text);
    WalkArgs a = { .on = true, .fromSet = true, .from = { -5, 0, -1.75f }, .to = { -1.75f, 16, -1.75f }, .grid = 0.25f, .every = 5 };
    // (by hand: corner to corner, a turn 8 m higher than the one before)
    Vector3 via[8];
    for (int i = 0; i < 8; i++) {
        const float x[4] = { -1.75f, 1.75f, 1.75f, -1.75f }, z[4] = { -1.75f, -1.75f, 1.75f, 1.75f };
        via[i] = (Vector3){ x[i % 4], (float)i * 2.0f, z[i % 4] };
    }
    a.via = via;
    a.viaCount = 8;
    unsigned char s = WalkRun(&a, &result);
    Check(s == 0 && fabs(result.at.y - 16) < 0.05, "up a spiral stair by its corners (y)", result.at.y, 16);
    a.via = NULL;
    a.viaCount = 0;
    s = WalkRun(&a, &result);
    Check(s == 0 && fabs(result.at.y - 16) < 0.05, "  searched: two turns up (y)", result.at.y, 16);
    float length = result.length, seconds = result.seconds;
    int steps = result.traceCount;
    s = WalkRun(&a, &result);
    Check(s == 0 && result.length == length && result.seconds == seconds && result.traceCount == steps, "  the same again", result.length, length);
    Unload();

    // Three rooms in a row with openings at alternating ends, and a walled room without one
    Load("rooms", GROUND "box 3 0 -20 3.25 3 8\nbox 6 0 -8 6.25 3 20\nbox 9 0 -20 9.25 3 18\n"
                         "box -12 0 -12 -8 3 -11.75\nbox -12 0 -8.25 -8 3 -8\nbox -12 0 -11.75 -11.75 3 -8.25\nbox -8.25 0 -11.75 -8 3 -8.25\n");
    Arrives("searched: round three walls", (Vector3){ 12, 0, 0 }, false, false);
    s = Walk((Vector3){ -10, 0, -10 }, false, false);
    Check(s == 1 && result.block.kind == WALK_BLOCK_WALL, "searched: a closed room, its wall is named", result.block.kind, WALK_BLOCK_WALL);
    Unload();

    // The same way up by a drop or by stairs: down the stairs, not over the edge
    Load("stairs", "monolith 3\nbox -20 -1 -20 20 0 20\nspawn 0 3 0 0\nbox -5 0 -3 3 3 3\nstairs 0 0 9 3 12 0.25 0.5\n");
    Arrives("searched: down", (Vector3){ 0, 0, 12 }, false, false);
    Check(result.drops == 0, "  by the stairs, without a drop", result.drops, 0);
    Unload();

    // A closed door
    const char *room = GROUND "box 3 0 -20 3.25 3 -0.5\nbox 3 0 0.5 3.25 3 20\nbox 3 2.25 -0.5 3.25 3 0.5\n";
    text = MonoStrf("%sgroup \"door: test\"\nblock 3.125 0 0 0.1 2.25 1 pivot edge -z -x movable\n", room);
    Load("door", text);
    free(text);
    s = Walk((Vector3){ 6, 0, 0 }, false, false);
    Check(s == 1 && WalkMovable(result.block.collider) == 0, "searched: a closed door is named", WalkMovable(result.block.collider), 0);
    Check(MS_FirstCollision(scene, WalkBody((Vector3){ 3, 0.01f, 0 })) == result.block.collider, "  and is back in its place", 0, 0);
    Unload();
}

static double Number(const char *s) { return strtod(s, NULL); }

int main(int argc, char **argv)
{
    SetTraceLogLevel(LOG_WARNING);
    if (argc < 2) { fprintf(stderr, "usage: walkroute_test <folder for its maps> [<package> <from x y z> <to x y z> [straight] [jump]]\n"); return 2; }
    outDir = argv[1];
    if (argc >= 9) {
        scene = MS_Load(argv[2], &(MS_LoadOptions){ .noGpu = true, .variationBuild = MS_VARIATIONS_ON_SWITCH });
        if (!scene) { fprintf(stderr, "walkroute_test: %s\n", MS_LastError()); return 1; }
        WalkArgs a = { .on = true, .fromSet = true, .grid = 0.25f, .every = 5.0f,
                       .from = { (float)Number(argv[3]), (float)Number(argv[4]), (float)Number(argv[5]) },
                       .to = { (float)Number(argv[6]), (float)Number(argv[7]), (float)Number(argv[8]) } };
        for (int i = 9; i < argc; i++) { a.straight |= strcmp(argv[i], "straight") == 0; a.jump |= strcmp(argv[i], "jump") == 0; }
        clock_t t = clock();
        fails = WalkRun(&a, &result);
        printf("walkroute_test: %.2f s of CPU time without the load\n", (double)(clock() - t) / CLOCKS_PER_SEC);
        if (fails == 2) fprintf(stderr, "walkroute_test: %s\n", MS_LastError());
        Unload();
    } else {
        PhaseOne();
        PhaseTwo();
        printf("walkroute_test: %s (%d failed)\n", fails ? "FAILED" : "OK", fails);
    }
    WalkResultFree(&result);
    MS_ClearError();
    return fails ? 1 : 0;
}
