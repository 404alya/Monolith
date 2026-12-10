// The editor's view of a map's variations (docs/variations.md 8.1, 8.2): the variation on screen (a view
// setting: never written to the map), Y / SHIFT+Y / ALT+Y to change it, its HUD line, the overlay
// (SHIFT+O) that tints what varies, and the words the panels and the crosshair line use.
// Reference: docs/code/varview.md
#ifndef MONOLITH_VARVIEW_H
#define MONOLITH_VARVIEW_H

#include "common.h"
#include "ui.h"

typedef struct {
    // The ALT+Y list (UiList over the variations; takes every key while open). Opened with objects
    // selected, it is for them: their entities in targets[], its first row "follow" (MS_VARIATION_FOLLOW)
    bool listOpen;
    int *targets;
    int targetCount, targetCap;
    bool interactive;               // a real window: the list frees / captures the cursor
    int freezeFrames;               // editor keys and camera stay frozen this many frames after closing
    UiList list;
    int visibleRows;
    // A switch the runtime refused: its reason on the HUD line for a while
    MonoMsg error;
    float errorTime;
    unsigned int generation;        // +1 on every switch that took (map or group): main.c's FrameKey
    // The overlay's data, rebuilt when the scene or its version changes: per entity the OR of
    // MS_EntityVaries over every variation (bit 7: an `except` line), the entities that have any
    unsigned char *bits;
    int bitsCap;
    int *ents;
    int entCount, entCap;
    const MS_Scene *cacheScene;
    unsigned int cacheVersion;
    // The hover label (one line per variation that changes the entity), made when the entity changes
    char *label;
    int labelLen, labelCap, labelLines;
    int labelEntity;
    unsigned int labelVersion;
    const MS_Scene *labelScene;
} VarView;

// The map has variations (more than variation 0)
bool VarViewHas(void);
// Variation v's path from its outermost parent ("winter » thaw"), in a scratch string valid until the next
// call of a VarView function; "" when out of range
const char *VarViewPath(int v);
// The map's variation on screen to v (MS_SetVariation). 0: switched (the caller re-applies the environment,
// as after a reload); 1: refused, MS_LastError() shown on the HUD line; 2: v is already on screen
unsigned char VarViewSet(VarView *vv, int v);
// The next (dir +1) or previous (-1) variation, wrapping; the codes of VarViewSet
unsigned char VarViewStep(VarView *vv, int dir);
// A group's variation for viewing (MS_SetGroupVariation, MS_VARIATION_FOLLOW: follow the map); the codes of
// VarViewSet
unsigned char VarViewSetGroup(VarView *vv, int groupRecord, int v);
// The selected objects' own variation for viewing (MS_SetEntityVariations, MS_VARIATION_FOLLOW: follow their
// group, then the map): the entities of the list's targets. The codes of VarViewSet (2: nothing selected)
unsigned char VarViewSetTargets(VarView *vv, int v);
// A switch refused elsewhere: `what` and its reason (MS_LastError, copied) on the HUD line
void VarViewError(VarView *vv, const char *what);

// The list: for the map's variation, or with objects selected (count > 0) for theirs
void VarViewOpenList(VarView *vv, const MS_ObjRef *selected, int count);
void VarViewCloseList(VarView *vv);
bool VarViewCapturesInput(const VarView *vv);      // the list is open, or just closed
// The list's keys while it captures them: 0 nothing; 1 the map's variation was picked and switched to
// (re-apply the environment); 2 picked, refused; 3 the selection's variation was set (the environment is
// the map's: unchanged)
unsigned char VarViewListUpdate(VarView *vv, float dt);
void VarViewDrawList(VarView *vv, int screenW, int screenH);

// The entity an object is (-1: none)
int VarViewEntityOf(MS_ObjRef o);
// Which variations change the entity and how, after `prefix` ("winter (geometry, shadow), night (look)"),
// led by its own variation when one is set ("shown in thaw (its own); "), in a scratch string valid until
// the next call of a VarView function; NULL when no variation changes it and it has none of its own
const char *VarViewVariesText(int entity, const char *prefix);
// What each variation does to group `name` ("winter: swap \"wood\" \"frozen wood\"; night: shadow on"), in the
// same scratch; NULL when nothing
const char *VarViewGroupText(const char *name);

// The HUD line (spectator and edit mode; nothing for a map without variations), with the overlay's legend
// when it is on (overlay) and a refused switch's reason. Returns the height drawn.
int VarViewDrawHud(VarView *vv, int x, int y, bool overlay, float dt);
// The overlay (SHIFT+O), inside nothing: its own 3D pass over the scene's depth. Every object with variation
// data tinted by what varies in any variation; absent ones (in the variation on screen) as a faint outline
void VarViewDrawOverlay(VarView *vv, Camera3D cam);
// Its label (2D, with the HUD): what each variation changes about `hover` (the object under the crosshair or
// cursor), beside its hit point
void VarViewDrawLabel(VarView *vv, Camera3D cam, MS_ObjRef hover, Vector3 hoverPoint, int screenW, int screenH);
void VarViewFree(VarView *vv);

#endif
