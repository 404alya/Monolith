// Designer: crosshair picking, selection and the prompt box in spectator mode
#ifndef MONOLITH_DESIGNER_H
#define MONOLITH_DESIGNER_H

#include "common.h"

// The selection, the screen regions, the prompt text and what a region shows are heap arrays
// (MS_RESERVE / MS_PUSH from runtime/monolith_scene.h): no count limits. Only sanity caps:
#define PROMPT_LIMIT    (1024 * 1024)   // bytes of prompt text (a runaway paste stops here)
#define REGION_SAMPLES  4096    // rays per region at most (a regular grid, see DesignerAnalyzeRegion):
                                // the analysis cost, not a storage limit
#define VOLUME_SAMPLES  4096    // cells of a volume's empty-share grid at most (DesignerAnalyzeVolume)
#define VOLUME_MIN_SIZE 0.01f   // metres: a volume is at least this thick on every axis
#define VOLUME_SNAP_DEFAULT 0.5f    // metres: the volume snap step until N changes it
#define ANGLE_SNAP_DEFAULT  15.0f   // degrees: the edit mode's angle snap until SHIFT+N changes it

// Objects are MS_ObjRef (runtime/monolith_scene.h, .claude/skills/map-request/bundle-reference.md): a box
// (index into scene->boxes) or a model instance (index into scene->models).

// What the crosshair points at. obj.kind MS_OBJ_NONE = nothing hit (sky).
typedef struct {
    MS_ObjRef obj;
    Vector3 point;          // world-space hit point
    Vector3 normal;         // face normal (boxes: their face's, turned with a turned box; models: the triangle's)
    float dist;             // from the eye, metres
} DesignerHit;

static inline bool ObjIsNone(MS_ObjRef o) { return o.kind == MS_OBJ_NONE; }
static inline bool ObjEqual(MS_ObjRef a, MS_ObjRef b) { return a.kind == b.kind && a.index == b.index; }

// A screen region (snip mode): pixels of the frame the request is made from (= view.png),
// top-left origin. Tied to the camera frozen while it was drawn.
typedef struct { Rectangle rect; } DesignRegion;

typedef struct {
    MS_ObjRef obj;
    int samples;            // rays of the region that hit this object first
    float share;            // samples / all samples of the region
} DesignRegionObject;

// Edge sides of a region (DesignRegionEdge.sides)
enum { REGION_EDGE_LEFT = 1, REGION_EDGE_RIGHT = 2, REGION_EDGE_TOP = 4, REGION_EDGE_BOTTOM = 8 };

// An object that rays just outside a region's border hit: what bounds an opening or a gap
// the region looks through (the region's own objects are what is seen through it)
typedef struct {
    MS_ObjRef obj;
    int samples;            // edge rays that hit this object first
    unsigned int sides;     // REGION_EDGE_* bits: on which sides of the rect
    float dist;             // nearest hit, metres from the eye
    Vector3 point;          // that nearest hit point
} DesignRegionEdge;

// A volume (V in spectator mode, --volume): an axis-aligned box in world space (map
// coordinates). World-space, so a map reload leaves it alone; an editor overlay, never
// written to the map.
// snip: a 3D snip (X in volume mode, `--volume ... snip`): the request also gets images of only what
// is inside it (docs/editor-tools.md 5)
typedef struct { BoundingBox box; bool snip; } DesignVolume;

// An object whose world bounds overlap a volume (models count by their world AABB)
typedef struct {
    MS_ObjRef obj;
    float shareOfVolume;    // overlap of the object's bounds with the volume / the volume
    float shareOfObject;    // the same overlap / the object's bounds (flat axes count as 1)
    bool fullyInside;       // the object's bounds lie inside the volume
} DesignVolumeObject;

// One image of a 3D snip: which side, the camera it is rendered with, its size
typedef struct {
    const char *side;       // "view", "front", "side", "top" (a literal)
    Camera3D camera;
    int width, height;
} DesignSnipView;
#define SNIP_VIEW_COUNT 4

