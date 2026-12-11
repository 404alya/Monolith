// The HUD's key-hint strip (keyhints.c): the keys that do something in this frame's context, from the
// key table (keytable.h), as key caps and a few words at the bottom left. With a modifier held it lists
// only that modifier's keys. Draws nothing in the modes whose own hints show (typing, panels, draw
// mode, snip / volume / barrier placement with their help bars). Reference: docs/code/keyhints.md
#ifndef MONOLITH_KEYHINTS_H
#define MONOLITH_KEYHINTS_H

#include "keytable.h"
#include <stdbool.h>

// What main.c knows this frame, as plain answers (KeyHintsContext turns them into a KeyContext)
typedef struct {
    // who has the keys (checked in this order: panels, walk, draw, the modal, typing, placement, modes)
    bool settings, ids, groups, picker, varList, inspector;
    bool spectator, flying, draw, modal, typing, barrier, snip, pen, volume, edit;
    // facts (KF_*)
    bool selection, group, note, variations, barriers, notes, varOverlay, requests, lastRequest;
    bool failedEdits, volumes, strokes, draft, gizmo, hasBarriers, hasNotes;
} KeyHintsState;

// The context: the mode, the facts and the modifiers held now (IsKeyDown: scripted input drives it)
KeyContext KeyHintsContext(const KeyHintsState *s);
// The strip shows in this mode (walk, spectator, edit mode, the transform modal)
bool KeyHintsShownIn(unsigned mode);
// Draws the strip for c: at most two lines in the left half of the screen, whose lower edge is
// `bottom`; rows that don't fit are dropped, the least important first (rank, then table order)
void KeyHintsDraw(const KeyContext *c, int screenW, int bottom);

#endif
