// Unit check of the editor's key table (src/keytable.c; docs/code/keyhints.md): every row has a valid
// section, a mode, a description; a strip row's hint fits; the modifier named in the key caps is the
// row's `mod`; and no two rows give the same key the same job (same caps, same modifier, an
// overlapping mode and build, facts that can hold together). Plain C: ./build.sh test keytable.
#include "keytable.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

static void Fail(const char *what, int i, const KeyRow *r)
{
    printf("FAIL %s: row %d (%s %s)\n", what, i, r->keys, r->action);
    fails++;
}

// The modifiers the caps of `keys` name ("{CTRL+SHIFT+Z}": CTRL | SHIFT); -1 when two caps disagree
static int ModsOf(const char *keys)
{
    int mods = -1;
    for (const char *p = strchr(keys, '{'); p; p = strchr(p + 1, '{')) {
        const char *end = strchr(p, '}');
        if (!end) break;
        int m = 0;
        // a cap of a modifier alone ("{SHIFT}") or with a key ("{SHIFT+Y}", "{ALT+SHIFT}")
        if (!strncmp(p + 1, "SHIFT}", 6) || (end - p > 6 && !strncmp(end - 5, "SHIFT}", 6) && end[-6] == '+')) m |= KMOD_SHIFT;
        if (!strncmp(p + 1, "CTRL}", 5)) m |= KMOD_CTRL;
        if (!strncmp(p + 1, "ALT}", 4)) m |= KMOD_ALT;
        for (const char *q = p + 1; q < end; q++) {
            if (!strncmp(q, "SHIFT+", 6)) m |= KMOD_SHIFT;
            if (!strncmp(q, "CTRL+", 5)) m |= KMOD_CTRL;
            if (!strncmp(q, "ALT+", 4)) m |= KMOD_ALT;
        }
        if (mods >= 0 && mods != m) return -1;
        mods = m;
    }
    return mods < 0 ? 0 : mods;
}

// keys is only caps and separators ("{M} / {ESC}", "{LEFT} {RIGHT}", "{1} .. {4}"), no words like "drag"
static bool CapsOnly(const char *keys)
{
    bool inCap = false;
    for (const char *p = keys; *p; p++) {
        if (*p == '{') inCap = true;
        else if (*p == '}') inCap = false;
        else if (!inCap && *p != ' ' && *p != '/' && *p != '.') return false;
    }
    return true;
}

// The two rows name the same key: a shared cap when both are caps only, else the same text
static bool SameKey(const char *a, const char *b)
{
    if (!CapsOnly(a) || !CapsOnly(b)) return strcmp(a, b) == 0;
    for (const char *p = strchr(a, '{'); p; p = strchr(p + 1, '{')) {
        size_t n = (size_t)(strchr(p, '}') - p) + 1;
        for (const char *q = strchr(b, '{'); q; q = strchr(q + 1, '{'))
            if ((size_t)(strchr(q, '}') - q) + 1 == n && !strncmp(p, q, n)) return true;
    }
    return false;
}

// Two rows can be live in one frame for one build
static bool Overlap(const KeyRow *a, const KeyRow *b)
{
    if ((a->modes & b->modes) == 0) return false;
    if ((a->need & b->unless) || (b->need & a->unless)) return false;
    if ((a->only | b->only) == (KB_EDITING | KB_VIEWING)) return false;
    return true;
}

// docs/keys.md, the key list for people, made from the table: every section, sub-heading and row of
// the editing build in the panel's words (caps as `CTRL+S`). Returns a heap string.
static char *KeysMarkdown(void)
{
    size_t cap = 1 << 16, len = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
#define PUT(...) do { int n_ = snprintf(out + len, cap - len, __VA_ARGS__); \
                      while (n_ >= 0 && len + (size_t)n_ >= cap) { char *g_ = realloc(out, cap *= 2); if (!g_) { free(out); return NULL; } \
                          out = g_; n_ = snprintf(out + len, cap - len, __VA_ARGS__); } len += (size_t)n_; } while (0)
    PUT("# Keys\n\n");
    PUT("Every key of the editor, in the words of its keybindings panel (**ESC**, then **ENTER**). The HUD's key hints\n");
    PUT("at the bottom left show the keys that work right now; hold **SHIFT**, **CTRL** or **ALT** to see what that\n");
    PUT("modifier adds. **F1** steps through the HUD: with the key hints, without them, hidden.\n\n");
    PUT("This page is made from the key table (`src/keytable.c`) by `./build.sh test keytable -- --write`; the\n");
    PUT("test fails while it is out of step. Sections marked *editing build* are not in the view-only build.\n");
    for (int s = 0; s < KeySectionCount(); s++) {
        PUT("\n## %s%s\n", KeySectionName(s), KeySectionEditing(s) ? " (editing build)" : "");
        const char *sub = "";
        bool first = true;
        for (int i = 0; i < KeyRowCount(); i++) {
            const KeyRow *r = KeyRowAt(i);
            if (r->section != s || !KeyRowInBuild(r, true)) continue;
            if (first || strcmp(sub, r->sub) != 0) {
                if (r->sub[0]) PUT("\n### %s\n", r->sub);
                PUT("\n");
                sub = r->sub;
                first = false;
            }
            PUT("- ");
            // the caps as code spans, the words between them as they are
            for (const char *p = r->keys; *p; p++) {
                if (*p == '{' || *p == '}') PUT("`");
                else PUT("%c", *p);
            }
            PUT(": %s%s\n", r->action, r->only == KB_EDITING && !KeySectionEditing(s) ? " *(editing build)*" : "");
        }
    }