// What a volume holds, computed at submit time by DesignerAnalyzeVolume
typedef struct {
    BoundingBox box;
    float snap;             // the snap step when it was submitted (metres)
    DesignVolumeObject *objects;    // by shareOfVolume descending (heap; DesignerFreeRequest)
    int objectCount;
    float empty;            // share of the grid cells whose centre is in no object's bounds
    int grid[3];            // that grid (x, y, z cells; product <= VOLUME_SAMPLES)
    DesignerHit floor;      // first surface straight down from the volume's centre (none: obj.kind NONE)
    double ms;              // time the analysis took
    bool snip;              // a 3D snip: the launcher writes its images (DesignSnipView, docs/editor-tools.md 5)
    DesignSnipView views[SNIP_VIEW_COUNT];  // snip: the cameras of its images (DesignerSnipViews)
    Image images[SNIP_VIEW_COUNT];          // snip: rendered at submit (main.c; data NULL: not rendered),
                                            //   unloaded by DesignerFreeVolume
} DesignVolumeInfo;

// --- World points (docs/editor-tools.md 1): volume corners, barrier clicks, shape placement
typedef enum {
    WORLD_POINT_SURFACE = 0,    // a surface hit as before (snapped on the hit face's axes; Ctrl: exact),
                                // the work plane when nothing is hit
    WORLD_POINT_PLANE,          // the work plane even over a surface (Alt held while clicking)
} WorldPointMode;
typedef enum { WORLD_POINT_NONE = 0, WORLD_POINT_ON_SURFACE, WORLD_POINT_ON_PLANE } WorldPointKind;
#define WORK_PLANE_MAX_DIST 2000.0f     // metres along the ray: farther crossings are no point


// What a region shows, computed at submit time by DesignerAnalyzeRegion (ray sampling)
typedef struct {
    Rectangle rect;         // clamped to the frame, whole pixels
    int gridW, gridH;       // sample grid (gridW * gridH <= REGION_SAMPLES)
    int samples;            // rays the shares count: gridW * gridH, or those inside a sketch's polygon
    MS_ObjRef centerObj;    // under the rect's centre; kind MS_OBJ_NONE = sky
    Vector3 centerPoint, centerNormal;
    float centerDist;       // from the eye, metres
    bool hasDepth;          // any sample hit something
    float depthMin, depthMax;   // distance from the eye over the samples that hit, metres
    DesignRegionObject *objects;    // every object hit, by samples descending (heap; DesignerFreeRequest)
    int objectCount;
    float sky;              // share of samples that hit nothing
    // Edge objects: rays on a ring edgeOffset px outside the rect (sides that leave the frame
    // are skipped), nearest first (heap; DesignerFreeRequest)
    DesignRegionEdge *edges;
    int edgeCount;
    int edgeSamples;        // rays on the ring
    float edgeSky;          // share of them that hit nothing
    float edgeOffset;       // px outside the rect
    double ms;              // time the analysis took
} DesignRegionInfo;

// --- Sketches (docs/editor-tools.md 4): strokes over the frozen frame of snip mode
typedef enum { SKETCH_FREE = 0, SKETCH_LINE, SKETCH_ARROW, SKETCH_CIRCLE } SketchKind;
#define SKETCH_COLOR_COUNT 4    // red, yellow, blue, white (scene-side constants in designer.c, not UI tokens)
#define SKETCH_SAMPLES 256      // world samples along a stroke at most (DesignerAnalyzeSketch)

typedef struct {
    SketchKind kind;
    int color;              // 0..SKETCH_COLOR_COUNT-1
    Vector2 *points;        // pixels of the frame, top-left origin (heap; a circle: 64 points on its rim)
    int pointCount, pointCap;
    bool closed;            // circles always; free strokes that end near their start
} DesignSketch;

// What a stroke touches, computed at submit time by DesignerAnalyzeSketch
typedef struct {
    DesignerHit start, end;         // what the first and last points hit
    Vector3 *worldPoints;           // the hit point of each sample along the stroke (heap)
    bool *worldHit;                 // per sample: something was hit (heap)
    int sampleCount;                // at most SKETCH_SAMPLES, evenly spaced along the stroke
    DesignRegionObject *objects;    // objects hit along the stroke, by samples descending (heap)
    int objectCount;
    bool hasRegion;                 // closed: the inside analysed like a region
    DesignRegionInfo region;        // over the rays inside the polygon (rect = the polygon's bounds)
} DesignSketchInfo;

