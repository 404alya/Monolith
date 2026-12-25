// What keeps a hidden picture honest: a turn on the GPU between hidden runs, and a record of
// everything that went wrong up to the moment of the shot.
// Reference: docs/code/shotcheck.md

#ifndef SHOTCHECK_H
#define SHOTCHECK_H

// The slots' lock files, in /tmp or the folder MONOLITH_SHOT_LOCKS names: one per slot (user id, slot number), and
// one in which every process that waits for a slot locks the byte at its process id (fcntl; the kernel frees it
// however the process ends). tools/request-queue.c counts those bytes, without locking anything itself.
#define SHOT_LOCK_FOLDER "/tmp"
#define SHOT_SLOT_FILE "%s/monolith-shot-%u-%d.lock"
#define SHOT_WAIT_FILE "%s/monolith-shot-%u-wait.lock"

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

// Drops what was recorded so far: the next ShotCheckResult speaks only of what comes after this
// (--shot-list: each picture has its own errors)
void ShotCheckForget(void);

// Whether the picture in `framebuffer` (the shot's target) is complete: 0 yes, 1 no
// (MS_LastError() says what went wrong). Also warns when video memory is nearly full.
unsigned char ShotCheckResult(unsigned int framebuffer);

#endif
