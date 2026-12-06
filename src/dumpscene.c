// --dump-scene, --dump-scene-diff, --dump-entities: everything a map produces, one item per line, so
// map diffs stay checkable (diff two dumps). Geometry floats are C hex floats (%a, exact). The diff
// form leaves out everything that shifts when lines are inserted or removed above (indices, map lines)
// and refers by name instead.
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

// Whether the map has pivot data (a written pivot, `movable`, a group id or pivot): only then do the
// dumps print pivots, groups' records and units, so every other map's dumps stay as they were
static bool PivotData(const MS_Scene *s)
{
    if (s->movableCount > 0) return true;
    for (int g = 0; g < s->groupRecordCount; g++)
        if (s->groupRecords[g].id || s->groupRecords[g].pivot.written) return true;
    for (int e = 0; e < s->entityCount; e++)
        if (s->entityPivots[e].written) return true;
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
static void ObjectPivot(FILE *f, const MS_Scene *s, bool diff, int e)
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
        else fprintf(f, " movable %d", m);
    }
}

static void MaterialRef(FILE *f, const MS_Scene *s, bool diff, const char *key, int m)
{
    if (!diff) fprintf(f, " %s %d", key, m);
    else if (m >= 0 && m < s->materialCount) fprintf(f, " %s \"%s\"", key, s->materials[m].name);
    else fprintf(f, " %s -", key);
}

