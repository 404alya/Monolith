// The keybindings panel and the ESC menu
//
// Every key, one section per mode with sub-headings, from the key table (keytable.c), which the
// HUD's key-hint strip reads too (keyhints.c). ESC with nothing else to close shows a single "See
// keybindings" button (ENTER or a click opens the panel, ESC dismisses it). In the panel LEFT /
// RIGHT (or a click on a section tab) change the section, typing searches every section at once,
// UP / DOWN / PGUP / PGDN / HOME / END scroll, ESC or F1 closes. Keys are caps, descriptions wrap
// (UiListDrawVar). While the menu or the panel is open the camera and the editor keys are frozen
// and the cursor is free. The view-only build (MONOLITH_EDITING 0) lists only the keys that work
// there. Reference: docs/code/keyhints.md
#include "keyspanel.h"
#include "keytable.h"
#include <ctype.h>
#include <string.h>

#define ROW_COUNT       KeyRowCount()
#define SECTION_COUNT   KeySectionCount()
#define ROW(i)          (*KeyRowAt(i))

#define KEYS_W      260     // the keys column (px)
#define ROW_MIN     26      // a row of one line
#define HEAD_H      34      // a sub-heading band above a row
#define TEXT_PAD    4       // a row's text from its top
#define HINTS       "{<-} {->} section|type to search every section|{UP} {DOWN} scroll|{ESC} close"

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

// What this build lists (the editing build: everything but the VIEWING rows)
static bool RowShown(int item)
{
    return KeyRowInBuild(KeyRowAt(item), MONOLITH_EDITING);
}

static bool SectionShown(int s) { return MONOLITH_EDITING || !KeySectionEditing(s); }

static const char *SectionName(int s)
{
    return !MONOLITH_EDITING && s == 2 ? "Selecting" : KeySectionName(s);     // (view-only: no requests)
}

static bool Match(int item, const char *filter, void *user)
{
    (void)user;
    const KeyRow *r = KeyRowAt(item);
    return RowShown(item) &&
           (Contains(r->keys, filter) || Contains(r->action, filter) || Contains(SectionName(r->section), filter) ||
            Contains(r->sub, filter) || (r->hint && Contains(r->hint, filter)) || (r->words && Contains(r->words, filter)));
}

// Without a filter: only the rows of the current section
static bool MatchSection(int item, const char *filter, void *user)
{
    (void)filter;
    return ROW(item).section == *(const int *)user && RowShown(item);
}

static void Refilter(KeysPanel *k)
{
    if (k->list.filterLen > 0) UiListRefilter(&k->list, ROW_COUNT, Match, k);
    else {
        // UiListRefilter passes everything when the filter is empty: filter by section by hand
        k->list.rowCount = 0;
        for (int i = 0; i < ROW_COUNT; i++) {
            if (!MatchSection(i, "", &k->section)) continue;
            int *slot = MS_PUSH(k->list.rows, k->list.rowCount, k->list.rowCap);
            if (slot) *slot = i;
        }
        if (k->list.sel >= k->list.rowCount) k->list.sel = k->list.rowCount > 0 ? k->list.rowCount - 1 : 0;
        k->list.dirty = false;
    }
}

static void Close(KeysPanel *k)
{
    if (!k->open && !k->menu) return;
    k->open = k->menu = false;
    k->freezeFrames = 2;    // GLFW can report one big mouse jump when the cursor is captured again
    if (k->interactive) DisableCursor();
}

static void OpenPanel(KeysPanel *k)
{
    k->menu = false;
    k->open = true;
    UiListClear(&k->list);
    while (GetCharPressed()) {}     // (nothing typed before it opened goes into the search)
    Refilter(k);
    if (k->interactive) EnableCursor();
}

void KeysOpen(KeysPanel *k, const char *section)
{
    k->section = 0;
    for (int s = 0; section && s < SECTION_COUNT; s++)
        if (SectionShown(s) && Contains(SectionName(s), section)) { k->section = s; break; }
    OpenPanel(k);
}

bool KeysCapturesInput(const KeysPanel *k) { return k->menu || k->open || k->freezeFrames > 0; }

void KeysUpdate(KeysPanel *k, bool escFree)
{
    if (!k->menu && !k->open) {
        if (k->freezeFrames > 0) k->freezeFrames--;
        else if (escFree && IsKeyPressed(KEY_ESCAPE)) {
            k->menu = true;
            if (k->interactive) EnableCursor();
        }
        return;
    }
    if (k->menu) {
        bool click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(GetMousePosition(), k->button);
        if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || click) OpenPanel(k);
        else if (IsKeyPressed(KEY_ESCAPE) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) Close(k);
        while (GetCharPressed()) {}
        return;
    }
    if (IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_F1)) { Close(k); return; }
    int step = IsKeyPressed(KEY_RIGHT) ? 1 : IsKeyPressed(KEY_LEFT) ? -1 : 0;
    if (step && k->list.filterLen == 0) {
        do k->section = (k->section + step + SECTION_COUNT) % SECTION_COUNT;
        while (!SectionShown(k->section));
        k->list.sel = k->list.scroll = 0;
        Refilter(k);
    }
    UiListKeys(&k->list, k->visibleRows);
    if (k->list.dirty) Refilter(k);
}

