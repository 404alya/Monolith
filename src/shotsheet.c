// --sheet and --shot-diff: pictures made from the pictures of a run.
// Reference: docs/code/shotsheet.md

#include "shotsheet.h"
#include "monolith_scene.h"
#include "png.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SHEET_WIDTH     1920    // px, the whole sheet
#define SHEET_CELL_MOST 640     // px, one picture's width
#define SHEET_GAP       6
#define LABEL_SIZE      20      // raylib's own font, twice its size
#define LABEL_HEIGHT    26
#define DIFF_VISIBLE    8       // of 255
#define DIFF_TILE       32      // px: changes nearer than this get one frame

typedef struct { Image img; char *label; } Cell;

static struct {
    int columns, width;         // columns 0: no sheet; width: of one picture
    Cell *cells;
    int count, cap;
    bool failed;
} sheet;

void SheetBegin(int columns)
{
    SheetFree();
    sheet.columns = columns;
    sheet.width = (SHEET_WIDTH - SHEET_GAP * (columns + 1)) / columns;
    if (sheet.width > SHEET_CELL_MOST) sheet.width = SHEET_CELL_MOST;
}

void SheetAdd(const Image *img, const char *label)
{
    if (sheet.columns == 0) return;
    Cell c = { .img = ImageCopy(*img), .label = MS_StrDup(label) };
    if (c.img.data) {
        // (never enlarged)
        int w = img->width < sheet.width ? img->width : sheet.width;
        int h = (int)lroundf((float)img->height * (float)w / (float)img->width);
        ImageResize(&c.img, w, h > 0 ? h : 1);
    }
    Cell *slot = c.img.data && c.label ? MS_PUSH(sheet.cells, sheet.count, sheet.cap) : NULL;
    if (slot) *slot = c;
    else {
        UnloadImage(c.img);
        free(c.label);
        sheet.failed = true;
    }
}