bool DumpScene(const MS_Scene *s, const char *path, bool diff)
{
    FILE *f = fopen(path, "w");
    if (!f) return false;
    static const char *const ORIGIN[] = { "model", "bottom", "center" };
    static const char *const COLLIDE[] = { "aabb", "none", "box" };
    static const char *const LIGHT[] = { "dir", "spot", "point" };
    fprintf(f, "monolith-scene-dump 1%s\nmap \"%s\" format %d\n", diff ? " diff" : "", s->path, s->formatVersion);
    bool pv = PivotData(s);
    fprintf(f, "counts boxes %d models %d modelFiles %d materials %d lights %d groups %d colliders %d", s->boxCount,
            s->modelCount, s->modelFileCount, s->materialCount, s->lightCount, s->groupCount, s->colliderCount);
    if (s->turnedBoxCount > 0) fprintf(f, " turned %d", s->turnedBoxCount);    // (only when the map has turned boxes)
    if (s->barrierCount > 0) fprintf(f, " barriers %d", s->barrierCount);      // (only when it has barriers)
    if (s->shapeCount > 0) fprintf(f, " shapes %d", s->shapeCount);            // (only when it has shapes)
    if (pv) fprintf(f, " grouprecs %d movables %d", s->groupRecordCount, s->movableCount);   // (only with pivot data)
    fprintf(f, "\n");
    for (int i = 0; i < s->groupCount; i++) {
        fprintf(f, "group");
        Index(f, diff, i);
        fprintf(f, " \"%s\"\n", s->groups[i]);
    }
    for (int i = 0; i < s->boxCount; i++) {
        fprintf(f, "box");
        Index(f, diff, i);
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
        if (pv) ObjectPivot(f, s, diff, s->boxEntities[i]);
        fprintf(f, "\n");
    }
    for (int i = 0; i < s->modelFileCount; i++) {
        const MS_ModelFile *F = &s->modelFiles[i];
        fprintf(f, "modelfile");
        Index(f, diff, i);
        fprintf(f, " \"%s\" loaded %s meshes %d triangles %d materials %d bounds", F->path,
                F->loaded ? "yes" : "no", F->model.meshCount, F->triangleCount, F->model.materialCount);
        HexBox(f, F->bounds);
        fprintf(f, "  # size %.4f %.4f %.4f\n", F->bounds.max.x - F->bounds.min.x, F->bounds.max.y - F->bounds.min.y,
                F->bounds.max.z - F->bounds.min.z);
    }
    for (int i = 0; i < s->modelCount; i++) {
        const MS_ModelInstance *M = &s->models[i];
        fprintf(f, "model");
        Index(f, diff, i);
        if (diff) fprintf(f, " file \"%s\"", s->modelFiles[M->file].path);
        else fprintf(f, " file %d", M->file);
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
        else fprintf(f, " colliders %d %d slots", M->colliderFirst, M->colliderCount);
        if (M->slotCount == 0) fprintf(f, " -");
        for (int k = 0; k < M->slotCount; k++) {
            const MS_SlotMaterial *sl = &s->modelSlots[M->slotFirst + k];
            if (diff && sl->material >= 0 && sl->material < s->materialCount)
                fprintf(f, "%s%d=\"%s\"", k ? "," : " ", sl->slot, s->materials[sl->material].name);
            else fprintf(f, "%s%d=%d", k ? "," : " ", sl->slot, sl->material);
        }
        if (pv) ObjectPivot(f, s, diff, s->modelEntities[i]);
        fprintf(f, "  # %s at %.3f %.3f %.3f, bounds %.3f %.3f %.3f .. %.3f %.3f %.3f\n", s->modelFiles[M->file].path,
                M->translation.x, M->translation.y, M->translation.z, M->bounds.min.x, M->bounds.min.y, M->bounds.min.z,
                M->bounds.max.x, M->bounds.max.y, M->bounds.max.z);
    }
    for (int i = s->boxCount; i < s->shapeColliderFirst; i++) {       // (the model colliders; shapes, barriers below)
        fprintf(f, "collider");
        Index(f, diff, i);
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
        const R3D_Light *L = &s->lights[i].light;
        fprintf(f, "light");
        Index(f, diff, i);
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
        fprintf(f, "\n");
    }
    // The `barrier` lines' copies: world AABB (= its collider), source, and a turned one's shape
    // (a map without barriers dumps as before)
    for (int i = 0; i < s->barrierCount; i++) {
        const MS_Barrier *b = &s->barriers[i];
        fprintf(f, "barrier");
        Index(f, diff, i);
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
        if (pv) ObjectPivot(f, s, diff, s->barrierEntities[i]);
        fprintf(f, "\n");
    }
    // The `shape` lines' copies: kind, centre, size, a turned one's rotation, world AABB (= its
    // collider), source, group, material (a map without shapes dumps as before)
    for (int i = 0; i < s->shapeCount; i++) {
        const MS_Shape *sh = &s->shapes[i];
        fprintf(f, "shape");
        Index(f, diff, i);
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
        if (pv) ObjectPivot(f, s, diff, s->shapeEntities[i]);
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
        fprintf(f, "grouprec");
        Index(f, diff, g);
        fprintf(f, " \"%s\"", G->name);
        if (G->id) fprintf(f, " id %d", G->id);
        else fprintf(f, " id -");
        fprintf(f, " pivot");
        Pivot(f, &G->pivot);
        fprintf(f, " bounds");
        HexBox(f, G->bounds);
        fprintf(f, " entities %d\n", G->entityCount);
    }
    for (int m = 0; pv && m < s->movableCount; m++) {
        const MS_Movable *M = &s->movables[m];
        fprintf(f, "movable");
        Index(f, diff, m);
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
    return fclose(f) == 0;
}

bool DumpEntities(const MS_Scene *s, const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f) return false;
    static const char *const KIND[] = { "none", "box", "model", "light", "barrier", "shape" };
    fprintf(f, "monolith-entity-dump 1\nmap \"%s\" entities %d\n", s->path, s->entityCount);
    bool pv = PivotData(s);
    for (int e = 0; e < s->entityCount; e++) {
        MS_EntityId id = s->entityIds[e];
        const MS_Source *src = &s->entitySources[e];
        const MS_Transform *t = &s->entityTransforms[e];
        fprintf(f, "entity %d id %08x:%d %s %s %d", e, id.stmt, id.index,
                MS_ENTITY_EXPLICIT(id) ? "explicit" : "implicit", KIND[s->entityObjects[e].kind % 6], s->entityObjects[e].index);
        Line(f, s, false, src->file, src->line);
        fprintf(f, " copy %d part %d position", src->copy, src->part);
        Hex3(f, t->position);
        fprintf(f, " rotationDeg"); Hex3(f, t->rotationDeg);
        fprintf(f, " scale"); Hex3(f, t->scale);
        fprintf(f, " model %d", s->entityModels[e]);
        if (pv) {       // (only with pivot data: every entity's pivot, written or the default, and its unit)
            fprintf(f, " pivot");
            Pivot(f, &s->entityPivots[e]);
            if (s->entityMovables[e] >= 0) fprintf(f, " movable %d", s->entityMovables[e]);
        }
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
        if (G->entityCount == 0) fprintf(f, " -");
        for (int k = 0; k < G->entityCount; k++) fprintf(f, "%s%d", k ? "," : " ", s->groupEntityList[G->entityFirst + k]);
        fprintf(f, "\n");
    }
    return fclose(f) == 0;
}
