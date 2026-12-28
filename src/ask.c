// --ask: questions about places and objects of the map, answered as text.
// Reference: docs/code/ask.md

#include "ask.h"
#include "common.h"
#include "designer.h"
#include "player.h"
#include "shotfind.h"
#include "words.h"
#include "workers.h"
#include "mapedit.h"
#include <float.h>
#include <math.h>

#define ROWS_MOST       20          // rows of one answer; what is left out is counted
#define TEXT_MOST       200         // letters of a map line that are repeated
#define CONTACT         0.0015f     // m: surfaces this near touch
#define SAMPLES         5           // under: SAMPLES x SAMPLES places of an object's underside
#define UNDER_MOST      500         // under: objects of a line that are looked at

// #region The questions

static unsigned char ReadQuestion(Words *w, AskQuestion *q)
{
    static const char *const POINT[] = { "x", "y", "z" };
    static const char *const TWO[] = { "x0", "y0", "z0", "x1", "y1", "z1" };
    static const struct { const char *word, *form; AskKind kind; } KINDS[] = {
        { "near", "near <x> <y> <z> <radius>", ASK_NEAR },
        { "in", "in <x0> <y0> <z0> <x1> <y1> <z1>", ASK_IN },
        { "line", "line [<file>:]<line>", ASK_LINE },
        { "around", "around <x> <y> <z>", ASK_AROUND },
        { "ray", "ray <x0> <y0> <z0> <x1> <y1> <z1>", ASK_RAY },
        { "under", "under [<file>:]<line>", ASK_UNDER },
        { "fits", "fits <x> <y> <z>", ASK_FITS },
    };
    const char *word = WordsNext(w);
    size_t k = 0;
    while (k < sizeof(KINDS) / sizeof(KINDS[0]) && strcmp(KINDS[k].word, word) != 0) k++;
    if (k == sizeof(KINDS) / sizeof(KINDS[0]))
        return WordsBad(w, "'%s' is no question: near, in, line, around, ray, under or fits", word);
    q->kind = KINDS[k].kind;
    w->form = KINDS[k].form;
    if (q->kind == ASK_LINE || q->kind == ASK_UNDER) {
        const char *line = WordsNext(w);
        if (!line) return WordsBad(w, "the map line is missing: %s", w->form);
        if (WordsMapLine(w, line, &q->mapFile, &q->mapLine) != 0) return 1;
    } else if (q->kind == ASK_IN || q->kind == ASK_RAY) {
        float v[6];
        if (WordsFloats(w, TWO, 6, v) != 0) return 1;
        q->a = (Vector3){ v[0], v[1], v[2] };
        q->b = (Vector3){ v[3], v[4], v[5] };
        if (q->kind == ASK_IN) {
            Vector3 lo = Vector3Min(q->a, q->b);
            q->b = Vector3Max(q->a, q->b);
            q->a = lo;
        } else if (Vector3Distance(q->a, q->b) < 0.001f) return WordsBad(w, "the two points are the same");
    } else {
        float at[3];                    // (an array: a Vector3's fields are not one)
        if (WordsFloats(w, POINT, 3, at) != 0) return 1;
        q->a = (Vector3){ at[0], at[1], at[2] };
        double r = 0.0;
        if (q->kind == ASK_NEAR && WordsNumber(w, "radius", &r) != 0) return 1;
        if (q->kind == ASK_NEAR && r <= 0.0) return WordsBad(w, "radius: more than 0");
        q->radius = (float)r;
    }
    const char *more = WordsNext(w);
    return more ? WordsBad(w, "'%s' is too much: %s", more, w->form) : 0;
}

unsigned char AskLoad(AskList *list, const char *path)
{
    char *text = FileExists(path) ? LoadFileText(path) : NULL;
    if (!text) {
        MS_SetError("%s: cannot read the questions", path);
        return 1;
    }
    unsigned char status = 0;
    char *next = text;
    for (int line = 1; status == 0 && next; line++) {
        char *at = next;
        next = strchr(at, '\n');
        if (next) *next++ = '\0';
        at[strcspn(at, "#")] = '\0';
        at += strspn(at, " \t\r\v\f");
        for (size_t n = strlen(at); n > 0 && strchr(" \t\r\v\f", at[n - 1]); n--) at[n - 1] = '\0';
        if (!*at) continue;
        Words w = { .file = path, .line = line, .form = "<question>", .rest = at };
        AskQuestion q = { .line = line, .text = MS_StrDup(at) };
        status = q.text ? ReadQuestion(&w, &q) : WordsBad(&w, "out of memory");
        AskQuestion *slot = status == 0 ? MS_PUSH(list->questions, list->count, list->cap) : NULL;
        if (slot) *slot = q;
        else {
            if (status == 0) status = WordsBad(&w, "out of memory");
            free(q.text);
            free(q.mapFile);
        }
    }
    UnloadFileText(text);
    if (status == 0 && list->count == 0) {
        MS_SetError("%s: no question in the file", path);
        status = 1;
    }
    return status;
}

