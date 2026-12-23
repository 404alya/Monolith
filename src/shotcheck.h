// What keeps a hidden picture honest: a turn on the GPU between hidden runs, and a record of
// everything that went wrong up to the moment of the shot.
// Reference: docs/code/shotcheck.md

#ifndef SHOTCHECK_H
#define SHOTCHECK_H

// Waits for one of the machine's GPU slots (hidden runs of all monolith processes of this user
// share them) and takes it. Call before the window opens. 0: taken (or no slots on this
// platform), 1: none came free in time (MS_LastError()).
unsigned char ShotSlotAcquire(void);
void ShotSlotRelease(void);

// From here on every LOG_ERROR message counts against the shot (main thread, before any thread
// logs)
void ShotCheckBegin(void);

// After the window is open: the driver's GL debug messages of type "error" count too
void ShotCheckGL(void);

// Reads the pending GL errors (each frame, and once more before the picture is saved)
void ShotCheckPoll(void);

// Whether the picture in `framebuffer` (the shot's target) is complete: 0 yes, 1 no
// (MS_LastError() says what went wrong). Also warns when video memory is nearly full.
unsigned char ShotCheckResult(unsigned int framebuffer);

#endif
