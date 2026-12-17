// --runtime-paint-script: the commands of docs/painting.md 19.9 on a scene loaded with runtimePaint
// Reference: docs/code/runtimepaint.md
#include "runtimepaint.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { RTP_PAINT, RTP_STAMP, RTP_RAY, RTP_READ, RTP_CLEAR, RTP_FRAME, RTP_PRINT } RtpKind;

struct RtpCmd {
    RtpKind kind;
    int line;
    Vector3 at, dir;        // paint / stamp / read: point, normal; ray: origin, direction
    MS_PaintBrush brush;    // brush.stamp is set at run time from img
    Image img;              // stamp: the image (RGBA8); else zeroed
};

static const char *StatusName(MS_PaintStatus st)
{
    switch (st) {
    case MS_PAINT_OK: return "ok";
    case MS_PAINT_MISS: return "miss";
    case MS_PAINT_OFF: return "off";
    case MS_PAINT_NOT_PAINTABLE: return "not-paintable";
    case MS_PAINT_TOO_LARGE: return "too-large";
    case MS_PAINT_FULL: return "full";
    }
    return "?";
}

// #region Parsing

typedef struct {
    char *p;        // the rest of the line (tokens cut in place)
    const char *file;
    int line;
    bool bad;
} Cursor;

static const char *Tok(Cursor *c)
{
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') c->p++;
    if (!*c->p || *c->p == '#') return NULL;
    char *t = c->p;
    while (*c->p && *c->p != ' ' && *c->p != '\t' && *c->p != '\r' && *c->p != '\n') c->p++;
    if (*c->p) *c->p++ = 0;
    return t;
}

static void Fail(Cursor *c, const char *what, const char *got)
{
    if (!c->bad) fprintf(stderr, "%s:%d: %s%s%s\n", c->file, c->line, what, got ? ": " : "", got ? got : "");
    c->bad = true;
}

static float Num(Cursor *c, const char *name, float lo, float hi)
{
    const char *t = Tok(c);
    if (!t) { Fail(c, "missing value", name); return 0; }
    char *end;
    double v = strtod(t, &end);
    if (end == t || *end || !isfinite(v) || v < lo || v > hi) { Fail(c, "bad value for the field", name); return 0; }
    return (float)v;
}

static Vector3 Vec(Cursor *c, const char *name)
{
    float x = Num(c, name, -1e6f, 1e6f), y = Num(c, name, -1e6f, 1e6f), z = Num(c, name, -1e6f, 1e6f);
    return (Vector3){ x, y, z };
}

// <size>: metres, or texels with a trailing `t`
static void Size(Cursor *c, MS_PaintBrush *b)
{
    const char *t = Tok(c);
    if (!t) { Fail(c, "missing the size", NULL); return; }
    char *end;
    double v = strtod(t, &end);
    bool texels = end != t && (*end == 't' || *end == 'T') && end[1] == 0;
    if (end == t || (*end && !texels) || !isfinite(v) || v <= 0.0 || v > 10000.0) { Fail(c, "bad size (metres, or texels like 4t)", t); return; }
    b->size = (float)v;
    b->sizeInTexels = texels;
}

static Color Col(Cursor *c)
{
    float v[4];
    for (int i = 0; i < 4; i++) v[i] = Num(c, "color (r g b a, 0-255)", 0, 255);
    return (Color){ (unsigned char)(v[0] + 0.5f), (unsigned char)(v[1] + 0.5f), (unsigned char)(v[2] + 0.5f), (unsigned char)(v[3] + 0.5f) };
}

static void Blend(Cursor *c, MS_PaintBlend *out)
{
    const char *t = Tok(c);
    if (!t) { Fail(c, "missing the blend (over, replace, erase, multiply)", NULL); return; }
    if (strcmp(t, "over") == 0) *out = MS_PAINT_OVER;
    else if (strcmp(t, "replace") == 0) *out = MS_PAINT_REPLACE;
    else if (strcmp(t, "erase") == 0) *out = MS_PAINT_ERASE;
    else if (strcmp(t, "multiply") == 0) *out = MS_PAINT_MULTIPLY;
    else Fail(c, "unknown blend (over, replace, erase, multiply)", t);
}

static void ShapeOpt(Cursor *c, MS_PaintShape *out)
{
    const char *t = Tok(c);
    if (!t) return;
    if (strcmp(t, "disc") == 0) *out = MS_PAINT_DISC;
    else if (strcmp(t, "square") == 0) *out = MS_PAINT_SQUARE;
    else Fail(c, "unknown shape (disc, square)", t);
}

