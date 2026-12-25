// Hidden runs that can be trusted. Several monolith processes drawing at once can run the video
// memory out, and then the driver loses buffer and texture contents without any GL error: so
// hidden runs take turns (ShotSlotAcquire), and what GL or the log does report fails the shot.
// Reference: docs/code/shotcheck.md

#define _XOPEN_SOURCE 700           // POSIX 2008: O_CLOEXEC, O_NOFOLLOW, nanosleep
#define _DEFAULT_SOURCE             // flock

#include "common.h"
#include "msg.h"
#include "shotcheck.h"
#include "rlgl.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef __linux__
#include <fcntl.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>
#endif

// #region GPU slots

// Hidden runs at once. A shot of a large map takes about 1.4 GB of video memory, beside the desktop and a
// running editor: four at once filled a 6 GB card and gave wrong pictures, two at once did not
#define SHOT_SLOTS 2
#define SLOT_POLL_SECONDS 0.1
#define SLOT_WAIT_SECONDS 900.0

#ifdef __linux__
static int slotFd = -1;

// Opens a lock file, making it when missing; -1: can't
static int OpenLock(char *path)
{
    // (CLOEXEC: a terminal opened by --submit must not inherit and keep the lock)
    int fd = path ? open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600) : -1;
    free(path);
    return fd;
}

static const char *LockFolder(void)
{
    const char *env = getenv("MONOLITH_SHOT_LOCKS");
    return env && *env ? env : SHOT_LOCK_FOLDER;
}

// Takes the first free lock file of `count`; -1: all taken (or a file can't be opened)
static int TryLockSlot(int count)
{
    for (int k = 0; k < count; k++) {
        int fd = OpenLock(MonoStrf(SHOT_SLOT_FILE, LockFolder(), (unsigned)getuid(), k));
        if (fd < 0) continue;
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        close(fd);
    }
    return -1;
}

// Makes this process countable as one that waits (SHOT_WAIT_FILE), until the descriptor is closed. -1: it can't
// be counted, which changes nothing for the wait itself
static int AnnounceWait(void)
{
    int fd = OpenLock(MonoStrf(SHOT_WAIT_FILE, LockFolder(), (unsigned)getuid()));
    if (fd < 0) return -1;
    struct flock own = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = getpid(), .l_len = 1 };
    if (fcntl(fd, F_SETLK, &own) == 0) return fd;
    close(fd);
    return -1;
}
#endif

unsigned char ShotSlotAcquire(void)
{
#ifdef __linux__
    const char *env = getenv("MONOLITH_SHOT_SLOTS");
    int count = env && *env ? atoi(env) : SHOT_SLOTS;
    if (count <= 0 || slotFd >= 0) return 0;

    double waited = 0.0;
    bool said = false;
    int waitFd = -1;
    while ((slotFd = TryLockSlot(count)) < 0) {
        if (waited >= SLOT_WAIT_SECONDS) {
            MS_SetError("no GPU slot came free in %.0f s: another monolith shot hangs (MONOLITH_SHOT_SLOTS=0 skips the wait)",
                        SLOT_WAIT_SECONDS);
            if (waitFd >= 0) close(waitFd);
            return 1;
        }
        if (!said) {
            TraceLog(LOG_INFO, "monolith: waiting for another hidden run to finish with the GPU");
            said = true;
            waitFd = AnnounceWait();
        }
        nanosleep(&(struct timespec){ .tv_nsec = (long)(SLOT_POLL_SECONDS * 1e9) }, NULL);
        waited += SLOT_POLL_SECONDS;
    }
    if (waitFd >= 0) close(waitFd);
    if (said) TraceLog(LOG_INFO, "monolith: the GPU is free after %.1f s", waited);
#endif
    return 0;
}

void ShotSlotRelease(void)
{
#ifdef __linux__
    if (slotFd >= 0) close(slotFd);
    slotFd = -1;
#endif
}

// #endregion

// #region What went wrong

// The GL calls rlgl doesn't have, from GLFW's loader (as src/windowemu.c)
typedef void (*GLProc)(void);
extern GLProc glfwGetProcAddress(const char *name);
extern unsigned int glGetError(void);

typedef void (*DebugProc)(unsigned int source, unsigned int type, unsigned int id, unsigned int severity,
                          int length, const char *message, const void *user);
typedef void (*DebugCallbackFn)(DebugProc callback, const void *user);
typedef void (*DebugControlFn)(unsigned int source, unsigned int type, unsigned int severity, int count,
                               const unsigned int *ids, unsigned char enabled);

