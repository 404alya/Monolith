// --tri-report: the triangles of a loaded map, counted as the runtime draws them (a merged
// material: only the faces no other box hides, MS_BoxTriangles; a model: its file's triangles per
// instance), so a map edit can be checked against a triangle budget. Format (version line first,
// sections most triangles first, distances in metres):
//   monolith-tri-report 1
//   map "<path>"
//   total boxes <n> box_triangles <t> models <n> model_triangles <t> triangles <t> ranges <n>
//   detail_distance <x> factor <MS_DETAIL_FACTOR>
//   viewpoint <i> "<name>" near <t> of <t> (<p>%) far_ranges <n>
//       (near: the triangles of the draw ranges within their draw distance of its eye; the rest may be in
//       far draws, the same triangles without those that look away; distance only, no frustum)
//   group "<name>" boxes <n> models <n> triangles <t> (<p>%)
//   material "<name>" boxes <n> triangles <t> (<p>%) draw_distance <auto|off|m> ranges <n> distance <min>..<max>
//   line <l> boxes <n> models <n> triangles <t> group "<name>" material "<name>"     (the first 60; a line
//                                       of an imported file: line <path>:<l>)
//   range <r> <merged|instanced|models> "<material or model file>" objects <n> triangles <t>
//         distance <m|always> far <yes|no> object <m> gone <m|never> bounds <x0 y0 z0 x1 y1 z1>
//         (at detail_distance 1: from `distance` on it may be drawn by a far draw, if it has one; object: how
//         large what it draws is; gone: where that is 1 pixel high, for 1080 rows and a 60 degree view)
//   shapes <n> shape_triangles <t>                             (only with shapes, after total; not in
//   shape <kind> "<material>" shapes <n> triangles <t>          the counts above: their own draws)
#include "trireport.h"
#include <math.h>

// Pixels per metre at 1 m: 1080 rows, 60 degrees
#define GONE_PIXELS (1080.0f / (2.0f * 0.57735027f))

// One row of a section: a name's counts
typedef struct { long long tris; int boxes, models, ranges; float dMin, dMax; } Count;

static const Count *sortRows;
static int ByTrianglesDesc(const void *a, const void *b)
{
    long long x = sortRows[*(const int *)a].tris, y = sortRows[*(const int *)b].tris;
    return x < y ? 1 : x > y ? -1 : (*(const int *)a > *(const int *)b) - (*(const int *)a < *(const int *)b);
}

// The indices 0..n-1 of rows, most triangles first (ties: index order); NULL when out of memory
static int *SortedRows(const Count *rows, int n)
{
    int *order = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    if (!order) return NULL;
    for (int i = 0; i < n; i++) order[i] = i;
    sortRows = rows;
    qsort(order, (size_t)n, sizeof(int), ByTrianglesDesc);
    return order;
}

static float Pct(long long part, long long whole) { return whole > 0 ? 100.0f * (float)part / (float)whole : 0.0f; }

// Distance from p to the nearest point of b
static float BoxDistance(Vector3 p, BoundingBox b)
{
    return Vector3Distance(p, Vector3Clamp(p, b.min, b.max));
}

// Whether object i of a kind is in the scene (a map with variations: `only` / `except` may leave it out:
// it draws nothing and the report doesn't count it)
static bool Present(const MS_Scene *s, const int *entities, int i)
{
    return !s->entityPresent || s->entityPresent[entities[i]];
}

