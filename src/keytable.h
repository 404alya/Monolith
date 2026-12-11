// The editor's key table (keytable.c): one row per key and action, read by the keybindings panel
// (keyspanel.c) and the HUD's key-hint strip (keyhints.c), so the two can't fall out of step. Each row
// says where it works (the modes, the facts it needs or must not have, the build), its modifier, the
// panel's text and the strip's short hint. Pure data: no window, no scene (like drawkeys.c).
// Reference: docs/code/keyhints.md
#ifndef MONOLITH_KEYTABLE_H
#define MONOLITH_KEYTABLE_H

#include <stdbool.h>

// The mode that has the keys this frame: exactly one of these is KeyContext.mode. A row's `modes` is
// a mask of them. The strip hides itself while typing, in the panels and in draw mode (their own
// hints show there): those rows are listed in the keybindings panel only.
enum {
    KM_WALK     = 1u << 0,      // walking or flying (KF_FLYING), the player's view
    KM_SPECTATOR = 1u << 1,     // spectator mode: no edit, snip or volume mode
    KM_EDIT     = 1u << 2,      // the edit mode (M): no modal, no placement
    KM_MODAL    = 1u << 3,      // grab / rotate / scale with the mouse, a gizmo turn, a note's move
    KM_SNIP     = 1u << 4,      // snip mode (C), the pen off
    KM_PEN      = 1u << 5,      // snip mode with the pen on (D)
    KM_VOLUME   = 1u << 6,      // volume mode (V)
    KM_BARRIER  = 1u << 7,      // placing a barrier (H in the edit mode)
    KM_PICKER   = 1u << 8,      // the model picker (I in the edit mode)
    KM_PROMPT   = 1u << 9,      // typing: the prompt box, a note's text, an id or name field
    KM_SETTINGS = 1u << 10,     // the graphics settings (F2)
    KM_IDS      = 1u << 11,     // the id panel (F5)
    KM_GROUPS   = 1u << 12,     // the groups panel (F6)
    KM_INSPECT  = 1u << 13,     // the inspector panel (SHIFT+F3)
    KM_VARLIST  = 1u << 14,     // the list of variations (ALT+Y)
    KM_DRAW     = 1u << 15,     // draw mode (B)
    KM_ANY_VIEW = KM_SPECTATOR | KM_EDIT,
    KM_LISTS    = KM_PICKER | KM_IDS | KM_GROUPS | KM_INSPECT | KM_VARLIST,
    KM_STRIP    = KM_WALK | KM_SPECTATOR | KM_EDIT | KM_MODAL | KM_SNIP | KM_PEN | KM_VOLUME | KM_BARRIER,
};

// Facts about this frame (KeyContext.facts); a row's `need` (all set) and `unless` (none set)
enum {
    KF_FLYING       = 1u << 0,  // walk mode with fly on (F)
    KF_SELECTION    = 1u << 1,  // objects are selected
    KF_GROUP        = 1u << 2,  // the selection holds a whole group
    KF_NOTE         = 1u << 3,  // a note is selected (never together with objects)
    KF_VARIATIONS   = 1u << 4,  // the map has variations
    KF_BARRIERS     = 1u << 5,  // the barrier overlay is on
    KF_NOTES        = 1u << 6,  // the notes overlay is on
    KF_VAROVERLAY   = 1u << 7,  // the variation overlay is on
    KF_REQUESTS     = 1u << 8,  // the HUD lists a request (open or finished)
    KF_LAST_REQUEST = 1u << 9,  // a finished request recorded where it was made (R flies there)
    KF_FAILED_EDITS = 1u << 10, // the red list of edits a reload could not apply is up
    KF_VOLUMES      = 1u << 11, // volume mode has an active volume
    KF_STROKES      = 1u << 12, // the pen has drawn a stroke
    KF_DRAFT        = 1u << 13, // volume or barrier placement: a corner is down
    KF_GIZMO        = 1u << 14, // the rotate gizmo is shown
    KF_HAS_BARRIERS = 1u << 15, // the map has barrier lines
    KF_HAS_NOTES    = 1u << 16, // the map has note lines
};

// Modifiers (a row's `mod`, KeyContext.mods): the modifiers its key needs held
enum { KMOD_SHIFT = 1, KMOD_CTRL = 2, KMOD_ALT = 4 };

// Builds a row is listed in (KeyRow.only): 0 both, KB_EDITING the Linux editor, KB_VIEWING the
// view-only build (MONOLITH_EDITING 0, common.h)
enum { KB_EDITING = 1, KB_VIEWING = 2 };

// One key and what it does
typedef struct {
    int section;                // the keybindings panel's section (KeySectionName)
    const char *sub;            // the sub-heading inside the section the row goes under ("" none)
    const char *keys;           // UiHints markup of the key caps: "{CTRL+LMB}", "{1} .. {6}"
    unsigned char mod;          // KMOD_* held for it (the strip shows it while exactly these are held)
    unsigned modes;             // KM_* where it works
    unsigned need, unless;      // KF_* it needs all of / none of
    unsigned char only;         // KB_* or 0
    unsigned char rank;         // the strip shows it with no modifier held: 1 first, 2, 3 (0: never)
    const char *hint;           // the strip's words (<= KEY_HINT_MAX bytes); NULL: panel only
    const char *action;         // the panel's text: what happens, a sentence starting with a verb
    const char *hintOn;         // the strip's words instead while `onFact` holds (a toggle); NULL none
    unsigned onFact;
    const char *words;          // extra search words (old names the text no longer uses); NULL none
} KeyRow;

#define KEY_HINT_MAX 24

// What has the keys this frame (main.c fills it every frame)
typedef struct {
    unsigned mode;              // one KM_*
    unsigned facts;             // KF_*
    unsigned char mods;         // KMOD_* held now
    bool editing;               // the editing build (MONOLITH_EDITING)
} KeyContext;

int KeyRowCount(void);
const KeyRow *KeyRowAt(int i);          // NULL outside 0 .. KeyRowCount() - 1
int KeySectionCount(void);
const char *KeySectionName(int s);      // NULL outside the range
bool KeySectionEditing(int s);          // a section only the editing build lists

// The row is listed in this build (ignores the mode and facts: the panel's filter)
bool KeyRowInBuild(const KeyRow *r, bool editing);
// The row's key works in this context: the build, the mode and the facts (not the modifier)
bool KeyRowApplies(const KeyRow *r, const KeyContext *c);
// The strip lists the row: it applies and has a hint, and with no modifier held it has a rank,
// with modifiers held its `mod` is exactly those
bool KeyRowInStrip(const KeyRow *r, const KeyContext *c);
// The strip's words for the row in this context (hintOn while its fact holds)
const char *KeyRowHint(const KeyRow *r, const KeyContext *c);

#endif
