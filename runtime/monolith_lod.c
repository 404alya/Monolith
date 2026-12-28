// See monolith_lod.h. One simplifier state per call, all of it on the heap; levels are snapshots of one
// running simplification (each level is made from the previous one).
//
// Terms: a "vertex" below is a position (input vertices welded by position: the topology); a "wedge" is an
// input vertex that differs in uv or normal from the others at its position (the corners of triangles hold
// wedges). A collapse moves vertex u onto its neighbour v: the triangles on the edge go, the others of u get
// v's wedge. It is only allowed when every wedge of u finds its partner on a triangle of the edge, which keeps
// uv seams and hard edges: such a vertex can only move along its seam, both sides together.
#include "monolith_lod.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define BORDER_WEIGHT 10.0      // of the plane that holds an open border, times edge length^2
#define SEAM_WEIGHT 1.0         // the same for a uv seam or hard edge
#define FLIP_COS 0.25           // a triangle's normal may not turn further than this in one collapse
#define NORMAL_WEIGHT 1.0       // of a turned normal (its chord), times the width of the triangle it shades
#define UV_WEIGHT 1.0           // of a texture's shift along the surface
#define BUDGET_ROUNDS 1024.0    // the error budget starts at the limit / this and doubles
#define SHADE_SAMPLES 3         // per input triangle: points where shading and texture are measured
#define CACHE_SIZE 16           // post-transform cache the output order is made for

typedef struct { double x, y, z; } V3;

static V3 Sub(V3 a, V3 b) { return (V3){ a.x - b.x, a.y - b.y, a.z - b.z }; }
static V3 Add(V3 a, V3 b) { return (V3){ a.x + b.x, a.y + b.y, a.z + b.z }; }
static V3 Mul(V3 a, double s) { return (V3){ a.x*s, a.y*s, a.z*s }; }
static double Dot(V3 a, V3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static V3 Cross(V3 a, V3 b) { return (V3){ a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x }; }
static double Min(double a, double b) { return a < b ? a : b; }   // (no NaN here: cheaper than fmin)
static double Max(double a, double b) { return a > b ? a : b; }
static double Len(V3 a) { return sqrt(Dot(a, a)); }

// Symmetric 4x4 of a sum of weighted squared plane distances
typedef struct { double a, b, c, d, e, f, g, h, i, j; } Quadric;

static void QuadricPlane(Quadric *q, V3 n, V3 p, double w)
{
    double d = -Dot(n, p);
    q->a += w*n.x*n.x; q->b += w*n.x*n.y; q->c += w*n.x*n.z; q->d += w*n.x*d;
    q->e += w*n.y*n.y; q->f += w*n.y*n.z; q->g += w*n.y*d;
    q->h += w*n.z*n.z; q->i += w*n.z*d;
    q->j += w*d*d;
}

static void QuadricAdd(Quadric *q, const Quadric *o)
{
    q->a += o->a; q->b += o->b; q->c += o->c; q->d += o->d; q->e += o->e;
    q->f += o->f; q->g += o->g; q->h += o->h; q->i += o->i; q->j += o->j;
}

static double QuadricAt(const Quadric *q, V3 p)
{
    double r = q->a*p.x*p.x + q->e*p.y*p.y + q->h*p.z*p.z
             + 2*(q->b*p.x*p.y + q->c*p.x*p.z + q->f*p.y*p.z + q->d*p.x + q->g*p.y + q->i*p.z) + q->j;
    return r > 0 ? r : 0;
}

// The collapse a vertex has in the queue: its cheapest one
typedef struct { double cost, len; int v; } Candidate;
// A connected part. open: it has an open border (a leaf, a blade, a card); areas are doubled
typedef struct { double size, area, inputArea; uint32_t tie; int firstTri, live; bool open; } Component;

// A point inside an input triangle with what the input shows there: a level is compared with it
typedef struct {
    V3 pos;
    float normal[3];            // 0 0 0: none
    float uv[2];
    float uvLength;             // model units per unit of uv, 0: no usable uv
} Shade;

// A triangle samples are measured against
typedef struct {
    int tri, corner[3];         // its id and wedges
    V3 p[3];
    V3 lo, hi;                  // its bounds
    double width;               // squared: across its longest side
} Target;

typedef struct {
    const ML_Mesh *mesh;
    int vertexCount, posCount, triCount, liveTris;
    V3 *pos;                    // per vertex (position id), relative to the bounds' centre
    Quadric *quadric;           // per vertex
    int *corner;                // 3 wedges per triangle
    int *tri;                   // 3 vertices per triangle
    int *next;                  // per corner: the next corner of the same vertex
    int *head;                  // per vertex: its first corner, -1 = none
    bool *dead;                 // per triangle
    int *mark;                  // per vertex: scratch set of the current pass
    int markId;
    int *uses;                  // per vertex: see Neighbours
    int *sampleHead, *sampleNext;   // per triangle / per sample, for the measured error: samples below posCount
                                    // are removed vertices, the others shade[sample - posCount]
    Shade *shade;               // SHADE_SAMPLES per triangle
    float (*normal)[3];         // per input vertex, unit length (or 0 0 0); NULL: the mesh has none
    int *compOf, *compNext;     // per triangle
    Component *comp;
    int compCount, compLive, compCursor;
    int *compOrder;             // components, smallest first
    Candidate *best;            // per vertex: its queued collapse
    int *heap, *heapAt;         // vertices, cheapest first; per vertex: its place in the heap, -1 = none
    int heapCount;
    double error, errorLimit;
    double areaChange;          // of the collapse Measure looked at last
    double budget;              // no collapse or removal above it until nothing cheaper is left
    int *deferred;              // vertices whose best collapse was above the budget
    int deferredCount, deferredCap;
    // scratch
    int *fan, *around, *samples, *sampleTo;
    Candidate *options;
    Target *targets;
    int fanCap, aroundCap, samplesCap, sampleToCap, optionsCap, targetsCap;
    bool failed;
} Lod;

static void *Grow(void *items, int *cap, int need, size_t size)
{
    if (need <= *cap) return items;
    int n = *cap ? *cap : 64;
    while (n < need) n *= 2;
    void *p = realloc(items, (size_t)n*size);
    if (!p) return NULL;
    *cap = n;
    return p;
}

#define PUSH(l, array, count, cap, value) \
    do { void *grown_ = Grow((array), &(cap), (count) + 1, sizeof *(array)); \
         if (grown_) { (array) = grown_; (array)[(count)++] = (value); } \
         else (l)->failed = true; } while (0)

static const float *At(const float *base, int stride, int width, int i)
{
    return (const float *)((const char *)base + (size_t)i*(size_t)(stride ? stride : width*(int)sizeof(float)));
}

static uint32_t HashBytes(const void *p, size_t n)
{
    const unsigned char *b = p;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i])*16777619u;
    return h;
}

