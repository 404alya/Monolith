// mapedit -- manual map edits as minimal text edits to the map text, with undo / redo
//
// The map text stays the only source of truth: every edit changes the numbers on a line,
// deletes a line, splits a `repeat` line or adds lines, and leaves every other byte as it was.
// Every edit is a list of hunks (file, offset, old bytes, new bytes), so edit + undo gives back
// every file byte for byte; a map split into parts (imports) is edited in the file that holds the
// line. Also the edit script language of --apply-edits / --edit-script (with move-to-file and the
// group ops: a group is its name, every `group` statement with it in any file).
// Reference: docs/code/mapedit.md
#include "mapedit.h"
#include "mapids.h"
#include <stddef.h>
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>

#define FNV_OFFSET 14695981039346656037ULL
#define NUMBER_MAX 64       // longest number token the editor rewrites (bytes)

static unsigned long long Fnv1a64(const char *p, int n)
{
    unsigned long long h = FNV_OFFSET;
    for (int i = 0; i < n; i++) {
        h ^= (unsigned char)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

// ======================================================================================
// #region Strings and files
// ======================================================================================

typedef struct { char *s; int len, cap; bool oom; } StrBuf;

static void SbAdd(StrBuf *b, const char *p, int n)
{
    if (b->oom || n < 0) return;
    if (!MS_RESERVE(b->s, b->cap, b->len + n + 1)) { b->oom = true; return; }
    memcpy(b->s + b->len, p, (size_t)n);
    b->len += n;
    b->s[b->len] = '\0';
}

static void SbStr(StrBuf *b, const char *s) { SbAdd(b, s, (int)strlen(s)); }

// Formatted text of one number or short phrase (bounded scratch)
static void SbFmt(StrBuf *b, const char *fmt, ...)
{
    char tmp[512];
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, arg_ptr);
    va_end(arg_ptr);
    SbAdd(b, tmp, n < (int)sizeof(tmp) ? n : (int)sizeof(tmp) - 1);
}

static char *ReadFileBytes(const char *path, int *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = NULL;
    int len = 0, cap = 0;
    for (;;) {
        if (!MS_RESERVE(buf, cap, len + 65536 + 1) || len > MS_MAX_FILE_BYTES) {
            free(buf);
            if (fclose(f) != 0) fprintf(stderr, "monolith: %s: %s\n", path, strerror(errno));
            return NULL;
        }
        size_t got = fread(buf + len, 1, 65536, f);
        len += (int)got;
        if (got < 65536) break;
    }
    bool err = ferror(f);
    if (fclose(f) != 0) fprintf(stderr, "monolith: %s: %s\n", path, strerror(errno));
    if (err) { free(buf); return NULL; }
    buf[len] = '\0';
    *size = len;
    return buf;
}

// Written in place (not a temp file + rename): the file keeps its inode and permissions,
// and the hot reload settles over partial writes anyway (MS_Poll re-reads for 2 s)
static bool WriteFileBytes(const char *path, const char *data, int size)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, (size_t)size, f) == (size_t)size;
    return (fclose(f) == 0) && ok;
}

// A decimal with at most `decimals` places, trailing zeros dropped, never "-0"
static void FormatNum(double v, int decimals, char *out, int outSize)
{
    if (decimals < 0) decimals = 0;
    if (decimals > 9) decimals = 9;
    double scale = pow(10.0, decimals);
    v = round(v * scale) / scale;
    if (v == 0.0) v = 0.0;
    snprintf(out, outSize, "%.*f", decimals, v);
    char *dot = strchr(out, '.');
    if (dot) {
        char *e = out + strlen(out) - 1;
        while (e > dot && *e == '0') *e-- = '\0';
        if (e == dot) *e = '\0';
    }
    if (strcmp(out, "-0") == 0) snprintf(out, outSize, "0");
}

// #endregion

// ======================================================================================
// #region Line analysis: the tokens of one statement and what each number means
// ======================================================================================

typedef struct { int s, e; bool quoted; } LTok;    // [s, e) of the line; quoted: with the quotes

enum { ST_BOX, ST_LIGHT, ST_MODEL, ST_FOG_BANK, ST_PROBE, ST_NOTE };     // ST_NOTE: a `note` line (no object: its point is posTok[0..2])
#define POS_MAX 16          // positional numbers of a statement: waffle 5, light 3 + clip 6

typedef struct {
    const char *text;
    int len;
    LTok *tok;
    int n, cap;
    int comment;            // offset of the '#' that starts the comment, len = none
    int idTok, id;          // `id n`: its token index (-1 = none)
    int reps;
    int repTok[3], repEnd[3];       // first token of each `repeat`, and one past its last
    int repN[3], repFrom[3];
    double repD[3][3];
    float repDf[3][3];
    int kw;                 // the primitive keyword
    int kind;               // ST_*
    char prim[16];
    int posTok[POS_MAX], posAxis[POS_MAX], posCount;
    int rotTok;             // model, box, block: the `rot` key, -1
    int scaleTok, scaleN;   // model: the `scale` key (-1) and its 1 or 3 numbers
    int zTok;               // model: the z of the position
    // `pivot …` and `movable` (docs/movable-objects.md 1; object lines only): Analyze moves their
    // tokens behind the line's other tokens (tok[] is then not in line order: every splice is by byte
    // offset, so the rewrites don't mind), so the primitive's numbers and keys keep their indices
    int pivotTok, pivotWords;   // the `pivot` key (-1 = none) and the words after it (3 for x y z)
    unsigned char pivotForm;    // MS_PivotForm (MS_PIVOT_DEFAULT: none written)
    signed char pivotSign[3];   // a relative form's signs per own axis
    int pivotPos;               // `pivot x y z`: posTok index of its x (its numbers are positional, shifted
                                // and split like a position), -1 otherwise
    int movableTok;             // the `movable` flag, -1 = none
    int macroTok;               // the `macro` key (its name after it; behind the others too), -1 = none
    int lastEnd;                // the end of the line's last token in line order (where a key is appended;
                                // before the variants)
    // Variations (docs/variations.md 1; docs/code/mapedit.md "Variations"). tok[n .. all) are the line's
    // `variant "<v>" …` tokens (everything from the first `variant` on): Analyze keeps them behind the
    // others, so every index above is the line's own; the loops over a line's keys stop at n.
    int all;                    // the tokens with the variants (n without any)
    int presTok, presEnd;       // `only` / `except` "<v>"…: its word and one past its last name (-1: none)
    int varByte;                // the byte where the variants start (len: none)
    struct VarSeg *var;         // the variants in line order (heap)
    int varCount, varCap;
    int numFirst, numCount;     // the line's own numbers (the run a variant's numbers replace): first token
    signed char numAxis[8];     //   and how many; per number its axis 0..2, -1 for a size / count / direction
    int keyAt;                  // the byte a new `rot` (or a model's `scale`) is written at: after the numbers
    int rotEnd;                 // ... a model's new `scale`: after the line's own `rot`, else keyAt
    // The positional numbers this statement does not edit (extra): the variants' (a whole line edited in
    // variation 0), or the line's own and the other variants' (one variation's view, ViewOf). Shifted by
    // `repeat`, split and duplicated like posTok, never moved or turned by the op (heap)
    struct XPos { int tok, axis; } *x;
    int xCount, xCap;
    bool rotBelow;              // a view whose `rot` is a variant's while the line (or a variant nearer the
                                // root) writes one too: a dropped rot is written `no rot`
    bool view;                  // a view of one variation (ViewOf): tok[] is its own copy
} Stmt;

// One `variant "<v>"… <numbers> <keys>` of a line: tokens [first, end) of Stmt.tok (first: the word)
typedef struct VarSeg {
    int first, end;
    int nameFirst, nameCount;
    int numFirst, numCount;     // its numbers (0: none)
    int keyFirst;               // its keys [keyFirst, end)
    int rotTok, scaleTok, scaleN, pivotTok, pivotWords, clipTok;    // the keys an edit rewrites (-1: none)
    unsigned char pivotForm;
    signed char pivotSign[3];
    unsigned noKeys;            // VS_* bits of its `no <key>`s
} VarSeg;

enum { VS_ROT = 1, VS_SCALE = 2, VS_PIVOT = 4, VS_CLIP = 8 };

static void StmtFree(Stmt *st)
{
    free(st->tok);
    free(st->var);
    free(st->x);
    st->tok = NULL;
    st->var = NULL;
    st->x = NULL;
    st->cap = st->varCap = st->xCap = 0;
}

static bool TokIs(const Stmt *st, int i, const char *word)
{
    if (i < 0 || i >= st->all || st->tok[i].quoted) return false;
    int n = st->tok[i].e - st->tok[i].s;
    return (int)strlen(word) == n && memcmp(st->text + st->tok[i].s, word, (size_t)n) == 0;
}

static bool TokCopy(const Stmt *st, int i, char *out, int outSize)
{
    if (i < 0 || i >= st->all) return false;
    int n = st->tok[i].e - st->tok[i].s;
    if (n >= outSize) return false;
    memcpy(out, st->text + st->tok[i].s, (size_t)n);
    out[n] = '\0';
    return true;
}

static bool TokNum(const Stmt *st, int i, double *d, float *f)
{
    char buf[NUMBER_MAX];
    if (i < 0 || i >= st->all || st->tok[i].quoted || !TokCopy(st, i, buf, sizeof(buf))) return false;
    char *end;
    double v = strtod(buf, &end);
    if (end == buf || *end) return false;
    if (d) *d = v;
    if (f) *f = strtof(buf, NULL);     // the parser's value (ParseFloat)
    return true;
}

static bool TokInt(const Stmt *st, int i, int *out)
{
    char buf[NUMBER_MAX];
    if (!TokCopy(st, i, buf, sizeof(buf))) return false;
    char *end;
    long v = strtol(buf, &end, 10);
    if (end == buf || *end || v < 0 || v > INT_MAX) return false;
    *out = (int)v;
    return true;
}

// Decimal places a number token is written with (exponent forms: 9)
static int TokDecimals(const Stmt *st, int i)
{
    const char *p = st->text + st->tok[i].s, *e = st->text + st->tok[i].e;
    for (const char *q = p; q < e; q++) if (*q == 'e' || *q == 'E') return 9;
    const char *dot = memchr(p, '.', (size_t)(e - p));
    return dot ? (int)(e - dot - 1) : 0;
}

// Splits the line like the runtime's tokenizer: words, "..." strings, '#' ends the line
static bool Tokenize(Stmt *st)
{
    st->n = st->all = 0;
    st->comment = st->len;
    int p = 0;
    if (st->len >= 3 && memcmp(st->text, "\xEF\xBB\xBF", 3) == 0) p = 3;
    for (;;) {
        while (p < st->len && (st->text[p] == ' ' || st->text[p] == '\t')) p++;
        if (p >= st->len) break;
        if (st->text[p] == '#') { st->comment = p; break; }
        LTok t = { p, p, false };
        if (st->text[p] == '"') {
            const char *close = memchr(st->text + p + 1, '"', (size_t)(st->len - p - 1));
            if (!close) return false;
            t.e = (int)(close - st->text) + 1;
            t.quoted = true;
        } else {
            while (t.e < st->len && st->text[t.e] != ' ' && st->text[t.e] != '\t' && st->text[t.e] != '#' && st->text[t.e] != '"') t.e++;
        }
        LTok *slot = MS_PUSH(st->tok, st->n, st->cap);
        if (!slot) return false;
        *slot = t;
        p = t.e;
        st->all = st->n;
    }
    return true;
}

// Reads the statement's prefixes, keyword and positional numbers. False with a reason.
// A line of two opposite corners: `box`, or `barrier` (an invisible wall written like a box)
static bool CornerPrim(const char *prim) { return strcmp(prim, "box") == 0 || strcmp(prim, "barrier") == 0; }
// A line of a block's numbers (centre x z, floor, sizes): `block`, or `shape <kind>` (Stmt.kw is then
// the kind word, so kw + 1.. are the numbers as after `block`)
static bool BlockPrim(const char *prim) { return strcmp(prim, "block") == 0 || strcmp(prim, "shape") == 0; }

// The axis word of a relative pivot ("+x" .. "-z"): *axis 0..2, *sign -1 / +1 (the parser's PivotAxis)
static bool PivotAxisWord(const char *s, int n, int *axis, int *sign)
{
    if (n != 2 || (s[0] != '+' && s[0] != '-') || s[1] < 'x' || s[1] > 'z') return false;
    *axis = s[1] - 'x';
    *sign = s[0] == '+' ? 1 : -1;
    return true;
}

// The words after a `pivot` key at token k (as the parser reads them, docs/movable-objects.md 1.1):
// `x y z`, `center`, `face ±a`, `edge ±a ±b`, `corner ±x ±y ±z`; *words: how many, *form and sign[] the
// pivot. False: not a pivot the parser would take
static bool PivotWordsAt(const Stmt *st, int k, int *words, unsigned char *form, signed char sign[3])
{
    sign[0] = sign[1] = sign[2] = 0;
    if (TokNum(st, k + 1, NULL, NULL)) {
        if (!TokNum(st, k + 2, NULL, NULL) || !TokNum(st, k + 3, NULL, NULL) || TokNum(st, k + 4, NULL, NULL)) return false;
        *words = 3;
        *form = MS_PIVOT_POINT;
        return true;
    }
    static const char *const WORDS[] = { "center", "face", "edge", "corner" };
    int w = 0;
    while (w < 4 && !TokIs(st, k + 1, WORDS[w])) w++;
    if (w == 4) return false;
    for (int i = 0; i < w; i++) {
        int a, s;
        if (k + 2 + i >= st->n || st->tok[k + 2 + i].quoted ||
            !PivotAxisWord(st->text + st->tok[k + 2 + i].s, st->tok[k + 2 + i].e - st->tok[k + 2 + i].s, &a, &s) || sign[a])
            return false;
        sign[a] = (signed char)s;
    }
    *words = 1 + w;
    *form = (unsigned char)(MS_PIVOT_CENTER + w);
    return true;
}

// Takes the `pivot …` key and the `movable` flag of an object line out of tok[from ..] (as the parser's
// TakePivotKeys) and puts their tokens behind the others, so the primitive's numbers and keys keep their
// indices. A run of them followed by a number (between a primitive's numbers or a key's) is refused.
static bool TakePivotTokens(Stmt *st, int from, const char **why)
{
    LTok taken[8];
    int nTaken = 0, o = from, pivotAt = -1, movableAt = -1;
    for (int i = from; i < st->n; ) {
        int run = 0;
        if (TokIs(st, i, "pivot")) {
            if (pivotAt >= 0 || !PivotWordsAt(st, i, &st->pivotWords, &st->pivotForm, st->pivotSign)) {
                *why = "bad pivot (only one per line: pivot x y z | center | face .. | edge .. | corner ..)";
                return false;
            }
            pivotAt = nTaken;
            run = 1 + st->pivotWords;
        } else if (TokIs(st, i, "movable")) {
            if (movableAt >= 0) { *why = "movable is written twice"; return false; }
            movableAt = nTaken;
            run = 1;
        }
        if (run == 0) { st->tok[o++] = st->tok[i++]; continue; }
        if (i + run < st->n && TokNum(st, i + run, NULL, NULL)) { *why = "unexpected line layout (a pivot or movable between numbers)"; return false; }
        for (int k = 0; k < run; k++) taken[nTaken++] = st->tok[i + k];
        i += run;
    }
    memcpy(st->tok + o, taken, sizeof(LTok) * (size_t)nTaken);
    st->pivotTok = pivotAt >= 0 ? o + pivotAt : -1;
    st->movableTok = movableAt >= 0 ? o + movableAt : -1;
    return true;
}

// Takes `macro NAME` (the id header's name of the line's id, docs/map-code.md 8) out of tok[from ..] in the
// same way. It belongs to the id: a rewrite that drops the id or makes a line with a new one drops it
static bool TakeMacroTokens(Stmt *st, int from, const char **why)
{
    for (int i = from; i + 1 < st->n; i++) {
        if (!TokIs(st, i, "macro")) continue;
        if (i + 2 < st->n && TokNum(st, i + 2, NULL, NULL)) { *why = "unexpected line layout (a macro between numbers)"; return false; }
        LTok key = st->tok[i], name = st->tok[i + 1];
        memmove(&st->tok[i], &st->tok[i + 2], sizeof(LTok) * (size_t)(st->n - i - 2));
        st->tok[st->n - 2] = key;
        st->tok[st->n - 1] = name;
        return true;
    }
    return true;
}

// The values key tok[k] of a variant takes (as the parser's VarKeyValues reads them; at most up to end)
static int VarKeyValues(const Stmt *st, int k, int end)
{
    int avail = end - k - 1, c = 0;
    if (k >= st->all || st->tok[k].quoted || avail <= 0) return 0;
    if (TokIs(st, k, "pivot")) {
        if (TokNum(st, k + 1, NULL, NULL)) c = 3;
        else c = TokIs(st, k + 1, "face") ? 2 : TokIs(st, k + 1, "edge") ? 3 : TokIs(st, k + 1, "corner") ? 4 : 1;
    } else if (TokIs(st, k, "collide")) {
        if (TokIs(st, k + 1, "box"))
            while (c < avail && TokIs(st, k + 1 + c, "box")) c += 7;
        else c = 1;
    } else if (TokIs(st, k, "material") || TokIs(st, k, "model") || TokIs(st, k, "shape") || TokIs(st, k, "origin") ||
               TokIs(st, k, "shadow") || (st->tok[k].e - st->tok[k].s > 9 && memcmp(st->text + st->tok[k].s, "material.", 9) == 0))
        c = 1;
    else while (c < avail && TokNum(st, k + 1 + c, NULL, NULL)) c++;
    return c < avail ? c : avail;
}

// The VS_* bit of key word token k (0: another key)
static unsigned VarKeyBit(const Stmt *st, int k)
{
    return TokIs(st, k, "rot") ? VS_ROT : TokIs(st, k, "scale") ? VS_SCALE : TokIs(st, k, "pivot") ? VS_PIVOT
         : TokIs(st, k, "clip") ? VS_CLIP : 0;
}

// Reads the variants tok[n .. all) into st->var (each `variant`, its names, numbers and keys). False with a
// reason when they can't be read the way the parser reads them
static bool ReadVariants(Stmt *st, const char **why)
{
    st->varCount = 0;
    for (int i = st->n; i < st->all; ) {
        VarSeg x = { .first = i, .nameFirst = i + 1, .rotTok = -1, .scaleTok = -1, .pivotTok = -1, .clipTok = -1 };
        int j = i + 1;
        while (j < st->all && st->tok[j].quoted) j++;
        x.nameCount = j - x.nameFirst;
        if (x.nameCount == 0) { *why = "a variant without the names of its variations"; return false; }
        x.numFirst = j;
        while (j < st->all && TokNum(st, j, NULL, NULL)) j++;
        x.numCount = j - x.numFirst;
        x.keyFirst = j;
        while (j < st->all && !TokIs(st, j, "variant")) {
            if (TokIs(st, j, "no")) {
                x.noKeys |= VarKeyBit(st, j + 1);
                j += 2;
                continue;
            }
            int c = VarKeyValues(st, j, st->all);
            if (TokIs(st, j, "rot")) x.rotTok = j;
            else if (TokIs(st, j, "scale")) { x.scaleTok = j; x.scaleN = c; }
            else if (TokIs(st, j, "clip")) x.clipTok = j;
            else if (TokIs(st, j, "pivot")) {
                // (the words as the line's own pivot reads them: bounded by the variant's end)
                int saveAll = st->all;
                st->all = j + 1 + c;
                bool ok = PivotWordsAt(st, j, &x.pivotWords, &x.pivotForm, x.pivotSign);
                st->all = saveAll;
                if (!ok) { *why = "a variant's pivot can't be read"; return false; }
                x.pivotTok = j;
            }
            j += 1 + c;
        }
        x.end = j;
        if (x.rotTok >= 0 && x.rotTok + 3 >= x.end) { *why = "a variant's rot can't be read"; return false; }
        if (x.clipTok >= 0 && x.clipTok + 6 >= x.end) { *why = "a variant's clip can't be read"; return false; }
        VarSeg *slot = MS_PUSH(st->var, st->varCount, st->varCap);
        if (!slot) { *why = "out of memory"; return false; }
        *slot = x;
        i = j;
    }
    return true;
}

// Appends an extra positional number (Stmt.x): token tok with axis
static bool AddExtra(Stmt *st, int tok, int axis)
{
    struct XPos *x = MS_PUSH(st->x, st->xCount, st->xCap);
    if (!x) return false;
    x->tok = tok;
    x->axis = axis;
    return true;
}

// The positional numbers of variant x: its numbers (the line's axes), a `pivot x y z`, a light's `clip`
static bool VarSegExtras(Stmt *st, const VarSeg *x)
{
    bool ok = true;
    for (int i = 0; i < x->numCount && i < st->numCount; i++)
        if (st->numAxis[i] >= 0) ok = ok && AddExtra(st, x->numFirst + i, st->numAxis[i]);
    if (x->pivotTok >= 0 && x->pivotForm == MS_PIVOT_POINT)
        for (int a = 0; a < 3; a++) ok = ok && AddExtra(st, x->pivotTok + 1 + a, a);
    if (x->clipTok >= 0 && st->kind == ST_LIGHT)
        for (int a = 0; a < 6; a++) ok = ok && AddExtra(st, x->clipTok + 1 + a, a % 3);
    return ok;
}

static bool Analyze(Stmt *st, const char *text, int len, const char **why)
{
    st->text = text;
    st->len = len;
    st->idTok = st->rotTok = st->zTok = st->scaleTok = -1;
    st->scaleN = 0;
    st->reps = st->posCount = 0;
    st->pivotTok = st->movableTok = st->pivotPos = st->macroTok = -1;
    st->pivotWords = 0;
    st->pivotForm = MS_PIVOT_DEFAULT;
    st->pivotSign[0] = st->pivotSign[1] = st->pivotSign[2] = 0;
    st->presTok = st->presEnd = -1;
    st->varCount = st->xCount = 0;
    st->numFirst = st->numCount = 0;
    st->rotBelow = st->view = false;
    memset(st->repN, 0, sizeof(st->repN));
    memset(st->repFrom, 0, sizeof(st->repFrom));
    if (!Tokenize(st)) { *why = "cannot read the line"; return false; }
    // (the variants: everything from the first `variant` on, behind the line's own tokens)
    for (int i = 0; i < st->n; i++)
        if (TokIs(st, i, "variant")) { st->n = i; break; }
    st->varByte = st->n < st->all ? st->tok[st->n].s : len;
    st->lastEnd = st->n > 0 ? st->tok[st->n - 1].e : 0;
    int t = 0;
    for (;;) {
        if (TokIs(st, t, "id")) {
            if (!TokInt(st, t + 1, &st->id)) break;
            st->idTok = t;
            t += 2;
        } else if ((TokIs(st, t, "only") || TokIs(st, t, "except")) && st->presTok < 0) {
            int e = t + 1;
            while (e < st->n && st->tok[e].quoted) e++;
            if (e == t + 1) break;
            st->presTok = t;
            st->presEnd = e;
            t = e;
        } else if (TokIs(st, t, "repeat") && st->reps < 3) {
            int r = st->reps;
            st->repTok[r] = t;
            if (!TokInt(st, t + 1, &st->repN[r])) break;
            for (int a = 0; a < 3; a++)
                if (!TokNum(st, t + 2 + a, &st->repD[r][a], &st->repDf[r][a])) { *why = "bad repeat"; return false; }
            t += 5;
            st->repFrom[r] = 0;
            if (TokIs(st, t, "from")) {
                if (!TokInt(st, t + 1, &st->repFrom[r])) break;
                t += 2;
            }
            st->repEnd[r] = t;
            st->reps++;
        } else break;
    }
    st->kw = t;
    if (t >= st->n || !TokCopy(st, t, st->prim, sizeof(st->prim))) { *why = "not an object line"; return false; }
    if (TokIs(st, t, "note")) {         // `note "text" x y z [size px] [color R G B]`: no pivot, no repeat
        st->kind = ST_NOTE;
        if (st->reps > 0 || t + 4 >= st->n || !st->tok[t + 1].quoted) { *why = "unexpected note line layout"; return false; }
        for (int a = 0; a < 3; a++) { st->posTok[st->posCount] = t + 2 + a; st->posAxis[st->posCount++] = a; }
        for (int k = 0; k < st->posCount; k++)
            if (!TokNum(st, st->posTok[k], NULL, NULL)) { *why = "unexpected note line layout"; return false; }
        return true;
    }
    if (!TokIs(st, t, "group") && !TakeMacroTokens(st, t + 1, why)) return false;
    if (!TokIs(st, t, "light") && !TokIs(st, t, "fogbank") && !TokIs(st, t, "probe") && !TokIs(st, t, "group") && !TakePivotTokens(st, t + 1, why)) return false;
    for (int k = t + 1; k + 1 < st->n; k++) if (TokIs(st, k, "macro")) st->macroTok = k;
    if (TokIs(st, t, "light")) {
        st->kind = ST_LIGHT;
        int nPos = TokIs(st, t + 1, "dir") ? 0 : 3, nDir = TokIs(st, t + 1, "point") ? 0 : 3;
        for (int a = 0; a < nPos; a++) { st->posTok[st->posCount] = t + 2 + a; st->posAxis[st->posCount++] = a; }
        st->numFirst = t + 2;
        st->numCount = nPos + nDir;
        for (int a = 0; a < nPos + nDir; a++) st->numAxis[a] = (signed char)(a < nPos ? a : -1);
        // (a repeated clip key: the positions' room is for one, the last, which is the one the light gets)
        int clip = -1;
        for (int k = t + 2 + nPos + nDir; k < st->n; k++)
            if (TokIs(st, k, "clip")) clip = k;
        if (clip >= 0)
            for (int a = 0; a < 6; a++) { st->posTok[st->posCount] = clip + 1 + a; st->posAxis[st->posCount++] = a % 3; }
    } else if (TokIs(st, t, "fogbank") || TokIs(st, t, "probe")) {      // x y z sx sy sz, then keys
        st->kind = TokIs(st, t, "probe") ? ST_PROBE : ST_FOG_BANK;
        for (int a = 0; a < 3; a++) { st->posTok[st->posCount] = t + 1 + a; st->posAxis[st->posCount++] = a; }
        st->numFirst = t + 1;
        st->numCount = 6;
        for (int a = 0; a < 6; a++) {
            st->numAxis[a] = (signed char)(a < 3 ? a : -1);
            if (!TokNum(st, t + 1 + a, NULL, NULL)) { *why = st->kind == ST_PROBE ? "unexpected probe line layout" : "unexpected fogbank line layout"; return false; }
        }
        for (int k = t + 7; k < st->n; k++) if (TokIs(st, k, "rot")) st->rotTok = k;
        for (int a = 0; st->rotTok >= 0 && a < 3; a++)
            if (!TokNum(st, st->rotTok + 1 + a, NULL, NULL)) { *why = "bad rot"; return false; }
    } else if (TokIs(st, t, "model")) {
        st->kind = ST_MODEL;
        for (int a = 0; a < 3; a++) { st->posTok[st->posCount] = t + 2 + a; st->posAxis[st->posCount++] = a; }
        st->numFirst = t + 2;
        st->numCount = 3;
        for (int a = 0; a < 3; a++) st->numAxis[a] = (signed char)a;
        st->zTok = t + 4;
        for (int k = t + 5; k < st->n; k++) {
            if (TokIs(st, k, "rot")) st->rotTok = k;
            if (TokIs(st, k, "scale")) {
                st->scaleTok = k;
                st->scaleN = 0;
                while (k + 1 + st->scaleN < st->n && TokNum(st, k + 1 + st->scaleN, NULL, NULL)) st->scaleN++;
            }
        }
    } else {
        unsigned char axes[8];
        bool shape = TokIs(st, t, "shape");     // (a block's numbers after the kind word)
        if (shape) st->kw = ++t;
        int argc = MS_PrimitiveArgs(shape ? "block" : st->prim, axes);
        if (argc < 0) { *why = "not an object line"; return false; }
        st->kind = ST_BOX;
        st->numFirst = t + 1;
        st->numCount = argc < 8 ? argc : 8;
        for (int a = 0; a < argc; a++) {
            bool pos = axes[a] >= MS_AXIS_X && axes[a] <= MS_AXIS_Z;
            if (a < 8) st->numAxis[a] = (signed char)(pos ? axes[a] - MS_AXIS_X : -1);
            if (pos) {
                st->posTok[st->posCount] = t + 1 + a;
                st->posAxis[st->posCount++] = axes[a] - MS_AXIS_X;
            }
        }
        if (argc == 6 && TokIs(st, t + 7, "rot")) {     // box / block ... rot yaw pitch roll
            for (int a = 0; a < 3; a++)
                if (!TokNum(st, t + 8 + a, NULL, NULL)) { *why = "bad rot"; return false; }
            st->rotTok = t + 7;
        }
    }
    // (where a new key goes: right after the line's own numbers, before its keys and variants)
    int lastNum = st->numFirst + st->numCount - 1;
    st->keyAt = st->numCount > 0 && lastNum < st->n ? st->tok[lastNum].e : st->lastEnd;
    st->rotEnd = st->rotTok >= 0 ? st->tok[st->rotTok + 3].e : st->keyAt;
    // (a world pivot's numbers last: shifted by `repeat`, moved and split like a position)
    if (st->pivotForm == MS_PIVOT_POINT) {
        st->pivotPos = st->posCount;
        for (int a = 0; a < 3; a++) { st->posTok[st->posCount] = st->pivotTok + 1 + a; st->posAxis[st->posCount++] = a; }
    }
    for (int k = 0; k < st->posCount; k++)
        if (!TokNum(st, st->posTok[k], NULL, NULL)) { *why = "unexpected line layout"; return false; }
    // The variants: their positional numbers are the extras of the whole line (variation 0)
    if (st->n < st->all) {
        if (!ReadVariants(st, why)) return false;
        for (int i = 0; i < st->varCount; i++)
            if (!VarSegExtras(st, &st->var[i])) { *why = "out of memory"; return false; }
    }
    return true;
}

static int CopyCount(const Stmt *st)
{
    int n = 1;
    for (int r = 0; r < st->reps; r++) n *= st->repN[r];
    return n;
}

static int LevelCount(const Stmt *st, int r) { return r < st->reps ? st->repN[r] : 1; }

// Global repeat indices (with `from`) of local copy c
static void CopyIndices(const Stmt *st, int c, int g[3])
{
    for (int r = 2; r >= 0; r--) {
        int cnt = LevelCount(st, r);
        int i = c % cnt;
        c /= cnt;
        g[r] = r < st->reps ? i + st->repFrom[r] : 0;
    }
}

// Positional number k of every one the line has: posTok[] (the ones the op edits), then the extras
// (Stmt.x: the variants' numbers, or in a view the line's own and the other variants')
static int PosAll(const Stmt *st) { return st->posCount + st->xCount; }
static int PosTokAt(const Stmt *st, int k) { return k < st->posCount ? st->posTok[k] : st->x[k - st->posCount].tok; }
static int PosAxisAt(const Stmt *st, int k) { return k < st->posCount ? st->posAxis[k] : st->x[k - st->posCount].axis; }

// The decimal world value of positional number k (PosTokAt) for copy indices g (double: what the
// line means; the floats the parser makes are SimValue's)
static double WorldValue(const Stmt *st, int k, const int g[3])
{
    double v;
    TokNum(st, PosTokAt(st, k), &v, NULL);
    if (st->reps == 0) return v;
    int a = PosAxisAt(st, k);
    double off = 0.0;
    for (int r = 0; r < st->reps; r++) off += g[r] * st->repD[r][a];
    return off + v;
}

// Decimal places for a new value of positional number k: at least 6 (micrometres), more
// when the line already uses more
static int ValueDecimals(const Stmt *st, int k)
{
    int d = TokDecimals(st, PosTokAt(st, k));
    for (int r = 0; r < st->reps; r++) for (int a = 0; a < 3; a++) d = d > TokDecimals(st, st->repTok[r] + 2 + a) ? d : TokDecimals(st, st->repTok[r] + 2 + a);
    return d > 6 ? d : 6;
}

// #endregion

// ======================================================================================
// #region Rewriting a line: splices of the original bytes
// ======================================================================================

typedef struct { int s, e; int repOff, repLen; } Splice;   // [s, e) of the line -> pool bytes

typedef struct {
    Splice *sp;
    int n, cap;
    StrBuf pool;
    bool oom;
} Rewrite;

static void RwReset(Rewrite *w) { w->n = 0; w->pool.len = 0; }

static void RwSet(Rewrite *w, int s, int e, const char *rep, int repLen)
{
    Splice *x = MS_PUSH(w->sp, w->n, w->cap);
    if (!x) { w->oom = true; return; }
    *x = (Splice){ s, e, w->pool.len, repLen };
    SbAdd(&w->pool, rep, repLen);
}

static void RwStr(Rewrite *w, int s, int e, const char *rep) { RwSet(w, s, e, rep, (int)strlen(rep)); }

static int CompareSplices(const void *a, const void *b)
{
    const Splice *x = a, *y = b;
    return x->s != y->s ? (x->s < y->s ? -1 : 1) : (x->e < y->e ? -1 : x->e > y->e);
}

// The line with the splices applied (they must not overlap; an insertion has s == e)
static void RwBuild(Rewrite *w, const Stmt *st, StrBuf *out)
{
    // (qsort with a NULL array is undefined even for 0 elements: a line no splice changes)
    if (w->n > 1) qsort(w->sp, (size_t)w->n, sizeof(Splice), CompareSplices);
    int p = 0;
    for (int i = 0; i < w->n; i++) {
        SbAdd(out, st->text + p, w->sp[i].s - p);
        SbAdd(out, w->pool.s + w->sp[i].repOff, w->sp[i].repLen);
        p = w->sp[i].e;
    }
    SbAdd(out, st->text + p, st->len - p);
    if (w->pool.oom) out->oom = true;
}

// Removes tokens [from, to) (next to each other in the line) with the blanks after them up to the next
// token of the line, if one follows (by bytes: tok[] may hold a pivot's tokens out of line order)
static void RwDropTokens(Rewrite *w, const Stmt *st, int from, int to)
{
    int e = st->tok[to - 1].e, p = e;
    while (p < st->len && (st->text[p] == ' ' || st->text[p] == '\t')) p++;
    if (p < st->comment && p < st->len) e = p;
    RwStr(w, st->tok[from].s, e, "");
}

// Removes tokens [from, to) (next to each other in the line) with the blanks before them
static void RwDropTokensBefore(Rewrite *w, const Stmt *st, int from, int to)
{
    int s = st->tok[from].s;
    while (s > 0 && (st->text[s - 1] == ' ' || st->text[s - 1] == '\t')) s--;
    RwStr(w, s, st->tok[to - 1].e, "");
}

// Removes the comment with the blanks before it
static void RwDropComment(Rewrite *w, const Stmt *st)
{
    if (st->comment >= st->len) return;
    int s = st->comment;
    while (s > 0 && (st->text[s - 1] == ' ' || st->text[s - 1] == '\t')) s--;
    RwStr(w, s, st->len, "");
}

static void RwNumber(Rewrite *w, const Stmt *st, int tok, double v, int decimals)
{
    char buf[NUMBER_MAX];
    FormatNum(v, decimals, buf, sizeof(buf));
    RwStr(w, st->tok[tok].s, st->tok[tok].e, buf);
}

static void RwId(Rewrite *w, const Stmt *st, int id)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "id %d ", id);
    if (st->idTok >= 0) RwDropTokens(w, st, st->idTok, st->idTok + 2);
    int at = st->tok[0].s;
    RwStr(w, at, at, buf);
}

// Removes the line's `macro` (its id goes, or the text becomes a line with another id)
static void RwDropMacro(Rewrite *w, const Stmt *st)
{
    if (st->macroTok >= 0) RwDropTokensBefore(w, st, st->macroTok, st->macroTok + 2);
}

// `repeat n dx dy dz [from k]` for level r with the line's own dx dy dz text
static void RwRepeat(Rewrite *w, const Stmt *st, int r, int count, int from)
{
    StrBuf b = { 0 };
    SbFmt(&b, "repeat %d", count);
    for (int a = 0; a < 3; a++) {
        SbStr(&b, " ");
        const LTok *t = &st->tok[st->repTok[r] + 2 + a];
        SbAdd(&b, st->text + t->s, t->e - t->s);
    }
    if (from > 0) SbFmt(&b, " from %d", from);
    if (b.oom) w->oom = true;
    else RwSet(w, st->tok[st->repTok[r]].s, st->tok[st->repEnd[r] - 1].e, b.s, b.len);
    free(b.s);
}

// #endregion

// ======================================================================================
// #region Pieces of a split `repeat` line
// ======================================================================================

typedef struct { int count[3], from[3]; } Piece;    // per repeat level: copies and first global index

// The parser's float of positional number k for copy g of the original line
static float SimOriginal(const Stmt *st, int k, const int g[3])
{
    float v;
    TokNum(st, PosTokAt(st, k), NULL, &v);
    if (st->reps == 0) return v;
    int a = PosAxisAt(st, k);
    float off = 0.0f;
    for (int r = 0; r < st->reps; r++) off += (float)g[r] * st->repDf[r][a];
    return off + v;
}

static bool LevelChanged(const Stmt *st, const Piece *pc, int r)
{
    return pc->count[r] != st->repN[r] || pc->from[r] != st->repFrom[r];
}

// A piece with the levels in fold[] folded: a folded level loses its `from` (its from * d
// goes into the position numbers) and disappears when it has one copy left; the other
// changed levels are written as `repeat n dx dy dz from k`. Exact when every copy gets the
// same floats as before. vals[k] / decs[k]: the new decimal of positional number k.
static bool FoldExact(const Stmt *st, const Piece *pc, const bool *fold, double *vals, int *decs)
{
    bool kept[3] = { false, false, false };
    int keptReps = 0;
    for (int r = 0; r < st->reps; r++) {
        kept[r] = !fold[r] || pc->count[r] > 1;
        keptReps += kept[r];
    }
    int all = PosAll(st);
    float *vf = malloc(sizeof(float) * (size_t)(all > 0 ? all : 1));
    for (int k = 0; k < all; k++) {
        double v;
        TokNum(st, PosTokAt(st, k), &v, NULL);
        int a = PosAxisAt(st, k);
        for (int r = 0; r < st->reps; r++)
            if (fold[r]) v += pc->from[r] * st->repD[r][a];
        decs[k] = ValueDecimals(st, k);
        vals[k] = v;
        char buf[NUMBER_MAX];
        FormatNum(v, decs[k], buf, sizeof(buf));
        if (vf) vf[k] = strtof(buf, NULL);
    }
    if (!vf) return false;      // (out of memory: not folded; the piece keeps `from`, exact anyway)
    bool shifted = keptReps > 0, exact = true;
    int total = pc->count[0] * pc->count[1] * pc->count[2];
    for (int c = 0; c < total && exact; c++) {
        int j[3] = { c / (pc->count[1] * pc->count[2]), (c / pc->count[2]) % pc->count[1], c % pc->count[2] };
        int g[3];
        for (int r = 0; r < 3; r++) g[r] = pc->from[r] + j[r];
        for (int k = 0; k < all && exact; k++) {
            int a = PosAxisAt(st, k);
            float p = vf[k];
            if (shifted) {
                float off = 0.0f;
                for (int r = 0; r < st->reps; r++)
                    if (kept[r]) off += (float)(fold[r] ? j[r] : g[r]) * st->repDf[r][a];
                p = off + vf[k];
            }
            float o = SimOriginal(st, k, g);
            exact = memcmp(&p, &o, sizeof(float)) == 0;
        }
    }
    free(vf);
    return exact;
}

// The text of an untouched piece. keepHead: it keeps the line's id and comment (the first
// piece of the line), else both are dropped. Each changed level is folded (plain numbers)
// where that stays exact, outer levels first; the rest keep `from`. The variants' numbers are
// folded with the line's own (they are shifted by `repeat` alike)
static void PieceText(Rewrite *w, const Stmt *st, const Piece *pc, bool keepHead, StrBuf *out)
{
    RwReset(w);
    if (!keepHead) {
        if (st->idTok >= 0) RwDropTokens(w, st, st->idTok, st->idTok + 2);
        RwDropMacro(w, st);
        RwDropComment(w, st);
    }
    int all = PosAll(st);
    double *vals = malloc(sizeof(double) * (size_t)(all > 0 ? all : 1));
    int *decs = malloc(sizeof(int) * (size_t)(all > 0 ? all : 1));
    if (!vals || !decs) {
        free(vals);
        free(decs);
        out->oom = true;
        return;
    }
    bool fold[3] = { false, false, false };
    for (int r = 0; r < st->reps; r++) {
        if (!LevelChanged(st, pc, r)) continue;
        fold[r] = true;
        if (!FoldExact(st, pc, fold, vals, decs)) fold[r] = false;
    }
    FoldExact(st, pc, fold, vals, decs);     // (vals of the final choice)
    bool anyShift = false;
    for (int r = 0; r < st->reps; r++) {
        if (!LevelChanged(st, pc, r)) continue;
        if (fold[r] && pc->count[r] == 1) RwDropTokens(w, st, st->repTok[r], st->repEnd[r]);
        else RwRepeat(w, st, r, pc->count[r], fold[r] ? 0 : pc->from[r]);
        anyShift = anyShift || (fold[r] && pc->from[r] != 0);
    }
    if (anyShift)
        for (int k = 0; k < all; k++) RwNumber(w, st, PosTokAt(st, k), vals[k], decs[k]);
    RwBuild(w, st, out);
    free(vals);
    free(decs);
}

// #endregion

// ======================================================================================
// #region Transforms: one copy as its own line, or the whole line
// ======================================================================================

typedef struct {
    const EditOp *op;
    int nextId;             // the next free `id` (taken with NEXT_ID)
    bool idsOut;            // an id past the largest int was needed: the patch is refused
    Rewrite rw;
    bool refused;           // a refusal was given (its reason is in MS_LastError())
    int lineEntity;         // an entity of the line being rewritten (a model's relative pivot: LinePivot), -1
    double turnAbout[3];    // the point the last RwTransform turned about (the op's pivot, the line's, or its centre)
    // An op in a variation (EditOp.variation > 0; docs/variations.md 8.3): what its splices changed
    bool editedBase;        // a value of a line itself (every variation without its own value follows)
    bool editedVariant;     // a value a variant writes
    bool absentEdited;      // a line the variation on screen leaves out (only / except)
    int varLines;           // EDIT_IN_ENV / EDIT_IN_SWAP: +1 a line added, -n n lines removed, 0 replaced
    bool sharedVariant;     // a view's value came from a variant that names several variations
} Ctx;

// A refusal: the reason goes straight to the last error (MS_SetError) and C->refused is set.
// Returns false, so a check can `return Refuse(C, ...)`.
static bool Refuse(Ctx *C, const char *fmt, ...) MSG_PRINTF(2, 3);

// The next free id, taken. Past the largest int there is none: the same id again, and BuildPatch refuses the patch
static int NextId(Ctx *C)
{
    if (C->nextId == INT_MAX) { C->idsOut = true; return INT_MAX; }
    return C->nextId++;
}

static bool Refuse(Ctx *C, const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    char *why = MonoStrv(fmt, arg_ptr);
    va_end(arg_ptr);
    MS_SetError("%s", why ? why : "out of memory");
    free(why);
    C->refused = true;
    return false;
}

static double NormalizeYaw(double y)
{
    y = fmod(y, 360.0);
    if (y > 180.0) y -= 360.0;
    if (y <= -180.0) y += 360.0;
    return y;
}

// ---- Turns about any axis or a pivot, scales and sizes (the transform modal's ops) ----
//
// Each op maps the line's positional numbers (a whole line: its own numbers, the copies'
// `repeat` steps with it when the op has a pivot; one copy: its world numbers) and
// rewrites the other numbers it changes (block sizes, a model's `rot` and `scale`). A whole
// line with a pivot: copy g is base + sum g_r d_r, so M(copy - P) + P is the line with
// base' = M(base - P) + P and d' = M d (M linear: a turn or the factors).

#define EDIT_PI 3.14159265358979323846

typedef struct { double m[3][3]; } Mat3;

static Mat3 MatMul(Mat3 a, Mat3 b)
{
    Mat3 r;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

static void MatVec(const Mat3 *m, const double v[3], double out[3])
{
    double r[3];
    for (int i = 0; i < 3; i++) r[i] = m->m[i][0] * v[0] + m->m[i][1] * v[1] + m->m[i][2] * v[2];
    memcpy(out, r, sizeof(r));
}

// sin / cos of degrees, exact (0, 1, -1) for multiples of 90
static void SinCosDeg(double deg, double *sn, double *cs)
{
    double q = deg / 90.0;
    if (q == floor(q) && fabs(q) < 1e9) {
        static const double S[4] = { 0, 1, 0, -1 }, C[4] = { 1, 0, -1, 0 };
        int k = (int)(((long long)q % 4 + 4) % 4);
        *sn = S[k];
        *cs = C[k];
        return;
    }
    *sn = sin(deg * (EDIT_PI / 180.0));
    *cs = cos(deg * (EDIT_PI / 180.0));
}

// The turn about a world axis (0 x, 1 y, 2 z) by deg (right-handed)
static Mat3 MatAxis(int axis, double deg)
{
    double s, c;
    SinCosDeg(deg, &s, &c);
    Mat3 r = { { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
    int a = (axis + 1) % 3, b = (axis + 2) % 3;     // x: y z; y: z x; z: x y
    r.m[a][a] = c; r.m[a][b] = -s;
    r.m[b][a] = s; r.m[b][b] = c;
    return r;
}

// Rodrigues; a unit axis along x / y / z uses MatAxis (exact for multiples of 90)
static Mat3 MatAxisAngle(const double axis[3], double deg)
{
    for (int k = 0; k < 3; k++)
        if (axis[k] != 0.0 && axis[(k + 1) % 3] == 0.0 && axis[(k + 2) % 3] == 0.0) return MatAxis(k, axis[k] > 0 ? deg : -deg);
    double n = sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    double x = axis[0] / n, y = axis[1] / n, z = axis[2] / n, s, c;
    SinCosDeg(deg, &s, &c);
    double t = 1.0 - c;
    Mat3 r = { { { t * x * x + c, t * x * y - s * z, t * x * z + s * y },
                 { t * x * y + s * z, t * y * y + c, t * y * z - s * x },
                 { t * x * z - s * y, t * y * z + s * x, t * z * z + c } } };
    return r;
}

// A model's `rot yaw pitch roll`: R = Ry Rx Rz (the runtime's order)
static Mat3 MatYpr(double yaw, double pitch, double roll)
{
    return MatMul(MatMul(MatAxis(1, yaw), MatAxis(0, pitch)), MatAxis(2, roll));
}

// Back to yaw, pitch, roll (degrees; pitch in [-90, 90]). R = Ry Rx Rz has m[1][2] = -sin p,
// m[0][2] = sin y cos p, m[2][2] = cos y cos p, m[1][0] = cos p sin r, m[1][1] = cos p cos r
static void MatToYpr(const Mat3 *m, double *yaw, double *pitch, double *roll)
{
    double sp = -m->m[1][2];
    if (sp > 1.0) sp = 1.0;
    if (sp < -1.0) sp = -1.0;
    *pitch = asin(sp) * (180.0 / EDIT_PI);
    if (fabs(sp) > 0.9999999) {         // gimbal lock: the roll folds into the yaw
        *roll = 0.0;
        *yaw = atan2(-m->m[2][0], m->m[0][0]) * (180.0 / EDIT_PI);
    } else {
        *yaw = atan2(m->m[0][2], m->m[2][2]) * (180.0 / EDIT_PI);
        *roll = atan2(m->m[1][0], m->m[1][1]) * (180.0 / EDIT_PI);
    }
}

// The plain `turn <yaw>`: each object about its own centre / origin, by yaw only
static bool IsPlainTurn(const EditOp *op)
{
    return op->kind == EDIT_ROTATE && !op->hasPivot && !op->local && op->pitch == 0.0 && op->roll == 0.0 &&
           op->axis[0] == 0.0 && op->axis[1] == 0.0 && op->axis[2] == 0.0;
}

// The ops RwTransform writes (the rest: moves, shifted copies, removals)
static bool IsTransform(const EditOp *op)
{
    return op->kind == EDIT_ROTATE || op->kind == EDIT_SET_ROTATION || op->kind == EDIT_SCALE || op->kind == EDIT_SIZE;
}

static Mat3 OpRotation(const EditOp *op)
{
    bool noAxis = op->axis[0] == 0.0 && op->axis[1] == 0.0 && op->axis[2] == 0.0;
    return noAxis ? MatYpr(op->degrees, op->pitch, op->roll) : MatAxisAngle(op->axis, op->angle);
}

// The turn is about the vertical only: *yaw degrees
static bool OpYawOnly(const EditOp *op, double *yaw)
{
    if (op->axis[0] == 0.0 && op->axis[1] == 0.0 && op->axis[2] == 0.0) {
        *yaw = op->degrees;
        return op->pitch == 0.0 && op->roll == 0.0;
    }
    *yaw = op->axis[1] > 0 ? op->angle : -op->angle;
    return op->axis[0] == 0.0 && op->axis[2] == 0.0;
}

// The turn is about the model's own z only: *roll degrees
static bool OpRollOnly(const EditOp *op, double *roll)
{
    if (op->axis[0] == 0.0 && op->axis[1] == 0.0 && op->axis[2] == 0.0) {
        *roll = op->roll;
        return op->degrees == 0.0 && op->pitch == 0.0;
    }
    *roll = op->axis[2] > 0 ? op->angle : -op->angle;
    return op->axis[0] == 0.0 && op->axis[1] == 0.0;
}

// Decimal places for a new non-positional number (a size, a step, a scale): at least 6
static int NumDecimals(const Stmt *st, int tok)
{
    int d = TokDecimals(st, tok);
    return d > 6 ? d : 6;
}

static double TokValue(const Stmt *st, int tok)
{
    double v = 0.0;
    TokNum(st, tok, &v, NULL);
    return v;
}

// Two values that are written alike (a number the op leaves as it was keeps its text)
static bool SameNumber(double a, double b, int decimals)
{
    char x[NUMBER_MAX], y[NUMBER_MAX];
    FormatNum(a, decimals, x, sizeof(x));
    FormatNum(b, decimals, y, sizeof(y));
    return strcmp(x, y) == 0;
}

// Three number tokens from `first` become v[] (only the ones that change)
static void RwVec3(Rewrite *w, const Stmt *st, int first, const double v[3])
{
    for (int a = 0; a < 3; a++)
        if (!SameNumber(v[a], TokValue(st, first + a), NumDecimals(st, first + a))) RwNumber(w, st, first + a, v[a], NumDecimals(st, first + a));
}

// A whole line with a pivot: its `repeat` steps go through M (factors: diagonal)
static void RwSteps(Rewrite *w, const Stmt *st, const Mat3 *M)
{
    for (int r = 0; r < st->reps; r++) {
        double d[3] = { st->repD[r][0], st->repD[r][1], st->repD[r][2] };
        MatVec(M, d, d);
        RwVec3(w, st, st->repTok[r] + 2, d);
    }
}

// The text of three numbers (or one, when they are written alike and one = true)
static void FormatTriple(const double v[3], const int dec[3], bool one, char *out, int outSize)
{
    char a[3][NUMBER_MAX];
    for (int i = 0; i < 3; i++) FormatNum(v[i], dec[i], a[i], sizeof(a[i]));
    if (one && strcmp(a[0], a[1]) == 0 && strcmp(a[0], a[2]) == 0) snprintf(out, outSize, "%s", a[0]);
    else snprintf(out, outSize, "%s %s %s", a[0], a[1], a[2]);
}

// The model's rotation now (identity without `rot`)
static Mat3 ModelRot(const Stmt *st, double ypr[3])
{
    ypr[0] = ypr[1] = ypr[2] = 0.0;
    if (st->rotTok >= 0)
        for (int i = 0; i < 3; i++) ypr[i] = TokValue(st, st->rotTok + 1 + i);
    return MatYpr(ypr[0], ypr[1], ypr[2]);
}

// A value as it is written (at most 6 decimals): what the map will read back
static double Written(double v) { return round(v * 1e6) / 1e6; }

// A model's `rot` after the turn R: a world-Y turn adds to the yaw and a local-Z turn to the
// roll exactly; any other turn is composed (global on the left, local on the right) and
// decomposed back to yaw / pitch / roll, written with 6 decimals
static void ModelTurn(const double ypr[3], const EditOp *op, const Mat3 *R, double nv[3])
{
    double one;
    memcpy(nv, ypr, sizeof(double) * 3);
    if (!op->local && OpYawOnly(op, &one)) nv[0] = NormalizeYaw(ypr[0] + one);
    else if (op->local && OpRollOnly(op, &one)) nv[2] = NormalizeYaw(ypr[2] + one);
    else {
        Mat3 M0 = MatYpr(ypr[0], ypr[1], ypr[2]);
        Mat3 M = op->local ? MatMul(M0, *R) : MatMul(*R, M0);
        MatToYpr(&M, &nv[0], &nv[1], &nv[2]);
        for (int i = 0; i < 3; i++) nv[i] = NormalizeYaw(round(nv[i] * 1e6) / 1e6);
    }
}

// The rotation (yaw, pitch, roll) an object with rotation ypr[] gets from op: EDIT_SET_ROTATION's
// own (each angle in (-180, 180]), or the turn R as ModelTurn writes it
static void TurnYpr(const double ypr[3], const EditOp *op, const Mat3 *R, double nv[3])
{
    if (op->kind == EDIT_SET_ROTATION)
        for (int i = 0; i < 3; i++) nv[i] = NormalizeYaw(Written(op->ypr[i]));
    else ModelTurn(ypr, op, R, nv);
}

// A line's `rot` (model, box, block) becomes nv[]: the numbers that change, a new `rot` at byte `at`
// when the line has none, or (drop) no `rot` at all (a variant's `rot` over another one: `no rot`)
static void RwRot(Rewrite *w, const Stmt *st, const double ypr[3], const double nv[3], bool drop, int at)
{
    if (drop) {
        if (st->rotTok >= 0 && st->rotBelow) RwStr(w, st->tok[st->rotTok].s, st->tok[st->rotTok + 3].e, "no rot");
        else if (st->rotTok >= 0) RwDropTokensBefore(w, st, st->rotTok, st->rotTok + 4);
        return;
    }
    if (st->rotTok >= 0) {
        for (int i = 0; i < 3; i++)
            if (nv[i] != ypr[i]) RwNumber(w, st, st->rotTok + 1 + i, nv[i], 6);
        return;
    }
    char text[3 * NUMBER_MAX + 8], tri[3 * NUMBER_MAX];
    FormatTriple(nv, (const int[3]){ 6, 6, 6 }, false, tri, sizeof(tri));
    snprintf(text, sizeof(text), " rot %s", tri);
    RwStr(w, at, at, text);
}

static void RwModelRot(Rewrite *w, const Stmt *st, const EditOp *op, const Mat3 *R)
{
    double ypr[3], nv[3];
    ModelRot(st, ypr);
    TurnYpr(ypr, op, R, nv);
    bool none = op->kind == EDIT_SET_ROTATION && nv[0] == 0.0 && nv[1] == 0.0 && nv[2] == 0.0;   // (removes `rot`)
    RwRot(w, st, ypr, nv, none, st->keyAt);
}

// A model's `scale` after the factors F: each model axis takes the factor of the world axis
// nearest to it (local: factor i scales axis i)
static void ModelAxisFactors(const double ypr[3], const EditOp *op, double f[3])
{
    Mat3 M0 = MatYpr(ypr[0], ypr[1], ypr[2]);
    for (int j = 0; j < 3; j++) {
        int k = j;
        if (!op->local) {
            // column j of M0 is the model's axis j in the world
            k = 0;
            for (int i = 1; i < 3; i++) if (fabs(M0.m[i][j]) > fabs(M0.m[k][j])) k = i;
        }
        f[j] = op->factor[k];
    }
}

// False when a new scale would be written as 0 (a factor below 1e-6 of it)
static bool RwModelScale(Rewrite *w, const Stmt *st, const EditOp *op)
{
    double ypr[3], s[3] = { 1, 1, 1 }, ns[3], f[3];
    ModelRot(st, ypr);
    ModelAxisFactors(ypr, op, f);
    if (st->scaleTok >= 0)
        for (int i = 0; i < 3; i++) s[i] = TokValue(st, st->scaleTok + 1 + (st->scaleN == 3 ? i : 0));
    int dec[3] = { 6, 6, 6 };
    for (int j = 0; j < 3; j++) {
        ns[j] = s[j] * f[j];
        if (st->scaleTok >= 0) dec[j] = NumDecimals(st, st->scaleTok + 1 + (st->scaleN == 3 ? j : 0));
        if (fabs(Written(ns[j])) < 1e-6) return false;
    }
    char tri[3 * NUMBER_MAX], text[3 * NUMBER_MAX + 16];
    FormatTriple(ns, dec, true, tri, sizeof(tri));
    if (st->scaleTok >= 0) {
        RwStr(w, st->tok[st->scaleTok + 1].s, st->tok[st->scaleTok + st->scaleN].e, tri);
        return true;
    }
    snprintf(text, sizeof(text), " scale %s", tri);
    RwStr(w, st->rotEnd, st->rotEnd, text);
    return true;
}

// A rotation matrix that is a signed permutation (every entry exactly 0 or +-1: the exact sin /
// cos of multiples of 90 degrees give them): src[i] = the column whose entry in row i is +-1
static bool SignedPermutation(const Mat3 *m, int src[3])
{
    for (int i = 0; i < 3; i++) {
        int ones = 0;
        for (int j = 0; j < 3; j++) {
            double v = fabs(m->m[i][j]);
            if (v == 1.0) { ones++; src[i] = j; }
            else if (v != 0.0) return false;
        }
        if (ones != 1) return false;
    }
    return true;
}

// The signs of a relative pivot after a turn by the signed permutation R (src[]: SignedPermutation's):
// world axis i was own axis src[i], so the point on the turned box (or bounds) has the sign of that
// axis times the entry's sign there
static void PermutedSigns(const Mat3 *R, const int src[3], const signed char sign[3], signed char out[3])
{
    for (int i = 0; i < 3; i++) out[i] = (signed char)(R->m[i][src[i]] < 0 ? -sign[src[i]] : sign[src[i]]);
}

// The axis words of a relative pivot ("-x -z"; in x y z order) into out
static void PivotAxesText(const signed char sign[3], char *out, int outSize)
{
    int p = 0;
    out[0] = '\0';
    for (int a = 0; a < 3 && p + 4 < outSize; a++)
        if (sign[a]) p += snprintf(out + p, (size_t)(outSize - p), "%s%c%c", p ? " " : "", sign[a] < 0 ? '-' : '+', 'x' + a);
}

// The text of a pivot (`pivot edge -x -z`; a world point with up to 6 decimals, trailing zeros
// dropped: `pivot 1.5 0 -2`), into out
static void PivotText(unsigned char form, const signed char sign[3], const double p[3], char *out, int outSize)
{
    if (form == MS_PIVOT_POINT) {
        char tri[3 * NUMBER_MAX];
        FormatTriple(p, (const int[3]){ 6, 6, 6 }, false, tri, sizeof(tri));
        snprintf(out, outSize, "pivot %s", tri);
        return;
    }
    char axes[16];
    PivotAxesText(sign, axes, sizeof(axes));
    snprintf(out, outSize, "pivot %s%s%s", MsgNameOr(MS_PivotFormName((MS_PivotForm)form)), axes[0] ? " " : "", axes);
}

// A relative pivot's axis words become sign[] (only when they name other axes or signs)
static void RwPivotAxes(Rewrite *w, const Stmt *st, const signed char sign[3])
{
    if (st->pivotTok < 0 || st->pivotWords < 2 ||
        (sign[0] == st->pivotSign[0] && sign[1] == st->pivotSign[1] && sign[2] == st->pivotSign[2])) return;
    char axes[16];
    PivotAxesText(sign, axes, sizeof(axes));
    RwStr(w, st->tok[st->pivotTok + 2].s, st->tok[st->pivotTok + st->pivotWords].e, axes);
}

// The written extents e[] (along the box's own axes: |x1 - x0|.. or a block's sizes) and centre
// of a box / block line, from its positional numbers vals[]
static void BoxShape(const Stmt *st, const double *vals, double e[3], double c[3])
{
    bool box = CornerPrim(st->prim);
    int sz = st->kw + 4;
    for (int a = 0; a < 3; a++) {
        e[a] = box ? fabs(vals[a + 3] - vals[a]) : TokValue(st, sz + a);
        c[a] = box ? (vals[a] + vals[a + 3]) * 0.5 : vals[a];
    }
    if (!box) c[1] = vals[1] + e[1] * 0.5;
}

// The pose of a box after a turn (EDIT_ROTATE: M about P, global or local; EDIT_SET_ROTATION: its
// rotation set, about its own centre), as it is written (docs/live-editing.md 11.9): the centre
// c[] moves, the rotation becomes nv[]; when that is axis-aligned (a signed permutation) the box
// is a plain box again: true, with the world extents ne[i] = e[src[i]] (the written ones
// permuted). Else false and ne[] = e[] (the extents stay along its own axes).
static bool BoxTurn(const EditOp *op, const double ypr[3], const double e[3], const double P[3], double c[3],
                    double nv[3], double ne[3], int src[3], bool keepRot)
{
    Mat3 M = op->kind == EDIT_ROTATE ? OpRotation(op) : MatYpr(0, 0, 0);
    if (op->kind == EDIT_ROTATE && !op->local) {     // (without a pivot P is the centre: it stays)
        double d[3] = { c[0] - P[0], c[1] - P[1], c[2] - P[2] };
        MatVec(&M, d, d);
        for (int a = 0; a < 3; a++) c[a] = d[a] + P[a];
    }
    TurnYpr(ypr, op, &M, nv);
    Mat3 R = MatYpr(nv[0], nv[1], nv[2]);
    for (int i = 0; i < 3; i++) src[i] = i;
    bool plain = SignedPermutation(&R, src);
    // (a shape keeps its `rot` unless the turn takes it back to none: its mesh is not a box's, a
    // quarter turn is not a permutation of its sizes)
    if (plain && keepRot)
        for (int i = 0; i < 3; i++) plain = plain && src[i] == i && R.m[i][i] == 1.0;
    if (!plain)
        for (int i = 0; i < 3; i++) src[i] = i;
    for (int i = 0; i < 3; i++) ne[i] = e[src[i]];
    return plain;
}

// EDIT_ROTATE / EDIT_SET_ROTATION of a box / block line (BoxTurn): vals[] become the new
// corners (box) or centre and floor (block); the sizes, the steps of a whole line turned about a
// pivot and the `rot` are spliced into C->rw
static void RwBoxTurn(Ctx *C, const Stmt *st, double *vals, const double P[3], bool steps)
{
    const EditOp *op = C->op;
    Rewrite *w = &C->rw;
    bool box = CornerPrim(st->prim);
    int sz = st->kw + 4;
    double e[3], c[3], ypr[3], nv[3], ne[3];
    int src[3];
    BoxShape(st, vals, e, c);
    ModelRot(st, ypr);
    bool plain = BoxTurn(op, ypr, e, P, c, nv, ne, src, strcmp(st->prim, "shape") == 0);
    if (box)    // two opposite corners, the smaller first
        for (int a = 0; a < 3; a++) {
            vals[a] = c[a] - ne[a] * 0.5;
            vals[a + 3] = c[a] + ne[a] * 0.5;
        }
    else {
        vals[0] = c[0];
        vals[1] = c[1] - ne[1] * 0.5;
        vals[2] = c[2];
        for (int a = 0; plain && a < 3; a++) {      // the permuted sizes, as written
            int from = src[a];
            if (from != a) RwSet(w, st->tok[sz + a].s, st->tok[sz + a].e, st->text + st->tok[sz + from].s, st->tok[sz + from].e - st->tok[sz + from].s);
        }
    }
    if (steps && op->kind == EDIT_ROTATE && !op->local) {
        Mat3 M = OpRotation(op);
        RwSteps(w, st, &M);
    }
    RwRot(w, st, ypr, nv, plain, st->keyAt);
    // A box written plain again has the world's axes as its own: a relative pivot's axis words follow
    // its turn, so they name the same point of it (docs/code/mapedit.md "Pivots")
    if (plain && st->pivotForm >= MS_PIVOT_FACE) {
        Mat3 R = MatYpr(nv[0], nv[1], nv[2]);
        signed char ns[3];
        PermutedSigns(&R, src, st->pivotSign, ns);
        RwPivotAxes(w, st, ns);
    }
}

// The world point of the line's written pivot for the numbers vals[] (the line's own, or one copy's
// world numbers): `pivot x y z` as they say; a relative one on the box / block / shape / barrier's own
// box (its centre, extents and `rot`), on a model as the scene resolved it (its file's bounds) moved with
// the model's position. False: none written (or a relative one on a stairs / waffle line, or a model
// the scene has no entity of)
static bool LinePivot(const Ctx *C, const Stmt *st, const double *vals, double out[3])
{
    if (st->pivotForm == MS_PIVOT_DEFAULT) return false;
    if (st->pivotForm == MS_PIVOT_POINT) {
        memcpy(out, vals + st->pivotPos, sizeof(double) * 3);
        return true;
    }
    if (st->kind == ST_BOX && (CornerPrim(st->prim) || BlockPrim(st->prim))) {
        double e[3], c[3], ypr[3];
        BoxShape(st, vals, e, c);
        Mat3 R = ModelRot(st, ypr);
        for (int i = 0; i < 3; i++) {
            out[i] = c[i];
            for (int a = 0; a < 3; a++) out[i] += st->pivotSign[a] * e[a] * 0.5 * R.m[i][a];
        }
        return true;
    }
    int e = C->lineEntity;
    if (st->kind != ST_MODEL || e < 0 || e >= scene->entityCount || scene->entityObjects[e].kind != MS_OBJ_MODEL) return false;
    // (a model's pivot keeps its offset from the position: every copy is the same model, shifted)
    const MS_ModelInstance *m = &scene->models[scene->entityObjects[e].index];
    const Vector3 p = scene->entityPivots[e].point;
    const double off[3] = { (double)p.x - (double)m->position.x, (double)p.y - (double)m->position.y, (double)p.z - (double)m->position.z };
    for (int a = 0; a < 3; a++) out[a] = vals[a] + round(off[a] * 1e4) / 1e4;
    return true;
}

// A probe whose size along axis a changes by factor f: its written `eye` keeps its place in the box
static void RwProbeEye(Rewrite *w, const Stmt *st, int a, double f)
{
    if (st->kind != ST_PROBE || f == 1.0) return;
    for (int k = st->kw + 7; k + 3 < st->n; k++)
        if (TokIs(st, k, "eye")) RwNumber(w, st, k + 1 + a, TokValue(st, k + 1 + a) * f, NumDecimals(st, k + 1 + a));
}

// EDIT_ROTATE, EDIT_SET_ROTATION, EDIT_SCALE, EDIT_SIZE on a box / block / model line: vals[]
// (positional numbers: the line's own (whole) or one copy's world numbers) become the new ones
// (the caller writes them); everything else is spliced into C->rw. False with the refusal in MS_LastError().
// A world pivot's numbers are left to RwTransform (PivotFollow).
static bool RwTransformObj(Ctx *C, const Stmt *st, double *vals, bool whole)
{
    const EditOp *op = C->op;
    Rewrite *w = &C->rw;
    bool box = st->kind == ST_BOX && CornerPrim(st->prim), block = st->kind == ST_BOX && BlockPrim(st->prim);
    bool bank = st->kind == ST_FOG_BANK || st->kind == ST_PROBE;       // (a box on its floor)
    bool turn = op->kind == EDIT_ROTATE || op->kind == EDIT_SET_ROTATION;
    const char *what = turn ? "turn" : op->kind == EDIT_SCALE ? "scale" : "resize";
    if (st->kind == ST_LIGHT) { Refuse(C, "lights can't %s (only their position moves)", what); return false; }
    if (st->kind == ST_BOX && !box && !block) {
        Refuse(C, "%s lines can't %s (only box, block and shape lines)", st->prim, what);
        return false;
    }
    if (op->kind == EDIT_SIZE && strcmp(st->prim, "shape") == 0 && TokIs(st, st->kw, "plane") && op->size[1] != 0.0) {
        Refuse(C, "a plane has no height (size <sx> 0 <sz> keeps it flat)");
        return false;
    }
    if (op->kind == EDIT_SIZE && st->kind == ST_MODEL) { Refuse(C, "size is for boxes (models: scale)"); return false; }
    int sz = st->kw + 4;    // block, fogbank, probe: the first size token (sx sy sz)
    // The object's own centre (box, block), origin (model) or floor's middle (fogbank, probe): the pivot when the op has none
    double own[3];
    if (box) for (int a = 0; a < 3; a++) own[a] = (vals[a] + vals[a + 3]) * 0.5;
    else if (block) { own[0] = vals[0]; own[1] = vals[1] + TokValue(st, sz + 1) * 0.5; own[2] = vals[2]; }
    else memcpy(own, vals, sizeof(own));
    double P[3];
    memcpy(P, op->hasPivot ? op->pivot : own, sizeof(P));
    // (a global turn without a pivot: about the line's written pivot when it has one, docs/movable-objects.md 8;
    // every copy about its own, so the `repeat` steps stay)
    if (!op->hasPivot && op->kind == EDIT_ROTATE && !op->local) LinePivot(C, st, vals, P);
    memcpy(C->turnAbout, P, sizeof(P));
    bool steps = whole && op->hasPivot && op->kind != EDIT_SET_ROTATION;  // the line's layout turns / scales with it

    if (turn) {
        if (st->kind == ST_BOX) {
            RwBoxTurn(C, st, vals, P, steps);
            return true;
        }
        // a model, fog bank or probe: its position orbits the pivot (global), its `rot` composes with the turn
        Mat3 R = op->kind == EDIT_ROTATE ? OpRotation(op) : MatYpr(0, 0, 0);
        bool orbit = op->kind == EDIT_ROTATE && !op->local;   // local: each model about its own origin
        if (orbit) {
            double d[3] = { vals[0] - P[0], vals[1] - P[1], vals[2] - P[2] };
            MatVec(&R, d, d);
            for (int a = 0; a < 3; a++) vals[a] = d[a] + P[a];
        }
        if (steps && orbit) RwSteps(w, st, &R);
        RwModelRot(w, st, op, &R);
        return true;
    }

    if (op->kind == EDIT_SCALE) {
        const double *F = op->factor;
        if (!(F[0] > 0.0 && F[1] > 0.0 && F[2] > 0.0)) { Refuse(C, "a scale factor must be > 0"); return false; }
        bool about = st->kind == ST_BOX || !op->local;      // local: each model about its own origin
        double ypr[3];
        ModelRot(st, ypr);
        if (st->kind == ST_BOX && (ypr[0] != 0.0 || ypr[1] != 0.0 || ypr[2] != 0.0)) {
            // A turned box: its centre scales about the pivot, its extents (along its own axes)
            // each by the factor of the world axis nearest to that axis (local: factor i, axis i)
            double e[3], c[3], f[3];
            BoxShape(st, vals, e, c);
            ModelAxisFactors(ypr, op, f);
            for (int a = 0; a < 3; a++) {
                c[a] = P[a] + F[a] * (c[a] - P[a]);
                double ne = e[a] * f[a];
                if (e[a] != 0.0 && fabs(Written(ne)) < 1e-6) {
                    Refuse(C, "the box would be thinner than 0.000001 m along its %c axis", "xyz"[a]);
                    return false;
                }
                if (box) { vals[a] = c[a] - ne * 0.5; vals[a + 3] = c[a] + ne * 0.5; }
                else if (f[a] != 1.0) RwNumber(w, st, sz + a, ne, NumDecimals(st, sz + a));
                if (block && a == 1) vals[1] = c[1] - ne * 0.5;
                else if (block) vals[a] = c[a];
            }
            if (steps) {
                Mat3 D = { { { F[0], 0, 0 }, { 0, F[1], 0 }, { 0, 0, F[2] } } };
                RwSteps(w, st, &D);
            }
            return true;
        }
        if (about)
            for (int k = 0; k < st->posCount; k++) {
                int a = st->posAxis[k];
                vals[k] = P[a] + F[a] * (vals[k] - P[a]);
            }
        // (a box flattened to nothing by the 6 written decimals would be a different object)
        for (int a = 0; box && a < 3; a++)
            if (vals[a] != vals[a + 3] && fabs(Written(vals[a + 3]) - Written(vals[a])) < 1e-6) {
                Refuse(C, "the box would be thinner than 0.000001 m along %c", "xyz"[a]);
                return false;
            }
        double f[3] = { F[0], F[1], F[2] };
        if (bank) ModelAxisFactors(ypr, op, f);     // (its own axes, as a turned box's)
        if (block || bank)
            for (int a = 0; a < 3; a++) {
                double v = TokValue(st, sz + a) * f[a];
                if (TokValue(st, sz + a) != 0.0 && fabs(Written(v)) < 1e-6) {
                    Refuse(C, st->kind == ST_PROBE ? "the probe would be thinner than 0.000001 m along %c" : bank ? "the fog bank would be thinner than 0.000001 m along %c" : "the block would be thinner than 0.000001 m along %c", "xyz"[a]);
                    return false;
                }
                if (f[a] != 1.0) RwNumber(w, st, sz + a, v, NumDecimals(st, sz + a));
                if (f[a] != 1.0) RwProbeEye(w, st, a, f[a]);
            }
        if (steps && about) {
            Mat3 D = { { { F[0], 0, 0 }, { 0, F[1], 0 }, { 0, 0, F[2] } } };
            RwSteps(w, st, &D);
        }
        if (st->kind == ST_MODEL && !RwModelScale(w, st, op)) {
            Refuse(C, "the model's scale would be written as 0 (factor too small)");
            return false;
        }
        return true;
    }

    // EDIT_SIZE: about the box's own centre (a whole line: each copy about its own)
    const double *S = op->size;
    if (S[0] < 0.0 || S[1] < 0.0 || S[2] < 0.0) { Refuse(C, "a size must be >= 0 (0 keeps that axis)"); return false; }
    for (int a = 0; a < 3; a++) {
        if (S[a] == 0.0) continue;
        if (S[a] < 1e-6) { Refuse(C, "a size must be at least 0.000001 m (0 keeps that axis)"); return false; }
        if (box) {
            bool flip = vals[a] > vals[a + 3];
            double lo = own[a] - S[a] * 0.5, hi = own[a] + S[a] * 0.5;
            vals[a] = flip ? hi : lo;
            vals[a + 3] = flip ? lo : hi;
        } else {
            if (a == 1 && !bank) vals[1] = own[1] - S[1] * 0.5;     // (a fog bank or probe stays on its floor)
            if (TokValue(st, sz + a) != 0.0) RwProbeEye(w, st, a, S[a] / TokValue(st, sz + a));
            if (S[a] != TokValue(st, sz + a)) RwNumber(w, st, sz + a, S[a], NumDecimals(st, sz + a));
        }
    }
    return true;
}

// R0 diag(f) R0^T v: v scaled by f[i] along the own axes of the rotation R0
static void ScaleOwn(const Mat3 *R0, const double f[3], const double v[3], double out[3])
{
    double l[3];
    for (int i = 0; i < 3; i++) l[i] = (R0->m[0][i] * v[0] + R0->m[1][i] * v[1] + R0->m[2][i] * v[2]) * f[i];
    MatVec(R0, l, out);
}

// RwTransformObj, and a world pivot (`pivot x y z`, vals[pivotPos..]) goes where the object takes it
// (docs/movable-objects.md 8): a turn orbits it as the object turns (the op's pivot, or the line's own:
// then it stays; a local turn or a set rotation about the object's centre / origin), a scale or a
// resize maps it as the object's own frame is scaled (about the scale's pivot, along the object's axes)
static bool RwTransform(Ctx *C, const Stmt *st, double *vals, bool whole)
{
    const EditOp *op = C->op;
    int pp = st->pivotPos;
    double p0[3], c0[3], e0[3] = { 0, 0, 0 }, ypr0[3];
    bool box = st->kind == ST_BOX && CornerPrim(st->prim), block = st->kind == ST_BOX && BlockPrim(st->prim);
    if (pp >= 0) {
        memcpy(p0, vals + pp, sizeof(p0));
        if (box || block) BoxShape(st, vals, e0, c0);
        else memcpy(c0, vals, sizeof(c0));     // (a model: its position)
    }
    Mat3 R0 = ModelRot(st, ypr0);
    if (!RwTransformObj(C, st, vals, whole)) return false;
    if (pp < 0) return true;

    double p1[3], d[3] = { p0[0] - c0[0], p0[1] - c0[1], p0[2] - c0[2] };
    if (op->kind == EDIT_ROTATE && !op->local) {
        const double *P = C->turnAbout;
        Mat3 M = OpRotation(op);
        double q[3] = { p0[0] - P[0], p0[1] - P[1], p0[2] - P[2] };
        MatVec(&M, q, q);
        for (int a = 0; a < 3; a++) p1[a] = P[a] + q[a];
    } else if (op->kind == EDIT_ROTATE || op->kind == EDIT_SET_ROTATION) {
        // about the object's own centre / origin, by the world turn W = R1 R0^T it gets
        double nv[3];
        Mat3 M = OpRotation(op), R0t;
        TurnYpr(ypr0, op, &M, nv);
        Mat3 R1 = op->kind == EDIT_ROTATE ? MatMul(R0, M) : MatYpr(nv[0], nv[1], nv[2]);
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) R0t.m[i][j] = R0.m[j][i];
        Mat3 W = MatMul(R1, R0t);
        MatVec(&W, d, d);
        for (int a = 0; a < 3; a++) p1[a] = c0[a] + d[a];
    } else {
        // a scale (about the op's pivot, or each object's own centre / origin) or a resize (about the
        // centre): the centre's new place, the factors along the object's own axes
        double f[3] = { 1, 1, 1 }, c1[3];
        memcpy(c1, c0, sizeof(c1));
        if (op->kind == EDIT_SCALE) {
            const double *F = op->factor;
            bool about = st->kind == ST_BOX || !op->local;
            if (about) {
                const double *P = op->hasPivot ? op->pivot : c0;
                for (int a = 0; a < 3; a++) c1[a] = P[a] + F[a] * (c0[a] - P[a]);
            }
            bool turned = ypr0[0] != 0.0 || ypr0[1] != 0.0 || ypr0[2] != 0.0;
            if (st->kind == ST_MODEL || turned) ModelAxisFactors(ypr0, op, f);
            else memcpy(f, F, sizeof(f));
        } else
            for (int a = 0; a < 3; a++)
                if (op->size[a] != 0.0 && e0[a] != 0.0) f[a] = op->size[a] / e0[a];
        double v[3];
        ScaleOwn(&R0, f, d, v);
        for (int a = 0; a < 3; a++) p1[a] = c1[a] + v[a];
    }
    memcpy(vals + pp, p1, sizeof(p1));
    return true;
}

bool MapEditPreviewTransform(const EditOp *op, int cls, const MS_Transform *in, MS_Transform *out)
{
    *out = *in;
    bool box = EditClassBoxLike(cls), model = cls == EDIT_CLASS_MODEL || cls == EDIT_CLASS_FOG_BANK;
    double p[3] = { in->position.x, in->position.y, in->position.z }, P[3];
    memcpy(P, op->hasPivot ? op->pivot : p, sizeof(P));
    if (op->kind == EDIT_MOVE) {
        if (cls == EDIT_CLASS_DIR_LIGHT || cls == EDIT_CLASS_NONE) return false;
        out->position = (Vector3){ (float)(p[0] + op->delta[0]), (float)(p[1] + op->delta[1]), (float)(p[2] + op->delta[2]) };
        return true;
    }
    double ypr[3] = { in->rotationDeg.x, in->rotationDeg.y, in->rotationDeg.z }, nv[3];
    if ((op->kind == EDIT_ROTATE || op->kind == EDIT_SET_ROTATION) && box) {
        // as RwBoxTurn writes it: the centre, the new rotation, or an axis-aligned box again
        double e[3] = { in->scale.x, in->scale.y, in->scale.z }, ne[3];
        int src[3];
        bool plain = BoxTurn(op, ypr, e, P, p, nv, ne, src, cls == EDIT_CLASS_SHAPE);
        out->position = (Vector3){ (float)p[0], (float)p[1], (float)p[2] };
        out->scale = (Vector3){ (float)ne[0], (float)ne[1], (float)ne[2] };
        out->rotationDeg = plain ? (Vector3){ 0 } : (Vector3){ (float)nv[0], (float)nv[1], (float)nv[2] };
        return true;
    }
    if ((op->kind == EDIT_ROTATE || op->kind == EDIT_SET_ROTATION) && model) {
        Mat3 R = op->kind == EDIT_ROTATE ? OpRotation(op) : MatYpr(0, 0, 0);
        if (op->kind == EDIT_ROTATE && !op->local) {
            double d[3] = { p[0] - P[0], p[1] - P[1], p[2] - P[2] };
            MatVec(&R, d, d);
            out->position = (Vector3){ (float)(d[0] + P[0]), (float)(d[1] + P[1]), (float)(d[2] + P[2]) };
        }
        TurnYpr(ypr, op, &R, nv);
        out->rotationDeg = (Vector3){ (float)nv[0], (float)nv[1], (float)nv[2] };
        return true;
    }
    if (op->kind == EDIT_SCALE && (box || model)) {
        const double *F = op->factor;
        if (!(F[0] > 0.0 && F[1] > 0.0 && F[2] > 0.0)) return false;
        if (box || !op->local)
            out->position = (Vector3){ (float)(P[0] + F[0] * (p[0] - P[0])), (float)(P[1] + F[1] * (p[1] - P[1])),
                                       (float)(P[2] + F[2] * (p[2] - P[2])) };
        double f[3] = { F[0], F[1], F[2] };
        // (a turned box's extents, like a model's axes, take the factor of the nearest world axis)
        if (model || ypr[0] != 0.0 || ypr[1] != 0.0 || ypr[2] != 0.0) ModelAxisFactors(ypr, op, f);
        out->scale = (Vector3){ (float)(in->scale.x * f[0]), (float)(in->scale.y * f[1]), (float)(in->scale.z * f[2]) };
        return true;
    }
    return false;
}

// EDIT_ROTATE of a light line about a pivot, global (a whole group turned about its centre,
// docs/editor-tools.md 3.3): its position orbits the pivot, a spot's or directional light's
// direction turns, its `clip` box turns with it (90 degree steps only: an axis-aligned box stays
// one), a whole line's `repeat` steps turn. vals[] are its positional numbers (position, clip
// corners); the direction is spliced into C->rw. Any other transform of a light is refused (only
// its position moves). False with the refusal in MS_LastError().
static bool LightTurn(Ctx *C, const Stmt *st, double *vals, bool whole)
{
    const EditOp *op = C->op;
    if (op->kind != EDIT_ROTATE || !op->hasPivot || op->local) {
        const char *what = op->kind == EDIT_SCALE ? "scale" : op->kind == EDIT_SIZE ? "resize" : "turn";
        return Refuse(C, "lights can't %s (only their position moves; turned about a pivot they orbit it)", what);
    }
    Mat3 M = OpRotation(op);
    const double *P = op->pivot;
    bool dir = TokIs(st, st->kw + 1, "dir"), point = TokIs(st, st->kw + 1, "point");
    int nPos = dir ? 0 : 3, clip = st->posCount == nPos + 6 ? nPos : -1;     // (clip: its first corner in vals[])
    int perm[3];
    if (clip >= 0 && !SignedPermutation(&M, perm))
        return Refuse(C, "a light's clip box turns only in 90 degree steps about the vertical or an axis");
    if (nPos == 3) {
        double d[3] = { vals[0] - P[0], vals[1] - P[1], vals[2] - P[2] };
        MatVec(&M, d, d);
        for (int a = 0; a < 3; a++) vals[a] = d[a] + P[a];
    }
    if (clip >= 0) {
        double c0[3], c1[3];
        for (int a = 0; a < 3; a++) {
            c0[a] = vals[clip + a] - P[a];
            c1[a] = vals[clip + 3 + a] - P[a];
        }
        MatVec(&M, c0, c0);
        MatVec(&M, c1, c1);
        for (int a = 0; a < 3; a++) {
            vals[clip + a] = fmin(c0[a], c1[a]) + P[a];
            vals[clip + 3 + a] = fmax(c0[a], c1[a]) + P[a];
        }
    }
    if (!point) {       // (spot: x y z dx dy dz; dir: dx dy dz)
        int first = st->kw + 2 + nPos;
        double d[3];
        for (int a = 0; a < 3; a++)
            if (!TokNum(st, first + a, &d[a], NULL)) return Refuse(C, "the light's direction can't be read");
        MatVec(&M, d, d);
        RwVec3(&C->rw, st, first, d);
    }
    if (whole) RwSteps(&C->rw, st, &M);
    return true;
}

// Which part of the line splice byte s edits, for an op in a variation: a variant's value (a view's
// tokens behind varByte) or the line's own (C->editedBase)
static void NoteSide(Ctx *C, const Stmt *st, int s)
{
    if (st->view && s >= st->varByte) C->editedVariant = true;
    else C->editedBase = true;
}

// The splices [from, w->n) of the op (not the id, the comment or the numbers written as they were)
static void NoteSplices(Ctx *C, const Stmt *st, int from)
{
    const Rewrite *w = &C->rw;
    for (int i = from; i < w->n; i++) {
        const Splice *x = &w->sp[i];
        if (x->e - x->s == x->repLen && memcmp(st->text + x->s, w->pool.s + x->repOff, (size_t)x->repLen) == 0) continue;
        NoteSide(C, st, x->s);
    }
}

// Copy c of the line as a plain line of its own (world numbers, no repeat, new id),
// moved / turned / scaled / resized / shifted by the op (EDIT_REMOVE never gets here). The numbers
// the op doesn't edit (the extras: the variants', or in a view the line's own) get the copy's world
// values (a duplicate shifts them too)
static bool CopyLine(Ctx *C, const Stmt *st, int c, StrBuf *out)
{
    Rewrite *w = &C->rw;
    RwReset(w);
    int g[3];
    CopyIndices(st, c, g);
    for (int r = 0; r < st->reps; r++) RwDropTokens(w, st, st->repTok[r], st->repEnd[r]);
    RwDropComment(w, st);
    bool dup = C->op->kind == EDIT_DUPLICATE;
    for (int k = st->posCount; k < PosAll(st); k++)
        RwNumber(w, st, PosTokAt(st, k), WorldValue(st, k, g) + (dup ? C->op->delta[PosAxisAt(st, k)] : 0.0), ValueDecimals(st, k));
    int mark = w->n;
    double vals[POS_MAX], was[POS_MAX];
    int decs[POS_MAX];
    for (int k = 0; k < st->posCount; k++) {
        vals[k] = was[k] = WorldValue(st, k, g);
        decs[k] = ValueDecimals(st, k);
        if (C->op->kind == EDIT_MOVE || dup) vals[k] += C->op->delta[st->posAxis[k]];
    }
    if (IsTransform(C->op) && !(st->kind == ST_LIGHT ? LightTurn(C, st, vals, false) : RwTransform(C, st, vals, false)))
        return false;
    NoteSplices(C, st, mark);
    for (int k = 0; k < st->posCount; k++) {
        if (!SameNumber(vals[k], was[k], decs[k])) NoteSide(C, st, st->tok[st->posTok[k]].s);
        RwNumber(w, st, st->posTok[k], vals[k], decs[k]);
    }
    RwDropMacro(w, st);
    RwId(w, st, NextId(C));
    RwBuild(w, st, out);
    return !w->oom;
}

// The whole line moved / turned (keeps its prefixes; gets an id if it has none), or for
// EDIT_DUPLICATE a shifted copy of it with a new id (its extras shifted too: the copy is shifted in
// every variation)
static bool WholeLine(Ctx *C, const Stmt *st, int *idOut, StrBuf *out)
{
    Rewrite *w = &C->rw;
    RwReset(w);
    double vals[POS_MAX];
    int decs[POS_MAX];
    for (int k = 0; k < st->posCount; k++) {
        TokNum(st, st->posTok[k], &vals[k], NULL);
        decs[k] = ValueDecimals(st, k);
    }
    if (IsTransform(C->op)) {
        double was[POS_MAX];
        memcpy(was, vals, sizeof(double) * (size_t)st->posCount);
        if (!(st->kind == ST_LIGHT ? LightTurn(C, st, vals, true) : RwTransform(C, st, vals, true))) return false;
        for (int k = 0; k < st->posCount; k++)
            if (!SameNumber(vals[k], was[k], decs[k])) RwNumber(w, st, st->posTok[k], vals[k], decs[k]);
    } else {
        for (int k = 0; k < st->posCount; k++)
            RwNumber(w, st, st->posTok[k], vals[k] + C->op->delta[st->posAxis[k]], decs[k]);
    }
    if (C->op->kind == EDIT_DUPLICATE)
        for (int k = st->posCount; k < PosAll(st); k++) {
            double v;
            TokNum(st, PosTokAt(st, k), &v, NULL);
            RwNumber(w, st, PosTokAt(st, k), v + C->op->delta[PosAxisAt(st, k)], ValueDecimals(st, k));
        }
    NoteSplices(C, st, 0);
    if (C->op->kind == EDIT_DUPLICATE) {
        RwDropComment(w, st);
        RwDropMacro(w, st);
        RwId(w, st, *idOut = NextId(C));
    } else if (st->idTok < 0) RwId(w, st, *idOut = NextId(C));
    else *idOut = st->id;
    RwBuild(w, st, out);
    return !w->oom;
}

// ---- Variations: one variation's view of a line (docs/variations.md 8.3) ----
//
// An op in variation v edits each value where v sees it: the numbers, `rot`, `scale`, `pivot` or a light's
// `clip` a variant of v's chain (v, its parent, ... nearest first) writes are edited in that variant; the
// others on the line itself. The view is the line's Stmt with those tokens re-pointed at the variant's
// (every splice is by byte offset, so the rewrites need nothing else); every positional number the view
// doesn't edit becomes an extra (shifted by `repeat` and split, never moved).

// Variation v's chain, nearest first (v, its parent, ... without 0): *depth entries (heap; NULL: out of memory)
static int *VarChain(int v, int *depth)
{
    int n = MS_VariationCount(scene);
    int *c = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    *depth = 0;
    for (int u = v; c && u > 0 && u < n && *depth < n; u = scene->variations[u].parent) c[(*depth)++] = u;
    return c;
}

// Quoted token i is the name of variation v
static bool TokNames(const Stmt *st, int i, int v)
{
    const char *name = MS_VariationName(scene, v);
    int n = st->tok[i].e - st->tok[i].s - 2;
    return name && st->tok[i].quoted && n == (int)strlen(name) && memcmp(st->text + st->tok[i].s + 1, name, (size_t)n) == 0;
}

static bool SegNames(const Stmt *st, const VarSeg *x, int v)
{
    for (int q = 0; q < x->nameCount; q++)
        if (TokNames(st, x->nameFirst + q, v)) return true;
    return false;
}

enum { VW_NUM, VW_ROT, VW_SCALE, VW_PIVOT, VW_CLIP };

// Variant x sets value `what` (VW_*), or removes it (`no <key>`: *removes)
static bool SegSets(const VarSeg *x, int what, bool *removes)
{
    static const unsigned BIT[] = { 0, VS_ROT, VS_SCALE, VS_PIVOT, VS_CLIP };
    *removes = (x->noKeys & BIT[what]) != 0;
    switch (what) {
    case VW_NUM: return x->numCount > 0;
    case VW_ROT: return x->rotTok >= 0 || *removes;
    case VW_SCALE: return x->scaleTok >= 0 || *removes;
    case VW_PIVOT: return x->pivotTok >= 0 || *removes;
    default: return x->clipTok >= 0 || *removes;
    }
}

// The variant of the chain (from step `from` on) that sets `what`: its index in st->var, -1 for none
static int ChainSeg(const Stmt *st, const int *chain, int depth, int from, int what, bool *removes)
{
    *removes = false;
    for (int c = from; c < depth; c++)
        for (int i = 0; i < st->varCount; i++)
            if (SegNames(st, &st->var[i], chain[c]) && SegSets(&st->var[i], what, removes)) return i;
    return -1;
}

// Appends tokens [first, first + count) of st to the view (their copies); the index of the first
static int ViewAppend(Stmt *view, const Stmt *st, int first, int count)
{
    if (!MS_RESERVE(view->tok, view->cap, view->all + count)) return -1;
    int at = view->all;
    memcpy(view->tok + at, st->tok + first, sizeof(LTok) * (size_t)count);
    view->all += count;
    return at;
}

// Builds variation C->op->variation's view of the analysed line st into *view (when the line has variants
// and the op edits numbers or keys a variant may write). Returns 0 no view (edit st itself), 1 the view
// (StmtFree it), 2 refused (MS_LastError(): a variant removes a key the op would write)
static unsigned char ViewOf(Ctx *C, const Stmt *st, Stmt *view, const char *where)
{
    const EditOp *op = C->op;
    bool turn = op->kind == EDIT_ROTATE || op->kind == EDIT_SET_ROTATION;
    if (op->variation <= 0 || st->varCount == 0 || (op->kind != EDIT_MOVE && !IsTransform(op))) return 0;
    int depth, *chain = VarChain(op->variation, &depth);
    if (!chain) { Refuse(C, "out of memory"); return 2; }
    *view = *st;
    view->tok = NULL;
    view->cap = 0;
    view->var = NULL;
    view->varCount = view->varCap = 0;
    view->x = NULL;
    view->xCount = view->xCap = 0;
    view->view = true;
    unsigned char res = 2;
    const char *vname = MS_VariationName(scene, op->variation);
    if (!MS_RESERVE(view->tok, view->cap, st->all + 16)) { Refuse(C, "out of memory"); goto done; }
    memcpy(view->tok, st->tok, sizeof(LTok) * (size_t)st->all);
    bool rm;
    // The numbers
    int k = ChainSeg(st, chain, depth, 0, VW_NUM, &rm);
    if (k >= 0) {
        const VarSeg *x = &st->var[k];
        if (x->numCount != st->numCount) { Refuse(C, "%s: a variant gives %d numbers, the line %d", where, x->numCount, st->numCount); goto done; }
        for (int i = 0; i < x->numCount; i++) view->tok[st->numFirst + i] = st->tok[x->numFirst + i];
        C->sharedVariant |= x->nameCount > 1;
    }
    // `rot` (a box's, block's, shape's, barrier's, model's, fog bank's, probe's)
    k = ChainSeg(st, chain, depth, 0, VW_ROT, &rm);
    if (k >= 0 && rm && turn) { Refuse(C, "%s: \"%s\"'s variant removes its rot (no rot): change that variant (variant \"%s\" rot ...)", where, vname, vname); goto done; }
    if (k >= 0 && rm) view->rotTok = -1;
    else if (k >= 0) {
        // (what the chain gives without this variant's rot: the next variant's rot, or none after its
        // `no rot`, else the line's own)
        bool none = false;
        int from = 0;
        for (int c = 0; c < depth; c++) if (SegNames(st, &st->var[k], chain[c])) { from = c + 1; break; }
        int k2 = ChainSeg(st, chain, depth, from, VW_ROT, &none);
        view->rotBelow = k2 >= 0 ? !none : st->rotTok >= 0;
        if ((view->rotTok = ViewAppend(view, st, st->var[k].rotTok, 4)) < 0) { Refuse(C, "out of memory"); goto done; }
        C->sharedVariant |= st->var[k].nameCount > 1;
    }
    // a model's `scale`
    k = st->kind == ST_MODEL ? ChainSeg(st, chain, depth, 0, VW_SCALE, &rm) : -1;
    if (k >= 0 && rm && op->kind == EDIT_SCALE) { Refuse(C, "%s: \"%s\"'s variant removes its scale (no scale): change that variant", where, vname); goto done; }
    if (k >= 0 && rm) view->scaleTok = -1;
    else if (k >= 0) {
        view->scaleN = st->var[k].scaleN;
        if ((view->scaleTok = ViewAppend(view, st, st->var[k].scaleTok, 1 + view->scaleN)) < 0) { Refuse(C, "out of memory"); goto done; }
        C->sharedVariant |= st->var[k].nameCount > 1;
    }
    // `pivot` (its numbers are positional: the last three of posTok)
    k = st->kind != ST_LIGHT ? ChainSeg(st, chain, depth, 0, VW_PIVOT, &rm) : -1;
    if (k >= 0 && rm && st->pivotForm != MS_PIVOT_DEFAULT) {
        Refuse(C, "%s: \"%s\"'s variant removes its pivot (no pivot): change that variant", where, vname);
        goto done;
    }
    if (k >= 0 && !rm) {
        const VarSeg *x = &st->var[k];
        if (st->pivotPos >= 0) { view->posCount -= 3; view->pivotPos = -1; }
        if ((view->pivotTok = ViewAppend(view, st, x->pivotTok, 1 + x->pivotWords)) < 0) { Refuse(C, "out of memory"); goto done; }
        view->pivotWords = x->pivotWords;
        C->sharedVariant |= x->nameCount > 1;
        view->pivotForm = x->pivotForm;
        memcpy(view->pivotSign, x->pivotSign, 3);
        if (x->pivotForm == MS_PIVOT_POINT) {
            view->pivotPos = view->posCount;
            for (int a = 0; a < 3; a++) { view->posTok[view->posCount] = view->pivotTok + 1 + a; view->posAxis[view->posCount++] = a; }
        }
    }
    // a light's `clip` box (positional, after its position)
    k = st->kind == ST_LIGHT ? ChainSeg(st, chain, depth, 0, VW_CLIP, &rm) : -1;
    if (k >= 0) {
        int nPos = TokIs(st, st->kw + 1, "dir") ? 0 : 3;
        bool has = st->posCount == nPos + 6;
        if (rm && has) { Refuse(C, "%s: \"%s\"'s variant removes the light's clip (no clip): change that variant", where, vname); goto done; }
        if (!rm) {
            int at = ViewAppend(view, st, st->var[k].clipTok, 7);
            if (at < 0) { Refuse(C, "out of memory"); goto done; }
            view->posCount = nPos + 6;
            C->sharedVariant |= st->var[k].nameCount > 1;
            for (int a = 0; a < 6; a++) { view->posTok[nPos + a] = at + 1 + a; view->posAxis[nPos + a] = a % 3; }
        }
    }
    // The extras: every positional number of the line (its own, the variants') the view doesn't edit
    for (int q = 0; q < st->posCount + st->xCount; q++) {
        int t = PosTokAt(st, q);
        bool edited = false;
        for (int j = 0; j < view->posCount && !edited; j++) edited = view->tok[view->posTok[j]].s == st->tok[t].s;
        if (edited) continue;
        int at = ViewAppend(view, st, t, 1);
        if (at < 0 || !AddExtra(view, at, PosAxisAt(st, q))) { Refuse(C, "out of memory"); goto done; }
    }
    res = 1;
done:
    free(chain);
    if (res != 1) StmtFree(view);
    return res;
}

// #endregion

// ======================================================================================
// #region Building a patch from a selection
// ======================================================================================

typedef struct { int start, contentEnd, end; } LineSpan;    // [start, end) incl. the line break

typedef struct {
    int line;
    StrBuf text;            // the new lines, '\n'-separated (the original break is used on output)
    bool deleted;           // no lines at all
} LineOut;

// One map-text file of a patch: its text (the working copy's, or the file's on disk), its lines and
// the new text of the lines the edit changes. Patch.files[i] is the scene's file i (MS_MapFileAt);
// a file move-to-file makes comes after them (scene -1, create)
typedef struct {
    const char *path;       // package-relative (MS_MapFile.path; borrowed, a new file's owned: FreePatch)
    int scene;              // MS_MapFileAt index, -1: not in the scene (a new part)
    const char *text;
    int size;
    LineSpan *lines;
    int lineCount, lineCap;
    LineOut *outs;
    int outCount, outCap;
    bool create;            // a new file: its whole text is createText
    StrBuf createText;
} PFile;

typedef struct {
    PFile *files;
    int fileCount, fileCap;
    MS_EntityId *sel;       // the selection after the edit
    int selCount, selCap;
    bool selByStmt;         // sel[].stmt is a statement index (MS_Source.prim), resolved to the
                            // new entity ids once the edited text is loaded (EDIT_ID_REMOVE: the
                            // implicit keys come from the runtime)
    char *what;             // what the patch does, for the HUD (heap; NULL: out of memory)
    int noteFile, noteLine; // EDIT_NOTE_*: where the note is after the edit (line 0: none)
} Patch;

// Sets P->what (printf, sized to fit). The arguments may quote P->what: it is freed after the
// formatting. Out of memory leaves NULL (BuildPatch refuses then).
static void PatchWhat(Patch *P, const char *fmt, ...) MSG_PRINTF(2, 3);
static void PatchWhat(Patch *P, const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    char *what = MonoStrv(fmt, arg_ptr);
    va_end(arg_ptr);
    free(P->what);
    P->what = what;
}

const char *MapEditFilePath(int file)
{
    const MS_MapFile *f = file > 0 ? MS_MapFileAt(scene, file) : NULL;
    return f ? f->path : "";
}

// "line 12" / "line parts/lake.map:12" in messages: "line %s%s%d" with LINE_AT(file, line)
#define LINE_AT(file, line) MAPEDIT_LINE_AT(file, line)

static bool IndexLines(PFile *F)
{
    int p = 0;
    while (p < F->size) {
        LineSpan *l = MS_PUSH(F->lines, F->lineCount, F->lineCap);
        if (!l) return false;
        l->start = p;
        while (p < F->size && F->text[p] != '\n') p++;
        l->contentEnd = p > l->start && F->text[p - 1] == '\r' ? p - 1 : p;
        if (p < F->size) p++;
        l->end = p;
    }
    return true;
}

// The patch's file for the scene's map-text file `file`, NULL if there is none
static PFile *PatchFile(Patch *P, int file)
{
    return file >= 0 && file < P->fileCount && P->files[file].scene == file ? &P->files[file] : NULL;
}

static void SelAdd(Patch *P, unsigned int stmt, int index)
{
    MS_EntityId *e = MS_PUSH(P->sel, P->selCount, P->selCap);
    if (e) *e = (MS_EntityId){ stmt, index };
}

// Line l (0-based) of F as an `id n ...` statement: its id (0: none)
static int LineId(const PFile *F, int l, Stmt *st)
{
    const char *s = F->text + F->lines[l].start;
    int len = F->lines[l].contentEnd - F->lines[l].start, i = 0, id;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (len - i < 3 || memcmp(s + i, "id", 2) != 0 || (s[i + 2] != ' ' && s[i + 2] != '\t')) return 0;
    st->text = s;
    st->len = len;
    return Tokenize(st) && st->n >= 2 && TokIs(st, 0, "id") && TokInt(st, 1, &id) && id > 0 ? id : 0;
}

// The largest `id n` in any of the map's files (+ 1 = the next free one: ids are unique across them)
static int MaxId(const Patch *P)
{
    int best = 0;
    Stmt st = { 0 };
    for (int f = 0; f < P->fileCount; f++)
        for (int l = 0; l < P->files[f].lineCount; l++) {
            int id = LineId(&P->files[f], l, &st);
            if (id > best) best = id;
        }
    StmtFree(&st);
    return best;
}

static LineOut *OutFor(PFile *F, int line)
{
    LineOut *o = MS_PUSH(F->outs, F->outCount, F->outCap);
    if (o) o->line = line;
    return o;
}

// The line (1-based) whose `id` is `id` in any file (*file: which), 0 for none
static int IdLine(const Patch *P, int id, int *file)
{
    int found = 0;
    Stmt st = { 0 };
    for (int f = 0; f < P->fileCount && !found; f++)
        for (int l = 0; l < P->files[f].lineCount && !found; l++)
            if (LineId(&P->files[f], l, &st) == id) {
                found = l + 1;
                *file = P->files[f].scene;
            }
    StmtFree(&st);
    return found;
}

// Lines and entities of one statement among the selected objects
typedef struct {
    int prim, line, file;           // the statement, its line and map-text file (MS_Source)
    int firstEntity, entityCount;   // the statement's entities (contiguous)
    bool *copySel;                  // per copy: selected (heap)
    int copies, selCopies;
} StmtSel;

static int CompareStmtSel(const void *a, const void *b)
{
    const StmtSel *x = a, *y = b;
    if (x->file != y->file) return (x->file > y->file) - (x->file < y->file);
    return (x->line > y->line) - (x->line < y->line);
}

// Objects of copy c of a statement (its parts) = entity indices with that copy
static int PartsOf(const StmtSel *S, int c)
{
    int n = 0;
    for (int e = S->firstEntity; e < S->firstEntity + S->entityCount; e++) n += scene->entitySources[e].copy == c;
    return n;
}

// One statement: its new lines into o->text
static bool EditStatement(Ctx *C, Patch *P, const StmtSel *S, const Stmt *st, LineOut *o)
{
    EditOpKind k = C->op->kind;
    StrBuf *out = &o->text;
    bool all = S->selCopies == S->copies;
    C->lineEntity = S->firstEntity;
    if (k == EDIT_DUPLICATE) {
        SbAdd(out, st->text, st->len);
        if (all) {
            int id;
            SbStr(out, "\n");
            if (!WholeLine(C, st, &id, out)) return false;
            for (int i = 0; i < S->entityCount; i++) SelAdd(P, (unsigned int)id, i);
        } else
            for (int c = 0; c < S->copies; c++) {
                if (!S->copySel[c]) continue;
                int id = C->nextId;
                SbStr(out, "\n");
                if (!CopyLine(C, st, c, out)) return false;
                for (int i = 0, n = PartsOf(S, c); i < n; i++) SelAdd(P, (unsigned int)id, i);
            }
        return !out->oom;
    }
    if (all) {
        if (k == EDIT_REMOVE) { o->deleted = true; return true; }
        int id;
        if (!WholeLine(C, st, &id, out)) return false;
        for (int i = 0; i < S->entityCount; i++) SelAdd(P, (unsigned int)id, i);
        return !out->oom;
    }
    // Split: walk the copy grid level by level; runs of untouched rows / copies become pieces
    int cnt[3] = { LevelCount(st, 0), LevelCount(st, 1), LevelCount(st, 2) };
    bool head = true, first = true;
    // An explicit stack instead of recursion: level r with the fixed indices of the outer ones
    for (int i0 = 0; i0 < cnt[0]; ) {
        // rows of level 0 without a selected copy: one piece
        int run = 0;
        while (i0 + run < cnt[0]) {
            bool any = false;
            for (int c = (i0 + run) * cnt[1] * cnt[2]; c < (i0 + run + 1) * cnt[1] * cnt[2] && !any; c++) any = S->copySel[c];
            if (any) break;
            run++;
        }
        if (run > 0) {
            Piece pc = { { run, cnt[1], cnt[2] }, { st->repFrom[0] + i0, st->reps > 1 ? st->repFrom[1] : 0, st->reps > 2 ? st->repFrom[2] : 0 } };
            if (!first) SbStr(out, "\n");
            PieceText(&C->rw, st, &pc, head, out);
            head = first = false;
            i0 += run;
            continue;
        }
        for (int i1 = 0; i1 < cnt[1]; ) {
            int run1 = 0;
            while (i1 + run1 < cnt[1]) {
                bool any = false;
                for (int i2 = 0; i2 < cnt[2] && !any; i2++) any = S->copySel[(i0 * cnt[1] + i1 + run1) * cnt[2] + i2];
                if (any) break;
                run1++;
            }
            if (run1 > 0) {
                Piece pc = { { 1, run1, cnt[2] }, { st->repFrom[0] + i0, st->repFrom[1] + i1, st->reps > 2 ? st->repFrom[2] : 0 } };
                if (!first) SbStr(out, "\n");
                PieceText(&C->rw, st, &pc, head, out);
                head = first = false;
                i1 += run1;
                continue;
            }
            for (int i2 = 0; i2 < cnt[2]; ) {
                int c = (i0 * cnt[1] + i1) * cnt[2] + i2;
                if (S->copySel[c]) {
                    if (k != EDIT_REMOVE) {
                        int id = C->nextId;
                        if (!first) SbStr(out, "\n");
                        if (!CopyLine(C, st, c, out)) return false;
                        first = false;
                        for (int i = 0, n = PartsOf(S, c); i < n; i++) SelAdd(P, (unsigned int)id, i);
                    }
                    i2++;
                    continue;
                }
                int run2 = 0;
                while (i2 + run2 < cnt[2] && !S->copySel[c + run2]) run2++;
                Piece pc = { { 1, 1, run2 }, { st->repFrom[0] + i0, st->repFrom[1] + i1, st->repFrom[2] + i2 } };
                if (!first) SbStr(out, "\n");
                PieceText(&C->rw, st, &pc, head, out);
                head = first = false;
                i2 += run2;
            }
            i1++;
        }
        i0++;
    }
    if (first) o->deleted = true;   // (every copy removed: can't happen, `all` covers it)
    return !out->oom && !C->rw.oom;
}

// The `use` material active after line `line` (1-based) of F, "" = none / "default" (a part starts
// with none, and an import line gives the importing file's `use` back after it: F's own lines decide)
static void ActiveUse(const PFile *F, int line, char *out, int outSize)
{
    out[0] = '\0';
    Stmt st = { 0 };
    for (int l = 0; l < line && l < F->lineCount; l++) {
        const char *s = F->text + F->lines[l].start;
        int len = F->lines[l].contentEnd - F->lines[l].start, i = 0;
        while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
        if (len - i < 4 || memcmp(s + i, "use", 3) != 0) continue;
        st.text = s;
        st.len = len;
        if (Tokenize(&st) && st.n == 2 && TokIs(&st, 0, "use") && st.tok[1].quoted) {
            int n = st.tok[1].e - st.tok[1].s - 2;
            if (n < outSize) { memcpy(out, s + st.tok[1].s + 1, (size_t)n); out[n] = '\0'; }
        }
    }
    StmtFree(&st);
    if (strcmp(out, "default") == 0) out[0] = '\0';
}

static void FreePatch(Patch *P)
{
    free(P->what);
    for (int f = 0; f < P->fileCount; f++) {
        PFile *F = &P->files[f];
        free(F->lines);
        for (int i = 0; i < F->outCount; i++) free(F->outs[i].text.s);
        free(F->outs);
        free(F->createText.s);
        if (F->create) free((char *)F->path);     // (a new file's path is the patch's; the others are borrowed)
    }
    free(P->files);
    free(P->sel);
}

// EDIT_ID on the selected statements (sorted by line): only their `id` prefixes change
static bool IdLines(Ctx *C, Patch *P, const StmtSel *ss, int ssCount, Stmt *st)
{
    int want = C->op->id;
    if (want < 0) { Refuse(C, "an id is a number from 1 to 2147483647"); return false; }
    if (want > 0 && ssCount > 1) {
        Refuse(C, "one id names one line: select objects of a single line (the selection has %d)", ssCount);
        return false;
    }
    int otherFile = 0, other = want > 0 ? IdLine(P, want, &otherFile) : 0;
    if (other && (other != ss[0].line || otherFile != ss[0].file)) {
        Refuse(C, "id %d is used on line %s%s%d already", want, LINE_AT(otherFile, other));
        return false;
    }
    int changed = 0, objects = 0, firstId = 0, lastId = 0, oldId = 0, lastCount = 0, lastLine = 0, lastFile = 0;
    for (int k = 0; k < ssCount; k++) {
        const StmtSel *S = &ss[k];
        PFile *F = PatchFile(P, S->file);
        if (!F || S->line < 1 || S->line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(S->file, S->line)); return false; }
        const LineSpan *ls = &F->lines[S->line - 1];
        const char *bad;
        if (!Analyze(st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) return Refuse(C, "%s", bad);
        if (CopyCount(st) != S->copies) { Refuse(C, "line %s%s%d: the copies don't match the loaded map", LINE_AT(S->file, S->line)); return false; }
        int has = st->idTok >= 0 ? st->id : 0;
        int id = want > 0 ? want : has ? has : NextId(C);
        // The selection keeps the same objects (their line's new key, the same index)
        for (int i = 0; i < S->entityCount; i++)
            if (S->copySel[scene->entitySources[S->firstEntity + i].copy]) SelAdd(P, (unsigned int)id, i);
        if (id == has) continue;
        LineOut *o = OutFor(F, S->line);
        if (!o) { Refuse(C, "out of memory"); return false; }
        RwReset(&C->rw);
        RwId(&C->rw, st, id);
        RwBuild(&C->rw, st, &o->text);
        if (C->rw.oom || o->text.oom) { Refuse(C, "out of memory"); return false; }
        if (!changed) firstId = id;
        lastId = id;
        oldId = has;
        lastCount = S->entityCount;
        lastLine = S->line;
        lastFile = S->file;
        objects += S->entityCount;
        changed++;
    }
    if (!changed) {
        if (ssCount == 1) Refuse(C, "line %s%s%d has id %d already", LINE_AT(ss[0].file, ss[0].line), want > 0 ? want : st->id);
        else Refuse(C, "every selected line has an id already");
        return false;
    }
    const char *kept = changed < ssCount ? TextFormat("; %d other line%s had an id already", ssCount - changed,
                                                      ssCount - changed == 1 ? "" : "s") : "";
    if (changed == 1)
        PatchWhat(P, "id %d on line %s%s%d (%d object%s: %d:0%s)%s%s", lastId, LINE_AT(lastFile, lastLine), lastCount,
                  lastCount == 1 ? "" : "s", lastId, lastCount > 1 ? TextFormat(" .. %d:%d", lastId, lastCount - 1) : "",
                  oldId ? TextFormat(", was id %d", oldId) : "", kept);
    else PatchWhat(P, "ids %d..%d on %d lines (%d objects)%s", firstId, lastId, changed, objects, kept);
    return true;
}

// EDIT_ID_REMOVE on the selected statements (sorted by line): their `id n` prefixes go (with the
// blanks up to the next token), nothing else changes; lines without an id are left alone. No
// statement is added or removed, so the selection is kept by statement index (P->selByStmt)
static bool IdRemoveLines(Ctx *C, Patch *P, const StmtSel *ss, int ssCount, Stmt *st)
{
    int changed = 0, objects = 0, lastId = 0, lastLine = 0, lastFile = 0, lastCount = 0;
    P->selByStmt = true;
    for (int k = 0; k < ssCount; k++) {
        const StmtSel *S = &ss[k];
        PFile *F = PatchFile(P, S->file);
        if (!F || S->line < 1 || S->line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(S->file, S->line)); return false; }
        const LineSpan *ls = &F->lines[S->line - 1];
        const char *bad;
        if (!Analyze(st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) return Refuse(C, "%s", bad);
        if (CopyCount(st) != S->copies) { Refuse(C, "line %s%s%d: the copies don't match the loaded map", LINE_AT(S->file, S->line)); return false; }
        for (int i = 0; i < S->entityCount; i++)
            if (S->copySel[scene->entitySources[S->firstEntity + i].copy]) SelAdd(P, (unsigned int)S->prim, i);
        if (st->idTok < 0) continue;
        LineOut *o = OutFor(F, S->line);
        if (!o) { Refuse(C, "out of memory"); return false; }
        RwReset(&C->rw);
        RwDropTokens(&C->rw, st, st->idTok, st->idTok + 2);
        RwDropMacro(&C->rw, st);
        RwBuild(&C->rw, st, &o->text);
        if (C->rw.oom || o->text.oom) { Refuse(C, "out of memory"); return false; }
        lastId = st->id;
        lastLine = S->line;
        lastFile = S->file;
        lastCount = S->entityCount;
        objects += S->entityCount;
        changed++;
    }
    if (!changed) {
        if (ssCount == 1) Refuse(C, "line %s%s%d has no id (its objects' ids are implicit already)", LINE_AT(ss[0].file, ss[0].line));
        else Refuse(C, "no selected line has an id");
        return false;
    }
    const char *kept = changed < ssCount ? TextFormat("; %d other line%s had no id", ssCount - changed,
                                                      ssCount - changed == 1 ? "" : "s") : "";
    if (changed == 1)
        PatchWhat(P, "id %d removed from line %s%s%d (%d object%s, now implicit)%s", lastId, LINE_AT(lastFile, lastLine), lastCount,
                  lastCount == 1 ? "" : "s", kept);
    else PatchWhat(P, "ids removed from %d lines (%d objects, now implicit)%s", changed, objects, kept);
    return true;
}

// The selected objects of a statement whose line stays as it is: in the selection after (their ids don't change)
static void KeepSelection(Patch *P, const StmtSel *S)
{
    for (int i = 0; i < S->entityCount; i++) {
        int e = S->firstEntity + i;
        MS_EntityId *id = S->copySel[scene->entitySources[e].copy] ? MS_PUSH(P->sel, P->selCount, P->selCap) : NULL;
        if (id) *id = scene->entityIds[e];
    }
}

// EDIT_PIVOT / EDIT_MOVABLE on the selected statements (sorted by line): the `pivot` key added,
// replaced or removed, or the `movable` flag added or removed, on each whole line (a `repeat` line is
// not split: the key is the line's, each copy's pivot shifted with it), and an `id n` on a line without
// one (its objects keep their identity). Lights take neither (docs/movable-objects.md 1.1)
static bool PivotLines(Ctx *C, Patch *P, const StmtSel *ss, int ssCount, Stmt *st)
{
    const EditOp *op = C->op;
    bool pivot = op->kind == EDIT_PIVOT;
    if (pivot && op->pivotForm >= MS_PIVOT_FORM_COUNT) return Refuse(C, "pivot: not a pivot");
    if (pivot && op->pivotForm == MS_PIVOT_POINT)
        for (int a = 0; a < 3; a++)
            if (!isfinite(op->pivot[a]) || fabs(op->pivot[a]) > 1e6) return Refuse(C, "pivot: point out of range");
    int changed = 0, objects = 0, lastLine = 0, lastFile = 0;
    for (int k = 0; k < ssCount; k++) {
        const StmtSel *S = &ss[k];
        PFile *F = PatchFile(P, S->file);
        if (!F || S->line < 1 || S->line > F->lineCount) return Refuse(C, "line %s%s%d is not in the file", LINE_AT(S->file, S->line));
        const LineSpan *ls = &F->lines[S->line - 1];
        const char *bad;
        if (!Analyze(st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) return Refuse(C, "line %s%s%d: %s", LINE_AT(S->file, S->line), bad);
        if (CopyCount(st) != S->copies) return Refuse(C, "line %s%s%d: the copies don't match the loaded map", LINE_AT(S->file, S->line));
        if (st->kind == ST_FOG_BANK)
            return Refuse(C, "line %s%s%d: a fogbank takes no pivot or movable (it moves with its group)", LINE_AT(S->file, S->line));
        if (st->kind == ST_PROBE)
            return Refuse(C, "line %s%s%d: a probe takes no pivot or movable (it moves with its group)", LINE_AT(S->file, S->line));
        if (st->kind == ST_LIGHT)
            return Refuse(C, "line %s%s%d: a light turns with its group: it takes no pivot or movable", LINE_AT(S->file, S->line));
        Rewrite *w = &C->rw;
        RwReset(w);
        if (pivot) {
            // the point as the line writes it: copy 0's (a world point of a selected copy: its repeat shift off)
            double p[3] = { op->pivot[0], op->pivot[1], op->pivot[2] };
            if (op->pivotForm == MS_PIVOT_POINT && op->pivotOfCopy && st->reps > 0) {
                int c = 0, g[3];
                while (c < S->copies - 1 && !S->copySel[c]) c++;
                CopyIndices(st, c, g);
                for (int r = 0; r < st->reps; r++)
                    for (int a = 0; a < 3; a++) p[a] -= g[r] * st->repD[r][a];
                for (int a = 0; a < 3; a++) p[a] = Written(p[a]);
            }
            char text[4 * NUMBER_MAX + 32];
            PivotText(op->pivotForm, op->pivotSign, p, text + 1, sizeof(text) - 1);
            text[0] = ' ';
            // (the line has that pivot already: the same form and signs, or the same numbers as written)
            bool same = st->pivotForm == op->pivotForm && memcmp(st->pivotSign, op->pivotSign, 3) == 0;
            for (int a = 0; same && op->pivotForm == MS_PIVOT_POINT && a < 3; a++)
                same = SameNumber(TokValue(st, st->pivotTok + 1 + a), p[a], 6);
            if (same) { KeepSelection(P, S); continue; }
            if (op->pivotForm == MS_PIVOT_DEFAULT) RwDropTokensBefore(w, st, st->pivotTok, st->pivotTok + 1 + st->pivotWords);
            else if (st->pivotTok >= 0) RwStr(w, st->tok[st->pivotTok].s, st->tok[st->pivotTok + st->pivotWords].e, text + 1);
            else RwStr(w, st->lastEnd, st->lastEnd, text);
        } else {
            if ((st->movableTok >= 0) == op->movable) { KeepSelection(P, S); continue; }
            if (op->movable) RwStr(w, st->lastEnd, st->lastEnd, " movable");
            else RwDropTokensBefore(w, st, st->movableTok, st->movableTok + 1);
        }
        int id = st->idTok >= 0 ? st->id : NextId(C);
        if (st->idTok < 0) RwId(w, st, id);
        for (int i = 0; i < S->entityCount; i++)
            if (S->copySel[scene->entitySources[S->firstEntity + i].copy]) SelAdd(P, (unsigned int)id, i);
        LineOut *o = OutFor(F, S->line);
        if (!o) return Refuse(C, "out of memory");
        RwBuild(w, st, &o->text);
        if (w->oom || o->text.oom) return Refuse(C, "out of memory");
        changed++;
        objects += S->entityCount;
        lastLine = S->line;
        lastFile = S->file;
    }
    if (changed == 0)
        return Refuse(C, pivot ? "pivot: every selected line has that pivot already" : op->movable ? "movable: every selected line is movable already"
                                                                                                : "movable: no selected line is movable");
    char text[4 * NUMBER_MAX + 32] = "";
    if (pivot) PivotText(op->pivotForm, op->pivotSign, op->pivot, text, sizeof(text));
    const char *what = pivot ? (op->pivotForm == MS_PIVOT_DEFAULT ? "pivot removed" : text) : op->movable ? "movable" : "movable removed";
    if (changed == 1) PatchWhat(P, "%s on line %s%s%d (%d object%s)", what, LINE_AT(lastFile, lastLine), objects, objects == 1 ? "" : "s");
    else PatchWhat(P, "%s on %d lines (%d objects)", what, changed, objects);
    return true;
}

// After the text of a P->selByStmt patch is loaded: sel[] (statement index, object index) becomes
// the entity ids the scene gave those objects
static void ResolveSelByStmt(MS_EntityId *sel, int n)
{
    int e = 0;
    for (int i = 0; i < n; i++) {
        int prim = (int)sel[i].stmt, k = sel[i].index;
        // (sel[] is in statement order: the search goes on from the last hit)
        if (e >= scene->entityCount || scene->entitySources[e].prim > prim) e = 0;
        while (e < scene->entityCount && scene->entitySources[e].prim != prim) e++;
        int at = e + k;
        sel[i] = at < scene->entityCount && scene->entitySources[at].prim == prim ? scene->entityIds[at] : (MS_EntityId){ 0, -1 };
    }
}

// " by 37.5 deg about 0 1 0 (local) around 2 0 3" etc. for the step's description
static void AmountText(const EditOp *op, char *out, int outSize)
{
    char a[3][NUMBER_MAX], piv[3 * NUMBER_MAX + 16] = "";
    if (op->hasPivot) {
        char p[3][NUMBER_MAX];
        for (int i = 0; i < 3; i++) FormatNum(op->pivot[i], 4, p[i], sizeof(p[i]));
        snprintf(piv, sizeof(piv), " around %s %s %s", p[0], p[1], p[2]);
    }
    const char *loc = op->local ? " (local)" : "";
    if (op->kind == EDIT_SET_ROTATION) {
        for (int i = 0; i < 3; i++) FormatNum(op->ypr[i], 4, a[i], sizeof(a[i]));
        snprintf(out, outSize, " to yaw %s pitch %s roll %s", a[0], a[1], a[2]);
        return;
    }
    if (op->kind == EDIT_ROTATE) {
        bool noAxis = op->axis[0] == 0.0 && op->axis[1] == 0.0 && op->axis[2] == 0.0;
        if (noAxis) {
            FormatNum(op->degrees, 4, a[0], sizeof(a[0]));
            FormatNum(op->pitch, 4, a[1], sizeof(a[1]));
            FormatNum(op->roll, 4, a[2], sizeof(a[2]));
            if (op->pitch == 0.0 && op->roll == 0.0) snprintf(out, outSize, " by %s deg%s%s", a[0], loc, piv);
            else snprintf(out, outSize, " by yaw %s pitch %s roll %s deg%s%s", a[0], a[1], a[2], loc, piv);
        } else {
            char ax[3][NUMBER_MAX], an[NUMBER_MAX];
            for (int i = 0; i < 3; i++) FormatNum(op->axis[i], 4, ax[i], sizeof(ax[i]));
            FormatNum(op->angle, 4, an, sizeof(an));
            snprintf(out, outSize, " by %s deg about %s %s %s%s%s", an, ax[0], ax[1], ax[2], loc, piv);
        }
        return;
    }
    const double *v = op->kind == EDIT_SCALE ? op->factor : op->size;
    for (int i = 0; i < 3; i++) FormatNum(v[i], 4, a[i], sizeof(a[i]));
    if (op->kind == EDIT_SCALE && v[0] == v[1] && v[0] == v[2]) snprintf(out, outSize, " by %s%s%s", a[0], loc, piv);
    else snprintf(out, outSize, " %s %s %s %s%s%s", op->kind == EDIT_SCALE ? "by" : "to", a[0], a[1], a[2], loc, piv);
}

// --- Materials of the painting (docs/painting.md 3.1, 10.3) ---------------------------------

// How deep map-text file `file` is imported (0: the main file)
static int ImportDepth(int file)
{
    int d = 0;
    for (const MS_MapFile *f; file > 0 && (f = MS_MapFileAt(scene, file)) && d < MS_MapFileCount(scene); d++)
        file = f->importFile;
    return d;
}

// The order of two lines (1-based) of the scene's map-text files in the map's text with every import
// pasted in (where materials are defined and named): < 0, 0 or > 0. A line of an imported file
// comes right after the import line that reached it (and before the line after that)
static int ExpandedCompare(int f1, int l1, int f2, int l2)
{
    int d1 = ImportDepth(f1), d2 = ImportDepth(f2);
    bool lifted1 = false, lifted2 = false;
    // (each to the import line that reached it, until both are in the same file)
    for (; d1 > d2; d1--, lifted1 = true) { const MS_MapFile *f = MS_MapFileAt(scene, f1); l1 = f->importLine; f1 = f->importFile; }
    for (; d2 > d1; d2--, lifted2 = true) { const MS_MapFile *f = MS_MapFileAt(scene, f2); l2 = f->importLine; f2 = f->importFile; }
    while (f1 != f2 && f1 > 0 && f2 > 0) {
        const MS_MapFile *a = MS_MapFileAt(scene, f1), *b = MS_MapFileAt(scene, f2);
        l1 = a->importLine;
        f1 = a->importFile;
        l2 = b->importLine;
        f2 = b->importFile;
    }
    if (l1 != l2) return (l1 > l2) - (l1 < l2);
    return (int)lifted1 - (int)lifted2;     // (the imported file's lines come after its import line)
}

// The material statement on line `l` (0-based) of F: true when it is `material "name" ...`
// (name NULL: any material), the line tokenized into st
static bool MaterialLineIs(const PFile *F, int l, const char *name, Stmt *st)
{
    const char *s = F->text + F->lines[l].start;
    int len = F->lines[l].contentEnd - F->lines[l].start, i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (len - i < 9 || memcmp(s + i, "material", 8) != 0) return false;
    st->text = s;
    st->len = len;
    if (!Tokenize(st) || st->n < 2 || !TokIs(st, 0, "material") || !st->tok[1].quoted) return false;
    if (!name) return true;
    int n = st->tok[1].e - st->tok[1].s - 2;
    return n == (int)strlen(name) && memcmp(s + st->tok[1].s + 1, name, (size_t)n) == 0;
}

// The tokens of one material key and its values, [k, end): word keys take one word, uniform a name
// and numbers, samplers a name and a path, the others the numbers or the quoted path after them
static int KeyEnd(const Stmt *st, int k)
{
    static const char *const WORD[] = { "filter", "wrap", "cull", "transparency", "prepass", "blend", "unlit", "instanced", "inherit",
                                        "paint_filter" };
    char key[32];
    if (!TokCopy(st, k, key, sizeof(key)) || key[0] == '-') return k + 1;
    int e = k + 1;
    for (size_t i = 0; i < sizeof(WORD) / sizeof(WORD[0]); i++)
        if (strcmp(key, WORD[i]) == 0) return e < st->n ? e + 1 : e;
    if (strcmp(key, "sampler") == 0 || strcmp(key, "data_sampler") == 0) return k + 3 <= st->n ? k + 3 : st->n;
    if (strcmp(key, "uniform") == 0 && e < st->n) e++;
    while (e < st->n && (st->tok[e].quoted || TokNum(st, e, NULL, NULL))) e++;
    return e;
}

// Token k's word (st) equals key token kk's (ks) without its leading '-'
static bool KeyNameIs(const Stmt *st, int k, const Stmt *ks, int kk)
{
    int a = st->tok[k].s, an = st->tok[k].e - a, b = ks->tok[kk].s, bn = ks->tok[kk].e - b;
    if (st->tok[k].quoted || ks->tok[kk].quoted) return false;
    if (bn > 0 && ks->text[b] == '-') { b++; bn--; }
    return an == bn && memcmp(st->text + a, ks->text + b, (size_t)an) == 0;
}

// Removes tokens [from, to) with the blanks after them, or at the end of the line with the blanks
// before them
static void RwDropKey(Rewrite *w, const Stmt *st, int from, int to)
{
    if (to < st->n) { RwDropTokens(w, st, from, to); return; }
    int s = st->tok[from].s;
    while (s > 0 && (st->text[s - 1] == ' ' || st->text[s - 1] == '\t')) s--;
    RwStr(w, s, st->tok[to - 1].e, "");
}

// A line (0-based) of a scene file, for lists in the map's text order (ExpandedCompare)
typedef struct { int file, line; } FileLine;

static int CompareFileLines(const void *a, const void *b)
{
    const FileLine *x = a, *y = b;
    return ExpandedCompare(x->file, x->line + 1, y->file, y->line + 1);
}

// The lines (0-based) of every file of P that are `material "name" ...` (NULL: any), in the map's
// text order (its first one defines the material). False: out of memory
static bool MaterialLines(const Patch *P, const char *name, Stmt *st, FileLine **out, int *count)
{
    int cap = 0;
    *out = NULL;
    *count = 0;
    for (int f = 0; f < P->fileCount; f++)
        for (int l = 0; P->files[f].scene >= 0 && l < P->files[f].lineCount; l++)
            if (MaterialLineIs(&P->files[f], l, name, st)) {
                FileLine *slot = MS_PUSH(*out, *count, cap);
                if (!slot) return false;
                *slot = (FileLine){ P->files[f].scene, l };
            }
    if (*count > 1) qsort(*out, (size_t)*count, sizeof(FileLine), CompareFileLines);
    return true;
}

// EDIT_MATERIAL_SET: every key of matKeys replaces the same key on the material's lines (the first
// one found in the map's text order, in whichever file; later ones go), "-key" removes it, a key the
// material doesn't have is added at the end of its first line (in that line's file)
static bool MaterialSet(Ctx *C, Patch *P, Stmt *st)
{
    const EditOp *op = C->op;
    if (!op->matName || !op->matName[0]) { Refuse(C, "material-set needs a material name"); return false; }
    Stmt ks = { .text = op->matKeys ? op->matKeys : "", .len = op->matKeys ? (int)strlen(op->matKeys) : 0 };
    bool ok = false;
    bool *found = NULL, *written = NULL;
    FileLine *mlines = NULL;
    int mlCount = 0;
    if (!Tokenize(&ks)) { Refuse(C, "material-set: cannot read the keys"); goto done; }
    if (ks.n == 0) { Refuse(C, "material-set needs keys"); goto done; }
    if (!MaterialLines(P, op->matName, st, &mlines, &mlCount)) { Refuse(C, "out of memory"); goto done; }
    if (mlCount == 0) { Refuse(C, "no material \"%s\" in the map", op->matName); goto done; }
    if (!(found = calloc((size_t)ks.n, sizeof(bool))) || !(written = calloc((size_t)ks.n, sizeof(bool)))) { Refuse(C, "out of memory"); goto done; }
    // Pass 0 finds which keys the material has, pass 1 writes the lines
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < mlCount; i++) {
            PFile *F = PatchFile(P, mlines[i].file);
            int l = mlines[i].line;
            MaterialLineIs(F, l, op->matName, st);
            RwReset(&C->rw);
            int splices = 0;
            for (int kk = 0; kk < ks.n; kk = KeyEnd(&ks, kk)) {
                bool remove = ks.text[ks.tok[kk].s] == '-';
                for (int k = 2; k < st->n; k = KeyEnd(st, k)) {
                    if (!KeyNameIs(st, k, &ks, kk)) continue;
                    int e = KeyEnd(st, k), ke = KeyEnd(&ks, kk);
                    if (pass == 0) { found[kk] = true; continue; }
                    // (the first occurrence is replaced, the later ones removed)
                    if (!remove && !written[kk]) {
                        RwSet(&C->rw, st->tok[k].s, st->tok[e - 1].e, ks.text + ks.tok[kk].s, ks.tok[ke - 1].e - ks.tok[kk].s);
                        written[kk] = true;
                    } else RwDropKey(&C->rw, st, k, e);
                    splices++;
                }
            }
            if (pass == 1 && i == 0)
                for (int kk = 0; kk < ks.n; kk = KeyEnd(&ks, kk)) {
                    if (found[kk] || ks.text[ks.tok[kk].s] == '-') continue;
                    int ke = KeyEnd(&ks, kk), at = st->tok[st->n - 1].e;
                    StrBuf b = { 0 };
                    SbStr(&b, " ");
                    SbAdd(&b, ks.text + ks.tok[kk].s, ks.tok[ke - 1].e - ks.tok[kk].s);
                    if (b.oom) { free(b.s); Refuse(C, "out of memory"); goto done; }
                    RwSet(&C->rw, at, at, b.s, b.len);
                    free(b.s);
                    splices++;
                }
            if (pass == 0 || splices == 0) continue;
            LineOut *o = OutFor(F, l + 1);
            if (!o) { Refuse(C, "out of memory"); goto done; }
            RwBuild(&C->rw, st, &o->text);
            if (C->rw.oom || o->text.oom) { Refuse(C, "out of memory"); goto done; }
        }
    PatchWhat(P, "material %s: %.150s", op->matName, ks.text);
    ok = true;
done:
    free(found);
    free(written);
    free(mlines);
    StmtFree(&ks);
    return ok;
}

// --- The paint layer's statements (docs/painting.md 4.2, 10.3) -------------------------------

#define PAINT_BLOCK "# paint (draw mode)"
static const char *const PAINT_FACE_NAMES[6] = { "+x", "-x", "+y", "-y", "+z", "-z" };

// One `paint` statement of the text, as written
typedef struct {
    int line, file;         // 1-based, and the scene's map-text file
    bool own;
    char material[256];     // the material's name ("" for own)
    unsigned int id;
    int index;
    bool box;               // faces (a box's, or a shape's parts), not a slot
    int shapeKind;          // the entity is a shape of this MS_ShapeKind (its part names), -1: a box
    unsigned char faces;    // boxes: face bits; shapes: part bits
    int slot;               // models
    int rect[4];
    signed char filter;     // `paint_filter`: -1 not written, 0 trilinear, 1 nearest
    int facesTok, rectTok, filterTok;   // token indices (filterTok -1: none)
} PaintLine;

// The name of face / part bit f: a box's face, or part f of a shape of kind shapeKind (>= 0;
// docs/editor-tools.md 2.5a); NULL when it has none
static const char *PaintPartName(int shapeKind, int f)
{
    if (shapeKind >= 0) return MS_ShapePartName((MS_ShapeKind)shapeKind, f);
    return f >= 0 && f < 6 ? PAINT_FACE_NAMES[f] : NULL;
}

// "+x,-z" for face bits (a shape's: "side,top")
static void PaintFacesText(int shapeKind, unsigned char faces, char *out, int size)
{
    int n = 0;
    out[0] = '\0';
    for (int f = 0; f < 6 && n < size; f++)
        if ((faces & (1u << f)) && PaintPartName(shapeKind, f))
            n += snprintf(out + n, (size_t)(size - n), "%s%s", n ? "," : "", PaintPartName(shapeKind, f));
}

// The shape kind of a paint entry's entity id:index in the loaded map (its part names), -1: not a
// shape (or not in the map)
static int PaintShapeKind(unsigned int id, int index)
{
    int e = MS_FindEntity(scene, (MS_EntityId){ id, index });
    if (e < 0) return -1;
    MS_ObjRef o = scene->entityObjects[e];
    return o.kind == MS_OBJ_SHAPE && o.index >= 0 && o.index < scene->shapeCount ? (int)scene->shapes[o.index].kind : -1;
}

// The shape kind of an object (its part names), -1: not a shape
static int ObjShapeKind(MS_ObjRef o)
{
    return o.kind == MS_OBJ_SHAPE && o.index >= 0 && o.index < scene->shapeCount ? (int)scene->shapes[o.index].kind : -1;
}

// Line l (0-based) of F as a paint statement, tokenized into st (false: it is none, or not one this
// editor can read)
static bool ReadPaintLine(const PFile *F, int l, Stmt *st, PaintLine *pl)
{
    const char *s = F->text + F->lines[l].start;
    int len = F->lines[l].contentEnd - F->lines[l].start, i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (len - i < 6 || memcmp(s + i, "paint", 5) != 0 || (s[i + 5] != ' ' && s[i + 5] != '\t')) return false;
    st->text = s;
    st->len = len;
    if (!Tokenize(st) || st->n < 8 || !TokIs(st, 0, "paint")) return false;
    memset(pl, 0, sizeof(*pl));
    pl->line = l + 1;
    pl->file = F->scene;
    pl->filterTok = -1;
    pl->filter = -1;
    pl->slot = -1;
    pl->shapeKind = -1;
    if (st->tok[1].quoted) {
        int n = st->tok[1].e - st->tok[1].s - 2;
        if (n >= (int)sizeof(pl->material)) return false;
        memcpy(pl->material, s + st->tok[1].s + 1, (size_t)n);
        pl->material[n] = '\0';
    } else if (TokIs(st, 1, "own")) pl->own = true;
    else return false;
    char ent[64];
    if (!TokCopy(st, 2, ent, sizeof(ent))) return false;
    char *colon = strchr(ent, ':'), *end;
    if (!colon) return false;
    *colon = '\0';
    unsigned long id = strtoul(ent, &end, 10);
    if (end == ent || *end) return false;
    long index = strtol(colon + 1, &end, 10);
    if (end == colon + 1 || *end || index < 0 || index > INT_MAX) return false;
    pl->id = (unsigned int)id;
    pl->index = (int)index;
    int t = 4;
    if (TokIs(st, 3, "slot")) {
        if (!TokInt(st, 4, &pl->slot)) return false;
        t = 5;
    } else {
        char faces[64];
        if (!TokCopy(st, 3, faces, sizeof(faces))) return false;
        pl->box = true;
        pl->facesTok = 3;
        pl->shapeKind = PaintShapeKind(pl->id, pl->index);
        for (char *f = faces; ; ) {
            size_t fl = strcspn(f, ",");
            int face = -1;
            for (int k = 0; k < 6; k++) {
                const char *name = PaintPartName(pl->shapeKind, k);
                if (name && fl == strlen(name) && strncmp(f, name, fl) == 0) face = k;
            }
            if (face < 0) return false;
            pl->faces |= (unsigned char)(1u << face);
            if (!f[fl]) break;
            f += fl + 1;
        }
    }
    if (t + 4 > st->n) return false;
    pl->rectTok = t;
    for (int k = 0; k < 4; k++) if (!TokInt(st, t + k, &pl->rect[k])) return false;
    if (t + 4 < st->n && TokIs(st, t + 4, "paint_filter")) {
        pl->filterTok = t + 4;
        pl->filter = (signed char)(TokIs(st, t + 5, "nearest") ? 1 : 0);
    }
    return true;
}

// The order of the paint block: by material (named ones first, by name; then own), entity, face / slot
static int PaintLineCompare(const PaintLine *a, const PaintLine *b)
{
    if (a->own != b->own) return a->own ? 1 : -1;
    int c = strcmp(a->material, b->material);
    if (c) return c;
    if (a->id != b->id) return a->id < b->id ? -1 : 1;
    if (a->index != b->index) return a->index < b->index ? -1 : 1;
    if (a->box != b->box) return a->box ? -1 : 1;
    if (a->box) {
        int fa = 0, fb = 0;
        while (fa < 6 && !(a->faces & (1u << fa))) fa++;
        while (fb < 6 && !(b->faces & (1u << fb))) fb++;
        return (fa > fb) - (fa < fb);
    }
    return (a->slot > b->slot) - (a->slot < b->slot);
}

// The new text of the lines a paint op changes: a line rewritten (body) or deleted, and lines that
// go after it (after); emitted as LineOuts in line order at the end (PaintOutsEmit)
typedef struct {
    int line, file;
    bool rewritten, deleted;
    StrBuf body, after;
} PaintOut;

typedef struct {
    PaintOut *v;
    int n, cap;
    PaintLine *lines;       // every paint statement of the map's files
    int lineCount, lineCap;
} PaintEdit;

static PaintOut *PaintOutFor(PaintEdit *pe, int file, int line)
{
    for (int i = 0; i < pe->n; i++) if (pe->v[i].line == line && pe->v[i].file == file) return &pe->v[i];
    PaintOut *o = MS_PUSH(pe->v, pe->n, pe->cap);
    if (o) { o->line = line; o->file = file; }
    return o;
}

// One more line after the out's line (and the lines already added after it)
static void PaintAfter(PaintOut *o, const char *text)
{
    if (o->after.len > 0) SbStr(&o->after, "\n");
    SbStr(&o->after, text);
}

static void PaintEditFree(PaintEdit *pe)
{
    for (int i = 0; i < pe->n; i++) {
        free(pe->v[i].body.s);
        free(pe->v[i].after.s);
    }
    free(pe->v);
    free(pe->lines);
    memset(pe, 0, sizeof(*pe));
}

static int CompareOuts(const void *a, const void *b)
{
    const LineOut *x = a, *y = b;
    return (x->line > y->line) - (x->line < y->line);
}

// The outs as the patch's LineOuts (MakeHunks puts each file's in line order)
static bool PaintOutsEmit(Patch *P, PaintEdit *pe)
{
    for (int i = 0; i < pe->n; i++) {
        PaintOut *po = &pe->v[i];
        if (po->body.oom || po->after.oom) return false;
        PFile *F = PatchFile(P, po->file);
        LineOut *o = F ? OutFor(F, po->line) : NULL;
        if (!o) return false;
        const LineSpan *ls = &F->lines[po->line - 1];
        bool keep = !po->deleted;
        if (keep && po->rewritten) SbAdd(&o->text, po->body.s ? po->body.s : "", po->body.len);
        else if (keep) SbAdd(&o->text, F->text + ls->start, ls->contentEnd - ls->start);
        if (po->after.len > 0) {
            if (keep) SbStr(&o->text, "\n");
            SbAdd(&o->text, po->after.s, po->after.len);
        }
        o->deleted = !keep && po->after.len == 0;
        if (o->text.oom) return false;
    }
    return true;
}

// Every paint statement of the map's files into pe->lines (an object's entries can be in any file)
static bool PaintScan(const Patch *P, PaintEdit *pe, Stmt *st)
{
    for (int f = 0; f < P->fileCount; f++)
        for (int l = 0; P->files[f].scene >= 0 && l < P->files[f].lineCount; l++) {
            PaintLine pl;
            if (!ReadPaintLine(&P->files[f], l, st, &pl)) continue;
            PaintLine *slot = MS_PUSH(pe->lines, pe->lineCount, pe->lineCap);
            if (!slot) return false;
            *slot = pl;
        }
    return true;
}

// The selected object's line (analyzed into st) and its file, its `id` (0: none) and its index
// within the line
static bool PaintObject(Ctx *C, Patch *P, MS_ObjRef obj, Stmt *st, int *file, int *line, int *id, int *index)
{
    int e = MS_ObjectEntity(scene, obj);
    if (e < 0 || (obj.kind != MS_OBJ_BOX && obj.kind != MS_OBJ_MODEL && obj.kind != MS_OBJ_SHAPE)) {
        Refuse(C, "paint: select a box, a shape or a model (one object)");
        return false;
    }
    const MS_Source *src = &scene->entitySources[e];
    int first = e;
    while (first > 0 && scene->entitySources[first - 1].prim == src->prim) first--;
    *index = e - first;
    *line = src->line;
    *file = src->file;
    PFile *F = PatchFile(P, src->file);
    if (!F || *line < 1 || *line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(*file, *line)); return false; }
    const LineSpan *ls = &F->lines[*line - 1];
    const char *bad;
    if (!Analyze(st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) return Refuse(C, "%s", bad);
    *id = st->idTok >= 0 ? st->id : 0;
    return true;
}

// The paint statement is the object's (id, index) in the op's material
static bool PaintLineOf(const PaintLine *pl, const EditOp *op, int id, int index)
{
    if (id <= 0 || pl->id != (unsigned int)id || pl->index != index) return false;
    if (!op->paint.material) return pl->own;
    return !pl->own && strcmp(pl->material, op->paint.material) == 0;
}

// The paint statement on its line rewritten with its faces token replaced
static bool PaintRewriteFaces(Ctx *C, Patch *P, PaintOut *o, const PaintLine *pl, unsigned char faces, Stmt *st)
{
    PaintLine cur;
    PFile *F = PatchFile(P, pl->file);
    if (!F || !ReadPaintLine(F, pl->line - 1, st, &cur)) return false;
    char text[64];
    PaintFacesText(cur.shapeKind, faces, text, sizeof(text));
    RwReset(&C->rw);
    RwStr(&C->rw, st->tok[cur.facesTok].s, st->tok[cur.facesTok].e, text);
    o->body.len = 0;
    RwBuild(&C->rw, st, &o->body);
    o->rewritten = true;
    return !C->rw.oom && !o->body.oom;
}

// The faces `take` leave the object's other entries of the material (skip: the entry that keeps
// them, -1); an entry left without faces goes
static bool PaintSteal(Ctx *C, Patch *P, PaintEdit *pe, Stmt *st, int id, int index, unsigned char take, int skip)
{
    const EditOp *op = C->op;
    for (int k = 0; k < pe->lineCount; k++) {
        const PaintLine *pl = &pe->lines[k];
        if (k == skip || !pl->box || !(pl->faces & take) || !PaintLineOf(pl, op, id, index)) continue;
        PaintOut *o = PaintOutFor(pe, pl->file, pl->line);
        if (!o) return false;
        unsigned char left = (unsigned char)(pl->faces & ~take);
        if (!left) o->deleted = true;
        else if (!PaintRewriteFaces(C, P, o, pl, left, st)) return false;
    }
    return true;
}

static bool PaintRectOk(Ctx *C, const int r[4])
{
    if (r[0] < 0 || r[1] < 0 || r[2] < 1 || r[3] < 1 || r[0] > 1000000 || r[1] > 1000000 || r[2] > 1000000 || r[3] > 1000000) {
        Refuse(C, "paint: the rectangle must be x y >= 0, w h >= 1");
        return false;
    }
    return true;
}

// The paint block's comment line in F (1-based, 0: none)
static int PaintBlockLine(const PFile *F)
{
    for (int l = 0; l < F->lineCount; l++) {
        int len = F->lines[l].contentEnd - F->lines[l].start;
        if (len == (int)strlen(PAINT_BLOCK) && memcmp(F->text + F->lines[l].start, PAINT_BLOCK, (size_t)len) == 0) return l + 1;
    }
    return 0;
}

// EDIT_PAINT_ADD (docs/painting.md 3.3, 4.2)
// (the statement goes into the paint block of the painted object's file; the material's paint key
// onto the material's first line, in its file)
static bool PaintAdd(Ctx *C, Patch *P, PaintEdit *pe, MS_ObjRef obj, Stmt *st)
{
    const EditOp *op = C->op;
    const char *mat = op->paint.material;
    bool model = obj.kind == MS_OBJ_MODEL;
    if (mat && (!mat[0] || strchr(mat, '"'))) { Refuse(C, "paint: bad material name"); return false; }
    if (!model && (!mat || (op->paint.faces & EDIT_PAINT_ALL_FACES) == 0 || (op->paint.faces & ~EDIT_PAINT_ALL_FACES))) {
        Refuse(C, "paint-add on a box or shape takes a material and faces");
        return false;
    }
    int shapeKind = ObjShapeKind(obj);
    for (int f = 0; shapeKind >= 0 && f < 6; f++)
        if ((op->paint.faces & (1u << f)) && !PaintPartName(shapeKind, f)) {
            Refuse(C, "paint-add: a %s has %d part%s", MsgNameOr(MS_ShapeKindName((MS_ShapeKind)shapeKind)), MS_ShapePartCount((MS_ShapeKind)shapeKind),
                   MS_ShapePartCount((MS_ShapeKind)shapeKind) == 1 ? "" : "s");
            return false;
        }
    if (model && op->paint.slot < 0) { Refuse(C, "paint-add on a model takes a slot"); return false; }
    if (!PaintRectOk(C, op->paint.rect)) return false;
    int file, line, id, index;
    if (!PaintObject(C, P, obj, st, &file, &line, &id, &index)) return false;
    PFile *F = PatchFile(P, file);
    bool newId = id == 0;
    if (newId) {
        id = NextId(C);
        PaintOut *o = PaintOutFor(pe, file, line);
        if (!o) return false;
        RwReset(&C->rw);
        RwId(&C->rw, st, id);
        RwBuild(&C->rw, st, &o->body);
        o->rewritten = true;
    }
    // A model slot has one entry per material; a box's faces leave the entries they were in
    for (int k = 0; !newId && model && k < pe->lineCount; k++)
        if (!pe->lines[k].box && pe->lines[k].slot == op->paint.slot && PaintLineOf(&pe->lines[k], op, id, index)) {
            Refuse(C, "paint: slot %d of %d:%d already has an entry (line %s%s%d)", op->paint.slot, id, index,
                     LINE_AT(pe->lines[k].file, pe->lines[k].line));
            return false;
        }
    if (!newId && !model && !PaintSteal(C, P, pe, st, id, index, op->paint.faces, -1)) return false;

    // The material's paint key (on its first line), or a line of its own for the built-in "default"
    int blockLine = PaintBlockLine(F);
    StrBuf matLine = { 0 };
    char key[MS_PATH_MAX + 64] = "";
    if (mat) {
        if (!op->paint.atlas || !op->paint.atlas[0] || strchr(op->paint.atlas, '"')) {
            Refuse(C, "paint-add: bad atlas path");
            return false;
        }
        snprintf(key, sizeof(key), "paint \"%s\"%s", op->paint.atlas, op->paint.nearest ? " paint_filter nearest" : "");
        FileLine *ml = NULL;
        int mlCount = 0;
        if (!MaterialLines(P, mat, st, &ml, &mlCount)) { free(ml); return false; }
        bool hasKey = false;
        for (int i = 0; i < mlCount; i++) {
            MaterialLineIs(PatchFile(P, ml[i].file), ml[i].line, mat, st);
            for (int k = 2; k < st->n; k = KeyEnd(st, k)) hasKey = hasKey || TokIs(st, k, "paint");
        }
        FileLine first = mlCount > 0 ? ml[0] : (FileLine){ -1, -1 };
        free(ml);
        if (mlCount == 0 && strcmp(mat, "default") != 0) {
            Refuse(C, "no material \"%s\" in the map", mat);
            return false;
        }
        if (mlCount == 0) SbFmt(&matLine, "material \"default\" %s", key);
        else if (!hasKey) {
            MaterialLineIs(PatchFile(P, first.file), first.line, mat, st);
            PaintOut *o = PaintOutFor(pe, first.file, first.line + 1);
            if (!o) return false;
            char add[MS_PATH_MAX + 80];
            snprintf(add, sizeof(add), " %s", key);
            RwReset(&C->rw);
            int at = st->tok[st->n - 1].e;
            RwStr(&C->rw, at, at, add);
            o->body.len = 0;
            RwBuild(&C->rw, st, &o->body);
            o->rewritten = true;
        }
    }

    // The statement, sorted into the block (appended at the end of the file with the block when the
    // file has none)
    PaintLine me = { .own = !mat, .id = (unsigned int)id, .index = index, .box = !model, .shapeKind = shapeKind,
                     .faces = op->paint.faces, .slot = model ? op->paint.slot : -1 };
    if (mat) snprintf(me.material, sizeof(me.material), "%s", mat);
    StrBuf stmt = { 0 };
    char where[64];
    if (model) snprintf(where, sizeof(where), "slot %d", op->paint.slot);
    else PaintFacesText(shapeKind, op->paint.faces, where, sizeof(where));
    const int *r = op->paint.rect;
    if (mat) SbFmt(&stmt, "paint \"%s\" %d:%d %s %d %d %d %d", mat, id, index, where, r[0], r[1], r[2], r[3]);
    else SbFmt(&stmt, "paint own %d:%d %s %d %d %d %d%s", id, index, where, r[0], r[1], r[2], r[3], op->paint.nearest ? " paint_filter nearest" : "");
    bool ok = !stmt.oom && !matLine.oom;
    if (ok && blockLine) {
        // after the block's last statement that sorts before it (the comment and material lines
        // right after it are the block's head)
        int after = blockLine;
        for (int l = blockLine; l < F->lineCount; l++) {
            PaintLine pl;
            if (ReadPaintLine(F, l, st, &pl)) {
                if (PaintLineCompare(&pl, &me) > 0) break;
                after = l + 1;
            } else if (after == l && MaterialLineIs(F, l, NULL, st)) after = l + 1;
            else break;
        }
        if (matLine.len) {
            PaintOut *o = PaintOutFor(pe, file, blockLine);
            ok = o != NULL;
            if (ok) PaintAfter(o, matLine.s);
        }
        PaintOut *o = ok ? PaintOutFor(pe, file, after) : NULL;
        ok = o != NULL;
        if (ok) PaintAfter(o, stmt.s);
    } else if (ok) {
        int last = F->lineCount;
        PaintOut *o = last > 0 ? PaintOutFor(pe, file, last) : NULL;
        ok = o != NULL;
        if (ok) {
            const LineSpan *ls = &F->lines[last - 1];
            bool blank = true;
            for (int i = ls->start; i < ls->contentEnd && blank; i++) blank = F->text[i] == ' ' || F->text[i] == '\t' || F->text[i] == '\r';
            // (a blank line before the block's comment, unless the file ends with one)
            if (o->after.len > 0) SbStr(&o->after, "\n");
            SbFmt(&o->after, "%s" PAINT_BLOCK, blank ? "" : "\n");
            if (matLine.len) PaintAfter(o, matLine.s);
            PaintAfter(o, stmt.s);
        }
    }
    if (ok) {
        SelAdd(P, (unsigned int)id, index);
        PatchWhat(P, "%.190s", stmt.s);
    } else if (!C->refused) Refuse(C, "out of memory");
    free(stmt.s);
    free(matLine.s);
    return ok;
}

// EDIT_PAINT_SET: the entry's faces, rectangle and (own entries) filter
static bool PaintSet(Ctx *C, Patch *P, PaintEdit *pe, const MS_ObjRef *sel, int selCount, Stmt *st)
{
    const EditOp *op = C->op;
    bool rect = op->paint.rect[2] > 0;
    if (rect && !PaintRectOk(C, op->paint.rect)) return false;
    if (rect && selCount != 1) { Refuse(C, "paint-set with a rectangle: select one object"); return false; }
    for (int i = 0; i < selCount; i++) {
        int file, line, id, index;
        if (!PaintObject(C, P, sel[i], st, &file, &line, &id, &index)) return false;
        bool model = sel[i].kind == MS_OBJ_MODEL;
        if (!model && (op->paint.faces & EDIT_PAINT_ALL_FACES) == 0) {
            Refuse(C, "paint-set on a box takes faces");
            return false;
        }
        int first = 0;
        while (first < 5 && !(op->paint.faces & (1u << first))) first++;
        // (the entry with the given rectangle, else the one holding the first face / the slot)
        int k = pe->lineCount;
        for (int j = 0; rect && j < pe->lineCount && k == pe->lineCount; j++) {
            const PaintLine *pl = &pe->lines[j];
            if (PaintLineOf(pl, op, id, index) && pl->box != model && memcmp(pl->rect, op->paint.rect, sizeof(pl->rect)) == 0) k = j;
        }
        for (int j = 0; j < pe->lineCount && k == pe->lineCount; j++) {
            const PaintLine *pl = &pe->lines[j];
            if (!PaintLineOf(pl, op, id, index) || pl->box == model) continue;
            if (model ? pl->slot == op->paint.slot : (pl->faces & (1u << first)) != 0) k = j;
        }
        if (k == pe->lineCount) {
            char where[32];
            const char *part = PaintPartName(ObjShapeKind(sel[i]), first);
            if (model) snprintf(where, sizeof(where), "slot %d", op->paint.slot);
            else snprintf(where, sizeof(where), "%s", part ? part : "?");
            Refuse(C, "paint-set: line %s%s%d has no entry of %s for %s", LINE_AT(file, line),
                     op->paint.material ? op->paint.material : "its own material", where);
            return false;
        }
        const PaintLine *pl = &pe->lines[k];
        if (!model && !PaintSteal(C, P, pe, st, id, index, op->paint.faces, k)) return false;
        PaintOut *o = PaintOutFor(pe, pl->file, pl->line);
        if (!o) return false;
        PaintLine cur;
        ReadPaintLine(PatchFile(P, pl->file), pl->line - 1, st, &cur);
        RwReset(&C->rw);
        if (!model && op->paint.faces != pl->faces) {
            char faces[64];
            PaintFacesText(ObjShapeKind(sel[i]), op->paint.faces, faces, sizeof(faces));
            RwStr(&C->rw, st->tok[pl->facesTok].s, st->tok[pl->facesTok].e, faces);
        }
        for (int c = 0; rect && c < 4; c++)
            if (op->paint.rect[c] != pl->rect[c]) {
                char n[24];
                snprintf(n, sizeof(n), "%d", op->paint.rect[c]);
                RwStr(&C->rw, st->tok[pl->rectTok + c].s, st->tok[pl->rectTok + c].e, n);
            }
        if (pl->own && op->paint.filter >= 0 && op->paint.filter != (pl->filter > 0 ? 1 : 0)) {
            if (op->paint.filter == 1 && pl->filterTok < 0) {
                int at = st->tok[st->n - 1].e;
                RwStr(&C->rw, at, at, " paint_filter nearest");
            } else if (op->paint.filter == 1) RwStr(&C->rw, st->tok[pl->filterTok + 1].s, st->tok[pl->filterTok + 1].e, "nearest");
            else RwDropKey(&C->rw, st, pl->filterTok, pl->filterTok + 2 <= st->n ? pl->filterTok + 2 : st->n);
        }
        if (C->rw.n > 0) {
            o->body.len = 0;
            RwBuild(&C->rw, st, &o->body);
            o->rewritten = true;
        }
        SelAdd(P, (unsigned int)id, index);
        if (i == 0) {
            char where[64];
            if (model) snprintf(where, sizeof(where), "slot %d", op->paint.slot);
            else PaintFacesText(ObjShapeKind(sel[i]), op->paint.faces, where, sizeof(where));
            PatchWhat(P, "paint %.120s %d:%d %s", op->paint.material ? op->paint.material : "own", id, index, where);
            if (rect && P->what)
                PatchWhat(P, "%s %d %d %d %d", P->what, op->paint.rect[0], op->paint.rect[1], op->paint.rect[2], op->paint.rect[3]);
        }
    }
    if (selCount > 1 && P->what) PatchWhat(P, "%s (and %d more)", P->what, selCount - 1);
    return true;
}

// EDIT_PAINT_REMOVE
static bool PaintRemove(Ctx *C, Patch *P, PaintEdit *pe, MS_ObjRef obj, Stmt *st)
{
    const EditOp *op = C->op;
    int file, line, id, index;
    if (!PaintObject(C, P, obj, st, &file, &line, &id, &index)) return false;
    unsigned char mask = op->paint.faces ? op->paint.faces : EDIT_PAINT_ALL_FACES;
    int hit = 0;
    for (int k = 0; k < pe->lineCount; k++) {
        const PaintLine *pl = &pe->lines[k];
        if (!PaintLineOf(pl, op, id, index)) continue;
        if (pl->box ? !(pl->faces & mask) : (op->paint.slot >= 0 && pl->slot != op->paint.slot)) continue;
        PaintOut *o = PaintOutFor(pe, pl->file, pl->line);
        if (!o) return false;
        hit++;
        unsigned char left = pl->box ? (unsigned char)(pl->faces & ~mask) : 0;
        if (!left) o->deleted = true;
        else if (!PaintRewriteFaces(C, P, o, pl, left, st)) return false;
    }
    if (hit == 0) {
        Refuse(C, "paint-remove: line %s%s%d has no entry of %s there", LINE_AT(file, line),
                 op->paint.material ? op->paint.material : "its own material");
        return false;
    }
    SelAdd(P, (unsigned int)id, index);
    PatchWhat(P, "removed %d paint entr%s of %.120s from %d:%d", hit, hit == 1 ? "y" : "ies",
              op->paint.material ? op->paint.material : "own", id, index);
    return true;
}

// EDIT_PAINT_ADD / SET / REMOVE into the patch
static bool PaintOp(Ctx *C, Patch *P, const MS_ObjRef *sel, int selCount, Stmt *st)
{
    const EditOp *op = C->op;
    if (selCount < 1 || (selCount > 1 && op->kind != EDIT_PAINT_SET)) {
        Refuse(C, "paint: select one object (%d selected)", selCount);
        return false;
    }
    PaintEdit pe = { 0 };
    bool ok = PaintScan(P, &pe, st);
    if (!ok) Refuse(C, "out of memory");
    if (ok && op->kind == EDIT_PAINT_ADD) ok = PaintAdd(C, P, &pe, sel[0], st);
    else if (ok && op->kind == EDIT_PAINT_SET) ok = PaintSet(C, P, &pe, sel, selCount, st);
    else if (ok) ok = PaintRemove(C, P, &pe, sel[0], st);
    if (ok && !PaintOutsEmit(P, &pe)) ok = false;
    if (!ok && !C->refused) Refuse(C, "out of memory");
    PaintEditFree(&pe);
    return ok;
}

// The selection grouped by statement, sorted by file and line (each copySel heap: FreeStmtSels),
// and how many models, lights and turned boxes it holds. False: out of memory (nothing to free)
static bool GroupSelection(const MS_ObjRef *sel, int selCount, StmtSel **out, int *outCount, int *models, int *lights,
                           int *turnedBoxes)
{
    StmtSel *ss = NULL;
    int ssCount = 0, ssCap = 0;
    *models = *lights = *turnedBoxes = 0;
    for (int i = 0; i < selCount; i++) {
        int e = MS_ObjectEntity(scene, sel[i]);
        if (e < 0) continue;
        const MS_Source *src = &scene->entitySources[e];
        *turnedBoxes += (sel[i].kind == MS_OBJ_BOX && scene->boxTurned && scene->boxTurned[sel[i].index] >= 0) ||
                        (sel[i].kind == MS_OBJ_BARRIER && scene->barriers[sel[i].index].turned) ||
                        (sel[i].kind == MS_OBJ_SHAPE && scene->shapes[sel[i].index].turned) ||
                        sel[i].kind == MS_OBJ_FOG_BANK || sel[i].kind == MS_OBJ_PROBE;     // (half a turn is not the same patches, nor the same eye)
        *models += sel[i].kind == MS_OBJ_MODEL;
        *lights += sel[i].kind == MS_OBJ_LIGHT;
        StmtSel *S = NULL;
        for (int k = 0; k < ssCount && !S; k++) if (ss[k].prim == src->prim) S = &ss[k];
        if (!S) {
            if (!(S = MS_PUSH(ss, ssCount, ssCap))) goto oom;
            S->prim = src->prim;
            S->line = src->line;
            S->file = src->file;
            int a = e, b = e;
            while (a > 0 && scene->entitySources[a - 1].prim == src->prim) a--;
            while (b + 1 < scene->entityCount && scene->entitySources[b + 1].prim == src->prim) b++;
            S->firstEntity = a;
            S->entityCount = b - a + 1;
            S->copies = scene->entitySources[b].copy + 1;
            if (!(S->copySel = calloc((size_t)S->copies, sizeof(bool)))) goto oom;
        }
        if (!S->copySel[src->copy]) { S->copySel[src->copy] = true; S->selCopies++; }
    }
    if (ssCount > 1) qsort(ss, (size_t)ssCount, sizeof(StmtSel), CompareStmtSel);
    *out = ss;
    *outCount = ssCount;
    return true;
oom:
    for (int k = 0; k < ssCount; k++) free(ss[k].copySel);
    free(ss);
    return false;
}

static void FreeStmtSels(StmtSel *ss, int n)
{
    for (int k = 0; k < n; k++) free(ss[k].copySel);
    free(ss);
}

// --- move-to-file (docs/code/mapedit.md "move-to-file") ---------------------------------------

// A name in a line's text: [s, s + n), n < 0: none
typedef struct { const char *s; int n; } Span;

static bool SpanEq(Span a, Span b)
{
    if (a.n < 0 || b.n < 0) return a.n == b.n;
    return a.n == b.n && memcmp(a.s, b.s, (size_t)a.n) == 0;
}

// A `group` statement's tokens, `[id n] group "name" [macro NAME] [pivot …]` (docs/movable-objects.md 1.3): its id
// (idTok -1: none), the quoted name's token, its pivot (pivotTok -1: none; its form, signs and words)
typedef struct {
    int idTok, id, nameTok;
    int macroTok;           // `macro NAME`, -1: none
    int pivotTok, pivotWords;
    unsigned char form;
    signed char sign[3];
} GLine;

// The tokenized line st as a `group` statement into *g; false when it is none
static bool GroupLineAt(const Stmt *st, GLine *g)
{
    *g = (GLine){ .idTok = -1, .macroTok = -1, .pivotTok = -1 };
    int k = 0;
    if (TokIs(st, 0, "id")) {
        if (!TokInt(st, 1, &g->id)) return false;
        g->idTok = 0;
        k = 2;
    }
    if (!TokIs(st, k, "group") || k + 1 >= st->n || !st->tok[k + 1].quoted) return false;
    g->nameTok = k + 1;
    // (the keys, in either order)
    for (k += 2; k < st->n; ) {
        if (g->macroTok < 0 && TokIs(st, k, "macro") && k + 1 < st->n) {
            g->macroTok = k;
            k += 2;
        } else if (g->pivotTok < 0 && TokIs(st, k, "pivot") && PivotWordsAt(st, k, &g->pivotWords, &g->form, g->sign)) {
            g->pivotTok = k;
            k += 1 + g->pivotWords;
        } else return false;
    }
    return true;
}

// Line l (0-based) of F as a `group` statement (tokenized into st): true with *g filled
static bool GroupLineOf(const PFile *F, int l, Stmt *st, GLine *g)
{
    const char *s = F->text + F->lines[l].start;
    int len = F->lines[l].contentEnd - F->lines[l].start, i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (len - i < 5 || (memcmp(s + i, "group", 5) != 0 && memcmp(s + i, "id", 2) != 0)) return false;
    st->text = s;
    st->len = len;
    return Tokenize(st) && GroupLineAt(st, g);
}

// Line l (0-based) of F as a scope statement: 1 `[id n] group "name" [pivot …]`, 2 `use "name"` (`use
// "default"`: the name none), 0 anything else; *name the quoted name
static int ScopeLine(const PFile *F, int l, Stmt *st, Span *name)
{
    const char *s = F->text + F->lines[l].start;
    int len = F->lines[l].contentEnd - F->lines[l].start, i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (len - i < 4 || (memcmp(s + i, "group", 5) != 0 && memcmp(s + i, "use", 3) != 0 && memcmp(s + i, "id", 2) != 0)) return 0;
    st->text = s;
    st->len = len;
    if (!Tokenize(st)) return 0;
    GLine g;
    if (GroupLineAt(st, &g)) {
        *name = (Span){ s + st->tok[g.nameTok].s + 1, st->tok[g.nameTok].e - st->tok[g.nameTok].s - 2 };
        return 1;
    }
    if (st->n != 2 || !st->tok[1].quoted || !TokIs(st, 0, "use")) return 0;
    *name = (Span){ s + st->tok[1].s + 1, st->tok[1].e - st->tok[1].s - 2 };
    if (name->n == 7 && memcmp(name->s, "default", 7) == 0) name->n = -1;
    return 2;
}

// Line l (0-based) of F: only blanks (or nothing)
static bool BlankLine(const PFile *F, int l)
{
    for (int i = F->lines[l].start; i < F->lines[l].contentEnd; i++)
        if (F->text[i] != ' ' && F->text[i] != '\t') return false;
    return true;
}

// Line l (0-based) of F is a comment line (its first non-blank character is '#')
static bool CommentLine(const PFile *F, int l)
{
    int i = F->lines[l].start;
    while (i < F->lines[l].contentEnd && (F->text[i] == ' ' || F->text[i] == '\t')) i++;
    return i < F->lines[l].contentEnd && F->text[i] == '#';
}

// The first line of the comment block directly above line l of F (the full-line comments up to the
// nearest line that is none: blank, a statement, the format line); l when there is none
static int CommentsAbove(const PFile *F, int l)
{
    int k = l;
    while (k > 0 && CommentLine(F, k - 1)) k--;
    return k;
}

// n bytes of p into b at byte offset at
static void SbInsert(StrBuf *b, int at, const char *p, int n)
{
    if (b->oom || n <= 0) return;
    if (!MS_RESERVE(b->s, b->cap, b->len + n + 1)) { b->oom = true; return; }
    memmove(b->s + at + n, b->s + at, (size_t)(b->len - at));
    memcpy(b->s + at, p, (size_t)n);
    b->len += n;
    b->s[b->len] = '\0';
}

// The line break F uses ("\r\n" or "\n": its first line's)
static const char *LineBreak(const PFile *F)
{
    for (int l = 0; l < F->lineCount; l++)
        if (F->lines[l].end > F->lines[l].contentEnd) return F->lines[l].end - F->lines[l].contentEnd == 2 ? "\r\n" : "\n";
    return "\n";
}

// A map-text path as an import names it ('/'-separated, empty and "." components dropped; heap), NULL
// when it can't be one: empty, absolute, a drive letter, '\\' or '"', a ".." component, not "<name>.map"
static char *TargetPath(const char *s)
{
    if (!s || !s[0] || s[0] == '/' || s[1] == ':' || strchr(s, '\\') || strchr(s, '"')) return NULL;
    char *out = malloc(strlen(s) + 1);
    if (!out) return NULL;
    size_t n = 0;
    for (const char *part = s; ; ) {
        size_t len = strcspn(part, "/");
        if (len == 2 && part[0] == '.' && part[1] == '.') { free(out); return NULL; }
        if (len > 0 && !(len == 1 && part[0] == '.')) {
            if (n > 0) out[n++] = '/';
            memcpy(out + n, part, len);
            n += len;
        }
        if (part[len] == '\0') break;
        part += len + 1;
    }
    out[n] = '\0';
    if (n < 5 || strcmp(out + n - 4, ".map") != 0 || out[n - 5] == '/') { free(out); return NULL; }
    return out;
}

// The comment and blank lines that move with the lines of F's `group` lines that go (movedIn > 0,
// otherIn 0; a block: the `group` line up to the next `group` statement or the end of the file), per line
// of F (heap, F->lineCount + 1 entries), -1 for none:
//   carryTo: inside such a block, the moved line it goes in front of: a comment or blank line goes with
//     the next line of its block that is no comment, blank line or `use` line, when that line moves. So
//     the comment and blank lines at the block's end (the next group's header) and those before a
//     statement that stays (a `note`, a `material`, a `paint` line) stay;
//     With `split` (move-to-file ... with-comments) the same holds inside a block that only partly moves,
//     so the headings of a group split over files go with their lines;
//   runTo: the blank lines between two such blocks (a run moved in one call: after a line that goes of
//     the first block, before the second's `group` line or the comments directly above it), the second
//     block's `group` line: they go in front of that block in the target, so the source keeps no run of
//     blank lines where the run was.
// False: out of memory
static bool CarriedLines(const PFile *F, Stmt *st, const bool *moved, const int *movedIn, const int *otherIn,
                         bool split, int **carryOut, int **runOut)
{
    int *carryTo = malloc(sizeof(int) * (size_t)(F->lineCount + 1));
    int *runTo = malloc(sizeof(int) * (size_t)(F->lineCount + 1));
    unsigned char *kind = malloc((size_t)F->lineCount + 1);     // (ScopeLine's kind of each line)
    int *groupAt = malloc(sizeof(int) * (size_t)(F->lineCount + 1));   // (the `group` line in effect, -1 none)
    if (!carryTo || !runTo || !kind || !groupAt) { free(carryTo); free(runTo); free(kind); free(groupAt); return false; }
    Span name;
    for (int l = 0, cur = -1; l < F->lineCount; l++) {
        carryTo[l] = runTo[l] = -1;
        kind[l] = (unsigned char)ScopeLine(F, l, st, &name);
        if (kind[l] == 1) cur = l;
        groupAt[l] = cur;
    }
#define GONE(l) (movedIn[l] > 0 && otherIn[l] == 0)
    for (int gl = 0; gl < F->lineCount; gl++) {
        if (kind[gl] != 1 || !(GONE(gl) || (split && movedIn[gl] > 0))) continue;
        int end = gl + 1;
        while (end < F->lineCount && kind[end] != 1) end++;
        int next = -1;      // (the next line of the block that is none of those, -1 for none)
        for (int k = end - 1; k > gl; k--) {
            if (CommentLine(F, k) || BlankLine(F, k)) { if (next >= 0 && moved[next]) carryTo[k] = next; }
            else if (kind[k] != 2) next = k;
        }
        // A run: the blank lines above this block's header after a line that goes of a block that goes
        if (!GONE(gl)) { gl = end - 1; continue; }
        int h = CommentsAbove(F, gl), p = h - 1;
        while (p >= 0 && BlankLine(F, p)) p--;
        if (p >= 0 && p < h - 1 && groupAt[p] >= 0 && GONE(groupAt[p]) &&
            (moved[p] || (kind[p] != 0 && GONE(p))))
            for (int k = p + 1; k < h; k++) runTo[k] = gl;
        gl = end - 1;
    }
#undef GONE
    free(kind);
    free(groupAt);
    *carryOut = carryTo;
    *runOut = runTo;
    return true;
}

// The offset in s[0, len) of the line's comment ('#' outside "quotes", as Tokenize reads it), -1 for none
static int CommentAt(const char *s, int len)
{
    for (int p = 0; p < len; p++) {
        if (s[p] == '#') return p;
        if (s[p] == '"') {
            const char *close = memchr(s + p + 1, '"', (size_t)(len - p - 1));
            if (!close) return -1;
            p = (int)(close - s);
        }
    }
    return -1;
}

// The comments in text[0, len) (one per line at most)
static int CountComments(const char *text, int len)
{
    int n = 0;
    for (int a = 0; a < len; ) {
        const char *nl = memchr(text + a, '\n', (size_t)(len - a));
        int e = nl ? (int)(nl - text) : len;
        n += CommentAt(text + a, e - a) >= 0;
        a = e + 1;
    }
    return n;
}

// Line l of F's comment with the blanks before it ([*from, contentEnd)); false for none
static bool TrailingComment(const PFile *F, int l, int *from)
{
    const char *s = F->text + F->lines[l].start;
    int c = CommentAt(s, F->lines[l].contentEnd - F->lines[l].start);
    if (c < 0) return false;
    while (c > 0 && (s[c - 1] == ' ' || s[c - 1] == '\t')) c--;
    *from = F->lines[l].start + c;
    return true;
}

// EDIT_MOVE_TO_FILE on whole statements (ss: every copy selected; a split copy is a line of its own by
// now, MoveStep): their lines move, in their order, to C->op->filePath. A new file gets the format
// line and the lines, and an `import` line takes the place of the first moved line; an existing part
// gets them at its end. Before each moved line the target gets the `group` / `use` that line had where
// the target's own differ there. A `group` / `use` line of the source whose scope (to the next line of
// its kind) held moved objects and holds no other object any more goes too; so does the comment block
// directly above a `group` line that goes, in front of the `group` statement its lines end up under in
// the target (the one written for them, or the target's own), and inside that group's block (to the
// next `group` statement) every comment and blank line that comes before a moved line (CarriedLines).
// Everything else stays.
static bool MoveToFile(Ctx *C, Patch *P, const StmtSel *ss, int ssCount, Stmt *st)
{
    const EditOp *op = C->op;
    char *target = TargetPath(op->filePath);
    if (!target) {
        Refuse(C, "move-to-file: \"%s\" can't be a part of this map (a path relative to the package folder, "
                  "ending in .map, without \"..\")", op->filePath ? op->filePath : "");
        return false;
    }
    bool ok = false;
    bool *moved = NULL, *cmtGone = NULL;
    int *movedIn = NULL, *otherIn = NULL, *carryTo = NULL, *runTo = NULL;
    StrBuf body = { 0 }, preT = { 0 };     // (preT: comments in front of the target's own `group` line tgLine)
    int src = ss[0].file, tf = MS_MapFileFind(scene, target);
    const char *mainPath = MS_MapFileAt(scene, 0)->path;
    for (int k = 1; k < ssCount; k++)
        if (ss[k].file != src) {
            Refuse(C, "move-to-file: the selection holds lines of %s and of %s: move the lines of one file at a time",
                   src > 0 ? MapEditFilePath(src) : mainPath, ss[k].file > 0 ? MapEditFilePath(ss[k].file) : mainPath);
            goto done;
        }
    for (int k = 0; k < ssCount; k++)
        if (ss[k].selCopies < ss[k].copies) { Refuse(C, "move-to-file: a repeat copy was not split out"); goto done; }
    if (tf == 0 || strcmp(target, mainPath) == 0) {
        Refuse(C, "move-to-file: %s is the main map file (lines move into parts; move them back by hand)", target);
        goto done;
    }
    if (tf == src) { Refuse(C, "move-to-file: the lines are in %s already", target); goto done; }
    if (tf < 0) {
        char full[MS_PATH_MAX + MS_PATH_MAX];
        snprintf(full, sizeof(full), "%s%s", scene->root, target);
        if (FileExists(full) || DirectoryExists(full)) {
            Refuse(C, "move-to-file: %s exists but this map doesn't import it (name a new file or a part of this map)", target);
            goto done;
        }
    }
    PFile *F = PatchFile(P, src), *T = tf >= 0 ? PatchFile(P, tf) : NULL;
    if (!F || (tf >= 0 && !T)) { Refuse(C, "move-to-file: the map's files don't match the loaded map"); goto done; }
    if (T && T->lineCount == 0) { Refuse(C, "move-to-file: %s is empty (a part starts with its format line)", target); goto done; }
    moved = calloc((size_t)F->lineCount + 1, sizeof(bool));
    movedIn = calloc((size_t)F->lineCount + 1, sizeof(int));
    otherIn = calloc((size_t)F->lineCount + 1, sizeof(int));
    cmtGone = calloc((size_t)F->lineCount + 1, sizeof(bool));
    if (!moved || !movedIn || !otherIn || !cmtGone) { Refuse(C, "out of memory"); goto done; }
    for (int k = 0; k < ssCount; k++) {
        if (ss[k].line < 1 || ss[k].line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(src, ss[k].line)); goto done; }
        moved[ss[k].line - 1] = true;
    }

    // The target's scope where the lines go: a new file starts with no group and "default", an existing
    // part has what its own lines leave at its end (an import in it gives its scope back after it)
    // (where the `group` statement of that scope is: tgLine its line in T, or tgPos its offset in body)
    Span tg = { NULL, -1 }, tu = { NULL, -1 }, g = { NULL, -1 }, u = { NULL, -1 }, name;
    int tgLine = -1, tgPos = -1;
    for (int l = 0; T && l < T->lineCount; l++) {
        int kind = ScopeLine(T, l, st, &name);
        if (kind == 1) { tg = name; tgLine = l; }
        else if (kind == 2) tu = name;
    }
    // Per scope line of the source: the moved and the other objects in its scope (the object lines
    // from the scene)
    int curGroup = -1, curUse = -1, firstMoved = -1, movedLines = 0, objects = 0;
    {
        bool *objLine = calloc((size_t)F->lineCount + 1, sizeof(bool));
        if (!objLine) { Refuse(C, "out of memory"); goto done; }
        for (int e = 0; e < scene->entityCount; e++) {
            const MS_Source *s = &scene->entitySources[e];
            if (s->file == src && s->line >= 1 && s->line <= F->lineCount) objLine[s->line - 1] = true;
        }
        for (int l = 0; l < F->lineCount; l++) {
            int kind = ScopeLine(F, l, st, &name);
            if (kind == 1) curGroup = l;
            else if (kind == 2) curUse = l;
            if (!objLine[l]) continue;
            int *counter = moved[l] ? movedIn : otherIn;
            if (curGroup >= 0) counter[curGroup]++;
            if (curUse >= 0) counter[curUse]++;
        }
        free(objLine);
    }
    if (!CarriedLines(F, st, moved, movedIn, otherIn, op->withComments, &carryTo, &runTo)) { Refuse(C, "out of memory"); goto done; }
    // The source in order: the scope at each moved line, written before it where the target's differs. A
    // `group` statement that goes (no other object in its scope) and writes an id or a pivot is written
    // whole, so the group keeps them (docs/movable-objects.md 1.3). The comment block directly above a
    // `group` line that goes goes with it, in front of the `group` statement its lines come under
    curGroup = curUse = -1;
    int keysWritten = -1;       // (the statement written whole last)
    int cmtDone = -1;           // (the `group` line whose comments were taken last)
    int groupTail = -1, useTail = -1;   // (the scope lines whose end-of-line comment was placed last)
    int movedComments = 0, movedBlanks = 0;
    for (int l = 0; l < F->lineCount; l++) {
        int kind = ScopeLine(F, l, st, &name);
        if (kind == 1) { g = name; curGroup = l; }
        else if (kind == 2) { u = name; curUse = l; }
        if (!moved[l]) continue;
        if (firstMoved < 0) firstMoved = l;
        movedLines++;
        GLine gl;
        bool groupGone = curGroup >= 0 && movedIn[curGroup] > 0 && otherIn[curGroup] == 0;
        bool keys = groupGone && curGroup != keysWritten &&
                    GroupLineOf(F, curGroup, st, &gl) && (gl.idTok >= 0 || gl.pivotTok >= 0 || gl.macroTok >= 0);
        bool writeGroup = !SpanEq(g, tg) || keys;
        if (writeGroup && g.n < 0) {
            Refuse(C, "move-to-file: line %s%s%d is in no group, but the end of %s is in group \"%.*s\" (a line can't "
                      "leave a group there)", LINE_AT(src, l + 1), target, tg.n, tg.s);
            goto done;
        }
        // The comments above a `group` line that goes: in front of the statement written now, else in front
        // of the target's statement of this scope (written earlier in body, or the target's own line)
        if (groupGone && curGroup != cmtDone) {
            cmtDone = curGroup;
            // (first the blank lines before it when it follows another block that goes: a run)
            for (int k = 0; k < curGroup; k++) {
                if (runTo[k] != curGroup) continue;
                SbAdd(&body, F->text + F->lines[k].start, F->lines[k].contentEnd - F->lines[k].start);
                SbStr(&body, "\n");
                movedBlanks++;
            }
            StrBuf cm = { 0 };
            for (int k = CommentsAbove(F, curGroup); k < curGroup; k++) {
                SbAdd(&cm, F->text + F->lines[k].start, F->lines[k].contentEnd - F->lines[k].start);
                SbStr(&cm, "\n");
                cmtGone[k] = true;
                movedComments++;
            }
            if (cm.oom) { free(cm.s); Refuse(C, "out of memory"); goto done; }
            if (cm.len > 0) {
                if (writeGroup || (tgPos < 0 && tgLine < 0)) SbAdd(&body, cm.s, cm.len);
                else if (tgPos >= 0) { SbInsert(&body, tgPos, cm.s, cm.len); tgPos += cm.len; }
                else SbAdd(&preT, cm.s, cm.len);
            }
            free(cm.s);
        }
        if (writeGroup) {
            tgPos = body.len;
            tgLine = -1;
            if (keys) {
                SbAdd(&body, F->text + F->lines[curGroup].start, F->lines[curGroup].contentEnd - F->lines[curGroup].start);
                SbStr(&body, "\n");
                keysWritten = curGroup;
            } else {
                SbStr(&body, "group \"");
                SbAdd(&body, g.s, g.n);
                SbStr(&body, "\"");
                // (the end-of-line comment of the source's `group` line, when that line goes)
                int c;
                if (groupGone && groupTail != curGroup && TrailingComment(F, curGroup, &c))
                    SbAdd(&body, F->text + c, F->lines[curGroup].contentEnd - c);
                SbStr(&body, "\n");
            }
            if (groupGone) groupTail = curGroup;
            tg = g;
        }
        // The comment and blank lines of the block that come before this line (after the `group`
        // statement, before the `use` line written for it)
        int from = l;
        while (from - 1 > curGroup && (CommentLine(F, from - 1) || BlankLine(F, from - 1) ||
                                        ScopeLine(F, from - 1, st, &name) == 2)) from--;
        for (int k = from; k < l; k++) {
            if (carryTo[k] != l) continue;
            SbAdd(&body, F->text + F->lines[k].start, F->lines[k].contentEnd - F->lines[k].start);
            SbStr(&body, "\n");
            if (CommentLine(F, k)) movedComments++;
            else movedBlanks++;
        }
        bool useGone = curUse >= 0 && movedIn[curUse] > 0 && otherIn[curUse] == 0;
        int c;
        if (!SpanEq(u, tu)) {
            SbStr(&body, "use \"");
            if (u.n < 0) SbStr(&body, "default");
            else SbAdd(&body, u.s, u.n);
            SbStr(&body, "\"");
            // (the end-of-line comment of the source's `use` line, when that line goes)
            if (useGone && useTail != curUse && TrailingComment(F, curUse, &c))
                SbAdd(&body, F->text + c, F->lines[curUse].contentEnd - c);
            SbStr(&body, "\n");
            tu = u;
            if (useGone) useTail = curUse;
        }
        // The end-of-line comment of a scope line that goes where no line was written for it here: a
        // comment line in front of the first line it scoped
        for (int k = 0; k < 2; k++) {
            int sl = k == 0 ? curGroup : curUse;
            int *done = k == 0 ? &groupTail : &useTail;
            bool gone = k == 0 ? groupGone : useGone;
            if (!gone || *done == sl) continue;
            *done = sl;
            if (!TrailingComment(F, sl, &c)) continue;
            while (F->text[c] != '#') c++;
            SbAdd(&body, F->text + c, F->lines[sl].contentEnd - c);
            SbStr(&body, "\n");
        }
        SbAdd(&body, F->text + F->lines[l].start, F->lines[l].contentEnd - F->lines[l].start);
        SbStr(&body, "\n");
    }
    for (int k = 0; k < ssCount; k++) objects += ss[k].entityCount;
    if (body.oom || preT.oom) { Refuse(C, "out of memory"); goto done; }
    if (body.len > 0) body.s[--body.len] = '\0';        // (the last line's break: the hunks add it)

    // The source: the import (a new file) where the first moved line stood, the moved lines and the
    // scope lines left without objects gone. No comment may be lost or doubled on the way: the comments of
    // the lines that leave the source are the comments of the lines the target gets
    int removedScope = 0, removedComments = 0;
    for (int l = 0; l < F->lineCount; l++) {
        bool scopeGone = movedIn[l] > 0 && otherIn[l] == 0 && ScopeLine(F, l, st, &name) != 0;
        if (!moved[l] && !scopeGone && !cmtGone[l] && carryTo[l] < 0 && runTo[l] < 0) continue;
        removedComments += CommentAt(F->text + F->lines[l].start, F->lines[l].contentEnd - F->lines[l].start) >= 0;
        LineOut *o = OutFor(F, l + 1);
        if (!o) { Refuse(C, "out of memory"); goto done; }
        if (l == firstMoved && tf < 0) SbFmt(&o->text, "import \"%s\"", target);
        else o->deleted = true;
        if (o->text.oom) { Refuse(C, "out of memory"); goto done; }
        removedScope += scopeGone;
    }
    int addedComments = CountComments(body.s, body.len) + CountComments(preT.s, preT.len);
    if (addedComments != removedComments) {
        Refuse(C, "move-to-file refused: the lines that leave %s hold %d comment%s, the lines %s would get %d "
                  "(a comment would be lost or doubled)", src > 0 ? MapEditFilePath(src) : mainPath, removedComments,
               removedComments == 1 ? "" : "s", target, addedComments);
        goto done;
    }
    // The target: a new file, or the lines after the last line of the part (and the comments in front of
    // its last `group` line)
    if (T && preT.len > 0 && tgLine < T->lineCount - 1) {
        LineOut *o = OutFor(T, tgLine + 1);
        if (!o) { Refuse(C, "out of memory"); goto done; }
        const LineSpan *ls = &T->lines[tgLine];
        SbAdd(&o->text, preT.s, preT.len);
        SbAdd(&o->text, T->text + ls->start, ls->contentEnd - ls->start);
        if (o->text.oom) { Refuse(C, "out of memory"); goto done; }
    }
    if (T) {
        LineOut *o = OutFor(T, T->lineCount);
        if (!o) { Refuse(C, "out of memory"); goto done; }
        const LineSpan *ls = &T->lines[T->lineCount - 1];
        if (preT.len > 0 && tgLine == T->lineCount - 1) SbAdd(&o->text, preT.s, preT.len);
        SbAdd(&o->text, T->text + ls->start, ls->contentEnd - ls->start);
        SbStr(&o->text, "\n");
        SbAdd(&o->text, body.s, body.len);
        if (o->text.oom) { Refuse(C, "out of memory"); goto done; }
    } else {
        PFile *N = MS_PUSH(P->files, P->fileCount, P->fileCap);
        if (!N) { Refuse(C, "out of memory"); goto done; }
        F = PatchFile(P, src);      // (the push may have moved the array)
        const char *brk = LineBreak(F);
        *N = (PFile){ .path = target, .scene = -1, .text = "", .create = true };
        target = NULL;              // (the patch's now: FreePatch frees a created file's path)
        SbFmt(&N->createText, "monolith %d%s", scene->formatVersion, brk);
        for (int i = 0; i <= body.len; i++) {
            if (i == body.len || body.s[i] == '\n') { SbStr(&N->createText, brk); continue; }
            SbAdd(&N->createText, body.s + i, 1);
        }
        if (N->createText.oom) { Refuse(C, "out of memory"); goto done; }
    }

    // The selection stays the same objects (their lines' text, and so their keys, are unchanged)
    for (int k = 0; k < ssCount; k++)
        for (int i = 0; i < ss[k].entityCount; i++) {
            MS_EntityId *e = MS_PUSH(P->sel, P->selCount, P->selCap);
            if (e) *e = scene->entityIds[ss[k].firstEntity + i];
        }
    const char *dest = tf >= 0 ? MapEditFilePath(tf) : P->files[P->fileCount - 1].path;
    PatchWhat(P, "moved %d line%s (%d object%s) from %s to %s%s%s%s", movedLines, movedLines == 1 ? "" : "s", objects,
              objects == 1 ? "" : "s", src > 0 ? MapEditFilePath(src) : mainPath, dest, tf < 0 ? " (a new part)" : "",
              removedScope ? TextFormat(", %d group / use line%s left without objects removed", removedScope,
                                        removedScope == 1 ? "" : "s") : "",
              movedComments || movedBlanks
                  ? TextFormat(", %d comment line%s and %d blank line%s moved with their group", movedComments,
                               movedComments == 1 ? "" : "s", movedBlanks, movedBlanks == 1 ? "" : "s") : "");
    ok = true;
done:
    free(target);
    free(moved);
    free(movedIn);
    free(otherIn);
    free(cmtGone);
    free(carryTo);
    free(runTo);
    free(body.s);
    free(preT.s);
    return ok;
}

// Fills the files' outs (one per changed line) and P->sel for op on sel[]. False with the refusal in MS_LastError().
// --- barrier-add (EDIT_BARRIER_ADD) -------------------------------------------------------------

// The line of comment `block` ("# barriers") of F (0-based), -1 when it has none
static int CommentBlockLine(const PFile *F, const char *block)
{
    int n = (int)strlen(block);
    for (int l = 0; l < F->lineCount; l++) {
        const LineSpan *ls = &F->lines[l];
        const char *s = F->text + ls->start, *e = F->text + ls->contentEnd;
        while (s < e && (*s == ' ' || *s == '\t')) s++;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
        if (e - s == n && memcmp(s, block, (size_t)n) == 0) return l;
    }
    return -1;
}

// Adds the new object line `text` (its id: `id`, selected): after the anchor's line (its file, its group),
// else at the end of the main file's block under comment `block` (the lines after it up to the first
// empty one), else at the end of the main file under a new `block` comment with `group "<group>"`. For
// kinds without a material: no `use` wrap. `what`: the words for the note.
static bool BlockLineAdd(Ctx *C, Patch *P, const char *text, int id, const char *block, const char *group, const char *what)
{
    const EditOp *op = C->op;
    const MS_Ref *r = op->anchor.kind != MS_OBJ_NONE ? MS_ObjectRef(scene, op->anchor) : NULL;
    if (op->anchor.kind != MS_OBJ_NONE && !r) return Refuse(C, "the object to put it after is gone");
    int file = r ? r->file : 0;
    PFile *F = PatchFile(P, file);
    if (!F || F->lineCount < 1) return Refuse(C, "the map file is empty");
    int after;          // 1-based line the new one follows
    bool newBlock = false;
    if (r) {
        if (r->line < 1 || r->line > F->lineCount) return Refuse(C, "line %s%s%d is not in the file", LINE_AT(r->file, r->line));
        after = r->line;
    } else {
        int b = CommentBlockLine(F, block);
        if (b >= 0) {
            after = b + 1;
            while (after < F->lineCount && F->lines[after].contentEnd > F->lines[after].start) after++;
        } else {
            after = F->lineCount;
            while (after > 1 && F->lines[after - 1].contentEnd == F->lines[after - 1].start) after--;   // (trailing empty lines)
            newBlock = true;
        }
    }
    const LineSpan *ls = &F->lines[after - 1];
    LineOut *o = OutFor(F, after);
    if (!o) return Refuse(C, "out of memory");
    SbAdd(&o->text, F->text + ls->start, ls->contentEnd - ls->start);
    if (newBlock) SbFmt(&o->text, "\n\n%s\ngroup \"%s\"", block, group);
    SbStr(&o->text, "\n");
    SbStr(&o->text, text);
    if (o->text.oom) return Refuse(C, "out of memory");
    SelAdd(P, (unsigned int)id, 0);
    if (r) PatchWhat(P, "added %s after line %s%s%d", what, LINE_AT(file, after));
    else PatchWhat(P, "added %s (main file, %s)", what, block);
    return true;
}

// A new `id N barrier ...` line (BlockLineAdd)
static bool BarrierAdd(Ctx *C, Patch *P)
{
    const EditOp *op = C->op;
    char v[9][NUMBER_MAX];
    for (int i = 0; i < 6; i++) {
        if (!isfinite(op->corners[i]) || fabs(op->corners[i]) > 1e6) return Refuse(C, "barrier corner out of range");
        FormatNum(op->corners[i], 4, v[i], sizeof(v[i]));
    }
    for (int a = 0; a < 3; a++)
        if (op->corners[a] == op->corners[a + 3]) return Refuse(C, "a barrier needs a size on every axis");
    for (int i = 0; op->hasRot && i < 3; i++) {
        if (!isfinite(op->ypr[i])) return Refuse(C, "barrier rotation out of range");
        FormatNum(op->ypr[i], 4, v[6 + i], sizeof(v[6 + i]));
    }
    bool rot = op->hasRot && (op->ypr[0] != 0.0 || op->ypr[1] != 0.0 || op->ypr[2] != 0.0);
    int id = NextId(C);

    char text[10 * NUMBER_MAX + 32], what[6 * NUMBER_MAX + 32];
    int n = snprintf(text, sizeof(text), "id %d barrier %s %s %s %s %s %s", id, v[0], v[1], v[2], v[3], v[4], v[5]);
    if (rot) snprintf(text + n, sizeof(text) - (size_t)n, " rot %s %s %s", v[6], v[7], v[8]);
    snprintf(what, sizeof(what), "a barrier %s %s %s .. %s %s %s", v[0], v[1], v[2], v[3], v[4], v[5]);
    return BlockLineAdd(C, P, text, id, "# barriers", "barriers", what);
}

// --- fogbank-add, fogbank-set, probe-add, probe-set (EDIT_FOG_BANK_*, EDIT_PROBE_*; docs/fog-banks.md,
// docs/reflection-probes.md) ---

// A new `id N fogbank x y z sx sy sz <keys>` line (BlockLineAdd). The keys are the parser's to check: the
// edited text is loaded before it counts
static bool FogBankAdd(Ctx *C, Patch *P)
{
    const EditOp *op = C->op;
    bool probe = op->kind == EDIT_PROBE_ADD;
    char v[6][NUMBER_MAX];
    for (int i = 0; i < 6; i++) {
        double x = i < 3 ? op->pos[i] : op->size[i - 3];
        if (!isfinite(x) || fabs(x) > 1e6) return Refuse(C, probe ? "probe place or size out of range" : "fogbank place or size out of range");
        FormatNum(x, 4, v[i], sizeof(v[i]));
    }
    int id = NextId(C);
    StrBuf b = { 0 };
    bool keys = op->matKeys && op->matKeys[0];
    SbFmt(&b, "id %d %s %s %s %s %s %s %s%s%s", id, probe ? "probe" : "fogbank", v[0], v[1], v[2], v[3], v[4], v[5], keys ? " " : "", keys ? op->matKeys : "");
    char what[6 * NUMBER_MAX + 32];
    snprintf(what, sizeof(what), "%s %s %s %s, %s x %s x %s m", probe ? "a probe" : "a fog bank", v[0], v[1], v[2], v[3], v[4], v[5]);
    bool ok = !b.oom ? BlockLineAdd(C, P, b.s, id, probe ? "# reflection probes" : "# fog banks", probe ? "reflection probes" : "fog banks", what) : Refuse(C, "out of memory");
    free(b.s);
    return ok;
}

// The selected fogbank or probe lines' own keys (not their variants'): each key of op->matKeys replaces the line's,
// or is written after its last key; "-key" removes it
static bool FogBankSet(Ctx *C, Patch *P, const StmtSel *ss, int ssCount, Stmt *st)
{
    const EditOp *op = C->op;
    Stmt ks = { .text = op->matKeys ? op->matKeys : "", .len = op->matKeys ? (int)strlen(op->matKeys) : 0 };
    bool ok = false, probe = op->kind == EDIT_PROBE_SET;
    const char *name = probe ? "probe" : "fogbank";
    int changed = 0;
    if (!Tokenize(&ks) || ks.n == 0) {
        Refuse(C, probe ? "probe-set needs keys: eye 0 1.7 0 fade 1 (\"-key\" removes one)"
                        : "fogbank-set needs keys: density 0.12 soft 0.6 (\"-key\" removes one)");
        goto done;
    }
    for (int a = 0; a < ks.n; a += 1 + VarKeyValues(&ks, a, ks.n))
        for (int b = a + 1 + VarKeyValues(&ks, a, ks.n); b < ks.n; b += 1 + VarKeyValues(&ks, b, ks.n)) {
            // ("soft 0.1 -soft": which one counts?)
            int ma = ks.text[ks.tok[a].s] == '-', mb = ks.text[ks.tok[b].s] == '-';
            int la = ks.tok[a].e - ks.tok[a].s - ma, lb = ks.tok[b].e - ks.tok[b].s - mb;
            if (la != lb || memcmp(ks.text + ks.tok[a].s + ma, ks.text + ks.tok[b].s + mb, (size_t)la) != 0) continue;
            Refuse(C, "%s-set: %.*s given twice", name, la, ks.text + ks.tok[a].s + ma);
            goto done;
        }
    for (int k = 0; k < ssCount; k++) {
        const StmtSel *S = &ss[k];
        PFile *F = PatchFile(P, S->file);
        if (!F || S->line < 1 || S->line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(S->file, S->line)); goto done; }
        const LineSpan *ls = &F->lines[S->line - 1];
        const char *bad;
        if (!Analyze(st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) { Refuse(C, "line %s%s%d: %s", LINE_AT(S->file, S->line), bad); goto done; }
        if (st->kind != (probe ? ST_PROBE : ST_FOG_BANK)) { Refuse(C, "line %s%s%d is no %s line", LINE_AT(S->file, S->line), name); goto done; }
        Rewrite *w = &C->rw;
        RwReset(w);
        for (int kk = 0; kk < ks.n; kk += 1 + VarKeyValues(&ks, kk, ks.n)) {
            bool remove = ks.text[ks.tok[kk].s] == '-';
            int at = st->kw + 7, ke = kk + 1 + VarKeyValues(&ks, kk, ks.n);
            while (at < st->n && !KeyNameIs(st, at, &ks, kk)) at++;
            int len = ks.tok[ke - 1].e - ks.tok[kk].s;
            if (at < st->n) {
                int e = at + 1 + VarKeyValues(st, at, st->n);
                if (remove) RwDropTokensBefore(w, st, at, e);
                else RwSet(w, st->tok[at].s, st->tok[e - 1].e, ks.text + ks.tok[kk].s, len);
            } else if (!remove) {
                StrBuf b = { 0 };
                SbStr(&b, " ");
                SbAdd(&b, ks.text + ks.tok[kk].s, len);
                if (b.oom) { free(b.s); Refuse(C, "out of memory"); goto done; }
                RwSet(w, st->lastEnd, st->lastEnd, b.s, b.len);
                free(b.s);
            }
        }
        if (w->n == 0) { KeepSelection(P, S); continue; }
        int id = st->idTok >= 0 ? st->id : NextId(C);
        if (st->idTok < 0) RwId(w, st, id);
        for (int i = 0; i < S->entityCount; i++)
            if (S->copySel[scene->entitySources[S->firstEntity + i].copy]) SelAdd(P, (unsigned int)id, i);
        LineOut *o = OutFor(F, S->line);
        if (o) RwBuild(w, st, &o->text);
        if (!o || w->oom || o->text.oom) { Refuse(C, "out of memory"); goto done; }
        changed++;
    }
    if (changed == 0) { Refuse(C, "%s-set: no selected line has such a key", name); goto done; }
    PatchWhat(P, "%d %s line%s: %.150s", changed, name, changed == 1 ? "" : "s", ks.text);
    ok = true;
done:
    StmtFree(&ks);
    return ok;
}

// --- shape-add (EDIT_SHAPE_ADD) ---------------------------------------------------------------

// A new `id N shape <kind> cx y0 cz sx sy sz` line: after the anchor's line (its file, its group), or
// with no anchor at the end of the main file. Where a `use` other than "default" is active, the line
// goes between `use "default"` and `use "<active>"`, as EDIT_ADD writes a model: a new shape is plain
// grey until it gets a material.
static double Written4(double v) { return round(v * 1e4) / 1e4; }     // (a number as FormatNum(v, 4) writes it)

static bool ShapeAdd(Ctx *C, Patch *P)
{
    const EditOp *op = C->op;
    const char *kind = MS_ShapeKindName((MS_ShapeKind)op->shapeKind);
    if (!kind) return Refuse(C, "unknown shape kind");
    char v[6][NUMBER_MAX];
    for (int i = 0; i < 6; i++) {
        double x = i < 3 ? op->pos[i] : op->size[i - 3];
        if (!isfinite(x) || fabs(x) > 1e6) return Refuse(C, "shape position or size out of range");
        FormatNum(x, 4, v[i], sizeof(v[i]));
    }
    bool plane = op->shapeKind == MS_SHAPE_PLANE;
    if (Written4(op->size[0]) <= 0.0 || Written4(op->size[2]) <= 0.0) return Refuse(C, "a shape needs sizes sx and sz > 0");
    if (plane ? op->size[1] != 0.0 : Written4(op->size[1]) <= 0.0)
        return Refuse(C, plane ? "a plane has no height: sy 0" : "a shape needs a height sy > 0 (only a plane has none)");
    int id = NextId(C);

    const MS_Ref *r = op->anchor.kind != MS_OBJ_NONE ? MS_ObjectRef(scene, op->anchor) : NULL;
    if (op->anchor.kind != MS_OBJ_NONE && !r) return Refuse(C, "the object to put it after is gone");
    int file = r ? r->file : 0;
    PFile *F = PatchFile(P, file);
    if (!F || F->lineCount < 1) return Refuse(C, "the map file is empty");
    int after;          // 1-based line the new one follows
    if (r) {
        if (r->line < 1 || r->line > F->lineCount) return Refuse(C, "line %s%s%d is not in the file", LINE_AT(r->file, r->line));
        after = r->line;
    } else {
        after = F->lineCount;
        while (after > 1 && F->lines[after - 1].contentEnd == F->lines[after - 1].start) after--;   // (trailing empty lines)
    }
    char use[256];
    ActiveUse(F, after, use, sizeof(use));
    const LineSpan *ls = &F->lines[after - 1];
    LineOut *o = OutFor(F, after);
    if (!o) return Refuse(C, "out of memory");
    SbAdd(&o->text, F->text + ls->start, ls->contentEnd - ls->start);
    if (use[0]) SbStr(&o->text, "\nuse \"default\"");
    SbFmt(&o->text, "\nid %d shape %s %s %s %s %s %s %s", id, kind, v[0], v[1], v[2], v[3], v[4], v[5]);
    if (use[0]) SbFmt(&o->text, "\nuse \"%s\"", use);
    if (o->text.oom) return Refuse(C, "out of memory");
    SelAdd(P, (unsigned int)id, 0);
    PatchWhat(P, "added a %s after line %s%s%d%s", kind, LINE_AT(file, after), use[0] ? " (in use \"default\")" : "");
    return true;
}

// --- notes (EDIT_NOTE_*; docs/code/mapedit.md "Notes") ---------------------------------------------
//
// A note is a line, not an object: the ops find it by MS_Scene.notes index (checked against its text,
// so a rebase onto a changed file finds the same note) and change only what they must: the quoted
// text, the numbers that move, one line added or deleted, an `id N ` prefix.

// A note text the parser takes back: one line, not empty, no '"' (the format's strings have no escapes)
static bool NoteTextOk(Ctx *C, const char *t)
{
    if (!t || !t[0]) return Refuse(C, "a note needs a text");
    for (const unsigned char *p = (const unsigned char *)t; *p; p++) {
        if (*p == '"') return Refuse(C, "a note's text can't hold '\"' (map strings have no escapes)");
        if (*p < 32 && *p != '\t') return Refuse(C, "a note's text is one line");
    }
    return true;
}

// The op's note: notes[op->note] if its text is still op->noteWas, else the first note with that
// text (a rebase onto a file that changed above it); -1 with a refusal when there is none
static int NoteOfOp(Ctx *C)
{
    const EditOp *op = C->op;
    int i = op->note;
    if (op->noteWas && (i < 0 || i >= scene->noteCount || strcmp(scene->notes[i].text, op->noteWas) != 0)) {
        i = -1;
        for (int k = 0; k < scene->noteCount && i < 0; k++)
            if (strcmp(scene->notes[k].text, op->noteWas) == 0) i = k;
    }
    if (i < 0 || i >= scene->noteCount) { Refuse(C, "the note is gone"); return -1; }
    return i;
}

// The line of note i, analysed into *st: its file and line span (NULL with a refusal)
static const LineSpan *NoteLine(Ctx *C, Patch *P, int i, Stmt *st, PFile **F)
{
    const MS_Note *n = &scene->notes[i];
    *F = PatchFile(P, n->file);
    if (!*F || n->line < 1 || n->line > (*F)->lineCount) {
        Refuse(C, "line %s%s%d is not in the file", LINE_AT(n->file, n->line));
        return NULL;
    }
    const LineSpan *ls = &(*F)->lines[n->line - 1];
    const char *why = NULL;
    if (!Analyze(st, (*F)->text + ls->start, ls->contentEnd - ls->start, &why) || st->kind != ST_NOTE) {
        Refuse(C, "line %s%s%d: %s", LINE_AT(n->file, n->line), why ? why : "not a note line");
        return NULL;
    }
    return ls;
}

// st's text from byte `from` to `to` (offsets in the line) with tokens tok[0..count) (ascending,
// inside the range) replaced by val[]
static void SpliceLine(StrBuf *b, const Stmt *st, int from, int to, const int *tok, const char *const *val, int count)
{
    int at = from;
    for (int k = 0; k < count; k++) {
        SbAdd(b, st->text + at, st->tok[tok[k]].s - at);
        SbStr(b, val[k]);
        at = st->tok[tok[k]].e;
    }
    SbAdd(b, st->text + at, to - at);
}

// The note's x y z shifted by d[]: the tokens that change and their new text (*count of them)
static bool NoteShift(Ctx *C, const Stmt *st, const double d[3], int tok[3], char val[3][NUMBER_MAX], int *count)
{
    *count = 0;
    for (int a = 0; a < 3; a++) {
        if (!isfinite(d[a])) return Refuse(C, "move out of range");
        if (d[a] == 0.0) continue;
        double v;
        TokNum(st, st->posTok[a], &v, NULL);
        v += d[a];
        if (fabs(v) > 1e6) return Refuse(C, "note position out of range");
        int dec = TokDecimals(st, st->posTok[a]);
        FormatNum(v, dec > 4 ? dec : 4, val[*count], NUMBER_MAX);
        tok[(*count)++] = st->posTok[a];
    }
    return true;
}

static bool NoteOp(Ctx *C, Patch *P, Stmt *st)
{
    const EditOp *op = C->op;
    if (op->kind == EDIT_NOTE_ADD) {
        if (!NoteTextOk(C, op->noteText)) return false;
        char v[3][NUMBER_MAX];
        for (int a = 0; a < 3; a++) {
            if (!isfinite(op->pos[a]) || fabs(op->pos[a]) > 1e6) return Refuse(C, "note position out of range");
            FormatNum(op->pos[a], 4, v[a], sizeof(v[a]));
        }
        if (op->noteSize && (op->noteSize < 8 || op->noteSize > 96)) return Refuse(C, "a note's size is 8..96 px");
        for (int a = 0; op->noteHasColor && a < 3; a++)
            if (op->noteColor[a] < 0 || op->noteColor[a] > 255) return Refuse(C, "a note's colour is 0..255 per channel");
        // Where: after the anchor object's line, else after the note's, else at the end of the main file
        int file = 0, after = 0;
        if (op->anchor.kind != MS_OBJ_NONE) {
            const MS_Ref *r = MS_ObjectRef(scene, op->anchor);
            if (!r) return Refuse(C, "the object to put it after is gone");
            file = r->file;
            after = r->line;
        } else if (op->note >= 0) {
            int i = NoteOfOp(C);
            if (i < 0) return false;
            file = scene->notes[i].file;
            after = scene->notes[i].line;
        }
        PFile *F = PatchFile(P, file);
        if (!F || F->lineCount < 1) return Refuse(C, "the map file is empty");
        if (after == 0) {
            after = F->lineCount;
            while (after > 1 && F->lines[after - 1].contentEnd == F->lines[after - 1].start) after--;   // (trailing empty lines)
        }
        if (after < 1 || after > F->lineCount) return Refuse(C, "line %s%s%d is not in the file", LINE_AT(file, after));
        const LineSpan *ls = &F->lines[after - 1];
        LineOut *o = OutFor(F, after);
        if (!o) return Refuse(C, "out of memory");
        SbAdd(&o->text, F->text + ls->start, ls->contentEnd - ls->start);
        SbFmt(&o->text, "\nnote \"");
        SbStr(&o->text, op->noteText);
        SbFmt(&o->text, "\" %s %s %s", v[0], v[1], v[2]);
        if (op->noteSize) SbFmt(&o->text, " size %d", op->noteSize);
        if (op->noteHasColor) SbFmt(&o->text, " color %d %d %d", op->noteColor[0], op->noteColor[1], op->noteColor[2]);
        if (o->text.oom) return Refuse(C, "out of memory");
        P->noteFile = file;
        P->noteLine = after + 1;
        PatchWhat(P, "added a note after line %s%s%d", LINE_AT(file, after));
        return true;
    }

    int i = NoteOfOp(C);
    PFile *F;
    const LineSpan *ls = i >= 0 ? NoteLine(C, P, i, st, &F) : NULL;
    if (!ls) return false;
    const MS_Note *n = &scene->notes[i];
    int len = ls->contentEnd - ls->start;
    P->noteFile = n->file;
    P->noteLine = n->line;
    if (op->kind == EDIT_NOTE_REMOVE) {
        LineOut *o = OutFor(F, n->line);
        if (!o) return Refuse(C, "out of memory");
        o->deleted = true;
        P->noteLine = 0;
        PatchWhat(P, "removed the note on line %s%s%d", LINE_AT(n->file, n->line));
        return true;
    }
    LineOut *o = OutFor(F, n->line);
    if (!o) return Refuse(C, "out of memory");
    if (op->kind == EDIT_NOTE_TEXT) {
        if (!NoteTextOk(C, op->noteText)) return false;
        if (strcmp(op->noteText, n->text) == 0) return Refuse(C, "the note already says that");
        StrBuf q = { 0 };
        SbStr(&q, "\"");
        SbStr(&q, op->noteText);
        SbStr(&q, "\"");
        int tok = st->kw + 1;
        const char *val = q.s;
        if (!q.oom) SpliceLine(&o->text, st, 0, len, &tok, &val, 1);
        bool oom = q.oom;
        free(q.s);
        if (oom) return Refuse(C, "out of memory");
        PatchWhat(P, "new text for the note on line %s%s%d", LINE_AT(n->file, n->line));
    } else if (op->kind == EDIT_NOTE_MOVE) {
        int tok[3], count;
        char val[3][NUMBER_MAX];
        const char *vp[3] = { val[0], val[1], val[2] };
        if (!NoteShift(C, st, op->delta, tok, val, &count)) return false;
        if (count == 0) return Refuse(C, "the note doesn't move");
        SpliceLine(&o->text, st, 0, len, tok, vp, count);
        PatchWhat(P, "moved the note on line %s%s%d by %g %g %g m", LINE_AT(n->file, n->line), op->delta[0], op->delta[1], op->delta[2]);
    } else if (op->kind == EDIT_NOTE_DUPLICATE) {
        int tok[3], count;
        char val[3][NUMBER_MAX];
        const char *vp[3] = { val[0], val[1], val[2] };
        if (!NoteShift(C, st, op->delta, tok, val, &count)) return false;
        SbAdd(&o->text, st->text, len);
        SbStr(&o->text, "\n");
        // (the copy from its keyword on: without the id and the comment)
        SpliceLine(&o->text, st, st->tok[st->kw].s, st->tok[st->n - 1].e, tok, vp, count);
        P->noteLine = n->line + 1;
        PatchWhat(P, "duplicated the note on line %s%s%d", LINE_AT(n->file, n->line));
    } else if (op->kind == EDIT_NOTE_ID) {
        if (st->idTok >= 0) return Refuse(C, "the note already has id %d", st->id);
        int id = op->id > 0 ? op->id : NextId(C);
        int other = 0;
        if (op->id > 0 && IdLine(P, op->id, &other)) return Refuse(C, "id %d is already used", op->id);
        int at = st->tok[0].s;      // (after the line's indentation)
        SbAdd(&o->text, st->text, at);
        SbFmt(&o->text, "id %d ", id);
        SbAdd(&o->text, st->text + at, len - at);
        PatchWhat(P, "gave the note on line %s%s%d id %d", LINE_AT(n->file, n->line), id);
    } else return Refuse(C, "unknown note edit");
    if (o->text.oom) return Refuse(C, "out of memory");
    return true;
}

// --- Groups as units (docs/editor-tools.md 3; docs/code/mapedit.md "Groups") ---------------------
//
// A group is its name: every `group "<name>"` statement with that name, in any file, is one group.
// The ops by name (rename, delete, duplicate) ignore the selection; group-new and group-move take the
// selection's whole lines (split out first like move-to-file: MoveStep).

// The op works on a group by name (EDIT_GROUP_*)
static bool IsGroupOp(const EditOp *op)
{
    return op->kind == EDIT_GROUP_RENAME || op->kind == EDIT_GROUP_DELETE || op->kind == EDIT_GROUP_NEW ||
           op->kind == EDIT_GROUP_MOVE || op->kind == EDIT_GROUP_DUPLICATE || op->kind == EDIT_GROUP_PIVOT ||
           op->kind == EDIT_GROUP_ID;
}

// A name a `group` line can hold: not empty, no '"', no control character
static bool GroupNameOk(const char *s)
{
    if (!s || !s[0]) return false;
    for (; *s; s++)
        if (*s == '"' || (unsigned char)*s < 0x20 || *s == 0x7f) return false;
    return true;
}

// The loaded map has a group with this name
static bool SceneHasGroup(const char *name)
{
    for (int g = 0; g < scene->groupCount; g++)
        if (strcmp(scene->groups[g], name) == 0) return true;
    return false;
}

// Per scene group index: its name is `name` (heap, at least one entry; NULL: out of memory)
static bool *GroupMask(const char *name)
{
    bool *mask = calloc((size_t)(scene->groupCount > 0 ? scene->groupCount : 1), sizeof(bool));
    for (int g = 0; mask && g < scene->groupCount; g++) mask[g] = strcmp(scene->groups[g], name) == 0;
    return mask;
}

// Entity e belongs to a group of the mask
static bool EntityInMask(int e, const bool *mask)
{
    const MS_Ref *r = MS_ObjectRef(scene, scene->entityObjects[e]);
    return r && r->group >= 0 && r->group < scene->groupCount && mask[r->group];
}

static bool SpanIs(Span a, const char *s)
{
    size_t n = strlen(s);
    return a.n >= 0 && (size_t)a.n == n && memcmp(a.s, s, n) == 0;
}


// The `group` and `use` in effect at each line of F (0-based; a scope line's own name from itself on;
// use: n < 0 for none / "default"): heap arrays of F->lineCount + 1 entries. False: out of memory
static bool FileScopes(const PFile *F, Stmt *st, Span **groupAt, Span **useAt)
{
    *groupAt = malloc(sizeof(Span) * (size_t)(F->lineCount + 1));
    *useAt = malloc(sizeof(Span) * (size_t)(F->lineCount + 1));
    if (!*groupAt || !*useAt) return false;
    Span g = { NULL, -1 }, u = { NULL, -1 }, name;
    for (int l = 0; l < F->lineCount; l++) {
        int kind = ScopeLine(F, l, st, &name);
        if (kind == 1) g = name;
        else if (kind == 2) u = name;
        (*groupAt)[l] = g;
        (*useAt)[l] = u;
    }
    return true;
}

// The `group` / `use` lines of scene file `file` (F) whose scope (to the next line of its kind) holds
// objects of the lines marked in mark[] (0-based) and no other object: gone[l] = true (heap arrays
// of F->lineCount + 1, the caller's). False: out of memory
static bool ScopeLinesGone(const PFile *F, int file, const bool *mark, bool *gone, Stmt *st)
{
    int *markedIn = calloc((size_t)F->lineCount + 1, sizeof(int)), *otherIn = calloc((size_t)F->lineCount + 1, sizeof(int));
    bool *objLine = calloc((size_t)F->lineCount + 1, sizeof(bool));
    if (!markedIn || !otherIn || !objLine) { free(markedIn); free(otherIn); free(objLine); return false; }
    for (int e = 0; e < scene->entityCount; e++) {
        const MS_Source *s = &scene->entitySources[e];
        if (s->file == file && s->line >= 1 && s->line <= F->lineCount) objLine[s->line - 1] = true;
    }
    int curGroup = -1, curUse = -1;
    Span name;
    for (int l = 0; l < F->lineCount; l++) {
        int kind = ScopeLine(F, l, st, &name);
        if (kind == 1) curGroup = l;
        else if (kind == 2) curUse = l;
        if (!objLine[l]) continue;
        int *counter = mark[l] ? markedIn : otherIn;
        if (curGroup >= 0) counter[curGroup]++;
        if (curUse >= 0) counter[curUse]++;
    }
    for (int l = 0; l < F->lineCount; l++) gone[l] = markedIn[l] > 0 && otherIn[l] == 0;
    free(markedIn);
    free(otherIn);
    free(objLine);
    return true;
}

// `use "<u>"` (u.n < 0: "default") added to b as a line of its own (with the '\n' before it)
static void SbUseLine(StrBuf *b, Span u)
{
    SbStr(b, "\nuse \"");
    if (u.n < 0) SbStr(b, "default");
    else SbAdd(b, u.s, u.n);
    SbStr(b, "\"");
}

// The last block of group `name` in the map's text with every import pasted in: its file (patch /
// scene index) and its `group` line (0-based); false when the map has no `group "<name>"` line
static bool LastGroupBlock(const Patch *P, const char *name, Stmt *st, int *file, int *line)
{
    bool found = false;
    Span sp;
    for (int f = 0; f < P->fileCount; f++) {
        const PFile *F = &P->files[f];
        if (F->create || F->scene != f) continue;
        for (int l = 0; l < F->lineCount; l++)
            if (ScopeLine(F, l, st, &sp) == 1 && SpanIs(sp, name) &&
                (!found || ExpandedCompare(f, l + 1, *file, *line + 1) > 0)) {
                found = true;
                *file = f;
                *line = l;
            }
    }
    return found;
}

// Where lines go at the end of the block whose `group` line is g (0-based) in F: after its last object
// line (an object line of the scene file `file` before the next `group` line), else after the group
// line itself; lines marked in skip[] (being removed; NULL: none) are passed over
static int BlockInsertLine(const PFile *F, int file, int g, const bool *skip, Stmt *st)
{
    int end = g + 1;
    Span sp;
    while (end < F->lineCount && ScopeLine(F, end, st, &sp) != 1) end++;
    int at = g;
    for (int e = 0; e < scene->entityCount; e++) {
        const MS_Source *s = &scene->entitySources[e];
        if (s->file == file && s->line - 1 > at && s->line - 1 < end && !(skip && skip[s->line - 1])) at = s->line - 1;
    }
    return at;
}

// --- Group ids and pivots (docs/movable-objects.md 1.3, 8) --------------------------------------------

// The group statement gl (tokenized in st) is one of group `name`
static bool GroupLineIs(const Stmt *st, const GLine *gl, const char *name)
{
    int n = st->tok[gl->nameTok].e - st->tok[gl->nameTok].s - 2;
    return (int)strlen(name) == n && memcmp(st->text + st->tok[gl->nameTok].s + 1, name, (size_t)n) == 0;
}

// The pivot written on a statement of group `name` as the text a copy of the group shifted by delta[]
// gets (`pivot 7 0 -4`: the point shifted; a relative one as written), "" when none writes one
static void GroupPivotSource(const Patch *P, const char *name, Stmt *st, const double delta[3], char *out, int outSize)
{
    out[0] = '\0';
    GLine gl;
    for (int f = 0; f < P->fileCount; f++) {
        const PFile *F = &P->files[f];
        if (F->create) continue;
        for (int l = 0; l < F->lineCount; l++) {
            if (!GroupLineOf(F, l, st, &gl) || gl.pivotTok < 0 || !GroupLineIs(st, &gl, name)) continue;
            if (gl.form != MS_PIVOT_POINT) { PivotText(gl.form, gl.sign, NULL, out, outSize); return; }
            char v[3][NUMBER_MAX];
            for (int a = 0; a < 3; a++) {
                int k = gl.pivotTok + 1 + a;
                FormatNum(TokValue(st, k) + delta[a], NumDecimals(st, k), v[a], sizeof(v[a]));
            }
            snprintf(out, outSize, "pivot %s %s %s", v[0], v[1], v[2]);
            return;
        }
    }
}

// Per group record (scene->groupRecords): every object of it is in sel[] (its lights count only when it
// has nothing else: they can't be selected in the editor). Heap (at least one entry); NULL: out of memory
static bool *WholeGroupRecords(const MS_ObjRef *sel, int selCount)
{
    int n = scene->groupRecordCount, ec = scene->entityCount;
    bool *whole = calloc((size_t)(n > 0 ? n : 1), sizeof(bool)), *in = calloc((size_t)(ec > 0 ? ec : 1), sizeof(bool));
    if (!whole || !in) { free(whole); free(in); return NULL; }
    for (int i = 0; i < selCount; i++) {
        int e = MS_ObjectEntity(scene, sel[i]);
        if (e >= 0) in[e] = true;
    }
    for (int g = 0; g < n; g++) {
        const MS_Group *G = &scene->groupRecords[g];
        int others = 0, othersIn = 0, all = 0, allIn = 0;
        for (int k = 0; k < G->entityCount; k++) {
            int e = scene->groupEntityList[G->entityFirst + k];
            bool light = EditKindNoSurface(scene->entityObjects[e].kind);
            all++;
            allIn += in[e];
            others += !light;
            othersIn += !light && in[e];
        }
        whole[g] = others > 0 ? othersIn == others : all > 0 && allIn == all;
    }
    free(in);
    return whole;
}

// The written pivot of the selection, when it has one (docs/movable-objects.md 8): the selection's
// objects are every object of one group (WholeGroupRecords) with a written pivot (*group: it), or all of
// one copy of a line with a written pivot (*group -1). False: none (the callers use their own default)
int MapEditWholeGroup(const MS_ObjRef *sel, int selCount)
{
    if (selCount <= 0 || !scene->groupRecordOf) return -1;
    // (every selected object in one group, and as many of its objects selected as it has: a selection
    // holds each object once; lights and fog banks count only when the group has nothing else. Nothing allocated: the
    // edit mode asks every frame)
    int g = -1, selected = 0, selLights = 0;
    for (int i = 0; i < selCount; i++) {
        const MS_Ref *r = MS_ObjectEntity(scene, sel[i]) >= 0 ? MS_ObjectRef(scene, sel[i]) : NULL;
        int rec = r && r->group >= 0 && r->group < scene->groupCount ? scene->groupRecordOf[r->group] : -1;
        if (rec < 0 || (g >= 0 && rec != g)) return -1;
        g = rec;
        if (EditKindNoSurface(sel[i].kind)) selLights++;
        else selected++;
    }
    const MS_Group *G = &scene->groupRecords[g];
    int others = 0;
    for (int k = 0; k < G->entityCount; k++) others += !EditKindNoSurface(scene->entityObjects[scene->groupEntityList[G->entityFirst + k]].kind);
    bool whole = others > 0 ? selected == others : selLights == G->entityCount;
    return whole ? g : -1;
}

static bool SelectionWrittenPivot(const MS_ObjRef *sel, int selCount, double out[3], int *group)
{
    *group = -1;
    if (selCount <= 0 || !scene->entityPivots) return false;
    int found = MapEditWholeGroup(sel, selCount);
    if (found >= 0 && scene->groupRecords[found].pivot.written) {
        Vector3 p = scene->groupRecords[found].pivot.point;
        out[0] = round((double)p.x * 1e6) / 1e6;
        out[1] = round((double)p.y * 1e6) / 1e6;
        out[2] = round((double)p.z * 1e6) / 1e6;
        *group = found;
        return true;
    }
    int e0 = MS_ObjectEntity(scene, sel[0]);
    if (e0 < 0 || !scene->entityPivots[e0].written) return false;
    for (int i = 1; i < selCount; i++) {
        int e = MS_ObjectEntity(scene, sel[i]);
        if (e < 0 || scene->entitySources[e].prim != scene->entitySources[e0].prim ||
            scene->entitySources[e].copy != scene->entitySources[e0].copy) return false;
    }
    Vector3 p = scene->entityPivots[e0].point;
    out[0] = round((double)p.x * 1e4) / 1e4;
    out[1] = round((double)p.y * 1e4) / 1e4;
    out[2] = round((double)p.z * 1e4) / 1e4;
    return true;
}

bool MapEditSelectionPivot(const MS_ObjRef *sel, int selCount, double out[3], int *group)
{
    int g;
    bool has = SelectionWrittenPivot(sel, selCount, out, &g);
    if (group) *group = g;
    return has;
}

// After a move, a turn about a pivot or a scale about one (op) of the selection's lines: the pivot of every
// group the selection holds whole goes with it (docs/movable-objects.md 8). A world point is rewritten as
// the objects' numbers are (moved, orbited, scaled about the pivot); a relative one stays, but a turn in
// 90 degree steps permutes its axis words (the same point of the turned bounds) and any other turn
// writes it as the world point it turned to (*converted counts those). Other ops leave groups' pivots.
static bool GroupPivotsFollow(Ctx *C, Patch *P, const MS_ObjRef *sel, int selCount, Stmt *st, int *converted)
{
    const EditOp *op = C->op;
    *converted = 0;
    bool move = op->kind == EDIT_MOVE, turn = op->kind == EDIT_ROTATE && op->hasPivot && !op->local;
    bool scale = op->kind == EDIT_SCALE && op->hasPivot && !op->local;
    if ((!move && !turn && !scale) || scene->groupRecordCount == 0) return true;
    bool *whole = WholeGroupRecords(sel, selCount);
    if (!whole) return Refuse(C, "out of memory");
    bool any = false;
    for (int g = 0; g < scene->groupRecordCount; g++) any = any || (whole[g] && scene->groupRecords[g].pivot.written);
    Mat3 M = OpRotation(op);
    int src[3];
    bool steps = turn && SignedPermutation(&M, src);
    const double *Pv = op->pivot;
    GLine gl;
    for (int f = 0; any && f < P->fileCount; f++) {
        PFile *F = &P->files[f];
        if (F->create) continue;
        for (int l = 0; l < F->lineCount; l++) {
            if (!GroupLineOf(F, l, st, &gl) || gl.pivotTok < 0) continue;
            int g = 0;
            while (g < scene->groupRecordCount && !GroupLineIs(st, &gl, scene->groupRecords[g].name)) g++;
            if (g == scene->groupRecordCount || !whole[g]) continue;
            RwReset(&C->rw);
            if (gl.form == MS_PIVOT_POINT) {
                for (int a = 0; a < 3; a++) {
                    int k = gl.pivotTok + 1 + a;
                    double v = TokValue(st, k);
                    if (move) v += op->delta[a];
                    else if (scale) v = Pv[a] + op->factor[a] * (v - Pv[a]);
                    else {
                        double q[3] = { TokValue(st, gl.pivotTok + 1) - Pv[0], TokValue(st, gl.pivotTok + 2) - Pv[1],
                                        TokValue(st, gl.pivotTok + 3) - Pv[2] };
                        MatVec(&M, q, q);
                        v = Pv[a] + q[a];
                    }
                    if (!SameNumber(v, TokValue(st, k), NumDecimals(st, k))) RwNumber(&C->rw, st, k, v, NumDecimals(st, k));
                }
            } else if (turn && steps) {
                signed char ns[3];
                PermutedSigns(&M, src, gl.sign, ns);
                if (gl.pivotWords >= 2 && (ns[0] != gl.sign[0] || ns[1] != gl.sign[1] || ns[2] != gl.sign[2])) {
                    char axes[16];
                    PivotAxesText(ns, axes, sizeof(axes));
                    RwStr(&C->rw, st->tok[gl.pivotTok + 2].s, st->tok[gl.pivotTok + gl.pivotWords].e, axes);
                }
            } else if (turn) {
                // (its bounds change shape: the point it named, turned, as a world point)
                Vector3 p = scene->groupRecords[g].pivot.point;
                double q[3] = { (double)p.x - Pv[0], (double)p.y - Pv[1], (double)p.z - Pv[2] }, w[3];
                MatVec(&M, q, q);
                for (int a = 0; a < 3; a++) w[a] = Written(Pv[a] + q[a]);
                char text[3 * NUMBER_MAX + 16];
                PivotText(MS_PIVOT_POINT, NULL, w, text, sizeof(text));
                RwStr(&C->rw, st->tok[gl.pivotTok].s, st->tok[gl.pivotTok + gl.pivotWords].e, text);
                (*converted)++;
            }
            if (C->rw.n == 0) continue;
            LineOut *o = OutFor(F, l + 1);
            if (!o) { free(whole); return Refuse(C, "out of memory"); }
            RwBuild(&C->rw, st, &o->text);
            if (C->rw.oom || o->text.oom) { free(whole); return Refuse(C, "out of memory"); }
        }
    }
    free(whole);
    return true;
}

// A `group` statement (gl, tokenized in st) with its id set (id > 0), removed (id < 0) or kept (0), and its
// pivot set (form, sign[], p[]), removed (setPivot with form MS_PIVOT_DEFAULT) or kept (!setPivot): its
// new text into F's outs. Only the keys change; false: out of memory (Refuse)
static bool RewriteGroupLine(Ctx *C, PFile *F, int l, Stmt *st, const GLine *gl, int id, bool setPivot,
                             unsigned char form, const signed char sign[3], const double p[3])
{
    Rewrite *w = &C->rw;
    RwReset(w);
    if (id > 0 && gl->idTok >= 0 && gl->id != id) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", id);
        RwStr(w, st->tok[1].s, st->tok[1].e, buf);
    } else if (id > 0 && gl->idTok < 0) {
        char buf[32];
        snprintf(buf, sizeof(buf), "id %d ", id);
        RwStr(w, st->tok[0].s, st->tok[0].s, buf);
    } else if (id < 0 && gl->idTok >= 0) RwDropTokens(w, st, 0, 2);
    // (a group without an id has no macro; one that only moves its id to another statement keeps it)
    if (C->op->kind == EDIT_GROUP_ID && C->op->id == -1 && gl->macroTok >= 0) RwDropTokensBefore(w, st, gl->macroTok, gl->macroTok + 2);
    if (setPivot && form == MS_PIVOT_DEFAULT && gl->pivotTok >= 0) RwDropTokensBefore(w, st, gl->pivotTok, gl->pivotTok + 1 + gl->pivotWords);
    else if (setPivot && form != MS_PIVOT_DEFAULT) {
        char text[4 * NUMBER_MAX + 32];
        PivotText(form, sign, p, text + 1, sizeof(text) - 1);
        text[0] = ' ';
        if (gl->pivotTok >= 0) RwStr(w, st->tok[gl->pivotTok].s, st->tok[gl->pivotTok + gl->pivotWords].e, text + 1);
        else RwStr(w, st->tok[gl->nameTok].e, st->tok[gl->nameTok].e, text);
    }
    if (w->n == 0) return true;
    LineOut *o = OutFor(F, l + 1);
    if (!o) return Refuse(C, "out of memory");
    RwBuild(w, st, &o->text);
    if (w->oom || o->text.oom) return Refuse(C, "out of memory");
    return true;
}

// EDIT_GROUP_PIVOT and EDIT_GROUP_ID: the keys of group groupName's statements. The first statement
// (MS_Group.line / file, the map's text with every import pasted in) gets the pivot (or the id); the
// others lose theirs. A pivot set on a group without an id gives it the next free one (on the first
// statement); an id (EDIT_GROUP_ID with id > 0) another line or group has is refused.
static bool GroupKeys(Ctx *C, Patch *P, Stmt *st)
{
    const EditOp *op = C->op;
    bool isPivot = op->kind == EDIT_GROUP_PIVOT;
    const char *verb = isPivot ? "group-pivot" : "group-id", *name = op->groupName ? op->groupName : "";
    int g = MS_FindGroup(scene, name);
    if (g < 0) return Refuse(C, "%s: the map has no group \"%s\"", verb, name);
    const MS_Group *G = &scene->groupRecords[g];
    if (isPivot && op->pivotForm >= MS_PIVOT_FORM_COUNT) return Refuse(C, "group-pivot: not a pivot");
    if (isPivot && op->pivotForm == MS_PIVOT_POINT)
        for (int a = 0; a < 3; a++)
            if (!isfinite(op->pivot[a]) || fabs(op->pivot[a]) > 1e6) return Refuse(C, "group-pivot: point out of range");
    // The id the first statement gets (0: kept, -1: removed from every statement)
    int id = 0;
    if (!isPivot) {
        if (op->id < -1) return Refuse(C, "group-id: an id is a number from 1 to 2147483647");
        if (op->id == -1 && G->id == 0) return Refuse(C, "group-id: group \"%s\" has no id", name);
        if (op->id == 0 && G->id > 0) return Refuse(C, "group-id: group \"%s\" has id %d already", name, G->id);
        if (op->id > 0) {
            int otherFile = 0, other = IdLine(P, op->id, &otherFile);
            GLine ol;
            const PFile *OF = other ? PatchFile(P, otherFile) : NULL;
            if (other && !(OF && GroupLineOf(OF, other - 1, st, &ol) && GroupLineIs(st, &ol, name)))
                return Refuse(C, "group-id: id %d is used on line %s%s%d already", op->id, LINE_AT(otherFile, other));
        }
        id = op->id > 0 ? op->id : op->id == 0 ? NextId(C) : -1;
    } else if (op->pivotForm != MS_PIVOT_DEFAULT && G->id == 0) id = NextId(C);
    else if (op->pivotForm == MS_PIVOT_DEFAULT && !G->pivot.written) return Refuse(C, "group-pivot: group \"%s\" has no pivot", name);

    // Every statement: the first gets the keys, the others lose them
    int lines = 0;
    GLine gl;
    for (int f = 0; f < P->fileCount; f++) {
        PFile *F = &P->files[f];
        if (F->create) continue;
        for (int l = 0; l < F->lineCount; l++) {
            if (!GroupLineOf(F, l, st, &gl) || !GroupLineIs(st, &gl, name)) continue;
            bool first = F->scene == G->file && l + 1 == G->line;
            // (group-pivot: the ids stay, but a new one goes on the first statement; group-id: the
            // first statement's id set, every other one removed)
            int lineId = isPivot ? (first ? id : 0) : id < 0 ? -1 : first ? id : -1;
            unsigned char form = first ? op->pivotForm : MS_PIVOT_DEFAULT;
            int before = F->outCount;
            if (!RewriteGroupLine(C, F, l, st, &gl, lineId, isPivot, form, op->pivotSign, op->pivot)) return false;
            lines += F->outCount > before;
        }
    }
    if (lines == 0) return Refuse(C, "%s: nothing changes (group \"%s\" has that already)", verb, name);
    if (isPivot && op->pivotForm == MS_PIVOT_DEFAULT) PatchWhat(P, "group \"%s\": pivot removed", name);
    else if (isPivot) {
        char text[4 * NUMBER_MAX + 32];
        PivotText(op->pivotForm, op->pivotSign, op->pivot, text, sizeof(text));
        PatchWhat(P, "group \"%s\": %s%s", name, text, id > 0 ? TextFormat(" (and id %d: a group with a pivot gets an id)", id) : "");
    } else if (id < 0) PatchWhat(P, "group \"%s\": id %d removed", name, G->id);
    else PatchWhat(P, "group \"%s\": id %d%s", name, id, G->id ? TextFormat(" (was %d)", G->id) : "");
    return true;
}

// EDIT_GROUP_RENAME: the quoted name of every `group "<old>"` line in every file; nothing else
static bool GroupRename(Ctx *C, Patch *P, const MS_ObjRef *sel, int selCount, Stmt *st)
{
    const char *old = C->op->groupName ? C->op->groupName : "", *nw = C->op->groupNew ? C->op->groupNew : "";
    if (!GroupNameOk(nw))
        return Refuse(C, "group-rename: \"%s\" can't be a group name (empty, or with a '\"' or a control character)", nw);
    if (strcmp(old, nw) == 0) return Refuse(C, "group-rename: the group is called \"%s\" already", nw);
    if (SceneHasGroup(nw))
        return Refuse(C, "group-rename: group \"%s\" exists already (group-move puts lines into a group)", nw);
    int lines = 0, files = 0;
    Span sp;
    for (int f = 0; f < P->fileCount; f++) {
        PFile *F = &P->files[f];
        int before = lines;
        for (int l = 0; l < F->lineCount; l++) {
            if (ScopeLine(F, l, st, &sp) != 1 || !SpanIs(sp, old)) continue;
            LineOut *o = OutFor(F, l + 1);
            if (!o) return Refuse(C, "out of memory");
            const char *s = F->text + F->lines[l].start;
            SbAdd(&o->text, s, (int)(sp.s - s));
            SbStr(&o->text, nw);
            SbAdd(&o->text, sp.s + sp.n, F->lines[l].contentEnd - F->lines[l].start - (int)(sp.s - s) - sp.n);
            if (o->text.oom) return Refuse(C, "out of memory");
            lines++;
        }
        files += lines > before;
    }
    if (lines == 0) return Refuse(C, "group-rename: the map has no group \"%s\"", old);
    // (the objects' lines don't change: the selection stays)
    for (int i = 0; i < selCount; i++) {
        int e = MS_ObjectEntity(scene, sel[i]);
        MS_EntityId *id = e >= 0 ? MS_PUSH(P->sel, P->selCount, P->selCap) : NULL;
        if (id) *id = scene->entityIds[e];
    }
    PatchWhat(P, "renamed group \"%s\" to \"%s\" (%d group line%s%s)", old, nw, lines, lines == 1 ? "" : "s",
              files > 1 ? TextFormat(" in %d files", files) : "");
    return true;
}

static int CompareInts(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

// Line l (0-based) of F is a `paint` statement of an entity of a line whose id is in ids[] (sorted)
static bool PaintOfIds(const PFile *F, int l, const int *ids, int n, Stmt *st)
{
    const char *s = F->text + F->lines[l].start;
    int len = F->lines[l].contentEnd - F->lines[l].start, i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
    if (n == 0 || len - i < 6 || memcmp(s + i, "paint", 5) != 0 || (s[i + 5] != ' ' && s[i + 5] != '\t')) return false;
    st->text = s;
    st->len = len;
    char ent[64];
    if (!Tokenize(st) || st->n < 3 || !TokIs(st, 0, "paint") || st->tok[2].quoted || !TokCopy(st, 2, ent, sizeof(ent))) return false;
    char *end;
    long id = strtol(ent, &end, 10);
    if (end == ent || *end != ':' || id <= 0 || id > INT_MAX) return false;
    int key = (int)id;
    return bsearch(&key, ids, (size_t)n, sizeof(int), CompareInts) != NULL;
}

// EDIT_GROUP_DELETE: every object line of the group (every block of that name), its `group` lines, the
// comment lines directly above a deleted line inside a block, `use` lines whose scope holds no other
// object any more, a block's blank lines when nothing else of it is left, and the `paint` entries of
// the deleted lines' ids. Everything else (material, import, env, spawn, viewpoint, other paint) stays.
static bool GroupDelete(Ctx *C, Patch *P, Stmt *st)
{
    const char *name = C->op->groupName ? C->op->groupName : "";
    if (!SceneHasGroup(name)) return Refuse(C, "group-delete: the map has no group \"%s\"", name);
    bool ok = false, *mask = GroupMask(name);
    bool **del = calloc((size_t)P->fileCount, sizeof(bool *));
    bool *inBlock = NULL, *gone = NULL;
    int *ids = NULL, idCount = 0, idCap = 0, objects = 0, lines = 0, files = 0;
    if (!mask || !del) { Refuse(C, "out of memory"); goto done; }
    for (int f = 0; f < P->fileCount; f++)
        if (!(del[f] = calloc((size_t)P->files[f].lineCount + 1, sizeof(bool)))) { Refuse(C, "out of memory"); goto done; }
    for (int e = 0; e < scene->entityCount; e++) {
        if (!EntityInMask(e, mask)) continue;
        const MS_Source *s = &scene->entitySources[e];
        PFile *F = PatchFile(P, s->file);
        if (!F || s->line < 1 || s->line > F->lineCount) { Refuse(C, "group-delete: the map's files don't match the loaded map"); goto done; }
        del[s->file][s->line - 1] = true;
        objects++;
    }
    for (int f = 0; f < P->fileCount; f++) {
        PFile *F = &P->files[f];
        bool *d = del[f];
        free(inBlock);
        free(gone);
        inBlock = calloc((size_t)F->lineCount + 1, sizeof(bool));
        gone = calloc((size_t)F->lineCount + 1, sizeof(bool));
        if (!inBlock || !gone) { Refuse(C, "out of memory"); goto done; }
        // The explicit ids of the deleted object lines (their paint entries go)
        for (int l = 0; l < F->lineCount; l++) {
            int id = d[l] ? LineId(F, l, st) : 0;
            int *slot = id > 0 ? MS_PUSH(ids, idCount, idCap) : NULL;
            if (slot) *slot = id;
            else if (id > 0) { Refuse(C, "out of memory"); goto done; }
        }
        // `group` / `use` lines left without objects (the group's own lines among them)
        if (!ScopeLinesGone(F, f, d, gone, st)) { Refuse(C, "out of memory"); goto done; }
        bool cur = false;
        Span sp;
        for (int l = 0; l < F->lineCount; l++) {
            int kind = ScopeLine(F, l, st, &sp);
            if (kind == 1) cur = SpanIs(sp, name);
            inBlock[l] = cur;
            if ((kind == 1 && cur) || (kind != 0 && gone[l])) d[l] = true;
        }
        // Comment lines directly above a deleted line, inside the block (not above its `group` line)
        for (int l = 0; l < F->lineCount; l++) {
            if (!d[l] || !inBlock[l] || ScopeLine(F, l, st, &sp) == 1) continue;
            for (int k = l - 1; k >= 0 && inBlock[k] && !d[k] && CommentLine(F, k); k--) d[k] = true;
        }
        // A block left with nothing but blank lines: they go too
        for (int g = 0; g < F->lineCount; g++) {
            if (!inBlock[g] || ScopeLine(F, g, st, &sp) != 1) continue;      // (a block of the group starts here)
            int end = g + 1;
            while (end < F->lineCount && !(ScopeLine(F, end, st, &sp) == 1)) end++;
            bool empty = true;
            for (int l = g; l < end && empty; l++) empty = d[l] || BlankLine(F, l);
            for (int l = g; empty && l < end; l++) d[l] = true;
        }
    }
    // The paint entries of the deleted lines' ids, in every file
    if (idCount > 1) qsort(ids, (size_t)idCount, sizeof(int), CompareInts);
    for (int f = 0; f < P->fileCount; f++)
        for (int l = 0; l < P->files[f].lineCount; l++)
            if (!del[f][l] && PaintOfIds(&P->files[f], l, ids, idCount, st)) del[f][l] = true;
    for (int f = 0; f < P->fileCount; f++) {
        int before = lines;
        for (int l = 0; l < P->files[f].lineCount; l++) {
            if (!del[f][l]) continue;
            LineOut *o = OutFor(&P->files[f], l + 1);
            if (!o) { Refuse(C, "out of memory"); goto done; }
            o->deleted = true;
            lines++;
        }
        files += lines > before;
    }
    PatchWhat(P, "deleted group \"%s\" (%d object%s, %d line%s%s)", name, objects, objects == 1 ? "" : "s", lines,
              lines == 1 ? "" : "s", files > 1 ? TextFormat(" in %d files", files) : "");
    ok = true;
done:
    for (int f = 0; del && f < P->fileCount; f++) free(del[f]);
    free(del);
    free(mask);
    free(inBlock);
    free(gone);
    free(ids);
    return ok;
}

// EDIT_GROUP_DUPLICATE: a copy of every object line of the group (in map order; each shifted by
// op.delta, with a new id and without its comment, as `duplicate` writes it), in a new block
// `group "<groupNew>"` right after the last object line of the group's last block, with the `use`
// each source line had; the `use` in effect there is written back after the block when it differs.
// The copies become the selection.
static bool GroupDuplicate(Ctx *C, Patch *P, Stmt *st)
{
    const EditOp *op = C->op;
    const char *name = op->groupName ? op->groupName : "", *nw = op->groupNew ? op->groupNew : "";
    if (!SceneHasGroup(name)) return Refuse(C, "group-duplicate: the map has no group \"%s\"", name);
    if (!GroupNameOk(nw))
        return Refuse(C, "group-duplicate: \"%s\" can't be a group name (empty, or with a '\"' or a control character)", nw);
    if (SceneHasGroup(nw)) return Refuse(C, "group-duplicate: group \"%s\" exists already", nw);
    for (int a = 0; a < 3; a++)
        if (!isfinite(op->delta[a]) || fabs(op->delta[a]) > 1e6) return Refuse(C, "group-duplicate: shift out of range");
    int tf = 0, tg = 0;
    if (!LastGroupBlock(P, name, st, &tf, &tg)) return Refuse(C, "group-duplicate: the map has no group \"%s\"", name);
    PFile *T = PatchFile(P, tf);
    if (!T) return Refuse(C, "group-duplicate: the map's files don't match the loaded map");
    int at = BlockInsertLine(T, tf, tg, NULL, st);

    bool ok = false, *mask = GroupMask(name);
    Span *gAt = NULL, *uAt = NULL, *tgAt = NULL, *tuAt = NULL;
    StrBuf body = { 0 };
    EditOp dup = { .kind = EDIT_DUPLICATE, .delta = { op->delta[0], op->delta[1], op->delta[2] } };
    int lines = 0, objects = 0, scopeFile = -1;
    if (!mask || !FileScopes(T, st, &tgAt, &tuAt)) { Refuse(C, "out of memory"); goto done; }
    Span cur = tuAt[at], back = tuAt[at];
    // The new group line: the next free id when the source has one, its pivot shifted (a relative one as
    // it is: docs/movable-objects.md 8)
    int rec = MS_FindGroup(scene, name);
    SbStr(&body, "\n\n");
    if (rec >= 0 && scene->groupRecords[rec].id > 0) SbFmt(&body, "id %d ", NextId(C));
    SbStr(&body, "group \"");
    SbStr(&body, nw);
    SbStr(&body, "\"");
    if (rec >= 0 && scene->groupRecords[rec].pivot.written) {
        char text[4 * NUMBER_MAX + 32] = "";
        GroupPivotSource(P, name, st, op->delta, text, sizeof(text));
        if (text[0]) SbFmt(&body, " %s", text);
    }
    // The group's lines in map order (entities are; one statement's entities are contiguous)
    for (int e = 0; e < scene->entityCount; ) {
        int prim = scene->entitySources[e].prim, end = e + 1;
        while (end < scene->entityCount && scene->entitySources[end].prim == prim) end++;
        bool in = prim >= 0 && EntityInMask(e, mask);
        const MS_Source *s = &scene->entitySources[e];
        int count = end - e;
        e = end;
        if (!in) continue;
        PFile *F = PatchFile(P, s->file);
        if (!F || s->line < 1 || s->line > F->lineCount) { Refuse(C, "group-duplicate: the map's files don't match the loaded map"); goto done; }
        if (scopeFile != s->file) {
            free(gAt);
            free(uAt);
            gAt = uAt = NULL;
            if (!FileScopes(F, st, &gAt, &uAt)) { Refuse(C, "out of memory"); goto done; }
            scopeFile = s->file;
        }
        const LineSpan *ls = &F->lines[s->line - 1];
        const char *bad;
        if (!Analyze(st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) {
            Refuse(C, "line %s%s%d: %s", LINE_AT(s->file, s->line), bad);
            goto done;
        }
        Span u = uAt[s->line - 1];
        if (!SpanEq(u, cur)) {
            SbUseLine(&body, u);
            cur = u;
        }
        SbStr(&body, "\n");
        const EditOp *keep = C->op;
        C->op = &dup;
        int id = 0;
        bool w = WholeLine(C, st, &id, &body);
        C->op = keep;
        if (!w) { if (!C->refused) Refuse(C, "line %s%s%d: cannot copy it", LINE_AT(s->file, s->line)); goto done; }
        for (int i = 0; i < count; i++) SelAdd(P, (unsigned int)id, i);
        lines++;
        objects += count;
    }
    if (lines == 0) { Refuse(C, "group-duplicate: group \"%s\" has no objects", name); goto done; }
    if (!SpanEq(cur, back)) SbUseLine(&body, back);
    {
        LineOut *o = OutFor(T, at + 1);
        if (!o) { Refuse(C, "out of memory"); goto done; }
        SbAdd(&o->text, T->text + T->lines[at].start, T->lines[at].contentEnd - T->lines[at].start);
        SbAdd(&o->text, body.s, body.len);
        if (o->text.oom || body.oom) { Refuse(C, "out of memory"); goto done; }
    }
    {
        char a[3][NUMBER_MAX];
        for (int i = 0; i < 3; i++) FormatNum(op->delta[i], 4, a[i], sizeof(a[i]));
        PatchWhat(P, "duplicated group \"%s\" as \"%s\" (%d line%s, %d object%s) by %s %s %s, after line %s%s%d", name, nw,
                  lines, lines == 1 ? "" : "s", objects, objects == 1 ? "" : "s", a[0], a[1], a[2], LINE_AT(tf, at + 1));
    }
    ok = true;
done:
    free(mask);
    free(gAt);
    free(uAt);
    free(tgAt);
    free(tuAt);
    free(body.s);
    return ok;
}

// EDIT_GROUP_NEW / EDIT_GROUP_MOVE on whole statements of one file (ss: every copy selected; a split
// copy is a line of its own by now, MoveStep): their lines move, in their order, into a new block
// `group "<groupNew>"` at the end of their file (new) or to the end of group groupName's last block,
// after its last object line (move; in any file), each with the `use` it had where the target's
// differs; the target's `use` is written back after them (move). `group` / `use` lines of the source
// whose scope held moved objects and holds no other object any more go (move-to-file's rule).
static bool RegroupLines(Ctx *C, Patch *P, const StmtSel *ss, int ssCount, Stmt *st)
{
    const EditOp *op = C->op;
    bool isNew = op->kind == EDIT_GROUP_NEW;
    const char *verb = isNew ? "group-new" : "group-move";
    const char *name = isNew ? (op->groupNew ? op->groupNew : "") : (op->groupName ? op->groupName : "");
    int src = ss[0].file;
    const char *mainPath = MS_MapFileAt(scene, 0)->path;
    for (int k = 1; k < ssCount; k++)
        if (ss[k].file != src)
            return Refuse(C, "%s: the selection holds lines of %s and of %s: one file's lines at a time", verb,
                          src > 0 ? MapEditFilePath(src) : mainPath, ss[k].file > 0 ? MapEditFilePath(ss[k].file) : mainPath);
    for (int k = 0; k < ssCount; k++)
        if (ss[k].selCopies < ss[k].copies) return Refuse(C, "%s: a repeat copy was not split out", verb);
    if (isNew && !GroupNameOk(name))
        return Refuse(C, "group-new: \"%s\" can't be a group name (empty, or with a '\"' or a control character)", name);
    if (isNew && SceneHasGroup(name)) return Refuse(C, "group-new: group \"%s\" exists already (group-move puts lines into it)", name);
    PFile *F = PatchFile(P, src);
    if (!F) return Refuse(C, "%s: the map's files don't match the loaded map", verb);

    bool ok = false, *moved = calloc((size_t)F->lineCount + 1, sizeof(bool)), *gone = calloc((size_t)F->lineCount + 1, sizeof(bool));
    Span *gAt = NULL, *uAt = NULL;
    StrBuf body = { 0 };
    int movedLines = 0, objects = 0, removedScope = 0;
    if (!moved || !gone) { Refuse(C, "out of memory"); goto done; }
    for (int k = 0; k < ssCount; k++) {
        if (ss[k].line < 1 || ss[k].line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(src, ss[k].line)); goto done; }
        moved[ss[k].line - 1] = true;
        objects += ss[k].entityCount;
    }
    if (!ScopeLinesGone(F, src, moved, gone, st)) { Refuse(C, "out of memory"); goto done; }
    Span sp;
    for (int l = 0; l < F->lineCount; l++) {
        bool scope = ScopeLine(F, l, st, &sp) != 0;
        gone[l] = gone[l] && scope;
        removedScope += gone[l];
        gone[l] = gone[l] || moved[l];      // (from here: every line that goes)
    }

    // The target: its file, the line the lines follow, and the `use` in effect there
    int tf = src, at;
    if (isNew) {
        at = F->lineCount - 1;
        while (at > 0 && gone[at]) at--;
    } else {
        int tg = 0;
        if (!LastGroupBlock(P, name, st, &tf, &tg)) { Refuse(C, "group-move: the map has no group \"%s\"", name); goto done; }
        at = BlockInsertLine(PatchFile(P, tf), tf, tg, tf == src ? gone : NULL, st);
    }
    PFile *T = PatchFile(P, tf);
    if (!T || T->lineCount == 0) { Refuse(C, "%s: the map's files don't match the loaded map", verb); goto done; }
    // (the `use` at the target line with the lines that go passed over: they are gone by then)
    Span cur = { NULL, -1 };
    for (int l = 0; l <= at; l++) {
        if (tf == src && gone[l]) continue;
        if (ScopeLine(T, l, st, &sp) == 2) cur = sp;
    }
    Span back = cur;
    if (!FileScopes(F, st, &gAt, &uAt)) { Refuse(C, "out of memory"); goto done; }
    if (isNew) {
        SbStr(&body, BlankLine(T, at) ? "\ngroup \"" : "\n\ngroup \"");
        SbStr(&body, name);
        SbStr(&body, "\"");
    }
    for (int l = 0; l < F->lineCount; l++) {
        if (!moved[l]) continue;
        if (!SpanEq(uAt[l], cur)) {
            SbUseLine(&body, uAt[l]);
            cur = uAt[l];
        }
        SbStr(&body, "\n");
        SbAdd(&body, F->text + F->lines[l].start, F->lines[l].contentEnd - F->lines[l].start);
        movedLines++;
    }
    if (!isNew && !SpanEq(cur, back)) SbUseLine(&body, back);
    if (body.oom) { Refuse(C, "out of memory"); goto done; }

    // The source's lines that go, then the lines after the target line
    for (int l = 0; l < F->lineCount; l++) {
        if (!gone[l]) continue;
        LineOut *o = OutFor(F, l + 1);
        if (!o) { Refuse(C, "out of memory"); goto done; }
        o->deleted = true;
    }
    {
        LineOut *o = OutFor(T, at + 1);
        if (!o) { Refuse(C, "out of memory"); goto done; }
        SbAdd(&o->text, T->text + T->lines[at].start, T->lines[at].contentEnd - T->lines[at].start);
        SbAdd(&o->text, body.s, body.len);
        if (o->text.oom) { Refuse(C, "out of memory"); goto done; }
    }

    // The selection stays the same objects (their lines' text, and so their keys, are unchanged)
    for (int k = 0; k < ssCount; k++)
        for (int i = 0; i < ss[k].entityCount; i++) {
            MS_EntityId *e = MS_PUSH(P->sel, P->selCount, P->selCap);
            if (e) *e = scene->entityIds[ss[k].firstEntity + i];
        }
    const char *removed = removedScope ? TextFormat(", %d group / use line%s left without objects removed", removedScope,
                                                    removedScope == 1 ? "" : "s") : "";
    if (isNew)
        PatchWhat(P, "new group \"%s\": %d line%s (%d object%s) moved to the end of %s%s", name, movedLines, movedLines == 1 ? "" : "s",
                  objects, objects == 1 ? "" : "s", src > 0 ? MapEditFilePath(src) : mainPath, removed);
    else
        PatchWhat(P, "put %d line%s (%d object%s) into group \"%s\" (after line %s%s%d)%s", movedLines, movedLines == 1 ? "" : "s",
                  objects, objects == 1 ? "" : "s", name, LINE_AT(tf, at + 1), removed);
    ok = true;
done:
    free(moved);
    free(gone);
    free(gAt);
    free(uAt);
    free(body.s);
    return ok;
}

// ======================================================================================
// #region Variations: the variant, presence, variation and `in` ops (docs/variations.md 8.3)
// ======================================================================================

// Quoted token i of st is "name" (the bytes between the quotes)
static bool TokQuotedIs(const Stmt *st, int i, const char *name)
{
    if (i < 0 || i >= st->all || !st->tok[i].quoted) return false;
    int n = st->tok[i].e - st->tok[i].s - 2;
    return n == (int)strlen(name) && memcmp(st->text + st->tok[i].s + 1, name, (size_t)n) == 0;
}

// Tokenizes line l (0-based) of F into st (its tokens only: no analysis); false when it can't be read
static bool LineTokens(const PFile *F, int l, Stmt *st)
{
    st->text = F->text + F->lines[l].start;
    st->len = F->lines[l].contentEnd - F->lines[l].start;
    return Tokenize(st);
}

// A variation's name as it may be written: non-empty, no '"', no control character
static bool VarNameOk(const char *s)
{
    if (!s || !s[0]) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) if (*p == '"' || *p < 32) return false;
    return true;
}

// The tokens of a tokenized line that name a variation (heap, *count; NULL with 0 when none or out of
// memory: *oom): a `variation` line's name and parent, an `in` line's variation, the names after an
// `only` / `except` among the line's prefixes, the names after each `variant`
static int *VarNameToks(const Stmt *st, int *count, bool *oom)
{
    int *v = NULL, cap = 0;
    *count = 0;
    *oom = false;
    #define ADD_TOK(i) do { int *slot_ = MS_PUSH(v, *count, cap); if (!slot_) { *oom = true; return v; } *slot_ = (i); } while (0)
    if (TokIs(st, 0, "variation")) {
        if (st->all > 2 && st->tok[2].quoted) ADD_TOK(2);
        if (TokIs(st, 3, "parent") && st->all > 4 && st->tok[4].quoted) ADD_TOK(4);
        return v;
    }
    if (TokIs(st, 0, "in")) {
        if (st->all > 1 && st->tok[1].quoted) ADD_TOK(1);
        return v;
    }
    // (the prefixes: id n, only / except "<v>"…, repeat n dx dy dz [from k])
    for (int t = 0; t < st->all; ) {
        if (TokIs(st, t, "id")) t += 2;
        else if (TokIs(st, t, "repeat")) t += TokIs(st, t + 5, "from") ? 7 : 5;
        else if (TokIs(st, t, "only") || TokIs(st, t, "except")) {
            for (t++; t < st->all && st->tok[t].quoted; t++) ADD_TOK(t);
        } else break;
    }
    for (int t = 0; t < st->all; t++)
        if (TokIs(st, t, "variant"))
            for (int q = t + 1; q < st->all && st->tok[q].quoted; q++) ADD_TOK(q);
    #undef ADD_TOK
    return v;
}

// The first line (in the map's text order of every file) that names variation `name` other than its own
// `variation` line: *file / *line (1-based), false when none (or out of memory: *oom)
static bool VarNamedAt(const Patch *P, const char *name, Stmt *st, int *file, int *line, bool *oom)
{
    *oom = false;
    bool found = false;
    for (int f = 0; f < P->fileCount && !*oom; f++) {
        const PFile *F = &P->files[f];
        for (int l = 0; F->scene >= 0 && l < F->lineCount && !*oom; l++) {
            if (!LineTokens(F, l, st)) continue;
            int n, *t = VarNameToks(st, &n, oom);
            for (int i = 0; i < n; i++) {
                if (!TokQuotedIs(st, t[i], name) || (TokIs(st, 0, "variation") && t[i] == 2)) continue;
                if (!found || ExpandedCompare(F->scene, l + 1, *file, *line) < 0) { *file = F->scene; *line = l + 1; }
                found = true;
            }
            free(t);
        }
    }
    return found;
}

// The last line (0-based) of the main file that is a `variation` line (-1: none), and *formatLine the
// format line (`monolith N`, -1: none)
static int LastVariationLine(const PFile *F, Stmt *st, int *formatLine)
{
    int last = -1;
    *formatLine = -1;
    for (int l = 0; l < F->lineCount; l++) {
        if (!LineTokens(F, l, st) || st->all == 0) continue;
        if (TokIs(st, 0, "variation")) last = l;
        if (TokIs(st, 0, "monolith") && *formatLine < 0) *formatLine = l;
    }
    return last;
}

// Where a new `in "<v>"` line goes in the main file (0-based, the line it follows): after the last `in
// "<v>"` line, else after the last `in` line of any variation (the map's block of them), else after v's
// `variation` line; and never before the main-file lines defining the materials it names (mats, NULL
// ends; a material defined in a part: its import is what counts, left to the load check). -1 when the
// main file has none of them
static int InInsertLine(const PFile *F, const char *v, const char *const *mats, Stmt *st)
{
    int lastIn = -1, anyIn = -1, varLine = -1;
    for (int l = 0; l < F->lineCount; l++) {
        if (!LineTokens(F, l, st)) continue;
        if (TokIs(st, 0, "in") && TokQuotedIs(st, 1, v)) lastIn = l;
        if (TokIs(st, 0, "in")) anyIn = l;
        if (TokIs(st, 0, "variation") && TokQuotedIs(st, 2, v)) varLine = l;
    }
    int at = lastIn >= 0 ? lastIn : anyIn >= 0 ? anyIn : varLine;
    for (int i = 0; at >= 0 && mats && mats[i]; i++) {
        for (int m = 0; m < scene->materialCount; m++)
            if (strcmp(scene->materials[m].name, mats[i]) == 0 && scene->materials[m].file == 0 && scene->materials[m].line - 1 > at)
                at = scene->materials[m].line - 1;
    }
    return at;
}

// A new line after line l (0-based) of F: the line as it is, then text (the patch writes F's line break)
static bool InsertAfter(Ctx *C, PFile *F, int l, const char *text)
{
    LineOut *o = NULL;
    for (int i = 0; i < F->outCount && !o; i++) if (F->outs[i].line == l + 1) o = &F->outs[i];
    if (!o) {
        if (!(o = OutFor(F, l + 1))) return Refuse(C, "out of memory");
        SbAdd(&o->text, F->text + F->lines[l].start, F->lines[l].contentEnd - F->lines[l].start);
    }
    SbStr(&o->text, "\n");
    SbStr(&o->text, text);
    return o->text.oom ? Refuse(C, "out of memory") : true;
}

// The variation the op names (C->op->varName), as a number; -1 refused (MS_LastError())
static int OpVariation(Ctx *C, const char *what, bool zeroOk)
{
    const char *name = C->op->varName ? C->op->varName : "";
    int v = MS_FindVariation(scene, name);
    if (v < 0) { Refuse(C, "%s: the map has no variation \"%s\" (declare it with variation-add)", what, name); return -1; }
    if (v == 0 && !zeroOk) { Refuse(C, "%s: \"%s\" is variation 0, the map as written: edit its lines", what, name); return -1; }
    return v;
}

// --- variant "<v>" … on the selected lines ----------------------------------------------------

// One entry of a variant's keys: tokens [first, end), the key's word at `key` (`no <key>`: the word after no)
typedef struct { int first, end, key; bool no; } VarEntry;

// The entries of tokens [from, to) of st: its numbers (key -1) and its keys
static bool VarEntries(const Stmt *st, int from, int to, VarEntry **out, int *count)
{
    int cap = 0;
    *out = NULL;
    *count = 0;
    int j = from;
    if (j < to && TokNum(st, j, NULL, NULL)) {
        int e = j;
        while (e < to && TokNum(st, e, NULL, NULL)) e++;
        VarEntry *x = MS_PUSH(*out, *count, cap);
        if (!x) return false;
        *x = (VarEntry){ j, e, -1, false };
        j = e;
    }
    while (j < to) {
        VarEntry x = { j, j + 1, j, false };
        if (TokIs(st, j, "no") && j + 1 < to) x = (VarEntry){ j, j + 2, j + 1, true };
        else if (!st->tok[j].quoted && st->text[st->tok[j].s] == '-') x = (VarEntry){ j, j + 1, j, false };
        else x.end = j + 1 + VarKeyValues(st, j, to);
        VarEntry *slot = MS_PUSH(*out, *count, cap);
        if (!slot) return false;
        *slot = x;
        j = x.end;
    }
    return true;
}

// The key word of entry x as it compares: the word, without a leading '-'; "numbers" for the numbers
static Span EntryKey(const Stmt *st, const VarEntry *x)
{
    if (x->key < 0) return (Span){ "numbers", 7 };
    const char *s = st->text + st->tok[x->key].s;
    int n = st->tok[x->key].e - st->tok[x->key].s;
    if (n > 0 && s[0] == '-') { s++; n--; }
    return (Span){ s, n };
}

// The text of tokens [first, end) of st (their bytes, as written)
static void SbTokens(StrBuf *b, const Stmt *st, int first, int end)
{
    if (end > first) SbAdd(b, st->text + st->tok[first].s, st->tok[end - 1].e - st->tok[first].s);
}

// EDIT_VARIANT: each selected line's variant for v gets the op's numbers and keys (a whole line: a
// `repeat` line is not split; a line without an id gets the next free one). The variant's own entries
// are replaced in place; new ones are appended to it; a variant left empty goes. A variant shared with
// other variations (`variant "winter" "night" …`) loses v's name, and v gets a variant of its own with
// the shared entries and the changes. Returns false with the refusal
static bool VariantLines(Ctx *C, Patch *P, const StmtSel *ss, int ssCount, Stmt *st)
{
    const EditOp *op = C->op;
    int v = OpVariation(C, "variant", false);
    if (v < 0) return false;
    const char *vname = op->varName;
    Stmt ks = { .text = op->varText ? op->varText : "", .len = op->varText ? (int)strlen(op->varText) : 0 };
    VarEntry *want = NULL, *have = NULL;
    int wantCount = 0, haveCount = 0, changed = 0, objects = 0, lastLine = 0, lastFile = 0;
    bool ok = false;
    StrBuf b = { 0 };
    if (!op->varRemove) {
        if (!Tokenize(&ks) || ks.all == 0) { Refuse(C, "variant \"%s\" needs numbers or keys (or remove)", vname); goto done; }
        if (!VarEntries(&ks, 0, ks.all, &want, &wantCount)) { Refuse(C, "out of memory"); goto done; }
        for (int i = 0; i < wantCount; i++) {
            Span k = EntryKey(&ks, &want[i]);
            if (SpanIs(k, "variant") || (want[i].key >= 0 && ks.tok[want[i].key].quoted))
                { Refuse(C, "variant \"%s\": expected numbers and keys (rot 0 30 0, no clip, -rot), not \"%.*s\"", vname, k.n, k.s); goto done; }
        }
    }
    for (int k = 0; k < ssCount; k++) {
        const StmtSel *S = &ss[k];
        PFile *F = PatchFile(P, S->file);
        if (!F || S->line < 1 || S->line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(S->file, S->line)); goto done; }
        const LineSpan *ls = &F->lines[S->line - 1];
        const char *bad;
        if (!Analyze(st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) { Refuse(C, "line %s%s%d: %s", LINE_AT(S->file, S->line), bad); goto done; }
        if (CopyCount(st) != S->copies) { Refuse(C, "line %s%s%d: the copies don't match the loaded map", LINE_AT(S->file, S->line)); goto done; }
        // v's variant on the line, and its name's token
        int seg = -1, nameTok = -1;
        for (int i = 0; i < st->varCount && seg < 0; i++)
            for (int q = 0; q < st->var[i].nameCount; q++)
                if (TokQuotedIs(st, st->var[i].nameFirst + q, vname)) { seg = i; nameTok = st->var[i].nameFirst + q; }
        Rewrite *w = &C->rw;
        RwReset(w);
        const VarSeg *x = seg >= 0 ? &st->var[seg] : NULL;
        bool shared = x && x->nameCount > 1;
        free(have);
        have = NULL;
        haveCount = 0;
        if (x && !VarEntries(st, x->numFirst, x->end, &have, &haveCount)) { Refuse(C, "out of memory"); goto done; }
        if (op->varRemove) {
            if (!x) { KeepSelection(P, S); continue; }
            if (shared) RwDropTokensBefore(w, st, nameTok, nameTok + 1);
            else RwDropTokensBefore(w, st, x->first, x->end);
        } else {
            // Which entries of v's variant stay (as written), go or change, and the entries added
            bool *gone = calloc((size_t)(haveCount > 0 ? haveCount : 1), sizeof(bool));
            int *repl = malloc(sizeof(int) * (size_t)(haveCount > 0 ? haveCount : 1));     // want entry, -1 none
            bool *added = calloc((size_t)(wantCount > 0 ? wantCount : 1), sizeof(bool));
            if (!gone || !repl || !added) { free(gone); free(repl); free(added); Refuse(C, "out of memory"); goto done; }
            for (int h = 0; h < haveCount; h++) repl[h] = -1;
            for (int i = 0; i < wantCount; i++) {
                Span wk = EntryKey(&ks, &want[i]);
                bool drop = want[i].key >= 0 && !want[i].no && ks.text[ks.tok[want[i].key].s] == '-';
                bool hit = false;
                for (int h = 0; h < haveCount; h++) {
                    if (!SpanEq(EntryKey(st, &have[h]), wk)) continue;
                    hit = true;
                    if (drop) gone[h] = true;
                    else repl[h] = i;
                }
                if (!hit && !drop) added[i] = true;
            }
            int kept = 0, adds = 0;
            for (int h = 0; h < haveCount; h++) kept += !gone[h];
            for (int i = 0; i < wantCount; i++) adds += added[i];
            if (x && !shared) {
                if (kept + adds == 0) RwDropTokensBefore(w, st, x->first, x->end);    // (nothing left: the variant goes)
                else {
                    for (int h = 0; h < haveCount; h++) {
                        if (gone[h]) RwDropTokensBefore(w, st, have[h].first, have[h].end);
                        else if (repl[h] >= 0) {
                            b.len = 0;
                            SbTokens(&b, &ks, want[repl[h]].first, want[repl[h]].end);
                            if (b.oom) break;
                            RwSet(w, st->tok[have[h].first].s, st->tok[have[h].end - 1].e, b.s, b.len);
                        }
                    }
                    // (numbers go right after the names; keys at the variant's end)
                    for (int i = 0; i < wantCount; i++) {
                        if (!added[i]) continue;
                        b.len = 0;
                        SbStr(&b, " ");
                        SbTokens(&b, &ks, want[i].first, want[i].end);
                        int at = want[i].key < 0 ? st->tok[x->nameFirst + x->nameCount - 1].e : st->tok[x->end - 1].e;
                        if (!b.oom) RwSet(w, at, at, b.s, b.len);
                    }
                }
            } else if (kept + adds > 0) {
                // A variant of v's own at the end of the line's variants (a shared one keeps its entries for the
                // other names): ` variant "v" <numbers> <entries as kept / changed> <added>`
                if (shared) RwDropTokensBefore(w, st, nameTok, nameTok + 1);
                b.len = 0;
                SbFmt(&b, " variant \"%s\"", vname);
                for (int pass = 0; pass < 2; pass++) {     // (numbers first)
                    for (int h = 0; h < haveCount; h++) {
                        if (gone[h] || (have[h].key < 0) != (pass == 0)) continue;
                        SbStr(&b, " ");
                        if (repl[h] >= 0) SbTokens(&b, &ks, want[repl[h]].first, want[repl[h]].end);
                        else SbTokens(&b, st, have[h].first, have[h].end);
                    }
                    for (int i = 0; i < wantCount; i++) {
                        if (!added[i] || (want[i].key < 0) != (pass == 0)) continue;
                        SbStr(&b, " ");
                        SbTokens(&b, &ks, want[i].first, want[i].end);
                    }
                }
                int at = st->all > 0 ? st->tok[st->all - 1].e : st->len;
                if (!b.oom) RwSet(w, at, at, b.s, b.len);
            }
            free(gone);
            free(repl);
            free(added);
            if (b.oom) { Refuse(C, "out of memory"); goto done; }
            if (w->n == 0) { KeepSelection(P, S); continue; }
        }
        int id = st->idTok >= 0 ? st->id : NextId(C);
        if (st->idTok < 0) RwId(w, st, id);
        for (int i = 0; i < S->entityCount; i++)
            if (S->copySel[scene->entitySources[S->firstEntity + i].copy]) SelAdd(P, (unsigned int)id, i);
        LineOut *o = OutFor(F, S->line);
        if (!o) { Refuse(C, "out of memory"); goto done; }
        RwBuild(w, st, &o->text);
        if (w->oom || o->text.oom) { Refuse(C, "out of memory"); goto done; }
        changed++;
        objects += S->entityCount;
        lastLine = S->line;
        lastFile = S->file;
    }
    if (changed == 0) {
        Refuse(C, op->varRemove ? "variant: no selected line has a variant \"%s\"" : "variant \"%s\": nothing changes", vname);
        goto done;
    }
    if (changed == 1) PatchWhat(P, "variant \"%s\" %.100s on line %s%s%d (%d object%s)", vname, op->varRemove ? "removed" : op->varText,
                                LINE_AT(lastFile, lastLine), objects, objects == 1 ? "" : "s");
    else PatchWhat(P, "variant \"%s\" %.100s on %d lines (%d objects)", vname, op->varRemove ? "removed" : op->varText, changed, objects);
    ok = true;
done:
    free(want);
    free(have);
    free(b.s);
    StmtFree(&ks);
    return ok;
}

// --- presence only|except "<v>"… / presence remove on the selected lines -----------------------

// EDIT_PRESENCE: each selected line's `only` / `except` prefix replaced, added (after its `id n`, before its
// `repeat`s) or removed (a whole line; a line without an id gets the next free one)
static bool PresenceLines(Ctx *C, Patch *P, const StmtSel *ss, int ssCount, Stmt *st)
{
    const EditOp *op = C->op;
    StrBuf pre = { 0 };
    Stmt ns = { .text = op->varText ? op->varText : "", .len = op->varText ? (int)strlen(op->varText) : 0 };
    bool ok = false;
    int changed = 0, objects = 0, lastLine = 0, lastFile = 0;
    if (op->presenceKind != 0) {
        if (!Tokenize(&ns) || ns.all == 0) { Refuse(C, "presence %s needs the names of variations in double quotes", op->presenceKind == 1 ? "only" : "except"); goto done; }
        SbStr(&pre, op->presenceKind == 1 ? "only" : "except");
        for (int i = 0; i < ns.all; i++) {
            char name[256];
            int n = ns.tok[i].e - ns.tok[i].s - 2;
            if (!ns.tok[i].quoted || n <= 0 || n >= (int)sizeof(name)) { Refuse(C, "presence: the names of variations go in double quotes"); goto done; }
            memcpy(name, ns.text + ns.tok[i].s + 1, (size_t)n);
            name[n] = '\0';
            if (MS_FindVariation(scene, name) < 0) { Refuse(C, "presence: the map has no variation \"%s\"", name); goto done; }
            SbFmt(&pre, " \"%s\"", name);
        }
        if (pre.oom) { Refuse(C, "out of memory"); goto done; }
    }
    for (int k = 0; k < ssCount; k++) {
        const StmtSel *S = &ss[k];
        PFile *F = PatchFile(P, S->file);
        if (!F || S->line < 1 || S->line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(S->file, S->line)); goto done; }
        const LineSpan *ls = &F->lines[S->line - 1];
        const char *bad;
        if (!Analyze(st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) { Refuse(C, "line %s%s%d: %s", LINE_AT(S->file, S->line), bad); goto done; }
        if (CopyCount(st) != S->copies) { Refuse(C, "line %s%s%d: the copies don't match the loaded map", LINE_AT(S->file, S->line)); goto done; }
        Rewrite *w = &C->rw;
        RwReset(w);
        bool has = st->presTok >= 0;
        if (has && op->presenceKind != 0) {
            int s = st->tok[st->presTok].s, e = st->tok[st->presEnd - 1].e;
            if (e - s == pre.len && memcmp(st->text + s, pre.s, (size_t)pre.len) == 0) { KeepSelection(P, S); continue; }
            RwSet(w, s, e, pre.s, pre.len);
        } else if (has) RwDropTokens(w, st, st->presTok, st->presEnd);
        else if (op->presenceKind == 0) { KeepSelection(P, S); continue; }
        int id = st->idTok >= 0 ? st->id : NextId(C);
        StrBuf ins = { 0 };
        if (!has && st->idTok >= 0) {
            SbStr(&ins, " ");
            SbAdd(&ins, pre.s, pre.len);
            RwSet(w, st->tok[st->idTok + 1].e, st->tok[st->idTok + 1].e, ins.s, ins.len);
        } else if (!has) {     // (no id either: one insertion, `id N only "<v>" `)
            SbFmt(&ins, "id %d ", id);
            SbAdd(&ins, pre.s, pre.len);
            SbStr(&ins, " ");
            RwSet(w, st->tok[0].s, st->tok[0].s, ins.s, ins.len);
        } else if (st->idTok < 0) RwId(w, st, id);
        bool insOom = ins.oom;
        free(ins.s);
        if (insOom) { Refuse(C, "out of memory"); goto done; }
        for (int i = 0; i < S->entityCount; i++)
            if (S->copySel[scene->entitySources[S->firstEntity + i].copy]) SelAdd(P, (unsigned int)id, i);
        LineOut *o = OutFor(F, S->line);
        if (!o) { Refuse(C, "out of memory"); goto done; }
        RwBuild(w, st, &o->text);
        if (w->oom || o->text.oom) { Refuse(C, "out of memory"); goto done; }
        changed++;
        objects += S->entityCount;
        lastLine = S->line;
        lastFile = S->file;
    }
    if (changed == 0) {
        Refuse(C, op->presenceKind == 0 ? "presence: no selected line has only / except" : "presence: every selected line has that prefix already");
        goto done;
    }
    const char *what = op->presenceKind == 0 ? "only / except removed" : pre.s;
    if (changed == 1) PatchWhat(P, "%.200s on line %s%s%d (%d object%s)", what, LINE_AT(lastFile, lastLine), objects, objects == 1 ? "" : "s");
    else PatchWhat(P, "%.200s on %d lines (%d objects)", what, changed, objects);
    ok = true;
done:
    free(pre.s);
    StmtFree(&ns);
    return ok;
}

// --- variation-add / variation-rename / variation-remove ----------------------------------------

static bool VariationOp(Ctx *C, Patch *P, Stmt *st)
{
    const EditOp *op = C->op;
    PFile *M = PatchFile(P, 0);
    if (!M) return Refuse(C, "the map has no main file");
    const char *name = op->varName ? op->varName : "";
    if (op->kind == EDIT_VARIATION_ADD) {
        if (!VarNameOk(name)) return Refuse(C, "variation-add: a name in double quotes, not empty, without '\"'");
        int count = MS_VariationCount(scene), have = MS_FindVariation(scene, name);
        if (have >= 0 && !(op->id == 0 && have == 0)) return Refuse(C, "variation-add: \"%s\" is variation %d already", name, have);
        if (op->id != 0 && op->id != count)
            return Refuse(C, "variation-add: the map has variations 0..%d: the next one is %d (numbers have no gaps)", count - 1, count);
        if (op->id == 0 && scene->variations && scene->variations[0].line > 0)
            return Refuse(C, "variation-add: variation 0 has its name already (\"%s\": variation-rename it)", MsgNameOr(MS_VariationName(scene, 0)));
        if (op->varNew && (op->id == 0 || MS_FindVariation(scene, op->varNew) <= 0))
            return Refuse(C, op->id == 0 ? "variation-add: variation 0 takes no parent" : "variation-add: no parent \"%s\" (a parent is declared first; 0 is none)",
                          op->varNew);
        int formatLine, last = LastVariationLine(M, st, &formatLine);
        int after = last >= 0 ? last : formatLine;
        char *text = MonoStrf("variation %d \"%s\"%s%s%s", op->id, name, op->varNew ? " parent \"" : "", op->varNew ? op->varNew : "", op->varNew ? "\"" : "");
        if (!text) return Refuse(C, "out of memory");
        bool ok;
        if (after >= 0) ok = InsertAfter(C, M, after, text);
        else {      // (no format line: the first line of the file; a map without one is refused by its load)
            LineOut *o = M->lineCount > 0 ? OutFor(M, 1) : NULL;
            ok = o != NULL;
            if (o) {
                SbStr(&o->text, text);
                SbStr(&o->text, "\n");
                SbAdd(&o->text, M->text + M->lines[0].start, M->lines[0].contentEnd - M->lines[0].start);
                ok = !o->text.oom;
            }
            if (!ok) Refuse(C, "out of memory");
        }
        if (ok) PatchWhat(P, "%s added (line %d)", text, after + 2);
        free(text);
        return ok;
    }
    int v = MS_FindVariation(scene, name);
    if (v < 0) return Refuse(C, "%s: the map has no variation \"%s\"", op->kind == EDIT_VARIATION_RENAME ? "variation-rename" : "variation-remove", name);
    if (op->kind == EDIT_VARIATION_RENAME) {
        const char *nw = op->varNew ? op->varNew : "";
        if (!VarNameOk(nw)) return Refuse(C, "variation-rename: a name in double quotes, not empty, without '\"'");
        if (strcmp(nw, name) == 0) return Refuse(C, "variation-rename: \"%s\" is its name already", name);
        if (MS_FindVariation(scene, nw) >= 0) return Refuse(C, "variation-rename: \"%s\" is variation %d's name already", nw, MS_FindVariation(scene, nw));
        if (v == 0 && (!scene->variations || scene->variations[0].line <= 0))
            return Refuse(C, "variation-rename: variation 0 has no `variation 0` line (variation-add 0 \"%s\" names it)", nw);
        char *quoted = MonoStrf("\"%s\"", nw);
        if (!quoted) return Refuse(C, "out of memory");
        int lines = 0, names = 0;
        bool ok = true;
        for (int f = 0; f < P->fileCount && ok; f++) {
            PFile *F = &P->files[f];
            for (int l = 0; F->scene >= 0 && l < F->lineCount && ok; l++) {
                if (!LineTokens(F, l, st)) continue;
                bool oom;
                int n, *t = VarNameToks(st, &n, &oom);
                RwReset(&C->rw);
                for (int i = 0; i < n; i++)
                    if (TokQuotedIs(st, t[i], name)) { RwStr(&C->rw, st->tok[t[i]].s, st->tok[t[i]].e, quoted); names++; }
                free(t);
                if (oom) ok = Refuse(C, "out of memory");
                if (!ok || C->rw.n == 0) continue;
                LineOut *o = OutFor(F, l + 1);
                if (!o) { ok = Refuse(C, "out of memory"); break; }
                RwBuild(&C->rw, st, &o->text);
                if (C->rw.oom || o->text.oom) ok = Refuse(C, "out of memory");
                lines++;
            }
        }
        free(quoted);
        if (ok) PatchWhat(P, "variation %d \"%s\" renamed \"%s\" (%d name%s on %d line%s)", v, name, nw, names, names == 1 ? "" : "s", lines, lines == 1 ? "" : "s");
        return ok;
    }
    // variation-remove: its line goes, while nothing names it; only the last number (no gaps)
    bool oom;
    int nf = 0, nl = 0;
    if (VarNamedAt(P, name, st, &nf, &nl, &oom))
        return Refuse(C, "variation-remove: line %s%s%d names \"%s\" (remove or rename what names it first)", LINE_AT(nf, nl), name);
    if (oom) return Refuse(C, "out of memory");
    int count = MS_VariationCount(scene);
    if (v != 0 && v != count - 1)
        return Refuse(C, "variation-remove: \"%s\" is variation %d of 0..%d: only the last one can go (the numbers have no gaps; game code may use them)",
                      name, v, count - 1);
    const MS_Variation *V = &scene->variations[v];
    PFile *F = PatchFile(P, V->file);
    if (!F || V->line < 1 || V->line > F->lineCount) return Refuse(C, "variation-remove: \"%s\" has no line of its own (variation 0 unnamed)", name);
    LineOut *o = OutFor(F, V->line);
    if (!o) return Refuse(C, "out of memory");
    o->deleted = true;
    PatchWhat(P, "variation %d \"%s\" removed (line %s%s%d)", v, name, LINE_AT(V->file, V->line));
    return true;
}

// --- in-env / in-swap / in-material -----------------------------------------------------------

// The text after the first word of s (its blanks skipped); s itself when it has one word
static const char *AfterWord(const char *s, int *wordLen)
{
    s += strspn(s, " \t");
    *wordLen = (int)strcspn(s, " \t");
    const char *r = s + *wordLen;
    return r + strspn(r, " \t");
}

// EDIT_IN_ENV: `in "<v>" env <key> <values>` replaced (its values), added, or removed (main file only)
static bool InEnv(Ctx *C, Patch *P, Stmt *st)
{
    const EditOp *op = C->op;
    if (OpVariation(C, "in-env", false) < 0) return false;
    PFile *M = PatchFile(P, 0);
    int keyLen;
    const char *text = op->varText ? op->varText : "";
    const char *values = AfterWord(text, &keyLen);
    const char *key = text + strspn(text, " \t");
    if (keyLen == 0 || (!op->varRemove && !values[0])) return Refuse(C, "in-env \"%s\" <key> <value...> | <key> remove", op->varName);
    int found = 0;
    for (int l = 0; M && l < M->lineCount; l++) {
        if (!LineTokens(M, l, st) || !TokIs(st, 0, "in") || !TokQuotedIs(st, 1, op->varName) || !TokIs(st, 2, "env") || st->all < 4) continue;
        if (st->tok[3].e - st->tok[3].s != keyLen || memcmp(st->text + st->tok[3].s, key, (size_t)keyLen) != 0) continue;
        LineOut *o = OutFor(M, l + 1);
        if (!o) return Refuse(C, "out of memory");
        found++;
        if (op->varRemove) { o->deleted = true; continue; }
        RwReset(&C->rw);
        int at = st->tok[3].e;
        StrBuf b = { 0 };
        SbStr(&b, " ");
        SbStr(&b, values);
        RwSet(&C->rw, at, st->all > 4 ? st->tok[st->all - 1].e : at, b.s, b.len);
        free(b.s);
        RwBuild(&C->rw, st, &o->text);
        if (C->rw.oom || o->text.oom) return Refuse(C, "out of memory");
    }
    if (op->varRemove && found == 0) return Refuse(C, "in-env: no line in \"%s\" env %.*s", op->varName, keyLen, key);
    C->varLines = op->varRemove ? -found : found == 0;
    if (found == 0) {
        int after = M ? InInsertLine(M, op->varName, NULL, st) : -1;
        if (after < 0) return Refuse(C, "in-env: the main file has no variation \"%s\" line", op->varName);
        char *line = MonoStrf("in \"%s\" env %.*s %s", op->varName, keyLen, key, values);
        bool ok = line && InsertAfter(C, M, after, line);
        free(line);
        if (!ok) return C->refused ? false : Refuse(C, "out of memory");
    }
    PatchWhat(P, "in \"%s\" env %.*s %s", op->varName, keyLen, key, op->varRemove ? "removed" : found ? values : TextFormat("%.100s (added)", values));
    return true;
}

// Line st (`in "<v>" …`) is the swap of material a in scope group (NULL: map-wide): *to the token of the
// material it becomes
static bool SwapLineIs(const Stmt *st, const char *v, const char *group, const char *a, int *to)
{
    if (!TokIs(st, 0, "in") || !TokQuotedIs(st, 1, v)) return false;
    int s = 2;
    if (group) {
        if (!TokIs(st, 2, "group") || !TokQuotedIs(st, 3, group)) return false;
        s = 4;
    }
    if (!TokIs(st, s, "swap") || !TokQuotedIs(st, s + 1, a) || st->all != s + 3 || !st->tok[s + 2].quoted) return false;
    *to = s + 2;
    return true;
}

// EDIT_IN_SWAP: the swap of matName (in group groupName, or map-wide) in v becomes varNew, is added (main
// file, after v's last `in` line), or goes
static bool InSwap(Ctx *C, Patch *P, Stmt *st)
{
    const EditOp *op = C->op;
    if (OpVariation(C, "in-swap", false) < 0) return false;
    const char *a = op->matName ? op->matName : "", *g = op->groupName;
    if (!a[0] || (!op->varRemove && (!op->varNew || !op->varNew[0])))
        return Refuse(C, "in-swap \"%s\" [\"<group>\"] \"<a>\" \"<b>\" | \"<a>\" remove", op->varName);
    if (!op->varRemove && strchr(op->varNew, '"')) return Refuse(C, "in-swap: a material name has no '\"'");
    int found = 0;
    char *quoted = op->varRemove ? NULL : MonoStrf("\"%s\"", op->varNew);
    if (!op->varRemove && !quoted) return Refuse(C, "out of memory");
    bool ok = true;
    for (int f = 0; f < P->fileCount && ok; f++) {
        PFile *F = &P->files[f];
        for (int l = 0; F->scene >= 0 && l < F->lineCount && ok; l++) {
            int to;
            if (!LineTokens(F, l, st) || !SwapLineIs(st, op->varName, g, a, &to)) continue;
            LineOut *o = OutFor(F, l + 1);
            if (!o) { ok = Refuse(C, "out of memory"); break; }
            found++;
            if (op->varRemove) { o->deleted = true; continue; }
            RwReset(&C->rw);
            RwStr(&C->rw, st->tok[to].s, st->tok[to].e, quoted);
            RwBuild(&C->rw, st, &o->text);
            if (C->rw.oom || o->text.oom) ok = Refuse(C, "out of memory");
        }
    }
    free(quoted);
    if (!ok) return false;
    const char *scope = g ? TextFormat(" group \"%s\"", g) : "";
    if (op->varRemove && found == 0) return Refuse(C, "in-swap: \"%s\"%s swaps no \"%s\"", op->varName, scope, a);
    C->varLines = op->varRemove ? -found : found == 0;
    if (found == 0) {
        PFile *M = PatchFile(P, 0);
        const char *mats[] = { a, op->varNew, NULL };
        int after = M ? InInsertLine(M, op->varName, mats, st) : -1;
        if (after < 0) return Refuse(C, "in-swap: the main file has no variation \"%s\" line", op->varName);
        char *line = MonoStrf("in \"%s\"%s swap \"%s\" \"%s\"", op->varName, scope, a, op->varNew);
        bool done = line && InsertAfter(C, M, after, line);
        free(line);
        if (!done) return C->refused ? false : Refuse(C, "out of memory");
    }
    PatchWhat(P, "in \"%s\"%s swap \"%s\" %s", op->varName, scope, a,
              op->varRemove ? "removed" : TextFormat("\"%s\"%s", op->varNew, found ? "" : " (added)"));
    return true;
}

// EDIT_IN_MATERIAL: material-set on the `in "<v>" material "<m>"` lines (the first one found in the map's
// text order holds a key, later ones lose it; "-key" removes; a new key goes onto the first line), a new
// line (main file, after v's last `in` line) when there is none, or (remove) every such line goes
static bool InMaterial(Ctx *C, Patch *P, Stmt *st)
{
    const EditOp *op = C->op;
    if (OpVariation(C, "in-material", false) < 0) return false;
    const char *m = op->matName ? op->matName : "";
    if (!m[0]) return Refuse(C, "in-material \"%s\" \"<material>\" <keys...> | remove", op->varName);
    Stmt ks = { .text = op->varText ? op->varText : "", .len = op->varText ? (int)strlen(op->varText) : 0 };
    FileLine *lines = NULL;
    int count = 0, cap = 0;
    bool ok = false, *found = NULL, *written = NULL;
    if (!op->varRemove && (!Tokenize(&ks) || ks.all == 0)) { Refuse(C, "in-material \"%s\" \"%s\" needs keys", op->varName, m); goto done; }
    for (int f = 0; f < P->fileCount; f++)
        for (int l = 0; P->files[f].scene >= 0 && l < P->files[f].lineCount; l++) {
            if (!LineTokens(&P->files[f], l, st) || !TokIs(st, 0, "in") || !TokQuotedIs(st, 1, op->varName) ||
                !TokIs(st, 2, "material") || !TokQuotedIs(st, 3, m)) continue;
            FileLine *slot = MS_PUSH(lines, count, cap);
            if (!slot) { Refuse(C, "out of memory"); goto done; }
            *slot = (FileLine){ P->files[f].scene, l };
        }
    if (count > 1) qsort(lines, (size_t)count, sizeof(FileLine), CompareFileLines);
    if (op->varRemove) {
        if (count == 0) { Refuse(C, "in-material: no line in \"%s\" material \"%s\"", op->varName, m); goto done; }
        for (int i = 0; i < count; i++) {
            LineOut *o = OutFor(PatchFile(P, lines[i].file), lines[i].line + 1);
            if (!o) { Refuse(C, "out of memory"); goto done; }
            o->deleted = true;
        }
        PatchWhat(P, "in \"%s\" material \"%s\" removed (%d line%s)", op->varName, m, count, count == 1 ? "" : "s");
        ok = true;
        goto done;
    }
    if (count == 0) {
        // (a new line: the keys as written, without the ones that remove)
        PFile *M = PatchFile(P, 0);
        const char *mats[] = { m, NULL };
        int after = M ? InInsertLine(M, op->varName, mats, st) : -1;
        if (after < 0) { Refuse(C, "in-material: the main file has no variation \"%s\" line", op->varName); goto done; }
        StrBuf b = { 0 };
        SbFmt(&b, "in \"%s\" material \"%s\"", op->varName, m);
        int keys = 0;
        for (int kk = 0; kk < ks.all; kk = KeyEnd(&ks, kk)) {
            if (ks.text[ks.tok[kk].s] == '-') continue;
            SbStr(&b, " ");
            SbAdd(&b, ks.text + ks.tok[kk].s, ks.tok[KeyEnd(&ks, kk) - 1].e - ks.tok[kk].s);
            keys++;
        }
        bool done2 = keys > 0 && !b.oom && InsertAfter(C, M, after, b.s);
        free(b.s);
        if (!done2) { if (!C->refused) Refuse(C, keys ? "out of memory" : "in-material: no keys to set"); goto done; }
        PatchWhat(P, "in \"%s\" material \"%s\" %.150s (added)", op->varName, m, ks.text);
        ok = true;
        goto done;
    }
    if (!(found = calloc((size_t)ks.all, sizeof(bool))) || !(written = calloc((size_t)ks.all, sizeof(bool)))) { Refuse(C, "out of memory"); goto done; }
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < count; i++) {
            PFile *F = PatchFile(P, lines[i].file);
            int l = lines[i].line;
            LineTokens(F, l, st);
            RwReset(&C->rw);
            int splices = 0;
            for (int kk = 0; kk < ks.all; kk = KeyEnd(&ks, kk)) {
                bool remove = ks.text[ks.tok[kk].s] == '-';
                for (int k = 4; k < st->all; k = KeyEnd(st, k)) {
                    if (!KeyNameIs(st, k, &ks, kk)) continue;
                    int e = KeyEnd(st, k), ke = KeyEnd(&ks, kk);
                    if (pass == 0) { found[kk] = true; continue; }
                    if (!remove && !written[kk]) {
                        RwSet(&C->rw, st->tok[k].s, st->tok[e - 1].e, ks.text + ks.tok[kk].s, ks.tok[ke - 1].e - ks.tok[kk].s);
                        written[kk] = true;
                    } else RwDropKey(&C->rw, st, k, e);
                    splices++;
                }
            }
            if (pass == 1 && i == 0)
                for (int kk = 0; kk < ks.all; kk = KeyEnd(&ks, kk)) {
                    if (found[kk] || ks.text[ks.tok[kk].s] == '-') continue;
                    int ke = KeyEnd(&ks, kk), at = st->tok[st->all - 1].e;
                    StrBuf b = { 0 };
                    SbStr(&b, " ");
                    SbAdd(&b, ks.text + ks.tok[kk].s, ks.tok[ke - 1].e - ks.tok[kk].s);
                    if (b.oom) { free(b.s); Refuse(C, "out of memory"); goto done; }
                    RwSet(&C->rw, at, at, b.s, b.len);
                    free(b.s);
                    splices++;
                }
            if (pass == 0 || splices == 0) continue;
            LineOut *o = OutFor(F, l + 1);
            if (!o) { Refuse(C, "out of memory"); goto done; }
            RwBuild(&C->rw, st, &o->text);
            if (C->rw.oom || o->text.oom) { Refuse(C, "out of memory"); goto done; }
        }
    PatchWhat(P, "in \"%s\" material \"%s\" %.150s", op->varName, m, ks.text);
    ok = true;
done:
    free(found);
    free(written);
    free(lines);
    StmtFree(&ks);
    return ok;
}

// The ops by name that write variation lines (no selection)
static bool IsVariationLineOp(const EditOp *op)
{
    return op->kind == EDIT_VARIATION_ADD || op->kind == EDIT_VARIATION_RENAME || op->kind == EDIT_VARIATION_REMOVE ||
           op->kind == EDIT_IN_ENV || op->kind == EDIT_IN_SWAP || op->kind == EDIT_IN_MATERIAL;
}

// #endregion

static bool BuildPatch(Ctx *C, Patch *P, const MS_ObjRef *sel, int selCount)
{
    const EditOp *op = C->op;
    for (int f = 0; f < P->fileCount; f++)
        if (!P->files[f].create && !IndexLines(&P->files[f])) { Refuse(C, "out of memory"); return false; }
    int topId = MaxId(P);
    C->nextId = topId < INT_MAX ? topId + 1 : INT_MAX;
    C->idsOut = false;
    Stmt st = { 0 };
    bool ok = false;

    if (op->kind == EDIT_MATERIAL_SET) {
        ok = MaterialSet(C, P, &st);
        goto done;
    }
    if (op->kind == EDIT_PAINT_ADD || op->kind == EDIT_PAINT_SET || op->kind == EDIT_PAINT_REMOVE) {
        ok = PaintOp(C, P, sel, selCount, &st);
        goto done;
    }
    if (op->kind == EDIT_BARRIER_ADD) {
        ok = BarrierAdd(C, P);
        goto done;
    }
    if (op->kind == EDIT_FOG_BANK_ADD || op->kind == EDIT_PROBE_ADD) {
        ok = FogBankAdd(C, P);
        goto done;
    }
    if (op->kind >= EDIT_NOTE_ADD && op->kind <= EDIT_NOTE_ID) {
        ok = NoteOp(C, P, &st);
        goto done;
    }
    if (op->kind == EDIT_SHAPE_ADD) {
        ok = ShapeAdd(C, P);
        goto done;
    }
    // (variation lines by name: the selection only rides along, KeepSelection's way)
    if (IsVariationLineOp(op)) {
        ok = op->kind == EDIT_IN_ENV ? InEnv(C, P, &st) : op->kind == EDIT_IN_SWAP ? InSwap(C, P, &st)
           : op->kind == EDIT_IN_MATERIAL ? InMaterial(C, P, &st) : VariationOp(C, P, &st);
        for (int i = 0; ok && i < selCount; i++) {
            int e = MS_ObjectEntity(scene, sel[i]);
            MS_EntityId *id = e >= 0 ? MS_PUSH(P->sel, P->selCount, P->selCap) : NULL;
            if (id) *id = scene->entityIds[e];
        }
        goto done;
    }
    // (groups by name: the selection only rides along)
    if (op->kind == EDIT_GROUP_RENAME || op->kind == EDIT_GROUP_DELETE || op->kind == EDIT_GROUP_DUPLICATE) {
        ok = op->kind == EDIT_GROUP_RENAME ? GroupRename(C, P, sel, selCount, &st)
           : op->kind == EDIT_GROUP_DELETE ? GroupDelete(C, P, &st) : GroupDuplicate(C, P, &st);
        goto done;
    }
    if (op->kind == EDIT_GROUP_PIVOT || op->kind == EDIT_GROUP_ID) {
        ok = GroupKeys(C, P, &st);
        // (the objects' lines don't change: the selection stays)
        for (int i = 0; ok && i < selCount; i++) {
            int e = MS_ObjectEntity(scene, sel[i]);
            MS_EntityId *id = e >= 0 ? MS_PUSH(P->sel, P->selCount, P->selCap) : NULL;
            if (id) *id = scene->entityIds[e];
        }
        goto done;
    }
    if (op->kind == EDIT_ADD) {
        // (in the anchor's file, after its line: its group; the file's own `use` lines decide the wrap)
        const MS_Ref *r = MS_ObjectRef(scene, op->anchor);
        PFile *F = r ? PatchFile(P, r->file) : NULL;
        if (!F || r->line < 1 || r->line > F->lineCount) { Refuse(C, "nothing to place it on"); goto done; }
        if (strchr(op->modelPath, '"')) { Refuse(C, "bad model path"); goto done; }
        const LineSpan *ls = &F->lines[r->line - 1];
        LineOut *o = OutFor(F, r->line);
        if (!o) goto oom;
        char use[256], x[NUMBER_MAX], y[NUMBER_MAX], z[NUMBER_MAX];
        ActiveUse(F, r->line, use, sizeof(use));
        FormatNum(op->pos[0], 4, x, sizeof(x));
        FormatNum(op->pos[1], 4, y, sizeof(y));
        FormatNum(op->pos[2], 4, z, sizeof(z));
        int id = NextId(C);
        SbAdd(&o->text, F->text + ls->start, ls->contentEnd - ls->start);
        if (use[0]) SbStr(&o->text, "\nuse \"default\"");
        SbFmt(&o->text, "\nid %d model \"%s\" %s %s %s origin bottom", id, op->modelPath, x, y, z);
        if (use[0]) SbFmt(&o->text, "\nuse \"%s\"", use);
        if (o->text.oom) goto oom;
        SelAdd(P, (unsigned int)id, 0);
        PatchWhat(P, "added %s after line %s%s%d%s", op->modelPath, LINE_AT(r->file, r->line), use[0] ? " (in use \"default\")" : "");
        ok = true;
        goto done;
    }

    // Group the selection by statement
    StmtSel *ss = NULL;
    int ssCount = 0, models, lights, turnedBoxes;
    if (!GroupSelection(sel, selCount, &ss, &ssCount, &models, &lights, &turnedBoxes)) goto oom;
    if (ssCount == 0) { Refuse(C, "nothing selected"); goto doneSel; }
    if (op->kind == EDIT_MOVE_TO_FILE) {
        ok = MoveToFile(C, P, ss, ssCount, &st);
        goto doneSel;
    }
    if (op->kind == EDIT_GROUP_NEW || op->kind == EDIT_GROUP_MOVE) {
        ok = RegroupLines(C, P, ss, ssCount, &st);
        goto doneSel;
    }
    // (a turn about a pivot takes lights along: they orbit it, LightTurn; a whole group turned as one)
    if ((op->kind == EDIT_SET_ROTATION || (op->kind == EDIT_ROTATE && (!op->hasPivot || op->local))) && lights > 0) {
        Refuse(C, "lights can't be turned (edit a spot light's direction on its line; turned about a pivot they orbit it)");
        goto doneSel;
    }
    bool plain = IsPlainTurn(op), pivots = false;      // (a line's written pivot: turned about it, it moves)
    for (int i = 0; plain && i < selCount && !pivots; i++) {
        int e = MS_ObjectEntity(scene, sel[i]);
        pivots = e >= 0 && scene->entityPivots && scene->entityPivots[e].written && scene->entityPivots[e].form != MS_PIVOT_CENTER;
    }
    if (plain && !pivots && models == 0 && turnedBoxes == 0 && fmod(fabs(op->degrees), 180.0) == 0.0) {
        Refuse(C, "a box turned by 180 degrees is the same box");
        goto doneSel;
    }
    if ((op->kind == EDIT_SCALE || op->kind == EDIT_SIZE) && lights > 0) {
        Refuse(C, "lights can't be %s (only moved)", op->kind == EDIT_SCALE ? "scaled" : "resized");
        goto doneSel;
    }
    if (op->kind == EDIT_SIZE && models > 0) { Refuse(C, "size is for boxes (models: scale)"); goto doneSel; }
    if (op->kind == EDIT_SCALE && !(op->factor[0] > 0.0 && op->factor[1] > 0.0 && op->factor[2] > 0.0)) {
        Refuse(C, "a scale factor must be > 0");
        goto doneSel;
    }
    if (op->kind == EDIT_SIZE && (op->size[0] < 0.0 || op->size[1] < 0.0 || op->size[2] < 0.0 ||
                                  op->size[0] + op->size[1] + op->size[2] == 0.0)) {
        Refuse(C, "size takes sizes >= 0 (0 keeps that axis), at least one > 0");
        goto doneSel;
    }
    if (op->kind == EDIT_ID) {
        ok = IdLines(C, P, ss, ssCount, &st);
        goto doneSel;
    }
    if (op->kind == EDIT_ID_REMOVE) {
        ok = IdRemoveLines(C, P, ss, ssCount, &st);
        goto doneSel;
    }
    if (op->kind == EDIT_PIVOT || op->kind == EDIT_MOVABLE) {
        ok = PivotLines(C, P, ss, ssCount, &st);
        goto doneSel;
    }
    if (op->kind == EDIT_FOG_BANK_SET || op->kind == EDIT_PROBE_SET) {
        ok = FogBankSet(C, P, ss, ssCount, &st);
        goto doneSel;
    }
    if (op->kind == EDIT_VARIANT || op->kind == EDIT_PRESENCE) {
        ok = op->kind == EDIT_VARIANT ? VariantLines(C, P, ss, ssCount, &st) : PresenceLines(C, P, ss, ssCount, &st);
        goto doneSel;
    }

    int splits = 0, extraLines = 0;
    for (int k = 0; k < ssCount; k++) {
        StmtSel *S = &ss[k];
        PFile *F = PatchFile(P, S->file);
        if (!F || S->line < 1 || S->line > F->lineCount) { Refuse(C, "line %s%s%d is not in the file", LINE_AT(S->file, S->line)); goto doneSel; }
        const LineSpan *ls = &F->lines[S->line - 1];
        const char *bad;
        if (!Analyze(&st, F->text + ls->start, ls->contentEnd - ls->start, &bad)) { Refuse(C, "%s", bad); goto doneSel; }
        if (CopyCount(&st) != S->copies) { Refuse(C, "line %s%s%d: the copies don't match the loaded map", LINE_AT(S->file, S->line)); goto doneSel; }
        if (IsTransform(op) && st.kind == ST_BOX && !CornerPrim(st.prim) && !BlockPrim(st.prim)) {
            Refuse(C, "line %s%s%d: %s can't %s (only box, block, shape and barrier lines)", LINE_AT(S->file, S->line), st.prim,
                     op->kind == EDIT_ROTATE || op->kind == EDIT_SET_ROTATION ? "turn" : op->kind == EDIT_SCALE ? "be scaled" : "be resized");
            goto doneSel;
        }
        if ((op->kind == EDIT_MOVE || op->kind == EDIT_DUPLICATE) && st.posCount == 0) {
            Refuse(C, "line %s%s%d: a directional light has no position", LINE_AT(S->file, S->line));
            goto doneSel;
        }
        LineOut *o = OutFor(F, S->line);
        if (!o) goto oomSel;
        // (in a variation: the values its variants write are edited there, docs/variations.md 8.3)
        Stmt view = { 0 };
        unsigned char vw = ViewOf(C, &st, &view, TextFormat("line %s%s%d", LINE_AT(S->file, S->line)));
        if (vw == 2) goto doneSel;
        if (op->variation > 0 && MS_GetVariation(scene) == op->variation && !MS_EntityPresent(scene, S->firstEntity))
            C->absentEdited = true;
        bool edited = EditStatement(C, P, S, vw == 1 ? &view : &st, o);
        if (vw == 1) StmtFree(&view);
        if (!edited) {
            if (!C->refused) Refuse(C, "line %s%s%d: cannot rewrite it", LINE_AT(S->file, S->line));
            goto doneSel;
        }
        int lines = o->deleted ? 0 : 1;
        for (int i = 0; i < o->text.len; i++) lines += o->text.s[i] == '\n';
        if (S->selCopies < S->copies && op->kind != EDIT_DUPLICATE) splits++;
        extraLines += lines - 1;
    }
    // (the pivots of the groups the selection holds whole go with them)
    int converted = 0;
    if (!GroupPivotsFollow(C, P, sel, selCount, &st, &converted)) goto doneSel;
    {
        int objs = 0;
        for (int k = 0; k < ssCount; k++) objs += ss[k].selCopies;
        const char *verb = op->kind == EDIT_MOVE ? "moved" : op->kind == EDIT_ROTATE || op->kind == EDIT_SET_ROTATION ? "turned" :
                           op->kind == EDIT_REMOVE ? "removed" :
                           op->kind == EDIT_SCALE ? "scaled" : op->kind == EDIT_SIZE ? "resized" : "duplicated";
        char amount[8 * NUMBER_MAX + 64] = "";
        if (op->kind == EDIT_MOVE || op->kind == EDIT_DUPLICATE) {
            char a[3][NUMBER_MAX];
            for (int i = 0; i < 3; i++) FormatNum(op->delta[i], 4, a[i], sizeof(a[i]));
            snprintf(amount, sizeof(amount), " by %s %s %s", a[0], a[1], a[2]);
        } else if (op->kind == EDIT_ROTATE && plain) {
            char a[NUMBER_MAX];
            FormatNum(op->degrees, 4, a, sizeof(a));
            snprintf(amount, sizeof(amount), " by %s deg", a);
        } else if (IsTransform(op)) {
            AmountText(op, amount, sizeof(amount));
        }
        PatchWhat(P, "%s %d object%s%s (%s%s%s%d%s%s)%s", verb, objs, objs == 1 ? "" : "s", amount,
                  ssCount == 1 ? "line " : TextFormat("%d lines from line ", ssCount), LINE_AT(ss[0].file, ss[0].line),
                  splits ? ", split" : "", extraLines > 0 ? TextFormat(", +%d line%s", extraLines, extraLines == 1 ? "" : "s")
                  : extraLines < 0 ? TextFormat(", %d line%s", extraLines, extraLines == -1 ? "" : "s") : "",
                  converted ? TextFormat("; %d group%s relative pivot written as the world point it turned to (not a 90 degree "
                                         "step: its bounds change shape)", converted, converted == 1 ? "'s" : "s'") : "");
    }
    ok = true;
    goto doneSel;
oomSel:
    Refuse(C, "out of memory");
doneSel:
    FreeStmtSels(ss, ssCount);
    goto done;
oom:
    Refuse(C, "out of memory");
done:
    StmtFree(&st);
    if (ok && !P->what) ok = Refuse(C, "out of memory");     // (its text could not be made)
    if (ok && C->idsOut) ok = Refuse(C, "no free id is left (ids end at 2147483647): give the line with the largest id a smaller one");
    return ok;
}

// The hunks of P against its files' texts: each file's in line order (a new file: one hunk with its
// whole text). The whole-file hashes are filled in by FSetApply.
static bool MakeHunks(Patch *P, EditStep *step)
{
    for (int f = 0; f < P->fileCount; f++) {
        PFile *F = &P->files[f];
        if (F->create) {
            EditHunk *h = MS_PUSH(step->hunks, step->hunkCount, step->hunkCap);
            if (!h) return false;
            *h = (EditHunk){ .path = MS_StrDup(F->path), .oldText = MS_StrDup(""),
                             .newText = MS_StrNDup(F->createText.s ? F->createText.s : "", (size_t)F->createText.len),
                             .newLen = F->createText.len, .created = true };
            if (!h->path || !h->oldText || !h->newText) return false;
            continue;
        }
        if (F->outCount > 1) qsort(F->outs, (size_t)F->outCount, sizeof(LineOut), CompareOuts);
        // the line break of the file (for lines added after its last line)
        const char *brk = LineBreak(F);
        for (int i = 0; i < F->outCount; i++) {
            const LineOut *o = &F->outs[i];
            const LineSpan *ls = &F->lines[o->line - 1];
            const char *eol = ls->end > ls->contentEnd ? F->text + ls->contentEnd : brk;
            int eolLen = ls->end > ls->contentEnd ? ls->end - ls->contentEnd : (int)strlen(brk);
            bool last = ls->end == ls->contentEnd;      // no line break after it (end of file)
            StrBuf nb = { 0 };
            if (!o->deleted) {
                int p = 0;
                for (int j = 0; j <= o->text.len; j++) {
                    if (j < o->text.len && o->text.s[j] != '\n') continue;
                    SbAdd(&nb, o->text.s + p, j - p);
                    if (j < o->text.len || !last) SbAdd(&nb, eol, eolLen);
                    p = j + 1;
                }
            }
            EditHunk *h = MS_PUSH(step->hunks, step->hunkCount, step->hunkCap);
            char *old = MS_StrNDup(F->text + ls->start, (size_t)(ls->end - ls->start));
            char *path = MS_StrDup(F->path);
            if (!h || !old || !path || nb.oom) { free(old); free(path); free(nb.s); return false; }
            *h = (EditHunk){ .path = path, .offset = ls->start, .oldText = old, .newText = nb.s ? nb.s : MS_StrDup(""),
                             .oldLen = ls->end - ls->start, .newLen = nb.len };
            if (!h->newText) return false;
        }
    }
    return true;
}

// text with the step's hunks of file `path` applied (inverse: undone; the hunks are in ascending order)
static char *ApplyHunks(const char *text, int size, const EditStep *step, const char *path, bool inverse, int *outSize)
{
    StrBuf b = { 0 };
    int p = 0, shift = 0;
    for (int i = 0; i < step->hunkCount; i++) {
        const EditHunk *h = &step->hunks[i];
        if (strcmp(h->path, path) != 0) continue;
        int at = inverse ? h->offset + shift : h->offset;
        int fromLen = inverse ? h->newLen : h->oldLen;
        const char *from = inverse ? h->newText : h->oldText, *to = inverse ? h->oldText : h->newText;
        int toLen = inverse ? h->oldLen : h->newLen;
        if (at < p || at + fromLen > size || memcmp(text + at, from, (size_t)fromLen) != 0) { free(b.s); return NULL; }
        SbAdd(&b, text + p, at - p);
        SbAdd(&b, to, toLen);
        p = at + fromLen;
        shift += h->newLen - h->oldLen;
    }
    SbAdd(&b, text + p, size - p);
    if (b.oom) { free(b.s); return NULL; }
    if (!b.s) b.s = MS_StrDup("");
    *outSize = b.len;
    return b.s;
}

// #endregion

// ======================================================================================
// #region File sets: the map's texts by path, as an edit reads and writes them
// ======================================================================================

// One map-text file's text: owned, or borrowed from the working copy or another set (which must
// outlive this one). gone: the set doesn't have the file (an undone move-to-file's new part)
typedef struct {
    char *path;             // package-relative (heap)
    char *text;
    int size;
    bool owned, gone;
} FText;

// The map's texts: v[0] is the main map file
typedef struct {
    FText *v;
    int n, cap;
} FSet;

static void FSetFree(FSet *s)
{
    for (int i = 0; i < s->n; i++) {
        free(s->v[i].path);
        if (s->v[i].owned) free(s->v[i].text);
    }
    free(s->v);
    memset(s, 0, sizeof(*s));
}

static int FSetFind(const FSet *s, const char *path)
{
    for (int i = 0; i < s->n; i++) if (strcmp(s->v[i].path, path) == 0) return i;
    return -1;
}

static bool FSetAdd(FSet *s, const char *path, char *text, int size, bool owned)
{
    FText *t = MS_PUSH(s->v, s->n, s->cap);
    char *p = MS_StrDup(path);
    if (!t || !p) {
        free(p);
        if (owned) free(text);
        return MS_SetError("out of memory");
    }
    *t = (FText){ p, text, size, owned, false };
    return true;
}

// The working copy's texts (borrowed)
static bool FSetFromWork(const MapEditor *E, FSet *s)
{
    for (int i = 0; i < E->fileCount; i++)
        if (E->files[i].text && !FSetAdd(s, E->files[i].path, E->files[i].text, E->files[i].size, false)) return false;
    return true;
}

// The full path of a package-relative map-text path: the scene's own path for the main file (heap)
static char *MapTextFullPath(const char *path)
{
    const MS_MapFile *m = MS_MapFileAt(scene, 0);
    if (m && strcmp(m->path, path) == 0) return MS_StrDup(scene->path);
    return MonoStrf("%s%s", scene->root, path);
}

// The scene's map-text files as they are on disk, each of which must still be the loaded one (owned).
// False with the reason in MS_LastError().
static bool FSetFromDisk(FSet *s)
{
    for (int i = 0; i < MS_MapFileCount(scene); i++) {
        const MS_MapFile *m = MS_MapFileAt(scene, i);
        char *full = MapTextFullPath(m->path);
        int size = 0;
        char *disk = full ? ReadFileBytes(full, &size) : NULL;
        if (!disk) {
            MS_SetError("cannot read %s", full ? full : m->path);
            free(full);
            return false;
        }
        if (Fnv1a64(disk, size) != m->hash) {
            free(disk);
            MS_SetError("the map on disk changed since it was loaded (%s; a request? another editor?): wait for the reload",
                        full);
            free(full);
            return false;
        }
        free(full);
        if (!FSetAdd(s, m->path, disk, size, true)) return false;
    }
    return true;
}

// b = a with the step's hunks applied (inverse: undone), the untouched files borrowed from a. fill:
// the step was just made, its hunks get the whole-file hashes; else each file must hash to what the
// step found (left) and give what it left (found). False: "does not apply" or out of memory
// (MS_LastError()).
static bool FSetApply(const FSet *a, EditStep *step, bool inverse, bool fill, FSet *b)
{
    for (int i = 0; i < a->n; i++)
        if (!a->v[i].gone && !FSetAdd(b, a->v[i].path, a->v[i].text, a->v[i].size, false)) return false;
    for (int i = 0; i < step->hunkCount; i++) {
        EditHunk *h = &step->hunks[i];
        if (i > 0 && strcmp(step->hunks[i - 1].path, h->path) == 0) continue;     // (one file's hunks: once)
        int k = FSetFind(b, h->path);
        if (h->created && inverse) {
            // (the file goes from the set; a file on disk stays as it is)
            if (k >= 0 && Fnv1a64(b->v[k].text, b->v[k].size) != h->fileAfter) return MS_SetError("the edit does not apply to %s any more", h->path);
            if (k >= 0) b->v[k].gone = true;
            continue;
        }
        if (k < 0 && !h->created) return MS_SetError("the map has no file %s any more", h->path);
        if (k >= 0 && h->created) {
            // (a new part made again that is still there with its text: nothing to do)
            if (Fnv1a64(b->v[k].text, b->v[k].size) == h->fileAfter && !fill) continue;
            return MS_SetError("%s is there already", h->path);
        }
        const char *base = k >= 0 ? b->v[k].text : "";
        int baseSize = k >= 0 ? b->v[k].size : 0;
        unsigned long long baseHash = Fnv1a64(base, baseSize);
        if (!fill && !h->created && baseHash != (inverse ? h->fileAfter : h->fileBefore))
            return MS_SetError("the edit does not apply to %s any more", h->path);
        int size;
        char *text = ApplyHunks(base, baseSize, step, h->path, inverse, &size);
        if (!text) return MS_SetError("the edit does not apply to %s any more", h->path);
        unsigned long long hash = Fnv1a64(text, size);
        if (fill) {
            for (int j = i; j < step->hunkCount && strcmp(step->hunks[j].path, h->path) == 0; j++) {
                step->hunks[j].fileBefore = h->created ? 0 : baseHash;
                step->hunks[j].fileAfter = hash;
            }
        } else if (hash != (inverse ? h->fileBefore : h->fileAfter)) {
            free(text);
            return MS_SetError("the edit does not apply to %s any more", h->path);
        }
        if (k < 0 && !FSetAdd(b, h->path, text, size, true)) return false;
        if (k >= 0) b->v[k] = (FText){ b->v[k].path, text, size, true, false };
    }
    return true;
}

// b's texts differ from a's (a file changed, came or went)
static bool FSetDiffers(const FSet *a, const FSet *b)
{
    for (int i = 0; i < b->n; i++) {
        int k = FSetFind(a, b->v[i].path);
        if (b->v[i].gone) { if (k >= 0 && !a->v[k].gone) return true; continue; }
        if (k < 0 || a->v[k].gone || a->v[k].size != b->v[i].size || memcmp(a->v[k].text, b->v[i].text, (size_t)b->v[i].size) != 0)
            return true;
    }
    return false;
}

// The scene becomes the parse of the set's texts (MS_EditSetText; the files it has not, read from disk)
static MS_ReloadResult FSetLive(const FSet *s, MS_EditStats *stats)
{
    MS_MapFileText *t = malloc(sizeof(MS_MapFileText) * (s->n > 0 ? (size_t)s->n : 1));
    if (!t) { MS_SetError("out of memory"); return MS_RELOAD_FAILED; }
    int n = 0;
    for (int i = 0; i < s->n; i++)
        if (!s->v[i].gone) t[n++] = (MS_MapFileText){ s->v[i].path, s->v[i].text, s->v[i].size };
    MS_ReloadResult r = MS_EditSetText(scene, t, n, stats);
    free(t);
    return r;
}

// Writes the files of b that differ from a over the files on disk (a new part: its folder made
// first) and reloads the map; on a failed write or reload the files written go back to a's texts
// (a new part stays on disk: nothing is deleted). False with the reason in MS_LastError().
static bool FSetWriteAndReload(const FSet *a, const FSet *b)
{
    int *written = malloc(sizeof(int) * (b->n > 0 ? (size_t)b->n : 1)), count = 0;
    if (!written) return MS_SetError("out of memory");
    char *failed = NULL;
    for (int i = 0; i < b->n && !failed; i++) {
        const FText *t = &b->v[i];
        int k = FSetFind(a, t->path);
        if (t->gone || (k >= 0 && a->v[k].size == t->size && memcmp(a->v[k].text, t->text, (size_t)t->size) == 0)) continue;
        char *full = MapTextFullPath(t->path);
        if (!full) { failed = MS_StrDup("out of memory"); break; }
        if (k < 0) MakeDirectory(GetDirectoryPath(full));
        if (WriteFileBytes(full, t->text, t->size)) written[count++] = i;
        else failed = MonoStrf("cannot write %s", full);
        free(full);
    }
    bool ok = !failed && MS_Reload(scene, NULL) == MS_RELOADED;
    if (!ok) {
        // (a failed reload's reason is kept: the reload of the restored files clears the last error)
        char *why = failed ? failed : MS_StrDup(MS_LastError());
        for (int w = 0; w < count; w++) {
            int k = FSetFind(a, b->v[written[w]].path);
            char *full = k >= 0 ? MapTextFullPath(a->v[k].path) : NULL;
            if (full) WriteFileBytes(full, a->v[k].text, a->v[k].size);
            free(full);
        }
        if (count > 0) MS_Reload(scene, NULL);
        if (failed) MS_SetError("%s", why);
        else MS_SetError("the edit would break the map, reverted: %s", why ? why : "out of memory");
        free(why);
    }
    free(written);
    return ok;
}

// The working copy's file for this path, NULL if none
static MapEditFile *WorkFile(const MapEditor *E, const char *path)
{
    for (int i = 0; i < E->fileCount; i++) if (strcmp(E->files[i].path, path) == 0) return &E->files[i];
    return NULL;
}

// The working copy takes the set's texts (the owned ones move over, the borrowed ones are copied
// unless they are the working copy's own); a file the set has not any more leaves it (text NULL).
// False: out of memory (the working copy then holds what was taken so far: the caller fails the edit).
static bool CommitWork(MapEditor *E, FSet *s)
{
    for (int i = 0; i < E->fileCount; i++) {
        MapEditFile *W = &E->files[i];
        int k = FSetFind(s, W->path);
        if (W->text && (k < 0 || s->v[k].gone)) { free(W->text); W->text = NULL; W->size = 0; }
    }
    for (int i = 0; i < s->n; i++) {
        FText *t = &s->v[i];
        if (t->gone) continue;
        MapEditFile *W = WorkFile(E, t->path);
        if (W && W->text == t->text) continue;
        char *text = t->owned ? t->text : MS_StrNDup(t->text, (size_t)t->size);
        if (!text) return MS_SetError("out of memory");
        if (!W) {
            char *path = MS_StrDup(t->path);
            if (!path || !(W = MS_PUSH(E->files, E->fileCount, E->fileCap))) {
                free(path);
                if (!t->owned) free(text);
                return MS_SetError("out of memory");
            }
            *W = (MapEditFile){ .path = path };
        }
        if (t->owned) t->owned = false;     // (moved over)
        free(W->text);
        W->text = text;
        W->size = t->size;
        W->hash = Fnv1a64(text, t->size);
        t->text = text;
    }
    return true;
}

// The step's hunks become, per file, the bytes between the common head and tail of a's and b's text
// (a file only b has: created), with the whole-file hashes
static bool StepFromSets(EditStep *step, const FSet *a, const FSet *b)
{
    for (int i = 0; i < step->hunkCount; i++) {
        free(step->hunks[i].path);
        free(step->hunks[i].oldText);
        free(step->hunks[i].newText);
    }
    step->hunkCount = 0;
    for (int i = 0; i < b->n; i++) {
        const FText *t = &b->v[i];
        int k = FSetFind(a, t->path);
        bool had = k >= 0 && !a->v[k].gone;
        if (t->gone) {
            if (had) return MS_SetError("an edit can't remove a map-text file");
            continue;
        }
        const char *before = had ? a->v[k].text : "";
        int beforeSize = had ? a->v[k].size : 0;
        if (had && beforeSize == t->size && memcmp(before, t->text, (size_t)t->size) == 0) continue;
        int head = 0, tail = 0;
        while (head < beforeSize && head < t->size && before[head] == t->text[head]) head++;
        while (tail < beforeSize - head && tail < t->size - head && before[beforeSize - 1 - tail] == t->text[t->size - 1 - tail]) tail++;
        EditHunk *h = MS_PUSH(step->hunks, step->hunkCount, step->hunkCap);
        if (!h) return MS_SetError("out of memory");
        *h = (EditHunk){ .path = MS_StrDup(t->path), .offset = had ? head : 0,
                         .oldText = MS_StrNDup(before + head, (size_t)(had ? beforeSize - head - tail : 0)),
                         .newText = MS_StrNDup(t->text + (had ? head : 0), (size_t)(had ? t->size - head - tail : t->size)),
                         .oldLen = had ? beforeSize - head - tail : 0, .newLen = had ? t->size - head - tail : t->size,
                         .fileBefore = had ? Fnv1a64(before, beforeSize) : 0, .fileAfter = Fnv1a64(t->text, t->size),
                         .created = !had };
        if (!h->path || !h->oldText || !h->newText) return MS_SetError("out of memory");
    }
    return true;
}

// A patch over the set's texts: one file per scene file (the scene shows the set). False: a file is
// missing (MS_LastError()) or out of memory
static bool PatchFromSet(Patch *P, const FSet *s)
{
    for (int i = 0; i < MS_MapFileCount(scene); i++) {
        const MS_MapFile *m = MS_MapFileAt(scene, i);
        int k = FSetFind(s, m->path);
        if (k < 0 || s->v[k].gone) return MS_SetError("the working copy has no %s (reload the map)", m->path);
        PFile *F = MS_PUSH(P->files, P->fileCount, P->fileCap);
        if (!F) return MS_SetError("out of memory");
        *F = (PFile){ .path = s->v[k].path, .scene = i, .text = s->v[k].text, .size = s->v[k].size };
    }
    return true;
}

// #endregion

// ======================================================================================
// #region Self-check of move-to-file: the map before and after, object by object
// ======================================================================================

// One entity as the self-check compares it: its id, kind, what and where it is (geom), its
// material(s) by name (look) and its group by name (group). dropped: the edit is expected to remove
// it (group-delete; SnapExpect)
typedef struct {
    MS_EntityId id;
    int kind;
    unsigned long long geom, look, group;
    unsigned long long pivot;   // its pivot (written or not, form, signs, point) and whether its line is `movable`
    bool dropped;
} SnapEntity;

// One group (record) as the self-check compares it: its name, id and written pivot (the point only for
// `pivot x y z`: a relative one's point follows the bounds). idAny: expected to get a new id (any one no
// group had); isNew: expected in the map after only (group-new, group-duplicate); dropped: expected gone
typedef struct {
    unsigned long long name;
    int id;
    unsigned char form;
    signed char sign[3];
    Vector3 point;
    bool idAny, isNew, dropped;
} SnapGroup;

typedef struct {
    SnapEntity *v;
    int n;
    unsigned long long paint;   // every paint entry (material, entity, faces / slot, rectangle, filter, what it hit)
    int paintCount;
    unsigned long long newGroup;    // entities only the map after has are expected in this group (group-duplicate;
    bool allowNew;                  // SnapExpect)
    SnapGroup *g;                   // the groups (one per name), and the ones SnapExpect expects new
    int gn, gCap;
} Snapshot;

static unsigned long long HashBytes(unsigned long long h, const void *p, size_t n)
{
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
    return h;
}

static unsigned long long HashName(unsigned long long h, const char *s)
{
    return s ? HashBytes(h, s, strlen(s) + 1) : HashBytes(h, "\1", 1);
}

static int CompareSnap(const void *a, const void *b)
{
    const SnapEntity *x = a, *y = b;
    if (x->id.stmt != y->id.stmt) return x->id.stmt < y->id.stmt ? -1 : 1;
    return (x->id.index > y->id.index) - (x->id.index < y->id.index);
}

static const char *MaterialName(int m) { return m >= 0 && m < scene->materialCount ? scene->materials[m].name : NULL; }

// dropGroup: entities of the group with this name, and their paint entries, are left out of the paint
// hash (the map before a group-delete); NULL: none
static bool TakeSnapshot(Snapshot *S, const char *dropGroup)
{
    S->n = scene->entityCount;
    S->v = malloc(sizeof(SnapEntity) * (S->n > 0 ? (size_t)S->n : 1));
    if (!S->v) return MS_SetError("out of memory");
    for (int e = 0; e < S->n; e++) {
        MS_ObjRef o = scene->entityObjects[e];
        const MS_Ref *r = MS_ObjectRef(scene, o);
        unsigned long long g = FNV_OFFSET, l = FNV_OFFSET;
        if (o.kind == MS_OBJ_BOX) {
            g = HashBytes(g, &scene->boxes[o.index], sizeof(BoundingBox));
            if (scene->boxTurned && scene->boxTurned[o.index] >= 0)
                g = HashBytes(g, &scene->turnedBoxes[scene->boxTurned[o.index]], sizeof(MS_TurnedBox));
        } else if (o.kind == MS_OBJ_MODEL) {
            const MS_ModelInstance *m = &scene->models[o.index];
            g = HashName(g, scene->modelFiles[m->file].path);
            g = HashBytes(g, &m->position, sizeof(Vector3));
            g = HashBytes(g, &m->rotationDeg, sizeof(Vector3));
            g = HashBytes(g, &m->scale, sizeof(Vector3));
            g = HashBytes(g, &m->origin, sizeof(m->origin));
            g = HashBytes(g, &m->collide, sizeof(m->collide));
            g = HashBytes(g, &m->castShadow, sizeof(m->castShadow));
            for (int k = 0; k < m->slotCount; k++) {
                const MS_SlotMaterial *sm = &scene->modelSlots[m->slotFirst + k];
                l = HashBytes(l, &sm->slot, sizeof(sm->slot));
                l = HashName(l, MaterialName(sm->material));
            }
        } else if (o.kind == MS_OBJ_LIGHT) {
            const MS_LightDef *L = &scene->lights[o.index];
            const R3D_Light *q = &L->light;
            g = HashBytes(g, &q->position, sizeof(Vector3));
            g = HashBytes(g, &q->direction, sizeof(Vector3));
            g = HashBytes(g, &q->color, sizeof(Color));
            float f[7] = { q->energy, q->specular, q->range, q->falloff, q->innerCutOff, q->outerCutOff, q->fogEnergy };
            g = HashBytes(g, f, sizeof(f));
            g = HashBytes(g, &q->type, sizeof(q->type));
            g = HashBytes(g, &L->shadow, sizeof(L->shadow));
            float bias[2] = { L->depthBias, L->slopeBias };
            g = HashBytes(g, bias, sizeof(bias));
            g = HashBytes(g, &L->clip, sizeof(L->clip));
            if (L->clip) g = HashBytes(g, &L->clipBox, sizeof(BoundingBox));
        } else if (o.kind == MS_OBJ_BARRIER) {
            const MS_Barrier *b = &scene->barriers[o.index];
            g = HashBytes(g, &b->box, sizeof(BoundingBox));
            g = HashBytes(g, &b->turned, sizeof(b->turned));
            if (b->turned) g = HashBytes(g, &b->shape, sizeof(MS_TurnedBox));
        } else if (o.kind == MS_OBJ_SHAPE) {
            const MS_Shape *sh = &scene->shapes[o.index];
            g = HashBytes(g, &sh->kind, sizeof(sh->kind));
            g = HashBytes(g, &sh->box, sizeof(BoundingBox));
            g = HashBytes(g, &sh->turned, sizeof(sh->turned));
            g = HashBytes(g, &sh->shape, sizeof(MS_TurnedBox));
        } else if (o.kind == MS_OBJ_FOG_BANK) g = HashBytes(g, &scene->fogBanks[o.index], offsetof(MS_FogBank, ref));
        else if (o.kind == MS_OBJ_PROBE) g = HashBytes(g, &scene->probes[o.index], offsetof(MS_Probe, ref));
        l = HashName(l, r ? MaterialName(r->material) : NULL);
        const char *group = r && r->group >= 0 && r->group < scene->groupCount ? scene->groups[r->group] : NULL;
        // (the pivot field by field: the struct's padding is not compared)
        unsigned long long pv = FNV_OFFSET;
        if (scene->entityPivots) {
            const MS_Pivot *q = &scene->entityPivots[e];
            int m = scene->entityMovables[e];
            bool movable = m >= 0 && m < scene->movableCount && scene->movables[m].group < 0;
            pv = HashBytes(pv, &q->point, sizeof(Vector3));
            pv = HashBytes(pv, &q->written, sizeof(q->written));
            pv = HashBytes(pv, &q->form, sizeof(q->form));
            pv = HashBytes(pv, q->sign, sizeof(q->sign));
            pv = HashBytes(pv, &movable, sizeof(movable));
        }
        S->v[e] = (SnapEntity){ scene->entityIds[e], (int)o.kind, g, l, HashName(FNV_OFFSET, group), pv,
                                dropGroup && group && strcmp(group, dropGroup) == 0 };
    }
    // The groups: name, id, written pivot
    S->gn = 0;
    for (int k = 0; k < scene->groupRecordCount; k++) {
        const MS_Group *G = &scene->groupRecords[k];
        SnapGroup *sg = MS_PUSH(S->g, S->gn, S->gCap);
        if (!sg) return MS_SetError("out of memory");
        *sg = (SnapGroup){ .name = HashName(FNV_OFFSET, G->name), .id = G->id, .form = G->pivot.form,
                           .sign = { G->pivot.sign[0], G->pivot.sign[1], G->pivot.sign[2] },
                           .point = G->pivot.form == MS_PIVOT_POINT ? G->pivot.point : (Vector3){ 0 },
                           .dropped = dropGroup && strcmp(G->name, dropGroup) == 0 };
    }
    if (S->n > 1) qsort(S->v, (size_t)S->n, sizeof(SnapEntity), CompareSnap);
    unsigned long long p = FNV_OFFSET;
    S->paintCount = 0;
    for (int i = 0; i < MS_PaintEntryCount(scene); i++) {
        const MS_PaintEntry *pe = MS_PaintEntryAt(scene, i);
        if (dropGroup) {
            int pent = MS_FindEntity(scene, pe->entity);
            const MS_Ref *pr = pent >= 0 ? MS_ObjectRef(scene, scene->entityObjects[pent]) : NULL;
            if (pr && pr->group >= 0 && pr->group < scene->groupCount && strcmp(scene->groups[pr->group], dropGroup) == 0) continue;
        }
        S->paintCount++;
        p = HashName(p, MaterialName(pe->material));
        p = HashBytes(p, &pe->entity, sizeof(pe->entity));
        int v[6] = { pe->faces, pe->slot, pe->x, pe->y, pe->w, pe->h };
        p = HashBytes(p, v, sizeof(v));
        p = HashBytes(p, &pe->nearest, sizeof(pe->nearest));
        int hit = pe->obj.kind == MS_OBJ_NONE ? -1 : MS_ObjectEntity(scene, pe->obj);
        MS_EntityId hid = hit >= 0 ? scene->entityIds[hit] : (MS_EntityId){ 0, -1 };
        p = HashBytes(p, &hid, sizeof(hid));
    }
    S->paint = p;
    return true;
}

// "12:0" / "a7d95ba7:0" (the way --dump-entities and the HUD write it)
static const char *IdText(MS_EntityId id)
{
    return MS_ENTITY_EXPLICIT(id) ? TextFormat("%u:%d", id.stmt, id.index) : TextFormat("%08x:%d", id.stmt, id.index);
}

// The first difference between the map before (a) and after (b), NULL when there is none (a
// TextFormat string)
static const char *SnapshotDiff(const Snapshot *a, const Snapshot *b)
{
    static const char *const KIND[] = { "object", "box", "model", "light", "barrier", "shape", "fogbank", "probe" };
    for (int i = 0, j = 0; i < a->n || j < b->n; ) {
        if (i < a->n && a->v[i].dropped) {
            // (expected gone: an entity of the same id after it is no match)
            if (j < b->n && CompareSnap(&a->v[i], &b->v[j]) == 0)
                return TextFormat("entity %s (%s) would still be there", IdText(a->v[i].id), KIND[a->v[i].kind % 7]);
            i++;
            continue;
        }
        int c = i >= a->n ? 1 : j >= b->n ? -1 : CompareSnap(&a->v[i], &b->v[j]);
        if (c > 0 && a->allowNew && b->v[j].group == a->newGroup) { j++; continue; }     // (a copy, as expected)
        if (c < 0) return TextFormat("entity %s (%s) would be gone", IdText(a->v[i].id), KIND[a->v[i].kind % 7]);
        if (c > 0) return TextFormat("entity %s (%s) would be new", IdText(b->v[j].id), KIND[b->v[j].kind % 7]);
        if (a->v[i].kind != b->v[j].kind) return TextFormat("entity %s would be another kind of object", IdText(a->v[i].id));
        if (a->v[i].geom != b->v[j].geom) return TextFormat("entity %s (%s) would change its shape or place", IdText(a->v[i].id), KIND[a->v[i].kind % 7]);
        if (a->v[i].look != b->v[j].look || a->v[i].group != b->v[j].group)
            return TextFormat("entity %s (%s) would get another material or group", IdText(a->v[i].id), KIND[a->v[i].kind % 7]);
        if (a->v[i].pivot != b->v[j].pivot)
            return TextFormat("entity %s (%s) would get another pivot or movable", IdText(a->v[i].id), KIND[a->v[i].kind % 7]);
        i++;
        j++;
    }
    if (a->paintCount != b->paintCount || a->paint != b->paint) return "the paint entries would change";
    // The groups: each one there before (by its name, after a rename its new one) keeps its id and pivot,
    // or has the ones expected; one may be gone only when it had no object left (the entities above
    // say where they went); a group only the map after has must be the one expected new
    for (int k = 0; k < a->gn; k++) {
        const SnapGroup *x = &a->g[k];
        const SnapGroup *y = NULL;
        for (int m = 0; m < b->gn && !y; m++) if (b->g[m].name == x->name) y = &b->g[m];
        if (x->dropped || x->isNew) {
            if (x->dropped && y) return "a deleted group would still be there";
            if (x->isNew && !y) return "the new group would not be there";
            if (!x->isNew) continue;
        }
        if (!y) continue;
        bool idOk = x->idAny ? y->id > 0 : y->id == x->id;
        for (int m = 0; idOk && x->idAny && m < a->gn; m++) idOk = a->g[m].isNew || a->g[m].id != y->id;
        if (!idOk) return "a group would lose or change its id (the group line that would go holds it: remove it first with group-id \"<name>\" remove)";
        if (y->form != x->form || memcmp(y->sign, x->sign, 3) != 0 || fabsf(y->point.x - x->point.x) > 1e-4f ||
            fabsf(y->point.y - x->point.y) > 1e-4f || fabsf(y->point.z - x->point.z) > 1e-4f)
            return "a group would lose or change its pivot (the group line that would go holds it: remove it first with group-pivot \"<name>\" remove)";
    }
    for (int m = 0; m < b->gn; m++) {
        bool known = false;
        for (int k = 0; k < a->gn && !known; k++) known = a->g[k].name == b->g[m].name;
        if (!known) return "a group would be new";
    }
    return NULL;
}

// The map before a group op (a) becomes what the map after it must be (docs/editor-tools.md 3.2): rename:
// the group's entities in the new group; new / move: the moved entities (moved[], sorted like a's) in
// the target group; delete: the group's entities dropped (TakeSnapshot left their paint out);
// duplicate: new entities allowed in the new group. Other ops: a stays as it is.
static void SnapExpect(Snapshot *a, const EditOp *op, MS_EntityId *moved, int movedCount)
{
    if (!IsGroupOp(op)) return;
    unsigned long long from = HashName(FNV_OFFSET, op->groupName), to = HashName(FNV_OFFSET, op->groupNew);
    // The groups' ids and pivots: a rename keeps them under the new name; group-pivot / group-id set them;
    // group-new makes a group without either; group-duplicate one with the source's pivot shifted and, when
    // the source has an id, a new one (docs/movable-objects.md 8)
    SnapGroup *src = NULL;
    for (int k = 0; k < a->gn; k++) {
        SnapGroup *g = &a->g[k];
        if (g->name != from) continue;
        src = g;
        if (op->kind == EDIT_GROUP_RENAME) g->name = to;
        else if (op->kind == EDIT_GROUP_ID) {
            g->id = op->id > 0 ? op->id : op->id < 0 ? 0 : g->id;
            g->idAny = op->id == 0;
        } else if (op->kind == EDIT_GROUP_PIVOT) {
            g->idAny = g->id == 0 && op->pivotForm != MS_PIVOT_DEFAULT;
            g->form = op->pivotForm;
            memcpy(g->sign, op->pivotSign, 3);
            g->point = op->pivotForm == MS_PIVOT_POINT ? (Vector3){ (float)op->pivot[0], (float)op->pivot[1], (float)op->pivot[2] }
                                                         : (Vector3){ 0 };
        }
    }
    if (op->kind == EDIT_GROUP_NEW || (op->kind == EDIT_GROUP_DUPLICATE && src)) {
        SnapGroup n = { .name = to, .isNew = true };
        if (op->kind == EDIT_GROUP_DUPLICATE) {
            n.idAny = src->id > 0;
            n.form = src->form;
            memcpy(n.sign, src->sign, 3);
            if (n.form == MS_PIVOT_POINT)
                n.point = (Vector3){ src->point.x + (float)op->delta[0], src->point.y + (float)op->delta[1], src->point.z + (float)op->delta[2] };
        }
        SnapGroup *slot = MS_PUSH(a->g, a->gn, a->gCap);
        if (slot) *slot = n;    // (out of memory: the check then names the new group)
    }
    if (op->kind == EDIT_GROUP_RENAME)
        for (int i = 0; i < a->n; i++) { if (a->v[i].group == from) a->v[i].group = to; }
    else if (op->kind == EDIT_GROUP_NEW || op->kind == EDIT_GROUP_MOVE) {
        unsigned long long into = op->kind == EDIT_GROUP_NEW ? to : from;
        SnapEntity *m = malloc(sizeof(SnapEntity) * (size_t)(movedCount > 0 ? movedCount : 1));
        if (!m) return;     // (out of memory: the check then names the first moved entity)
        for (int i = 0; i < movedCount; i++) m[i] = (SnapEntity){ .id = moved[i] };
        if (movedCount > 1) qsort(m, (size_t)movedCount, sizeof(SnapEntity), CompareSnap);
        for (int i = 0; i < a->n; i++)
            if (bsearch(&a->v[i], m, (size_t)movedCount, sizeof(SnapEntity), CompareSnap)) a->v[i].group = into;
        free(m);
    } else if (op->kind == EDIT_GROUP_DUPLICATE) {
        a->allowNew = true;
        a->newGroup = to;
    }
}

// The self-check of EDIT_PIVOT / EDIT_MOVABLE, with the edited text loaded: every object of the patch's
// selection (the edited lines' objects, by their ids) has the pivot form and signs (or the `movable`
// flag) the op wrote. Other ops pass. On a difference the texts before go back (live: set0; written:
// set1 -> set0) and false is returned with the reason in MS_LastError()
static bool PivotSelfCheck(const EditOp *op, const Patch *P, const FSet *set0, const FSet *set1)
{
    if (op->kind != EDIT_PIVOT && op->kind != EDIT_MOVABLE) return true;
    const char *bad = NULL;
    for (int i = 0; i < P->selCount && !bad; i++) {
        int e = MS_FindEntity(scene, P->sel[i]);
        if (e < 0 || !scene->entityPivots || !scene->entityMovables) { bad = "an edited object is gone"; break; }
        const MS_Pivot *pv = &scene->entityPivots[e];
        int m = scene->entityMovables[e];
        bool movable = m >= 0 && m < scene->movableCount && scene->movables[m].group < 0;
        if (op->kind == EDIT_PIVOT && (pv->form != op->pivotForm || memcmp(pv->sign, op->pivotSign, 3) != 0))
            bad = TextFormat("entity %s would get another pivot (%s)", IdText(P->sel[i]), MsgNameOr(MS_PivotFormName((MS_PivotForm)pv->form)));
        else if (op->kind == EDIT_MOVABLE && movable != op->movable)
            bad = TextFormat("entity %s would %sbe movable", IdText(P->sel[i]), movable ? "" : "not ");
    }
    if (!bad) return true;
    char *why = MS_StrDup(bad);
    MS_EditStats stats;
    if (set1 ? !FSetWriteAndReload(set1, set0) : FSetLive(set0, &stats) != MS_RELOADED)
        TraceLog(LOG_WARNING, "monolith: %s: the map could not be put back: %s", op->kind == EDIT_PIVOT ? "pivot" : "movable", MS_LastError());
    MS_SetError("%s refused (self-check): %s", op->kind == EDIT_PIVOT ? "pivot" : "movable", why ? why : "out of memory");
    free(why);
    return false;
}

// What a variation op's self-check compares (VarSelfCheck): the map's variations before the edit
typedef struct { int count, number, env, swaps; } VarBefore;

static VarBefore VarBeforeOf(const EditOp *op)
{
    VarBefore b = { MS_VariationCount(scene), -1, 0, 0 };
    if (op->kind >= EDIT_VARIANT && op->kind <= EDIT_IN_MATERIAL && op->varName) b.number = MS_FindVariation(scene, op->varName);
    if (b.number >= 0 && scene->variations) {
        b.env = scene->variations[b.number].envKeys;
        b.swaps = scene->variations[b.number].swaps;
    }
    return b;
}

// The variations named in a presence list (op->varText: "winter" "night") include variation u or one it is
// inside (its chain up to 0)
static bool PresenceNames(const EditOp *op, int u)
{
    Stmt ns = { .text = op->varText ? op->varText : "", .len = op->varText ? (int)strlen(op->varText) : 0 };
    bool hit = false;
    if (Tokenize(&ns))
        for (int i = 0; i < ns.all && !hit; i++)
            for (int c = u; c >= 0 && !hit; c = c > 0 ? scene->variations[c].parent : -1) hit = TokNames(&ns, i, c);
    StmtFree(&ns);
    return hit;
}

// A variant op sets something (numbers, a key, a `no <key>`), not only drops (`-<key>`)
static bool VariantSets(const EditOp *op)
{
    Stmt ks = { .text = op->varText ? op->varText : "", .len = op->varText ? (int)strlen(op->varText) : 0 };
    VarEntry *x = NULL;
    int n = 0;
    bool sets = false;
    if (!op->varRemove && Tokenize(&ks) && VarEntries(&ks, 0, ks.all, &x, &n))
        for (int i = 0; i < n && !sets; i++) sets = x[i].key < 0 || x[i].no || ks.text[ks.tok[x[i].key].s] != '-';
    free(x);
    StmtFree(&ks);
    return sets;
}

// The self-check of the variation ops, with the edited text loaded in the variation on screen: a variant
// makes its objects differ in that variation (MS_EntityVaries); a presence prefix leaves each object
// there or out as the list says for the variation on screen (MS_EntityPresent); variation-add, -rename,
// -remove give the list of variations expected; in-env / in-swap the variation's count of them. Other ops
// pass. On a difference the texts before go back (live: set0; written: set1 -> set0) and false is
// returned with the reason in MS_LastError()
static bool VarSelfCheck(const EditOp *op, const Ctx *C, const Patch *P, const VarBefore *b, const FSet *set0, const FSet *set1)
{
    if (op->kind < EDIT_VARIANT || op->kind > EDIT_IN_MATERIAL) return true;
    const char *bad = NULL, *name = op->varName ? op->varName : "";
    int v = MS_FindVariation(scene, name), u = MS_GetVariation(scene);
    const MS_Variation *V = v >= 0 && scene->variations ? &scene->variations[v] : NULL;
    switch (op->kind) {
    case EDIT_VARIANT:
    case EDIT_PRESENCE:
        for (int i = 0; i < P->selCount && !bad; i++) {
            int e = MS_FindEntity(scene, P->sel[i]);
            if (e < 0) bad = "an edited object is gone";
            else if (op->kind == EDIT_VARIANT && v > 0 && VariantSets(op) && MS_EntityVaries(scene, e, v) == 0)
                bad = TextFormat("entity %s would not differ in \"%s\"", IdText(P->sel[i]), name);
            else if (op->kind == EDIT_PRESENCE && MS_EntityPresent(scene, e) != (op->presenceKind == 0 || PresenceNames(op, u) == (op->presenceKind == 1)))
                bad = TextFormat("entity %s would %sbe there in \"%s\"", IdText(P->sel[i]), MS_EntityPresent(scene, e) ? "" : "not ",
                                 MsgNameOr(MS_VariationName(scene, u)));
        }
        break;
    case EDIT_VARIATION_ADD:
        if (v != op->id || MS_VariationCount(scene) != b->count + (op->id > 0) ||
            (V && V->parent != (op->varNew ? MS_FindVariation(scene, op->varNew) : op->id > 0 ? 0 : -1)))
            bad = TextFormat("the map would not have variation %d \"%s\"", op->id, name);
        break;
    case EDIT_VARIATION_RENAME:
        if (MS_FindVariation(scene, op->varNew ? op->varNew : "") != b->number || v >= 0 || MS_VariationCount(scene) != b->count)
            bad = TextFormat("variation %d would not be named \"%s\"", b->number, op->varNew ? op->varNew : "");
        break;
    case EDIT_VARIATION_REMOVE:
        if (v >= 0 || MS_VariationCount(scene) != b->count - (b->number > 0)) bad = TextFormat("variation \"%s\" would still be there", name);
        break;
    case EDIT_IN_ENV:
    case EDIT_IN_SWAP:
        if (!V || (op->kind == EDIT_IN_ENV ? V->envKeys - b->env : V->swaps - b->swaps) != C->varLines)
            bad = TextFormat("\"%s\" would not have the %s expected", name, op->kind == EDIT_IN_ENV ? "env keys" : "swaps");
        break;
    default: break;
    }
    if (!bad) return true;
    char *why = MS_StrDup(bad);
    MS_EditStats stats;
    if (set1 ? !FSetWriteAndReload(set1, set0) : FSetLive(set0, &stats) != MS_RELOADED)
        TraceLog(LOG_WARNING, "monolith: variation edit: the map could not be put back: %s", MS_LastError());
    static const char *const NAMES[] = { "variant", "presence", "variation-add", "variation-rename", "variation-remove", "in-env",
                                         "in-swap", "in-material" };
    MS_SetError("%s refused (self-check): %s", NAMES[op->kind - EDIT_VARIANT], why ? why : "out of memory");
    free(why);
    return false;
}

// #endregion

// ======================================================================================
// #region Apply, undo, redo
// ======================================================================================

// (the step's paint goes back to the draw mode, which owns it: MapEditPaintHooks.release)
static void FreeStep(MapEditor *E, EditStep *s)
{
    for (int i = 0; i < s->hunkCount; i++) { free(s->hunks[i].path); free(s->hunks[i].oldText); free(s->hunks[i].newText); }
    free(s->hunks);
    free(s->selBefore);
    free(s->selAfter);
    free(s->modelPath);
    free(s->filePath);
    free(s->matName);
    free(s->matKeys);
    free(s->paintMaterial);
    free(s->paintAtlas);
    free(s->groupName);
    free(s->groupNew);
    free(s->noteText);
    free(s->noteWas);
    free(s->varName);
    free(s->varNew);
    free(s->varText);
    free(s->what);
    for (int i = 0; i < s->moreCount; i++) {
        free(s->more[i].material);
        free(s->more[i].atlas);
    }
    free(s->more);
    if (s->paint && E->paintHooks.release) E->paintHooks.release(E->paintHooks.user, s->paint);
    memset(s, 0, sizeof(*s));
}

static void ClearStack(MapEditor *E, EditStep *stack, int *count)
{
    for (int i = 0; i < *count; i++) FreeStep(E, &stack[i]);
    *count = 0;
}

static void FreeWork(MapEditor *E)
{
    for (int i = 0; i < E->fileCount; i++) { free(E->files[i].path); free(E->files[i].text); }
    E->fileCount = 0;
}

void MapEditFree(MapEditor *E)
{
    ClearStack(E, E->undo, &E->undoCount);
    ClearStack(E, E->redo, &E->redoCount);
    ClearStack(E, E->failed, &E->failedCount);
    ClearStack(E, E->lost, &E->lostCount);
    free(E->undo);
    free(E->redo);
    free(E->failed);
    free(E->lost);
    FreeWork(E);
    free(E->files);
    MsgFree(&E->note);
    memset(E, 0, sizeof(*E));
}

int MapEditNoteAt(int file, int line)
{
    for (int i = 0; line > 0 && i < scene->noteCount; i++)
        if (scene->notes[i].file == file && scene->notes[i].line == line) return i;
    return -1;
}

const char *MapEditNote(const MapEditor *E)
{
    return MsgText(&E->note);
}

bool MapEditHasWork(const MapEditor *E)
{
    return E->fileCount > 0;
}

MS_ReloadResult MapEditShowWork(MapEditor *E)
{
    FSet s = { 0 };
    MS_ReloadResult r = FSetFromWork(E, &s) ? FSetLive(&s, &E->lastStats) : MS_RELOAD_FAILED;
    if (r == MS_RELOADED) E->workHash = scene->hash;
    FSetFree(&s);
    return r;
}

bool MapEditSceneOnDisk(const MapEditor *E)
{
    for (int i = 0; i < MS_MapFileCount(scene); i++) {
        const MS_MapFile *m = MS_MapFileAt(scene, i);
        const MapEditFile *W = WorkFile(E, m->path);
        if (!W || !W->onDisk || W->diskHash != m->hash) return false;
    }
    return MS_MapFileCount(scene) > 0;
}

static unsigned char AutoSave(MapEditor *E);

static MS_EntityId *CopyIds(const MS_EntityId *ids, int n)
{
    MS_EntityId *c = malloc(sizeof(MS_EntityId) * (n > 0 ? n : 1));
    if (c && n > 0) memcpy(c, ids, sizeof(MS_EntityId) * n);
    return c;
}

// The new top of the undo stack (the redo stack goes; the steps undone past the save point move to
// lost[], the files still have them)
static void PushStep(MapEditor *E, EditStep *slot, EditStep *step)
{
    if (MapEditHasWork(E) && E->savedAt > E->undoCount) {
        int undone = E->savedAt - E->undoCount;
        for (int k = 0; k < undone && k < E->redoCount; k++) {
            EditStep *lostSlot = MS_PUSH(E->lost, E->lostCount, E->lostCap);
            if (!lostSlot) break;
            *lostSlot = E->redo[E->redoCount - 1 - k];
            memset(&E->redo[E->redoCount - 1 - k], 0, sizeof(EditStep));
        }
        E->savedAt = E->undoCount;
    }
    *slot = *step;
    E->undoCount++;
    memset(step, 0, sizeof(*step));
    ClearStack(E, E->redo, &E->redoCount);
}

// The op's strings, owned by the step (so a rebase can apply it again); false: out of memory
static bool KeepOp(EditStep *step, const EditOp *op)
{
    step->op = *op;
    step->op.modelPath = step->op.filePath = NULL;
    step->op.matName = step->op.matKeys = NULL;
    step->op.paint.material = step->op.paint.atlas = NULL;
    step->op.groupName = step->op.groupNew = NULL;
    step->op.noteText = step->op.noteWas = NULL;
    if (op->kind >= EDIT_NOTE_ADD && op->kind <= EDIT_NOTE_ID) {
        step->noteText = op->noteText ? MS_StrDup(op->noteText) : NULL;
        step->noteWas = op->noteWas ? MS_StrDup(op->noteWas) : NULL;
        if ((op->noteText && !step->noteText) || (op->noteWas && !step->noteWas)) return false;
        step->op.noteText = step->noteText;
        step->op.noteWas = step->noteWas;
        int e = op->kind == EDIT_NOTE_ADD && op->anchor.kind != MS_OBJ_NONE ? MS_ObjectEntity(scene, op->anchor) : -1;
        if (e >= 0) step->anchorId = scene->entityIds[e];
        else step->op.anchor = (MS_ObjRef){ MS_OBJ_NONE, -1 };
    }
    if (IsGroupOp(op)) {
        step->groupName = op->groupName ? MS_StrDup(op->groupName) : NULL;
        step->groupNew = op->groupNew ? MS_StrDup(op->groupNew) : NULL;
        if ((op->groupName && !step->groupName) || (op->groupNew && !step->groupNew)) return false;
        step->op.groupName = step->groupName;
        step->op.groupNew = step->groupNew;
    }
    if (op->kind == EDIT_PAINT_ADD || op->kind == EDIT_PAINT_SET || op->kind == EDIT_PAINT_REMOVE) {
        step->paintMaterial = op->paint.material ? MS_StrDup(op->paint.material) : NULL;
        step->paintAtlas = op->paint.atlas ? MS_StrDup(op->paint.atlas) : NULL;
        if ((op->paint.material && !step->paintMaterial) || (op->paint.atlas && !step->paintAtlas)) return false;
        step->op.paint.material = step->paintMaterial;
        step->op.paint.atlas = step->paintAtlas;
    }
    if (op->kind == EDIT_MATERIAL_SET) {
        step->matName = MS_StrDup(op->matName ? op->matName : "");
        step->matKeys = MS_StrDup(op->matKeys ? op->matKeys : "");
        if (!step->matName || !step->matKeys) return false;
        step->op.matName = step->matName;
        step->op.matKeys = step->matKeys;
    }
    if (op->kind == EDIT_ADD) {
        if (!(step->modelPath = MS_StrDup(op->modelPath ? op->modelPath : ""))) return false;
        step->op.modelPath = step->modelPath;
        int e = MS_ObjectEntity(scene, op->anchor);
        if (e >= 0) step->anchorId = scene->entityIds[e];
    }
    if (op->kind == EDIT_FOG_BANK_ADD || op->kind == EDIT_FOG_BANK_SET || op->kind == EDIT_PROBE_ADD || op->kind == EDIT_PROBE_SET) {
        if (!(step->matKeys = MS_StrDup(op->matKeys ? op->matKeys : ""))) return false;
        step->op.matKeys = step->matKeys;
    }
    if (op->kind == EDIT_BARRIER_ADD || op->kind == EDIT_SHAPE_ADD || op->kind == EDIT_FOG_BANK_ADD || op->kind == EDIT_PROBE_ADD) {
        int e = op->anchor.kind != MS_OBJ_NONE ? MS_ObjectEntity(scene, op->anchor) : -1;
        if (e >= 0) step->anchorId = scene->entityIds[e];
        else step->op.anchor = (MS_ObjRef){ MS_OBJ_NONE, -1 };
    }
    if (op->kind == EDIT_MOVE_TO_FILE) {
        if (!(step->filePath = MS_StrDup(op->filePath ? op->filePath : ""))) return false;
        step->op.filePath = step->filePath;
    }
    step->op.varName = step->op.varNew = step->op.varText = NULL;
    if (op->kind >= EDIT_VARIANT && op->kind <= EDIT_IN_MATERIAL) {
        step->varName = op->varName ? MS_StrDup(op->varName) : NULL;
        step->varNew = op->varNew ? MS_StrDup(op->varNew) : NULL;
        step->varText = op->varText ? MS_StrDup(op->varText) : NULL;
        if ((op->varName && !step->varName) || (op->varNew && !step->varNew) || (op->varText && !step->varText)) return false;
        step->op.varName = step->varName;
        step->op.varNew = step->varNew;
        step->op.varText = step->varText;
        if (op->kind == EDIT_IN_SWAP || op->kind == EDIT_IN_MATERIAL) {
            step->matName = op->matName ? MS_StrDup(op->matName) : NULL;
            step->groupName = op->groupName ? MS_StrDup(op->groupName) : NULL;
            if ((op->matName && !step->matName) || (op->groupName && !step->groupName)) return false;
            step->op.matName = step->matName;
            step->op.groupName = step->groupName;
        }
    }
    return true;
}

// The selection as entity ids (heap, *count of them); NULL: out of memory
static MS_EntityId *SelectionIds(const MS_ObjRef *sel, int selCount, int *count)
{
    MS_EntityId *ids = malloc(sizeof(MS_EntityId) * (selCount > 0 ? (size_t)selCount : 1));
    *count = 0;
    for (int i = 0; ids && i < selCount; i++) {
        int e = MS_ObjectEntity(scene, sel[i]);
        if (e >= 0) ids[(*count)++] = scene->entityIds[e];
    }
    return ids;
}

static unsigned char MoveStep(MapEditor *E, const MS_ObjRef *sel, int selCount, const EditOp *op,
                              MS_EntityId **outSel, int *outSelCount);

// What an op in a variation did beyond its text (docs/variations.md 8.3), appended to the note: a removed
// or duplicated line is one in every variation; a value the variation doesn't override was edited on the
// line itself (said once per variation: E->baseNoted)
static void VariationNote(MapEditor *E, const EditOp *op, const Ctx *C)
{
    if (op->variation <= 0) { E->baseNoted = 0; return; }
    const char *v = MsgNameOr(MS_VariationName(scene, op->variation));
    if (op->kind == EDIT_REMOVE) {
        MsgAppendf(&E->note, "; removed in every variation (presence except \"%s\" leaves it out of \"%s\" only)", v, v);
        return;
    }
    if (op->kind == EDIT_DUPLICATE) {
        MsgAppendf(&E->note, "; the copies are in every variation");
        return;
    }
    if (C->absentEdited) MsgAppendf(&E->note, "; not in \"%s\" (only / except): its line edited", v);
    if (C->editedBase && E->baseNoted != op->variation) {
        MsgAppendf(&E->note, "; edited the base line: every variation without its own value follows");
        E->baseNoted = op->variation;
    }
    if (C->editedVariant) MsgAppendf(&E->note, "; edited the variant values \"%s\" shows%s", v,
                                     C->sharedVariant ? " (a variant shared with other variations: they follow)" : "");
}

// MapEditApply, and with *paint (MapEditPushPaint) a step that holds the paint as well: *paint is
// the step's (NULL) once it is pushed; a paint step isn't auto-saved here (the draw mode writes its
// canvases and the map at LMB up). Returns MapEditApply's values: 0 applied (the note: the step's
// text), 1 not applied (MS_LastError() says why), 2 applied but the auto save failed (the note:
// the text + " (auto save: <reason>)")
static unsigned char ApplyStep(MapEditor *E, const MS_ObjRef *sel, int selCount, const EditOp *op, PaintStep **paint,
                               MS_EntityId **outSel, int *outSelCount)
{
    *outSel = NULL;
    *outSelCount = 0;
    E->noteLine = 0;
    if (MS_CompiledSource(scene, NULL) != MS_SOURCE_TEXT) {
        MS_SetError("%s is a compiled map: edits change the map's text (load its .map)", scene->path);
        return 1;
    }
    unsigned long long before = scene->hash;
    // The texts the patch is made against: the working copy (live), else the files on disk
    bool live = MapEditHasWork(E);
    if (live && (E->workHash != scene->hash || E->loadVersion != scene->loadVersion)) {
        MS_SetError("the map was reloaded from disk: wait until the edits are re-applied");
        return 1;
    }
    if (op->kind == EDIT_MOVE_TO_FILE || IsGroupOp(op)) return MoveStep(E, sel, selCount, op, outSel, outSelCount);
    // A global turn without a pivot of a whole group with a written pivot turns it about that (its lights
    // orbit it; docs/movable-objects.md 8); the step keeps the op with the pivot
    EditOp about;
    double groupPivot[3];
    int pg;
    if (op->kind == EDIT_ROTATE && !op->hasPivot && !op->local && SelectionWrittenPivot(sel, selCount, groupPivot, &pg) && pg >= 0) {
        about = *op;
        about.hasPivot = true;
        memcpy(about.pivot, groupPivot, sizeof(groupPivot));
        op = &about;
    }
    FSet set0 = { 0 }, set1 = { 0 };
    Ctx C = { .op = op };
    Patch P = { 0 };
    EditStep step = { 0 };
    unsigned char res = 1;
    VarBefore varBefore = VarBeforeOf(op);
    if (!(live ? FSetFromWork(E, &set0) : FSetFromDisk(&set0))) goto done;
    if (!PatchFromSet(&P, &set0)) goto done;
    if (!BuildPatch(&C, &P, sel, selCount)) goto done;      // (the refusal is the last error)
    if (!MakeHunks(&P, &step)) { MS_SetError("out of memory"); goto done; }
    if (!FSetApply(&set0, &step, false, true, &set1)) goto done;
    if (!FSetDiffers(&set0, &set1)) { MS_SetError("%s: nothing changes", P.what); goto done; }

    // The selection before (for undo), as entity ids
    step.selBefore = SelectionIds(sel, selCount, &step.selBeforeCount);
    step.selAfter = CopyIds(P.sel, P.selCount);
    if (!step.selBefore || !step.selAfter) { MS_SetError("out of memory"); goto done; }
    step.selAfterCount = P.selCount;
    step.hashBefore = before;
    if (!(step.what = MS_StrDup(P.what)) || !KeepOp(&step, op)) { MS_SetError("out of memory"); goto done; }

    EditStep *slot = MS_RESERVE(E->undo, E->undoCap, E->undoCount + 1) ? &E->undo[E->undoCount] : NULL;
    if (!slot) { MS_SetError("out of memory"); goto done; }
    if (live) {
        if (FSetLive(&set1, &E->lastStats) != MS_RELOADED) {
            MS_SetError("the edit would break the map, not applied: %s", MS_LastError());
            goto done;
        }
        if (!PivotSelfCheck(op, &P, &set0, NULL) || !VarSelfCheck(op, &C, &P, &varBefore, &set0, NULL)) goto done;
        // (out of memory taking the texts: the scene shows them, the working copy can't: drop the history)
        if (!CommitWork(E, &set1)) { MapEditBegin(E); MS_SetError("out of memory"); goto done; }
        E->workHash = scene->hash;
    } else if (!FSetWriteAndReload(&set0, &set1) || !PivotSelfCheck(op, &P, &set0, &set1) ||
               !VarSelfCheck(op, &C, &P, &varBefore, &set0, &set1)) goto done;
    step.hashAfter = scene->hash;
    if (P.selByStmt) {
        // (the keys the edited lines got are the runtime's: read them from the scene now)
        ResolveSelByStmt(P.sel, P.selCount);
        memcpy(step.selAfter, P.sel, sizeof(MS_EntityId) * (size_t)P.selCount);
    }
    // The save point is on the redo stack, which goes now: the steps undone past it are still in
    // the files (lost[]), and the depth both texts share is the current one
    bool painted = paint && *paint;
    if (painted) {
        step.paint = *paint;
        *paint = NULL;
    }
    PushStep(E, slot, &step);
    E->knownHash = scene->hash;
    *outSel = CopyIds(P.sel, P.selCount);
    *outSelCount = *outSel ? P.selCount : 0;
    E->noteFile = P.noteFile;
    E->noteLine = P.noteLine;
    MsgSetf(&E->note, "%s", E->undo[E->undoCount - 1].what);
    VariationNote(E, op, &C);
    res = live && E->autoSave && !painted ? AutoSave(E) : 0;     // (2: the save failed, the note says why)
done:
    FreeStep(E, &step);
    FreePatch(&P);
    free(C.rw.sp);
    free(C.rw.pool.s);
    FSetFree(&set1);
    FSetFree(&set0);
    return res;
}

// EDIT_MOVE_TO_FILE and the group ops (ApplyStep's values): for the ops on the selection's lines
// (move-to-file, group-new, group-move) a selected `repeat` copy is split out first (as a move by 0 0 0
// does), then the lines move; the map before the edit (after the split) and after it are compared
// object by object (SnapshotDiff; a group op's expected changes applied first, SnapExpect), and any
// difference refuses the edit with the scene as it was. The step's hunks go from the texts before the
// split to the texts after the edit (one undo).
static unsigned char MoveStep(MapEditor *E, const MS_ObjRef *sel, int selCount, const EditOp *op,
                              MS_EntityId **outSel, int *outSelCount)
{
    bool live = MapEditHasWork(E);
    const char *opName = op->kind == EDIT_GROUP_RENAME ? "group-rename" : op->kind == EDIT_GROUP_DELETE ? "group-delete"
                       : op->kind == EDIT_GROUP_NEW ? "group-new" : op->kind == EDIT_GROUP_MOVE ? "group-move"
                       : op->kind == EDIT_GROUP_DUPLICATE ? "group-duplicate" : op->kind == EDIT_GROUP_PIVOT ? "group-pivot"
                       : op->kind == EDIT_GROUP_ID ? "group-id" : "move-to-file";
    // (the ops by name take no lines of the selection: it only rides along as the step's selection)
    bool byLines = op->kind == EDIT_MOVE_TO_FILE || op->kind == EDIT_GROUP_NEW || op->kind == EDIT_GROUP_MOVE;
    MS_ObjRef *own = NULL;      // group-move: the selection without the objects in the target group already
    unsigned long long before = scene->hash;
    FSet set0 = { 0 }, set1 = { 0 }, set2 = { 0 };
    Patch P1 = { 0 }, P2 = { 0 };
    Ctx C1 = { 0 }, C2 = { .op = op };
    EditStep split = { 0 }, move = { 0 }, step = { 0 };
    Snapshot S1 = { 0 }, S2 = { 0 };
    StmtSel *ss = NULL;
    int ssCount = 0, models, lights, turned, keepCount = 0, objCount = 0;
    MS_EntityId *keep = NULL;
    MS_ObjRef *splitSel = NULL, *objs = NULL;
    unsigned char res = 1;
    bool changed = false;           // the scene shows other texts than set0's (put back on a refusal)
    if (!(live ? FSetFromWork(E, &set0) : FSetFromDisk(&set0))) goto done;
    step.selBefore = SelectionIds(sel, selCount, &step.selBeforeCount);
    keep = malloc(sizeof(MS_EntityId) * (selCount > 0 ? (size_t)selCount : 1));
    splitSel = malloc(sizeof(MS_ObjRef) * (selCount > 0 ? (size_t)selCount : 1));
    if (!step.selBefore || !keep || !splitSel) { MS_SetError("out of memory"); goto done; }
    if (op->kind == EDIT_GROUP_MOVE) {
        // (objects in that group already stay where they are)
        int n = 0;
        bool *mask = GroupMask(op->groupName ? op->groupName : "");
        own = malloc(sizeof(MS_ObjRef) * (selCount > 0 ? (size_t)selCount : 1));
        if (!mask || !own) { free(mask); MS_SetError("out of memory"); goto done; }
        if (!SceneHasGroup(op->groupName ? op->groupName : "")) {
            free(mask);
            MS_SetError("group-move: the map has no group \"%s\"", op->groupName ? op->groupName : "");
            goto done;
        }
        for (int i = 0; i < selCount; i++) {
            int e = MS_ObjectEntity(scene, sel[i]);
            if (e >= 0 && !EntityInMask(e, mask)) own[n++] = sel[i];
        }
        free(mask);
        if (n == 0 && selCount > 0) { MS_SetError("group-move: the selection is in group \"%s\" already", op->groupName); goto done; }
        sel = own;
        selCount = n;
    }
    if (byLines && !GroupSelection(sel, selCount, &ss, &ssCount, &models, &lights, &turned)) { MS_SetError("out of memory"); goto done; }
    if (byLines && ssCount == 0) { MS_SetError("nothing selected"); goto done; }

    // 1. The copies of `repeat` lines selected without their whole line: split out (a move by 0 0 0)
    int splitCount = 0;
    for (int i = 0; i < selCount; i++) {
        int e = MS_ObjectEntity(scene, sel[i]);
        if (e < 0) continue;
        if (!byLines) { keep[keepCount++] = scene->entityIds[e]; continue; }
        const StmtSel *S = NULL;
        for (int k = 0; k < ssCount && !S; k++) if (ss[k].prim == scene->entitySources[e].prim) S = &ss[k];
        if (S->selCopies < S->copies) splitSel[splitCount++] = sel[i];
        else keep[keepCount++] = scene->entityIds[e];
    }
    if (splitCount > 0) {
        static const EditOp ZERO_MOVE = { .kind = EDIT_MOVE };
        C1.op = &ZERO_MOVE;
        if (!PatchFromSet(&P1, &set0) || !BuildPatch(&C1, &P1, splitSel, splitCount)) goto done;
        if (!MakeHunks(&P1, &split)) { MS_SetError("out of memory"); goto done; }
        if (!FSetApply(&set0, &split, false, true, &set1)) goto done;
        if (FSetLive(&set1, &E->lastStats) != MS_RELOADED) {
            MS_SetError("%s: splitting the repeat copies out would break the map: %s", opName, MS_LastError());
            goto done;
        }
        changed = true;
        MS_EntityId *grown = realloc(keep, sizeof(MS_EntityId) * (size_t)(keepCount + P1.selCount + 1));
        if (!grown) { MS_SetError("out of memory"); goto revert; }
        keep = grown;
        for (int i = 0; i < P1.selCount; i++) keep[keepCount++] = P1.sel[i];
    } else {
        for (int i = 0; i < set0.n; i++)
            if (!FSetAdd(&set1, set0.v[i].path, set0.v[i].text, set0.v[i].size, false)) goto done;
    }
    objs = malloc(sizeof(MS_ObjRef) * (keepCount > 0 ? (size_t)keepCount : 1));
    if (!objs) { MS_SetError("out of memory"); goto revert; }
    for (int i = 0; i < keepCount; i++) {
        int e = MS_FindEntity(scene, keep[i]);
        if (e >= 0) objs[objCount++] = scene->entityObjects[e];
    }
    if (!TakeSnapshot(&S1, op->kind == EDIT_GROUP_DELETE ? op->groupName : NULL)) goto revert;
    SnapExpect(&S1, op, keep, keepCount);

    // 2. The move, live, then the self-check
    if (!PatchFromSet(&P2, &set1) || !BuildPatch(&C2, &P2, objs, objCount)) goto revert;
    if (!MakeHunks(&P2, &move)) { MS_SetError("out of memory"); goto revert; }
    if (!FSetApply(&set1, &move, false, true, &set2)) goto revert;
    if (FSetLive(&set2, &E->lastStats) != MS_RELOADED) {
        MS_SetError("%s refused: the map would not load: %s", opName, MS_LastError());
        goto revert;
    }
    changed = true;
    if (!TakeSnapshot(&S2, NULL)) goto revert;
    const char *diff = SnapshotDiff(&S1, &S2);
    if (diff) {
        MS_SetError("%s refused (self-check: the map would not be the same): %s", opName, diff);
        goto revert;
    }

    // 3. One step from the texts before the split to the texts after the move
    if (!StepFromSets(&step, &set0, &set2)) goto revert;
    step.selAfter = CopyIds(P2.sel, P2.selCount);
    step.selAfterCount = P2.selCount;
    if (!step.selAfter || !(step.what = MS_StrDup(P2.what)) || !KeepOp(&step, op)) { MS_SetError("out of memory"); goto revert; }
    if (splitCount > 0) {
        char *what = MonoStrf("%s (%d repeat cop%s split out first)", step.what, splitCount, splitCount == 1 ? "y" : "ies");
        if (what) { free(step.what); step.what = what; }
    }
    EditStep *slot = MS_RESERVE(E->undo, E->undoCap, E->undoCount + 1) ? &E->undo[E->undoCount] : NULL;
    if (!slot) { MS_SetError("out of memory"); goto revert; }
    if (live) {
        if (!CommitWork(E, &set2)) { MapEditBegin(E); MS_SetError("out of memory"); goto done; }
        E->workHash = scene->hash;
    } else {
        if (!FSetWriteAndReload(&set0, &set2)) goto revert;     // (the scene from disk again: set0's texts)
    }
    step.hashBefore = before;
    step.hashAfter = scene->hash;
    PushStep(E, slot, &step);
    E->knownHash = scene->hash;
    *outSel = CopyIds(P2.sel, P2.selCount);
    *outSelCount = *outSel ? P2.selCount : 0;
    MsgSetf(&E->note, "%s", E->undo[E->undoCount - 1].what);
    res = live && E->autoSave ? AutoSave(E) : 0;
    goto done;
revert:
    if (changed) {
        // (the texts before go live again; the refusal stays the last error)
        char *why = MS_StrDup(MS_LastError());
        if (FSetLive(&set0, &E->lastStats) != MS_RELOADED) TraceLog(LOG_WARNING, "monolith: move-to-file: the map could not be put back: %s", MS_LastError());
        MS_SetError("%s", why ? why : "out of memory");
        free(why);
    }
done:
    FreeStmtSels(ss, ssCount);
    free(keep);
    free(splitSel);
    free(own);
    free(objs);
    free(S1.v);
    free(S2.v);
    free(S1.g);
    free(S2.g);
    FreeStep(E, &split);
    FreeStep(E, &move);
    FreeStep(E, &step);
    FreePatch(&P1);
    FreePatch(&P2);
    free(C1.rw.sp);
    free(C1.rw.pool.s);
    free(C2.rw.sp);
    free(C2.rw.pool.s);
    FSetFree(&set2);
    FSetFree(&set1);
    FSetFree(&set0);
    return res;
}

// Applies op to the selection as one undo step (mapedit.h). Returns 0: applied (MapEditNote: the
// step's text); 1: not applied (why in MS_LastError()); 2: applied, but the auto save failed (the
// note ends in " (auto save: <why>)").
unsigned char MapEditApply(MapEditor *E, const MS_ObjRef *sel, int selCount, const EditOp *op,
                           MS_EntityId **outSel, int *outSelCount)
{
    return ApplyStep(E, sel, selCount, op, NULL, outSel, outSelCount);
}

// Moves the top of one stack to the other, writing its inverse (undo) or itself (redo). A step with
// paint calls the draw mode's hook first (the canvas pixels the text's materials load are provided
// then), and the other one when its text can't go live; a step of paint alone changes no text.
// Returns MapEditUndo's values (0 done, 1 not done: MS_LastError(), 2 done but the auto save failed)
static unsigned char Replay(MapEditor *E, bool undo, MS_EntityId **outSel, int *outSelCount)
{
    E->noteLine = 0;
    *outSel = NULL;
    *outSelCount = 0;
    EditStep *from = undo ? E->undo : E->redo;
    int *fromCount = undo ? &E->undoCount : &E->redoCount;
    if (*fromCount == 0) { MS_SetError("%s", undo ? "nothing to undo" : "nothing to redo"); return 1; }
    EditStep *step = &from[*fromCount - 1];
    bool live = MapEditHasWork(E);
    unsigned long long expect = undo ? step->hashAfter : step->hashBefore;
    if (live && (E->workHash != expect || E->workHash != scene->hash || E->loadVersion != scene->loadVersion)) {
        MS_SetError("%s does not apply to the map any more", undo ? "undo" : "redo");
        return 1;
    }
    if (step->paint && (!live || !E->paintHooks.undo || !E->paintHooks.redo)) {
        MS_SetError("%s: painting needs the draw mode's working copy", undo ? "undo" : "redo");
        return 1;
    }
    bool textual = step->hunkCount > 0;
    FSet set0 = { 0 }, set1 = { 0 };
    unsigned char res = 1;
    EditStep **toArr = undo ? &E->redo : &E->undo;
    int *toCount = undo ? &E->redoCount : &E->undoCount, *toCap = undo ? &E->redoCap : &E->undoCap;
    if (!MS_RESERVE(*toArr, *toCap, *toCount + 1)) { MS_SetError("out of memory"); return 1; }
    if (textual) {
        if (!(live ? FSetFromWork(E, &set0) : FSetFromDisk(&set0))) goto done;
        if (!FSetApply(&set0, step, undo, false, &set1)) {
            MS_SetError("%s does not apply to the map any more (%s)", undo ? "undo" : "redo", MS_LastError());
            goto done;
        }
    }
    if (step->paint && !(undo ? E->paintHooks.undo : E->paintHooks.redo)(E->paintHooks.user, step->paint)) {
        MS_SetError("%s: the paint can't be swapped (out of memory?)", undo ? "undo" : "redo");
        goto done;
    }
    if (textual && live) {
        if (FSetLive(&set1, &E->lastStats) != MS_RELOADED) {
            MS_SetError("%s would break the map: %s", undo ? "undo" : "redo", MS_LastError());
            if (step->paint) (undo ? E->paintHooks.redo : E->paintHooks.undo)(E->paintHooks.user, step->paint);
            goto done;
        }
        if (!CommitWork(E, &set1)) { MapEditBegin(E); MS_SetError("out of memory"); goto done; }
        E->workHash = scene->hash;
    } else if (textual && !FSetWriteAndReload(&set0, &set1)) goto done;
    const MS_EntityId *ids = undo ? step->selBefore : step->selAfter;
    int n = undo ? step->selBeforeCount : step->selAfterCount;
    *outSel = CopyIds(ids, n);
    *outSelCount = *outSel ? n : 0;
    MsgSetf(&E->note, "%s: %s", undo ? "undone" : "redone", step->what);
    (*toArr)[(*toCount)++] = *step;
    (*fromCount)--;
    E->knownHash = scene->hash;
    res = live && E->autoSave ? AutoSave(E) : 0;     // (2: the save failed, the note says why)
done:
    FSetFree(&set1);
    FSetFree(&set0);
    return res;
}

// Undoes the top step (mapedit.h). Returns 0: done (note "undone: ..."); 1: not done (why in
// MS_LastError(), e.g. "nothing to undo"); 2: done, but the auto save failed (note + " (auto save: ...)").
unsigned char MapEditUndo(MapEditor *E, MS_EntityId **outSel, int *outSelCount)
{
    return Replay(E, true, outSel, outSelCount);
}

// Redoes the top redo step: the same values as MapEditUndo (note "redone: ...")
unsigned char MapEditRedo(MapEditor *E, MS_EntityId **outSel, int *outSelCount)
{
    return Replay(E, false, outSel, outSelCount);
}

// #endregion

// ======================================================================================
// #region The working copy: save, unsaved count, rebase after an outside change
// ======================================================================================

bool MapEditBegin(MapEditor *E)
{
    if (MS_CompiledSource(scene, NULL) != MS_SOURCE_TEXT || MS_MapFileCount(scene) == 0) return false;
    MapEditFile *files = calloc((size_t)MS_MapFileCount(scene), sizeof(MapEditFile));
    if (!files) return false;
    int n = 0;
    for (; n < MS_MapFileCount(scene); n++) {
        const MS_MapFile *m = MS_MapFileAt(scene, n);
        int size;
        const char *text = MS_MapText(scene, n, &size);
        char *copy = malloc((size_t)size + 1), *path = MS_StrDup(m->path);
        if (!copy || !path) { free(copy); free(path); break; }
        memcpy(copy, text, (size_t)size);
        copy[size] = '\0';
        files[n] = (MapEditFile){ path, copy, size, m->hash, m->hash, true };
    }
    if (n < MS_MapFileCount(scene)) {
        for (int i = 0; i < n; i++) { free(files[i].path); free(files[i].text); }
        free(files);
        return false;
    }
    ClearStack(E, E->undo, &E->undoCount);
    ClearStack(E, E->redo, &E->redoCount);
    ClearStack(E, E->lost, &E->lostCount);
    FreeWork(E);
    free(E->files);
    E->files = files;
    E->fileCount = E->fileCap = n;
    E->workHash = E->knownHash = scene->hash;
    E->loadVersion = scene->loadVersion;
    E->savedAt = 0;
    E->droppedUnsaved = 0;
    return true;
}

// A working file whose text the file on disk doesn't have
static bool WorkFileUnsaved(const MapEditFile *W)
{
    return W->text && (!W->onDisk || W->hash != W->diskHash);
}

int MapEditUnsaved(const MapEditor *E)
{
    if (!MapEditHasWork(E)) return 0;
    int n = (E->savedAt < 0 ? E->undoCount : abs(E->undoCount - E->savedAt)) + E->lostCount + E->droppedUnsaved;
    for (int i = 0; n == 0 && i < E->fileCount; i++) if (WorkFileUnsaved(&E->files[i])) n = 1;
    return n;
}

bool MapEditWriteWork(const MapEditor *E, const char *path)
{
    if (!MapEditHasWork(E) || !E->files[0].text || !WriteFileBytes(path, E->files[0].text, E->files[0].size)) return false;
    // (the parts beside it, under <path without .map>/<package path>, as the unsaved paint atlases are)
    bool ok = true;
    for (int i = 1; i < E->fileCount; i++) {
        const MapEditFile *W = &E->files[i];
        if (!WorkFileUnsaved(W)) continue;
        size_t len = strlen(path);
        int cut = len > 4 && strcmp(path + len - 4, ".map") == 0 ? (int)len - 4 : (int)len;
        char *out = MonoStrf("%.*s/%s", cut, path, W->path);
        if (!out) return false;
        MakeDirectory(GetDirectoryPath(out));
        ok = WriteFileBytes(out, W->text, W->size) && ok;
        free(out);
    }
    return ok;
}

// 0 saved, 1 nothing to save (both: the note), 2 not saved (MS_LastError())
unsigned char MapEditSave(MapEditor *E)
{
    if (!MapEditHasWork(E)) { MS_SetError("nothing to save"); return 2; }
    int n = MapEditUnsaved(E);
    if (n == 0) { MsgSetf(&E->note, "nothing to save: %s is up to date", scene->path); return 1; }
    // Never over a file someone else changed since we read it: that change reloads and the
    // unsaved edits are applied on top of it (MapEditRebase)
    for (int i = 0; i < E->fileCount; i++) {
        const MapEditFile *W = &E->files[i];
        if (!W->text) continue;
        char *full = MapTextFullPath(W->path);
        int size;
        char *disk = full && W->onDisk ? ReadFileBytes(full, &size) : NULL;
        bool changed = W->onDisk ? !disk || Fnv1a64(disk, size) != W->diskHash : full && (FileExists(full) || DirectoryExists(full));
        free(disk);
        if (changed) {
            MS_SetError("not saved: %s %s on disk (a request? another editor?); it reloads and the edits are applied again",
                        full ? full : W->path, W->onDisk ? "changed" : "appeared");
            free(full);
            return 2;
        }
        free(full);
    }
    // Only the files that differ from disk are written
    StrBuf names = { 0 };
    int written = 0;
    for (int i = 0; i < E->fileCount; i++) {
        MapEditFile *W = &E->files[i];
        if (!WorkFileUnsaved(W)) continue;
        char *full = MapTextFullPath(W->path);
        if (full && !W->onDisk) MakeDirectory(GetDirectoryPath(full));
        if (!full || !WriteFileBytes(full, W->text, W->size)) {
            MS_SetError("cannot write %s%s", full ? full : W->path,
                        written ? TextFormat(" (%d other file%s written)", written, written == 1 ? "" : "s") : "");
            free(full);
            free(names.s);
            if (written) MS_EditMarkSaved(scene);
            return 2;
        }
        W->diskHash = W->hash;
        W->onDisk = true;
        if (written++ == 0) SbStr(&names, full);
        else { SbStr(&names, written == 2 ? " + " : ", "); SbStr(&names, W->path); }
        free(full);
    }
    MS_EditMarkSaved(scene);
    E->knownHash = E->workHash;
    E->savedAt = E->undoCount;
    E->droppedUnsaved = 0;
    ClearStack(E, E->lost, &E->lostCount);
    MsgSetf(&E->note, "saved %d edit%s to %s", n, n == 1 ? "" : "s", names.s ? names.s : scene->path);
    free(names.s);
    // The id header of the map's code follows the text; the map is saved whether or not it can
    if (MapIdsWrite(scene) == 2) {
        TraceLog(LOG_WARNING, "monolith: the id header stays as it was: %s", MS_LastError());
        MsgAppendf(&E->note, "; id header not written: %s", MS_LastError());
    }
    return 0;
}

// The draw mode's save (canvases and map) when it set the hook, else MapEditSave: the same values
unsigned char MapEditSaveAll(MapEditor *E)
{
    if (E->paintHooks.save) return E->paintHooks.save(E->paintHooks.user);
    return MapEditSave(E);
}

// Auto save mode: the edit / undo / redo just made (its text in the note) is written at once. The
// note keeps the edit's text, with " (auto save: <reason>)" when the save failed: 2 then, else 0
static unsigned char AutoSave(MapEditor *E)
{
    MonoMsg edit = E->note;         // (the save sets the note: the edit's text is moved aside)
    E->note = (MonoMsg){ 0 };
    unsigned char r = MapEditSaveAll(E);
    MsgFree(&E->note);
    E->note = edit;
    if (r != 2) return 0;           // saved, or nothing to save
    MsgAppendf(&E->note, " (auto save: %s)", MS_LastError());
    return 2;
}

void MapEditClearFailed(MapEditor *E)
{
    ClearStack(E, E->failed, &E->failedCount);
}

// Entity ids a re-applied step gave its objects anew (a line's new `id N` can differ from the one
// the step gave on the old file): later steps' selections are translated through them. The ids
// of a step that could not be applied are dead (to.stmt 0: no entity has it), so a later step
// can't pick an unrelated line that has the same id on disk
typedef struct { MS_EntityId from, to; } IdPair;

static MS_EntityId MapId(const IdPair *map, int n, MS_EntityId id)
{
    for (int i = n - 1; i >= 0; i--)
        if (map[i].from.stmt == id.stmt && map[i].from.index == id.index) return map[i].to;
    return id;
}

static void MapDead(IdPair **map, int *n, int *cap, const EditStep *st)
{
    for (int k = 0; k < st->selAfterCount; k++) {
        IdPair *pr = MS_PUSH(*map, *n, *cap);
        if (pr) *pr = (IdPair){ st->selAfter[k], { 0, -1 } };
    }
}

// The step goes to failed[], its text "could not re-apply: <text> (<why>)" (why may point into
// MS_LastError(): it is formatted before anything else runs)
static void RebaseFail(MapEditor *E, EditStep *st, const char *why)
{
    char *what = MonoStrf("could not re-apply: %s (%s)", st->what, why);
    if (what) { free(st->what); st->what = what; }      // (out of memory: the step's own text)
    // (its paint goes now: the list only names the step)
    if (st->paint && E->paintHooks.release) E->paintHooks.release(E->paintHooks.user, st->paint);
    st->paint = NULL;
    EditStep *slot = MS_PUSH(E->failed, E->failedCount, E->failedCap);
    if (slot) { *slot = *st; memset(st, 0, sizeof(*st)); }
    else FreeStep(E, st);
}

// A step undone past the save point: "undo of "<text>"", then failed[]
static void RebaseUndone(MapEditor *E, EditStep *st)
{
    char *what = MonoStrf("undo of \"%s\"", st->what);
    if (what) { free(st->what); st->what = what; }
    RebaseFail(E, st, "undone past the save point: the file keeps it");
}

// Applies the unsaved steps again after the file changed on disk (mapedit.h). Returns 0: all of them
// (note); 1: *failedCount could not be (note; they are in failed[]); 2: the map can't be edited any
// more, the unsaved edits dropped (MS_LastError()); 3: out of memory, nothing done (MS_LastError()).
unsigned char MapEditRebase(MapEditor *E, MS_EntityId **outSel, int *outSelCount, int *failedCount)
{
    *outSel = NULL;
    *outSelCount = 0;
    *failedCount = 0;
    // The unsaved steps: after the save point on the undo stack (none matches the file: all of
    // them); undone past the save point: on the redo stack (their undo can't be replayed as an op)
    int from = E->savedAt < 0 ? 0 : E->savedAt < E->undoCount ? E->savedAt : E->undoCount;
    int undone = E->savedAt > E->undoCount ? E->savedAt - E->undoCount : 0;
    int pendingCount = E->undoCount - from;
    EditStep *pending = malloc(sizeof(EditStep) * (pendingCount > 0 ? (size_t)pendingCount : 1));
    if (!pending) { MS_SetError("out of memory"); return 3; }
    for (int i = 0; i < pendingCount; i++) {
        pending[i] = E->undo[from + i];
        memset(&E->undo[from + i], 0, sizeof(EditStep));
    }
    int failedBefore = E->failedCount;
    for (int k = 0; k < undone && k < E->redoCount; k++) RebaseUndone(E, &E->redo[E->redoCount - 1 - k]);
    for (int k = 0; k < E->lostCount; k++) RebaseUndone(E, &E->lost[k]);
    E->lostCount = 0;
    // The new base: the file as it is now (the scene shows it)
    E->undoCount = from;
    if (!MapEditBegin(E)) {
        for (int i = 0; i < pendingCount; i++) FreeStep(E, &pending[i]);
        free(pending);
        MS_SetError("the map can't be edited any more (compiled? out of memory): %d unsaved edit%s dropped",
                    pendingCount, pendingCount == 1 ? "" : "s");
        *failedCount = pendingCount;
        return 2;
    }
    IdPair *map = NULL;
    int mapCount = 0, mapCap = 0, applied = 0;
    MS_ObjRef *sel = malloc(sizeof(MS_ObjRef));
    int selCap = sel ? 1 : 0;
    for (int i = 0; i < pendingCount; i++) {
        EditStep *st = &pending[i];
        // The selection and the anchor in the current scene, by entity id
        if (!MS_RESERVE(sel, selCap, st->selBeforeCount + 1)) { RebaseFail(E, st, "out of memory"); continue; }
        int n = 0;
        bool bad = false;
        char *why = NULL;       // why the step can't be applied again (heap; NULL with bad: out of memory)
        // (a group op by name doesn't need its selection: objects of it that are gone are left out)
        bool byName = st->op.kind == EDIT_GROUP_RENAME || st->op.kind == EDIT_GROUP_DELETE || st->op.kind == EDIT_GROUP_DUPLICATE ||
                      st->op.kind == EDIT_GROUP_PIVOT || st->op.kind == EDIT_GROUP_ID;
        for (int k = 0; k < st->selBeforeCount && !bad; k++) {
            MS_EntityId orig = st->selBefore[k], id = MapId(map, mapCount, orig);
            int e = id.stmt ? MS_FindEntity(scene, id) : -1;
            const char *fmt = MS_ENTITY_EXPLICIT(orig) ? "entity %u:%d %s" : "entity %08x:%d %s";
            if (e < 0 && byName) continue;
            if (e < 0) {
                bad = true;
                why = MonoStrf(fmt, orig.stmt, orig.index, id.stmt ? "is gone" : "came from an edit that could not be re-applied");
            } else sel[n++] = scene->entityObjects[e];
        }
        EditOp op = st->op;
        op.modelPath = st->modelPath;
        op.matName = st->matName;
        op.matKeys = st->matKeys;
        op.paint.material = st->paintMaterial;
        op.paint.atlas = st->paintAtlas;
        op.groupName = st->groupName;
        op.groupNew = st->groupNew;
        op.noteText = st->noteText;
        op.noteWas = st->noteWas;
        if (!bad && op.kind == EDIT_ADD) {
            MS_EntityId id = MapId(map, mapCount, st->anchorId);
            int e = id.stmt ? MS_FindEntity(scene, id) : -1;
            if (e < 0) {
                bad = true;
                why = MonoStrf("what it stood on (entity %08x:%d) is gone", st->anchorId.stmt, st->anchorId.index);
            } else op.anchor = scene->entityObjects[e];
        }
        if (!bad && (op.kind == EDIT_BARRIER_ADD || op.kind == EDIT_SHAPE_ADD || op.kind == EDIT_FOG_BANK_ADD || op.kind == EDIT_PROBE_ADD || op.kind == EDIT_NOTE_ADD) && st->anchorId.stmt) {
            // (after the object it was put after; without one: the main file's `# barriers` / `# fog banks` / `# reflection probes` block, or
            // for a shape the main file's end)
            MS_EntityId id = MapId(map, mapCount, st->anchorId);
            int e = id.stmt ? MS_FindEntity(scene, id) : -1;
            if (e < 0) {
                bad = true;
                why = MonoStrf("the object it followed (entity %08x:%d) is gone", st->anchorId.stmt, st->anchorId.index);
            } else op.anchor = scene->entityObjects[e];
        }
        // Paint (docs/painting.md 12): the draw mode provides the canvas again, or replays the strokes
        // onto a PNG that changed on disk; a step of paint alone goes back onto the stack as it is
        if (!bad && st->paint) {
            if (!E->paintHooks.rebase) {
                bad = true;
                why = MS_StrDup("the paint can't be re-applied");
            } else if (E->paintHooks.rebase(E->paintHooks.user, st->paint) == 1) {      // can't: the reason is the last error
                bad = true;
                why = MS_StrDup(MS_LastError());
            }
        }
        if (bad) {
            MapDead(&map, &mapCount, &mapCap, st);
            RebaseFail(E, st, why ? why : "out of memory");
            free(why);
            continue;
        }
        if (st->paint && st->hunkCount == 0) {
            EditStep *slot = MS_RESERVE(E->undo, E->undoCap, E->undoCount + 1) ? &E->undo[E->undoCount] : NULL;
            if (!slot) { RebaseFail(E, st, "out of memory"); continue; }
            st->hashBefore = st->hashAfter = E->workHash;
            PushStep(E, slot, st);
            applied++;
            continue;
        }
        MS_EntityId *ids;
        int count;
        PaintStep *paint = st->paint;
        st->paint = NULL;
        // (2, applied but the auto save failed, counts as applied: its note is not shown here)
        if (ApplyStep(E, sel, n, &op, paint ? &paint : NULL, &ids, &count) == 1) {
            st->paint = paint;      // (not taken: RebaseFail releases it)
            MapDead(&map, &mapCount, &mapCap, st);
            RebaseFail(E, st, MS_LastError());
            continue;
        }
        // The ids this step's objects got now, for the steps after it
        for (int k = 0; k < count && k < st->selAfterCount; k++) {
            IdPair *pr = MS_PUSH(map, mapCount, mapCap);
            if (pr) *pr = (IdPair){ st->selAfter[k], ids[k] };
        }
        // Paint ops amended onto it (a stroke that went on onto another face, face groups): on the
        // objects it has now
        for (int k = 0; k < st->moreCount; k++) {
            int on = 0;
            for (int j = 0; j < count; j++) {
                int e = MS_FindEntity(scene, ids[j]);
                if (e >= 0 && MS_RESERVE(sel, selCap, on + 1)) sel[on++] = scene->entityObjects[e];
            }
            if (MapEditAmendPaint(E, sel, on, &st->more[k].op) == 1) {      // not amended: the reason is the last error
                EditStep note = { 0 };
                note.what = MonoStrf("could not re-apply: %.80s, its part \"%s\" (%.60s)", st->what,
                                     st->more[k].op.kind == EDIT_PAINT_ADD ? "paint-add" : st->more[k].op.kind == EDIT_PAINT_SET
                                     ? "paint-set" : "paint-remove", MS_LastError());
                EditStep *slot = note.what ? MS_PUSH(E->failed, E->failedCount, E->failedCap) : NULL;
                if (slot) *slot = note;
                else free(note.what);
            }
        }
        free(*outSel);
        *outSel = ids;
        *outSelCount = count;
        applied++;
        FreeStep(E, st);
    }
    free(sel);
    free(map);
    free(pending);
    E->savedAt = 0;
    int failed = E->failedCount - failedBefore;
    *failedCount = failed;
    if (failed == 0) {
        MsgSetf(&E->note, "the map changed on disk: %d unsaved edit%s applied again on top of it", applied, applied == 1 ? "" : "s");
        return 0;
    }
    MsgSetf(&E->note, "the map changed on disk: %d unsaved edit%s applied again, %d could not be (listed in red)", applied,
            applied == 1 ? "" : "s", failed);
    return 1;
}

void MapEditStatsText(const MS_EditStats *st, char *out, int outSize)
{
    snprintf(out, outSize, "%.1f ms (%sparse %.1f, models %.1f, bvh %.1f, entities %.1f, hidden %.1f, meshes %.1f (%d of %d rebuilt), "
             "upload %.1f%s; changed %d boxes, %d models, %d lights; redraw %d sun tile%s, %d light shadow%s%s%s)",
             st->ms, st->full ? "full upload: " : "", st->parseMs, st->modelsMs, st->bvhMs, st->entitiesMs, st->hiddenMs, st->meshesMs,
             st->rangesRebuilt, st->rangesRebuilt + st->rangesKept, st->uploadMs,
             st->aoMs > 0.0 ? TextFormat(", ao %.1f", st->aoMs) : "", st->boxesChanged, st->modelsChanged, st->lightsChanged,
             st->tilesDirty, st->tilesDirty == 1 ? "" : "s", st->lightShadowsDirty, st->lightShadowsDirty == 1 ? "" : "s",
             st->fogDirty ? ", fog cache" : "", st->aoDirty ? ", ao volume" : "");
}

// #endregion

// ======================================================================================
// #region Queries for the edit mode
// ======================================================================================

static double Round4(float v) { return round((double)v * 10000.0) / 10000.0; }

void MapEditAnchor(MS_ObjRef o, double out[3])
{
    Vector3 p = { 0 };
    if (o.kind == MS_OBJ_BOX && o.index >= 0 && o.index < scene->boxCount) p = scene->boxes[o.index].min;
    else if (o.kind == MS_OBJ_MODEL && o.index >= 0 && o.index < scene->modelCount) p = scene->models[o.index].position;
    else if (o.kind == MS_OBJ_LIGHT && o.index >= 0 && o.index < scene->lightCount) p = scene->lights[o.index].light.position;
    else if (o.kind == MS_OBJ_BARRIER && o.index >= 0 && o.index < scene->barrierCount) p = scene->barriers[o.index].box.min;
    else if (o.kind == MS_OBJ_SHAPE && o.index >= 0 && o.index < scene->shapeCount) p = scene->shapes[o.index].box.min;
    else if (o.kind == MS_OBJ_FOG_BANK && o.index >= 0 && o.index < scene->fogBankCount) p = scene->fogBanks[o.index].position;
    else if (o.kind == MS_OBJ_PROBE && o.index >= 0 && o.index < scene->probeCount) p = scene->probes[o.index].position;
    out[0] = Round4(p.x);
    out[1] = Round4(p.y);
    out[2] = Round4(p.z);
}

void MapEditIdText(MS_ObjRef o, char *out, int outSize)
{
    int e = MS_ObjectEntity(scene, o);
    if (e < 0) { if (outSize > 0) out[0] = '\0'; return; }
    MS_EntityId id = scene->entityIds[e];
    if (MS_ENTITY_EXPLICIT(id)) snprintf(out, outSize, "id %u:%d", id.stmt, id.index);
    else snprintf(out, outSize, "id %08x:%d (implicit)", id.stmt, id.index);
}

int MapEditNextId(void)
{
    Patch P = { 0 };
    bool ok = true;
    for (int i = 0; ok && i < MS_MapFileCount(scene); i++) {
        PFile *F = MS_PUSH(P.files, P.fileCount, P.fileCap);
        if (!F) { ok = false; break; }
        *F = (PFile){ .path = MS_MapFileAt(scene, i)->path, .scene = i };
        F->text = MS_MapText(scene, i, &F->size);
        ok = IndexLines(F);
    }
    int top = ok ? MaxId(&P) : 0, next = top < INT_MAX ? top + 1 : INT_MAX;
    FreePatch(&P);
    return next > 0 ? next : 1;
}

void MapEditDescribe(MS_ObjRef o, char *out, int outSize)
{
    int e = MS_ObjectEntity(scene, o);
    if (e < 0) { snprintf(out, outSize, "-"); return; }
    const MS_Source *s = &scene->entitySources[e];
    int a = e, b = e;
    while (a > 0 && scene->entitySources[a - 1].prim == s->prim) a--;
    while (b + 1 < scene->entityCount && scene->entitySources[b + 1].prim == s->prim) b++;
    int copies = scene->entitySources[b].copy + 1;
    char idText[48];
    MapEditIdText(o, idText, sizeof(idText));
    if (copies > 1) snprintf(out, outSize, "line %s%s%d (copy %d of %d), %s", LINE_AT(s->file, s->line), s->copy, copies, idText);
    else snprintf(out, outSize, "line %s%s%d, %s", LINE_AT(s->file, s->line), idText);
}

void MapEditClassify(const MS_ObjRef *objs, int count, unsigned char *classes)
{
    // (each file's lines indexed when an object of it comes up first)
    int fileCount = MS_MapFileCount(scene);
    PFile *files = calloc((size_t)(fileCount > 0 ? fileCount : 1), sizeof(PFile));
    signed char *indexed = calloc((size_t)(fileCount > 0 ? fileCount : 1), 1);     // 0 not yet, 1 yes, -1 failed
    Stmt st = { 0 };
    int lastPrim = -1;
    unsigned char lastClass = EDIT_CLASS_NONE;
    for (int i = 0; i < count; i++) {
        int e = MS_ObjectEntity(scene, objs[i]);
        unsigned char c = EDIT_CLASS_NONE;
        if (objs[i].kind == MS_OBJ_MODEL) c = EDIT_CLASS_MODEL;
        else if (objs[i].kind == MS_OBJ_FOG_BANK || objs[i].kind == MS_OBJ_PROBE) c = EDIT_CLASS_FOG_BANK;
        else if (objs[i].kind == MS_OBJ_LIGHT)
            c = scene->lights[objs[i].index].light.type == R3D_LIGHT_DIR ? EDIT_CLASS_DIR_LIGHT : EDIT_CLASS_LIGHT;
        else if (e >= 0 && scene->entitySources[e].prim == lastPrim) c = lastClass;
        else if (e >= 0 && files && indexed && scene->entitySources[e].file >= 0 && scene->entitySources[e].file < fileCount) {
            int line = scene->entitySources[e].line, f = scene->entitySources[e].file;
            PFile *F = &files[f];
            if (indexed[f] == 0) {
                F->text = MS_MapText(scene, f, &F->size);
                indexed[f] = (signed char)(F->text && IndexLines(F) ? 1 : -1);
            }
            const char *bad;        // (not shown: the class only)
            if (indexed[f] > 0 && line >= 1 && line <= F->lineCount &&
                Analyze(&st, F->text + F->lines[line - 1].start, F->lines[line - 1].contentEnd - F->lines[line - 1].start, &bad))
                c = strcmp(st.prim, "box") == 0 ? EDIT_CLASS_BOX : strcmp(st.prim, "block") == 0 ? EDIT_CLASS_BLOCK
                  : strcmp(st.prim, "barrier") == 0 ? EDIT_CLASS_BARRIER : strcmp(st.prim, "shape") == 0 ? EDIT_CLASS_SHAPE
                  : EDIT_CLASS_OTHER_BOX;
            lastPrim = scene->entitySources[e].prim;
            lastClass = c;
        }
        classes[i] = c;
    }
    StmtFree(&st);
    for (int f = 0; files && f < fileCount; f++) free(files[f].lines);
    free(files);
    free(indexed);
}

// #endregion

// ======================================================================================
// #region Edit script (--apply-edits)
// ======================================================================================

typedef struct { MS_ObjRef *v; int n, cap; } ObjList;

static void ListAdd(ObjList *l, MS_ObjRef o)
{
    for (int i = 0; i < l->n; i++) if (l->v[i].kind == o.kind && l->v[i].index == o.index) return;
    MS_ObjRef *s = MS_PUSH(l->v, l->n, l->cap);
    if (s) *s = o;
}

static void SelectIds(ObjList *l, const MS_EntityId *ids, int n)
{
    l->n = 0;
    for (int i = 0; i < n; i++) {
        int e = MS_FindEntity(scene, ids[i]);
        if (e >= 0) ListAdd(l, scene->entityObjects[e]);
    }
}

// One name per MS_ObjKind, in enum order; a kind outside the enum is a bug: the assert, NULL under NDEBUG
static const char *const OBJ_KIND_NAMES[] = { "none", "box", "model", "light", "barrier", "shape", "fogbank", "probe" };
_Static_assert(sizeof(OBJ_KIND_NAMES) / sizeof(OBJ_KIND_NAMES[0]) == MS_OBJ_PROBE + 1, "every MS_ObjKind needs its name");
static const char *KindName(MS_ObjKind k)
{
    assert((int)k >= 0 && k <= MS_OBJ_PROBE);
    return (int)k >= 0 && k <= MS_OBJ_PROBE ? OBJ_KIND_NAMES[k] : NULL;
}

// Script words: whitespace-separated, "..." one word, '#' ends the line (in place)
static int ScriptWords(char *line, char **w, int max)
{
    int n = 0;
    char *p = line;
    while (n < max) {
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (!*p || *p == '#') break;
        if (*p == '"') {
            char *close = strchr(p + 1, '"');
            if (!close) return -1;
            *close = '\0';
            w[n++] = p + 1;
            p = close + 1;
            continue;
        }
        w[n++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '#') p++;
        if (*p == '#') { *p = '\0'; break; }
        if (*p) *p++ = '\0';
    }
    return n;
}

static bool ScriptNum(const char *s, double *out)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end || !isfinite(v) || fabs(v) > 1e6) return false;
    *out = v;
    return true;
}

static bool ScriptInt(const char *s, long *out)
{
    char *end;
    long v = strtol(s, &end, 0);
    if (end == s || *end) return false;
    *out = v;
    return true;
}

// A script line reference, "[<file>:]<n>": the scene's map-text file (no file: the main one; -1: the
// map has no such file) and the line number. False: not a line reference
static bool ScriptLine(const char *s, int *file, long *line)
{
    const char *colon = strrchr(s, ':');
    *file = 0;
    if (!colon) return ScriptInt(s, line);
    if (!ScriptInt(colon + 1, line)) return false;
    char *path = MS_StrNDup(s, (size_t)(colon - s));
    char *norm = path ? TargetPath(path) : NULL;
    *file = norm ? MS_MapFileFind(scene, norm) : -1;
    free(norm);
    free(path);
    return true;
}

// ScriptLine, or the range `[<file>:]<a>-<b>` (lines a to b, b >= a): *line .. *last
static bool ScriptLineRange(const char *s, int *file, long *line, long *last)
{
    const char *colon = strrchr(s, ':');
    const char *dash = strchr(colon ? colon + 1 : s, '-');
    if (!dash || dash == (colon ? colon + 1 : s)) {
        if (!ScriptLine(s, file, line)) return false;
        *last = *line;
        return true;
    }
    char *head = MS_StrNDup(s, (size_t)(dash - s));
    bool ok = head && ScriptLine(head, file, line) && ScriptInt(dash + 1, last) && *last >= *line;
    free(head);
    return ok;
}

// The pivot words of a script line, w[from .. n): `<x> <y> <z>`, `center`, `face <±a>`, `edge <±a> <±b>`,
// `corner <±x> <±y> <±z>` or `remove`, into op's pivotForm / pivotSign / pivot. False: not one
static bool ScriptPivot(char **w, int from, int n, EditOp *op)
{
    int k = n - from;
    op->pivotForm = MS_PIVOT_DEFAULT;
    if (k == 1 && strcmp(w[from], "remove") == 0) return true;
    if (k == 3 && ScriptNum(w[from], &op->pivot[0]) && ScriptNum(w[from + 1], &op->pivot[1]) && ScriptNum(w[from + 2], &op->pivot[2])) {
        op->pivotForm = MS_PIVOT_POINT;
        return true;
    }
    static const char *const WORDS[] = { "center", "face", "edge", "corner" };
    int f = 0;
    while (f < 4 && (k < 1 || strcmp(w[from], WORDS[f]) != 0)) f++;
    if (f == 4 || k != 1 + f) return false;
    for (int i = 0; i < f; i++) {
        int a, s;
        if (!PivotAxisWord(w[from + 1 + i], (int)strlen(w[from + 1 + i]), &a, &s) || op->pivotSign[a]) return false;
        op->pivotSign[a] = (signed char)s;
    }
    op->pivotForm = (unsigned char)(MS_PIVOT_CENTER + f);
    return true;
}

// One frame's worth of preview: the selection shifted by delta (boxes, models, lights), or
// transformed by op as the transform modal previews it (op != NULL: MapEditPreviewTransform),
// from their transforms when the preview began (the script's `preview move / turn / scale`)
static bool ScriptPreview(const ObjList *sel, const double delta[3], const EditOp *op, bool *begun, MS_Transform **tr, int *trCount)
{
    // (the selection changed since the preview began: its transforms are those of other objects)
    if (*begun && sel->n != *trCount) return false;
    if (!*begun) {
        free(*tr);
        *tr = malloc(sizeof(MS_Transform) * (sel->n > 0 ? (size_t)sel->n : 1));
        if (!*tr || !MS_EditPreviewBegin(scene, sel->v, sel->n)) return false;
        for (int i = 0; i < sel->n; i++) (*tr)[i] = scene->entityTransforms[MS_ObjectEntity(scene, sel->v[i])];
        *trCount = sel->n;
        *begun = true;
    }
    MS_Transform *t = malloc(sizeof(MS_Transform) * (sel->n > 0 ? (size_t)sel->n : 1));
    unsigned char *cls = op ? malloc(sel->n > 0 ? (size_t)sel->n : 1) : NULL;
    if (!t || (op && !cls)) { free(t); free(cls); return false; }
    if (op) MapEditClassify(sel->v, sel->n, cls);
    for (int i = 0; i < sel->n; i++) {
        t[i] = (*tr)[i];
        if (op) { MapEditPreviewTransform(op, cls[i], &(*tr)[i], &t[i]); continue; }
        t[i].position.x += (float)delta[0];
        t[i].position.y += (float)delta[1];
        t[i].position.z += (float)delta[2];
    }
    bool ok = MS_EditPreviewSet(scene, t);
    free(t);
    free(cls);
    return ok;
}

// The raw script line after its first `words` words (quotes kept, as written), without a comment outside
// "quotes" and without trailing blanks (raw is cut there)
static char *RawRest(char *raw, int words)
{
    char *p = raw;
    for (int i = 0; i < words; i++) {
        p += strspn(p, " \t");
        if (*p == '"') { char *q = strchr(p + 1, '"'); p = q ? q + 1 : p + strlen(p); }
        else p += strcspn(p, " \t");
    }
    p += strspn(p, " \t");
    bool quoted = false;
    char *e = p;
    for (; *e && (quoted || *e != '#'); e++) if (*e == '"') quoted = !quoted;
    while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
    *e = '\0';
    return p;
}

// --apply-edits' `variation <v>` (a noGpu scene, no working copy): the map loaded again in variation v
// (the scene the caller gave becomes this one: MapEditRunScript's scene after it). False: MS_LastError()
static bool ScriptReloadIn(int v)
{
    MS_LoadOptions opt = { .noGpu = true, .variation = v };
    MS_Scene *again = MS_Load(scene->path, &opt);
    if (!again) return false;
    MS_Unload(scene);
    scene = again;
    return true;
}

// The edit script, file mode (E without a working copy: --apply-edits) or live (--edit-script)
static int RunScript(MapEditor *E, const char *scriptPath, bool live)
{
    int size;
    char *text = ReadFileBytes(scriptPath, &size);
    if (!text) { fprintf(stderr, "monolith: cannot read the edit script %s\n", scriptPath); return 1; }
    ObjList sel = { 0 };
    signed char status = 0;
    int lineNo = 0;
    bool previewing = false;
    MS_Transform *previewFrom = NULL;
    int previewCount = 0;
    int noteSel = -1;           // `select note ...`: the selected note (MS_Scene.notes index; then sel is empty)
    int variation = MS_GetVariation(scene);     // `variation <n|name>`: the variation the ops edit in
    char *save = text;
    while (save && *save && status == 0) {
        char *line = save, *nl = strchr(save, '\n');
        if (nl) { *nl = '\0'; save = nl + 1; } else save = NULL;
        lineNo++;
        char *w[12];
        char *raw = MS_StrDup(line);     // (material-set and the paint ops read their words as written)
        int n = ScriptWords(line, w, 12);
        if (n == 0 || !raw) { free(raw); continue; }
        MonoMsg msg = { 0 };      // what the line did, or why it failed
        char matName[256] = "", atlasBuf[MS_PATH_MAX] = "";
        bool ok = false, wentLive = false;
        EditOp op = { 0 };
        bool isEdit = false;
        // `preview turn ...` / `preview scale ...`: the op as the transform modal previews it
        bool previewOp = live && n >= 3 && strcmp(w[0], "preview") == 0 &&
                         (strcmp(w[1], "turn") == 0 || strcmp(w[1], "scale") == 0 || strcmp(w[1], "rotation") == 0);
        if (previewOp) memmove(w, w + 1, sizeof(char *) * (size_t)--n);
        if (n < 0) MsgSetStatic(&msg, "unterminated string");
        else if (strcmp(w[0], "select") == 0 && n >= 3 && strcmp(w[1], "note") == 0) {
            // select note <i> | select note line [<file>:]<n>: a note (no object: the object selection empties)
            long a = -1;
            int file = 0;
            sel.n = 0;
            noteSel = -1;
            if (n == 3 && ScriptInt(w[2], &a)) noteSel = a >= 0 && a < scene->noteCount ? (int)a : -1;
            else if (n == 4 && strcmp(w[2], "line") == 0 && ScriptLine(w[3], &file, &a) && file >= 0) noteSel = MapEditNoteAt(file, (int)a);
            ok = noteSel >= 0;
            if (ok) MsgSetf(&msg, "note %d selected (line %s%s%d)", noteSel, LINE_AT(scene->notes[noteSel].file, scene->notes[noteSel].line));
            else MsgSetStatic(&msg, "select note <i> | select note line [<file>:]<n> (no such note)");
        } else if (strcmp(w[0], "select") == 0 || strcmp(w[0], "also") == 0) {
            if (strcmp(w[0], "select") == 0) sel.n = 0;
            noteSel = -1;
            long a = 0, b = -1, last = 0;
            int file = 0;
            bool noFile = false;        // (a line of a file the map doesn't have: its own message)
            if (n == 2 && strcmp(w[1], "none") == 0) { sel.n = 0; ok = true; }
            else if (n >= 3 && strcmp(w[1], "line") == 0 && ScriptLineRange(w[2], &file, &a, &last) &&
                     (n == 3 || (n == 5 && strcmp(w[3], "copy") == 0 && ScriptInt(w[4], &b)))) {
                for (int e = 0; file >= 0 && e < scene->entityCount; e++)
                    if (scene->entitySources[e].line >= a && scene->entitySources[e].line <= last &&
                        scene->entitySources[e].file == file &&
                        (b < 0 || scene->entitySources[e].copy == b))
                        ListAdd(&sel, scene->entityObjects[e]);
                ok = file >= 0;
                noFile = !ok;
                if (noFile) MsgSetf(&msg, "select line: the map has no map-text file \"%.*s\"", (int)(strrchr(w[2], ':') - w[2]), w[2]);
            } else if (n == 3 && strcmp(w[1], "group") == 0) {
                // (every object whose group has this name: all the group's lines, in any file)
                for (int e = 0; e < scene->entityCount; e++) {
                    const MS_Ref *r = MS_ObjectRef(scene, scene->entityObjects[e]);
                    if (r && r->group >= 0 && r->group < scene->groupCount && strcmp(scene->groups[r->group], w[2]) == 0)
                        ListAdd(&sel, scene->entityObjects[e]);
                }
                ok = true;
            } else if (n >= 3 && strcmp(w[1], "id") == 0 && ScriptInt(w[2], &a) &&
                       (n == 3 || (n == 5 && strcmp(w[3], "index") == 0 && ScriptInt(w[4], &b)))) {
                for (int e = 0; e < scene->entityCount; e++)
                    if (scene->entityIds[e].stmt == (unsigned int)a && (b < 0 || scene->entityIds[e].index == b)) ListAdd(&sel, scene->entityObjects[e]);
                ok = true;
            } else if (n == 4 && strcmp(w[1], "entity") == 0) {
                char *end;
                unsigned long k = strtoul(w[2], &end, 16);
                if (!*end && ScriptInt(w[3], &b)) {
                    int e = MS_FindEntity(scene, (MS_EntityId){ (unsigned int)k, (int)b });
                    if (e >= 0) ListAdd(&sel, scene->entityObjects[e]);
                    ok = true;
                }
            }
            if (!ok && !noFile)
                MsgSetStatic(&msg, "select line [<file>:]<n>[-<m>] [copy <c>] | group \"<name>\" | id <n> [index <i>] | entity <hex> <index> | none");
            else if (ok) MsgSetf(&msg, "%d object%s selected", sel.n, sel.n == 1 ? "" : "s");
        } else if (strcmp(w[0], "note-add") == 0) {
            // note-add "<text>" <x> <y> <z> [size <px>] [color <r> <g> <b>]: after the selected note's line,
            // else the first selected object's, else at the end of the main file
            op.kind = EDIT_NOTE_ADD;
            op.noteText = n >= 5 ? w[1] : "";
            isEdit = n >= 5 && ScriptNum(w[2], &op.pos[0]) && ScriptNum(w[3], &op.pos[1]) && ScriptNum(w[4], &op.pos[2]);
            int k = 5;
            long v = 0;
            while (isEdit && k < n) {
                if (strcmp(w[k], "size") == 0 && k + 1 < n && ScriptInt(w[k + 1], &v) && v <= 1000) { op.noteSize = (int)v; k += 2; }
                else if (strcmp(w[k], "color") == 0 && k + 3 < n) {
                    op.noteHasColor = true;
                    for (int a = 0; a < 3; a++) {
                        isEdit = isEdit && ScriptInt(w[k + 1 + a], &v) && v <= 255;
                        op.noteColor[a] = (int)v;
                    }
                    k += 4;
                } else isEdit = false;
            }
            op.note = noteSel;
            op.noteWas = noteSel >= 0 ? scene->notes[noteSel].text : NULL;
            op.anchor = noteSel < 0 && sel.n > 0 ? sel.v[0] : (MS_ObjRef){ MS_OBJ_NONE, -1 };
            if (!isEdit) MsgSetStatic(&msg, "note-add \"<text>\" <x> <y> <z> [size <px>] [color <r> <g> <b>]");
        } else if (strcmp(w[0], "note-text") == 0) {
            op.kind = EDIT_NOTE_TEXT;
            op.noteText = n == 2 ? w[1] : "";
            isEdit = n == 2 && noteSel >= 0;
            if (!isEdit) MsgSetStatic(&msg, "note-text \"<text>\" (on the selected note: select note ...)");
        } else if (noteSel >= 0 && (strcmp(w[0], "move") == 0 || strcmp(w[0], "duplicate") == 0)) {
            op.kind = w[0][0] == 'm' ? EDIT_NOTE_MOVE : EDIT_NOTE_DUPLICATE;
            isEdit = n == 4 && ScriptNum(w[1], &op.delta[0]) && ScriptNum(w[2], &op.delta[1]) && ScriptNum(w[3], &op.delta[2]);
            if (!isEdit) MsgSetf(&msg, "%s <dx> <dy> <dz>", w[0]);
        } else if (noteSel >= 0 && strcmp(w[0], "remove") == 0 && n == 1) {
            op.kind = EDIT_NOTE_REMOVE;
            isEdit = true;
        } else if (noteSel >= 0 && strcmp(w[0], "id") == 0) {
            long v = 0;
            op.kind = EDIT_NOTE_ID;
            isEdit = n == 1 || (n == 2 && ScriptInt(w[1], &v) && v >= 1 && v <= 2147483647);
            op.id = (int)v;
            if (!isEdit) MsgSetStatic(&msg, "id [<n>] (1..2147483647; without n: the next free id)");
        } else if (strcmp(w[0], "move") == 0 || strcmp(w[0], "duplicate") == 0) {
            op.kind = w[0][0] == 'm' ? EDIT_MOVE : EDIT_DUPLICATE;
            isEdit = n == 4 && ScriptNum(w[1], &op.delta[0]) && ScriptNum(w[2], &op.delta[1]) && ScriptNum(w[3], &op.delta[2]);
            if (!isEdit) MsgSetf(&msg, "%s <dx> <dy> <dz>", w[0]);
        } else if (strcmp(w[0], "turn") == 0 || strcmp(w[0], "scale") == 0) {
            // turn <yaw> [<pitch> <roll>] [local] [pivot x y z]; scale <f> | <fx> <fy> <fz> [local] [pivot x y z]
            bool turn = w[0][0] == 't';
            op.kind = turn ? EDIT_ROTATE : EDIT_SCALE;
            int k = 1, nums = 0;
            double v[3] = { 0 };
            while (k < n && nums < 3 && ScriptNum(w[k], &v[nums])) { k++; nums++; }
            isEdit = nums == 1 || nums == 3;
            if (k < n && strcmp(w[k], "local") == 0) { op.local = true; k++; }
            if (k < n && strcmp(w[k], "pivot") == 0) {
                op.hasPivot = k + 3 < n && ScriptNum(w[k + 1], &op.pivot[0]) && ScriptNum(w[k + 2], &op.pivot[1]) &&
                              ScriptNum(w[k + 3], &op.pivot[2]);
                isEdit = isEdit && op.hasPivot;
                k += 4;
            }
            isEdit = isEdit && k == n;
            if (turn) {
                op.degrees = v[0];
                if (nums == 3) { op.pitch = v[1]; op.roll = v[2]; }
            } else
                for (int a = 0; a < 3; a++) op.factor[a] = v[nums == 3 ? a : 0];
            if (!isEdit)
                MsgSetStatic(&msg, turn ? "turn <yaw> [<pitch> <roll>] [local] [pivot <x> <y> <z>] (degrees)"
                                   : "scale <f> | <fx> <fy> <fz> [local] [pivot <x> <y> <z>]");
        } else if (strcmp(w[0], "rotation") == 0) {
            op.kind = EDIT_SET_ROTATION;
            isEdit = n == 4 && ScriptNum(w[1], &op.ypr[0]) && ScriptNum(w[2], &op.ypr[1]) && ScriptNum(w[3], &op.ypr[2]);
            if (!isEdit) MsgSetStatic(&msg, "rotation <yaw> <pitch> <roll> (degrees, each object about its own centre / origin; 0 0 0 resets)");
        } else if (strcmp(w[0], "size") == 0) {
            op.kind = EDIT_SIZE;
            isEdit = n == 4 && ScriptNum(w[1], &op.size[0]) && ScriptNum(w[2], &op.size[1]) && ScriptNum(w[3], &op.size[2]);
            if (!isEdit) MsgSetStatic(&msg, "size <sx> <sy> <sz> (metres about the box's centre, 0 keeps an axis)");
        } else if (strcmp(w[0], "remove") == 0 && n == 1) {
            op.kind = EDIT_REMOVE;
            isEdit = true;
        } else if (strcmp(w[0], "add") == 0) {
            op.kind = EDIT_ADD;
            op.modelPath = n == 5 ? w[1] : "";
            isEdit = n == 5 && ScriptNum(w[2], &op.pos[0]) && ScriptNum(w[3], &op.pos[1]) && ScriptNum(w[4], &op.pos[2]) && sel.n > 0;
            if (isEdit) op.anchor = sel.v[0];
            else MsgSetStatic(&msg, "add \"<model file>\" <x> <y> <z> (after the first selected object's line)");
        } else if (strcmp(w[0], "barrier-add") == 0) {
            // barrier-add <x0> <y0> <z0> <x1> <y1> <z1> [rot <y> <p> <r>]: after the first selected object's
            // line, else at the end of the main file's `# barriers` block
            op.kind = EDIT_BARRIER_ADD;
            isEdit = n == 7 || (n == 11 && strcmp(w[7], "rot") == 0);
            for (int i = 0; isEdit && i < 6; i++) isEdit = ScriptNum(w[1 + i], &op.corners[i]);
            op.hasRot = n == 11;
            for (int i = 0; isEdit && op.hasRot && i < 3; i++) isEdit = ScriptNum(w[8 + i], &op.ypr[i]);
            op.anchor = sel.n > 0 ? sel.v[0] : (MS_ObjRef){ MS_OBJ_NONE, -1 };
            if (!isEdit) MsgSetStatic(&msg, "barrier-add <x0> <y0> <z0> <x1> <y1> <z1> [rot <yaw> <pitch> <roll>]");
        } else if (strcmp(w[0], "shape-add") == 0) {
            // shape-add <kind> <cx> <y0> <cz> <sx> <sy> <sz>: after the first selected object's line, else
            // at the end of the main file (docs/editor-tools.md 2.7)
            op.kind = EDIT_SHAPE_ADD;
            op.shapeKind = -1;
            for (int k = 0; n == 8 && k < MS_SHAPE_KIND_COUNT; k++)
                if (strcmp(w[1], MsgNameOr(MS_ShapeKindName((MS_ShapeKind)k))) == 0) op.shapeKind = k;
            isEdit = n == 8 && op.shapeKind >= 0;
            for (int i = 0; isEdit && i < 3; i++) isEdit = ScriptNum(w[2 + i], &op.pos[i]) && ScriptNum(w[5 + i], &op.size[i]);
            op.anchor = sel.n > 0 ? sel.v[0] : (MS_ObjRef){ MS_OBJ_NONE, -1 };
            if (!isEdit) MsgSetStatic(&msg, "shape-add cube|sphere|cylinder|cone|capsule|plane <cx> <y0> <cz> <sx> <sy> <sz>");
        } else if (strcmp(w[0], "fogbank-add") == 0) {
            // fogbank-add <x> <y> <z> <sx> <sy> <sz> density <d> [<keys...>]: after the first selected object's
            // line, else at the end of the main file's `# fog banks` block
            op.kind = EDIT_FOG_BANK_ADD;
            isEdit = n >= 9;
            for (int i = 0; isEdit && i < 3; i++) isEdit = ScriptNum(w[1 + i], &op.pos[i]) && ScriptNum(w[4 + i], &op.size[i]);
            op.anchor = sel.n > 0 ? sel.v[0] : (MS_ObjRef){ MS_OBJ_NONE, -1 };
            if (isEdit) op.matKeys = RawRest(raw, 7);
            else MsgSetStatic(&msg, "fogbank-add <x> <y> <z> <sx> <sy> <sz> density <d> [rot ..] [color ..] [soft ..] [noise ..] [drift ..]");
        } else if (strcmp(w[0], "fogbank-set") == 0) {
            op.kind = EDIT_FOG_BANK_SET;
            op.matKeys = RawRest(raw, 1);
            isEdit = n >= 2;
            if (!isEdit) MsgSetStatic(&msg, "fogbank-set <keys...> (on the selected fogbank lines; \"-key\" removes one)");
        } else if (strcmp(w[0], "probe-add") == 0) {
            // probe-add <x> <y> <z> <sx> <sy> <sz> [<keys...>]: placed as fogbank-add, the block `# reflection probes`
            op.kind = EDIT_PROBE_ADD;
            isEdit = n >= 7;
            for (int i = 0; isEdit && i < 3; i++) isEdit = ScriptNum(w[1 + i], &op.pos[i]) && ScriptNum(w[4 + i], &op.size[i]);
            op.anchor = sel.n > 0 ? sel.v[0] : (MS_ObjRef){ MS_OBJ_NONE, -1 };
            if (isEdit) op.matKeys = n > 7 ? RawRest(raw, 7) : "";
            else MsgSetStatic(&msg, "probe-add <x> <y> <z> <sx> <sy> <sz> [eye <dx> <dy> <dz>] [rot ..] [fade <m>]");
        } else if (strcmp(w[0], "probe-set") == 0) {
            op.kind = EDIT_PROBE_SET;
            op.matKeys = RawRest(raw, 1);
            isEdit = n >= 2;
            if (!isEdit) MsgSetStatic(&msg, "probe-set <keys...> (on the selected probe lines; \"-key\" removes one)");
        } else if (strcmp(w[0], "material-set") == 0) {
            // material-set "<name>" <keys...> (docs/painting.md 10.3)
            op.kind = EDIT_MATERIAL_SET;
            char *p = raw + strspn(raw, " \t");
            p += strcspn(p, " \t");
            p += strspn(p, " \t");
            char *q = *p == '"' ? strchr(p + 1, '"') : NULL;
            if (q && q - p - 1 < (int)sizeof(matName)) {
                memcpy(matName, p + 1, (size_t)(q - p - 1));
                matName[q - p - 1] = '\0';
                p = q + 1;
            }
            p += strspn(p, " \t");
            // the keys: to the end of the line, without a comment outside "quotes" and trailing blanks
            bool quoted = false;
            char *e = p;
            for (; *e && (quoted || *e != '#'); e++) if (*e == '"') quoted = !quoted;
            while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
            *e = '\0';
            op.matName = matName;
            op.matKeys = p;
            isEdit = matName[0] && p[0];
            if (!isEdit) MsgSetStatic(&msg, "material-set \"<name>\" <keys...> (\"-key\" removes one)");
        } else if (strcmp(w[0], "paint-add") == 0 || strcmp(w[0], "paint-set") == 0 || strcmp(w[0], "paint-remove") == 0) {
            // paint-add "<material>"|own ["<atlas>"] faces <+x,...>|slot <N> <x> <y> <w> <h> [nearest]
            // paint-set "<material>"|own faces <+x,...>|slot <N> [<x> <y> <w> <h>] [nearest|trilinear]
            // paint-remove "<material>"|own [faces <+x,...>|slot <N>]      (docs/painting.md 10.3)
            op.kind = w[0][6] == 'a' ? EDIT_PAINT_ADD : w[0][6] == 's' ? EDIT_PAINT_SET : EDIT_PAINT_REMOVE;
            op.paint.slot = -1;
            op.paint.filter = -1;
            size_t rl = strlen(raw);
            while (rl > 0 && (raw[rl - 1] == '\r' || raw[rl - 1] == ' ' || raw[rl - 1] == '\t')) raw[--rl] = '\0';
            Stmt ps = { .text = raw, .len = (int)rl };
            bool okp = Tokenize(&ps) && ps.n >= 2;
            int t = 2;
            if (okp && ps.tok[1].quoted && ps.tok[1].e - ps.tok[1].s - 2 < (int)sizeof(matName)) {
                snprintf(matName, sizeof(matName), "%.*s", ps.tok[1].e - ps.tok[1].s - 2, raw + ps.tok[1].s + 1);
                op.paint.material = matName;
            } else if (!(okp && TokIs(&ps, 1, "own"))) okp = false;
            if (okp && op.kind == EDIT_PAINT_ADD && t < ps.n && ps.tok[t].quoted && ps.tok[t].e - ps.tok[t].s - 2 < (int)sizeof(atlasBuf)) {
                snprintf(atlasBuf, sizeof(atlasBuf), "%.*s", ps.tok[t].e - ps.tok[t].s - 2, raw + ps.tok[t].s + 1);
                op.paint.atlas = atlasBuf;
                t++;
            }
            if (okp && TokIs(&ps, t, "faces") && t + 1 < ps.n) {
                char faces[64];
                okp = TokCopy(&ps, t + 1, faces, sizeof(faces));
                for (char *f = faces; okp; ) {
                    size_t fl = strcspn(f, ",");
                    int face = -1;
                    for (int k = 0; k < 6; k++) if (fl == 2 && strncmp(f, PAINT_FACE_NAMES[k], 2) == 0) face = k;
                    okp = face >= 0 && !(op.paint.faces & (1u << face));
                    if (okp) op.paint.faces |= (unsigned char)(1u << face);
                    if (!f[fl]) break;
                    f += fl + 1;
                }
                t += 2;
            } else if (okp && TokIs(&ps, t, "slot")) {
                okp = TokInt(&ps, t + 1, &op.paint.slot);
                t += 2;
            } else if (op.kind != EDIT_PAINT_REMOVE) okp = false;
            if (okp && (op.kind == EDIT_PAINT_ADD || (op.kind == EDIT_PAINT_SET && t < ps.n && TokNum(&ps, t, NULL, NULL)))) {
                for (int k = 0; k < 4 && okp; k++) okp = TokInt(&ps, t + k, &op.paint.rect[k]);
                t += 4;
            }
            if (okp && t < ps.n && op.kind != EDIT_PAINT_REMOVE && (TokIs(&ps, t, "nearest") || (op.kind == EDIT_PAINT_SET && TokIs(&ps, t, "trilinear")))) {
                op.paint.nearest = TokIs(&ps, t, "nearest");
                op.paint.filter = (signed char)(op.paint.nearest ? 1 : 0);
                t++;
            }
            isEdit = okp && t == ps.n && (op.kind != EDIT_PAINT_ADD || !op.paint.material || op.paint.atlas);
            StmtFree(&ps);
            if (!isEdit)
                MsgSetStatic(&msg, op.kind == EDIT_PAINT_ADD ? "paint-add \"<material>\"|own [\"<atlas>\"] faces <+x,-x,...>|slot <N> <x> <y> <w> <h> [nearest]"
                                   : op.kind == EDIT_PAINT_SET ? "paint-set \"<material>\"|own faces <+x,...>|slot <N> [<x> <y> <w> <h>] [nearest|trilinear]"
                                   : "paint-remove \"<material>\"|own [faces <+x,...>|slot <N>]");
        } else if (strcmp(w[0], "move-to-file") == 0) {
            // move-to-file "<path>.map": the selection's lines into that part (an edit-script command only)
            op.kind = EDIT_MOVE_TO_FILE;
            op.filePath = n >= 2 ? w[1] : "";
            op.withComments = n == 3 && strcmp(w[2], "with-comments") == 0;
            isEdit = (n == 2 || op.withComments) && w[1][0];
            if (!isEdit) MsgSetStatic(&msg, "move-to-file \"<path>.map\" [with-comments] (a part of the map, or a new one; relative to the package)");
        } else if (strcmp(w[0], "pivot") == 0) {
            // pivot <x> <y> <z> | center | face <±a> | edge <±a> <±b> | corner <±x> <±y> <±z> | remove
            op.kind = EDIT_PIVOT;
            isEdit = ScriptPivot(w, 1, n, &op);
            if (!isEdit) MsgSetStatic(&msg, "pivot <x> <y> <z> | center | face <+-a> | edge <+-a> <+-b> | corner <+-x> <+-y> <+-z> | remove");
        } else if (strcmp(w[0], "movable") == 0) {
            op.kind = EDIT_MOVABLE;
            isEdit = n == 2 && (strcmp(w[1], "on") == 0 || strcmp(w[1], "off") == 0);
            op.movable = isEdit && w[1][1] == 'n';
            if (!isEdit) MsgSetStatic(&msg, "movable on|off");
        } else if (strncmp(w[0], "group-", 6) == 0) {
            // Groups as units (docs/editor-tools.md 3.2): group-rename "<old>" "<new>", group-delete "<name>",
            // group-new "<name>", group-move "<name>", group-duplicate "<name>" "<new>" <dx> <dy> <dz>,
            // group-pivot "<name>" <pivot words>|remove, group-id "<name>" [<n>|remove]
            const char *g = w[0] + 6;
            if (strcmp(g, "pivot") == 0) {
                op.kind = EDIT_GROUP_PIVOT;
                isEdit = n >= 3 && ScriptPivot(w, 2, n, &op);
                if (isEdit) op.groupName = w[1];
                else MsgSetStatic(&msg, "group-pivot \"<name>\" <x> <y> <z> | center | face <+-a> | edge <+-a> <+-b> | corner <+-x> <+-y> <+-z> | remove");
            } else if (strcmp(g, "id") == 0) {
                long v = 0;
                op.kind = EDIT_GROUP_ID;
                isEdit = n == 2 || (n == 3 && (strcmp(w[2], "remove") == 0 || (ScriptInt(w[2], &v) && v >= 1 && v <= 2147483647)));
                op.id = n == 3 && strcmp(w[2], "remove") == 0 ? -1 : (int)v;
                if (isEdit) op.groupName = w[1];
                else MsgSetStatic(&msg, "group-id \"<name>\" [<n> | remove] (1..2147483647; without n: the next free id)");
            } else if (strcmp(g, "rename") == 0) {
                op.kind = EDIT_GROUP_RENAME;
                isEdit = n == 3;
                if (isEdit) { op.groupName = w[1]; op.groupNew = w[2]; }
                else MsgSetStatic(&msg, "group-rename \"<old>\" \"<new>\"");
            } else if (strcmp(g, "delete") == 0 || strcmp(g, "move") == 0) {
                op.kind = g[0] == 'd' ? EDIT_GROUP_DELETE : EDIT_GROUP_MOVE;
                isEdit = n == 2;
                if (isEdit) op.groupName = w[1];
                else MsgSetStatic(&msg, g[0] == 'd' ? "group-delete \"<name>\"" : "group-move \"<name>\" (the selection's lines into that group)");
            } else if (strcmp(g, "new") == 0) {
                op.kind = EDIT_GROUP_NEW;
                isEdit = n == 2;
                if (isEdit) op.groupNew = w[1];
                else MsgSetStatic(&msg, "group-new \"<name>\" (the selection's lines into a new group at the end of their file)");
            } else if (strcmp(g, "duplicate") == 0) {
                op.kind = EDIT_GROUP_DUPLICATE;
                isEdit = n == 6 && ScriptNum(w[3], &op.delta[0]) && ScriptNum(w[4], &op.delta[1]) && ScriptNum(w[5], &op.delta[2]);
                if (isEdit) { op.groupName = w[1]; op.groupNew = w[2]; }
                else MsgSetStatic(&msg, "group-duplicate \"<name>\" \"<new>\" <dx> <dy> <dz>");
            } else MsgSetf(&msg, "unknown command '%s' (group-rename group-delete group-new group-move group-duplicate group-pivot group-id)", w[0]);
        } else if (strcmp(w[0], "id") == 0 && n == 2 && strcmp(w[1], "remove") == 0) {
            op.kind = EDIT_ID_REMOVE;
            isEdit = true;
        } else if (strcmp(w[0], "id") == 0) {
            long v = 0;
            op.kind = EDIT_ID;
            isEdit = n == 1 || (n == 2 && ScriptInt(w[1], &v) && v >= 1 && v <= 2147483647);
            op.id = (int)v;
            if (!isEdit) MsgSetStatic(&msg, "id [<n>] (1..2147483647; without n: the next free id for each line without one)");
        } else if (strcmp(w[0], "variant") == 0) {
            // variant "<v>" <numbers or keys…> | no <key> | -<key> | remove (docs/variations.md 8.3)
            op.kind = EDIT_VARIANT;
            op.varName = n >= 3 ? w[1] : "";
            op.varRemove = n == 3 && strcmp(w[2], "remove") == 0;
            op.varText = n >= 3 ? RawRest(raw, 2) : "";
            isEdit = n >= 3;
            if (!isEdit) MsgSetStatic(&msg, "variant \"<variation>\" <numbers or keys...> | no <key> | -<key> | -numbers | remove");
        } else if (strcmp(w[0], "presence") == 0) {
            // presence only|except "<v>"… | presence remove
            op.kind = EDIT_PRESENCE;
            op.presenceKind = n >= 3 && strcmp(w[1], "only") == 0 ? 1 : n >= 3 && strcmp(w[1], "except") == 0 ? 2 : 0;
            op.varText = op.presenceKind ? RawRest(raw, 2) : "";
            isEdit = op.presenceKind != 0 || (n == 2 && strcmp(w[1], "remove") == 0);
            if (!isEdit) MsgSetStatic(&msg, "presence only|except \"<variation>\"... | presence remove");
        } else if (strcmp(w[0], "variation-add") == 0) {
            // variation-add <n> "<name>" [parent "<p>"]
            long num = -1;
            op.kind = EDIT_VARIATION_ADD;
            isEdit = (n == 3 || (n == 5 && strcmp(w[3], "parent") == 0)) && ScriptInt(w[1], &num) && num >= 0 && num <= 1000000;
            op.id = (int)num;
            op.varName = n >= 3 ? w[2] : "";
            op.varNew = n == 5 ? w[4] : NULL;
            if (!isEdit) MsgSetStatic(&msg, "variation-add <n> \"<name>\" [parent \"<parent>\"]");
        } else if (strcmp(w[0], "variation-rename") == 0 || strcmp(w[0], "variation-remove") == 0) {
            bool rename = w[0][12] == 'n';
            op.kind = rename ? EDIT_VARIATION_RENAME : EDIT_VARIATION_REMOVE;
            isEdit = n == (rename ? 3 : 2);
            op.varName = n >= 2 ? w[1] : "";
            op.varNew = rename && n == 3 ? w[2] : NULL;
            if (!isEdit) MsgSetStatic(&msg, rename ? "variation-rename \"<old>\" \"<new>\"" : "variation-remove \"<name>\"");
        } else if (strcmp(w[0], "in-env") == 0) {
            // in-env "<v>" <key> <value…> | <key> remove
            op.kind = EDIT_IN_ENV;
            op.varName = n >= 4 ? w[1] : "";
            op.varRemove = n == 4 && strcmp(w[3], "remove") == 0;
            op.varText = n >= 4 ? (op.varRemove ? w[2] : RawRest(raw, 2)) : "";
            isEdit = n >= 4;
            if (!isEdit) MsgSetStatic(&msg, "in-env \"<variation>\" <key> <value...> | <key> remove");
        } else if (strcmp(w[0], "in-swap") == 0) {
            // in-swap "<v>" ["<group>"] "<a>" "<b>" | "<a>" remove
            op.kind = EDIT_IN_SWAP;
            op.varRemove = n >= 4 && strcmp(w[n - 1], "remove") == 0;
            int names = op.varRemove ? n - 2 : n - 1;      // (the quoted words after the command: v, [group], a, [b])
            bool group = op.varRemove ? names == 3 : names == 4;
            isEdit = (op.varRemove && (names == 2 || names == 3)) || (!op.varRemove && (names == 3 || names == 4));
            op.varName = n >= 2 ? w[1] : "";
            op.groupName = isEdit && group ? w[2] : NULL;
            op.matName = isEdit ? w[group ? 3 : 2] : "";
            op.varNew = isEdit && !op.varRemove ? w[group ? 4 : 3] : NULL;
            if (!isEdit) MsgSetStatic(&msg, "in-swap \"<variation>\" [\"<group>\"] \"<material>\" \"<becomes>\" | ... \"<material>\" remove");
        } else if (strcmp(w[0], "in-material") == 0) {
            // in-material "<v>" "<m>" <key value…> | remove
            op.kind = EDIT_IN_MATERIAL;
            op.varName = n >= 4 ? w[1] : "";
            op.matName = n >= 4 ? w[2] : "";
            op.varRemove = n == 4 && strcmp(w[3], "remove") == 0;
            op.varText = n >= 4 && !op.varRemove ? RawRest(raw, 3) : "";
            isEdit = n >= 4;
            if (!isEdit) MsgSetStatic(&msg, "in-material \"<variation>\" \"<material>\" <keys...> (\"-key\" removes one) | remove");
        } else if (strcmp(w[0], "variation") == 0) {
            // variation <n|name>: the variation on screen for the ops after it (docs/variations.md 8.3)
            long num = -1;
            int v = n == 2 ? (ScriptInt(w[1], &num) ? (int)num : MS_FindVariation(scene, w[1])) : -1;
            if (n != 2) MsgSetStatic(&msg, "variation <n|name>");
            else if (v < 0 || v >= MS_VariationCount(scene)) MsgSetf(&msg, "variation: the map has no variation \"%s\"", w[1]);
            else if (v == MS_GetVariation(scene)) ok = true;
            else if (live) MsgSetf(&msg, "variation: --edit-script edits in the variation the scene loaded in (\"%s\"): start it with --variation %s",
                                   MsgNameOr(MS_VariationName(scene, MS_GetVariation(scene))), w[1]);
            else if (MS_SetVariation(scene, v) || ScriptReloadIn(v)) ok = true;
            else MsgSetf(&msg, "variation: cannot load the map in \"%s\": %s", w[1], MS_LastError());
            if (ok) {
                variation = v;
                sel.n = 0;
                noteSel = -1;
                MsgSetf(&msg, "variation %d \"%s\" on screen (the selection is empty)", v, MsgNameOr(MS_VariationName(scene, v)));
            }
        } else if ((strcmp(w[0], "undo") == 0 || strcmp(w[0], "redo") == 0) && n == 1) {
            MS_EntityId *ids;
            int count;
            ok = (w[0][0] == 'u' ? MapEditUndo : MapEditRedo)(E, &ids, &count) != 1;     // (2: done, the auto save failed)
            MsgSetf(&msg, "%s", ok ? MapEditNote(E) : MS_LastError());
            if (ok) SelectIds(&sel, ids, count);
            if (ok) noteSel = -1;
            free(ids);
            wentLive = ok && live;
        } else if (strcmp(w[0], "print") == 0 && n == 1) {
            if (noteSel >= 0)
                printf("edits:   note %d line %s%s%d \"%s\"\n", noteSel, LINE_AT(scene->notes[noteSel].file, scene->notes[noteSel].line),
                       scene->notes[noteSel].text);
            for (int i = 0; i < sel.n; i++) {
                int e = MS_ObjectEntity(scene, sel.v[i]);
                const MS_Source *s = &scene->entitySources[e];
                printf("edits:   %08x:%d %s %d line %s%s%d copy %d part %d\n", scene->entityIds[e].stmt, scene->entityIds[e].index,
                       MsgNameOr(KindName(sel.v[i].kind)), sel.v[i].index, LINE_AT(s->file, s->line), s->copy, s->part);
            }
            MsgSetf(&msg, "%d selected", sel.n);
            if (live) {
                for (int i = 0; i < E->failedCount; i++) printf("edits:   failed: %s\n", E->failed[i].what);
                MsgSetf(&msg, "%d selected, %d unsaved edit%s, %d failed", sel.n, MapEditUnsaved(E),
                        MapEditUnsaved(E) == 1 ? "" : "s", E->failedCount);
            }
            ok = true;
        } else if (live && strcmp(w[0], "save") == 0 && n == 1) {
            unsigned char r = MapEditSave(E);
            ok = r != 2;        // (1, nothing to save, is no failure)
            MsgSetf(&msg, "%s", r == 2 ? MS_LastError() : MapEditNote(E));
        } else if (live && strcmp(w[0], "disk") == 0 && (n == 2 || n == 3)) {
            // The outside-change path: the map file (or the map-text file named, package-relative)
            // becomes that file's bytes, the editor's hot reload loads it (MS_Reload, as MS_Poll
            // would), and the unsaved edits are rebased
            int dsize;
            char *bytes = ReadFileBytes(w[1], &dsize);
            char *dest = n == 3 ? MapTextFullPath(w[2]) : MS_StrDup(scene->path);
            if (!bytes) MsgSetf(&msg, "cannot read %s", w[1]);
            else if (!dest || !WriteFileBytes(dest, bytes, dsize)) MsgSetf(&msg, "cannot write %s", dest ? dest : w[2]);
            else if (MS_Reload(scene, NULL) != MS_RELOADED) MsgSetf(&msg, "the reload failed: %s", MS_LastError());
            else if (MapEditUnsaved(E) == 0) {
                ok = MapEditBegin(E);
                sel.n = 0;
                noteSel = -1;           // (the reloaded map may have fewer notes)
                MsgSetf(&msg, "reloaded %s, no unsaved edits%s", w[1], ok ? "" : " (cannot edit it)");
            } else {
                MS_EntityId *ids;
                int count;
                int failed;
                unsigned char r = MapEditRebase(E, &ids, &count, &failed);
                MsgSetf(&msg, "%s", r >= 2 ? MS_LastError() : MapEditNote(E));     // (2, 3: nothing re-applied)
                SelectIds(&sel, ids, count);
                noteSel = -1;
                free(ids);
                printf("edits: %s:%d: %s\n", scriptPath, lineNo, MsgText(&msg));
                for (int i = 0; i < E->failedCount; i++) printf("edits:   failed: %s\n", E->failed[i].what);
                MsgSetf(&msg, "rebased: %d selected, %d unsaved, %d failed", sel.n, MapEditUnsaved(E), failed);
                ok = true;
            }
            free(bytes);
            free(dest);
        } else if (live && strcmp(w[0], "preview") == 0 && n == 2 && strcmp(w[1], "end") == 0) {
            MS_EditPreviewEnd(scene);
            previewing = false;
            MsgSetStatic(&msg, "preview ended (everything back)");
            ok = true;
        } else if (live && strcmp(w[0], "preview") == 0 && n == 5 && strcmp(w[1], "move") == 0) {
            double delta[3];
            ok = ScriptNum(w[2], &delta[0]) && ScriptNum(w[3], &delta[1]) && ScriptNum(w[4], &delta[2]) && sel.n > 0 &&
                 ScriptPreview(&sel, delta, NULL, &previewing, &previewFrom, &previewCount);
            MsgSetf(&msg, ok ? "preview: %d object%s shifted" : "preview move <dx> <dy> <dz> (needs a selection; refused?)",
                    sel.n, sel.n == 1 ? "" : "s");
        } else MsgSetf(&msg, "unknown command '%s' (select also move turn rotation scale size remove duplicate add barrier-add shape-add fogbank-add fogbank-set probe-add probe-set note-add note-text id material-set paint-add paint-set paint-remove move-to-file group-rename group-delete group-new group-move group-duplicate pivot movable group-pivot group-id variation variant presence variation-add variation-rename variation-remove in-env in-swap in-material undo redo print%s)", w[0],
                       live ? " save disk preview" : "");

        if (isEdit && previewOp) {
            ok = sel.n > 0 && ScriptPreview(&sel, NULL, &op, &previewing, &previewFrom, &previewCount);
            bool turned = op.kind == EDIT_ROTATE || op.kind == EDIT_SET_ROTATION;
            if (ok) MsgSetf(&msg, "preview: %d object%s %s", sel.n, sel.n == 1 ? "" : "s", turned ? "turned" : "scaled");
            else MsgSetf(&msg, "preview %s needs a selection (refused?)", turned ? "turn" : "scale");
        } else if (isEdit) {
            MS_EntityId *ids;
            int count;
            bool noteOp = op.kind >= EDIT_NOTE_ADD && op.kind <= EDIT_NOTE_ID;
            if (noteOp && op.kind != EDIT_NOTE_ADD) {
                op.note = noteSel;
                op.noteWas = scene->notes[noteSel].text;
            }
            op.variation = variation;
            ok = MapEditApply(E, sel.v, sel.n, &op, &ids, &count) != 1;     // (2: applied, the auto save failed)
            MsgSetf(&msg, "%s", ok ? MapEditNote(E) : MS_LastError());
            if (ok) SelectIds(&sel, ids, count);
            if (ok && noteOp) {
                sel.n = 0;
                noteSel = MapEditNoteAt(E->noteFile, E->noteLine);
            }
            free(ids);
            wentLive = ok && live;
            previewing = false;     // (an edit ends a running preview)
        }
        printf("edits: %s:%d: %s%s\n", scriptPath, lineNo, ok ? "" : "FAILED: ", MsgText(&msg));
        if (wentLive) {
            char stats[400];
            MapEditStatsText(&E->lastStats, stats, sizeof(stats));
            printf("monolith: live edit %s\n", stats);
        }
        if (!ok) status = 1;
        MsgFree(&msg);
        free(raw);
    }
    fflush(stdout);
    free(previewFrom);
    free(sel.v);
    free(text);
    return status;
}

int MapEditRunScript(const char *scriptPath)
{
    MapEditor E = { 0 };
    signed char status = (signed char)RunScript(&E, scriptPath, false);
    MapEditFree(&E);
    if (status == 0 && MapIdsWrite(scene) == 2) fprintf(stderr, "monolith: the id header stays as it was: %s\n", MS_LastError());
    return status;
}

int MapEditRunLiveScript(MapEditor *E, const char *scriptPath)
{
    if (!MapEditHasWork(E) && !MapEditBegin(E)) {
        fprintf(stderr, "monolith: --edit-script: %s has no map text to edit (a compiled map?)\n", scene->path);
        return 1;
    }
    return RunScript(E, scriptPath, true);
}

// #endregion

// ======================================================================================
// #region Paint steps (docs/painting.md 10)
// ======================================================================================

#define PAINT_HISTORY_CAP (512LL * 1024 * 1024)

// The paint in the history over PAINT_HISTORY_CAP: the oldest steps go from the bottom of the undo
// stack (text steps with them, so the order stays right); the save point moves with them. Returns
// how many went
static int TrimPaintHistory(MapEditor *E)
{
    if (!E->paintHooks.bytes) return 0;
    long long total = MapEditPaintBytes(E);
    int dropped = 0;
    while (total > PAINT_HISTORY_CAP && E->undoCount - dropped > 1) {
        EditStep *s = &E->undo[dropped];
        if (s->paint) total -= E->paintHooks.bytes(E->paintHooks.user, s->paint);
        // (a step the file has: the save point is one lower; one it doesn't: it stays unsaved)
        if (E->savedAt > 0) E->savedAt--;
        else { E->savedAt = -1; E->droppedUnsaved++; }
        FreeStep(E, s);
        dropped++;
    }
    if (dropped == 0) return 0;
    memmove(E->undo, E->undo + dropped, sizeof(EditStep) * (size_t)(E->undoCount - dropped));
    E->undoCount -= dropped;
    memset(E->undo + E->undoCount, 0, sizeof(EditStep) * (size_t)dropped);
    E->droppedSteps += dropped;
    return dropped;
}

// A paint step, with or without a text op (mapedit.h). paint is never NULL (a text edit without
// paint is MapEditApply: only that one auto-saves). Returns 0: pushed (note: its text); 1: not pushed,
// the paint released (why in MS_LastError()).
unsigned char MapEditPushPaint(MapEditor *E, const MS_ObjRef *sel, int selCount, const EditOp *op, PaintStep *paint,
                               const char *what, MS_EntityId **outSel, int *outSelCount)
{
    *outSel = NULL;
    *outSelCount = 0;
    unsigned char res = 1;
    if (!MapEditHasWork(E)) MS_SetError("painting needs the working copy (the map's text)");
    else if (E->workHash != scene->hash || E->loadVersion != scene->loadVersion)
        MS_SetError("the map was reloaded from disk: wait until the edits are re-applied");
    else if (op) {
        // (a paint step is never auto-saved by ApplyStep: 2 can't come back, it would count as pushed)
        res = ApplyStep(E, sel, selCount, op, &paint, outSel, outSelCount) == 1 ? 1 : 0;
        if (res == 0 && what && what[0]) {
            EditStep *top = &E->undo[E->undoCount - 1];
            char *both = MonoStrf("%s, %s", what, top->what);
            if (both) { free(top->what); top->what = both; }    // (out of memory: the op's text)
            MsgSetf(&E->note, "%s", top->what);
        }
    } else {
        // Paint alone: no text, the step only keeps the order with the text steps around it
        EditStep step = { 0 };
        EditStep *slot = MS_RESERVE(E->undo, E->undoCap, E->undoCount + 1) ? &E->undo[E->undoCount] : NULL;
        step.selBefore = malloc(sizeof(MS_EntityId) * (selCount > 0 ? (size_t)selCount : 1));
        step.selAfter = malloc(sizeof(MS_EntityId) * (selCount > 0 ? (size_t)selCount : 1));
        step.what = MS_StrDup(what && what[0] ? what : "painted");
        if (!slot || !step.selBefore || !step.selAfter || !step.what) {
            FreeStep(E, &step);
            MS_SetError("out of memory");
        } else {
            for (int i = 0; i < selCount; i++) {
                int e = MS_ObjectEntity(scene, sel[i]);
                if (e >= 0) step.selBefore[step.selBeforeCount++] = step.selAfter[step.selAfterCount++] = scene->entityIds[e];
            }
            step.hashBefore = step.hashAfter = E->workHash;
            step.paint = paint;
            paint = NULL;
            *outSel = CopyIds(step.selAfter, step.selAfterCount);
            *outSelCount = *outSel ? step.selAfterCount : 0;
            PushStep(E, slot, &step);
            MsgSetf(&E->note, "%s", E->undo[E->undoCount - 1].what);
            res = 0;
        }
    }
    if (paint && E->paintHooks.release) E->paintHooks.release(E->paintHooks.user, paint);
    if (res == 0) {
        int dropped = TrimPaintHistory(E);
        if (dropped > 0)
            MsgAppendf(&E->note, " (oldest %d undo step%s dropped: paint history over 512 MiB)", dropped, dropped == 1 ? "" : "s");
    }
    return res;
}

// One more paint op onto the top paint step (mapedit.h). Returns 0: amended (note: the op's text);
// 1: not amended, the step and the text as they were (why in MS_LastError()).
unsigned char MapEditAmendPaint(MapEditor *E, const MS_ObjRef *sel, int selCount, const EditOp *op)
{
    EditStep *top = MapEditHasWork(E) && E->undoCount > 0 ? &E->undo[E->undoCount - 1] : NULL;
    if (!top || !top->paint || top->hunkCount == 0 || top->hashAfter != E->workHash || E->workHash != scene->hash ||
        E->loadVersion != scene->loadVersion || E->savedAt >= E->undoCount) {
        MS_SetError("paint: nothing to add the edit to (the stroke's step is not on top any more)");
        return 1;
    }
    if (op->kind != EDIT_PAINT_ADD && op->kind != EDIT_PAINT_SET && op->kind != EDIT_PAINT_REMOVE) {
        MS_SetError("paint: only paint ops are added to a step");
        return 1;
    }
    Ctx C = { .op = op };
    Patch P = { 0 };
    EditStep part = { 0 }, both = { 0 };
    unsigned char res = 1;
    FSet work = { 0 }, after = { 0 }, before = { 0 };
    EditMore more = { .op = *op };
    if (!FSetFromWork(E, &work) || !PatchFromSet(&P, &work)) goto done;
    if (!BuildPatch(&C, &P, sel, selCount)) goto done;      // (the refusal is the last error)
    if (!MakeHunks(&P, &part)) { MS_SetError("out of memory"); goto done; }
    if (!FSetApply(&work, &part, false, true, &after) || !FSetApply(&work, top, true, false, &before)) goto done;
    if (!FSetDiffers(&work, &after)) { MS_SetError("%s: nothing changes", P.what); goto done; }
    more.material = op->paint.material ? MS_StrDup(op->paint.material) : NULL;
    more.atlas = op->paint.atlas ? MS_StrDup(op->paint.atlas) : NULL;
    more.op.paint.material = more.material;
    more.op.paint.atlas = more.atlas;
    // The step's text becomes, per file, one hunk from the text before it to the text after both: the
    // bytes between the common head and tail of the two
    bool okStrings = StepFromSets(&both, &before, &after) && (!op->paint.material || more.material) &&
                     (!op->paint.atlas || more.atlas) && MS_RESERVE(top->more, top->moreCap, top->moreCount + 1);
    if (!okStrings) { MS_SetError("out of memory"); goto done; }
    if (FSetLive(&after, &E->lastStats) != MS_RELOADED) {
        MS_SetError("the edit would break the map, not applied: %s", MS_LastError());
        goto done;
    }
    if (!CommitWork(E, &after)) { MapEditBegin(E); MS_SetError("out of memory"); goto done; }
    for (int i = 0; i < top->hunkCount; i++) { free(top->hunks[i].path); free(top->hunks[i].oldText); free(top->hunks[i].newText); }
    free(top->hunks);
    top->hunks = both.hunks;
    top->hunkCount = both.hunkCount;
    top->hunkCap = both.hunkCap;
    both.hunks = NULL;
    both.hunkCount = both.hunkCap = 0;
    top->hashAfter = scene->hash;
    top->more[top->moreCount++] = more;
    more.material = more.atlas = NULL;
    if (P.selByStmt) ResolveSelByStmt(P.sel, P.selCount);
    E->workHash = scene->hash;
    E->knownHash = scene->hash;
    MsgSetf(&E->note, "%s", P.what);
    res = 0;
done:
    free(more.material);
    free(more.atlas);
    FreeStep(E, &part);
    FreeStep(E, &both);
    FreePatch(&P);
    free(C.rw.sp);
    free(C.rw.pool.s);
    FSetFree(&before);
    FSetFree(&after);
    FSetFree(&work);
    return res;
}

long long MapEditPaintBytes(const MapEditor *E)
{
    long long total = 0;
    if (!E->paintHooks.bytes) return 0;
    for (int i = 0; i < E->undoCount; i++) if (E->undo[i].paint) total += E->paintHooks.bytes(E->paintHooks.user, E->undo[i].paint);
    for (int i = 0; i < E->redoCount; i++) if (E->redo[i].paint) total += E->paintHooks.bytes(E->paintHooks.user, E->redo[i].paint);
    for (int i = 0; i < E->lostCount; i++) if (E->lost[i].paint) total += E->paintHooks.bytes(E->paintHooks.user, E->lost[i].paint);
    return total;
}

bool MapEditDiskUnchanged(const MapEditor *E)
{
    bool same = true;
    for (int i = 0; same && i < E->fileCount; i++) {
        const MapEditFile *W = &E->files[i];
        if (!W->text) continue;
        char *full = MapTextFullPath(W->path);
        int size;
        char *disk = full && W->onDisk ? ReadFileBytes(full, &size) : NULL;
        same = full && (W->onDisk ? disk && Fnv1a64(disk, size) == W->diskHash : !FileExists(full));
        free(disk);
        free(full);
    }
    return same;
}

// #endregion
