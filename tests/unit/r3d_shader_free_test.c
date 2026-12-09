// Test of R3D's custom shader free (submodules/r3d patches.md, local patch 37): unloading a surface, sky
// or screen shader deletes exactly the GL programs it made, each once. No map uses a sky or screen
// shader, so this is the only check of their free path. Built and run under ASan + UBSan by
// ./build.sh test r3d_shader_free, in a hidden window (R3D needs a GL context):
//
//   r3d_shader_free_test
//
// The test sees R3D only through its public API and GL: it takes the set of live program names
// (glIsProgram over the low ids, where drivers hand them out) before and after each step. Per kind,
// with one shader of every kind loaded as witnesses throughout: loading a shader adds programs;
// unloading an alias of it removes none; unloading the shader removes exactly the ones its load
// added (no witness program dies: the union of the program views must not lead to a foreign id)
// and raises no GL error (each program deleted once: before the patch every one of them deleted
// its program at offset 0 three times, GL_INVALID_VALUE twice). At the end the live set is the one
// after R3D_Init.
#include <r3d/r3d.h>
#include <raylib.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// GL entry points through GLFW (in raylib's library), as the exported viewer gets them
extern void *glfwGetProcAddress(const char *name);
typedef unsigned char (*IsProgramFn)(unsigned int id);
typedef unsigned int (*GetErrorFn)(void);
typedef void (*UseProgramFn)(unsigned int id);
static IsProgramFn glIsProgramP;
static GetErrorFn glGetErrorP;
static UseProgramFn glUseProgramP;

// Program names checked: drivers count them up from 1, and R3D makes a few hundred at most
#define MAX_PROGRAM_ID 8192

static int failures;

// Prints a failed check and counts it.
static void Fail(const char *what, const char *kind)
{
    printf("FAIL %s: %s\n", kind, what);
    failures++;
}

// Fills live[id] with whether `id` names a program now; returns how many do. R3D makes each program
// current while it compiles it (to set its samplers), and GL only flags a current program for deletion:
// its name stays valid until another one is current. So no program is current while we look (R3D's
// cache of the current program goes stale, which this test never draws with).
static int LiveSet(bool *live)
{
    glUseProgramP(0);
    int count = 0;
    for (unsigned int id = 1; id < MAX_PROGRAM_ID; id++) {
        live[id] = glIsProgramP(id) != 0;
        count += live[id];
    }
    return count;
}

// Clears the GL error flags; returns the first one that was set (0 when none).
static unsigned int TakeGLError(void)
{
    unsigned int first = 0, e;
    while ((e = glGetErrorP()) != 0) {
        if (first == 0) first = e;
    }
    return first;
}

// The three kinds through one interface: load from memory, alias, unload
typedef struct {
    const char *name;
    const char *code;
    void *(*load)(const char *code);
    void *(*alias)(void *shader);
    void (*unload)(void *shader);
} Kind;

static void *LoadSurface(const char *c) { return R3D_LoadSurfaceShaderFromMemory(c); }
static void *AliasSurface(void *s) { return R3D_LoadSurfaceShaderAlias(s); }
static void UnloadSurface(void *s) { R3D_UnloadSurfaceShader(s); }
static void *LoadSky(const char *c) { return R3D_LoadSkyShaderFromMemory(c); }
static void *AliasSky(void *s) { return R3D_LoadSkyShaderAlias(s); }
static void UnloadSky(void *s) { R3D_UnloadSkyShader(s); }
static void *LoadScreen(const char *c) { return R3D_LoadScreenShaderFromMemory(c); }
static void *AliasScreen(void *s) { return R3D_LoadScreenShaderAlias(s); }
static void UnloadScreen(void *s) { R3D_UnloadScreenShader(s); }

