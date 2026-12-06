// Edit mode (M in spectator mode): manual object edits on the selection, without a request
// (editmode.c; the text edits themselves: mapedit.c)
#ifndef MONOLITH_EDITMODE_H
#define MONOLITH_EDITMODE_H

#include "common.h"
#include "designer.h"
#include "mapedit.h"
#include "transform.h"

typedef struct {
    bool active;            // M: edit mode on
    MapEditor ed;           // undo / redo history (kept when the mode is left)
    char **models;          // model files of the package listed in ASSETS.md (heap strings), sorted
    int modelCount, modelCap;
    MonoMsg message;        // the last edit or why it was refused (set on events only; freed with the mode)
    float messageTime;
    bool messageError;
    int warnKey;            // a request is open on this map: this key again within warnTime edits anyway
    float warnTime;
    int ackCount, ackNewest;    // the open requests the developer chose to edit beside
    float leaveWarnTime;    // M / ESC with unsaved edits warned: again within this leaves
    // The id panel (CTRL+I with objects of one line selected, or a whole group): the number being typed
    bool idOpen;
    char idText[12];
    int idLine, idFile, idHas, idNext; // the line and its map-text file, its id (0 = implicit), the next free id
    char *idGroup;          // a whole group's panel: its name (heap; NULL: a line's), idHas its id (0: none)
    TransformModal modal;   // G / ALT+R / S and the rotate gizmo (transform.c)
    // A selected note (Designer.noteSelected; docs/user-guide.md "Notes"): G's grab (the note follows the
    // cursor on the plane through its point facing the camera; X / Y / Z lock an axis) and SHIFT+U's new
    // note, waiting for its text in the prompt box (where it goes, and the object it follows)
    bool noteGrab;
    Vector3 noteGrabStart, noteGrabFrom;    // the note's point, and where the cursor's ray met the plane
    int noteGrabAxis;                       // 0..2 locked to that axis, -1 free
    Vector3 notePending;
    MS_ObjRef notePendingAnchor;
} EditMode;

typedef enum {
    EDITMODE_NONE = 0,
    EDITMODE_RELOADED,      // an edit / undo / redo changed the scene (live): re-apply the
                            // environment like after a hot reload (the selection is already set)
} EditModeResult;

