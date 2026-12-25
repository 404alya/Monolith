// The cameras of a run that takes pictures: the lines of a --shot-list file, and the flags that use the
// same words (--look-at, --look-at-line, --orbit, --plan, --section). Only text is read here, no map and
// no GPU: a bad line is refused before the map loads. The pictures: shotrun.h.
// Reference: docs/code/shotlist.md

#ifndef SHOTLIST_H
#define SHOTLIST_H

#include <raylib.h>
#include <stdbool.h>

#define SHOT_SIZE_MIN 64        // a picture's sides, in pixels
#define SHOT_SIZE_MAX 8192
#define SHOT_ORBIT_MOST 64      // sides of an orbit

typedef enum {
    SHOT_PLAIN = 0,             // eye, yaw, pitch
    SHOT_LOOK_AT,               // a clear view of a place
    SHOT_LOOK_AT_LINE,          // ... of what a map line made
    SHOT_ORBIT,                 // the place from several sides
    SHOT_PLAN,                  // cut open at a height, seen from above
    SHOT_SECTION,               // cut open at an x or z, seen from the side
} ShotKind;

// One line of the list, or one flag
typedef struct {
    ShotKind kind;
    char *name;                 // the picture is <shot without .png>-<name>.png; a flag's: ""
    int line;                   // where it stands in the file, from 1; a flag: 0
    Vector3 point;              // SHOT_PLAIN: the eye; SHOT_LOOK_AT, SHOT_ORBIT: the place
    float yaw, pitch;           // SHOT_PLAIN: radians, as LookDir takes them
    char *mapFile;              // SHOT_LOOK_AT_LINE: the map-text file, NULL for the main one
    int mapLine, copy;          // ... its line, and the `repeat` copy (from 0; -1: the first one in view)
    bool old;                   // ... of the map --shot-diff compares with ("old:" in front)
    float distance;             // SHOT_ORBIT: from the place, m
    int sides;
    char axis;                  // SHOT_PLAN: 'y'; SHOT_SECTION: 'x' or 'z'
    float at;                   // ... where it cuts, m
    bool hasArea;
    float area[4];              // ... what it shows: x0 z0 x1 z1, or a0 y0 a1 y1 (a: the other level axis)
    int width, height;          // 0: the shot's own size
} ShotCamera;

typedef struct {
    char *path;                 // the list's file or the flag, for messages
    ShotCamera *cameras;
    int count, cap;
} ShotList;

// What else names pictures in this run: a list's name must not meet those names
typedef struct {
    bool views;                 // --shot-views (numbers)
    bool ids, sheet, diff;      // --shot-ids, --sheet, --shot-diff (words at a name's end)
} ShotNames;

// Reads the list into `list` (zeroed by the caller).
// 0: read; 1: a line is wrong or the file can't be read (MS_LastError(): "file:line: message")
unsigned char ShotListLoad(ShotList *list, const char *path, ShotNames taken);

// The camera of a flag, from the words behind it: argv[0] is the flag ("--plan"), its words end at the
// next "--" or at argc. *used: how many words were taken. 0: added to `list`; 1: wrong (MS_LastError())
unsigned char ShotListFlag(ShotList *list, int argc, char **argv, int *used);

void ShotListFree(ShotList *list);

#endif