// One request as it is submitted: a snapshot of everything the launcher writes into the
// bundle. Object indices refer to the scene at submit time (scene->version tells which load).
// Its arrays are heap copies: DesignerFreeRequest releases them.
typedef struct {
    char *prompt;
    Vector3 eye;
    float yaw, pitch;       // radians, project convention (yaw 0 looks toward +Z)
    float fovy;             // degrees
    int width, height;      // render size of view.png
    DesignerHit hit;
    MS_ObjRef *selected;
    int selectedCount;
    DesignRegionInfo *regions;
    int regionCount;
    DesignVolumeInfo *volumes;
    int volumeCount;
    DesignSketch *sketches;         // copies of the strokes (heap)
    DesignSketchInfo *sketchInfos;  // parallel to sketches[]
    int sketchCount;
    unsigned int mapVersion;
} DesignRequest;

// ======================================================================================
// Designer state (designer.c): one instance, owned by main()
// ======================================================================================

// What a selected box was, so the selection survives a map hot reload (see DesignerSync)
typedef struct {
    MS_ObjKind kind;
    BoundingBox box;        // world AABB (boxes: the box; models: their bounds)
    int line;               // map line of the object
    int file;               // the scene's map-text file of that line (MS_Ref.file)
    int nth;                // index among the objects of that kind on that line
    int group;              // group index at selection time (compared by name after a reload)
    char *groupName;        // heap copy, NULL = no group
} DesignerSelKey;