// The heading above the row at list position pos, or NULL: the sub-heading where it changes; while
// searching every section, "Section / sub-heading" where either changes
static const char *Heading(const KeysPanel *k, int pos)
{
    const KeyRow *r = KeyRowAt(k->list.rows[pos]), *prev = pos > 0 ? KeyRowAt(k->list.rows[pos - 1]) : NULL;
    bool newSection = !prev || prev->section != r->section, newSub = newSection || strcmp(prev->sub, r->sub) != 0;
    if (k->list.filterLen > 0) {
        if (!newSub) return NULL;
        return r->sub[0] ? TextFormat("%s / %s", SectionName(r->section), r->sub) : SectionName(r->section);
    }
    return newSub && r->sub[0] ? r->sub : NULL;
}

static int LineH(void) { return UiLineHeight(UI_S) + 2; }

// A row's height: its heading band, then its description's lines (at least one row)
static int RowHeight(int pos, int *headH, void *user)
{
    const KeysPanel *k = user;
    const KeyRow *r = KeyRowAt(k->list.rows[pos]);
    *headH = Heading(k, pos) ? HEAD_H : 0;
    int lines = UiTextWrap(r->action, 0, 0, k->textW, LineH(), UI_S, UI_BODY, false);
    int body = lines * LineH() + 2 * TEXT_PAD;
    return *headH + (body > ROW_MIN ? body : ROW_MIN);
}

static void DrawRow(int pos, Rectangle row, int headH, bool selected, void *user)
{
    const KeysPanel *k = user;
    const KeyRow *r = KeyRowAt(k->list.rows[pos]);
    int x = (int)row.x + 12;
    const char *head = Heading(k, pos);
    if (head) UiTextBold(head, (int)row.x + 4, (int)row.y + headH - UiLineHeight(UI_M) - 4, UI_M, UI_INK);
    int ty = (int)row.y + headH + TEXT_PAD;
    UiHints(r->keys, x, ty, UI_S, selected ? UI_HOT : UI_INK);
    UiTextWrap(r->action, x + KEYS_W, ty, k->textW, LineH(), UI_S, selected ? UI_HOT : UI_BODY, true);
}

void KeysDraw(KeysPanel *k, int screenW, int screenH)
{
    if (k->menu || k->open) DrawRectangle(0, 0, screenW, screenH, UI_SCRIM);     // modal: dim the scene
    if (k->menu) {
        // One button in the middle of the screen
        const char *label = "See keybindings";
        int bw = UiMeasureBold(label, UI_L) + 48, bh = 44;
        const char *hint = "{ENTER} open|{ESC} back";
        int pw = (bw > UiHintsWidth(hint, UI_S) ? bw : UiHintsWidth(hint, UI_S)) + 48, ph = bh + 70;
        Rectangle panel = { (float)((screenW - pw) / 2), (float)((screenH - ph) / 2), (float)pw, (float)ph };
        UiSheet(panel);
        k->button = (Rectangle){ panel.x + (pw - bw) / 2.0f, panel.y + 20, (float)bw, (float)bh };
        // as UiButton: rest raised, hover lighter with white text, held white with black text
        bool hover = CheckCollisionPointRec(GetMousePosition(), k->button);
        bool held = hover && IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        UiRoundRect(k->button, UI_RADIUS, held ? UI_INK : hover ? UI_HOVER : UI_RAISED, BLANK);
        UiTextBold(label, (int)k->button.x + 24, (int)k->button.y + (bh - UiLineHeight(UI_L)) / 2, UI_L,
                   held ? UI_ON_INK : hover ? UI_HOT : UI_INK);
        UiHints(hint, (int)panel.x + (pw - UiHintsWidth(hint, UI_S)) / 2, (int)(k->button.y + bh + 14), UI_S, UI_DIM);
        return;
    }
    if (!k->open) return;
    float w = fminf(1100.0f, (float)screenW - 40.0f), h = fminf(660.0f, (float)screenH - 120.0f);
    Rectangle r = { ((float)screenW - w) / 2.0f, ((float)screenH - h) / 2.0f + 18.0f, w, h };
    // Section tabs above the list (click one to show it)
    int tx = (int)r.x, ty = (int)r.y - 34;
    for (int s = 0; s < SECTION_COUNT; s++) {
        if (!SectionShown(s)) continue;
        int tw = UiMeasure(SectionName(s), UI_S) + 20;
        Rectangle tab = { (float)tx, (float)ty, (float)tw, 28 };
        bool on = s == k->section && k->list.filterLen == 0;
        if (k->interactive && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(GetMousePosition(), tab)) {
            k->section = s;
            UiListClear(&k->list);
            Refilter(k);
            on = true;
        }
        // a toggle button on a dark base (legible over a bright sky): on = white with black text
        bool hover = !on && k->interactive && CheckCollisionPointRec(GetMousePosition(), tab);
        UiRoundRect(tab, UI_RADIUS, UI_PANEL, BLANK);
        UiRoundRect(tab, UI_RADIUS, on ? UI_INK : hover ? UI_HOVER : UI_RAISED, BLANK);
        UiText(SectionName(s), tx + 10, ty + (28 - UiLineHeight(UI_S)) / 2, UI_S, on ? UI_ON_INK : hover ? UI_HOT : UI_BODY);
        tx += tw + 6;
    }
    const char *title = k->list.filterLen > 0 ? "Keybindings: every section" : TextFormat("Keybindings: %s", SectionName(k->section));
    // the descriptions wrap to the row's width after the keys (the scroll bar's room kept always)
    k->textW = (int)r.width - 2 * 16 - 10 - 12 - KEYS_W - 8;
    k->visibleRows = UiListDrawVar(&k->list, r, title, RowHeight, DrawRow, k, HINTS);
}

void KeysFree(KeysPanel *k)
{
    UiListFree(&k->list);
    memset(k, 0, sizeof(*k));
}
