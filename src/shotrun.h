// The pictures of a run beside the shot itself: every camera of --shot-list and of the flags --look-at,
// --look-at-line, --orbit, --plan and --section, with their --shot-ids and --shot-diff pictures.
// Reference: docs/code/shotrun.md

#ifndef SHOTRUN_H
#define SHOTRUN_H

#include "common.h"
#include "shotcut.h"
#include "shotlist.h"
#include "shotwalk.h"

// One picture to take: a list line's camera, found and ready (an orbit: one per side)
typedef struct {
    char *name;                 // "": the shot's own (its files have no name in theirs)
    int line;                   // the list's line; 0: a flag, or the shot's own camera
    bool isCut;
    ShotCut cut;
    Camera3D camera;            // without a cut
    int width, height;
    bool pending;               // its object is only in the old map: found when that is loaded
    const ShotCamera *from;     // the list line or flag it comes from; NULL: the shot's own
    bool failed;                // no camera: said on stderr
    bool before;                // --shot-diff: its picture of the old map is saved
} ShotView;

typedef struct {
    // From the command line
    const char *shotPath;       // --shot
    ShotList list, flags;       // --shot-list; the flags (at most one; its name is "")
    const char *oldMap;         // --shot-diff, NULL without it
    bool ids;                   // --shot-ids
    int columns;                // --sheet, 0 without it
    // Made by ShotRunResolve
    ShotView *views;
    int count, cap;
    Camera3D shot;              // the shot's own camera: --look-at sets it
    bool shotFound;             // ... and did: its angles in radians
    float shotYaw, shotPitch;
    bool resolved;
    unsigned char status;       // 1: something failed (the run ends with exit 1)
} ShotRun;

// Whether the run has anything of this
bool ShotRunWanted(const ShotRun *run);

// The options against each other, before anything loads. 0: fine; 1: not (MS_LastError(), as it is printed)
unsigned char ShotRunCheck(const ShotRun *run);

// Finds every camera on the scene that is loaded (parsed is enough), once: a second call does nothing.
// shot: the shot's own camera. Prints each camera it chose as a list line; one it can't find is named on
// stderr and left out. 0: all found; 1: at least one was not
unsigned char ShotRunResolve(ShotRun *run, Camera3D shot, int width, int height);

// Whether the shot's own file is not the normal picture: a --plan / --section takes its place, or
// --look-at found no camera
bool ShotRunReplacesShot(const ShotRun *run);

// --shot-diff, with the old map loaded: every camera's picture as <...>-before.png
void ShotRunBefore(ShotRun *run, RenderTexture target, ShotWalkDraw draw, void *user);

// With the map loaded and the shot saved: all pictures, each with its ids and its difference, and the
// sheet. target: the shot's, for pictures of its size. 0: everything was saved; 1: something was not
unsigned char ShotRunPictures(ShotRun *run, RenderTexture target, ShotWalkDraw draw, void *user);

void ShotRunFree(ShotRun *run);

// For the code that draws, right before R3D_End: while --shot-diff takes its pictures, every frame sees
// the same time (shaders read it), so moving water is the same before and after. Otherwise does nothing
void ShotRunHoldClock(void);

#endif