bool WriteTriReport(const MS_Scene *s, const char *path, float detailDistance)
{
    int nr = MS_DrawRangeCount(s);
    // Line rows: one per (map-text file, line), file f's lines at rowBase[f] + line (one file: the line)
    int fileCount = MS_MapFileCount(s) > 0 ? MS_MapFileCount(s) : 1;
    int *rowBase = calloc((size_t)fileCount + 1, sizeof(int));
    if (!rowBase) return false;
    for (int i = 0; i < s->boxCount; i++) {
        const MS_Ref *R = &s->boxRefs[i];
        if (R->file >= 0 && R->file < fileCount && R->line > rowBase[R->file + 1]) rowBase[R->file + 1] = R->line;
    }
    for (int i = 0; i < s->modelCount; i++) {
        const MS_Ref *R = &s->models[i].ref;
        if (R->file >= 0 && R->file < fileCount && R->line > rowBase[R->file + 1]) rowBase[R->file + 1] = R->line;
    }
    for (int k = 1; k <= fileCount; k++) rowBase[k] += rowBase[k - 1] + 1;     // (max line + 1 rows per file)
    int maxLine = rowBase[fileCount] - 1;       // the last row
    // groups: [groupCount] = no group
    Count *groups = calloc((size_t)s->groupCount + 1, sizeof(Count));
    Count *mats = calloc((size_t)s->materialCount + 1, sizeof(Count));
    Count *lines = calloc((size_t)maxLine + 1, sizeof(Count));
    Count *ranges = calloc((size_t)(nr > 0 ? nr : 1), sizeof(Count));
    int *lineGroup = calloc((size_t)maxLine + 1, sizeof(int)), *lineMat = calloc((size_t)maxLine + 1, sizeof(int));
    MS_DrawRangeInfo *info = calloc((size_t)(nr > 0 ? nr : 1), sizeof(MS_DrawRangeInfo));
    FILE *f = NULL;
    bool ok = groups && mats && lines && ranges && lineGroup && lineMat && info;
    for (int r = 0; ok && r < nr; r++) ok = MS_GetDrawRange(s, r, &info[r]);
    if (ok) f = fopen(path, "w");
    ok = ok && f;

    // Per object into its group, material and line; per range its triangles and distance
    long long boxTris = 0, modelTris = 0, rangeTris = 0;
    int boxCount = 0, modelCount = 0, shapeCount = 0, shapesPresent = 0;
    for (int i = 0; i < s->shapeCount; i++) shapesPresent += Present(s, s->shapeEntities, i);
    for (int i = 0; ok && i < s->boxCount; i++) {
        const MS_Ref *R = &s->boxRefs[i];
        if (!Present(s, s->boxEntities, i)) continue;
        boxCount++;
        long long t = MS_BoxTriangles(s, i);
        int g = R->group >= 0 && R->group < s->groupCount ? R->group : s->groupCount;
        groups[g].tris += t; groups[g].boxes++;
        if (R->material >= 0 && R->material < s->materialCount) { mats[R->material].tris += t; mats[R->material].boxes++; }
        int row = R->line > 0 && R->file >= 0 && R->file < fileCount ? rowBase[R->file] + R->line : -1;
        if (row >= 0) { lines[row].tris += t; lines[row].boxes++; lineGroup[row] = g; lineMat[row] = R->material; }
        boxTris += t;
    }
    for (int i = 0; ok && i < s->modelCount; i++) {
        const MS_ModelInstance *M = &s->models[i];
        if (!Present(s, s->modelEntities, i)) continue;
        modelCount++;
        long long t = s->modelFiles[M->file].triangleCount;
        int g = M->ref.group >= 0 && M->ref.group < s->groupCount ? M->ref.group : s->groupCount;
        groups[g].tris += t; groups[g].models++;
        const MS_Ref *R = &M->ref;
        int row = R->line > 0 && R->file >= 0 && R->file < fileCount ? rowBase[R->file] + R->line : -1;
        if (row >= 0) { lines[row].tris += t; lines[row].models++; lineGroup[row] = g; lineMat[row] = -1; }
        modelTris += t;
    }
    for (int m = 0; m < s->materialCount && mats; m++) { mats[m].dMin = INFINITY; mats[m].dMax = 0.0f; }
    for (int r = 0; ok && r < nr; r++) {
        ranges[r].tris = info[r].triangles;
        rangeTris += info[r].triangles;
        int m = info[r].kind != MS_DRAW_MODELS ? info[r].material : -1;
        if (m >= 0 && m < s->materialCount) {
            mats[m].ranges++;
            mats[m].dMin = fminf(mats[m].dMin, info[r].drawDistance);
            mats[m].dMax = fmaxf(mats[m].dMax, info[r].drawDistance);
        }
    }
    long long total = boxTris + modelTris;

    if (ok) {
        fprintf(f, "monolith-tri-report 1\nmap \"%s\"\n", s->path);
        fprintf(f, "total boxes %d box_triangles %lld models %d model_triangles %lld triangles %lld ranges %d\n",
                boxCount, boxTris, modelCount, modelTris, total, nr);
        // (the ranges' sum is the same count: a mismatch means this report is wrong)
        if (rangeTris != total) fprintf(f, "warning: the draw ranges hold %lld triangles\n", rangeTris);
        fprintf(f, "detail_distance %g factor %g\n", detailDistance, MS_DETAIL_FACTOR);
        // Shapes (their own instanced draws, not in the ranges): one row per (kind, material), kinds in
        // order, then materials (a map without shapes reports as before)
        Count *shapeRows = shapesPresent > 0 ? calloc((size_t)MS_SHAPE_KIND_COUNT * (size_t)s->materialCount, sizeof(Count)) : NULL;
        ok = shapesPresent == 0 || shapeRows;
        if (ok && shapesPresent > 0) {
            long long shapeTris = 0;
            for (int i = 0; i < s->shapeCount; i++) {
                if (!Present(s, s->shapeEntities, i)) continue;
                shapeCount++;
                Count *C = &shapeRows[s->shapes[i].kind * s->materialCount + s->shapes[i].ref.material];
                C->tris += MS_ShapeTriangles(s, i);
                C->boxes++;
                shapeTris += MS_ShapeTriangles(s, i);
            }
            fprintf(f, "shapes %d shape_triangles %lld\n", shapeCount, shapeTris);
            for (int k = 0; k < MS_SHAPE_KIND_COUNT * s->materialCount; k++)
                if (shapeRows[k].boxes > 0)
                    fprintf(f, "shape %s \"%s\" shapes %d triangles %lld\n", MsgNameOr(MS_ShapeKindName((MS_ShapeKind)(k / s->materialCount))),
                            s->materials[k % s->materialCount].name, shapeRows[k].boxes, shapeRows[k].tris);
        }
        free(shapeRows);

        for (int v = 0; v < s->viewpointCount; v++) {
            const MS_Viewpoint *V = &s->viewpoints[v];
            long long drawn = 0;
            int far = 0;
            for (int r = 0; r < nr; r++) {
                float limit = info[r].drawDistance * detailDistance;
                bool near = !(detailDistance > 0.0f) || !isfinite(limit) || BoxDistance(V->eye, info[r].bounds) <= limit;
                if (near) drawn += info[r].triangles;
                else far++;
            }
            fprintf(f, "viewpoint %d \"%s\" near %lld of %lld (%.1f%%) far_ranges %d\n", v + 1, V->name, drawn, rangeTris,
                    Pct(drawn, rangeTris), far);
        }

        int *order = SortedRows(groups, s->groupCount + 1);
        ok = order != NULL;
        for (int k = 0; ok && k <= s->groupCount; k++) {
            int g = order[k];
            if (groups[g].boxes + groups[g].models == 0) continue;
            fprintf(f, "group \"%s\" boxes %d models %d triangles %lld (%.1f%%)\n", g < s->groupCount ? s->groups[g] : "",
                    groups[g].boxes, groups[g].models, groups[g].tris, Pct(groups[g].tris, total));
        }
        free(order);

        order = ok ? SortedRows(mats, s->materialCount) : NULL;
        ok = order != NULL;
        for (int k = 0; ok && k < s->materialCount; k++) {
            int m = order[k];
            const Count *C = &mats[m];
            if (C->boxes == 0) continue;
            float dd = s->materials[m].drawDistance;
            fprintf(f, "material \"%s\" boxes %d triangles %lld (%.1f%%) draw_distance ", s->materials[m].name, C->boxes,
                    C->tris, Pct(C->tris, total));
            if (dd < 0.0f) fprintf(f, "off");
            else if (dd > 0.0f) fprintf(f, "%g", dd);
            else fprintf(f, "auto");
            fprintf(f, " ranges %d distance %.0f..%.0f\n", C->ranges, C->ranges ? C->dMin : 0.0f, C->ranges ? C->dMax : 0.0f);
        }
        free(order);

        order = ok ? SortedRows(lines, maxLine + 1) : NULL;
        ok = order != NULL;
        for (int k = 0; ok && k < 60 && k <= maxLine; k++) {
            int l = order[k];
            if (lines[l].boxes + lines[l].models == 0) break;
            int g = lineGroup[l], m = lineMat[l], file = 0;
            while (file + 1 < fileCount && l >= rowBase[file + 1]) file++;
            // (a line of an imported file: "line parts/a.map:12", as the dumps write it)
            const MS_MapFile *F = file > 0 ? MS_MapFileAt(s, file) : NULL;
            if (F) fprintf(f, "line %s:%d", F->path, l - rowBase[file]);
            else fprintf(f, "line %d", l - rowBase[file]);
            fprintf(f, " boxes %d models %d triangles %lld group \"%s\" material \"%s\"\n", lines[l].boxes,
                    lines[l].models, lines[l].tris, g < s->groupCount ? s->groups[g] : "",
                    m >= 0 && m < s->materialCount ? s->materials[m].name : "");
        }
        free(order);

        order = ok ? SortedRows(ranges, nr) : NULL;
        ok = order != NULL;
        static const char *const KIND[] = { "merged", "instanced", "models" };
        for (int k = 0; ok && k < nr; k++) {
            const MS_DrawRangeInfo *I = &info[order[k]];
            const char *name = I->kind == MS_DRAW_MODELS ? s->modelFiles[I->modelFile].path : s->materials[I->material].name;
            BoundingBox b = I->bounds;
            fprintf(f, "range %d %s \"%s\" objects %d triangles %lld distance ", order[k], KIND[I->kind], name,
                    I->objectCount, I->triangles);
            if (isfinite(I->drawDistance)) fprintf(f, "%.0f", I->drawDistance);
            else fprintf(f, "always");
            fprintf(f, " far %s object %.2f gone ", I->farDraw ? "yes" : "no", isfinite(I->objectSize) ? I->objectSize : 0.0f);
            if (isfinite(I->objectSize)) fprintf(f, "%.0f", I->objectSize * GONE_PIXELS);
            else fprintf(f, "never");
            fprintf(f, " bounds %.2f %.2f %.2f %.2f %.2f %.2f\n", b.min.x, b.min.y, b.min.z, b.max.x, b.max.y, b.max.z);
        }
        free(order);
    }

    bool written = f && fclose(f) == 0;
    free(groups); free(mats); free(lines); free(ranges); free(lineGroup); free(lineMat); free(info); free(rowBase);
    return ok && written;
}
