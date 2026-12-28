// The editor's view of a map's variations (docs/variations.md 8.1, 8.2; Phase 3 of the round).
//
// The variation on screen is the runtime's (MS_GetVariation): a view setting, kept by the runtime across
// hot reloads and live edits and never written to the map; this module changes it (Y, SHIFT+Y, the ALT+Y
// list), draws its HUD line, the overlay (SHIFT+O) and the words the crosshair line and the panels show.
// Its scratch strings and the overlay's per-entity bits only grow, so a steady frame allocates nothing;
// the bits are rebuilt when the scene or its version changes (a load, reload or edit: an event).
// Reference: docs/code/varview.md
#include "varview.h"
#include <ctype.h>
#include <math.h>
#include "designer.h"

// The overlay's scene-side colours (docs/variations.md 8.2): not UI tokens, they draw into the 3D view
#define VAR_GEOMETRY  (Color){ 255, 150, 40, 255 }     // numbers, rot, scale, origin, a model's file, a shape's kind, collide
#define VAR_LOOK      (Color){ 70, 140, 255, 255 }     // material keys on the line, a light's colour, energy ...
#define VAR_SHADOW    (Color){ 175, 95, 255, 255 }     // shadow on / off, a light's shadow or biases
#define VAR_ONLY      (Color){ 70, 225, 100, 255 }     // `only` lines
#define VAR_EXCEPT    (Color){ 255, 70, 70, 255 }      // `except` lines
#define VAR_MATERIAL  (Color){ 40, 230, 240, 255 }     // drawn with a material a swap or `in … material` changes

#define EXCEPT_BIT 0x80u    // (VarView.bits: the line is an `except` one; MS_VARIES_* use the low 5 bits)
#define LABEL_GAP  14       // px from the hover point to its label

// Scratch strings of the text functions (VarViewPath, VarViewVariesText, VarViewGroupText): grown, never
// shrunk; freed by VarViewFree
static struct {
    char *path; int pathLen, pathCap;
    char *text; int textLen, textCap;
    char *part; int partLen, partCap;
} scratch;

// Appends s to a scratch string (len / cap its own); false when out of memory
static bool Put(char **b, int *len, int *cap, const char *s)
{
    int n = (int)strlen(s);
    if (!MS_RESERVE(*b, *cap, *len + n + 1)) return false;
    memcpy(*b + *len, s, (size_t)n + 1);
    *len += n;
    return true;
}

// #region The variation on screen

bool VarViewHas(void)
{
    return MS_VariationCount(scene) > 1;
}

// Variation v's path into scratch.path from position 0 (its parents first)
static bool PathInto(int v)
{
    scratch.pathLen = 0;
    if (!MS_RESERVE(scratch.path, scratch.pathCap, 1)) return false;
    scratch.path[0] = '\0';
    if (v < 0 || v >= MS_VariationCount(scene)) return true;
    // (the chain from v up, then written outermost first: depth is small, walk it again per step)
    int depth = 0;
    for (int w = v; w >= 0; w = scene->variations[w].parent) depth++;
    for (int k = depth - 1; k >= 0; k--) {
        int w = v;
        for (int j = 0; j < k; j++) w = scene->variations[w].parent;
        if (w == 0 && v != 0) continue;     // (0 is no parent of a top-level variation in the path)
        if (scratch.pathLen > 0 && !Put(&scratch.path, &scratch.pathLen, &scratch.pathCap, " » ")) return false;
        if (!Put(&scratch.path, &scratch.pathLen, &scratch.pathCap, scene->variations[w].name)) return false;
    }
    return true;
}

const char *VarViewPath(int v)
{
    return PathInto(v) ? scratch.path : "";
}

void VarViewError(VarView *vv, const char *what)
{
    MsgSetf(&vv->error, "%s: %s", what, MS_LastError());
    vv->errorTime = 6.0f;
}

unsigned char VarViewSet(VarView *vv, int v)
{
    if (v == MS_GetVariation(scene)) return 2;
    if (!MS_SetVariation(scene, v)) {
        VarViewError(vv, TextFormat("can't show variation %d", v));
        return 1;
    }
    vv->generation++;
    vv->errorTime = 0.0f;
    TraceLog(LOG_INFO, "monolith: variation %d \"%s\" on screen", v, MsgNameOr(MS_VariationName(scene, v)));
    return 0;
}