// (atomic: the loader threads log too)
static atomic_int logErrors;
static int glErrors;
static unsigned int firstGLError;

// raylib's own output format, plus the count of errors
static void CountingLog(int level, const char *text, va_list args)
{
    const char *prefix = level == LOG_TRACE ? "TRACE: " : level == LOG_DEBUG ? "DEBUG: " : level == LOG_INFO ? "INFO: " :
                         level == LOG_WARNING ? "WARNING: " : level == LOG_ERROR ? "ERROR: " : "FATAL: ";
    if (level == LOG_ERROR) atomic_fetch_add(&logErrors, 1);

    // (one vprintf per message, so lines from two threads don't mix)
    char *format = MonoStrf("%s%s\n", prefix, text);
    if (format) vprintf(format, args);
    free(format);
    fflush(stdout);
    if (level == LOG_FATAL) exit(EXIT_FAILURE);      // (with a callback raylib leaves this to it)
}

static void CountingDebugMessage(unsigned int source, unsigned int type, unsigned int id, unsigned int severity,
                                 int length, const char *message, const void *user)
{
    (void)source; (void)type; (void)severity; (void)length; (void)user;
    TraceLog(LOG_ERROR, "monolith: GL debug error %u: %s", id, message ? message : "");
}

void ShotCheckBegin(void)
{
    SetTraceLogCallback(CountingLog);
}

void ShotCheckGL(void)
{
    // Only where the context names the extension: a loader may hand out pointers it can't serve
    extern void glGetIntegerv(unsigned int pname, int *data);
    typedef const unsigned char *(*GetStringiFn)(unsigned int name, unsigned int index);
    GetStringiFn getStringi = (GetStringiFn)glfwGetProcAddress("glGetStringi");
    if (!getStringi) return;
    int count = 0;
    glGetIntegerv(0x821D, &count);      // GL_NUM_EXTENSIONS
    bool khr = false;
    for (int i = 0; i < count && !khr; i++) {
        const unsigned char *ext = getStringi(0x1F03, (unsigned int)i);
        khr = ext && strcmp((const char *)ext, "GL_KHR_debug") == 0;
    }
    DebugCallbackFn callback = (DebugCallbackFn)glfwGetProcAddress("glDebugMessageCallback");
    DebugControlFn control = (DebugControlFn)glfwGetProcAddress("glDebugMessageControl");
    if (!khr || !callback || !control) return;

    extern void glEnable(unsigned int cap);
    glEnable(0x92E0);                   // GL_DEBUG_OUTPUT
    glEnable(0x8242);                   // GL_DEBUG_OUTPUT_SYNCHRONOUS
    control(0x1100, 0x1100, 0x1100, 0, NULL, 0);    // everything off,
    control(0x1100, 0x824C, 0x1100, 0, NULL, 1);    // then type "error" on
    callback(CountingDebugMessage, NULL);
}

void ShotCheckPoll(void)
{
    // (capped: a lost context may return an error on every call)
    unsigned int e;
    for (int i = 0; i < 16 && (e = glGetError()) != 0; i++) {
        if (glErrors == 0) firstGLError = e;
        glErrors++;
    }
}

void ShotCheckForget(void)
{
    ShotCheckPoll();        // (one still pending in GL is an old one too)
    glErrors = 0;
    atomic_store(&logErrors, 0);
}

unsigned char ShotCheckResult(unsigned int framebuffer)
{
    ShotCheckPoll();
    bool complete = framebuffer == 0 || rlFramebufferComplete(framebuffer);
    ShotCheckPoll();

    // NVIDIA's free video memory (GL_NVX_gpu_memory_info). Running out is not reported as an
    // error, and a full memory doesn't prove a bad picture: a warning, not a failure
    extern void glGetIntegerv(unsigned int pname, int *data);
    int freeKb = -1;
    glGetIntegerv(0x9049, &freeKb);     // GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX
    while (glGetError() != 0) {}        // (other drivers don't know the name)
    if (freeKb >= 0 && freeKb < 128 * 1024)
        TraceLog(LOG_WARNING, "monolith: video memory is nearly full (%d MB free): the driver can lose content without an "
                              "error, so check this picture before trusting it", freeKb / 1024);

    int errors = atomic_load(&logErrors);
    if (complete && glErrors == 0 && errors == 0) return 0;
    if (!complete) MS_SetError("the shot's framebuffer is incomplete");
    else if (glErrors > 0) MS_SetError("%d GL error(s), the first 0x%04X", glErrors, firstGLError);
    else MS_SetError("%d error(s) in the log above", errors);
    return 1;
}

// #endregion