// posOf[i] = the vertex (position id) of input vertex i, wedgeOf[i] = the input vertex standing for i:
// the first one with the same position, uv and (within the angle) normal
static bool Weld(Lod *l, int *posOf, int *wedgeOf, double normalCos)
{
    const ML_Mesh *m = l->mesh;
    int n = l->vertexCount;
    size_t size = 16;
    while (size < (size_t)n*2) size *= 2;
    int *table = malloc(size*sizeof *table);        // position id -> the first input vertex with it
    int *first = malloc((size_t)n*sizeof *first);   // per position id: the last wedge found
    int *chain = malloc((size_t)n*sizeof *chain);   // per wedge: the previous one of its position
    if (!table || !first || !chain) { free(table); free(first); free(chain); return false; }
    memset(table, 0xff, size*sizeof *table);
    for (int i = 0; i < n; i++) {
        float key[3];
        memcpy(key, At(m->positions, m->positionStride, 3, i), sizeof key);
        for (int k = 0; k < 3; k++) if (key[k] == 0.0f) key[k] = 0.0f;     // -0 and 0 are one
        size_t slot = HashBytes(key, sizeof key) & (size - 1);
        for (;; slot = (slot + 1) & (size - 1)) {
            if (table[slot] < 0) break;
            const float *o = At(m->positions, m->positionStride, 3, table[slot]);
            if (o[0] == key[0] && o[1] == key[1] && o[2] == key[2]) break;
        }
        if (table[slot] < 0) {
            table[slot] = i;
            posOf[i] = l->posCount;
            first[l->posCount++] = -1;
        } else posOf[i] = posOf[table[slot]];
        int p = posOf[i], found = -1;
        for (int w = first[p]; w >= 0 && found < 0; w = chain[w]) {
            if (m->uvs) {
                const float *a = At(m->uvs, m->uvStride, 2, i), *b = At(m->uvs, m->uvStride, 2, w);
                if (fabsf(a[0] - b[0]) > 1e-5f || fabsf(a[1] - b[1]) > 1e-5f) continue;
            }
            if (m->normals) {
                const float *a = At(m->normals, m->normalStride, 3, i), *b = At(m->normals, m->normalStride, 3, w);
                if (memcmp(a, b, 3*sizeof(float)) != 0) {
                    V3 na = { a[0], a[1], a[2] }, nb = { b[0], b[1], b[2] };
                    double len = Len(na)*Len(nb);
                    if (!(len > 0) || Dot(na, nb) < normalCos*len) continue;
                }
            }
            found = w;
        }
        if (found < 0) {
            chain[i] = first[p];
            first[p] = i;
            found = i;
        }
        wedgeOf[i] = found;
    }
    free(table);
    free(first);
    free(chain);
    return true;
}

static V3 FaceCross(V3 a, V3 b, V3 c) { return Cross(Sub(b, a), Sub(c, a)); }

static int CornerIn(const Lod *l, int t, int vertex)
{
    for (int k = 0; k < 3; k++) if (l->tri[t*3 + k] == vertex) return t*3 + k;
    return -1;
}

// The live triangles of <vertex> into l->fan (dead ones leave the list on the way)
static int Fan(Lod *l, int vertex)
{
    int count = 0, *link = &l->head[vertex];
    while (*link >= 0) {
        int c = *link, t = c/3;
        if (l->dead[t]) { *link = l->next[c]; continue; }
        PUSH(l, l->fan, count, l->fanCap, t);
        link = &l->next[c];
    }
    return count;
}

// The neighbours of <u> (fan in l->fan) into l->around; l->uses[w] = how many triangles of the fan hold w
static int Neighbours(Lod *l, int u, int fanCount)
{
    int count = 0;
    l->markId++;
    for (int i = 0; i < fanCount; i++) {
        for (int k = 0; k < 3; k++) {
            int w = l->tri[l->fan[i]*3 + k];
            if (w == u) continue;
            if (l->mark[w] == l->markId) { l->uses[w]++; continue; }
            l->mark[w] = l->markId;
            l->uses[w] = 1;
            PUSH(l, l->around, count, l->aroundCap, w);
        }
    }
    return count;
}

// The wedges of the triangles on the edge u v (at most two): u's wedge and the one of v it turns into,
// and the triangles' third vertex
typedef struct { int count, from[2], to[2], apex[2]; } Edge;

static Edge EdgeOf(const Lod *l, int fanCount, int u, int v)
{
    Edge e = { 0 };
    for (int i = 0; i < fanCount; i++) {
        int t = l->fan[i], cv = CornerIn(l, t, v);
        if (cv < 0) continue;
        int cu = CornerIn(l, t, u);
        if (e.count < 2) {
            e.from[e.count] = l->corner[cu];
            e.to[e.count] = l->corner[cv];
            e.apex[e.count] = l->tri[t*3 + (3 - (cu - t*3) - (cv - t*3))];
        }
        e.count++;
    }
    return e;
}

// The wedge of v that takes over wedge <a> of u; -1 = none or two different ones
static int Partner(const Edge *e, int a)
{
    int b = -1;
    for (int i = 0; i < e->count; i++) {
        if (e->from[i] != a) continue;
        if (b >= 0 && b != e->to[i]) return -1;
        b = e->to[i];
    }
    return b;
}

