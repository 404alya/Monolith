// --dump-scene, --dump-scene-diff, --dump-entities, --dump-boxes, --dump-collision: everything a map
// produces, one item per line, so map diffs stay checkable (diff two dumps). Geometry floats are C hex
// floats (%a, exact). The diff form leaves out everything that shifts when lines are inserted or removed
// above (indices, map lines) and refers by name instead. A map with variations is dumped as the scene of
// its variation lists it: the objects `only` / `except` leave out are left out, every index counted over
// the rest (the flattened text's numbering).
// Reference: docs/code/dumpscene.md (every line of each format)
#include "dumpscene.h"

static void Hex3(FILE *f, Vector3 v) { fprintf(f, " %a %a %a", v.x, v.y, v.z); }
static void HexBox(FILE *f, BoundingBox b) { Hex3(f, b.min); Hex3(f, b.max); }

// Index prefix (" <i>") and "line <l> " only in the plain dump
static void Index(FILE *f, bool diff, int i) { if (!diff) fprintf(f, " %d", i); }

// " line <l>" for a line of the main map file (file 0: every dump of a map without imports stays as
// it was), " line <path>:<l>" for a line of an imported file (its package-relative path)
static void Line(FILE *f, const MS_Scene *s, bool diff, int file, int line)
{
    if (diff) return;
    const MS_MapFile *F = file > 0 ? MS_MapFileAt(s, file) : NULL;
    if (F) fprintf(f, " line %s:%d", F->path, line);
    else fprintf(f, " line %d", line);
}

static void GroupRef(FILE *f, const MS_Scene *s, bool diff, int g)
{
    if (!diff) fprintf(f, " group %d", g);
    else fprintf(f, " group \"%s\"", g >= 0 && g < s->groupCount ? s->groups[g] : "");
}

// --- The present scene's numbering (a map with variations: what `only` / `except` leave out has no
// number; a map without them: every index as it is)

// Per kind, an object's index among the present ones (-1: left out); the model files numbered by
// their first use by a present model; the colliders and units renumbered over the present objects
typedef struct {
    int *box, *model, *light, *barrier, *shape, *fogBank, *probe, *entity, *file, *movable;
    int boxes, models, lights, barriers, shapes, fogBanks, probes, entities, files, movables, colliders;
    int colliderShift;          // model colliders: their index minus this (the boxes left out before them)
    int shapeColliders;         // the present shapes' first collider
} View;

static void ViewFree(View *v)
{
    free(v->box);
    free(v->model);
    free(v->light);
    free(v->barrier);
    free(v->shape);
    free(v->fogBank);
    free(v->probe);
    free(v->entity);
    free(v->file);
    free(v->movable);
}

// The numbering of one kind: present ones counted in order (present NULL: all)
static int *ViewKind(int n, const int *entities, const bool *present, int *count)
{
    int *m = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    if (!m) return NULL;
    *count = 0;
    for (int i = 0; i < n; i++) m[i] = !present || present[entities[i]] ? (*count)++ : -1;
    return m;
}

