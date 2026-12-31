// See monolith_occlusion.h.
//
// "Nearness" is what the buffer holds: 1 / depth for a perspective view, far - depth for an orthographic one.
// Both are linear over the picture for a plane, so the least and the greatest value within a pixel are at its
// corners. A pixel's value is the farthest point (the least nearness) of the nearest box that covers all of it;
// 0 or less: nothing.
#include "monolith_occlusion.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// An outline is this uncertain (pixels of the buffer): the graphics card rounds a box's corners on its own
#define OUTLINE_SLACK   0.05
// A cover is nearer by at least this (metres), and by these steps of a 24-bit depth buffer
#define DEPTH_SLACK     0.002
#define DEPTH_STEPS     8.0
#define OUTLINE_MAX     24          // corners of a box cut by the near plane: at most 8 + 12

typedef struct { double x, y; } Point;
typedef struct { double x, y, c; } Plane;       // nearness = x * px + y * py + c

static double Dot(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static double Least(double a, double b) { return a < b ? a : b; }
static double Most(double a, double b) { return a > b ? a : b; }

// v rounded down / up into 0 .. n (also when it is huge)
static int FloorTo(double v, int n) { return v <= 0.0 ? 0 : v >= n ? n : (int)v; }
static int CeilTo(double v, int n) { return v <= 0.0 ? 0 : v >= n ? n : (int)ceil(v); }

static int TilesOf(int pixels) { return (pixels + MO_TILE - 1) / MO_TILE; }

bool MO_Begin(MO_Buffer *b, int width, int height, const MO_View *view)
{
    if (b->width != width || b->height != height || !b->value) {
        MO_Free(b);
        b->value = malloc(sizeof(float) * (size_t)width * (size_t)height);
        b->tile = malloc(sizeof(float) * (size_t)TilesOf(width) * (size_t)TilesOf(height));
        b->left = malloc(sizeof(double) * ((size_t)height + 1));
        b->right = malloc(sizeof(double) * ((size_t)height + 1));
        if (!b->value || !b->tile || !b->left || !b->right) {
            MO_Free(b);
            return false;
        }
        b->width = width;
        b->height = height;
    }
    memset(b->value, 0, sizeof(float) * (size_t)width * (size_t)height);
    b->view = *view;
    b->finished = false;
    double steps = DEPTH_STEPS / 16777216.0;
    b->slack = view->orthographic ? steps * (view->farPlane - view->nearPlane) + DEPTH_SLACK
                                  : steps * (view->farPlane - view->nearPlane) / (view->farPlane * view->nearPlane);
    return true;
}

void MO_Free(MO_Buffer *b)
{
    free(b->value);
    free(b->tile);
    free(b->left);
    free(b->right);
    *b = (MO_Buffer){ 0 };
}

static double Turn(Point a, Point b, Point c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }

// The outline (convex, in pixels) of the part of a box in front of the near plane; its corner count, 0 when
// there is none. *nearest: the least depth of the whole box
static int Outline(const MO_Buffer *b, const double lo[3], const double hi[3], Point *out, double *nearest)
{
    const MO_View *v = &b->view;
    double c[8][3];                 // the corners: right, up, forward
    Point pt[OUTLINE_MAX];
    int n = 0;
    *nearest = INFINITY;
    for (int k = 0; k < 8; k++) {
        double q[3] = { (k & 1 ? hi : lo)[0] - v->eye[0], (k & 2 ? hi : lo)[1] - v->eye[1], (k & 4 ? hi : lo)[2] - v->eye[2] };
        c[k][0] = Dot(q, v->right);
        c[k][1] = Dot(q, v->up);
        c[k][2] = Dot(q, v->forward);
        *nearest = Least(*nearest, c[k][2]);
    }
    for (int k = 0; k < 8; k++) {
        double at[4][3];
        int count = 0;
        if (c[k][2] >= v->nearPlane) memcpy(at[count++], c[k], sizeof(at[0]));
        // Where the edges from this corner cross the near plane
        for (int axis = 1; axis < 8; axis <<= 1) {
            if (k & axis) continue;
            const double *p = c[k], *q = c[k | axis];
            if ((p[2] >= v->nearPlane) == (q[2] >= v->nearPlane)) continue;
            double t = (v->nearPlane - p[2]) / (q[2] - p[2]);
            at[count][0] = p[0] + t * (q[0] - p[0]);
            at[count][1] = p[1] + t * (q[1] - p[1]);
            at[count++][2] = v->nearPlane;
        }
        for (int i = 0; i < count; i++) {
            double w = v->orthographic ? 1.0 : at[i][2];
            pt[n++] = (Point){ (at[i][0] / (w * v->halfWidth) + 1.0) * 0.5 * b->width,
                               (at[i][1] / (w * v->halfHeight) + 1.0) * 0.5 * b->height };
        }
    }
    if (n < 3) return 0;
    // Their convex hull (monotone chain)
    for (int i = 1; i < n; i++) {
        Point q = pt[i];
        int k = i;
        for (; k > 0 && (pt[k - 1].x > q.x || (pt[k - 1].x == q.x && pt[k - 1].y > q.y)); k--) pt[k] = pt[k - 1];
        pt[k] = q;
    }
    int m = 0;
    for (int i = 0; i < n; i++) {
        while (m >= 2 && Turn(out[m - 2], out[m - 1], pt[i]) <= 0.0) m--;
        out[m++] = pt[i];
    }
    for (int i = n - 2, from = m + 1; i >= 0; i--) {
        while (m >= from && Turn(out[m - 2], out[m - 1], pt[i]) <= 0.0) m--;
        out[m++] = pt[i];
    }
    return m > 3 ? m - 1 : 0;
}

// The planes of a box's faces turned to the camera, by nearness. A ray into the box enters it at the farthest
// of them, so at the least nearness
static int FrontPlanes(const MO_Buffer *b, const double lo[3], const double hi[3], Plane out[3])
{
    const MO_View *v = &b->view;
    int n = 0;
    for (int a = 0; a < 3; a++) {
        double x = 2.0 / b->width * v->halfWidth * v->right[a], y = 2.0 / b->height * v->halfHeight * v->up[a];
        double corner = -v->halfWidth * v->right[a] - v->halfHeight * v->up[a];
        if (v->orthographic) {
            double f = v->forward[a];
            if (f == 0.0) continue;
            double plane = f > 0.0 ? lo[a] : hi[a];
            out[n++] = (Plane){ x / f, y / f, v->farPlane - (plane - v->eye[a] - corner) / f };
        } else {
            double s = v->eye[a] < lo[a] ? lo[a] - v->eye[a] : v->eye[a] > hi[a] ? hi[a] - v->eye[a] : 0.0;
            if (s == 0.0) continue;
            out[n++] = (Plane){ x / s, y / s, (v->forward[a] + corner) / s };
        }
    }
    return n;
}

// Where the outline is at the edges y0 .. y1 of the pixel rows: b->left, b->right (left > right: not there)
static void OutlineRows(const MO_Buffer *b, const Point *p, int n, int y0, int y1)
{
    for (int y = y0; y <= y1; y++) {
        b->left[y] = INFINITY;
        b->right[y] = -INFINITY;
    }
    for (int i = 0; i < n; i++) {
        Point s = p[i], e = p[(i + 1) % n];
        if (s.y > e.y) { Point t = s; s = e; e = t; }
        if (e.y < y0 || s.y > y1) continue;
        int from = s.y <= y0 ? y0 : CeilTo(s.y, y1), to = FloorTo(e.y, y1);
        double slope = e.y > s.y ? (e.x - s.x) / (e.y - s.y) : 0.0;
        for (int y = from; y <= to; y++) {
            if (y < s.y || y > e.y) continue;
            double x = s.x + slope * (y - s.y), other = e.y > s.y ? x : e.x;
            b->left[y] = Least(b->left[y], Least(x, other));
            b->right[y] = Most(b->right[y], Most(x, other));
        }
    }
}

// The nearness of one plane over a row's pixels x0 .. x1 as first + step * (x - x0), all of it lower (sign -1) or
// higher (+1) by more than the floats round: the rows below run in float
static void RowPlane(const Plane *f, double y, int x0, int x1, double sign, float *first, float *step)
{
    double corner = (f->x < 0.0) == (sign < 0.0) ? 1.0 : 0.0;
    double from = f->c + f->x * (x0 + corner) + f->y * y, to = from + f->x * (x1 - x0);
    *first = (float)(from + sign * 5e-7 * Most(fabs(from), fabs(to)));
    *step = (float)f->x;
}

// Covers the pixels that lie wholly in the outline of a box (or of one side of it: flat)
static bool Cover(MO_Buffer *b, const double lo[3], const double hi[3])
{
    Point p[OUTLINE_MAX];
    double nearest;
    int n = Outline(b, lo, hi, p, &nearest);
    if (n == 0) return false;
    double bottom = INFINITY, top = -INFINITY;
    for (int i = 0; i < n; i++) {
        bottom = Least(bottom, p[i].y);
        top = Most(top, p[i].y);
    }
    int y0 = CeilTo(bottom + OUTLINE_SLACK, b->height), y1 = FloorTo(top - OUTLINE_SLACK, b->height);
    if (y1 <= y0) return false;
    Plane f[3];
    int planes = FrontPlanes(b, lo, hi, f);
    OutlineRows(b, p, n, y0, y1);
    bool any = false;
    for (int y = y0; y < y1; y++) {
        // (convex: the four corners of a pixel are inside, so all of it is)
        double left = Most(b->left[y], b->left[y + 1]) + OUTLINE_SLACK;
        double right = Least(b->right[y], b->right[y + 1]) - OUTLINE_SLACK;
        if (!(left < right)) continue;
        int x0 = CeilTo(left, b->width), x1 = FloorTo(right, b->width);
        if (x0 >= x1) continue;
        float at[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, step[3] = { 0 };       // (each pixel's least value)
        for (int k = 0; k < planes; k++) RowPlane(&f[k], f[k].y < 0.0 ? y + 1 : y, x0, x1, -1.0, &at[k], &step[k]);
        float *row = b->value + (size_t)y * (size_t)b->width + x0;
        for (int x = 0; x < x1 - x0; x++) {
            float v0 = at[0] + step[0] * (float)x, v1 = at[1] + step[1] * (float)x, v2 = at[2] + step[2] * (float)x;
            float near = v0 < v1 ? v0 : v1;
            near = near < v2 ? near : v2;
            row[x] = near > row[x] ? near : row[x];
        }
        any = true;
    }
    return any;
}

bool MO_AddBox(MO_Buffer *b, const float min[3], const float max[3], unsigned faces)
{
    const MO_View *v = &b->view;
    double lo[3] = { min[0], min[1], min[2] }, hi[3] = { max[0], max[1], max[2] };
    b->finished = false;
    // Where the near plane cuts a box within the picture, one looks into it through the cut and sees what is
    // behind. All of that part of the plane is within `reach` of the eye. A long wall beside the camera reaches
    // through the near plane too, but outside the picture: it can stay
    if (v->orthographic) {
        double nearest = -Dot(v->eye, v->forward);
        for (int a = 0; a < 3; a++) nearest += Least(lo[a] * v->forward[a], hi[a] * v->forward[a]);
        if (nearest <= v->nearPlane) return false;
    } else {
        double reach = 1.01 * v->nearPlane * sqrt(1.0 + v->halfWidth * v->halfWidth + v->halfHeight * v->halfHeight), d2 = 0.0;
        for (int a = 0; a < 3; a++) {
            double off = Most(0.0, Most(lo[a] - v->eye[a], v->eye[a] - hi[a]));
            d2 += off * off;
        }
        if (d2 <= reach * reach) return false;
    }

    unsigned front = 0;             // the sides turned to the camera
    for (int a = 0; a < 3; a++) {
        double to = v->orthographic ? v->forward[a] : v->eye[a] < lo[a] ? 1.0 : v->eye[a] > hi[a] ? -1.0 : 0.0;
        if (to != 0.0) front |= 1u << (2 * a + (to > 0.0));
    }
    if ((front & ~faces) == 0) return Cover(b, lo, hi);
    bool any = false;
    for (int k = 0; k < 6; k++) {
        if (!(front & faces & 1u << k)) continue;
        double flat[2][3];
        memcpy(flat[0], lo, sizeof(lo));
        memcpy(flat[1], hi, sizeof(hi));
        flat[0][k / 2] = flat[1][k / 2] = k & 1 ? lo[k / 2] : hi[k / 2];
        any |= Cover(b, flat[0], flat[1]);
    }
    return any;
}

void MO_Finish(MO_Buffer *b)
{
    int across = TilesOf(b->width);
    for (int i = 0; i < across * TilesOf(b->height); i++) b->tile[i] = FLT_MAX;
    for (int y = 0; y < b->height; y++) {
        const float *row = b->value + (size_t)y * (size_t)b->width;
        float *tile = b->tile + (size_t)(y / MO_TILE) * (size_t)across;
        for (int x = 0; x < b->width; x++) tile[x / MO_TILE] = row[x] < tile[x / MO_TILE] ? row[x] : tile[x / MO_TILE];
    }
    b->finished = true;
}

// What a cover has to be nearer than, for a point this near
static inline float Need(float near, float slack, float bend) { return (near + slack + bend * near * near) * 1.000001f; }

typedef struct { int x0, y0, x1, y1; } PixelRect;         // [x0, x1) x [y0, y1)

// The quick answer for bounds in front of the near plane: 1 when the rectangle around them is covered nearer than
// their nearest corner, -1 when they are out of the picture or a point of them is seen, 0 when it takes a closer look
// at the pixels `open`, all that may not be covered
static int TilesHide(const MO_Buffer *b, const double lo[3], const double hi[3], double *nearest, PixelRect *open)
{
    const MO_View *v = &b->view;
    double at[3], x0 = INFINITY, x1 = -INFINITY, y0 = INFINITY, y1 = -INFINITY;
    double edge[3][3];              // the box's edges from the corner `at`: right, up, forward
    const double *axis[3] = { v->right, v->up, v->forward };
    double q[3] = { lo[0] - v->eye[0], lo[1] - v->eye[1], lo[2] - v->eye[2] };
    for (int k = 0; k < 3; k++) {
        at[k] = Dot(q, axis[k]);
        for (int a = 0; a < 3; a++) edge[a][k] = (hi[a] - lo[a]) * axis[k][a];
    }
    *nearest = at[2] + Least(edge[0][2], 0.0) + Least(edge[1][2], 0.0) + Least(edge[2][2], 0.0);
    if (*nearest <= v->nearPlane) return -1;
    double corner[8][3];
    for (int k = 0; k < 8; k++) {
        double *c = corner[k];
        for (int i = 0; i < 3; i++) c[i] = at[i] + (k & 1 ? edge[0][i] : 0.0) + (k & 2 ? edge[1][i] : 0.0) + (k & 4 ? edge[2][i] : 0.0);
        double w = v->orthographic ? 1.0 : 1.0 / c[2], x = c[0] * w, y = c[1] * w;
        x0 = Least(x0, x);
        x1 = Most(x1, x);
        y0 = Least(y0, y);
        y1 = Most(y1, y);
    }
    int px0 = FloorTo((x0 / v->halfWidth + 1.0) * 0.5 * b->width - OUTLINE_SLACK, b->width);
    int px1 = CeilTo((x1 / v->halfWidth + 1.0) * 0.5 * b->width + OUTLINE_SLACK, b->width);
    int py0 = FloorTo((y0 / v->halfHeight + 1.0) * 0.5 * b->height - OUTLINE_SLACK, b->height);
    int py1 = CeilTo((y1 / v->halfHeight + 1.0) * 0.5 * b->height + OUTLINE_SLACK, b->height);
    if (px0 >= px1 || py0 >= py1) return -1;
    *open = (PixelRect){ px0, py0, px1, py1 };
    if (!b->finished) return 0;
    float limit = (float)((v->orthographic ? v->farPlane - *nearest : 1.0 / *nearest) * (1.0 + 1e-6));
    float need = Need(limit, (float)b->slack, v->orthographic ? 0.0f : (float)DEPTH_SLACK);
    int across = TilesOf(b->width);
    PixelRect left = { b->width, b->height, 0, 0 };
    for (int y = py0 / MO_TILE; y <= (py1 - 1) / MO_TILE; y++)
        for (int x = px0 / MO_TILE; x <= (px1 - 1) / MO_TILE; x++) {
            if (b->tile[y * across + x] > need) continue;
            left.x0 = left.x0 < x * MO_TILE ? left.x0 : x * MO_TILE;
            left.x1 = left.x1 > (x + 1) * MO_TILE ? left.x1 : (x + 1) * MO_TILE;
            left.y0 = left.y0 < y * MO_TILE ? left.y0 : y * MO_TILE;
            left.y1 = (y + 1) * MO_TILE;
        }
    if (left.x0 >= left.x1) return 1;
    // Most bounds that are seen show it at one of a few points: the middle, and the corners moved a little inward
    for (int k = 0; k < 9; k++) {
        double c[3];
        for (int i = 0; i < 3; i++) {
            double middle = 0.5 * (corner[0][i] + corner[7][i]);
            c[i] = k == 8 ? middle : corner[k][i] + 0.1 * (middle - corner[k][i]);
        }
        double w = v->orthographic ? 1.0 : 1.0 / c[2];
        double x = (c[0] * w / v->halfWidth + 1.0) * 0.5 * b->width, y = (c[1] * w / v->halfHeight + 1.0) * 0.5 * b->height;
        if (!(x >= 0.0 && x < b->width && y >= 0.0 && y < b->height)) continue;
        float near = (float)(v->orthographic ? v->farPlane - c[2] : w);
        if (b->value[(size_t)(int)y * (size_t)b->width + (size_t)(int)x] <= near) return -1;
    }
    open->x0 = open->x0 > left.x0 ? open->x0 : left.x0;
    open->y0 = open->y0 > left.y0 ? open->y0 : left.y0;
    open->x1 = open->x1 < left.x1 ? open->x1 : left.x1;
    open->y1 = open->y1 < left.y1 ? open->y1 : left.y1;
    return 0;
}

bool MO_Hidden(const MO_Buffer *b, const float min[3], const float max[3])
{
    const MO_View *v = &b->view;
    double lo[3] = { min[0], min[1], min[2] }, hi[3] = { max[0], max[1], max[2] };
    Point p[OUTLINE_MAX];
    double nearest;
    if (!b->value) return false;
    PixelRect open;
    int quick = TilesHide(b, lo, hi, &nearest, &open);
    if (quick != 0) return quick > 0;
    int n = Outline(b, lo, hi, p, &nearest);
    // (n == 0: flat bounds seen from the side: rare, and cheap to draw)
    if (n == 0) return false;
    double bottom = INFINITY, top = -INFINITY;
    for (int i = 0; i < n; i++) {
        bottom = Least(bottom, p[i].y);
        top = Most(top, p[i].y);
    }
    int y0 = FloorTo(bottom - OUTLINE_SLACK, b->height), y1 = CeilTo(top + OUTLINE_SLACK, b->height);
    if (y1 <= y0) return false;
    y0 = y0 > open.y0 ? y0 : open.y0;
    y1 = y1 < open.y1 ? y1 : open.y1;
    if (y1 <= y0) return true;
    Plane f[3];
    int planes = FrontPlanes(b, lo, hi, f);
    float limit = (float)((v->orthographic ? v->farPlane - nearest : 1.0 / nearest) * (1.0 + 1e-6));   // (no point is nearer)
    float slack = (float)b->slack, bend = v->orthographic ? 0.0f : (float)DEPTH_SLACK;
    OutlineRows(b, p, n, y0, y1);
    bool any = false;
    for (int y = y0; y < y1; y++) {
        // The outline's extent within the row: at its edges and at the corners between them
        double left = Least(b->left[y], b->left[y + 1]), right = Most(b->right[y], b->right[y + 1]);
        for (int i = 0; i < n; i++) {
            if (p[i].y < y - OUTLINE_SLACK || p[i].y > y + 1 + OUTLINE_SLACK) continue;
            left = Least(left, p[i].x);
            right = Most(right, p[i].x);
        }
        if (left > right) continue;
        int x0 = FloorTo(left - OUTLINE_SLACK, b->width), x1 = CeilTo(right + OUTLINE_SLACK, b->width);
        if (x0 >= x1) continue;
        any = true;
        x0 = x0 > open.x0 ? x0 : open.x0;
        x1 = x1 < open.x1 ? x1 : open.x1;
        if (x0 >= x1) continue;
        float at[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, step[3] = { 0 };       // (each pixel's greatest value)
        for (int k = 0; k < planes; k++) RowPlane(&f[k], f[k].y > 0.0 ? y + 1 : y, x0, x1, 1.0, &at[k], &step[k]);
        const float *row = b->value + (size_t)y * (size_t)b->width + x0;
        int seen = 0;
        for (int x = 0; x < x1 - x0; x++) {
            float v0 = at[0] + step[0] * (float)x, v1 = at[1] + step[1] * (float)x, v2 = at[2] + step[2] * (float)x;
            float near = v0 < v1 ? v0 : v1;
            near = near < v2 ? near : v2;
            near = near < limit ? near : limit;
            near = near > 0.0f ? near : 0.0f;
            seen |= !(row[x] > Need(near, slack, bend));
        }
        if (seen) return false;
    }
    return any;
}
