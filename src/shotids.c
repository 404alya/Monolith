// --shot-ids: a picture where each object has its own colour, and the list of them.
// Reference: docs/code/shotids.md

#include "shotids.h"
#include "designer.h"
#include "png.h"
#include "workers.h"

#define LIST_PRINTED 12         // objects on stdout; the file has all

unsigned char ShotIdsMake(ShotIds *px, int width, int height)
{
    size_t n = (size_t)width * (size_t)height;
    *px = (ShotIds){ width, height, calloc(n, sizeof(MS_ObjRef)), calloc(n, sizeof(float)), calloc(n, 1) };
    if (px->obj && px->depth && px->cut) return 0;
    ShotIdsFree(px);
    MS_SetError("out of memory (the objects of a picture)");
    return 1;
}

void ShotIdsFree(ShotIds *px)
{
    free(px->obj);
    free(px->depth);
    free(px->cut);
    *px = (ShotIds){ 0 };
}

typedef struct { Camera3D camera; ShotIds *px; } CameraJob;

static void CameraRow(void *ctx, int y)
{
    const CameraJob *j = ctx;
    ShotIds *px = j->px;
    for (int x = 0; x < px->width; x++) {
        DesignerHit h = DesignerPickAt(j->camera, px->width, px->height, (float)x + 0.5f, (float)y + 0.5f);
        size_t at = (size_t)y * (size_t)px->width + (size_t)x;
        px->obj[at] = h.obj;
        px->depth[at] = h.dist;
    }
}

unsigned char ShotIdsCamera(Camera3D camera, int width, int height, ShotIds *px)
{
    if (ShotIdsMake(px, width, height) != 0) return 1;
    WorkersRun(height, CameraRow, &(CameraJob){ camera, px });
    return 0;
}

typedef struct { MS_ObjRef obj; int pixels; Color color; } Seen;

static int BySize(const void *pa, const void *pb)
{
    const Seen *a = pa, *b = pb;
    if (a->pixels != b->pixels) return a->pixels > b->pixels ? -1 : 1;
    if (a->obj.kind != b->obj.kind) return (int)a->obj.kind - (int)b->obj.kind;
    return a->obj.index - b->obj.index;
}

// The k-th colour (from 0): no two are the same, neighbours are far apart, none is dark
static Color ColorOf(int k)
{
    const unsigned int side = 192, all = side * side * side;
    unsigned int v = (unsigned int)(((unsigned long long)k * 4374361ull + 2999999ull) % all);     // (a factor without 2 and 3: each once)
    return (Color){ (unsigned char)(64 + v % side), (unsigned char)(64 + v / side % side), (unsigned char)(64 + v / side / side), 255 };
}

static void PrintSeen(FILE *f, const Seen *s, size_t pixels)
{
    static const char *const KIND[] = { "nothing", "box", "model", "light", "barrier", "shape", "fog bank", "probe" };
    const MS_Ref *r = MS_ObjectRef(scene, s->obj);
    const MS_MapFile *file = r ? MS_MapFileAt(scene, r->file) : NULL;
    if (!r) return;
    fprintf(f, "#%02x%02x%02x  %7.3f %%  %s:%d  copy %d part %d  %s %d  group \"%s\"  material \"%s\"\n", s->color.r, s->color.g, s->color.b,
            100.0 * s->pixels / (double)pixels, file ? file->path : "?", r->line, r->copy, r->part, KIND[s->obj.kind], s->obj.index,
            r->group >= 0 ? scene->groups[r->group] : "", DesignerMaterialLabel(s->obj));
}

unsigned char ShotIdsSave(const ShotIds *px, const char *name, const char *pngPath, const char *listPath)
{
    // The objects with their pixels: a table over every box, model and shape
    const size_t pixels = (size_t)px->width * (size_t)px->height;
    const int first[] = { 0, scene->boxCount, scene->boxCount + scene->modelCount };
    const int total = scene->boxCount + scene->modelCount + scene->shapeCount;
    int *slot = calloc((size_t)total + 1, sizeof(int));     // (0: not seen yet, else its place in seen[] + 1)
    unsigned char *rgb = calloc(pixels, 3);
    Seen *seen = NULL;
    int count = 0, cap = 0;
    bool ok = slot && rgb;
#define SLOT(o) slot[first[(o).kind == MS_OBJ_BOX ? 0 : (o).kind == MS_OBJ_MODEL ? 1 : 2] + (o).index]
    for (size_t i = 0; ok && i < pixels; i++) {
        MS_ObjRef o = px->obj[i];
        if (o.kind == MS_OBJ_NONE) continue;
        if (SLOT(o) == 0) {
            Seen *s = MS_PUSH(seen, count, cap);
            ok = s != NULL;
            if (!ok) break;
            *s = (Seen){ .obj = o };
            SLOT(o) = count;
        }
        seen[SLOT(o) - 1].pixels++;
    }
    if (count > 1) qsort(seen, (size_t)count, sizeof(Seen), BySize);
    for (int k = 0; k < count; k++) {
        seen[k].color = ColorOf(k);
        SLOT(seen[k].obj) = k + 1;
    }
    for (size_t i = 0; ok && i < pixels; i++) {
        if (px->obj[i].kind == MS_OBJ_NONE) continue;
        Color c = seen[SLOT(px->obj[i]) - 1].color;
        rgb[3 * i] = c.r;
        rgb[3 * i + 1] = c.g;
        rgb[3 * i + 2] = c.b;
    }
#undef SLOT
    if (!ok) MS_SetError("out of memory (the objects of a picture)");
    else if (!PngWrite((Image){ rgb, px->width, px->height, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8 }, pngPath)) {
        MS_SetError("could not save %s", pngPath);
        ok = false;
    }
    if (ok) {
        FILE *f = fopen(listPath, "w");
        if (f) {
            fprintf(f, "# color  share of the picture  map line  copy and part of the line  object  group  material\n");
            for (int k = 0; k < count; k++) PrintSeen(f, &seen[k], pixels);
        }
        ok = f && !ferror(f);
        if (f && fclose(f) != 0) ok = false;
        if (!ok) MS_SetError("could not write %s", listPath);
    }
    if (ok) {
        printf("shot-ids: %s: %d objects: %s, %s\n", name, count, pngPath, listPath);
        for (int k = 0; k < count && k < LIST_PRINTED; k++) PrintSeen(stdout, &seen[k], pixels);
        if (count > LIST_PRINTED) printf("... and %d more\n", count - LIST_PRINTED);
        fflush(stdout);
    }
    free(slot);
    free(rgb);
    free(seen);
    return ok ? 0 : 1;
}