typedef struct {
    bool interactive;       // a visible window: may show/hide the mouse cursor

    DesignerHit hit;        // under the crosshair (refreshed by DesignerPick / DesignerUpdate)

    MS_ObjRef *selected;    // boxes, models, barriers and shapes, no duplicates (heap)
    DesignerSelKey *keys;   // parallel to selected[]
    int selectedCount, selectedCap, keyCap;
    int *selPos[MS_OBJ_PROBE + 1];      // per kind (MS_OBJ_BOX, MS_OBJ_MODEL, MS_OBJ_BARRIER, MS_OBJ_SHAPE, MS_OBJ_FOG_BANK, MS_OBJ_PROBE): object
    int selPosCap[MS_OBJ_PROBE + 1];    // index -> position in selected[] + 1, 0 = not selected (O(1) membership)
    unsigned int version;   // scene->version the indices refer to

    // Snip mode (C): screen regions dragged out over a frozen camera. Regions are
    // screen-space, so a map reload leaves them alone (what they show is computed at submit).
    bool snipping;          // snip mode on: camera frozen, cursor free, LMB drags regions
    DesignRegion *regions;  // heap
    int regionCount, regionCap;
    bool dragging;
    bool dragAdd;           // Shift was down at the drag start: add instead of replace
    Vector2 dragStart, dragEnd;
    // Sketches (snip mode, D: the pen; docs/editor-tools.md 4)
    bool pen;               // the pen is on (LMB draws strokes instead of rectangles)
    int penColor;           // 0..SKETCH_COLOR_COUNT-1 (keys 1-4)
    SketchKind penKind;     // F / L / A / O
    DesignSketch *sketches; // heap; dropped with the regions when snip mode ends
    int sketchCount, sketchCap;

    // Volume mode (V): world-space boxes made from crosshair clicks. The camera keeps
    // flying (except while the height is set); the arrows edit the active volume.
    bool volumeMode;
    int volumeStep;         // VOLUME_STEP_*: what the next click or the mouse does
    Vector3 volA, volB;     // snapped corner clicks of the volume being made
    float volBase;          // its bottom (y)
    float volHeight;        // its height before snapping (the mouse moves this)
    DesignVolume *volumes;  // heap
    int volumeCount, volumeCap;
    int activeVolume;       // index into volumes[] (edited by the arrows), -1 = none
    float volumeSnap;       // metres; 0 = VOLUME_SNAP_DEFAULT
    float angleSnap;        // degrees, the edit mode's rotate snap (SHIFT+N); 0 = ANGLE_SNAP_DEFAULT
    float workPlaneY;       // the work plane's height (docs/editor-tools.md 1.2), valid with workPlaneSet
    bool workPlaneSet;      // PGUP / PGDN or --work-plane set it; else it follows the rule of 1.2
    bool workPlaneFixed;    // --work-plane: workPlaneSet outlives volume mode (else leaving the mode unsets it)
    Vector3 eye, viewFwd;   // the camera of the last DesignerPickCamera (arrow directions)
    bool pickValid;         // hit is the pick of pickPos/pickTarget at pickVersion (the crosshair's,
    unsigned int pickVersion;   // or with pickCursor the cursor's at pickPx)
    Vector3 pickPos, pickTarget;
    Vector3 pickDir;        // the ray of that pick (from pickPos): the work plane's crossing
    bool pickCursor;
    Vector2 pickPx;
    bool editMode;          // edit mode (set by the caller every frame): the hit follows the cursor and
                            // an RMB press doesn't clear the selection (the caller does that on an RMB click)

    // Barriers (invisible walls; docs/user-guide.md "Barriers"). showBarriers: the overlay is on
    // (DesignerShowBarriers): it draws them and the pick sees them, nearer than the visible hit.
    // barrierPlace: the volume mode's three clicks make a barrier (edit mode, H); a finished one, or
    // the active volume turned into one (volume mode, H), waits in barrierBox until the edit mode
    // writes it (DesignerTakeBarrier, EDIT_BARRIER_ADD)
    bool showBarriers;
    // The variation overlay (SHIFT+O; varview.c) is on (DesignerShowAbsent): the pick also sees the
    // objects the variation on screen leaves out (`only` / `except`), by their bounds, nearer than the hit
    bool showAbsent;
    bool barrierPlace, barrierPending;
    BoundingBox barrierBox;

    // Notes (`note` lines, editor-only text; docs/user-guide.md "Notes"). showNotes: the overlay is
    // on (DesignerShowNotes): it draws them and edit mode's clicks can pick them. noteSelected: the
    // selected note (MS_Scene.notes index), -1 = none; a note is no object, so it is never in the
    // object selection: the two exclude each other
    bool showNotes;
    int noteSelected;
    Camera3D noteCam;       // the camera of the last DesignerShowNotes (what a click on a label is checked against)
    bool notePreview;       // the edit mode's note grab: the selected note is drawn at notePreviewPoint
    Vector3 notePreviewPoint;
    int promptNote;         // the prompt box types a note's text: PROMPT_NOTE_NEW (a new note) or the note's
                            // index (its text); PROMPT_NOTE_NONE: a request (ENTER sends it)

    // Prompt box
    bool promptOpen;
    char *prompt;           // heap, NUL-terminated once anything was typed (NULL = empty)
    int promptLen;          // bytes, excluding the terminating 0
    int promptCap;
    int cursor;             // byte offset, always on a UTF-8 codepoint boundary
    float wantX;            // Up/Down keep this x (pixels); < 0 = take it from the cursor
    int scroll;             // first visible wrapped line
    int freezeFrames;       // camera stays frozen this many more frames after the box closes

    MonoMsg message;        // HUD message (submit result, selection notes); freed by DesignerFree
    float messageTime;
    bool messageError;
} Designer;

enum { VOLUME_STEP_FIRST = 0, VOLUME_STEP_SECOND, VOLUME_STEP_HEIGHT };

typedef enum {
    DESIGNER_NONE = 0,
    DESIGNER_SUBMIT,        // Enter in the prompt box: main() renders the images and calls LauncherSubmit
    DESIGNER_NOTE_TEXT,     // Enter in the prompt box opened for a note's text (promptNote): the edit mode
                            // writes it (EditModeNoteText), then DesignerNoteTextDone
} DesignerAction;

#define PROMPT_NOTE_NONE    (-2)
#define PROMPT_NOTE_NEW     (-1)

// Casts a ray against scene->boxes (slab test) and models (MS_RaycastModel); obj.kind
// MS_OBJ_NONE when nothing is hit. Same result as MS_Raycast. Boxes that contain the ray
// origin are ignored (you can pick out of a box you're inside).
DesignerHit DesignerPick(Vector3 origin, Vector3 dir);