// Whether u may collapse onto v. l->fan holds u's live triangles; border: u is on an open border.
static bool Allowed(Lod *l, int u, int v, int fanCount, bool border)
{
    Edge edge = EdgeOf(l, fanCount, u, v);
    int shared = edge.count;
    if (shared < 1 || shared > 2) return false;
    if (border && shared != 1) return false;
    int c = l->compOf[l->fan[0]];
    if (l->comp[c].live <= shared) return false;    // a part only disappears as a whole, on its own terms

    // link condition: the only common neighbours are the apexes of the edge's triangles
    l->markId++;
    for (int i = 0; i < fanCount; i++)
        for (int k = 0; k < 3; k++) l->mark[l->tri[l->fan[i]*3 + k]] = l->markId;
    int markU = l->markId, seen = ++l->markId, common = 0;
    for (int cn = l->head[v]; cn >= 0; cn = l->next[cn]) {
        int t = cn/3;
        if (l->dead[t]) continue;
        for (int k = 0; k < 3; k++) {
            int w = l->tri[t*3 + k];
            if (w == u || w == v || l->mark[w] != markU) continue;
            l->mark[w] = seen;
            common++;
        }
    }
    if (common != shared) return false;

    const ML_Mesh *m = l->mesh;
    for (int i = 0; i < fanCount; i++) {
        int t = l->fan[i], k = CornerIn(l, t, u) - t*3;
        int b = Partner(&edge, l->corner[t*3 + k]);
        if (b < 0) return false;
        if (CornerIn(l, t, v) >= 0) continue;
        int w1 = l->tri[t*3 + (k + 1)%3], w2 = l->tri[t*3 + (k + 2)%3];
        V3 before = FaceCross(l->pos[u], l->pos[w1], l->pos[w2]);
        V3 after = FaceCross(l->pos[v], l->pos[w1], l->pos[w2]);
        double lb = Len(before), la = Len(after);
        double e = Dot(Sub(l->pos[w1], l->pos[w2]), Sub(l->pos[w1], l->pos[w2]));
        double e1 = Dot(Sub(l->pos[w1], l->pos[v]), Sub(l->pos[w1], l->pos[v]));
        double e2 = Dot(Sub(l->pos[w2], l->pos[v]), Sub(l->pos[w2], l->pos[v]));
        if (e1 > e) e = e1;
        if (e2 > e) e = e2;
        if (!(la > 1e-7*e)) return false;                       // degenerate
        if (Dot(before, after) < FLIP_COS*lb*la) return false;  // flips or folds
        if (m->uvs) {
            const float *p = At(m->uvs, m->uvStride, 2, l->corner[t*3 + k]);
            const float *q = At(m->uvs, m->uvStride, 2, b);
            const float *r = At(m->uvs, m->uvStride, 2, l->corner[t*3 + (k + 1)%3]);
            const float *s = At(m->uvs, m->uvStride, 2, l->corner[t*3 + (k + 2)%3]);
            double old = (double)(r[0] - p[0])*(s[1] - p[1]) - (double)(r[1] - p[1])*(s[0] - p[0]);
            double now = (double)(r[0] - q[0])*(s[1] - q[1]) - (double)(r[1] - q[1])*(s[0] - q[0]);
            if (old*now < 0 && fabs(old) > 1e-10) return false;  // the texture would mirror
        }
        // no second triangle on the same three vertices (a closed part folding flat): by the link condition
        // only one between the edge's two apexes can exist
        if (shared != 2 || !((w1 == edge.apex[0] && w2 == edge.apex[1]) || (w1 == edge.apex[1] && w2 == edge.apex[0])))
            continue;
        for (int cn = l->head[v]; cn >= 0; cn = l->next[cn]) {
            int o = cn/3;
            if (!l->dead[o] && CornerIn(l, o, u) < 0 && CornerIn(l, o, w1) >= 0 && CornerIn(l, o, w2) >= 0)
                return false;
        }
    }
    return true;
}

static bool Before(const Lod *l, int a, int b)
{
    const Candidate *x = &l->best[a], *y = &l->best[b];
    if (x->cost != y->cost) return x->cost < y->cost;
    if (x->len != y->len) return x->len < y->len;
    return a < b;
}

// Puts <u> where it belongs, starting at place i
static void HeapPlace(Lod *l, int i, int u)
{
    for (; i > 0 && Before(l, u, l->heap[(i - 1)/2]); i = (i - 1)/2) {
        l->heap[i] = l->heap[(i - 1)/2];
        l->heapAt[l->heap[i]] = i;
    }
    for (;;) {
        int c = i*2 + 1;
        if (c >= l->heapCount) break;
        if (c + 1 < l->heapCount && Before(l, l->heap[c + 1], l->heap[c])) c++;
        if (!Before(l, l->heap[c], u)) break;
        l->heap[i] = l->heap[c];
        l->heapAt[l->heap[i]] = i;
        i = c;
    }
    l->heap[i] = u;
    l->heapAt[u] = i;
}

static void HeapSet(Lod *l, int u, Candidate c)
{
    l->best[u] = c;
    HeapPlace(l, l->heapAt[u] >= 0 ? l->heapAt[u] : l->heapCount++, u);
}

static void HeapRemove(Lod *l, int u)
{
    int i = l->heapAt[u];
    if (i < 0) return;
    l->heapAt[u] = -1;
    int last = l->heap[--l->heapCount];
    if (last != u) HeapPlace(l, i, last);
}

// Whether u may move at all (its neighbours in l->around): not on a non-manifold edge or a point where two
// borders meet. *border: u is on an open border.
static bool Movable(const Lod *l, int neighbours, bool *border)
{
    int borderEdges = 0;
    for (int i = 0; i < neighbours; i++) {
        int uses = l->uses[l->around[i]];
        if (uses > 2) return false;
        borderEdges += uses == 1;
    }
    *border = borderEdges > 0;
    return borderEdges <= 2;
}

// Twice the area of u's live triangles (in l->fan)
static double FanArea(const Lod *l, int fanCount)
{
    double area = 0;
    for (int i = 0; i < fanCount; i++) {
        const int *t = &l->tri[l->fan[i]*3];
        area += Len(FaceCross(l->pos[t[0]], l->pos[t[1]], l->pos[t[2]]));
    }
    return area;
}

// What moving u onto v costs: the quadrics' distance, and how far the normals of u's triangles (l->fan,
// their area from FanArea) turn over that area. So a bevel folds into the flat face beside it, and not the
// face's corners onto the bevel, which would shade the whole face round.
static Candidate Cost(const Lod *l, int u, int v, int fanCount, double area)
{
    Quadric q = l->quadric[u];
    QuadricAdd(&q, &l->quadric[v]);
    V3 d = Sub(l->pos[v], l->pos[u]);
    double cost = QuadricAt(&q, l->pos[v]);
    if (l->normal) {
        Edge e = EdgeOf(l, fanCount, u, v);
        double turn = 0;
        for (int i = 0; i < e.count && i < 2; i++) {
            const float *a = l->normal[e.from[i]], *b = l->normal[e.to[i]];
            double x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
            turn = fmax(turn, x*x + y*y + z*z);
        }
        cost += NORMAL_WEIGHT*NORMAL_WEIGHT*turn*area*area*0.25;
    }
    return (Candidate){ cost, Dot(d, d), v };
}

static bool Cheaper(const Candidate *a, const Candidate *b)
{
    if (a->cost != b->cost) return a->cost < b->cost;
    if (a->len != b->len) return a->len < b->len;
    return a->v < b->v;
}