unsigned char VarViewStep(VarView *vv, int dir)
{
    int n = MS_VariationCount(scene);
    if (n <= 1) return 2;
    return VarViewSet(vv, ((MS_GetVariation(scene) + dir) % n + n) % n);
}

unsigned char VarViewSetTargets(VarView *vv, int v)
{
    if (vv->targetCount == 0) return 2;
    bool same = true;
    for (int i = 0; i < vv->targetCount && same; i++) same = MS_GetEntityVariation(scene, vv->targets[i]) == v;
    if (same) return 2;
    if (!MS_SetEntityVariations(scene, vv->targets, vv->targetCount, v)) {
        VarViewError(vv, v < 0 ? "can't let the selection follow" : TextFormat("can't show the selection in variation %d", v));
        return 1;
    }
    vv->generation++;
    vv->errorTime = 0.0f;
    TraceLog(LOG_INFO, "monolith: %d selected object%s %s%s", vv->targetCount, vv->targetCount == 1 ? "" : "s",
             v < 0 ? "follow their group / the map" : "shown in variation ", v < 0 ? "" : MsgNameOr(MS_VariationName(scene, v)));
    return 0;
}

unsigned char VarViewSetGroup(VarView *vv, int groupRecord, int v)
{
    if (v == MS_GetGroupVariation(scene, groupRecord)) return 2;
    if (!MS_SetGroupVariation(scene, groupRecord, v)) {
        VarViewError(vv, v < 0 ? "can't let the group follow the map" : TextFormat("can't show the group in variation %d", v));
        return 1;
    }
    vv->generation++;
    return 0;
}

// #endregion

// #region The list (ALT+Y)

// Case-insensitive substring
static bool Contains(const char *s, const char *needle)
{
    for (; *s; s++) {
        int k = 0;
        while (needle[k] && s[k] && tolower((unsigned char)s[k]) == tolower((unsigned char)needle[k])) k++;
        if (!needle[k]) return true;
    }
    return false;
}

// The list's rows: the variations, after a "follow" row when it is for the selection (targetCount > 0)
static int ItemCount(const VarView *vv) { return MS_VariationCount(scene) + (vv->targetCount > 0); }
static int ItemVariation(const VarView *vv, int item) { return vv->targetCount > 0 ? item - 1 : item; }

static bool MatchItem(int item, const char *filter, void *user)
{
    int v = ItemVariation(user, item);
    if (v < 0) return Contains("follow", filter);
    return Contains(VarViewPath(v), filter) || Contains(TextFormat("%d", v), filter);
}

// The selection's own variation when every selected object has the same one, else -2
static int TargetsVariation(const VarView *vv)
{
    int v = vv->targetCount > 0 ? MS_GetEntityVariation(scene, vv->targets[0]) : -2;
    for (int i = 1; i < vv->targetCount; i++)
        if (MS_GetEntityVariation(scene, vv->targets[i]) != v) return -2;
    return v;
}

void VarViewOpenList(VarView *vv, const MS_ObjRef *selected, int count)
{
    vv->targetCount = 0;
    for (int i = 0; i < count; i++) {
        int e = VarViewEntityOf(selected[i]);
        if (e < 0) continue;
        int *slot = MS_PUSH(vv->targets, vv->targetCount, vv->targetCap);
        if (!slot) { vv->targetCount = 0; break; }      // (out of memory: the list is the map's)
        *slot = e;
    }
    vv->listOpen = true;
    UiListClear(&vv->list);
    UiListRefilter(&vv->list, ItemCount(vv), MatchItem, vv);
    // (the variation on screen, or the selection's own; the filter is empty: row = item)
    int tv = TargetsVariation(vv);
    vv->list.sel = vv->targetCount == 0 ? MS_GetVariation(scene) : tv >= -1 ? tv + 1 : 0;
    while (GetCharPressed()) {}     // (ALT+Y's 'y' is no part of the filter)
    if (vv->interactive) EnableCursor();
}