// Call once per frame before anything reads selected[]: after a map reload it remaps the
// selection onto the new world (same geometry anywhere, else same map line + group).
void DesignerSync(Designer *d);

// d->hit = what the camera's centre ray hits. Call after the camera moved, before drawing.
void DesignerPickCamera(Designer *d, Camera3D cam);
// d->hit = what the ray through pixel px of a w x h frame hits (the edit mode's free cursor)
void DesignerPickCursor(Designer *d, Camera3D cam, int w, int h, Vector2 px);
// The scene changed without a reload and its object indices are the same (a transform preview
// step): the selection keeps its indices instead of being remapped by geometry
void DesignerAdoptVersion(Designer *d);
// What the ray through pixel (x, y) of a w x h frame of `cam` hits (top-left origin, pixel
// centres at i + 0.5; the frame centre is the crosshair ray): --pick-at
DesignerHit DesignerPickAt(Camera3D cam, int w, int h, float x, float y);

// Spectator-mode input: clicks (selection, against d->hit, i.e. what the last frame
// showed under the crosshair), Enter (opens the prompt box) and all prompt editing.
// Call only in spectator mode, before the camera update.
DesignerAction DesignerUpdate(Designer *d, float dt);

// True while the prompt box is open, snip mode is on, a volume's height is being set, or
// the camera is still frozen after one of them: the caller must skip editor keys and camera
// movement then
bool DesignerCapturesInput(const Designer *d);
// True in volume mode: the arrow keys edit the active volume, so the spectator must not
// use them for viewpoints
bool DesignerTakesArrows(const Designer *d);

// Snip mode. Enter: freezes the camera, frees the cursor. Leave: drops the regions.
void DesignerSnipBegin(Designer *d);
void DesignerSnipEnd(Designer *d);
// Adds a region (pixels, clamped to a w x h frame; --region). False if empty (or out of memory).
bool DesignerAddRegion(Designer *d, Rectangle rect, int w, int h);

// Adds a volume (any two opposite corners; grown to VOLUME_MIN_SIZE per axis) and makes it
// the active one. False if a corner is not finite (or out of memory). --volume, Shift+V.
bool DesignerAddVolume(Designer *d, BoundingBox box);
// What volume `box` holds: overlapping objects, the empty share, the floor under it.
// out->objects is heap memory (DesignerFreeVolume, or DesignerFreeRequest).
void DesignerAnalyzeVolume(BoundingBox box, float snap, DesignVolumeInfo *out);
void DesignerFreeVolume(DesignVolumeInfo *v);

// What region `rect` (pixels of a w x h frame rendered with `cam`) shows: a regular grid of
// at most REGION_SAMPLES rays through pixel centres, plus one through the rect's centre.
// Also the edge objects: rays on a ring just outside the rect (out->edges).
// out->objects and out->edges are heap memory (DesignerFreeRegion, or DesignerFreeRequest).
void DesignerFreeRegion(DesignRegionInfo *r);
void DesignerAnalyzeRegion(Camera3D cam, int w, int h, Rectangle rect, DesignRegionInfo *out);

void DesignerOpenPrompt(Designer *d, const char *text);
// The HUD message (8 s as an error, else 4 s): Static takes a literal only; f formats (text of
// any other lifetime: "%s", text)
void DesignerMessageStatic(Designer *d, bool error, const char *literal);
void DesignerMessagef(Designer *d, bool error, const char *fmt, ...) MSG_PRINTF(3, 4);

// Selection helpers (also used by --select)
void DesignerClearSelection(Designer *d);
// Every box and model of line `line` of map-text file `file` (0: the main file)
void DesignerSelectLine(Designer *d, int file, int line);
// Adds one box or model to the selection (the edit mode's selection after an edit)
bool DesignerSelectObject(Designer *d, MS_ObjRef o);

