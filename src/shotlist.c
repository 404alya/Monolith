// The camera list of --shot-list and the flags with the same words: one camera per line, checked as a
// whole before the map loads.
// Reference: docs/code/shotlist.md

#include "shotlist.h"
#include "monolith_scene.h"
#include "words.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NAME_MOST   100         // letters of a name (it becomes part of a file name)

// The rest of the line: nothing, or <w>x<h>. 0: read; 1: something else
static unsigned char EndWithSize(Words *w, ShotCamera *c)
{
    const char *word = WordsNext(w);
    if (!word) return 0;
    long side[2] = { 0 };
    const char *at = word;
    for (int k = 0; k < 2; k++) {
        char *end;
        // (a digit first: strtol would take a sign or blanks)
        bool digit = *at >= '0' && *at <= '9';
        side[k] = digit ? strtol(at, &end, 10) : 0;
        if (!digit || *end != (k == 0 ? 'x' : '\0')) return WordsBad(w, "'%s' is not a size: <w>x<h>, such as 1600x900", word);
        at = end + 1;
    }
    for (int k = 0; k < 2; k++)
        if (side[k] < SHOT_SIZE_MIN || side[k] > SHOT_SIZE_MAX)
            return WordsBad(w, "size %s: a side has %d to %d pixels", word, SHOT_SIZE_MIN, SHOT_SIZE_MAX);
    c->width = (int)side[0];
    c->height = (int)side[1];
    const char *more = WordsNext(w);
    return more ? WordsBad(w, "'%s' after the size: one camera per line", more) : 0;
}

// Whether `name` ends in a word an option of this run puts behind a picture's name
static bool EndsInTaken(const char *name, ShotNames taken)
{
    const struct { bool on; const char *word; } ENDS[] = {
        { taken.ids, "ids" }, { taken.sheet, "sheet" }, { taken.diff, "before" }, { taken.diff, "after" }, { taken.diff, "diff" },
    };
    size_t n = strlen(name);
    for (size_t k = 0; k < sizeof(ENDS) / sizeof(ENDS[0]); k++) {
        size_t e = strlen(ENDS[k].word);
        if (ENDS[k].on && n >= e && strcmp(name + n - e, ENDS[k].word) == 0 && (n == e || name[n - e - 1] == '-')) return true;
    }
    return false;
}

// Whether `name` is a picture of the orbit `o`: <its name>-<1 .. sides>
static bool IsSideOf(const char *name, const ShotCamera *o)
{
    size_t n = strlen(o->name);
    if (o->kind != SHOT_ORBIT || strncmp(name, o->name, n) != 0 || name[n] != '-') return false;
    const char *digits = name + n + 1;
    if (*digits < '1' || *digits > '9' || digits[strspn(digits, "0123456789")] || strlen(digits) > 4) return false;
    return atoi(digits) <= o->sides;
}