// Queues the cheapest collapse of <u>; checked: the cheapest the rules allow (they cost more, so they are
// usually only asked when a collapse comes up)
static void Queue(Lod *l, int u, bool checked)
{
    HeapRemove(l, u);
    int fanCount = Fan(l, u);
    if (!fanCount) return;
    int n = Neighbours(l, u, fanCount);
    bool border;
    if (!Movable(l, n, &border)) return;
    double area = l->normal ? FanArea(l, fanCount) : 0;
    int count = 0;
    for (int i = 0; i < n; i++) PUSH(l, l->options, count, l->optionsCap, Cost(l, u, l->around[i], fanCount, area));
    Candidate tried = { -1, -1, -1 };
    for (;;) {                                  // cheapest first (at most n rounds)
        Candidate best = { DBL_MAX, DBL_MAX, -1 };
        for (int i = 0; i < count; i++) {
            Candidate c = l->options[i];
            if (Cheaper(&tried, &c) && (best.v < 0 || Cheaper(&c, &best))) best = c;
        }
        if (best.v < 0) return;
        if (!checked || Allowed(l, u, best.v, fanCount, border)) {
            HeapSet(l, u, best);
            return;
        }
        tried = best;
    }
}

// Squared distance from p to the triangle a b c; w: the weights of its corners at the nearest point
static double DistanceSq(V3 p, V3 a, V3 b, V3 c, double w[3])
{
    V3 ab = Sub(b, a), ac = Sub(c, a), ap = Sub(p, a);
    double d1 = Dot(ab, ap), d2 = Dot(ac, ap), s = 0, t = 0;      // the nearest point is a + s ab + t ac
    if (!(d1 <= 0 && d2 <= 0)) {
        V3 bp = Sub(p, b), cp = Sub(p, c);
        double d3 = Dot(ab, bp), d4 = Dot(ac, bp), d5 = Dot(ab, cp), d6 = Dot(ac, cp);
        double va = d3*d6 - d5*d4, vb = d5*d2 - d1*d6, vc = d1*d4 - d3*d2;
        if (d3 >= 0 && d4 <= d3) s = 1;
        else if (d6 >= 0 && d5 <= d6) t = 1;
        else if (vc <= 0 && d1 >= 0 && d3 <= 0) s = d1/(d1 - d3);
        else if (vb <= 0 && d2 >= 0 && d6 <= 0) t = d2/(d2 - d6);
        else if (va <= 0 && d4 >= d3 && d5 >= d6) { t = (d4 - d3)/((d4 - d3) + (d5 - d6)); s = 1 - t; }
        else {
            double den = va + vb + vc;
            if (den > 0) { s = vb/den; t = vc/den; }
        }
    }
    w[0] = 1 - s - t;
    w[1] = s;
    w[2] = t;
    V3 d = Sub(p, Add(a, Add(Mul(ab, s), Mul(ac, t))));
    return Dot(d, d);
}

// Triangle t as a target, with vertex u (if it has it) moved to v along the edge
static Target MakeTarget(const Lod *l, int t, int u, int v, const Edge *edge)
{
    Target T = { .tri = t };
    for (int k = 0; k < 3; k++) {
        bool moved = l->tri[t*3 + k] == u;
        T.p[k] = l->pos[moved ? v : l->tri[t*3 + k]];
        T.corner[k] = moved ? Partner(edge, l->corner[t*3 + k]) : l->corner[t*3 + k];
    }
    T.lo = (V3){ Min(T.p[0].x, Min(T.p[1].x, T.p[2].x)), Min(T.p[0].y, Min(T.p[1].y, T.p[2].y)),
                 Min(T.p[0].z, Min(T.p[1].z, T.p[2].z)) };
    T.hi = (V3){ Max(T.p[0].x, Max(T.p[1].x, T.p[2].x)), Max(T.p[0].y, Max(T.p[1].y, T.p[2].y)),
                 Max(T.p[0].z, Max(T.p[1].z, T.p[2].z)) };
    V3 a = Sub(T.p[1], T.p[0]), b = Sub(T.p[2], T.p[1]), c = Sub(T.p[0], T.p[2]), cross = Cross(a, c);
    double longest = Max(Dot(a, a), Max(Dot(b, b), Dot(c, c)));
    T.width = longest > 0 ? Dot(cross, cross)/longest : 0;
    return T;
}

// Squared error of sample s on target T: its distance, and for a shading sample also
// - the normal's turn there times the triangle's width: a patch that wide is shaded wrong, and it stops
//   showing where it gets narrower than the pixels an error may cover, like a displaced surface;
// - how far the texture slid along the surface.
// What isn't below <best> is only known to be that.
static double SampleError(const Lod *l, int s, const Target *T, double best)
{
    const Shade *sh = s < l->posCount ? NULL : &l->shade[s - l->posCount];
    V3 p = sh ? sh->pos : l->pos[s];
    V3 out = { Max(0, Max(T->lo.x - p.x, p.x - T->hi.x)), Max(0, Max(T->lo.y - p.y, p.y - T->hi.y)),
               Max(0, Max(T->lo.z - p.z, p.z - T->hi.z)) };
    double w[3], error = Dot(out, out);
    if (error >= best) return error;
    error = DistanceSq(p, T->p[0], T->p[1], T->p[2], w);
    if (!sh || error >= best) return error;
    if (l->normal && (sh->normal[0] != 0 || sh->normal[1] != 0 || sh->normal[2] != 0)) {
        const float *a = l->normal[T->corner[0]], *b = l->normal[T->corner[1]], *c = l->normal[T->corner[2]];
        double n[3], len = 0, dot = 0;
        for (int k = 0; k < 3; k++) {
            n[k] = w[0]*a[k] + w[1]*b[k] + w[2]*c[k];
            len += n[k]*n[k];
            dot += n[k]*sh->normal[k];
        }
        double turn = len > 1e-12 ? Max(0, 2 - 2*dot/sqrt(len)) : 4;      // the chord, squared
        error += NORMAL_WEIGHT*NORMAL_WEIGHT*turn*T->width;
    }
    if (sh->uvLength > 0 && error < best) {
        const ML_Mesh *m = l->mesh;
        double u = -sh->uv[0], v = -sh->uv[1];
        for (int k = 0; k < 3; k++) {
            const float *uv = At(m->uvs, m->uvStride, 2, T->corner[k]);
            u += w[k]*uv[0];
            v += w[k]*uv[1];
        }
        error += UV_WEIGHT*UV_WEIGHT*(u*u + v*v)*sh->uvLength*sh->uvLength;
    }
    return error;
}

