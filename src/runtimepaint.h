// --runtime-paint-script: runtime paint driven from a text file (runtimepaint.c, docs/painting.md 19.9)
#ifndef MONOLITH_RUNTIMEPAINT_H
#define MONOLITH_RUNTIMEPAINT_H

#include "common.h"

typedef struct RtpCmd RtpCmd;
typedef struct {
    RtpCmd *cmds;
    int count, cap;
    char *path;         // the script's file, as given (for messages)
} RtpScript;

// Reads and checks the whole script (heap; stamp images loaded). False after printing
// "<file>:<line>: <message>" to stderr; the script is then empty (RtpFree is still fine).
bool RtpLoad(RtpScript *s, const char *path);

// Runs every command on `scene` and prints what each did to stdout ("runtime-paint: <line>: <status>").
// Returns 0, or 1 when the scene was loaded without runtimePaint (every call then says `off`).
int RtpRun(const RtpScript *s, MS_Scene *scene);

// The runtime paint stats and per atlas its material, size and pixel hash (what `print` writes). A
// scene loaded without runtimePaint prints one line saying so. Returns the key count (0: off).
int RtpPrint(const MS_Scene *scene);

void RtpFree(RtpScript *s);

#endif