// The snap step shared by volume mode and the edit mode (metres), and N's cycle through
// 0.1 / 0.25 / 0.5 / 1 / 2 m (returns the new step)
float DesignerSnap(const Designer *d);
float DesignerCycleSnap(Designer *d);
// The edit mode's angle snap (CTRL in a rotate; an editor-session value, not saved) and SHIFT+N's
// cycle through 1 / 5 / 15 / 45 / 90 degrees (returns the new step); Set: any step > 0 (--edit-modal)
float DesignerAngleSnap(const Designer *d);
float DesignerCycleAngleSnap(Designer *d);
void DesignerSetAngleSnap(Designer *d, float deg);
// The world point under `cursor` (pixels of a frame rendered with `cam`): a surface hit snapped as
// the volume corners always were, else (or with WORLD_POINT_PLANE) the work plane's crossing,
// snapped to the N grid in x and z (Ctrl: exact). *normal: the face normal, (0 1 0) on the plane.
// WORLD_POINT_NONE when neither is reached (docs/editor-tools.md 1.1)
WorldPointKind DesignerWorldPoint(const Designer *d, Camera3D cam, Vector2 cursor, WorldPointMode mode,
                                  Vector3 *out, Vector3 *normal);
// DesignerWorldPoint along the last pick's ray (DesignerPickCamera / DesignerPickCursor: the crosshair,
// or the edit mode's cursor) with its hit: no new ray cast (placing a shape at the cursor)
WorldPointKind DesignerPickWorldPoint(const Designer *d, WorldPointMode mode, Vector3 *out, Vector3 *normal);

// Sketches: add a stroke (--sketch; points are copied, a circle's are centre then a rim point and
// become its 64 rim points); what a stroke touches; freeing; drawing (marked: as view-marked.png
// wants them, strokes and labels; else the live look). DesignerDrawSketchesAlone: only the strokes,
// for sketch.png on a transparent target
bool DesignerAddSketch(Designer *d, SketchKind kind, int color, const Vector2 *pts, int n);
void DesignerAnalyzeSketch(Camera3D cam, int w, int h, const DesignSketch *s, DesignSketchInfo *out);
void DesignerFreeSketch(DesignSketch *s);
void DesignerFreeSketchInfo(DesignSketchInfo *i);
void DesignerDrawSketches(const Designer *d, int w, int h, bool marked);
void DesignerDrawSketchesAlone(const Designer *d, int w, int h);
// A stroke colour (0..SKETCH_COLOR_COUNT-1): its scene-side RGB, its name ("red", ...); a kind's name. A
// colour or kind out of range is a bug: an assert, NULL under NDEBUG
// ("free", "line", "arrow", "circle"): request.json and the help bar
Color DesignerSketchColor(int color);
const char *DesignerSketchColorName(int color);
const char *DesignerSketchKindName(SketchKind kind);

// The cameras of a 3D snip's images (DesignSnipView[SNIP_VIEW_COUNT]): view (the developer's
// direction), front, side, top, each framed to the box
void DesignerSnipViews(BoundingBox box, Camera3D viewCam, DesignSnipView *out);

