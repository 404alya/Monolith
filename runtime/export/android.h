// android -- what the viewer needs of Android itself: its files, its start arguments, its screen, its end
//
// Only in the Android build (./build.sh --android). A program of your own can use the same calls, in this order:
//
//     int main(void)
//     {
//         AndroidBegin();                                  // full screen, no "app isn't responding" while loading
//         InitWindow(0, 0, "game");                        // the whole screen
//         if (!IsWindowReady() || !AndroidUnpack()) return AndroidFail(AndroidError());
//         MS_Scene *scene = MS_Load("<map>", ...);         // the files are in the working folder now
//         AndroidLoaded();                                 // from here on the frames answer the system
//         ...
//         AndroidEnd(0);                                   // in place of return
//     }

#ifndef VIEWER_ANDROID_H
#define VIEWER_ANDROID_H

#include "touch.h"

// Before InitWindow. Hides the system's bars, and from here to AndroidLoaded() every line that raylib, R3D or the
// runtime logs also answers the system's messages: an app that doesn't for 5 seconds is called unresponsive
void AndroidBegin(void);
void AndroidLoaded(void);

// The start arguments, as main() gets them elsewhere: the activity's text extra "args", separated by '|'
// (adb shell am start -n <package>/android.app.NativeActivity --es args '--view|2'). Returns their number
int AndroidArguments(char ***argv);

// True when a "Game Loop" test of Firebase Test Lab started the app: it plays by itself and ends with AndroidEnd,
// which ends the test. Errors crash it, as described at AndroidFail
bool AndroidTestLoop(void);

// Puts the files the APK carries into the app's data folder, when this build's aren't there yet, and makes that
// the working folder: from then on fopen("<map>/...") finds them, for every library. Draws a progress bar.
// False with the reason in AndroidError()
bool AndroidUnpack(void);
const char *AndroidError(void);

// The first error line of the log since AndroidBegin (a shader the driver refuses ...), or NULL
const char *AndroidLoggedError(void);

// Shows a message until BACK is pressed (needs a window; without one it is only logged), then ends the program.
// On a phone of Firebase Test Lab it crashes with the message instead: only a crash fails a test there. There an
// error that is logged after AndroidLoaded() does the same
int AndroidFail(const char *text);

// "Loading ..." on the screen, once
void AndroidShowLoading(const char *text);

// Ends the app and its process (nothing static survives into the next start). Doesn't return
void AndroidEnd(int status);

// Marks that a load is under way. False when the last one never ended: the system stopped the app, most likely for
// want of memory
bool AndroidLoadBegins(void);

// The size for InitWindow when the program draws only at `scale` (0 .. 1) of the display's resolution: the window
// gets that many pixels and the display's hardware scales them up, which costs the GPU nothing. The sizes and touches
// below are in the window's pixels. 0 x 0 (the whole display) for 1, or when the system doesn't say its size
void AndroidWindowSize(float scale, int *width, int *height);

float AndroidUnit(void);                // pixels per dp (1/160 inch)
TouchInsets AndroidInsets(void);        // what the camera hole takes away
void AndroidTouch(TouchControls *t);    // from now on every touch goes to t too (after InitWindow)
void AndroidKeepAwake(void);            // the screen stays on
const char *AndroidPictureFolder(void); // where pictures go: a folder of the app that adb can read
void *AndroidGLProc(const char *name);  // for MS_BeginGLDebugOutput
bool AndroidHasFloatTargets(void);      // what every map needs of the graphics driver

#endif