void VarViewCloseList(VarView *vv)
{
    if (!vv->listOpen) return;
    vv->listOpen = false;
    vv->freezeFrames = 2;   // GLFW can report one big mouse jump when the cursor is captured again
    if (vv->interactive) DisableCursor();
}

bool VarViewCapturesInput(const VarView *vv) { return vv->listOpen || vv->freezeFrames > 0; }

// A reload while the list is open may leave fewer variations than its rows name: the rows are made again
// whenever the scene was uploaded since they were made
static void ListFollowScene(VarView *vv)
{
    static unsigned int rowsVersion;
    if (scene && rowsVersion != scene->version) { rowsVersion = scene->version; vv->list.dirty = true; }
}

unsigned char VarViewListUpdate(VarView *vv, float dt)
{
    (void)dt;
    if (!vv->listOpen) {
        if (vv->freezeFrames > 0) vv->freezeFrames--;
        return 0;
    }
    if (IsKeyPressed(KEY_ESCAPE)) { VarViewCloseList(vv); return 0; }
    int n = ItemCount(vv);
    ListFollowScene(vv);
    if (vv->list.dirty) UiListRefilter(&vv->list, n, MatchItem, vv);
    UiListKeys(&vv->list, vv->visibleRows);
    if (vv->list.dirty) UiListRefilter(&vv->list, n, MatchItem, vv);
    if (!IsKeyPressed(KEY_ENTER) && !IsKeyPressed(KEY_KP_ENTER)) return 0;
    int item = UiListSelected(&vv->list);
    if (item < 0) return 0;
    VarViewCloseList(vv);
    if (vv->targetCount > 0) {
        unsigned char r = VarViewSetTargets(vv, ItemVariation(vv, item));
        return r == 0 ? 3 : r == 1 ? 2 : 0;
    }
    unsigned char r = VarViewSet(vv, item);
    return r == 0 ? 1 : r == 1 ? 2 : 0;
}

static void DrawListRow(int row_item, Rectangle row, bool selected, void *user)
{
    const VarView *vv = user;
    int item = ItemVariation(vv, row_item);
    int ty = (int)row.y + ((int)row.height - UiLineHeight(UI_M)) / 2;
    int sy = (int)row.y + ((int)row.height - UiLineHeight(UI_S)) / 2;
    int x = (int)row.x + 12, right = (int)(row.x + row.width) - 10;
    bool current = vv->targetCount > 0 ? TargetsVariation(vv) == item : item == MS_GetVariation(scene);
    if (item < 0) {     // the selection's "follow" row
        UiTextBold("-", x, ty, UI_M, selected ? UI_HOT : UI_INK);
        const char *what = "its group's variation, else the map's";
        int cw = UiMeasure(what, UI_S);
        UiText(what, right - cw, sy, UI_S, UI_DIM);
        right -= cw + 16;
        if (current) {
            int mw = UiMarkWidth("now");
            UiMark("now", right - mw, (int)row.y + ((int)row.height - UI_PILL_H) / 2, UI_OK);
        }
        UiText("follow", x + 40, ty, UI_M, selected ? UI_HOT : UI_BODY);
        return;
    }
    const MS_Variation *X = &scene->variations[item];
    UiTextBold(TextFormat("%d", item), x, ty, UI_M, selected ? UI_HOT : UI_INK);
    x += 40;
    // From the right: what it changes itself, then "on screen"
    const char *counts = item == 0 ? "the map as written"
                       : TextFormat("%d variant%s, %d only, %d except, %d swap%s, %d env", X->variants, X->variants == 1 ? "" : "s",
                                    X->onlyLines, X->exceptLines, X->swaps, X->swaps == 1 ? "" : "s", X->envKeys);
    int cw = UiMeasure(counts, UI_S);
    UiText(counts, right - cw, sy, UI_S, UI_DIM);
    right -= cw + 16;
    if (current) {
        const char *mark = vv->targetCount > 0 ? "now" : "on screen";
        int mw = UiMarkWidth(mark);
        UiMark(mark, right - mw, (int)row.y + ((int)row.height - UI_PILL_H) / 2, UI_OK);
        right -= mw + 12;
    }
    // (map data: plain text, cut to fit)
    const char *path = VarViewPath(item);
    if (UiMeasure(path, UI_M) <= right - x) UiText(path, x, ty, UI_M, selected ? UI_HOT : UI_BODY);
    else UiText(scene->variations[item].name, x, ty, UI_M, selected ? UI_HOT : UI_BODY);
}

