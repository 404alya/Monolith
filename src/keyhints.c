// keyhints -- the HUD's key-hint strip (keyhints.h; docs/code/keyhints.md)
//
// Each frame main.c fills a KeyContext and calls KeyHintsDraw. The strip takes the table's rows that
// KeyRowInStrip accepts, in order of rank (1, 2, 3) and then table order, and lays them out as
// "{KEY} words" items on one or two HUD lines; an item that doesn't fit is dropped. Nothing is
// allocated or stored: a measuring pass and a drawing pass lay out the same items.
#include "keyhints.h"
#include "common.h"
#include "ui.h"

#define MAX_LINES   2
#define LINE_GAP    2       // between the two lines
#define WORD_GAP    4       // a key's caps to its words

// The one mode that has the keys: a panel first (its keys win), then walk / draw, then the
// spectator's modes from the innermost out
static unsigned ModeOf(const KeyHintsState *s)
{
    if (s->settings) return KM_SETTINGS;
    if (s->ids) return KM_IDS;
    if (s->groups) return KM_GROUPS;
    if (s->picker) return KM_PICKER;
    if (s->varList) return KM_VARLIST;
    if (s->inspector) return KM_INSPECT;
    if (!s->spectator) return s->typing ? KM_PROMPT : KM_WALK;
    if (s->draw) return KM_DRAW;
    if (s->modal) return KM_MODAL;
    if (s->typing) return KM_PROMPT;
    if (s->barrier) return KM_BARRIER;
    if (s->snip) return s->pen ? KM_PEN : KM_SNIP;
    if (s->volume) return KM_VOLUME;
    return s->edit ? KM_EDIT : KM_SPECTATOR;
}

KeyContext KeyHintsContext(const KeyHintsState *s)
{
    KeyContext c = { .mode = ModeOf(s), .editing = MONOLITH_EDITING };
    const struct { bool on; unsigned fact; } facts[] = {
        { s->flying, KF_FLYING }, { s->selection, KF_SELECTION }, { s->group, KF_GROUP }, { s->note, KF_NOTE },
        { s->variations, KF_VARIATIONS }, { s->barriers, KF_BARRIERS }, { s->notes, KF_NOTES },
        { s->varOverlay, KF_VAROVERLAY }, { s->requests, KF_REQUESTS }, { s->lastRequest, KF_LAST_REQUEST },
        { s->failedEdits, KF_FAILED_EDITS }, { s->volumes, KF_VOLUMES },
        { s->strokes, KF_STROKES }, { s->draft, KF_DRAFT }, { s->gizmo, KF_GIZMO },
        { s->hasBarriers, KF_HAS_BARRIERS }, { s->hasNotes, KF_HAS_NOTES },
    };
    for (size_t i = 0; i < sizeof(facts) / sizeof(facts[0]); i++)
        if (facts[i].on) c.facts |= facts[i].fact;
    if (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT)) c.mods |= KMOD_SHIFT;
    if (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL)) c.mods |= KMOD_CTRL;
    if (IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT)) c.mods |= KMOD_ALT;
    return c;
}

bool KeyHintsShownIn(unsigned mode)
{
    return (mode & (KM_WALK | KM_SPECTATOR | KM_EDIT | KM_MODAL)) != 0;
}

// The order of the items: rank 1, 2, 3 with no modifier held; table order with one held (rank 0 too)
static int Passes(const KeyContext *c) { return c->mods ? 1 : 3; }
static bool InPass(const KeyRow *r, const KeyContext *c, int pass) { return c->mods || r->rank == pass + 1; }

static int ItemWidth(const KeyRow *r, const KeyContext *c)
{
    return UiHintsWidth(r->keys, UI_S) + WORD_GAP + UiMeasure(KeyRowHint(r, c), UI_S);
}

// Lays the items out; with draw false only measures: lineW[] gets each line's width. Returns the
// number of lines used.
static int Layout(const KeyContext *c, int x, int y, int maxW, int lineW[MAX_LINES], bool draw)
{
    int sep = UiHintsWidth("|", UI_S), line = 0, cx = 0;
    bool any = false;
    for (int l = 0; l < MAX_LINES; l++) if (!draw) lineW[l] = 0;
    for (int pass = 0; pass < Passes(c); pass++) {
        for (int i = 0; i < KeyRowCount(); i++) {
            const KeyRow *r = KeyRowAt(i);
            if (!InPass(r, c, pass) || !KeyRowInStrip(r, c)) continue;
            int w = ItemWidth(r, c);
            // this line, else the next one, else dropped (a later, shorter item may still fit)
            int l = line, at = cx > 0 ? cx + sep : 0;
            if (at + w > maxW) {
                if (line + 1 >= MAX_LINES || w > maxW) continue;
                l = line + 1;
                at = 0;
            }
            if (draw) {
                int ly = y + l * (UI_HUD_LINE + LINE_GAP) + (UI_HUD_LINE - UiLineHeight(UI_S)) / 2;
                if (at > 0) UiHints("|", x + at - sep, ly, UI_S, UI_TEXT);
                int kw = UiHints(r->keys, x + at, ly, UI_S, UI_TEXT);
                UiText(KeyRowHint(r, c), x + at + kw + WORD_GAP, ly, UI_S, UI_TEXT);
            } else lineW[l] = at + w;
            line = l;
            cx = at + w;
            any = true;
        }
    }
    return any ? line + 1 : 0;
}

void KeyHintsDraw(const KeyContext *c, int screenW, int bottom)
{
    if (!KeyHintsShownIn(c->mode)) return;
    int lineW[MAX_LINES];
    int x = 12, maxW = screenW / 2 - 2 * x;
    int lines = Layout(c, x, 0, maxW, lineW, false);
    if (lines == 0) return;
    int y = bottom - lines * UI_HUD_LINE - (lines - 1) * LINE_GAP;
    // the HUD's backdrop behind each line, as UiHudHints draws it
    for (int l = 0; l < lines; l++)
        DrawRectangle(x - 6, y + l * (UI_HUD_LINE + LINE_GAP), lineW[l] + 12, UI_HUD_LINE, UI_BACKDROP);
    Layout(c, x, y, maxW, lineW, true);
}
