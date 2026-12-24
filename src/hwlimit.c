// Temporary hardware limits (hwlimit.h, docs/code/hwlimit.md). Everything lives in the GL context of the
// run: nothing outlives the process and no system or driver setting is touched.
#include "hwlimit.h"
#include <raylib.h>
#include <rlgl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Declared by hand, as in main.c (no <GL/gl.h>: it clashes with raylib on Windows). The functions past
// GL 1.1 come from GLFW, which raylib links.
extern void glGetIntegerv(unsigned int name, int *out);
typedef void (*GlfwProc)(void);
extern GlfwProc glfwGetProcAddress(const char *name);
extern int glfwExtensionSupported(const char *name);

#define GL_QUERY_RESULT                 0x8866
#define GL_QUERY_RESULT_AVAILABLE       0x8867
#define GL_TIMESTAMP                    0x8E28
#define NVX_CURRENT_AVAILABLE_KB        0x9049
#define ATI_TEXTURE_FREE_MEMORY         0x87FC

static void (*genQueries)(int n, unsigned int *ids);
static void (*deleteQueries)(int n, const unsigned int *ids);
static void (*queryCounter)(unsigned int id, unsigned int target);
static void (*queryInt)(unsigned int id, unsigned int name, int *out);
static void (*queryU64)(unsigned int id, unsigned int name, uint64_t *out);

enum { MEM_NONE, MEM_NVX, MEM_ATI };
static int memInfo;

#define LOAD_SIDE       512         // load target: a draw is LOAD_SIDE x LOAD_SIDE (or fewer rows) pixels
#define LOAD_MAX_ROWS   (LOAD_SIDE * 4000)
#define RING            8           // frames of queries in flight
#define SMOOTH          0.2         // weight of a new measurement

typedef struct {
    unsigned int q[3];      // scene begin, scene end (= load begin), load end
    int rows;               // load rows drawn
    bool pending;
} Slot;

static double gpuFactor = 1.0;
static int vramLimitMB;
static double ballastMB;
static Texture2D *ballast;
static int ballastCount;
static RenderTexture2D loadTarget;
static Shader loadShader;
static int seedLoc;
static Slot ring[RING];
static int writeSlot, readSlot;
static double sceneMs, loadMs, msPerRow;
static double baseFreeKB, minFreeKB;
static bool sceneOpen;

// Enough arithmetic that the driver can't fold it: a chaotic map seeded per pixel and frame
static const char *LOAD_FS =
    "#version 330\n"
    "out vec4 finalColor;\n"
    "uniform float seed;\n"
    "void main()\n"
    "{\n"
    "    vec4 v = vec4(gl_FragCoord.xy * 0.0017, seed, 0.37);\n"
    "    for (int i = 0; i < 64; i++) v = fract(v * v.yzwx + v.zwxy * 1.713 + 0.1031);\n"
    "    finalColor = vec4(v.rgb, 1.0);\n"
    "}\n";

static double FreeKB(void)
{
    int v[4] = { 0 };
    if (memInfo == MEM_NVX) glGetIntegerv(NVX_CURRENT_AVAILABLE_KB, v);
    else if (memInfo == MEM_ATI) glGetIntegerv(ATI_TEXTURE_FREE_MEMORY, v);
    return (double)v[0];
}

static bool LoadProc(void *dst, const char *name)
{
    GlfwProc p = glfwGetProcAddress(name);
    memcpy(dst, &p, sizeof(p));
    return p != NULL;
}