#define LIST_HINTS "{UP}/{DOWN} select|{ENTER} show it|type to filter|{ESC} close"

void VarViewDrawList(VarView *vv, int screenW, int screenH)
{
    if (!vv->listOpen) return;
    ListFollowScene(vv);
    if (vv->list.dirty) UiListRefilter(&vv->list, ItemCount(vv), MatchItem, vv);
    float w = fminf(fmaxf(720.0f, (float)UiHintsWidth(LIST_HINTS, UI_XS) + 40.0f), (float)screenW - 40.0f);
    float rows = (float)ItemCount(vv);
    float h = fminf(fmaxf(200.0f, 160.0f + 24.0f * rows), (float)screenH - 260.0f);
    if (h < 200.0f) h = fminf(200.0f, (float)screenH - 20.0f);
    float y = (float)screenH - 90.0f - h;
    Rectangle r = { (float)screenW - w - 20.0f, y > 10.0f ? y : 10.0f, w, h };
    const char *title = vv->targetCount == 0 ? "Variations of the map"
                      : vv->targetCount == 1 ? "Variation of the selected object"
                      : TextFormat("Variation of %d selected objects", vv->targetCount);
    vv->visibleRows = UiListDraw(&vv->list, r, title, 24, DrawListRow, vv, LIST_HINTS);
}

// #endregion

// #region Words for the HUD and the panels

int VarViewEntityOf(MS_ObjRef o)
{
    if (o.index < 0) return -1;
    switch (o.kind) {
        case MS_OBJ_BOX: return o.index < scene->boxCount ? scene->boxEntities[o.index] : -1;
        case MS_OBJ_MODEL: return o.index < scene->modelCount ? scene->modelEntities[o.index] : -1;
        case MS_OBJ_LIGHT: return o.index < scene->lightCount ? scene->lightEntities[o.index] : -1;
        case MS_OBJ_BARRIER: return o.index < scene->barrierCount ? scene->barrierEntities[o.index] : -1;
        case MS_OBJ_SHAPE: return o.index < scene->shapeCount ? scene->shapeEntities[o.index] : -1;
        case MS_OBJ_FOG_BANK: return o.index < scene->fogBankCount ? scene->fogBankEntities[o.index] : -1;
        case MS_OBJ_PROBE: return o.index < scene->probeCount ? scene->probeEntities[o.index] : -1;
        default: return -1;
    }
}

// The MS_VARIES_* bits' words, "geometry, shadow"
static bool BitWords(unsigned bits, char **b, int *len, int *cap)
{
    static const struct { unsigned bit; const char *word; } WORDS[] = {
        { MS_VARIES_PRESENCE, "presence" }, { MS_VARIES_GEOMETRY, "geometry" }, { MS_VARIES_LOOK, "look" },
        { MS_VARIES_SHADOW, "shadow" }, { MS_VARIES_MATERIAL, "material" },
    };
    bool first = true;
    for (int k = 0; k < (int)(sizeof(WORDS) / sizeof(WORDS[0])); k++) {
        if (!(bits & WORDS[k].bit)) continue;
        if ((!first && !Put(b, len, cap, ", ")) || !Put(b, len, cap, WORDS[k].word)) return false;
        first = false;
    }
    return true;
}