static void NoMore(Cursor *c)
{
    const char *t = Tok(c);
    if (t) Fail(c, "unexpected extra word", t);
}

// The stamp file: as given, else beside the script
static bool LoadStamp(const char *scriptPath, const char *name, Image *out)
{
    Image img = LoadImage(name);
    if (!img.data) {
        const char *slash = strrchr(scriptPath, '/');
        if (slash) {
            char path[MS_PATH_MAX];     // (stack scratch: formats one path)
            snprintf(path, sizeof(path), "%.*s/%s", (int)(slash - scriptPath), scriptPath, name);
            img = LoadImage(path);
        }
    }
    if (!img.data) return false;
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    *out = img;
    return true;
}

static void ParseLine(RtpScript *s, Cursor *c)
{
    const char *w = Tok(c);
    if (!w) return;
    RtpCmd cmd = { .line = c->line };
    if (strcmp(w, "clear") == 0) cmd.kind = RTP_CLEAR;
    else if (strcmp(w, "frame") == 0) cmd.kind = RTP_FRAME;
    else if (strcmp(w, "print") == 0) cmd.kind = RTP_PRINT;
    else if (strcmp(w, "read") == 0) {
        cmd.kind = RTP_READ;
        cmd.at = Vec(c, "point");
        cmd.dir = Vec(c, "normal");
    } else if (strcmp(w, "paint") == 0 || strcmp(w, "stamp") == 0 || strcmp(w, "ray") == 0) {
        cmd.kind = w[0] == 'p' ? RTP_PAINT : w[0] == 's' ? RTP_STAMP : RTP_RAY;
        if (cmd.kind == RTP_STAMP) {
            const char *png = Tok(c);
            if (!png) Fail(c, "missing the image file", NULL);
            else if (!LoadStamp(s->path, png, &cmd.img)) Fail(c, "cannot read the image", png);
        }
        cmd.at = Vec(c, cmd.kind == RTP_RAY ? "origin" : "point");
        cmd.dir = Vec(c, cmd.kind == RTP_RAY ? "direction" : "normal");
        if (!c->bad && cmd.kind == RTP_RAY && Vector3Length(cmd.dir) < 1e-6f) Fail(c, "the ray's direction is zero", NULL);
        else if (!c->bad && cmd.kind != RTP_RAY && Vector3Length(cmd.dir) < 1e-6f) Fail(c, "the normal is zero", NULL);
        Size(c, &cmd.brush);
        cmd.brush.rotation = Num(c, "rotation (degrees)", -36000, 36000);
        cmd.brush.color = Col(c);
        Blend(c, &cmd.brush.blend);
        if (cmd.kind != RTP_STAMP) ShapeOpt(c, &cmd.brush.shape);
    } else {
        Fail(c, "unknown command (paint, stamp, ray, read, clear, frame, print)", w);
    }
    if (!c->bad) NoMore(c);
    if (c->bad) {
        if (cmd.img.data) UnloadImage(cmd.img);
        return;
    }
    RtpCmd *slot = MS_PUSH(s->cmds, s->count, s->cap);
    if (!slot) { Fail(c, "out of memory", NULL); if (cmd.img.data) UnloadImage(cmd.img); return; }
    *slot = cmd;
}

// One line of the file into the heap string *line (*cap its room); false at the end of the file
static bool ReadLine(FILE *f, char **line, int *cap)
{
    int len = 0;
    for (;;) {
        if (!MS_RESERVE(*line, *cap, len + 256)) return false;
        if (!fgets(*line + len, *cap - len, f)) { (*line)[len] = 0; return len > 0; }
        len += (int)strlen(*line + len);
        if (len > 0 && (*line)[len - 1] == '\n') return true;
    }
}

bool RtpLoad(RtpScript *s, const char *path)
{
    *s = (RtpScript){ 0 };
    s->path = MS_StrDup(path);
    FILE *f = fopen(path, "r");
    if (!f || !s->path) {
        fprintf(stderr, "monolith: cannot read the runtime paint script %s\n", path);
        if (f) fclose(f);
        RtpFree(s);
        return false;
    }
    char *line = NULL;
    int cap = 0;
    int n = 0;
    bool ok = true;
    while (ok && ReadLine(f, &line, &cap)) {
        Cursor c = { .p = line, .file = path, .line = ++n };
        ParseLine(s, &c);
        ok = !c.bad;
    }
    free(line);
    fclose(f);
    if (!ok) RtpFree(s);
    return ok;
}