// The error after u -> v: every sample near u (and u itself) against the new triangles. Fills l->samples and
// l->sampleTo (the triangle each one now belongs to). Returns a value above the budget as soon as it knows.
static double Measure(Lod *l, int u, int v, int fanCount, int *sampleCount)
{
    int count = 0, toCount = 0, targets = 0;
    PUSH(l, l->samples, count, l->samplesCap, u);
    for (int i = 0; i < fanCount; i++)
        for (int s = l->sampleHead[l->fan[i]]; s >= 0; s = l->sampleNext[s]) PUSH(l, l->samples, count, l->samplesCap, s);
    Edge edge = EdgeOf(l, fanCount, u, v);
    for (int i = 0; i < fanCount; i++)
        if (CornerIn(l, l->fan[i], v) < 0)
            PUSH(l, l->targets, targets, l->targetsCap, MakeTarget(l, l->fan[i], u, v, &edge));
    bool survives = targets > 0;
    if (!survives)          // nothing of u's fan survives: the triangles v keeps
        for (int c = l->head[v]; c >= 0; c = l->next[c])
            if (!l->dead[c/3] && CornerIn(l, c/3, u) < 0)
                PUSH(l, l->targets, targets, l->targetsCap, MakeTarget(l, c/3, u, v, &edge));
    *sampleCount = count;
    if (!targets || l->failed) return DBL_MAX;
    double worst = l->error*l->error;
    int last = 0;
    bool over = false;                  // the loop below stopped early: over the budget
    for (int i = 0; i < count; i++) {
        // neighbouring samples usually land on the same triangle: try the last hit first
        double best = SampleError(l, l->samples[i], &l->targets[last], DBL_MAX);
        int to = last;
        for (int j = 0; j < targets && best > worst; j++) {
            if (j == last) continue;
            double d = SampleError(l, l->samples[i], &l->targets[j], best);
            if (d < best) { best = d; to = j; }
        }
        last = to;
        PUSH(l, l->sampleTo, toCount, l->sampleToCap, l->targets[to].tri);
        if (best > worst) worst = best;
        if (worst > l->budget*l->budget) { over = true; break; }
    }
    // An open part covers more or less of what is behind it: by its size's share, as if that much of it had
    // been removed. Blades narrower than a pixel show it, though none of their borders moves by a pixel
    l->areaChange = 0;
    for (int j = 0; survives && j < targets; j++)
        l->areaChange += Len(FaceCross(l->targets[j].p[0], l->targets[j].p[1], l->targets[j].p[2]));
    l->areaChange -= FanArea(l, fanCount);
    const Component *c = &l->comp[l->compOf[l->fan[0]]];
    if (c->open) {
        double part = fabs(c->area + l->areaChange - c->inputArea)/c->inputArea*c->size;
        if (part*part > worst) worst = part*part;
    }
    // (cut short: l->sampleTo is incomplete, so the result must stay above the budget even when the
    // root of a square one step above budget^2 rounds down to the budget itself)
    double error = sqrt(worst);
    if (over && !(error > l->budget)) error = nextafter(l->budget, DBL_MAX);
    return error;
}

static void Collapse(Lod *l, int u, int v, int fanCount, int sampleCount, double error)
{
    for (int i = 0; i < fanCount; i++) l->sampleHead[l->fan[i]] = -1;
    for (int i = 0; i < sampleCount; i++) {
        int s = l->samples[i], t = l->sampleTo[i];
        l->sampleNext[s] = l->sampleHead[t];
        l->sampleHead[t] = s;
    }
    // the wedges first (they are read from the edge's triangles), then the topology
    Edge edge = EdgeOf(l, fanCount, u, v);
    int *wedge = malloc((size_t)fanCount*sizeof *wedge);
    if (!wedge) { l->failed = true; return; }
    for (int i = 0; i < fanCount; i++) {
        int t = l->fan[i];
        wedge[i] = CornerIn(l, t, v) >= 0 ? -1 : Partner(&edge, l->corner[CornerIn(l, t, u)]);
    }
    for (int i = 0; i < fanCount; i++) {
        int t = l->fan[i];
        if (wedge[i] < 0) {
            l->dead[t] = true;
            l->liveTris--;
            l->comp[l->compOf[t]].live--;
            continue;
        }
        int c = CornerIn(l, t, u);
        l->tri[c] = v;
        l->corner[c] = wedge[i];
        l->next[c] = l->head[v];
        l->head[v] = c;
    }
    free(wedge);
    l->head[u] = -1;
    HeapRemove(l, u);
    QuadricAdd(&l->quadric[v], &l->quadric[u]);
    l->error = error;
    l->comp[l->compOf[l->fan[0]]].area += l->areaChange;

    // v and everything around it has a new neighbourhood
    int n = Fan(l, v);
    n = Neighbours(l, v, n);
    int *again = malloc((size_t)(n + 1)*sizeof *again);
    if (!again) { l->failed = true; return; }
    memcpy(again, l->around, (size_t)n*sizeof *again);
    Queue(l, v, false);
    for (int i = 0; i < n; i++) {
        int w = again[i];
        // only its collapses onto u (gone) and v (a new quadric) changed
        if (l->heapAt[w] < 0 || l->best[w].v == u || l->best[w].v == v) { Queue(l, w, false); continue; }
        int fanOfW = Fan(l, w);
        Candidate c = Cost(l, w, v, fanOfW, l->normal ? FanArea(l, fanOfW) : 0);
        if (Cheaper(&c, &l->best[w])) HeapSet(l, w, c);
    }
    free(again);
}

static void RemoveComponent(Lod *l, int c)
{
    for (int t = l->comp[c].firstTri; t >= 0; t = l->compNext[t]) {
        if (l->dead[t]) continue;
        l->dead[t] = true;
        l->liveTris--;
        for (int k = 0; k < 3; k++) HeapRemove(l, l->tri[t*3 + k]);
    }
    l->comp[c].live = 0;
    l->compLive--;
    if (l->comp[c].size > l->error) l->error = l->comp[c].size;
}

// Doubles the error budget and queues what waited for it; false: it is at the limit
static bool RaiseBudget(Lod *l)
{
    if (l->budget >= l->errorLimit) return false;
    l->budget = fmin(l->budget*2, l->errorLimit);
    int n = l->deferredCount;
    l->deferredCount = 0;
    for (int i = 0; i < n; i++) if (l->heapAt[l->deferred[i]] < 0) Queue(l, l->deferred[i], false);
    return true;
}