const char *VarViewVariesText(int entity, const char *prefix)
{
    if (entity < 0 || entity >= scene->entityCount || !VarViewHas()) return NULL;
    scratch.textLen = 0;
    if (!Put(&scratch.text, &scratch.textLen, &scratch.textCap, prefix)) return NULL;
    int start = scratch.textLen;
    int own = MS_GetEntityVariation(scene, entity);
    if (own >= 0) {
        if (!PathInto(own) || !Put(&scratch.text, &scratch.textLen, &scratch.textCap, "shown in ") ||
            !Put(&scratch.text, &scratch.textLen, &scratch.textCap, scratch.path) ||
            !Put(&scratch.text, &scratch.textLen, &scratch.textCap, " (its own); ")) return NULL;
    }
    int listed = scratch.textLen;
    for (int v = 1; v < MS_VariationCount(scene); v++) {
        unsigned bits = MS_EntityVaries(scene, entity, v);
        if (!bits) continue;
        if ((scratch.textLen > listed && !Put(&scratch.text, &scratch.textLen, &scratch.textCap, ", ")) ||
            !Put(&scratch.text, &scratch.textLen, &scratch.textCap, scene->variations[v].name) ||
            !Put(&scratch.text, &scratch.textLen, &scratch.textCap, " (") ||
            !BitWords(bits, &scratch.text, &scratch.textLen, &scratch.textCap) ||
            !Put(&scratch.text, &scratch.textLen, &scratch.textCap, ")")) return NULL;
    }
    if (scratch.textLen == listed && listed > start) {      // (its own variation only: no "; " after it)
        scratch.textLen -= 2;
        scratch.text[scratch.textLen] = '\0';
    }
    return scratch.textLen > start ? scratch.text : NULL;
}

const char *VarViewGroupText(const char *name)
{
    if (!name || !VarViewHas()) return NULL;
    scratch.textLen = 0;
    if (!Put(&scratch.text, &scratch.textLen, &scratch.textCap, "")) return NULL;
    for (int v = 1; v < MS_VariationCount(scene); v++) {
        scratch.partLen = 0;
        if (!MS_GroupVariantText(scene, name, v, &scratch.part, &scratch.partLen, &scratch.partCap)) return NULL;
        if (scratch.partLen == 0) continue;
        if ((scratch.textLen > 0 && !Put(&scratch.text, &scratch.textLen, &scratch.textCap, "; ")) ||
            !Put(&scratch.text, &scratch.textLen, &scratch.textCap, scene->variations[v].name) ||
            !Put(&scratch.text, &scratch.textLen, &scratch.textCap, ": ") ||
            !Put(&scratch.text, &scratch.textLen, &scratch.textCap, scratch.part)) return NULL;
    }
    return scratch.textLen > 0 ? scratch.text : NULL;
}

// #endregion

// #region HUD

int VarViewDrawHud(VarView *vv, int x, int y, bool overlay, float dt)
{
    if (vv->errorTime > 0.0f) vv->errorTime -= dt;
    if (!VarViewHas()) return 0;
    int v = MS_GetVariation(scene), y0 = y;
    // (map data: never through hint markup)
    char count[48];     // (two numbers)
    snprintf(count, sizeof(count), " (%d of %d)", v, MS_VariationCount(scene) - 1);
    scratch.textLen = 0;
    if (!PathInto(v) || !Put(&scratch.text, &scratch.textLen, &scratch.textCap, "variation: ") ||
        !Put(&scratch.text, &scratch.textLen, &scratch.textCap, scratch.path) ||
        !Put(&scratch.text, &scratch.textLen, &scratch.textCap, count)) return 0;
    UiHudText(scratch.text, x, y, UI_HUD_LINE, UI_S, UI_TEXT);
    int dx = UiMeasure(scratch.text, UI_S) + 12;
    if (vv->errorTime > 0.0f) UiHudMark(MsgText(&vv->error), x + dx + 6, y, UI_HUD_LINE, UI_S, UI_ERROR);
    y += UI_HUD_LINE;
    if (overlay) {
        // The legend: each colour as a mark (the outline colours they describe, as the selection line's)
        static const struct { const char *word; Color c; } LEGEND[] = {
            { "geometry", VAR_GEOMETRY }, { "look", VAR_LOOK }, { "shadow", VAR_SHADOW }, { "only", VAR_ONLY },
            { "except", VAR_EXCEPT }, { "material (outline)", VAR_MATERIAL },
        };
        int lx = x + UiHudMark("overlay", x, y, UI_HUD_LINE, UI_S, UI_TEXT);
        for (int k = 0; k < (int)(sizeof(LEGEND) / sizeof(LEGEND[0])); k++)
            lx += UiHudMark(LEGEND[k].word, lx, y, UI_HUD_LINE, UI_S, LEGEND[k].c);
        UiHudText("absent here: faint outline", lx, y, UI_HUD_LINE, UI_S, UI_DIM);
        y += UI_HUD_LINE;
    }
    return y - y0;
}

