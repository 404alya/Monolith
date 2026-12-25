// Pictures made from the pictures of a run: --sheet puts them all on one, --shot-diff marks what changed
// between two.
// Reference: docs/code/shotsheet.md

#ifndef SHOTSHEET_H
#define SHOTSHEET_H

#include <raylib.h>

// --sheet: from here on every picture given to SheetAdd is kept small, for a sheet `columns` wide
void SheetBegin(int columns);
// Adds an RGB picture with its label; nothing without SheetBegin. Out of memory: SheetSave says so
void SheetAdd(const Image *img, const char *label);
// Saves the sheet and forgets the pictures. 0: saved, or no sheet was begun; 1: not (MS_LastError())
unsigned char SheetSave(const char *path);
void SheetFree(void);

// What two RGB pictures of one size have different
typedef struct {
    int changed;                // pixels that differ at all
    int visible;                // ... by more than 8 of 255 in a channel
    int x0, y0, x1, y1;         // the pixels around the visible ones (none visible: around all)
} ShotDiff;

// Compares, and makes *marked: the picture `b` pale and grey, visible changes in magenta, the others in
// orange, a frame around each patch of visible ones (none visible: of all). 0: done (UnloadImage(*marked)); 1: not (MS_LastError())
unsigned char ShotDiffMake(const Image *a, const Image *b, ShotDiff *diff, Image *marked);

#endif