// Collapses (and drops small parts) until at most <target> triangles are left or nothing is allowed. The queue
// goes by cost, which only estimates the error: one cheap collapse that measures badly would give the whole
// level its error. So a collapse above the budget waits until everything below it is done.
static void Simplify(Lod *l, int target)
{
    while (l->liveTris > target && !l->failed) {
        // the smallest part still there
        int c = -1;
        if (l->compLive > 1 && l->compCursor < l->compCount) c = l->compOrder[l->compCursor];
        double compSize = c >= 0 ? l->comp[c].size : DBL_MAX;
        if (compSize <= l->error) { RemoveComponent(l, c); l->compCursor++; continue; }

        if (!l->heapCount) {
            if (compSize <= l->budget) { RemoveComponent(l, c); l->compCursor++; continue; }
            if (!RaiseBudget(l)) return;
            continue;
        }
        int u = l->heap[0];
        Candidate top = l->best[u];
        int fanCount = Fan(l, u);
        bool border = false;
        int n = Neighbours(l, u, fanCount);
        if (!fanCount || !Movable(l, n, &border) || !Allowed(l, u, top.v, fanCount, border)) {
            Queue(l, u, true);
            continue;
        }
        int sampleCount = 0;
        double error = Measure(l, u, top.v, fanCount, &sampleCount);
        if (l->failed) return;
        if (error > l->budget) {            // (its neighbourhood changing queues it again too)
            HeapRemove(l, u);
            PUSH(l, l->deferred, l->deferredCount, l->deferredCap, u);
            continue;
        }
        if (compSize <= l->budget && error > compSize) {        // losing the small part costs less
            RemoveComponent(l, c);
            l->compCursor++;
            continue;
        }
        Collapse(l, u, top.v, fanCount, sampleCount, error);
    }
}

// Tipsify (Sander, Nehab, Barczak 2007): triangles fan by fan, staying inside the vertex cache
static bool CacheOrder(unsigned int *indices, int indexCount, int vertexCount)
{
    int triCount = indexCount/3;
    int *offset = calloc((size_t)vertexCount + 1, sizeof *offset);
    int *list = malloc((size_t)indexCount*sizeof *list);
    int *live = calloc((size_t)vertexCount, sizeof *live);
    int *time = calloc((size_t)vertexCount, sizeof *time);
    int *stack = malloc((size_t)indexCount*sizeof *stack);
    bool *done = calloc((size_t)triCount, sizeof *done);
    unsigned int *out = malloc((size_t)indexCount*sizeof *out);
    bool ok = offset && list && live && time && stack && done && out;
    if (ok) {
        for (int i = 0; i < indexCount; i++) live[indices[i]]++;
        for (int v = 0; v < vertexCount; v++) offset[v + 1] = offset[v] + live[v];
        for (int i = 0; i < indexCount; i++) list[offset[indices[i]]++] = i/3;
        for (int v = vertexCount; v > 0; v--) offset[v] = offset[v - 1];
        offset[0] = 0;
        int top = 0, count = 0, now = CACHE_SIZE + 1, scan = 0, f = (int)indices[0];
        while (f >= 0) {
            int ringStart = count;
            for (int i = offset[f]; i < offset[f + 1]; i++) {
                int t = list[i];
                if (done[t]) continue;
                done[t] = true;
                for (int k = 0; k < 3; k++) {
                    int v = (int)indices[t*3 + k];
                    out[count++] = (unsigned)v;
                    stack[top++] = v;
                    live[v]--;
                    if (now - time[v] > CACHE_SIZE) time[v] = now++;
                }
            }
            // the next fan: the freshest vertex of the ring whose fan still fits the cache
            int next = -1, best = -1;
            for (int i = ringStart; i < count; i++) {
                int v = (int)out[i];
                if (live[v] <= 0) continue;
                int age = now - time[v], p = age + 2*live[v] <= CACHE_SIZE ? age : 0;
                if (p > best) { best = p; next = v; }
            }
            while (next < 0 && top > 0) { int v = stack[--top]; if (live[v] > 0) next = v; }
            while (next < 0 && scan < indexCount) { int v = (int)indices[scan++]; if (live[v] > 0) next = v; }
            f = next;
        }
        memcpy(indices, out, (size_t)count*sizeof *out);
    }
    free(offset); free(list); free(live); free(time); free(stack); free(done); free(out);
    return ok;
}

static int Root(int *parent, int i)
{
    while (parent[i] != i) i = parent[i] = parent[parent[i]];
    return i;
}