// Leaves volume mode (cancels a volume being made)
void DesignerVolumeModeEnd(Designer *d);
// Volume mode on (V; the draw mode's V: docs/painting.md 13.1)
void DesignerVolumeModeBegin(Designer *d);
// A fog bank or probe as a box along its own axes (it stands on its position and turns about it)
MS_TurnedBox DesignerFloorBox(MS_ObjRef o);
// The barrier overlay on / off (the pick follows: it sees barriers only while they are shown)
void DesignerShowBarriers(Designer *d, bool on);
// The variation overlay on / off: the pick sees absent objects (by their bounds) only while it is on
void DesignerShowAbsent(Designer *d, bool on);
// Edit mode's H: the volume mode's three clicks (first corner, opposite footprint corner, height)
// make a barrier instead of a volume; RMB / ESC cancel it
void DesignerBarrierPlaceBegin(Designer *d);
// A barrier made by hand (placed, or a volume turned into one) and not written yet: true once, with
// its box (then it is taken)
bool DesignerTakeBarrier(Designer *d, BoundingBox *box);
// Every barrier as a translucent fill with wire edges in the overlay's colour (inside an R3D frame's
// target, depth-tested against it like the selection outlines)
void DesignerDrawBarriers(const Designer *d, Camera3D cam);
// The notes overlay on / off, and this frame's camera (a click on a label is checked against it)
void DesignerShowNotes(Designer *d, bool on, Camera3D cam);
// The note whose mark or label is under pixel px of a w x h frame (the camera of DesignerShowNotes; the
// topmost: the last drawn), -1 for none or while the overlay is off
int DesignerNoteAt(const Designer *d, Vector2 px, int w, int h);
// The prompt box for a note's text: note = PROMPT_NOTE_NEW (empty) or a note's index (its text)
void DesignerOpenNoteText(Designer *d, int note);
// After DESIGNER_NOTE_TEXT: ok closes the box, else it stays open with the text (the reason is shown)
void DesignerNoteTextDone(Designer *d, bool ok);
// Every note in view as a mark at its point and a label beside it (2D, over the scene and the
// other overlays); hidden behind what the pick sees, behind the camera and beyond NOTE_FAR
void DesignerDrawNotes(const Designer *d, Camera3D cam, int w, int h);
// 3D drawing over the scene, depth-tested against it with the overlay's bias (the draw mode's
// brush cursor uses the same as the selection outlines); End restores what 2D drawing expects
void DesignerBeginOverlay3D(Camera3D cam);
void DesignerEndOverlay3D(void);
// Inside DesignerBeginOverlay3D: an object's outline (a box's AABB, a turned box's, shape's or model's
// oriented box, pushed out a little) and its translucent faces, as the selection draws them
void DesignerDrawObjWires(MS_ObjRef o, Vector3 eye, Color c);
void DesignerDrawObjTint(MS_ObjRef o, Vector3 eye, Color c);

// After LauncherSubmit: closes the box (and clears the text) on success, keeps it on failure;
// msg is copied
void DesignerSubmitDone(Designer *d, bool ok, const char *msg);

// Fills the request from the designer and the camera (prompt, hit, selection, view,
// regions: analysed here, so this takes as long as DesignerAnalyzeRegion per region).
// False when out of memory (req is then empty). Release it with DesignerFreeRequest.
bool DesignerBuildRequest(const Designer *d, Camera3D cam, float yaw, float pitch,
                          int width, int height, DesignRequest *req);
void DesignerFreeRequest(DesignRequest *req);

// Index of an object among the objects of its kind made by its map line (the copy number
// of a `repeat`); objects of one line are consecutive, so this walks back over that line only
int DesignerObjNth(MS_ObjRef o);

// Material label of an object: its material, or for models "(own)" / "(own; slot N = name, ...)"
const char *DesignerMaterialLabel(MS_ObjRef o);

// Frees everything the designer allocated (selection, regions, prompt, scratch buffers)
void DesignerFree(Designer *d);

// 3D overlay on top of the R3D frame (call after R3D_End, with the frame's target bound,
// i.e. inside BeginDrawing or BeginTextureMode). Depth-tested against R3D's depth, which
// R3D_End copies into the target along with the colour. hover: also outline the box under
// the crosshair (the live view); false for view-marked.png (selection + hit point only).
void DesignerDrawOverlay(const Designer *d, Camera3D cam, bool hover);

// 2D: crosshair at the centre of a w x h target
void DesignerDrawCrosshair(int w, int h);

// HUD lines (selection, crosshair target) at (x, y); returns the height used
int DesignerDrawHud(const Designer *d, int x, int y);

// Screen regions on a w x h target. marked = false: the live look (rest of the screen
// dimmed while snipping or while regions are attached, outlines, numbers, pixel sizes,
// the snip-mode help line); true: outlines + numbers only (view-marked.png)
void DesignerDrawRegions(const Designer *d, int w, int h, bool marked);

// Volumes on a w x h target rendered with `cam` (the frame's target bound, after R3D_End,
// like DesignerDrawOverlay): wireframes (dim where hidden), numbers. marked = false: the
// live look (the volume being made, the active one brighter with its size, the volume-mode
// help line); true: wireframes + numbers only (view-marked.png). Nothing without volumes.
void DesignerDrawVolumes(const Designer *d, Camera3D cam, int w, int h, bool marked);

// Prompt box and the designer message (bottom of a w x h screen)
void DesignerDrawPrompt(Designer *d, int w, int h);

// --pick: prints the hit to stdout
void DesignerPrintHit(DesignerHit hit);

#endif