static const Kind KINDS[] = {
    {"surface", "void fragment() { ALBEDO = vec3(0.5); }", LoadSurface, AliasSurface, UnloadSurface},
    {"sky", "void fragment() { COLOR = EYEDIR * 0.5 + 0.5; }", LoadSky, AliasSky, UnloadSky},
    {"screen", "void fragment() { COLOR = SampleColor(TEXCOORD); }", LoadScreen, AliasScreen, UnloadScreen},
};
#define KIND_COUNT (int)(sizeof(KINDS) / sizeof(KINDS[0]))

// One kind: load, alias and unload it, unload the shader; the checks in the top comment.
static void KindCase(const Kind *k, bool *before, bool *loaded, bool *now)
{
    int nBefore = LiveSet(before);
    void *shader = k->load(k->code);
    if (!shader) { Fail("load failed", k->name); return; }
    int nLoaded = LiveSet(loaded);
    if (nLoaded <= nBefore) Fail("the load made no program", k->name);
    if (TakeGLError()) Fail("GL error at load", k->name);

    // an alias shares the programs: unloading it deletes none
    void *alias = k->alias(shader);
    if (!alias) Fail("alias failed", k->name);
    else {
        k->unload(alias);
        unsigned int e = TakeGLError();
        if (e) { printf("  GL error 0x%04x\n", e); Fail("GL error at the alias's unload", k->name); }
        LiveSet(now);
        if (memcmp(now, loaded, sizeof(bool) * MAX_PROGRAM_ID) != 0) Fail("the alias's unload deleted programs", k->name);
    }

    // the shader: exactly its own programs go, each deleted once
    k->unload(shader);
    unsigned int e = TakeGLError();
    if (e) { printf("  GL error 0x%04x\n", e); Fail("GL error at unload (a program deleted twice)", k->name); }
    int nNow = LiveSet(now);
    for (int id = 1; id < MAX_PROGRAM_ID; id++) {
        if (before[id] && !now[id]) { printf("  program %d died\n", id); Fail("unload deleted a foreign program", k->name); }
        if (!before[id] && now[id]) { printf("  program %d left\n", id); Fail("unload left a program alive", k->name); }
    }
    printf("%s: %d program(s) made, %d live after unload (was %d)\n", k->name, nLoaded - nBefore, nNow, nBefore);
}

int main(void)
{
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(64, 64, "monolith-shot");
    R3D_Init(64, 64);
    glIsProgramP = (IsProgramFn)glfwGetProcAddress("glIsProgram");
    glGetErrorP = (GetErrorFn)glfwGetProcAddress("glGetError");
    glUseProgramP = (UseProgramFn)glfwGetProcAddress("glUseProgram");
    if (!glIsProgramP || !glGetErrorP || !glUseProgramP) { printf("FAIL: no GL entry points\n"); return 1; }

    bool *start = calloc(MAX_PROGRAM_ID, sizeof(bool)), *before = calloc(MAX_PROGRAM_ID, sizeof(bool));
    bool *loaded = calloc(MAX_PROGRAM_ID, sizeof(bool)), *now = calloc(MAX_PROGRAM_ID, sizeof(bool));
    if (!start || !before || !loaded || !now) { printf("FAIL: out of memory\n"); return 1; }
    TakeGLError();
    LiveSet(start);

    // witnesses: one shader of every kind, alive while the cases unload theirs
    void *witness[KIND_COUNT];
    for (int i = 0; i < KIND_COUNT; i++) {
        witness[i] = KINDS[i].load(KINDS[i].code);
        if (!witness[i]) Fail("witness load failed", KINDS[i].name);
    }
    for (int i = 0; i < KIND_COUNT; i++) KindCase(&KINDS[i], before, loaded, now);
    for (int i = 0; i < KIND_COUNT; i++) {
        if (witness[i]) KINDS[i].unload(witness[i]);
    }
    if (TakeGLError()) Fail("GL error at the witnesses' unload", "all");
    LiveSet(now);
    if (memcmp(now, start, sizeof(bool) * MAX_PROGRAM_ID) != 0) Fail("live programs differ from the start", "all");

    free(start); free(before); free(loaded); free(now);
    R3D_Close();
    CloseWindow();
    printf("%s: %d failure%s\n", failures ? "FAIL" : "OK", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