static int CompareComponents(const void *a, const void *b)
{
    const double *x = a, *y = b;     // { size, tie, index }
    for (int i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

// Triangles, adjacency, quadrics and components from the welded input
static bool Setup(Lod *l, const int *posOf, const int *wedgeOf)
{
    const ML_Mesh *m = l->mesh;
    int inTris = m->indexCount/3, verts = l->posCount;
    for (int t = 0; t < inTris; t++) {
        const uint32_t *in = &m->indices[t*3];
        int p[3] = { posOf[in[0]], posOf[in[1]], posOf[in[2]] };
        if (p[0] == p[1] || p[1] == p[2] || p[0] == p[2]) continue;
        V3 a = l->pos[p[0]], b = l->pos[p[1]], c = l->pos[p[2]];
        double area = Len(FaceCross(a, b, c));
        double e = Dot(Sub(b, a), Sub(b, a)) + Dot(Sub(c, b), Sub(c, b)) + Dot(Sub(a, c), Sub(a, c));
        if (!(area > 1e-7*e)) continue;
        for (int k = 0; k < 3; k++) {
            int i = l->triCount*3 + k;
            l->tri[i] = p[k];
            l->corner[i] = wedgeOf[in[k]];
            l->next[i] = l->head[p[k]];
            l->head[p[k]] = i;
        }
        l->sampleHead[l->triCount] = -1;
        l->triCount++;
    }
    l->liveTris = l->triCount;

    // face planes, then the planes that hold borders and seams
    for (int t = 0; t < l->triCount; t++) {
        const int *p = &l->tri[t*3];
        V3 n = FaceCross(l->pos[p[0]], l->pos[p[1]], l->pos[p[2]]);
        double area = Len(n);
        n = Mul(n, 1/area);
        for (int k = 0; k < 3; k++) QuadricPlane(&l->quadric[p[k]], n, l->pos[p[0]], area*0.5);
        for (int k = 0; k < 3; k++) {
            int a = p[k], b = p[(k + 1)%3];
            int wa = l->corner[t*3 + k], wb = l->corner[t*3 + (k + 1)%3];
            int uses = 0;
            bool seam = false;
            for (int c = l->head[a]; c >= 0; c = l->next[c]) {
                int o = c/3, cb = CornerIn(l, o, b);
                if (cb < 0) continue;
                uses++;
                if (o != t && (l->corner[c] != wa || l->corner[cb] != wb)) seam = true;
            }
            double weight = uses == 1 ? BORDER_WEIGHT : seam ? SEAM_WEIGHT : 0;
            if (weight == 0) continue;
            V3 e = Sub(l->pos[b], l->pos[a]), side = Cross(e, n);
            double len = Len(side);
            if (!(len > 0)) continue;
            side = Mul(side, 1/len);
            QuadricPlane(&l->quadric[a], side, l->pos[a], weight*Dot(e, e));
            QuadricPlane(&l->quadric[b], side, l->pos[a], weight*Dot(e, e));
        }
    }

    // what the input shows inside each triangle: near its corners, where a turned corner normal is strongest
    for (int i = 0; i < l->triCount*SHADE_SAMPLES; i++) {
        int t = i/SHADE_SAMPLES;
        const int *p = &l->tri[t*3], *corner = &l->corner[t*3];
        Shade *sh = &l->shade[i];
        double n[3] = { 0 }, uv[2] = { 0 };
        for (int k = 0; k < 3; k++) {
            double w = k == i%SHADE_SAMPLES ? 2/3.0 : 1/6.0;
            sh->pos = Add(sh->pos, Mul(l->pos[p[k]], w));
            for (int j = 0; j < 3 && l->normal; j++) n[j] += w*l->normal[corner[k]][j];
            for (int j = 0; j < 2 && m->uvs; j++) uv[j] += w*At(m->uvs, m->uvStride, 2, corner[k])[j];
        }
        double len = sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]);
        for (int j = 0; j < 3 && len > 1e-6; j++) sh->normal[j] = (float)(n[j]/len);
        if (m->uvs) {
            const float *a = At(m->uvs, m->uvStride, 2, corner[0]), *b = At(m->uvs, m->uvStride, 2, corner[1]);
            const float *c = At(m->uvs, m->uvStride, 2, corner[2]);
            double inUv = fabs((double)(b[0] - a[0])*(c[1] - a[1]) - (double)(b[1] - a[1])*(c[0] - a[0]));
            double area = Len(FaceCross(l->pos[p[0]], l->pos[p[1]], l->pos[p[2]]));
            sh->uv[0] = (float)uv[0];
            sh->uv[1] = (float)uv[1];
            if (inUv > 1e-12) sh->uvLength = (float)sqrt(area/inUv);
        }
        l->sampleNext[l->posCount + i] = l->sampleHead[t];
        l->sampleHead[t] = l->posCount + i;
    }

    // connected parts and their sizes
    int *parent = malloc((size_t)verts*sizeof *parent);
    int *compAt = malloc((size_t)verts*sizeof *compAt);
    V3 *lo = NULL, *hi = NULL;
    double (*order)[3] = NULL;
    bool ok = parent && compAt;
    if (ok) {
        for (int i = 0; i < verts; i++) { parent[i] = i; compAt[i] = -1; }
        for (int t = 0; t < l->triCount; t++)
            for (int k = 1; k < 3; k++) parent[Root(parent, l->tri[t*3 + k])] = Root(parent, l->tri[t*3]);
        for (int t = 0; t < l->triCount; t++) {
            int r = Root(parent, l->tri[t*3]);
            if (compAt[r] < 0) compAt[r] = l->compCount++;
        }
        int n = l->compCount + 1;
        l->comp = calloc((size_t)n, sizeof *l->comp);
        l->compOrder = malloc((size_t)n*sizeof *l->compOrder);
        lo = malloc((size_t)n*sizeof *lo);
        hi = malloc((size_t)n*sizeof *hi);
        order = malloc((size_t)n*sizeof *order);
        ok = l->comp && l->compOrder && lo && hi && order;
    }
    if (ok) {
        for (int c = 0; c < l->compCount; c++) {
            l->comp[c].firstTri = -1;
            lo[c] = (V3){ DBL_MAX, DBL_MAX, DBL_MAX };
            hi[c] = (V3){ -DBL_MAX, -DBL_MAX, -DBL_MAX };
        }
        for (int t = l->triCount - 1; t >= 0; t--) {
            int c = compAt[Root(parent, l->tri[t*3])];
            l->compOf[t] = c;
            l->compNext[t] = l->comp[c].firstTri;
            l->comp[c].firstTri = t;
            l->comp[c].live++;
            l->comp[c].inputArea += Len(FaceCross(l->pos[l->tri[t*3]], l->pos[l->tri[t*3 + 1]], l->pos[l->tri[t*3 + 2]]));
            for (int k = 0; k < 3 && !l->comp[c].open; k++) {       // (an edge no other triangle shares)
                int a = l->tri[t*3 + k], b = l->tri[t*3 + (k + 1)%3], uses = 0;
                for (int o = l->head[a]; o >= 0; o = l->next[o]) uses += CornerIn(l, o/3, b) >= 0;
                l->comp[c].open = uses == 1;
            }
            for (int k = 0; k < 3; k++) {
                V3 p = l->pos[l->tri[t*3 + k]];
                lo[c] = (V3){ fmin(lo[c].x, p.x), fmin(lo[c].y, p.y), fmin(lo[c].z, p.z) };
                hi[c] = (V3){ fmax(hi[c].x, p.x), fmax(hi[c].y, p.y), fmax(hi[c].z, p.z) };
            }
        }
        l->compLive = l->compCount;
        for (int c = 0; c < l->compCount; c++) {
            l->comp[c].size = Len(Sub(hi[c], lo[c]));
            l->comp[c].area = l->comp[c].inputArea;
            // parts of one size leave in a scattered order, so foliage thins out evenly
            l->comp[c].tie = HashBytes(&c, sizeof c);
            order[c][0] = (float)l->comp[c].size;
            order[c][1] = l->comp[c].tie;
            order[c][2] = c;
        }
        qsort(order, (size_t)l->compCount, sizeof *order, CompareComponents);
        for (int c = 0; c < l->compCount; c++) l->compOrder[c] = (int)order[c][2];
    }
    free(parent); free(compAt); free(lo); free(hi); free(order);
    return ok;
}

static void Free(Lod *l)
{
    free(l->pos); free(l->quadric); free(l->corner); free(l->tri); free(l->next); free(l->head); free(l->dead);
    free(l->best); free(l->heapAt); free(l->mark); free(l->uses); free(l->sampleHead); free(l->sampleNext); free(l->compOf); free(l->compNext);
    free(l->comp); free(l->compOrder); free(l->heap); free(l->fan); free(l->around); free(l->samples);
    free(l->sampleTo); free(l->shade); free(l->normal); free(l->options); free(l->targets); free(l->deferred);
}

