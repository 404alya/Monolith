// --ask: questions about places and objects of the map, one per line of a text file, answered as text on
// stdout. Asks the parsed scene and its ray casts; only a map with models needs the GPU load first.
// Reference: docs/code/ask.md

#ifndef ASK_H
#define ASK_H

#include <raylib.h>

typedef enum {
    ASK_NEAR,       // near <x y z> <radius>: the objects around a point
    ASK_IN,         // in <x0 y0 z0> <x1 y1 z1>: the objects that touch an area
    ASK_LINE,       // line [<file>:]<line>: what a map line (or a group line's group) is and where
    ASK_AROUND,     // around <x y z>: the first surface in the six directions
    ASK_RAY,        // ray <x y z> <x y z>: what is between two points
    ASK_UNDER,      // under [<file>:]<line>: what each object of a line rests on
    ASK_FITS,       // fits <x y z>: whether a player can stand there
} AskKind;

typedef struct {
    AskKind kind;
    int line;               // in the file of questions
    char *text;             // the question, to repeat it
    Vector3 a, b;           // its points (ASK_IN: the area's corners, a below b)
    float radius;           // ASK_NEAR
    char *mapFile;          // ASK_LINE, ASK_UNDER: the map-text file, NULL for the main one
    int mapLine;
} AskQuestion;

typedef struct {
    AskQuestion *questions;
    int count, cap;
} AskList;

// Reads the questions into `list` (zeroed by the caller), before any map loads.
// 0: read; 1: a line is wrong or the file can't be read (MS_LastError(): "file:line: message")
unsigned char AskLoad(AskList *list, const char *path);

// Prints the answers about `scene` on stdout, every line of them starting with "ask: ".
// 0: all answered; 1: a question names a map line that doesn't exist, or out of memory (the answer says so)
unsigned char AskRun(const AskList *list);

void AskFree(AskList *list);

#endif