// #endregion

// #region The overlay (SHIFT+O)

// The per-entity bits (OR of MS_EntityVaries over every variation, EXCEPT_BIT for an `except` line) and the
// list of entities that have any, for the current scene version
static void Rebuild(VarView *vv)
{
    vv->cacheScene = scene;
    vv->cacheVersion = scene->version;
    vv->entCount = 0;
    if (!VarViewHas() || !MS_RESERVE(vv->bits, vv->bitsCap, scene->entityCount + 1)) return;
    for (int e = 0; e < scene->entityCount; e++) {
        unsigned bits = 0;
        for (int v = 1; v < MS_VariationCount(scene); v++) bits |= MS_EntityVaries(scene, e, v);
        if (MS_EntityPresenceKind(scene, e) == 2) bits |= EXCEPT_BIT;
        vv->bits[e] = (unsigned char)bits;
        if (!bits || !MS_RESERVE(vv->ents, vv->entCap, vv->entCount + 1)) continue;
        vv->ents[vv->entCount++] = e;
    }
}

// The colour an entity's tint takes (presence first, then geometry, shadow, look); a = no tint (only a swap
// or `in … material` changes it: the cyan outline alone)
static Color TintOf(unsigned bits, bool *tint)
{
    *tint = true;
    if (bits & MS_VARIES_PRESENCE) return (bits & EXCEPT_BIT) ? VAR_EXCEPT : VAR_ONLY;
    if (bits & MS_VARIES_GEOMETRY) return VAR_GEOMETRY;
    if (bits & MS_VARIES_SHADOW) return VAR_SHADOW;
    if (bits & MS_VARIES_LOOK) return VAR_LOOK;
    *tint = false;
    return VAR_MATERIAL;
}

// A light has no extent: a small cube at its position
static void LightCube(MS_ObjRef o, Color c)
{
    DrawCubeWiresV(scene->lights[o.index].light.position, (Vector3){ 0.4f, 0.4f, 0.4f }, c);
}

// The label of an entity: one line per variation that changes it ("winter: model x.glb, shadow off")
static void MakeLabel(VarView *vv, int e)
{
    vv->labelEntity = e;
    vv->labelScene = scene;
    vv->labelVersion = scene->version;
    vv->labelLen = vv->labelLines = 0;
    if (!MS_RESERVE(vv->label, vv->labelCap, 1)) return;
    vv->label[0] = '\0';
    for (int v = 1; v < MS_VariationCount(scene); v++) {
        if (!MS_EntityVaries(scene, e, v)) continue;
        if ((vv->labelLen > 0 && !Put(&vv->label, &vv->labelLen, &vv->labelCap, "\n")) ||
            !Put(&vv->label, &vv->labelLen, &vv->labelCap, scene->variations[v].name) ||
            !Put(&vv->label, &vv->labelLen, &vv->labelCap, ": ")) return;
        int before = vv->labelLen;
        if (!MS_EntityVariantText(scene, e, v, &vv->label, &vv->labelLen, &vv->labelCap)) return;
        // (no words for it: say which kinds of change the bits name)
        if (vv->labelLen == before && !BitWords(MS_EntityVaries(scene, e, v), &vv->label, &vv->labelLen, &vv->labelCap)) return;
        vv->labelLines++;
    }
}

// The hover label: a panel with a line per variation, beside screen point p (kept on screen)
static void DrawLabel(VarView *vv, Vector2 p, int w, int h)
{
    if (vv->labelLines == 0) return;
    int lh = UiLineHeight(UI_S) + 2, tw = 0;
    // (measure line by line: the label's lines are cut at '\n' in place, then put back)
    for (char *s = vv->label; s && *s; ) {
        char *nl = strchr(s, '\n');
        if (nl) *nl = '\0';
        int lw = UiMeasure(s, UI_S);
        if (lw > tw) tw = lw;
        if (!nl) break;
        *nl = '\n';
        s = nl + 1;
    }
    int bw = tw + 20, bh = vv->labelLines * lh + 12;
    int x = (int)p.x + LABEL_GAP, y = (int)p.y + LABEL_GAP;
    if (x + bw > w - 4) x = (int)p.x - LABEL_GAP - bw;
    if (y + bh > h - 4) y = h - 4 - bh;
    if (x < 4) x = 4;
    if (y < 4) y = 4;
    UiSheet((Rectangle){ (float)x, (float)y, (float)bw, (float)bh });
    int ly = y + 6;
    for (char *s = vv->label; s && *s; ) {
        char *nl = strchr(s, '\n');
        if (nl) *nl = '\0';
        UiText(s, x + 10, ly, UI_S, UI_TEXT);
        ly += lh;
        if (!nl) break;
        *nl = '\n';
        s = nl + 1;
    }
}