static bool ViewBuild(const MS_Scene *s, View *v)
{
    *v = (View){ 0 };
    const bool *pr = s->variationCount > 1 ? s->entityPresent : NULL;
    v->box = ViewKind(s->boxCount, s->boxEntities, pr, &v->boxes);
    v->model = ViewKind(s->modelCount, s->modelEntities, pr, &v->models);
    v->light = ViewKind(s->lightCount, s->lightEntities, pr, &v->lights);
    v->barrier = ViewKind(s->barrierCount, s->barrierEntities, pr, &v->barriers);
    v->shape = ViewKind(s->shapeCount, s->shapeEntities, pr, &v->shapes);
    v->fogBank = ViewKind(s->fogBankCount, s->fogBankEntities, pr, &v->fogBanks);
    v->probe = ViewKind(s->probeCount, s->probeEntities, pr, &v->probes);
    v->entity = malloc(sizeof(int) * (size_t)(s->entityCount > 0 ? s->entityCount : 1));
    v->file = malloc(sizeof(int) * (size_t)(s->modelFileCount > 0 ? s->modelFileCount : 1));
    v->movable = malloc(sizeof(int) * (size_t)(s->movableCount > 0 ? s->movableCount : 1));
    if (!v->box || !v->model || !v->light || !v->barrier || !v->shape || !v->fogBank || !v->probe || !v->entity || !v->file || !v->movable) {
        ViewFree(v);
        return false;
    }
    for (int e = 0; e < s->entityCount; e++) v->entity[e] = !pr || pr[e] ? v->entities++ : -1;
    // Model files: a map with variations lists those its present models use, in the order of their first
    // use (the flattened text's order); else every file as it is
    for (int k = 0; k < s->modelFileCount; k++) v->file[k] = s->variationCount > 1 ? -1 : k;
    v->files = s->variationCount > 1 ? 0 : s->modelFileCount;
    for (int i = 0; s->variationCount > 1 && i < s->modelCount; i++)
        if (v->model[i] >= 0 && v->file[s->models[i].file] < 0) v->file[s->models[i].file] = v->files++;
    // Units: those with a present object (a unit's objects are one line's copy: all there or none)
    for (int m = 0; m < s->movableCount; m++) {
        const MS_Movable *M = &s->movables[m];
        bool any = !pr;
        for (int k = 0; k < M->entityCount && !any; k++) any = pr[s->movableEntityList[M->entityFirst + k]];
        v->movable[m] = any ? v->movables++ : -1;
    }
    // Colliders: the present boxes, every model collider (a model left out has none), the present
    // shapes, the present barriers
    v->colliderShift = s->boxCount - v->boxes;
    int modelColliders = s->shapeColliderFirst - s->boxCount;
    v->shapeColliders = v->boxes + modelColliders;
    v->colliders = v->boxes + modelColliders + v->shapes + v->barriers;
    return true;
}

// Collider c's number in the present scene (-1: a left-out object's)
static int ViewCollider(const MS_Scene *s, const View *v, int c)
{
    if (c < 0) return -1;
    if (c < s->boxCount) return v->box[c];
    if (c < s->shapeColliderFirst) return c - v->colliderShift;
    if (c < s->barrierColliderFirst) {
        int i = v->shape[c - s->shapeColliderFirst];
        return i < 0 ? -1 : v->shapeColliders + i;
    }
    int i = v->barrier[c - s->barrierColliderFirst];
    return i < 0 ? -1 : v->shapeColliders + v->shapes + i;
}

// Whether the map has pivot data (a written pivot, `movable`, a group id or pivot): only then do the
// dumps print pivots, groups' records and units, so every other map's dumps stay as they were. Over
// the present scene (a unit or pivot of a left-out line counts as the flattened text would)
static bool PivotData(const MS_Scene *s, const View *v)
{
    if (v->movables > 0) return true;
    for (int g = 0; g < s->groupRecordCount; g++)
        if (s->groupRecords[g].id || s->groupRecords[g].pivot.written) return true;
    for (int e = 0; e < s->entityCount; e++)
        if (v->entity[e] >= 0 && s->entityPivots[e].written) return true;
    return false;
}

// " <form words> <x y z>": how the pivot is written (`point` for `pivot x y z`, `default` when not)
// and its resolved world point
static void Pivot(FILE *f, const MS_Pivot *p)
{
    fprintf(f, " %s", MsgNameOr(MS_PivotFormName((MS_PivotForm)p->form)));
    if (p->form >= MS_PIVOT_FACE)
        for (int a = 0; a < 3; a++)
            if (p->sign[a]) fprintf(f, " %c%c", p->sign[a] > 0 ? '+' : '-', 'x' + a);
    Hex3(f, p->point);
}

// " pivot …" / " movable <m>" after an object of the scene dump whose line writes them (entity e)
static void ObjectPivot(FILE *f, const MS_Scene *s, const View *v, bool diff, int e)
{
    if (e < 0) return;
    const MS_Pivot *p = &s->entityPivots[e];
    if (p->written) {
        fprintf(f, " pivot");
        Pivot(f, p);
    }
    int m = s->entityMovables[e];
    if (m >= 0 && s->movables[m].group < 0) {
        if (diff) fprintf(f, " movable");
        else fprintf(f, " movable %d", v->movable[m]);
    }
}

static void MaterialRef(FILE *f, const MS_Scene *s, bool diff, const char *key, int m)
{
    if (!diff) fprintf(f, " %s %d", key, m);
    else if (m >= 0 && m < s->materialCount) fprintf(f, " %s \"%s\"", key, s->materials[m].name);
    else fprintf(f, " %s -", key);
}