// Whether `name` can name a picture of this list. 0: yes; 1: no
static unsigned char CheckName(const ShotList *l, const Words *w, const char *name, ShotNames taken)
{
    static const char DIGITS[] = "0123456789";
    static const char ALLOWED[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
    if (name[strspn(name, ALLOWED)]) return WordsBad(w, "name '%s': only letters, digits, _ and -", name);
    if (strlen(name) > NAME_MOST) return WordsBad(w, "the name is longer than %d letters", NAME_MOST);
    if (taken.views && !name[strspn(name, DIGITS)]) return WordsBad(w, "name '%s': --shot-views names its pictures with numbers", name);
    if (EndsInTaken(name, taken))
        return WordsBad(w, "name '%s': --shot-ids, --sheet and --shot-diff put -ids, -sheet, -before, -after and -diff behind a name", name);
    for (int i = 0; i < l->count; i++)
        if (strcmp(l->cameras[i].name, name) == 0 || IsSideOf(name, &l->cameras[i]))
            return WordsBad(w, "name '%s' is taken by line %d", name, l->cameras[i].line);
    return 0;
}

// [area <4 numbers>]. 0: read, or not there; 1: wrong
static unsigned char ReadArea(Words *w, ShotCamera *c, const char *const *what)
{
    if (!WordsTake(w, "area")) return 0;
    if (WordsFloats(w, what, 4, c->area) != 0) return 1;
    for (int k = 0; k < 2; k++) {
        float lo = fminf(c->area[k], c->area[k + 2]), hi = fmaxf(c->area[k], c->area[k + 2]);
        if (hi - lo < 0.01f) return WordsBad(w, "the area is empty");
        c->area[k] = lo;
        c->area[k + 2] = hi;
    }
    c->hasArea = true;
    return 0;
}

// [old:][<file>:]<line> [copy <c>]. 0: read; 1: wrong
static unsigned char ReadMapLine(Words *w, ShotCamera *c)
{
    char *word = WordsNext(w);
    if (!word) return WordsBad(w, "the map line is missing: %s", w->form);
    if (strncmp(word, "old:", 4) == 0) {
        c->old = true;
        word += 4;
    }
    if (WordsMapLine(w, word, &c->mapFile, &c->mapLine) != 0) return 1;
    c->copy = -1;
    return WordsTake(w, "copy") ? WordsWhole(w, "copy", WordsNext(w), 0, INT_MAX, &c->copy) : 0;
}

// What stands behind the name: the kind's word (a flag: without its dashes), its numbers, the size.
// 0: read; 1: wrong
static unsigned char ReadCamera(Words *w, ShotCamera *c)
{
    static const char *const PLACE[] = { "x", "y", "z" };
    if (WordsTake(w, "look-at")) {
        c->kind = SHOT_LOOK_AT;
        w->form = "look-at <x> <y> <z> [<w>x<h>]";
        float at[3];                    // (an array: a Vector3's fields are not one)
        if (WordsFloats(w, PLACE, 3, at) != 0) return 1;
        c->point = (Vector3){ at[0], at[1], at[2] };
    } else if (WordsTake(w, "look-at-line")) {
        c->kind = SHOT_LOOK_AT_LINE;
        w->form = "look-at-line [old:][<file>:]<line> [copy <c>] [<w>x<h>]";
        if (ReadMapLine(w, c) != 0) return 1;
    } else if (WordsTake(w, "orbit")) {
        c->kind = SHOT_ORBIT;
        w->form = "orbit <x> <y> <z> <distance> <n> [<w>x<h>]";
        double distance;
        float at[3];
        if (WordsFloats(w, PLACE, 3, at) != 0 || WordsNumber(w, "distance", &distance) != 0) return 1;
        c->point = (Vector3){ at[0], at[1], at[2] };
        if (distance < 0.2) return WordsBad(w, "distance: at least 0.2 m");
        c->distance = (float)distance;
        if (WordsWhole(w, "n", WordsNext(w), 1, SHOT_ORBIT_MOST, &c->sides) != 0) return 1;
    } else if (WordsTake(w, "plan")) {
        static const char *const AREA[] = { "x0", "z0", "x1", "z1" };
        c->kind = SHOT_PLAN;
        c->axis = 'y';
        w->form = "plan <y> [area <x0> <z0> <x1> <z1>] [<w>x<h>]";
        if (WordsFloats(w, &PLACE[1], 1, &c->at) != 0 || ReadArea(w, c, AREA) != 0) return 1;
    } else if (WordsTake(w, "section")) {
        static const char *const AREA[] = { "a0", "y0", "a1", "y1" };
        static const char *const AT[] = { "where it cuts" };
        c->kind = SHOT_SECTION;
        w->form = "section x|z <at> [area <a0> <y0> <a1> <y1>] [<w>x<h>]";
        const char *axis = WordsNext(w);
        if (!axis || (strcmp(axis, "x") != 0 && strcmp(axis, "z") != 0))
            return WordsBad(w, "x or z is %s%s%s: %s", axis ? "not '" : "missing", axis ? axis : "", axis ? "'" : "", w->form);
        c->axis = axis[0];
        if (WordsFloats(w, AT, 1, &c->at) != 0 || ReadArea(w, c, AREA) != 0) return 1;
    } else {
        static const char *const WHAT[] = { "eye x", "eye y", "eye z", "yaw", "pitch" };
        w->form = "<name> <ex> <ey> <ez> <yaw> <pitch> [<w>x<h>]";
        double v[5];
        for (int k = 0; k < 5; k++)
            if (WordsNumber(w, WHAT[k], &v[k]) != 0) return 1;
        c->point = (Vector3){ (float)v[0], (float)v[1], (float)v[2] };
        // (the same arithmetic as --look, so the same digits give the same camera)
        c->yaw = (float)(v[3] * DEG2RAD);
        c->pitch = (float)(v[4] * DEG2RAD);
    }
    return EndWithSize(w, c);
}

static void FreeCamera(ShotCamera *c)
{
    free(c->name);
    free(c->mapFile);
}

// One camera into the list. 0: added; 1: wrong
static unsigned char AddCamera(ShotList *l, Words *w, const char *name)
{
    ShotCamera c = { .line = w->line };
    unsigned char status = ReadCamera(w, &c);
    if (status == 0) {
        c.name = MS_StrDup(name);
        ShotCamera *slot = c.name ? MS_PUSH(l->cameras, l->count, l->cap) : NULL;
        if (slot) *slot = c;
        else status = WordsBad(w, "out of memory");
    }
    if (status != 0) FreeCamera(&c);
    return status;
}

// One line without its comment. 0: read, or blank; 1: wrong
static unsigned char ReadLine(ShotList *l, Words *w, ShotNames taken)
{
    const char *name = WordsNext(w);
    if (!name) return 0;
    if (CheckName(l, w, name, taken) != 0 || AddCamera(l, w, name) != 0) return 1;
    // An orbit's pictures against the names before it
    const ShotCamera *c = &l->cameras[l->count - 1];
    for (int i = 0; i < l->count - 1; i++)
        if (IsSideOf(l->cameras[i].name, c)) return WordsBad(w, "name '%s' is a side of this orbit, taken by line %d", l->cameras[i].name, l->cameras[i].line);
    return 0;
}

unsigned char ShotListLoad(ShotList *list, const char *path, ShotNames taken)
{
    list->path = MS_StrDup(path);
    char *text = FileExists(path) ? LoadFileText(path) : NULL;
    if (!list->path || !text) {
        MS_SetError("%s: cannot read the camera list", path);
        UnloadFileText(text);
        return 1;
    }

    unsigned char status = 0;
    char *next = text;
    for (int line = 1; status == 0 && next; line++) {
        char *at = next;
        next = strchr(at, '\n');
        if (next) *next++ = '\0';
        at[strcspn(at, "#")] = '\0';
        status = ReadLine(list, &(Words){ .file = path, .line = line, .form = "<name> <camera>", .rest = at }, taken);
    }
    UnloadFileText(text);
    if (status == 0 && list->count == 0) {
        MS_SetError("%s: no camera in the list", path);
        status = 1;
    }
    return status;
}

unsigned char ShotListFlag(ShotList *list, int argc, char **argv, int *used)
{
    const char *flag = argv[0];
    int words = 1;
    size_t length = strlen(flag) + 1;
    for (; words < argc && strncmp(argv[words], "--", 2) != 0; words++) length += strlen(argv[words]) + 1;
    *used = words - 1;

    // The flag and its words as a list line without a name
    char *text = malloc(length);
    if (!list->path) list->path = MS_StrDup(flag);
    if (!text || !list->path) {
        free(text);
        MS_SetError("monolith: %s: out of memory", flag);
        return 1;
    }
    char *end = text;
    for (int k = 0; k < words; k++) {
        const char *word = k == 0 ? flag + 2 : argv[k];
        size_t n = strlen(word);
        memcpy(end, word, n);
        end += n;
        *end++ = ' ';
    }
    end[-1] = '\0';
    unsigned char status = AddCamera(list, &(Words){ .file = flag, .form = "", .rest = text }, "");
    free(text);
    return status;
}

void ShotListFree(ShotList *list)
{
    for (int i = 0; i < list->count; i++) FreeCamera(&list->cameras[i]);
    free(list->cameras);
    free(list->path);
    *list = (ShotList){ 0 };
}