void VarViewDrawOverlay(VarView *vv, Camera3D cam)
{
    if (!VarViewHas()) return;
    if (vv->cacheScene != scene || vv->cacheVersion != scene->version) Rebuild(vv);
    Vector3 eye = cam.position;
    DesignerBeginOverlay3D(cam);
    // Absent objects (the variation on screen leaves them out): a faint outline on top of everything
    rlDisableDepthTest();
    for (int k = 0; k < vv->entCount; k++) {
        int e = vv->ents[k];
        if (MS_EntityPresent(scene, e)) continue;
        bool tint;
        Color c = Fade(TintOf(vv->bits[e], &tint), 0.4f);
        MS_ObjRef o = scene->entityObjects[e];
        if (o.kind == MS_OBJ_LIGHT) LightCube(o, c);
        else DesignerDrawObjWires(o, eye, c);
    }
    rlDrawRenderBatchActive();
    // Present ones, depth-tested: a translucent tint (no depth writes), then the outline; a changed material
    // adds a thin cyan outline
    rlEnableDepthTest();
    rlDisableDepthMask();
    for (int k = 0; k < vv->entCount; k++) {
        int e = vv->ents[k];
        MS_ObjRef o = scene->entityObjects[e];
        if (!MS_EntityPresent(scene, e) || o.kind == MS_OBJ_LIGHT) continue;
        bool tint;
        Color c = TintOf(vv->bits[e], &tint);
        if (tint) DesignerDrawObjTint(o, eye, Fade(c, 0.2f));
    }
    rlDrawRenderBatchActive();
    for (int k = 0; k < vv->entCount; k++) {
        int e = vv->ents[k];
        if (!MS_EntityPresent(scene, e)) continue;
        bool tint;
        Color c = TintOf(vv->bits[e], &tint);
        MS_ObjRef o = scene->entityObjects[e];
        if (o.kind == MS_OBJ_LIGHT) { LightCube(o, c); continue; }
        if (tint) DesignerDrawObjWires(o, eye, Fade(c, 0.9f));
        if (vv->bits[e] & MS_VARIES_MATERIAL) DesignerDrawObjWires(o, eye, Fade(VAR_MATERIAL, tint ? 0.6f : 0.9f));
    }
    DesignerEndOverlay3D();
}

void VarViewDrawLabel(VarView *vv, Camera3D cam, MS_ObjRef hover, Vector3 hoverPoint, int w, int h)
{
    if (!VarViewHas()) return;
    if (vv->cacheScene != scene || vv->cacheVersion != scene->version) Rebuild(vv);
    // (made when the hovered entity, the scene or its version changes)
    int e = VarViewEntityOf(hover);
    if (e < 0 || !vv->bits || e >= scene->entityCount || !vv->bits[e]) return;
    if (e != vv->labelEntity || vv->labelScene != scene || vv->labelVersion != scene->version) MakeLabel(vv, e);
    Vector3 fwd = Vector3Subtract(cam.target, cam.position);
    if (Vector3DotProduct(Vector3Subtract(hoverPoint, cam.position), fwd) <= 0.0f) return;
    DrawLabel(vv, GetWorldToScreenEx(hoverPoint, cam, w, h), w, h);
}

// #endregion

void VarViewFree(VarView *vv)
{
    UiListFree(&vv->list);
    MsgFree(&vv->error);
    free(vv->bits);
    free(vv->ents);
    free(vv->label);
    free(vv->targets);
    memset(vv, 0, sizeof(*vv));
    free(scratch.path);
    free(scratch.text);
    free(scratch.part);
    memset(&scratch, 0, sizeof(scratch));
}