bool DumpBoxes(const MS_Scene *s, const char *path)
{
    View v;
    if (!ViewBuild(s, &v)) return false;
    FILE *f = fopen(path, "w");
    if (!f) { ViewFree(&v); return false; }
    for (int i = 0; i < s->boxCount; i++) {
        if (v.box[i] < 0) continue;
        BoundingBox b = s->boxes[i];
        fprintf(f, "%a %a %a %a %a %a", b.min.x, b.min.y, b.min.z, b.max.x, b.max.y, b.max.z);
        if (s->boxTurned && s->boxTurned[i] >= 0) {     // a turned box: its AABB, then its rotation and shape
            const MS_TurnedBox *t = &s->turnedBoxes[s->boxTurned[i]];
            fprintf(f, " rot %a %a %a center %a %a %a size %a %a %a", t->rotationDeg.x, t->rotationDeg.y, t->rotationDeg.z,
                    t->center.x, t->center.y, t->center.z, t->size.x, t->size.y, t->size.z);
        }
        fputc('\n', f);
    }
    ViewFree(&v);
    return fclose(f) == 0;
}

bool DumpScene(const MS_Scene *s, const char *path, bool diff, bool variation)
{
    View v;
    if (!ViewBuild(s, &v)) return false;
    FILE *f = fopen(path, "w");
    if (!f) { ViewFree(&v); return false; }
    static const char *const ORIGIN[] = { "model", "bottom", "center" };
    static const char *const COLLIDE[] = { "aabb", "none", "box" };
    static const char *const LIGHT[] = { "dir", "spot", "point" };
    fprintf(f, "monolith-scene-dump 1%s\nmap \"%s\" format %d\n", diff ? " diff" : "", s->path, s->formatVersion);
    bool pv = PivotData(s, &v);
    int turned = 0;
    for (int i = 0; s->boxTurned && i < s->boxCount; i++) turned += v.box[i] >= 0 && s->boxTurned[i] >= 0;
    fprintf(f, "counts boxes %d models %d modelFiles %d materials %d lights %d groups %d colliders %d", v.boxes,
            v.models, v.files, s->materialCount, v.lights, s->groupCount, v.colliders);
    if (turned > 0) fprintf(f, " turned %d", turned);                  // (only when the map has turned boxes)
    if (v.barriers > 0) fprintf(f, " barriers %d", v.barriers);        // (only when it has barriers)
    if (v.shapes > 0) fprintf(f, " shapes %d", v.shapes);              // (only when it has shapes)
    if (v.fogBanks > 0) fprintf(f, " fogbanks %d", v.fogBanks);        // (only when it has fog banks)
    if (v.probes > 0) fprintf(f, " probes %d", v.probes);              // (only when it has probes)
    if (pv) fprintf(f, " grouprecs %d movables %d", s->groupRecordCount, v.movables);   // (only with pivot data)
    if (s->variationCount > 1 && !variation) fprintf(f, " variations %d", s->variationCount);  // (only with variations)
    fprintf(f, "\n");
    for (int i = 0; i < s->groupCount; i++) {
        fprintf(f, "group");
        Index(f, diff, i);
        fprintf(f, " \"%s\"\n", s->groups[i]);
    }
    for (int i = 0; i < s->boxCount; i++) {
        if (v.box[i] < 0) continue;
        fprintf(f, "box");
        Index(f, diff, v.box[i]);
        HexBox(f, s->boxes[i]);
        Line(f, s, diff, s->boxRefs[i].file, s->boxRefs[i].line);
        GroupRef(f, s, diff, s->boxRefs[i].group);
        MaterialRef(f, s, diff, "material", s->boxRefs[i].material);
        if (s->boxTurned && s->boxTurned[i] >= 0) {
            const MS_TurnedBox *t = &s->turnedBoxes[s->boxTurned[i]];
            fprintf(f, " rot");
            Hex3(f, t->rotationDeg);
            fprintf(f, " center");
            Hex3(f, t->center);
            fprintf(f, " size");
            Hex3(f, t->size);
        }
        if (pv) ObjectPivot(f, s, &v, diff, s->boxEntities[i]);
        fprintf(f, "\n");
    }
    // (the files in their present numbering: a map with variations lists those its present models use)
    for (int n = 0; n < v.files; n++) {
        int i = 0;
        while (v.file[i] != n) i++;
        const MS_ModelFile *F = &s->modelFiles[i];
        fprintf(f, "modelfile");
        Index(f, diff, n);
        fprintf(f, " \"%s\" loaded %s meshes %d triangles %d materials %d bounds", F->path,
                F->loaded ? "yes" : "no", F->model.meshCount, F->triangleCount, F->model.materialCount);
        HexBox(f, F->bounds);
        fprintf(f, "  # size %.4f %.4f %.4f\n", F->bounds.max.x - F->bounds.min.x, F->bounds.max.y - F->bounds.min.y,
                F->bounds.max.z - F->bounds.min.z);
    }
    for (int i = 0; i < s->modelCount; i++) {
        if (v.model[i] < 0) continue;
        const MS_ModelInstance *M = &s->models[i];
        fprintf(f, "model");
        Index(f, diff, v.model[i]);
        if (diff) fprintf(f, " file \"%s\"", s->modelFiles[M->file].path);
        else fprintf(f, " file %d", v.file[M->file]);
        Line(f, s, diff, M->ref.file, M->ref.line);
        GroupRef(f, s, diff, M->ref.group);
        MaterialRef(f, s, diff, "material", M->ref.material);
        fprintf(f, " origin %s collide %s shadow %s position", ORIGIN[M->origin % 3], COLLIDE[M->collide % 3],
                M->castShadow ? "on" : "off");
        Hex3(f, M->position);
        fprintf(f, " rotationDeg"); Hex3(f, M->rotationDeg);
        fprintf(f, " scale"); Hex3(f, M->scale);
        fprintf(f, " translation"); Hex3(f, M->translation);
        fprintf(f, " rotation %a %a %a %a bounds", M->rotation.x, M->rotation.y, M->rotation.z, M->rotation.w);
        HexBox(f, M->bounds);
        if (diff) fprintf(f, " colliders %d slots", M->colliderCount);
        else fprintf(f, " colliders %d %d slots", M->colliderFirst - v.colliderShift, M->colliderCount);
        if (M->slotCount == 0) fprintf(f, " -");
        for (int k = 0; k < M->slotCount; k++) {
            const MS_SlotMaterial *sl = &s->modelSlots[M->slotFirst + k];
            if (diff && sl->material >= 0 && sl->material < s->materialCount)
                fprintf(f, "%s%d=\"%s\"", k ? "," : " ", sl->slot, s->materials[sl->material].name);
            else fprintf(f, "%s%d=%d", k ? "," : " ", sl->slot, sl->material);
        }
        if (pv) ObjectPivot(f, s, &v, diff, s->modelEntities[i]);
        fprintf(f, "  # %s at %.3f %.3f %.3f, bounds %.3f %.3f %.3f .. %.3f %.3f %.3f\n", s->modelFiles[M->file].path,
                M->translation.x, M->translation.y, M->translation.z, M->bounds.min.x, M->bounds.min.y, M->bounds.min.z,
                M->bounds.max.x, M->bounds.max.y, M->bounds.max.z);
    }
    for (int i = s->boxCount; i < s->shapeColliderFirst; i++) {       // (the model colliders; shapes, barriers below)
        fprintf(f, "collider");
        Index(f, diff, i - v.colliderShift);
        HexBox(f, s->colliders[i]);
        fprintf(f, "\n");
    }
    for (int i = 0; i < s->materialCount; i++) {
        const MS_Material *m = &s->materials[i];
        fprintf(f, "material");
        Index(f, diff, i);
        fprintf(f, " \"%s\"", m->name);
        Line(f, s, diff, m->file, m->line);
        fprintf(f, " shader \"%s\" unlit %s", m->shader ? m->shader : "", m->material.unlit ? "on" : "off");
        // (only when set, so the dumps of maps without the key stay as they were)
        if (m->drawDistance < 0.0f) fprintf(f, " draw_distance off");
        else if (m->drawDistance > 0.0f) fprintf(f, " draw_distance %a", m->drawDistance);
        if (m->noCollide) fprintf(f, " collide off");
        if (m->noShadow) fprintf(f, " shadow off");
        fprintf(f, "\n");
    }
    for (int i = 0; i < s->lightCount; i++) {
        if (v.light[i] < 0) continue;
        const R3D_Light *L = &s->lights[i].light;
        fprintf(f, "light");
        Index(f, diff, v.light[i]);
        fprintf(f, " %s", LIGHT[L->type % 3]);
        Line(f, s, diff, s->lights[i].ref.file, s->lights[i].ref.line);
        fprintf(f, " position");
        Hex3(f, L->position);
        fprintf(f, " direction"); Hex3(f, L->direction);
        fprintf(f, " color %d %d %d energy %a range %a shadow %s", L->color.r, L->color.g, L->color.b, L->energy, L->range,
                s->lights[i].shadow ? "on" : "off");
        // Only when the map sets them, so dumps of maps without them stay as they were
        if (s->lights[i].depthBias >= 0.0f) fprintf(f, " depthBias %a", s->lights[i].depthBias);
        if (s->lights[i].slopeBias >= 0.0f) fprintf(f, " slopeBias %a", s->lights[i].slopeBias);
        if (s->lights[i].clip) { fprintf(f, " clip"); Hex3(f, s->lights[i].clipBox.min); Hex3(f, s->lights[i].clipBox.max); }
        fprintf(f, "\n");
    }
    fprintf(f, "sun direction");
    Hex3(f, s->sun.light.direction);
    fprintf(f, " energy %a range %a shadow %s enabled %s\n", s->sun.light.energy, s->sun.light.range,
            s->sun.shadow ? "on" : "off", s->sun.enabled ? "on" : "off");
    // The `fogzone` lines, each with only the keys it gives (a map without zones dumps as before)
    for (int i = 0; i < s->fogZoneCount; i++) {
        const MS_FogZone *z = &s->fogZones[i];
        fprintf(f, "fogzone");
        Index(f, diff, i);
        HexBox(f, z->box);
        fprintf(f, " fade %a", z->fade);
        if (z->set & MS_FOGZONE_DENSITY) fprintf(f, " fog.density %a", z->density);
        if (z->set & MS_FOGZONE_COLOR) fprintf(f, " fog.color %d %d %d %d", z->color.r, z->color.g, z->color.b, z->color.a);
        if (z->set & MS_FOGZONE_START) fprintf(f, " fog.start %a", z->start);
        if (z->set & MS_FOGZONE_END) fprintf(f, " fog.end %a", z->end);
        if (z->set & MS_FOGZONE_SKYAFFECT) fprintf(f, " fog.skyAffect %a", z->skyAffect);
        if (z->set & MS_FOGZONE_SUNCOLOR)
            fprintf(f, " sun.color %d %d %d %d", z->sunColor.r, z->sunColor.g, z->sunColor.b, z->sunColor.a);
        if (z->set & MS_FOGZONE_SUNENERGY) fprintf(f, " sun.energy %a", z->sunEnergy);
        fprintf(f, "\n");
    }
    // The `fogbank` lines' copies (a map without banks dumps as before)
    for (int i = 0; i < s->fogBankCount; i++) {
        if (v.fogBank[i] < 0) continue;
        const MS_FogBank *b = &s->fogBanks[i];
        fprintf(f, "fogbank");
        Index(f, diff, v.fogBank[i]);
        fprintf(f, " position");
        Hex3(f, b->position);
        fprintf(f, " size");
        Hex3(f, b->size);
        fprintf(f, " rot");
        Hex3(f, b->rotationDeg);
        fprintf(f, " density %a color %d %d %d soft %a noise %a %a drift", b->density, b->color.r, b->color.g, b->color.b,
                b->softness, b->noise, b->noiseSize);
        Hex3(f, b->drift);
        Line(f, s, diff, b->ref.file, b->ref.line);
        GroupRef(f, s, diff, b->ref.group);
        if (pv) ObjectPivot(f, s, &v, diff, s->fogBankEntities[i]);
        fprintf(f, "\n");
    }
    // The `probe` lines' copies
    for (int i = 0; i < s->probeCount; i++) {
        if (v.probe[i] < 0) continue;
        const MS_Probe *b = &s->probes[i];
        fprintf(f, "probe");
        Index(f, diff, v.probe[i]);
        fprintf(f, " position");
        Hex3(f, b->position);
        fprintf(f, " size");
        Hex3(f, b->size);
        fprintf(f, " rot");
        Hex3(f, b->rotationDeg);
        fprintf(f, " eye");
        Hex3(f, b->eye);
        fprintf(f, " fade %a", b->fade);
        Line(f, s, diff, b->ref.file, b->ref.line);
        GroupRef(f, s, diff, b->ref.group);
        if (pv) ObjectPivot(f, s, &v, diff, s->probeEntities[i]);
        fprintf(f, "\n");
    }
    // The `barrier` lines' copies: world AABB (= its collider), source, and a turned one's shape
    // (a map without barriers dumps as before)
    for (int i = 0; i < s->barrierCount; i++) {
        if (v.barrier[i] < 0) continue;
        const MS_Barrier *b = &s->barriers[i];
        fprintf(f, "barrier");
        Index(f, diff, v.barrier[i]);
        HexBox(f, b->box);
        Line(f, s, diff, b->ref.file, b->ref.line);
        GroupRef(f, s, diff, b->ref.group);
        if (b->turned) {
            fprintf(f, " rot");
            Hex3(f, b->shape.rotationDeg);
            fprintf(f, " center");
            Hex3(f, b->shape.center);
            fprintf(f, " size");
            Hex3(f, b->shape.size);
        }
        if (pv) ObjectPivot(f, s, &v, diff, s->barrierEntities[i]);
        fprintf(f, "\n");
    }
    // The `shape` lines' copies: kind, centre, size, a turned one's rotation, world AABB (= its
    // collider), source, group, material (a map without shapes dumps as before)
    for (int i = 0; i < s->shapeCount; i++) {
        if (v.shape[i] < 0) continue;
        const MS_Shape *sh = &s->shapes[i];
        fprintf(f, "shape");
        Index(f, diff, v.shape[i]);
        fprintf(f, " %s center", MsgNameOr(MS_ShapeKindName(sh->kind)));
        Hex3(f, sh->shape.center);
        fprintf(f, " size");
        Hex3(f, sh->shape.size);
        if (sh->turned) {
            fprintf(f, " rot");
            Hex3(f, sh->shape.rotationDeg);
        }
        fprintf(f, " bounds");
        HexBox(f, sh->box);
        Line(f, s, diff, sh->ref.file, sh->ref.line);
        GroupRef(f, s, diff, sh->ref.group);
        MaterialRef(f, s, diff, "material", sh->ref.material);
        if (pv) ObjectPivot(f, s, &v, diff, s->shapeEntities[i]);
        fprintf(f, "\n");
    }
    // The `note` lines (editor-only text; a compiled map has none, a map without notes dumps as
    // before): text, point, the keys it writes, id, source, group
    for (int i = 0; i < s->noteCount; i++) {
        const MS_Note *n = &s->notes[i];
        fprintf(f, "note");
        Index(f, diff, i);
        fprintf(f, " \"%s\" point", n->text);
        Hex3(f, n->point);
        if (n->size) fprintf(f, " size %d", n->size);
        if (n->color.a) fprintf(f, " color %d %d %d", n->color.r, n->color.g, n->color.b);
        if (n->id) fprintf(f, " id %d", n->id);
        Line(f, s, diff, n->file, n->line);
        GroupRef(f, s, diff, n->group);
        fprintf(f, "\n");
    }
    // The groups (one record per name) and the movable units, only with pivot data
    for (int g = 0; pv && g < s->groupRecordCount; g++) {
        const MS_Group *G = &s->groupRecords[g];
        int present = 0;
        for (int k = 0; k < G->entityCount; k++) present += v.entity[s->groupEntityList[G->entityFirst + k]] >= 0;
        fprintf(f, "grouprec");
        Index(f, diff, g);
        fprintf(f, " \"%s\"", G->name);
        if (G->id) fprintf(f, " id %d", G->id);
        else fprintf(f, " id -");
        fprintf(f, " pivot");
        Pivot(f, &G->pivot);
        fprintf(f, " bounds");
        HexBox(f, G->bounds);
        fprintf(f, " entities %d\n", present);
    }
    for (int m = 0; pv && m < s->movableCount; m++) {
        if (v.movable[m] < 0) continue;
        const MS_Movable *M = &s->movables[m];
        fprintf(f, "movable");
        Index(f, diff, v.movable[m]);
        if (M->group < 0) fprintf(f, " group -");
        else if (diff) fprintf(f, " group \"%s\"", s->groupRecords[M->group].name);
        else fprintf(f, " group %d", M->group);
        fprintf(f, " pivot");
        Hex3(f, M->pivot);
        fprintf(f, " bounds");
        HexBox(f, M->restBounds);
        fprintf(f, " entities %d", M->entityCount);
        if (!diff) {
            const MS_Source *src = &s->entitySources[s->movableEntityList[M->entityFirst]];
            Line(f, s, diff, src->file, src->line);
            fprintf(f, " copy %d", src->copy);
        }
        fprintf(f, "\n");
    }
    // The variation data (a map with variations, dumped without --variation)
    if (s->variationCount > 1 && !variation) MS_DumpVariations(s, f, diff);
    ViewFree(&v);
    return fclose(f) == 0;
}

