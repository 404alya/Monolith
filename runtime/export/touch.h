// touch -- the viewer's touch controls: a stick for the left thumb, looking around with the right one, buttons
//
// It takes touches as events (a finger down, moved, up), not as the state at a frame: on a slow phone a quick
// tap begins and ends between two frames. It draws with raylib and knows nothing about Android or the map.

#ifndef VIEWER_TOUCH_H
#define VIEWER_TOUCH_H

#include <raylib.h>
#include <stdbool.h>

typedef enum { TOUCH_DOWN, TOUCH_MOVE, TOUCH_UP, TOUCH_CANCEL } TouchAction;    // TOUCH_CANCEL: all fingers

enum { TOUCH_BUTTON_PREV, TOUCH_BUTTON_NEXT, TOUCH_BUTTON_VARIATION, TOUCH_BUTTON_UP, TOUCH_BUTTON_DOWN,
       TOUCH_BUTTON_COUNT };

// The space the screen's edges take away, in pixels (the camera hole, round corners)
typedef struct { int left, top, right, bottom; } TouchInsets;

typedef struct {
    // the layout (TouchLayout)
    float unit;                         // pixels per dp, 1/160 inch
    Rectangle button[TOUCH_BUTTON_COUNT];   // width 0: not there
    Rectangle title;                    // where the viewpoint's name goes, between its two buttons
    float split;                        // left of this x a finger moves, right of it one looks around

    // the fingers: their ids, -1 for none
    int stickId, lookId, buttonId[TOUCH_BUTTON_COUNT];
    Vector2 stickAt, stickNow, lookNow; // where the stick appeared, where its finger is; the looking finger

    // what happened since the last TouchTake
    Vector2 look;
    int pressed[TOUCH_BUTTON_COUNT];
} TouchControls;

// What the fingers ask for since the last call
typedef struct {
    Vector2 move;       // x right, y forward, length 0 to 1
    bool fast;          // the stick is pushed well past its ring
    Vector2 look;       // pixels
    float rise;         // -1 down, 1 up
    int step;           // viewpoints forward (negative: back)
    int variations;     // variations forward
} TouchCommands;

// Places everything for a screen; variations: with a button for them. Keeps the fingers that are down
void TouchLayout(TouchControls *t, int width, int height, float unit, TouchInsets insets, bool variations);
void TouchReset(TouchControls *t);      // no finger is down (once, before the first event)
void TouchEvent(TouchControls *t, TouchAction action, int id, Vector2 at);
TouchCommands TouchTake(TouchControls *t);
void TouchDraw(const TouchControls *t, const char *title, const char *variation);

// raylib's font in a size that keeps its pixels square: the multiple of 10 nearest to `dp`
int TouchTextSize(float unit, float dp);

#endif