unsigned char SheetSave(const char *path)
{
    if (sheet.columns == 0 || (sheet.count == 0 && !sheet.failed)) return 0;
    const int rows = (sheet.count + sheet.columns - 1) / sheet.columns;
    const int used = sheet.count < sheet.columns ? sheet.count : sheet.columns;
    int height = SHEET_GAP;
    for (int r = 0; r < rows; r++) {
        int tall = 0;
        for (int i = r * sheet.columns; i < sheet.count && i < (r + 1) * sheet.columns; i++)
            if (sheet.cells[i].img.height > tall) tall = sheet.cells[i].img.height;
        height += tall + LABEL_HEIGHT + SHEET_GAP;
    }
    Image all = sheet.failed ? (Image){ 0 } : GenImageColor(SHEET_GAP + used * (sheet.width + SHEET_GAP), height, (Color){ 24, 24, 28, 255 });
    ImageFormat(&all, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
    int y = SHEET_GAP;
    for (int r = 0; all.data && r < rows; r++) {
        int tall = 0;
        for (int i = r * sheet.columns; i < sheet.count && i < (r + 1) * sheet.columns; i++) {
            const Cell *c = &sheet.cells[i];
            const int x = SHEET_GAP + (i % sheet.columns) * (sheet.width + SHEET_GAP);
            ImageDrawText(&all, c->label, x + 2, y + 3, LABEL_SIZE, RAYWHITE);
            ImageDraw(&all, c->img, (Rectangle){ 0, 0, (float)c->img.width, (float)c->img.height },
                      (Rectangle){ (float)x, (float)(y + LABEL_HEIGHT), (float)c->img.width, (float)c->img.height }, WHITE);
            // (a long label ends at its picture)
            ImageDrawRectangle(&all, x + sheet.width, y, SHEET_GAP, LABEL_HEIGHT, (Color){ 24, 24, 28, 255 });
            if (c->img.height > tall) tall = c->img.height;
        }
        y += tall + LABEL_HEIGHT + SHEET_GAP;
    }
    const bool ok = all.data && PngWrite(all, path);
    if (!ok) MS_SetError(all.data ? "could not save %s" : "%s: out of memory (the sheet)", path);
    UnloadImage(all);
    SheetFree();
    return ok ? 0 : 1;
}

void SheetFree(void)
{
    for (int i = 0; i < sheet.count; i++) {
        UnloadImage(sheet.cells[i].img);
        free(sheet.cells[i].label);
    }
    free(sheet.cells);
    memset(&sheet, 0, sizeof(sheet));
}

// A frame just outside the pixels x0 .. x1, y0 .. y1
static void Frame(Image *img, int x0, int y0, int x1, int y1)
{
    ImageDrawRectangleLines(img, (Rectangle){ (float)(x0 - 5), (float)(y0 - 5), (float)(x1 - x0 + 11), (float)(y1 - y0 + 11) }, 2, RED);
}

unsigned char ShotDiffMake(const Image *a, const Image *b, ShotDiff *diff, Image *marked)
{
    *diff = (ShotDiff){ 0 };
    *marked = (Image){ 0 };
    if (!a->data || !b->data || a->width != b->width || a->height != b->height || a->format != PIXELFORMAT_UNCOMPRESSED_R8G8B8 ||
        b->format != PIXELFORMAT_UNCOMPRESSED_R8G8B8) {
        MS_SetError("the two pictures can't be compared: not the same size");
        return 1;
    }
    const int w = a->width, h = a->height, tw = (w + DIFF_TILE - 1) / DIFF_TILE, th = (h + DIFF_TILE - 1) / DIFF_TILE;
    // Per tile its changed pixels (x0 y0 x1 y1, x1 -1: none), so that a frame fits its patch
    typedef struct { int x0, y0, x1, y1; } Patch;
    Patch *tiles = malloc((size_t)tw * (size_t)th * sizeof(Patch));
    int *stack = malloc((size_t)tw * (size_t)th * sizeof(int));
    unsigned char *out = malloc((size_t)w * (size_t)h * 3);
    if (!tiles || !stack || !out) {
        free(tiles);
        free(stack);
        free(out);
        MS_SetError("out of memory (comparing two pictures)");
        return 1;
    }
    for (int t = 0; t < tw * th; t++) tiles[t] = (Patch){ w, h, -1, -1 };
    const unsigned char *pa = a->data, *pb = b->data;
    diff->x0 = w;
    diff->y0 = h;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const size_t i = 3 * ((size_t)y * (size_t)w + (size_t)x);
            int most = 0;
            for (int c = 0; c < 3; c++) {
                int d = abs(pa[i + c] - pb[i + c]);
                if (d > most) most = d;
            }
            const int grey = (pb[i] * 77 + pb[i + 1] * 150 + pb[i + 2] * 29) >> 8;
            const Color shown = most > DIFF_VISIBLE ? (Color){ 255, 0, 255, 255 } : most > 0 ? (Color){ 255, 150, 0, 255 }
                              : (Color){ (unsigned char)(40 + grey / 2), (unsigned char)(40 + grey / 2), (unsigned char)(40 + grey / 2), 255 };
            memcpy(out + i, &shown, 3);
            if (most == 0) continue;
            diff->changed++;
            // Frames and bounds are for what can be seen; the faint changes count until there is one
            const bool seen = most > DIFF_VISIBLE;
            if (seen && diff->visible++ == 0) {
                for (int t = 0; t < tw * th; t++) tiles[t] = (Patch){ w, h, -1, -1 };
                diff->x0 = w;
                diff->y0 = h;
                diff->x1 = diff->y1 = 0;
            }
            if (!seen && diff->visible > 0) continue;
            Patch *t = &tiles[y / DIFF_TILE * tw + x / DIFF_TILE];
            if (x < t->x0) t->x0 = x;
            if (y < t->y0) t->y0 = y;
            if (x > t->x1) t->x1 = x;
            if (y > t->y1) t->y1 = y;
            if (x < diff->x0) diff->x0 = x;
            if (y < diff->y0) diff->y0 = y;
            if (x > diff->x1) diff->x1 = x;
            if (y > diff->y1) diff->y1 = y;
        }
    *marked = (Image){ out, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8 };

    // Neighbouring tiles with changes are one patch
    for (int t = 0; t < tw * th; t++) {
        if (tiles[t].x1 < 0) continue;
        Patch p = tiles[t];
        int top = 0;
        stack[top++] = t;
        tiles[t].x1 = -1;
        while (top > 0) {
            const int at = stack[--top], x = at % tw, y = at / tw;
            for (int k = 0; k < 9; k++) {
                const int nx = x + k % 3 - 1, ny = y + k / 3 - 1;
                if (nx < 0 || ny < 0 || nx >= tw || ny >= th) continue;
                Patch *n = &tiles[ny * tw + nx];
                if (n->x1 < 0) continue;
                if (n->x0 < p.x0) p.x0 = n->x0;
                if (n->y0 < p.y0) p.y0 = n->y0;
                if (n->x1 > p.x1) p.x1 = n->x1;
                if (n->y1 > p.y1) p.y1 = n->y1;
                n->x1 = -1;
                stack[top++] = ny * tw + nx;
            }
        }
        Frame(marked, p.x0, p.y0, p.x1, p.y1);
    }
    free(tiles);
    free(stack);
    return 0;
}