// What differs about entity e in any variation (MS_VARIES_* bits, 0 for a map without variations)
static unsigned int VariesAny(const MS_Scene *s, int e)
{
    unsigned int bits = 0;
    for (int k = 1; k < s->variationCount; k++) bits |= MS_EntityVaries(s, e, k);
    return bits;
}

bool DumpEntities(const MS_Scene *s, const char *path, bool variation)
{
    View v;
    if (!ViewBuild(s, &v)) return false;
    FILE *f = fopen(path, "w");
    if (!f) { ViewFree(&v); return false; }
    static const char *const KIND[] = { "none", "box", "model", "light", "barrier", "shape", "fogbank", "probe" };
    fprintf(f, "monolith-entity-dump 1\nmap \"%s\" entities %d\n", s->path, v.entities);
    bool pv = PivotData(s, &v);
    for (int e = 0; e < s->entityCount; e++) {
        if (v.entity[e] < 0) continue;
        MS_EntityId id = s->entityIds[e];
        const MS_Source *src = &s->entitySources[e];
        const MS_Transform *t = &s->entityTransforms[e];
        MS_ObjRef o = s->entityObjects[e];
        const int *kindMap = o.kind == MS_OBJ_BOX ? v.box : o.kind == MS_OBJ_MODEL ? v.model : o.kind == MS_OBJ_LIGHT ? v.light :
                             o.kind == MS_OBJ_BARRIER ? v.barrier : o.kind == MS_OBJ_FOG_BANK ? v.fogBank :
                             o.kind == MS_OBJ_PROBE ? v.probe : v.shape;
        unsigned int varies = VariesAny(s, e);
        // (in a variation, the implicit key of a line the flattened text writes otherwise is marked
        // `~`: its key differs there, so a comparison masks it)
        bool masked = variation && varies && !MS_ENTITY_EXPLICIT(id);
        fprintf(f, "entity %d id %s%08x:%d %s %s %d", v.entity[e], masked ? "~" : "", id.stmt, id.index,
                MS_ENTITY_EXPLICIT(id) ? "explicit" : "implicit", KIND[o.kind % 7], kindMap[o.index]);
        Line(f, s, false, src->file, src->line);
        fprintf(f, " copy %d part %d position", src->copy, src->part);
        Hex3(f, t->position);
        fprintf(f, " rotationDeg"); Hex3(f, t->rotationDeg);
        fprintf(f, " scale"); Hex3(f, t->scale);
        fprintf(f, " model %d", s->entityModels[e] >= 0 ? v.file[s->entityModels[e]] : -1);
        if (pv) {       // (only with pivot data: every entity's pivot, written or the default, and its unit)
            fprintf(f, " pivot");
            Pivot(f, &s->entityPivots[e]);
            if (s->entityMovables[e] >= 0) fprintf(f, " movable %d", v.movable[s->entityMovables[e]]);
        }
        if (!variation && varies) fprintf(f, " varies %u", varies);     // (a map with variations: what differs)
        fprintf(f, "\n");
    }
    // The groups by name with their ids (and the group MS_FindGroupById finds for the id), pivots
    // and entities, only with pivot data
    for (int g = 0; pv && g < s->groupRecordCount; g++) {
        const MS_Group *G = &s->groupRecords[g];
        fprintf(f, "group %d \"%s\"", g, G->name);
        if (G->id) fprintf(f, " id %d byid %d", G->id, MS_FindGroupById(s, G->id));
        else fprintf(f, " id -");
        fprintf(f, " pivot");
        Pivot(f, &G->pivot);
        fprintf(f, " entities");
        int n = 0;
        for (int k = 0; k < G->entityCount; k++) {
            int e = v.entity[s->groupEntityList[G->entityFirst + k]];
            if (e >= 0) fprintf(f, "%s%d", n++ ? "," : " ", e);
        }
        if (n == 0) fprintf(f, " -");
        fprintf(f, "\n");
    }
    ViewFree(&v);
    return fclose(f) == 0;
}