// Spectator-mode input, after DesignerUpdate and only when the designer doesn't capture the
// keys: M toggles the mode; in it G / ALT+R / S and LMB on the rotate gizmo start the transform
// modal (transform.c; while it runs it takes every key and the mouse: call only this then, with the
// frozen camera), arrows / PGUP / PGDN move the selection (snap: N; SHIFT+N the angle snap), R /
// SHIFT+R turn it 90 / -90 degrees, ALT+SHIFT+R resets its rotation, L switches the gizmo's axes
// (global / local), DELETE removes it, CTRL+D
// duplicates it, CTRL+I gives the selection's line an id (the id panel; a whole group: the group's id),
// J sets the selection's pivot at the snap point nearest the cursor (a whole group: the group's), SHIFT+J
// removes it, T toggles `movable` on the selected lines (docs/movable-objects.md 9); plain I is the model
// picker's (modelpicker.c: main.c opens it). CTRL+Z / CTRL+SHIFT+Z
// (CTRL+Y) undo / redo, CTRL+S saves and CTRL+SHIFT+DELETE clears the list of edits a rebase
// could not apply, in spectator mode, in the mode or not. Every edit, undo and redo goes live
// (the working copy, mapedit.c); the map file is written by CTRL+S (or at once in auto save
// mode). While the id panel is open it takes every key (call it then even though the editor is
// "typing").
EditModeResult EditModeUpdate(EditMode *m, Designer *d, Camera3D cam, float dt);
// The transform modal runs: the camera is frozen, the cursor hidden, every key and click is its
bool EditModeModalRunning(const EditMode *m);
// --edit-modal (docs/live-editing.md 11.10): "<g|r|s> [lock] [typed]" (r: the ALT+R modal), "ring
// <x|y|z|xx|yy|zz|view> <deg> ...", "ball <dx> <dy> ..." open the mode and the modal on the
// selection (HUD shots), EditModeFinishModal then commits it (one edit, as LMB) or cancels it
// (everything back); "r90", "r-90", "reset", "rot <y> <p> <r>" apply that edit now (end 2, cancel:
// nothing; *reloaded: it went live); "gizmo [hover <x|y|z|view|ball>]" only shows the gizmo.
// false: a bad spec, or the edit was refused (the log says why)
bool EditModeOpenModal(EditMode *m, Designer *d, Camera3D cam, const char *spec, int end, bool *reloaded);
// The rotate gizmo: what is under the cursor px (call every frame before DesignerUpdate; enabled
// false when the cursor isn't the mode's, a panel has it or RMB flies). True: an LMB press there is
// the gizmo's (don't let it select)
bool EditModeGizmoHover(EditMode *m, Designer *d, Camera3D cam, Vector2 px, bool enabled);
// The gizmo and the pivot markers of the selection (2D, after R3D_End, on top of the scene): each
// selected line copy's pivot, or a whole group's, solid when the map writes it, hollow for the default
void EditModeDrawGizmo(EditMode *m, Designer *d, Camera3D cam);
EditModeResult EditModeFinishModal(EditMode *m, Designer *d, bool commit);
// The modal's axis guides (3D, after R3D_End, like DesignerDrawOverlay)
void EditModeDrawGuides(const EditMode *m, Camera3D cam);
// The id panel is open: every key is its (digits, BACKSPACE, ENTER, ESC); freeze the editor keys
bool EditModeCapturesInput(const EditMode *m);
// The id list (F5, idpanel.c) edits through these, as the mode's own keys do (the request warning
// with `key` as the key to press again, live, undoable, the selection becomes the edited objects):
// op on these objects (lights too, which the designer can't select); CTRL+I on the designer's
// selection (one line: the number field, several: the next free ids at once); the number
// field's keys while it is open (EditModeCapturesInput), in any spectator mode
EditModeResult EditModeApplyTo(EditMode *m, Designer *d, int key, const MS_ObjRef *sel, int selCount, const EditOp *op);
EditModeResult EditModeIdKey(EditMode *m, Designer *d);
// CTRL+D on whole groups (docs/editor-tools.md 3.3), and the groups panel's CTRL+D: each named group
// copied as a new group "<name> 2" (the next free number; EDIT_GROUP_DUPLICATE, one step each),
// shifted one footprint of all of them (whole snap steps) to the view's right; the copies become the
// selection. `key`: the request warning's key to press again
EditModeResult EditModeDuplicateGroups(EditMode *m, Designer *d, int key, const char *const *names, int count);
EditModeResult EditModeIdFieldUpdate(EditMode *m, Designer *d);
// Opens the id panel for the selection with this text typed (--edit-id, for HUD shots)
void EditModeOpenIdPanel(EditMode *m, Designer *d, const char *text);
// The arrow keys belong to the mode (not to the spectator's viewpoints), and G / R too
bool EditModeTakesArrows(const EditMode *m);
// After any reload from disk (MS_Poll, a renderer restart: newScene): unsaved edits are applied
// again on top of the changed file (MapEditRebase; the selection follows them), otherwise the
// undo history is dropped. A renderer restart that loaded the same file again shows the working
// copy again.
void EditModeSync(EditMode *m, Designer *d, bool newScene);
// Unsaved edits (0 before the first edit, and in auto save mode unless a write failed)
int EditModeUnsaved(const EditMode *m);
// CTRL+S: writes the working copy to the map file (and the draw mode's canvases: MapEditSaveAll),
// posts the outcome to the mode's HUD line and logs it ("monolith: %s": INFO for 0 / 1, WARNING
// for 2). Returns 0 saved, 1 nothing to save, 2 not saved (why: MS_LastError(), and the HUD)
unsigned char EditModeSave(EditMode *m);
// A request is open on the map: the first press of `key` after the last save warns (the HUD
// message), the same key again within 3 s goes ahead (true). The draw mode's strokes use it too
bool EditModeConfirm(EditMode *m, int key);
// Opens the mode without a key (--edit-mode)
void EditModeOpen(EditMode *m, Designer *d);
// HUD lines at (x, y), returns the height used (nothing while the mode is off and quiet)
int EditModeDrawHud(const EditMode *m, const Designer *d, int x, int y);
void EditModeFree(EditMode *m);
// models[] again from the package's models/ and ASSETS.md (EditModeOpen does it; the picker on
// every open, so a file recorded meanwhile shows up)
void EditModeScanModels(EditMode *m);
// Adds the model file (package-relative, one of models[]) at the designer's hit: snapped on the
// hit face's axes (N step), CTRL held: exact; after the hit object's line, in its group. One
// live edit (undoable); the selection becomes the new model
EditModeResult EditModeAddModel(EditMode *m, Designer *d, const char *modelPath);
// Adds a shape of kind `kind` (an MS_ShapeKind), 1 x 1 x 1 m (a plane 2 x 0 x 2), with the "default"
// material, at DesignerPickWorldPoint (the cursor's surface point; ALT held or nothing under the cursor:
// the work plane): standing on an upward face or the plane, hanging under a downward one, against a wall
// beside it. After the hit object's line (its group), else at the end of the main map file. One live
// edit (undoable, EDIT_SHAPE_ADD); the selection becomes the new shape (docs/editor-tools.md 2.8)
EditModeResult EditModeAddShape(EditMode *m, Designer *d, int kind);
// After DESIGNER_NOTE_TEXT: the prompt box's text becomes a new note (SHIFT+U without a selected note:
// at the point it was pressed at) or the note's new text; one live edit (EDIT_NOTE_ADD / EDIT_NOTE_TEXT),
// the note selected. The box closes when it was written, else it stays with the reason shown
EditModeResult EditModeNoteText(EditMode *m, Designer *d);

#endif