// Textures of up to 4096 x 4096 RGBA8 (64 MB), cleared through a framebuffer so they are really written
static bool AllocBallast(double needKB)
{
    const int side = 4096;
    int cap = (int)(needKB / (side * side * 4 / 1024)) + 2;
    ballast = calloc((size_t)cap, sizeof(*ballast));
    if (!ballast) return false;
    unsigned int fbo = rlLoadFramebuffer();
    if (!fbo) return false;
    double left = needKB;
    while (left >= 1024.0 && ballastCount < cap) {
        int rows = (int)(left / (side * 4 / 1024));
        if (rows > side) rows = side;
        unsigned int id = rlLoadTexture(NULL, side, rows, RL_PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, 1);
        if (!id) break;
        rlFramebufferAttach(fbo, id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
        if (!rlFramebufferComplete(fbo)) { rlUnloadTexture(id); break; }
        rlEnableFramebuffer(fbo);
        rlClearColor(17, 34, 51, 255);
        rlClearScreenBuffers();
        rlDisableFramebuffer();
        ballast[ballastCount++] = (Texture2D){ id, side, rows, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
        double kb = (double)rows * side * 4 / 1024.0;
        left -= kb;
        ballastMB += kb / 1024.0;
    }
    // (rlUnloadFramebuffer would delete the attached texture)
    rlFramebufferAttach(fbo, 0, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
    rlUnloadFramebuffer(fbo);
    return true;
}

bool HwLimitInit(double factor, int vramMB)
{
    memInfo = glfwExtensionSupported("GL_NVX_gpu_memory_info") ? MEM_NVX
            : glfwExtensionSupported("GL_ATI_meminfo") ? MEM_ATI : MEM_NONE;

    if (factor > 1.0) {
        if (!LoadProc(&genQueries, "glGenQueries") || !LoadProc(&deleteQueries, "glDeleteQueries") ||
            !LoadProc(&queryCounter, "glQueryCounter") || !LoadProc(&queryInt, "glGetQueryObjectiv") ||
            !LoadProc(&queryU64, "glGetQueryObjectui64v")) {
            fprintf(stderr, "monolith: --limit-gpu: this OpenGL has no timer queries\n");
            return false;
        }
        loadTarget = LoadRenderTexture(LOAD_SIDE, LOAD_SIDE);
        loadShader = LoadShaderFromMemory(NULL, LOAD_FS);
        seedLoc = GetShaderLocation(loadShader, "seed");
        if (!loadTarget.id || seedLoc < 0) {
            fprintf(stderr, "monolith: --limit-gpu: the load shader or its target could not be created\n");
            return false;
        }
        for (int i = 0; i < RING; i++) genQueries(3, ring[i].q);
        gpuFactor = factor;
    }

    if (vramMB > 0) {
        if (memInfo == MEM_NONE) {
            fprintf(stderr, "monolith: --limit-vram: needs GL_NVX_gpu_memory_info or GL_ATI_meminfo; this driver has neither\n");
            return false;
        }
        vramLimitMB = vramMB;
        double need = FreeKB() - vramMB * 1024.0;
        if (need < 1024.0)
            fprintf(stderr, "monolith: --limit-vram %d: only %.0f MB are free, no ballast allocated\n", vramMB, FreeKB() / 1024.0);
        else if (!AllocBallast(need)) {
            fprintf(stderr, "monolith: --limit-vram: the ballast could not be allocated\n");
            return false;
        }
        printf("limit: vram: %.0f MB of ballast, %.0f MB free\n", ballastMB, FreeKB() / 1024.0);
    }

    baseFreeKB = minFreeKB = FreeKB();
    return true;
}

void HwLimitShutdown(void)
{
    for (int i = 0; i < ballastCount; i++) rlUnloadTexture(ballast[i].id);
    free(ballast);
    ballast = NULL;
    ballastCount = 0;
    if (gpuFactor > 1.0) {
        for (int i = 0; i < RING; i++) deleteQueries(3, ring[i].q);
        UnloadRenderTexture(loadTarget);
        UnloadShader(loadShader);
        gpuFactor = 1.0;
    }
}

static void Smooth(double *v, double sample)
{
    *v = *v > 0.0 ? *v + SMOOTH * (sample - *v) : sample;
}

// Takes finished query frames, oldest first; wait: block for the oldest one (the ring is full)
static void Collect(bool wait)
{
    while (ring[readSlot].pending) {
        Slot *s = &ring[readSlot];
        int ready = 0;
        queryInt(s->q[2], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready && !wait) return;
        uint64_t t[3];
        for (int i = 0; i < 3; i++) queryU64(s->q[i], GL_QUERY_RESULT, &t[i]);
        Smooth(&sceneMs, (double)(t[1] - t[0]) * 1e-6);
        double load = (double)(t[2] - t[1]) * 1e-6;
        Smooth(&loadMs, load);
        if (s->rows > 0 && load > 0.0) Smooth(&msPerRow, load / s->rows);
        s->pending = false;
        readSlot = (readSlot + 1) % RING;
        wait = false;
    }
}

void HwLimitSceneBegin(void)
{
    if (gpuFactor <= 1.0) return;
    Collect(ring[writeSlot].pending);
    rlDrawRenderBatchActive();
    queryCounter(ring[writeSlot].q[0], GL_TIMESTAMP);
    sceneOpen = true;
}

// The ballast is sampled once a frame (one pixel each), or the driver would move it out of VRAM and give
// the program the room back
static void TouchBallast(void)
{
    if (!ballastCount) return;
    if (!loadTarget.id) loadTarget = LoadRenderTexture(LOAD_SIDE, LOAD_SIDE);
    BeginTextureMode(loadTarget);
    for (int i = 0; i < ballastCount; i++)
        DrawTexturePro(ballast[i], (Rectangle){ 0, 0, 1, 1 }, (Rectangle){ i % LOAD_SIDE, 0, 1, 1 },
                       (Vector2){ 0, 0 }, 0.0f, WHITE);
    EndTextureMode();
}

void HwLimitSceneEnd(bool rendered)
{
    TouchBallast();
    if (gpuFactor <= 1.0 || !sceneOpen) return;
    sceneOpen = false;
    if (!rendered) return;      // (the begin query is overwritten by the next frame's)

    Slot *s = &ring[writeSlot];
    rlDrawRenderBatchActive();
    queryCounter(s->q[1], GL_TIMESTAMP);

    // Rows of load to draw: (factor - 1) x the scene, at the measured cost of a row
    double rows = msPerRow > 0.0 ? (gpuFactor - 1.0) * sceneMs / msPerRow : LOAD_SIDE;
    s->rows = rows < 1.0 ? 1 : rows > LOAD_MAX_ROWS ? LOAD_MAX_ROWS : (int)rows;

    static float seed;
    seed += 0.0137f;
    if (seed > 1.0f) seed -= 1.0f;
    BeginTextureMode(loadTarget);
    BeginShaderMode(loadShader);
    SetShaderValue(loadShader, seedLoc, &seed, SHADER_UNIFORM_FLOAT);
    for (int left = s->rows; left > 0; left -= LOAD_SIDE)
        DrawRectangle(0, 0, LOAD_SIDE, left < LOAD_SIDE ? left : LOAD_SIDE, WHITE);
    EndShaderMode();
    EndTextureMode();

    queryCounter(s->q[2], GL_TIMESTAMP);
    s->pending = true;
    writeSlot = (writeSlot + 1) % RING;
}

void HwVramSample(void)
{
    if (memInfo == MEM_NONE) return;
    double f = FreeKB();
    if (f < minFreeKB) minFreeKB = f;
}

bool HwVramUsage(double *nowMB, double *peakMB)
{
    if (memInfo == MEM_NONE) return false;
    HwVramSample();
    *nowMB = (baseFreeKB - FreeKB()) / 1024.0;
    *peakMB = (baseFreeKB - minFreeKB) / 1024.0;
    return true;
}

double HwLimitGpuFactor(void) { return gpuFactor; }
int HwLimitVramMB(void) { return vramLimitMB; }
double HwLimitBallastMB(void) { return ballastMB; }

void HwLimitGpuTimes(double *scene, double *load)
{
    *scene = sceneMs;
    *load = loadMs;
}