#undef PUT
    return out;
}

// argv[1]: docs/keys.md; with argv[2] "--write" the test writes it, else it checks it
static int CheckKeysDoc(int argc, char **argv)
{
    if (argc < 2) return 0;
    char *md = KeysMarkdown();
    if (!md) { printf("FAIL out of memory\n"); return 1; }
    int bad = 0;
    if (argc > 2 && !strcmp(argv[2], "--write")) {
        FILE *f = fopen(argv[1], "wb");
        bad = !f || fputs(md, f) < 0;
        if (f && fclose(f) != 0) bad = 1;
        printf(bad ? "FAIL could not write %s\n" : "wrote %s\n", argv[1]);
    } else {
        FILE *f = fopen(argv[1], "rb");
        size_t n = strlen(md);
        char *have = malloc(n + 2);
        size_t got = f && have ? fread(have, 1, n + 1, f) : 0;
        if (f) fclose(f);
        bad = got != n || memcmp(have, md, n) != 0;
        if (bad) printf("FAIL %s is out of step with the table: ./build.sh test keytable -- --write\n", argv[1]);
        free(have);
    }
    free(md);
    return bad;
}

int main(int argc, char **argv)
{
    int n = KeyRowCount(), sections = KeySectionCount(), conflicts = 0;
    if (n <= 0 || sections <= 0) { printf("FAIL empty table\n"); return 1; }
    for (int i = 0; i < n; i++) {
        const KeyRow *r = KeyRowAt(i);
        if (r->section < 0 || r->section >= sections) Fail("section out of range", i, r);
        if (r->modes == 0) Fail("no mode", i, r);
        if (!r->keys || !r->keys[0] || !r->action || !r->action[0]) Fail("empty keys or description", i, r);
        if (r->hint && (!r->hint[0] || strlen(r->hint) > KEY_HINT_MAX)) Fail("hint empty or too long", i, r);
        if (r->rank > 3 || (r->rank && !r->hint)) Fail("bad rank, or a ranked row without a hint", i, r);
        if (r->hintOn && (strlen(r->hintOn) > KEY_HINT_MAX || !r->onFact)) Fail("hintOn too long or without its fact", i, r);
        if (r->keys && strchr(r->keys, '{') && ModsOf(r->keys) != r->mod) Fail("caps and mod disagree", i, r);
        for (int j = i + 1; j < n; j++) {
            const KeyRow *o = KeyRowAt(j);
            if (!SameKey(r->keys, o->keys) || r->mod != o->mod || !Overlap(r, o)) continue;
            printf("CONFLICT row %d and %d: %s in modes %#x: \"%s\" / \"%s\"\n", i, j, r->keys, r->modes & o->modes,
                   r->action, o->action);
            conflicts++;
        }
    }
    // Each section lists at least one row in each build it is shown in
    for (int s = 0; s < sections; s++) {
        int inEdit = 0, inView = 0;
        for (int i = 0; i < n; i++) {
            const KeyRow *r = KeyRowAt(i);
            if (r->section != s) continue;
            inEdit += KeyRowInBuild(r, true);
            inView += KeyRowInBuild(r, false);
        }
        if (!inEdit || (!KeySectionEditing(s) && !inView)) { printf("FAIL section %s has no rows\n", KeySectionName(s)); fails++; }
    }
    // The conflict check itself: a shared cap is the same key, a qualified key ("{LMB} drag") is its own
    if (!SameKey("{M} / {ESC}", "{ESC}") || SameKey("{LMB} drag", "{LMB}") || SameKey("{1} .. {4}", "{5}")) {
        printf("FAIL SameKey\n");
        fails++;
    }
    // KeyRowApplies / KeyRowInStrip on a made-up row
    KeyRow y = { .section = 1, .keys = "{ALT+Y}", .action = "x", .hint = "their variation", .modes = KM_SPECTATOR,
                 .need = KF_SELECTION | KF_VARIATIONS, .mod = KMOD_ALT, .rank = 1 };
    KeyContext c = { .mode = KM_SPECTATOR, .facts = KF_SELECTION | KF_VARIATIONS, .editing = true };
    if (!KeyRowInStrip(&y, &c)) { printf("FAIL main row not in the strip\n"); fails++; }
    c.facts = KF_SELECTION;
    if (KeyRowApplies(&y, &c)) { printf("FAIL row applies without a needed fact\n"); fails++; }
    c.facts = KF_SELECTION | KF_VARIATIONS; c.mods = KMOD_CTRL;
    if (KeyRowInStrip(&y, &c)) { printf("FAIL ALT row shown with CTRL held\n"); fails++; }
    c.mods = KMOD_ALT;
    if (!KeyRowInStrip(&y, &c)) { printf("FAIL ALT row not shown with ALT held\n"); fails++; }

    fails += CheckKeysDoc(argc, argv);
    printf("%d rows, %d sections, %d conflicts\n", n, sections, conflicts);
    if (conflicts) fails++;
    printf(fails ? "keytable: FAILED\n" : "keytable: OK\n");
    return fails ? 1 : 0;
}