void AskFree(AskList *list)
{
    for (int i = 0; i < list->count; i++) {
        free(list->questions[i].text);
        free(list->questions[i].mapFile);
    }
    free(list->questions);
    *list = (AskList){ 0 };
}

// #endregion

// #region Objects as turned boxes

// The object as a box along its own axes: a box, barrier or shape exactly (a shape: the box around it), a
// fog bank or probe its box, a model its bounds, a light a point
static MS_TurnedBox SolidOf(MS_ObjRef o)
{
    if (o.kind == MS_OBJ_BOX && scene->boxTurned && scene->boxTurned[o.index] >= 0) return scene->turnedBoxes[scene->boxTurned[o.index]];
    if (o.kind == MS_OBJ_BARRIER) return scene->barriers[o.index].shape;
    if (o.kind == MS_OBJ_SHAPE) return scene->shapes[o.index].shape;
    if (o.kind == MS_OBJ_FOG_BANK || o.kind == MS_OBJ_PROBE) return DesignerFloorBox(o);
    BoundingBox b = MS_ObjectBounds(scene, o);
    return (MS_TurnedBox){ .center = Vector3Scale(Vector3Add(b.min, b.max), 0.5f), .size = Vector3Subtract(b.max, b.min),
                           .axis = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
}

static bool IsTurned(MS_ObjRef o)
{
    return (o.kind == MS_OBJ_BOX && scene->boxTurned && scene->boxTurned[o.index] >= 0) ||
           (o.kind == MS_OBJ_BARRIER && scene->barriers[o.index].turned) || (o.kind == MS_OBJ_SHAPE && scene->shapes[o.index].turned) ||
           (o.kind == MS_OBJ_FOG_BANK && (scene->fogBanks[o.index].rotationDeg.x != 0.0f || scene->fogBanks[o.index].rotationDeg.y != 0.0f ||
                                          scene->fogBanks[o.index].rotationDeg.z != 0.0f)) ||
           (o.kind == MS_OBJ_PROBE && Vector3LengthSqr(scene->probes[o.index].rotationDeg) > 0.0f);
}

// Whether a vertical line meets the object's own surface as triangles (else: as its box)
static bool IsMesh(MS_ObjRef o)
{
    return o.kind == MS_OBJ_MODEL || (o.kind == MS_OBJ_SHAPE && scene->shapes[o.index].kind != MS_SHAPE_CUBE);
}

static float DistanceTo(const MS_TurnedBox *t, Vector3 p)
{
    const Vector3 d = Vector3Subtract(p, t->center);
    const float half[3] = { 0.5f * t->size.x, 0.5f * t->size.y, 0.5f * t->size.z };
    float sum = 0.0f;
    for (int k = 0; k < 3; k++) {
        float out = fmaxf(0.0f, fabsf(Vector3DotProduct(d, t->axis[k])) - half[k]);
        sum += out * out;
    }
    return sqrtf(sum);
}

// Whether two boxes are nowhere more than `gap` apart along any axis that could separate them
static bool Touches(const MS_TurnedBox *a, const MS_TurnedBox *b, float gap)
{
    const Vector3 d = Vector3Subtract(b->center, a->center);
    for (int k = 0; k < 15; k++) {
        Vector3 axis = k < 3 ? a->axis[k] : k < 6 ? b->axis[k - 3] : Vector3CrossProduct(a->axis[(k - 6) / 3], b->axis[(k - 6) % 3]);
        float length = Vector3Length(axis);
        if (length < 1e-4f) continue;       // (parallel edges: the faces' axes cover it)
        axis = Vector3Scale(axis, 1.0f / length);
        const float sa[3] = { a->size.x, a->size.y, a->size.z }, sb[3] = { b->size.x, b->size.y, b->size.z };
        float reach = gap;
        for (int m = 0; m < 3; m++)
            reach += 0.5f * (sa[m] * fabsf(Vector3DotProduct(a->axis[m], axis)) + sb[m] * fabsf(Vector3DotProduct(b->axis[m], axis)));
        if (fabsf(Vector3DotProduct(d, axis)) > reach) return false;
    }
    return true;
}

static bool SameObject(MS_ObjRef a, MS_ObjRef b) { return a.kind == b.kind && a.index == b.index; }

// #endregion

// #region Rows

// The start of every line of an answer
static void Begin(void) { printf("ask:   "); }

// " <x> <y> <z>", up to the millimetre
static void PrintPoint(Vector3 p)
{
    const float v[3] = { p.x, p.y, p.z };
    for (int k = 0; k < 3; k++) {
        double r = round((double)v[k] * 1000.0) / 1000.0 + 0.0;
        printf(" %.10g", r);
    }
}

static void PrintBounds(BoundingBox b)
{
    PrintPoint(b.min);
    printf(" ..");
    PrintPoint(b.max);
}

// "<file>:<line> (<kind>, group, material)"
static void PrintLabel(MS_ObjRef o)
{
    char *label = ShotObjectLabel(o);
    printf("%s", label ? label : "?");
    free(label);
}

static void PrintKind(MS_ObjRef o)
{
    static const char *const KIND[] = { "nothing", "box", "model", "light", "barrier", "shape", "fog bank", "probe" };
    printf("%s%s", IsTurned(o) ? "turned " : "", KIND[o.kind]);
    if (o.kind == MS_OBJ_MODEL) printf(" %s", scene->modelFiles[scene->models[o.index].file].path);
    if (o.kind == MS_OBJ_SHAPE) printf(" %s", MsgNameOr(MS_ShapeKindName(scene->shapes[o.index].kind)));
}

// The objects one map line has in an answer
typedef struct {
    MS_ObjRef first;            // the nearest one
    float distance;             // its distance
    int count;
    BoundingBox bounds;         // around all of them
    int file, line, order;
} Row;

typedef struct { Row *rows; int count, cap; } Rows;

static int ByLine(const void *a, const void *b)
{
    const Row *x = a, *y = b;
    if (x->file != y->file) return x->file < y->file ? -1 : 1;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    if (x->distance != y->distance) return x->distance < y->distance ? -1 : 1;
    return (x->order > y->order) - (x->order < y->order);
}

static int ByDistance(const void *a, const void *b)
{
    const Row *x = a, *y = b;
    if (x->distance != y->distance) return x->distance < y->distance ? -1 : 1;
    return ByLine(a, b);
}

static bool AddRow(Rows *r, MS_ObjRef o, float distance)
{
    const MS_Ref *ref = MS_ObjectRef(scene, o);
    if (!ref) return true;
    Row *row = MS_PUSH(r->rows, r->count, r->cap);
    if (row) *row = (Row){ .first = o, .distance = distance, .count = 1, .bounds = MS_ObjectBounds(scene, o),
                           .file = ref->file, .line = ref->line, .order = r->count };
    return row != NULL;
}

// One row per map line: the nearest object stands for all
static void MergeRows(Rows *r)
{
    if (r->count == 0) return;
    qsort(r->rows, (size_t)r->count, sizeof(Row), ByLine);
    int n = 0;
    for (int i = 1; i < r->count; i++) {
        Row *to = &r->rows[n], *x = &r->rows[i];
        if (to->file == x->file && to->line == x->line) {
            to->count++;
            to->bounds = (BoundingBox){ Vector3Min(to->bounds.min, x->bounds.min), Vector3Max(to->bounds.max, x->bounds.max) };
        } else r->rows[++n] = *x;
    }
    r->count = n + 1;
}

// distance: also how far away. What is left out is counted
static void PrintRows(const Rows *r, bool distance)
{
    for (int i = 0; i < r->count && i < ROWS_MOST; i++) {
        const Row *x = &r->rows[i];
        const MS_Ref *ref = MS_ObjectRef(scene, x->first);
        const MS_MapFile *f = MS_MapFileAt(scene, x->file);
        Begin();
        if (distance) printf("%.3f m  ", x->distance);
        printf("%s:%d  ", f ? f->path : "?", x->line);
        if (x->count > 1) printf("%d x ", x->count);
        PrintKind(x->first);
        if (x->first.kind != MS_OBJ_LIGHT) {
            printf("  size");
            PrintPoint(SolidOf(x->first).size);
        }
        printf("  %s", x->count > 1 ? distance ? "nearest at" : "first at" : "at");
        if (x->first.kind == MS_OBJ_LIGHT) PrintPoint(MS_ObjectBounds(scene, x->first).min);
        else PrintBounds(MS_ObjectBounds(scene, x->first));
        printf("  group \"%s\"", ref->group >= 0 ? scene->groups[ref->group] : "");
        if (!EditKindNoSurface(x->first.kind) && x->first.kind != MS_OBJ_BARRIER) printf("  material \"%s\"", DesignerMaterialLabel(x->first));
        printf("\n");
    }
    int left = 0;
    for (int i = ROWS_MOST; i < r->count; i++) left += r->rows[i].count;
    if (left > 0) {
        Begin();
        printf("... and %d more map line%s (%d object%s)\n", r->count - ROWS_MOST, r->count - ROWS_MOST == 1 ? "" : "s", left, left == 1 ? "" : "s");
    }
}

// #endregion

// #region near, in, line

// Out of memory, as an answer. Returns 1
static unsigned char NoMemory(void)
{
    Begin();
    printf("out of memory\n");
    return 1;
}

static unsigned char AnswerObjects(const AskQuestion *q)
{
    const MS_TurnedBox area = { .center = Vector3Scale(Vector3Add(q->a, q->b), 0.5f), .size = Vector3Subtract(q->b, q->a),
                                .axis = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
    const Vector3 from = q->kind == ASK_IN ? area.center : q->a;
    Rows r = { 0 };
    bool ok = true;
    int objects = 0;
    for (int e = 0; ok && e < scene->entityCount; e++) {
        if (!MS_EntityPresent(scene, e)) continue;
        const MS_ObjRef o = scene->entityObjects[e];
        const MS_TurnedBox t = SolidOf(o);
        const float d = DistanceTo(&t, from);
        if (q->kind == ASK_IN ? !Touches(&t, &area, 1e-4f) : d > q->radius) continue;
        ok = AddRow(&r, o, d);
        objects++;
    }
    if (ok) {
        MergeRows(&r);
        if (r.count > 1) qsort(r.rows, (size_t)r.count, sizeof(Row), ByDistance);
        Begin();
        if (objects == 0) printf("nothing there\n");
        else printf("%d object%s of %d map line%s, nearest %sfirst\n", objects, objects == 1 ? "" : "s", r.count, r.count == 1 ? "" : "s",
                    q->kind == ASK_IN ? "to the middle " : "");
        PrintRows(&r, true);
    }
    free(r.rows);
    return ok ? 0 : NoMemory();
}

// The file index of a question's map line, with its text. 0: there; 1: there is no such line (answered)
static unsigned char FindLine(const AskQuestion *q, int *file, const char **text, int *length)
{
    *file = q->mapFile ? MS_MapFileFind(scene, q->mapFile) : 0;
    *text = *file >= 0 ? MS_LineText(scene, *file, q->mapLine, length) : NULL;
    if (*text) return 0;
    Begin();
    if (*file < 0) printf("error: the map has no text file %s\n", q->mapFile);
    else printf("error: the file has no line %d\n", q->mapLine);
    return 1;
}

// The name in a `group "<name>"` line, *length letters; NULL for another line
static const char *GroupName(const char *text, int *length)
{
    int at = 0, n = *length;
    while (at < n && (text[at] == ' ' || text[at] == '\t')) at++;
    if (n - at < 7 || strncmp(text + at, "group", 5) != 0) return NULL;
    at += 5;
    while (at < n && (text[at] == ' ' || text[at] == '\t')) at++;
    if (at >= n || text[at] != '"') return NULL;
    const char *end = memchr(text + at + 1, '"', (size_t)(n - at - 1));
    if (!end) return NULL;
    *length = (int)(end - (text + at + 1));
    return text + at + 1;
}

static unsigned char AnswerLine(const AskQuestion *q)
{
    int file, length;
    const char *text;
    if (FindLine(q, &file, &text, &length) != 0) return 1;
    Begin();
    printf("%.*s%s\n", length < TEXT_MOST ? length : TEXT_MOST, text, length > TEXT_MOST ? " ..." : "");
    int nameLength = length;
    const char *name = GroupName(text, &nameLength);

    Rows r = { 0 };
    bool ok = true, sizes = false;
    int left = 0;       // objects the variation leaves out
    for (int e = 0; ok && e < scene->entityCount; e++) {
        const MS_ObjRef o = scene->entityObjects[e];
        const MS_Ref *ref = MS_ObjectRef(scene, o);
        if (!ref) continue;
        if (name) {
            const char *of = ref->group >= 0 ? scene->groups[ref->group] : "";
            if ((int)strlen(of) != nameLength || strncmp(of, name, (size_t)nameLength) != 0) continue;
        } else if (ref->line != q->mapLine || ref->file != file) continue;
        if (!MS_EntityPresent(scene, e)) {
            left++;
            continue;
        }
        ok = AddRow(&r, o, 0.0f);
        if (ok && !name) sizes = sizes || Vector3Distance(SolidOf(r.rows[0].first).size, SolidOf(o).size) > 0.0005f;
    }
    if (ok) {
        MergeRows(&r);
        if (r.count == 0) {
            Begin();
            if (left > 0) printf("left out in this variation (%d object%s)\n", left, left == 1 ? "" : "s");
            else printf("makes no object\n");
        } else {
            BoundingBox all = r.rows[0].bounds;
            int objects = 0;
            for (int i = 0; i < r.count; i++) {
                all = (BoundingBox){ Vector3Min(all.min, r.rows[i].bounds.min), Vector3Max(all.max, r.rows[i].bounds.max) };
                objects += r.rows[i].count;
            }
            if (objects > 1 || left > 0) {      // (else its row says it all)
                Begin();
                printf("%d object%s", objects, objects == 1 ? "" : "s");
                if (name) printf(" of %d map line%s", r.count, r.count == 1 ? "" : "s");
                printf(", all within");
                PrintBounds(all);
                if (sizes) printf(", of different sizes");
                if (left > 0) printf(", %d more left out in this variation", left);
                printf("\n");
            }
            PrintRows(&r, false);
        }
    }
    free(r.rows);
    return ok ? 0 : NoMemory();
}

// #endregion

// #region around, ray

static void PrintInside(Vector3 p, const char *what)
{
    int box = ShotBoxAround(p);
    if (box < 0) return;
    Begin();
    printf("%s is inside ", what);
    PrintLabel((MS_ObjRef){ MS_OBJ_BOX, box });
    printf(", which is looked out of\n");
}

static void AnswerAround(const AskQuestion *q)
{
    static const struct { const char *name; Vector3 dir; } WAYS[] = {
        { "up   +y", { 0, 1, 0 } }, { "down -y", { 0, -1, 0 } }, { "+x", { 1, 0, 0 } },
        { "-x", { -1, 0, 0 } }, { "+z", { 0, 0, 1 } }, { "-z", { 0, 0, -1 } },
    };
    PrintInside(q->a, "the point");
    for (int k = 0; k < 6; k++) {
        MS_Hit h = MS_Raycast(scene, q->a, WAYS[k].dir, 0.0f);
        Begin();
        printf("%-7s  ", WAYS[k].name);
        if (h.obj.kind == MS_OBJ_NONE) printf("nothing");
        else {
            printf("%.3f m  ", h.dist);
            PrintLabel(h.obj);
        }
        printf("\n");
    }
}

static void AnswerRay(const AskQuestion *q)
{
    const Vector3 to = Vector3Subtract(q->b, q->a);
    const float length = Vector3Length(to);
    PrintInside(q->a, "the first point");
    MS_Hit h = MS_Raycast(scene, q->a, Vector3Scale(to, 1.0f / length), length);
    Begin();
    if (h.obj.kind == MS_OBJ_NONE) printf("free, %.3f m\n", length);
    else {
        printf("hits after %.3f of %.3f m, at", h.dist, length);
        PrintPoint(h.point);
        printf(": ");
        PrintLabel(h.obj);
        printf("\n");
    }
}

// #endregion

// #region under

// Whether two objects come from one map line (or are both nothing)
static bool SameLine(MS_ObjRef a, MS_ObjRef b)
{
    const MS_Ref *x = MS_ObjectRef(scene, a), *y = MS_ObjectRef(scene, b);
    return x && y ? x->file == y->file && x->line == y->line : x == y;
}

// How an object is held
typedef struct {
    MS_ObjRef self, below, beside;      // below: what it rests on, stands in or hangs over; beside: what it touches
    float gap;                          // to `below`; negative: that deep in it. INFINITY: nothing below
    int count;                          // rows: objects held in the same way
} Hold;

// The lowest and highest height of a turned box on the vertical line at x, z. False: the line misses it
static bool Column(const MS_TurnedBox *t, float x, float z, float *lo, float *hi)
{
    const Vector3 from = { x - t->center.x, 0.0f, z - t->center.z };
    const float half[3] = { 0.5f * t->size.x, 0.5f * t->size.y, 0.5f * t->size.z };
    float a = -INFINITY, b = INFINITY;
    for (int k = 0; k < 3; k++) {
        const float at = Vector3DotProduct(from, t->axis[k]), slope = t->axis[k].y;
        if (fabsf(slope) < 1e-6f) {
            if (fabsf(at) > half[k]) return false;
            continue;
        }
        const float p = (-half[k] - at) / slope, q = (half[k] - at) / slope;
        a = fmaxf(a, fminf(p, q));
        b = fminf(b, fmaxf(p, q));
    }
    if (a > b) return false;
    *lo = a + t->center.y;
    *hi = b + t->center.y;
    return true;
}

// The first surface of a model or shape along a vertical ray from height `from`. False: missed
static bool MeshAt(MS_ObjRef o, float x, float z, float from, float dir, float *y)
{
    MS_Hit h;
    const Vector3 origin = { x, from, z }, d = { 0.0f, dir, 0.0f };
    if (!(o.kind == MS_OBJ_MODEL ? MS_RaycastModel(scene, o.index, origin, d, 0.0f, &h)
                                 : MS_RaycastShape(scene, o.index, origin, d, 0.0f, &h))) return false;
    *y = h.point.y;
    return true;
}

// Takes the support if it holds better: contact first, then being in something, then the smallest gap
static void Consider(Hold *h, MS_ObjRef by, float gap)
{
    if (fabsf(gap) <= CONTACT) gap = 0.0f;
    const bool none = h->below.kind == MS_OBJ_NONE;
    if (none || (h->gap != 0.0f && (gap == 0.0f || (gap < 0.0f && (h->gap > 0.0f || gap > h->gap)) || (gap > 0.0f && h->gap > gap)))) {
        h->below = by;
        h->gap = gap;
    }
}

static void HoldOf(void *ctx, int i)
{
    Hold *h = &((Hold *)ctx)[i];
    const MS_ObjRef self = h->self;
    const MS_TurnedBox own = SolidOf(self);
    const BoundingBox b = MS_ObjectBounds(scene, self);
    const bool plain = !IsMesh(self) && !IsTurned(self);
    h->below = h->beside = (MS_ObjRef){ MS_OBJ_NONE, -1 };
    h->gap = INFINITY;

    // Places of its underside, and its top there
    struct { float x, z, lo, hi; } at[SAMPLES * SAMPLES];
    int places = 0;
    for (int k = 0; k < SAMPLES * SAMPLES; k++) {
        const float u = 0.02f + 0.96f * (float)(k % SAMPLES) / (SAMPLES - 1), v = 0.02f + 0.96f * (float)(k / SAMPLES) / (SAMPLES - 1);
        const float x = Lerp(b.min.x, b.max.x, u), z = Lerp(b.min.z, b.max.z, v);
        float lo, hi;
        if (IsMesh(self) ? !MeshAt(self, x, z, b.min.y - 0.01f, 1.0f, &lo) || !MeshAt(self, x, z, b.max.y + 0.01f, -1.0f, &hi)
                         : !Column(&own, x, z, &lo, &hi)) continue;
        at[places].x = x;
        at[places].z = z;
        at[places].lo = lo;
        at[places++].hi = hi;
    }
    if (places == 0) {      // (a flat plane has no underside)
        at[0].x = 0.5f * (b.min.x + b.max.x);
        at[0].z = 0.5f * (b.min.z + b.max.z);
        at[0].lo = b.min.y;
        at[0].hi = b.max.y;
        places = 1;
    }

    for (int e = 0; e < scene->entityCount; e++) {
        const MS_ObjRef o = scene->entityObjects[e];
        if (EditKindNoSurface(o.kind) || o.kind == MS_OBJ_BARRIER || SameObject(o, self) || !MS_EntityPresent(scene, e)) continue;
        const BoundingBox s = MS_ObjectBounds(scene, o);
        if (s.min.x >= b.max.x || s.max.x <= b.min.x || s.min.z >= b.max.z || s.max.z <= b.min.z || s.min.y >= b.max.y) continue;
        if (plain && !IsMesh(o) && !IsTurned(o)) {      // two straight boxes: exact
            if (s.min.y < b.min.y - CONTACT) Consider(h, o, b.min.y - s.max.y);
            continue;
        }
        const MS_TurnedBox solid = SolidOf(o);
        for (int k = 0; k < places; k++) {
            float lo, hi;
            if (!IsMesh(o)) {
                if (Column(&solid, at[k].x, at[k].z, &lo, &hi) && lo < at[k].lo - CONTACT) Consider(h, o, at[k].lo - hi);
            } else if (MeshAt(o, at[k].x, at[k].z, at[k].lo + CONTACT, -1.0f, &hi)) Consider(h, o, at[k].lo - hi);
            else if (MeshAt(o, at[k].x, at[k].z, at[k].hi, -1.0f, &hi) && hi > at[k].lo) Consider(h, o, at[k].lo - hi);
        }
    }
    if (h->gap <= 0.0f) return;

    // Nothing holds it from below: what is at its sides or above
    int best = 0;
    for (int e = 0; e < scene->entityCount; e++) {
        const MS_ObjRef o = scene->entityObjects[e];
        if (EditKindNoSurface(o.kind) || o.kind == MS_OBJ_BARRIER || SameObject(o, self) || !MS_EntityPresent(scene, e)) continue;
        const BoundingBox s = MS_ObjectBounds(scene, o);
        if (s.min.x > b.max.x + CONTACT || s.max.x < b.min.x - CONTACT || s.min.z > b.max.z + CONTACT || s.max.z < b.min.z - CONTACT ||
            s.min.y > b.max.y + CONTACT || s.max.y < b.min.y - CONTACT) continue;
        const MS_TurnedBox solid = SolidOf(o);
        if (!Touches(&own, &solid, CONTACT)) continue;
        // What says most: another line's box or shape, then a model (only its bounds here), then its own line's
        const int worth = SameLine(o, self) ? 1 : o.kind == MS_OBJ_MODEL ? 2 : 3;
        if (worth > best) {
            best = worth;
            h->beside = o;
        }
        if (best == 3) break;
    }
}

// 0: held by nothing, 1: over a gap but touching something, 2: in something, 3: resting
static int HoldRank(const Hold *h)
{
    return h->gap > 0.0f ? h->beside.kind != MS_OBJ_NONE : h->gap < 0.0f ? 2 : 3;
}

static void PrintHold(const Hold *h, int all)
{
    Begin();
    if (all > 1) printf("%d of %d: ", h->count, all);
    if (h->gap == 0.0f) printf("rests on ");
    else if (h->gap < 0.0f) printf("stands %.3f m deep in ", (double)-h->gap);
    else if (h->below.kind == MS_OBJ_NONE) printf("nothing below");
    else printf("%.3f m above ", h->gap);
    if (h->below.kind != MS_OBJ_NONE) PrintLabel(h->below);
    if (h->gap > 0.0f && h->beside.kind != MS_OBJ_NONE) {
        if (SameLine(h->beside, h->self)) printf("; touches only objects of its own line");
        else {
            printf("; touches ");
            PrintLabel(h->beside);
            if (h->beside.kind == MS_OBJ_MODEL) printf(" (its bounds)");
        }
    } else if (h->gap > 0.0f) printf("; touches nothing: it floats");
    if (all > 1) {
        const MS_Ref *ref = MS_ObjectRef(scene, h->self);
        printf("; first: copy %d part %d at", ref->copy, ref->part);
        PrintBounds(MS_ObjectBounds(scene, h->self));
    }
    printf("\n");
}

static unsigned char AnswerUnder(const AskQuestion *q)
{
    int file, length;
    const char *text;
    if (FindLine(q, &file, &text, &length) != 0) return 1;
    Hold *holds = NULL;
    int count = 0, cap = 0, all = 0;
    bool ok = true, light = false, bank = false, probe = false;
    for (int e = 0; ok && e < scene->entityCount; e++) {
        const MS_ObjRef o = scene->entityObjects[e];
        const MS_Ref *ref = MS_ObjectRef(scene, o);
        if (!ref || ref->line != q->mapLine || ref->file != file || !MS_EntityPresent(scene, e)) continue;
        light = light || o.kind == MS_OBJ_LIGHT;
        bank = bank || o.kind == MS_OBJ_FOG_BANK;
        probe = probe || o.kind == MS_OBJ_PROBE;
        if (EditKindNoSurface(o.kind) || all++ >= UNDER_MOST) continue;
        Hold *h = MS_PUSH(holds, count, cap);
        ok = h != NULL;
        if (h) *h = (Hold){ .self = o, .count = 1 };
    }
    if (ok && count == 0) {
        Begin();
        printf(light ? "a light: nothing holds it\n" : bank ? "a fog bank: nothing holds it\n" : probe ? "a probe: nothing holds it\n" : "makes no object\n");
    } else if (ok) {
        WorkersRun(count, HoldOf, holds);
        // Alike ones in one row, what floats first
        int rows = 0;
        for (int i = 0; i < count; i++) {
            int k = 0;
            while (k < rows && !(HoldRank(&holds[k]) == HoldRank(&holds[i]) && SameLine(holds[k].below, holds[i].below) &&
                                 SameLine(holds[k].beside, holds[i].beside) &&
                                 (holds[k].gap == holds[i].gap || fabsf(holds[k].gap - holds[i].gap) < 0.0005f))) k++;
            if (k < rows) holds[k].count++;
            else holds[rows++] = holds[i];
        }
        int printed = 0, left = 0;
        for (int rank = 0; rank < 4; rank++)
            for (int k = 0; k < rows; k++) {
                if (HoldRank(&holds[k]) != rank) continue;
                if (printed++ < ROWS_MOST) PrintHold(&holds[k], count);
                else left += holds[k].count;
            }
        if (left > 0) {
            Begin();
            printf("... and %d more objects\n", left);
        }
        if (all > count) {
            Begin();
            printf("only the first %d of %d objects were looked at\n", count, all);
        }
    }
    free(holds);
    return ok ? 0 : NoMemory();
}

// #endregion

// #region fits

// The object a collider belongs to
static MS_ObjRef ColliderObject(int c)
{
    if (c < scene->boxCount) return (MS_ObjRef){ MS_OBJ_BOX, c };
    if (c >= scene->barrierColliderFirst) return (MS_ObjRef){ MS_OBJ_BARRIER, c - scene->barrierColliderFirst };
    if (c >= scene->shapeColliderFirst) return (MS_ObjRef){ MS_OBJ_SHAPE, c - scene->shapeColliderFirst };
    for (int i = 0; i < scene->modelCount; i++)
        if (c >= scene->models[i].colliderFirst && c < scene->models[i].colliderFirst + scene->models[i].colliderCount)
            return (MS_ObjRef){ MS_OBJ_MODEL, i };
    return (MS_ObjRef){ MS_OBJ_NONE, -1 };
}

static void AnswerFits(const AskQuestion *q)
{
    // The floor: the highest collider under the footprint that a step from y reaches
    BoundingBox probe = { { q->a.x - PLAYER_RADIUS, q->a.y - 1e5f, q->a.z - PLAYER_RADIUS },
                          { q->a.x + PLAYER_RADIUS, q->a.y + STEP_HEIGHT, q->a.z + PLAYER_RADIUS } };
    int floor = -1, wall = -1;
    bool walkable = true;
    for (int c; wall < 0 && probe.min.y < probe.max.y && (c = MS_FirstCollision(scene, probe)) >= 0;) {
        bool can;
        float top = MS_ColliderTop(scene, c, probe, &can);
        if (top > probe.max.y) wall = c;
        else if (top > probe.min.y) {
            probe.min.y = top;
            floor = c;
            walkable = can;
        } else break;       // (a slope that only touches the footprint)
    }
    Begin();
    if (wall >= 0) {
        printf("no: in the way is ");
        PrintLabel(ColliderObject(wall));
        printf(", up to y %.3f\n", MS_ColliderTop(scene, wall, probe, NULL));
        return;
    }
    if (floor < 0) {
        printf("no: there is no floor below\n");
        return;
    }
    // The headroom: the lowest underside above it
    const float ground = probe.min.y;
    probe.min.y = ground + 0.002f;
    probe.max.y = ground + 1e5f;
    int roof = -1;
    for (int c; (c = MS_FirstCollision(scene, probe)) >= 0;) {
        float under = MS_ColliderBottom(scene, c, probe);
        if (under >= probe.max.y) break;
        probe.max.y = under;
        roof = c;
        if (under <= probe.min.y) break;
    }
    const float room = probe.max.y - ground;
    const bool high = roof < 0 || room >= PLAYER_HEIGHT;
    printf("%s: floor at y %.3f", high && walkable ? "yes" : "no", ground);
    if (ground < q->a.y - STEP_HEIGHT) printf(" (%.3f m below the point)", q->a.y - ground);
    printf(", ");
    PrintLabel(ColliderObject(floor));
    if (!walkable) printf(", too steep to stand on");
    if (roof < 0) printf("; open above\n");
    else {
        printf("; headroom %.3f m%s under ", fmaxf(room, 0.0f), high ? "" : TextFormat(" (a player needs %.2f)", PLAYER_HEIGHT));
        PrintLabel(ColliderObject(roof));
        printf("\n");
    }
}

// #endregion

unsigned char AskRun(const AskList *list)
{
    unsigned char status = 0;
    for (int i = 0; i < list->count; i++) {
        const AskQuestion *q = &list->questions[i];
        printf("ask: line %d: %s\n", q->line, q->text);
        unsigned char one = 0;
        switch (q->kind) {
        case ASK_NEAR:
        case ASK_IN: one = AnswerObjects(q); break;
        case ASK_LINE: one = AnswerLine(q); break;
        case ASK_AROUND: AnswerAround(q); break;
        case ASK_RAY: AnswerRay(q); break;
        case ASK_UNDER: one = AnswerUnder(q); break;
        case ASK_FITS: AnswerFits(q); break;
        }
        if (one != 0) status = 1;
    }
    fflush(stdout);
    return status;
}