void RtpFree(RtpScript *s)
{
    for (int i = 0; i < s->count; i++)
        if (s->cmds[i].img.data) UnloadImage(s->cmds[i].img);
    free(s->cmds);
    free(s->path);
    *s = (RtpScript){ 0 };
}

// #endregion

// #region Running

static unsigned long long Fnv64(const unsigned char *p, size_t n)
{
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}

int RtpPrint(const MS_Scene *scene)
{
    MS_PaintRuntimeStats st;
    if (!MS_GetPaintRuntimeStats(scene, &st)) {
        printf("runtime-paint: off (the scene was loaded without runtime paint)\n");
        return 0;
    }
    printf("runtime-paint: stats keys %d materials %d refused %d regions %d atlases %d created %d growths %d bytesAdded %lld paints %d "
           "lastCommit rects %d texels %lld\n", st.keys, st.paintableMaterials, st.refusedMaterials, st.regions, st.atlases,
           st.atlasesCreated, st.growths, st.bytesAdded, st.paints, st.lastCommitRects, st.lastCommitTexels);
    for (int i = 0; i < st.atlases; i++) {
        MS_PaintRuntimeAtlas a;
        if (!MS_GetPaintRuntimeAtlas(scene, i, &a)) continue;
        const char *name = a.material >= 0 && a.material < scene->materialCount ? scene->materials[a.material].name : NULL;
        if (a.material >= 0) printf("runtime-paint: atlas %d material %d \"%s\"", i, a.material, name ? name : "?");
        else printf("runtime-paint: atlas %d file %d slot %d", i, a.file, a.slot);
        printf(" %dx%d created %s regions %d hash %016llx\n", a.width, a.height, a.created ? "yes" : "no", a.regions,
               a.pixels ? Fnv64(a.pixels, (size_t)a.width * (size_t)a.height * 4) : 0ULL);
    }
    return st.keys;
}

int RtpRun(const RtpScript *s, MS_Scene *scene)
{
    MS_PaintRuntimeStats st;
    int off = !MS_GetPaintRuntimeStats(scene, &st);
    for (int i = 0; i < s->count; i++) {
        RtpCmd cmd = s->cmds[i];
        if (cmd.img.data) cmd.brush.stamp = &s->cmds[i].img;
        switch (cmd.kind) {
        case RTP_PAINT:
        case RTP_STAMP: {
            MS_PaintStatus r = MS_PaintAt(scene, cmd.at, Vector3Normalize(cmd.dir), &cmd.brush);
            printf("runtime-paint: %d: %s\n", cmd.line, StatusName(r));
        } break;
        case RTP_RAY: {
            MS_SurfaceHit hit;
            MS_PaintStatus r = MS_PAINT_MISS;
            if (MS_RaycastSurface(scene, cmd.at, Vector3Normalize(cmd.dir), 100000.0f, &hit)) r = MS_PaintHit(scene, &hit, &cmd.brush);
            if (off && r == MS_PAINT_MISS) r = MS_PAINT_OFF;
            printf("runtime-paint: %d: %s\n", cmd.line, StatusName(r));
        } break;
        case RTP_READ: {
            MS_SurfaceHit hit;
            Vector3 n = Vector3Normalize(cmd.dir);
            Color col = { 0 };
            MS_PaintStatus r = MS_PAINT_MISS;
            if (MS_RaycastSurface(scene, Vector3Add(cmd.at, Vector3Scale(n, 0.05f)), Vector3Negate(n), 0.1f, &hit))
                r = MS_PaintRead(scene, &hit, &col);
            if (off && r == MS_PAINT_MISS) r = MS_PAINT_OFF;
            if (r == MS_PAINT_OK) printf("runtime-paint: %d: ok %d %d %d %d\n", cmd.line, col.r, col.g, col.b, col.a);
            else printf("runtime-paint: %d: %s\n", cmd.line, StatusName(r));
        } break;
        case RTP_CLEAR:
            MS_PaintClearRuntime(scene);
            printf("runtime-paint: %d: clear\n", cmd.line);
            break;
        case RTP_FRAME:
            MS_PaintCommit(scene);
            printf("runtime-paint: %d: frame\n", cmd.line);
            break;
        case RTP_PRINT:
            printf("runtime-paint: %d: print\n", cmd.line);
            RtpPrint(scene);
            break;
        }
    }
    fflush(stdout);
    return off;
}

// #endregion
