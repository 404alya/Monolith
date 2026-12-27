// A map's own code (maps/<name>/runtime/map.c) in the editor: built into a shared library, checked against
// what the developer accepted, loaded, given to the scene, and built again when a file changes.
// The view-only build has no compiler: the code of the packages in maps/ is compiled into it (nob.c).
// Reference: docs/code/mapcode.md, docs/map-code.md 9
#ifndef MONOLITH_MAPCODE_H
#define MONOLITH_MAPCODE_H

#include "monolith_scene.h"

// Before the first MapCodeOpen. off: never load any code (--no-map-code); effectTime: the effect clock held
// there, below 0: running; canAccept: a person is at this program (false in an agent's shell)
void MapCodeSetup(bool off, double effectTime, bool canAccept);

// After every MS_Upload of a scene (the start, a renderer restart, --shot-diff's old map): the effect clock set and the package's code
// attached. The first time it is built when needed, waiting for the compiler (~0.5 s).
//   0: attached; 1: the package has no code, or none is loaded in this run; 2: it runs without its code, and
//   MapCodeNote() says why (logged)
unsigned char MapCodeOpen(MS_Scene *s);

// Once a frame in the window: looks for changed files (twice a second), runs the compiler in the background and
// swaps the code when it is ready. The old code stays until then, and when the new one doesn't build.
//   0: nothing new; 1: new code attached; 2: MapCodeNote() changed
unsigned char MapCodePoll(MS_Scene *s, float dt);
// The map was loaded again: its ids may have changed, so the id header is written and compared at the next poll
void MapCodeMapChanged(void);

// Accepts the package's files as they are now (F8), and with `changes` every later change of them while this
// program runs. The next poll builds them.
//   0: accepted; 1: nothing waits for it; 2: refused or not written, MS_LastError()
unsigned char MapCodeAccept(const MS_Scene *s, bool changes);
// --accept-map-code: prints the files and their hash and accepts them. The program's exit code
int MapCodeAcceptPrint(const MS_Scene *s);

// Starts the attached code again (shutdown, init): behaviour was turned off
void MapCodeRestart(MS_Scene *s);
// Puts the clock where MapCodeSetup wants it, or holds it at 0 (`hold`: a request's pictures)
void MapCodeClock(MS_Scene *s, bool hold);

// Whether code is attached
bool MapCodeLoaded(void);
// Why the map runs without its (newest) code, "" when all is well; valid until the next call
const char *MapCodeNote(void);
// Whether the note is about files that wait for F8
bool MapCodeWaits(void);

// After MS_Unload: closes the library
void MapCodeClose(void);

#endif