int ML_BuildLevels(const ML_Mesh *mesh, const ML_Options *opt, ML_Level *out, int maxLevels)
{
    if (!mesh || !out || mesh->vertexCount < 0 || mesh->indexCount < 0 || mesh->indexCount%3) return ML_ERR_INPUT;
    if (!mesh->indexCount) return 0;
    if (!mesh->positions || !mesh->indices || !mesh->vertexCount) return ML_ERR_INPUT;
    for (int i = 0; i < mesh->indexCount; i++)
        if (mesh->indices[i] >= (uint32_t)mesh->vertexCount) return ML_ERR_INPUT;

    ML_Options o = opt ? *opt : (ML_Options){ 0 };
    if (o.ratioCount <= 0) o = (ML_Options){ { 0.5f, 0.25f, 0.12f, 0.05f }, 4, o.minTriangles, o.maxError, o.normalAngle };
    if (o.ratioCount > ML_MAX_LEVELS) o.ratioCount = ML_MAX_LEVELS;
    if (o.minTriangles <= 0) o.minTriangles = 128;
    if (!(o.maxError > 0)) o.maxError = 0.15f;
    if (!(o.normalAngle > 0)) o.normalAngle = 2.0f;

    V3 lo = { DBL_MAX, DBL_MAX, DBL_MAX }, hi = { -DBL_MAX, -DBL_MAX, -DBL_MAX };
    for (int i = 0; i < mesh->vertexCount; i++) {
        const float *p = At(mesh->positions, mesh->positionStride, 3, i);
        if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) return ML_ERR_INPUT;
        lo = (V3){ fmin(lo.x, p[0]), fmin(lo.y, p[1]), fmin(lo.z, p[2]) };
        hi = (V3){ fmax(hi.x, p[0]), fmax(hi.y, p[1]), fmax(hi.z, p[2]) };
    }
    if (mesh->indexCount/3 < o.minTriangles || maxLevels <= 0) return 0;

    Lod l = { .mesh = mesh, .vertexCount = mesh->vertexCount };
    size_t verts = (size_t)mesh->vertexCount, tris = (size_t)mesh->indexCount/3;
    int *posOf = malloc(verts*sizeof *posOf), *wedgeOf = malloc(verts*sizeof *wedgeOf);
    int count = 0, result = ML_ERR_MEMORY;
    if (!posOf || !wedgeOf || !Weld(&l, posOf, wedgeOf, cos(o.normalAngle*3.14159265358979323846/180))) goto done;

    size_t n = (size_t)l.posCount;
    l.pos = malloc(n*sizeof *l.pos);
    l.quadric = calloc(n, sizeof *l.quadric);
    l.head = malloc(n*sizeof *l.head);
    l.best = malloc(n*sizeof *l.best);
    l.heap = malloc(n*sizeof *l.heap);
    l.heapAt = malloc(n*sizeof *l.heapAt);
    l.mark = calloc(n, sizeof *l.mark);
    l.uses = malloc(n*sizeof *l.uses);
    l.sampleNext = malloc((n + tris*SHADE_SAMPLES)*sizeof *l.sampleNext);
    l.shade = calloc(tris*SHADE_SAMPLES, sizeof *l.shade);
    l.corner = malloc(tris*3*sizeof *l.corner);
    l.tri = malloc(tris*3*sizeof *l.tri);
    l.next = malloc(tris*3*sizeof *l.next);
    l.dead = calloc(tris, sizeof *l.dead);
    l.sampleHead = malloc(tris*sizeof *l.sampleHead);
    l.compOf = malloc(tris*sizeof *l.compOf);
    l.compNext = malloc(tris*sizeof *l.compNext);
    if (!l.pos || !l.quadric || !l.head || !l.best || !l.heap || !l.heapAt || !l.mark || !l.uses || !l.sampleNext || !l.corner || !l.tri || !l.next
        || !l.dead || !l.sampleHead || !l.compOf || !l.compNext || !l.shade) goto done;
    if (mesh->normals) {
        l.normal = calloc(verts, sizeof *l.normal);
        if (!l.normal) goto done;
        for (int i = 0; i < mesh->vertexCount; i++) {
            const float *v = At(mesh->normals, mesh->normalStride, 3, i);
            double len = sqrt((double)v[0]*v[0] + (double)v[1]*v[1] + (double)v[2]*v[2]);
            for (int k = 0; k < 3 && len > 1e-6 && isfinite(len); k++) l.normal[i][k] = (float)(v[k]/len);
        }
    }

    V3 centre = Mul(Add(lo, hi), 0.5);
    for (int i = 0; i < mesh->vertexCount; i++) {
        const float *p = At(mesh->positions, mesh->positionStride, 3, i);
        l.pos[posOf[i]] = Sub((V3){ p[0], p[1], p[2] }, centre);
    }
    for (size_t i = 0; i < n; i++) l.head[i] = l.heapAt[i] = -1;
    l.errorLimit = o.maxError*Len(Sub(hi, lo));
    l.budget = l.errorLimit/BUDGET_ROUNDS;
    if (!Setup(&l, posOf, wedgeOf)) goto done;
    for (int i = 0; i < l.posCount && !l.failed; i++) Queue(&l, i, false);

    int previous = mesh->indexCount/3;
    for (int r = 0; r < o.ratioCount && count < maxLevels && !l.failed; r++) {
        int target = (int)((double)o.ratios[r]*(mesh->indexCount/3));
        Simplify(&l, target > 1 ? target : 1);
        if (l.failed) break;
        if (l.liveTris == 0 || (double)l.liveTris > 0.8*previous) {
            if (l.liveTris > target) break;     // nothing more is allowed
            continue;
        }
        ML_Level *level = &out[count];
        level->indices = malloc((size_t)l.liveTris*3*sizeof *level->indices);
        if (!level->indices) { l.failed = true; break; }
        level->indexCount = 0;
        for (int t = 0; t < l.triCount; t++) {
            if (l.dead[t]) continue;
            for (int k = 0; k < 3; k++) level->indices[level->indexCount++] = (unsigned)l.corner[t*3 + k];
        }
        level->error = (float)l.error;
        if ((double)level->error < l.error) level->error = nextafterf(level->error, FLT_MAX);
        count++;
        if (!CacheOrder(level->indices, level->indexCount, mesh->vertexCount)) l.failed = true;
        previous = l.liveTris;
    }
    if (!l.failed) result = count;
done:
    if (result < 0) ML_FreeLevels(out, count);
    free(posOf);
    free(wedgeOf);
    Free(&l);
    return result;
}

void ML_FreeLevels(ML_Level *levels, int count)
{
    for (int i = 0; i < count; i++) {
        free(levels[i].indices);
        levels[i] = (ML_Level){ 0 };
    }
}

float ML_SwitchDistance(float error, float pixels, float renderHeight, float fovyDeg)
{
    float span = 2.0f*tanf(fovyDeg*0.5f*3.14159265f/180.0f)*pixels;
    return span > 0.0f ? error*renderHeight/span : INFINITY;
}