// --dump-collision: a fixed grid over the scene's bounds (COLL_GRID x COLL_GRID columns on x z). Per
// column: a player-sized probe box at three heights (MS_FirstCollision, then MS_ColliderTop /
// MS_ColliderBottom of the collider it hits), and a ray down from above the bounds (MS_Raycast); per
// grid row and column a ray across the bounds along +x and +z at two heights. Colliders and hit objects
// are numbered over the present scene, as the other dumps.
#define COLL_GRID 48
bool DumpCollision(const MS_Scene *s, const char *path)
{
    View v;
    if (!ViewBuild(s, &v)) return false;
    FILE *f = fopen(path, "w");
    if (!f) { ViewFree(&v); return false; }
    BoundingBox b = s->bounds;
    fprintf(f, "monolith-collision-dump 1\nmap \"%s\"\nbounds", s->path);
    HexBox(f, b);
    fprintf(f, "\ngrid %d\n", COLL_GRID);
    Vector3 size = Vector3Subtract(b.max, b.min);
    static const float HEIGHTS[3] = { 0.05f, 0.35f, 0.7f };
    for (int iz = 0; iz < COLL_GRID; iz++)
        for (int ix = 0; ix < COLL_GRID; ix++) {
            float x = b.min.x + size.x * ((float)ix + 0.5f) / COLL_GRID, z = b.min.z + size.z * ((float)iz + 0.5f) / COLL_GRID;
            for (int h = 0; h < 3; h++) {
                float y = b.min.y + size.y * HEIGHTS[h];
                BoundingBox p = { { x - 0.3f, y, z - 0.3f }, { x + 0.3f, y + 1.7f, z + 0.3f } };
                int c = MS_FirstCollision(s, p);
                fprintf(f, "probe %d %d %d", ix, iz, h);
                if (c < 0) { fprintf(f, " -\n"); continue; }
                bool walkable;
                float top = MS_ColliderTop(s, c, p, &walkable), bottom = MS_ColliderBottom(s, c, p);
                fprintf(f, " collider %d", ViewCollider(s, &v, c));
                HexBox(f, s->colliders[c]);
                fprintf(f, " top %a walkable %d bottom %a\n", top, walkable ? 1 : 0, bottom);
            }
            MS_Hit hit = MS_Raycast(s, (Vector3){ x, b.max.y + 1.0f, z }, (Vector3){ 0, -1, 0 }, 0.0f);
            fprintf(f, "down %d %d", ix, iz);
            if (hit.obj.kind == MS_OBJ_NONE) fprintf(f, " -\n");
            else {
                int e = MS_ObjectEntity(s, hit.obj);
                fprintf(f, " entity %d dist %a point", e >= 0 ? v.entity[e] : -1, hit.dist);
                Hex3(f, hit.point);
                fprintf(f, " normal");
                Hex3(f, hit.normal);
                fprintf(f, "\n");
            }
        }
    for (int axis = 0; axis < 2; axis++)
        for (int k = 0; k < COLL_GRID; k++)
            for (int h = 0; h < 2; h++) {
                float t = ((float)k + 0.5f) / COLL_GRID, y = b.min.y + size.y * (h == 0 ? 0.1f : 0.5f);
                Vector3 o = axis == 0 ? (Vector3){ b.min.x - 1.0f, y, b.min.z + size.z * t }
                                      : (Vector3){ b.min.x + size.x * t, y, b.min.z - 1.0f };
                Vector3 dir = axis == 0 ? (Vector3){ 1, 0, 0 } : (Vector3){ 0, 0, 1 };
                MS_Hit hit = MS_Raycast(s, o, dir, 0.0f);
                fprintf(f, "across %c %d %d", axis == 0 ? 'x' : 'z', k, h);
                if (hit.obj.kind == MS_OBJ_NONE) { fprintf(f, " -\n"); continue; }
                int e = MS_ObjectEntity(s, hit.obj);
                fprintf(f, " entity %d dist %a point", e >= 0 ? v.entity[e] : -1, hit.dist);
                Hex3(f, hit.point);
                fprintf(f, " normal");
                Hex3(f, hit.normal);
                fprintf(f, "\n");
            }
    ViewFree(&v);
    return fclose(f) == 0;
}
