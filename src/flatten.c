// --flatten-variation: the map's text with one variation written into it, line for line, so a plain
// load of the result is the map in that variation (docs/variations.md 6.2: the proof of every variations
// phase). It reads the variation lines itself (not through the runtime's resolve step), so the proof
// compares two readings of the same rules. Every output file has exactly its source's lines; a line the
// variation doesn't touch is copied byte for byte (its implicit entity key stays).
// Reference: docs/code/flatten.md
#include "flatten.h"

// --- Tokens (the parser's rules: words split at blanks, "..." one token without escapes, # ends the line)

typedef struct { const char *s; bool quoted; } Tok;

// A line split into tokens: its bytes copied into buf (heap, split in place)
typedef struct {
    char *buf;
    int bufCap;
    Tok *tok;
    int n, cap;
} Toks;

static bool Split(Toks *t, const char *line, int len)
{
    if (!MS_RESERVE(t->buf, t->bufCap, len + 1)) return false;
    memcpy(t->buf, line, (size_t)len);
    t->buf[len] = '\0';
    t->n = 0;
    char *p = t->buf;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#') break;
        if (!MS_RESERVE(t->tok, t->cap, t->n + 1)) return false;
        if (*p == '"') {
            char *close = strchr(p + 1, '"');
            if (!close) break;
            *close = '\0';
            t->tok[t->n++] = (Tok){ p + 1, true };
            p = close + 1;
            continue;
        }
        t->tok[t->n++] = (Tok){ p, false };
        while (*p && *p != ' ' && *p != '\t' && *p != '#') p++;
        if (*p == '#') { *p = '\0'; break; }
        if (*p) *p++ = '\0';
    }
    return true;
}

static bool Is(Tok t, const char *w) { return !t.quoted && strcmp(t.s, w) == 0; }

static bool IsNum(Tok t)
{
    if (t.quoted) return false;
    char *end;
    strtof(t.s, &end);
    return end != t.s && *end == '\0';
}

// A heap copy of a token list (the rules keep their values)
typedef struct { char **s; bool *q; int n; } Words;

static bool WordsOf(Words *w, const Tok *t, int n)
{
    *w = (Words){ calloc((size_t)(n > 0 ? n : 1), sizeof(char *)), calloc((size_t)(n > 0 ? n : 1), sizeof(bool)), 0 };
    if (!w->s || !w->q) return false;
    for (int i = 0; i < n; i++) {
        if (!(w->s[i] = MS_StrDup(t[i].s))) return false;
        w->q[i] = t[i].quoted;
        w->n = i + 1;
    }
    return true;
}

static void WordsFree(Words *w)
{
    for (int i = 0; i < w->n; i++) free(w->s[i]);
    free(w->s);
    free(w->q);
    *w = (Words){ 0 };
}

// --- The rules of the map's variations (what pass 1 collects)

typedef struct { int var; char *key; Words val; int file, line; } FEnv;           // in "<v>" env
typedef struct { char *key; int file, line; } FEnvLine;                          // the last `env <key>`
typedef struct { int var; char *mat; Words keys; } FMatIn;                       // in "<v>" material
typedef struct { char *name; int *file, *line; int n, cap, lineCap; } FMat;               // a material's lines
typedef struct { int var; char *group, *from, *to; } FSwap;
typedef struct { int var; char *group; bool hasShadow, shadow; char *material; } FKey;
typedef struct { int file, line; char *id; Words key; } FMatEdit;                // a key written into a material line

typedef struct {
    const MS_Scene *s;
    int v, *chain, depth;
    FEnv *env; int envCount, envCap;
    FEnvLine *envLines; int envLineCount, envLineCap;
    FMatIn *matIn; int matInCount, matInCap;
    FMat *mats; int matCount, matCap;
    FSwap *swaps; int swapCount, swapCap;
    FKey *keys; int keyCount, keyCap;
    FMatEdit *edits; int editCount, editCap;
    Toks t, u;                          // scratch: the line, another line
    // A mix (--flatten-group, --flatten-entity): the map's variation and chain (v, chain: the line's while
    // a line of the group or entity is written), the group and its variation, the entity (an explicit id,
    // a one-object line) and its variation, the mix materials the lines named ("<name> (<variation>)",
    // with their material and variation)
    int mapV, *mapChain, mapDepth;
    const char *mixGroup;
    int mixGroupV;
    long mixEntity;
    int mixEntityV;
    char **mixNames;
    int *mixMat, *mixVar, mixCount, mixCap, mixMatCap, mixVarCap;
} Flat;

// Whether variation u is in the target's chain (the target or a parent; 0 only for the target 0)
static bool InChain(const Flat *F, int u)
{
    if (F->v == 0) return u == 0;
    for (int k = 0; k < F->depth; k++) if (F->chain[k] == u) return true;
    return false;
}

// u's place in the chain (0 = outermost), -1 when it isn't in it
static int ChainPos(const Flat *F, int u)
{
    for (int k = 0; k < F->depth; k++) if (F->chain[k] == u) return k;
    return -1;
}

// The lines of a text: each line's start and length (without '\r'), a BOM skipped (*bom: its length)
typedef struct { int *start, *len; int n, cap, capLen; } Lines;

static bool LinesOf(Lines *L, const char *text, int size, int *bom)
{
    *L = (Lines){ 0 };
    int pos = 0;
    *bom = size >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    pos = *bom;
    while (pos < size) {
        int start = pos;
        while (pos < size && text[pos] != '\n') pos++;
        int len = pos - start;
        pos++;
        if (len > 0 && text[start + len - 1] == '\r') len--;
        if (!MS_RESERVE(L->start, L->cap, L->n + 1) || !MS_RESERVE(L->len, L->capLen, L->n + 1)) return false;
        L->start[L->n] = start;
        L->len[L->n++] = len;
    }
    return true;
}

static void LinesFree(Lines *L) { free(L->start); free(L->len); }

// The material's record by name (made on first sight); NULL when out of memory
static FMat *MatOf(Flat *F, const char *name)
{
    for (int i = 0; i < F->matCount; i++) if (strcmp(F->mats[i].name, name) == 0) return &F->mats[i];
    FMat *m = MS_PUSH(F->mats, F->matCount, F->matCap);
    if (!m) return NULL;
    *m = (FMat){ .name = MS_StrDup(name) };
    return m->name ? m : NULL;
}

// The tokens a material key takes after it (ParseMaterial's reading), from t[k]
static int MatKeyValues(const Tok *t, int k, int n)
{
    static const char *const ONE[] = { "shader", "albedo_map", "normal_map", "orm_map", "emission_map", "cull", "transparency",
                                       "prepass", "collide", "shadow", "blend", "wrap", "unlit", "instanced", "filter", "paint",
                                       "paint_filter", "inherit", "draw_distance" };
    int avail = n - k - 1, c = 0;
    const char *key = t[k].s;
    if (strcmp(key, "uniform") == 0) { c = 1; while (c < avail && IsNum(t[k + 1 + c])) c++; }
    else if (strcmp(key, "sampler") == 0 || strcmp(key, "data_sampler") == 0) c = 2;
    else {
        for (size_t i = 0; i < sizeof(ONE) / sizeof(ONE[0]); i++) if (strcmp(key, ONE[i]) == 0) c = 1;
        if (!c) while (c < avail && IsNum(t[k + 1 + c])) c++;
    }
    return c < avail ? c : avail;
}

// A material key's identity: uniforms and samplers by their names (a sampler and a data_sampler of one
// name are one), `inherit` per map, else the key (heap)
static char *MatKeyId(const Tok *t, int k, int n)
{
    const char *key = t[k].s;
    const char *arg = k + 1 < n ? t[k + 1].s : "";
    if (strcmp(key, "uniform") == 0) return MonoStrf("uniform %s", arg);
    if (strcmp(key, "sampler") == 0 || strcmp(key, "data_sampler") == 0) return MonoStrf("sampler %s", arg);
    if (strcmp(key, "inherit") == 0) return MonoStrf("inherit %s", arg);
    return MS_StrDup(key);
}

// Pass 1: file `file` in parse order (an import's file read where its line stands): the env lines, the
// material lines, and the variation rules
static bool Collect(Flat *F, int file)
{
    int size;
    const char *text = MS_MapText(F->s, file, &size);
    Lines L;
    int bom;
    if (!LinesOf(&L, text, size, &bom)) return false;
    bool ok = true;
    for (int i = 0; ok && i < L.n; i++) {
        ok = Split(&F->t, text + L.start[i], L.len[i]);
        Tok *t = F->t.tok;
        int n = F->t.n, line = i + 1;
        if (!ok || n == 0) continue;
        if (Is(t[0], "import") && n == 2) {
            int sub = MS_MapFileFind(F->s, t[1].s);
            if (sub > 0) ok = Collect(F, sub);
            ok = ok && Split(&F->t, text + L.start[i], L.len[i]);     // (the import's lines used the scratch)
        } else if (Is(t[0], "env") && n >= 2) {
            FEnvLine *e = NULL;
            for (int k = 0; k < F->envLineCount && !e; k++) if (strcmp(F->envLines[k].key, t[1].s) == 0) e = &F->envLines[k];
            if (!e && (e = MS_PUSH(F->envLines, F->envLineCount, F->envLineCap))) *e = (FEnvLine){ .key = MS_StrDup(t[1].s) };
            if (!e || !e->key) ok = false;
            else { e->file = file; e->line = line; }
        } else if (Is(t[0], "material") && n >= 2) {
            FMat *m = MatOf(F, t[1].s);
            ok = m && MS_RESERVE(m->file, m->cap, m->n + 1) && MS_RESERVE(m->line, m->lineCap, m->n + 1);
            if (ok) { m->file[m->n] = file; m->line[m->n++] = line; }
        } else if (Is(t[0], "in") && n >= 4) {
            int var = MS_FindVariation(F->s, t[1].s);
            if (Is(t[2], "env")) {
                FEnv *e = MS_PUSH(F->env, F->envCount, F->envCap);
                ok = e != NULL;
                if (ok) {
                    *e = (FEnv){ .var = var, .key = MS_StrDup(t[3].s), .file = file, .line = line };
                    ok = e->key && WordsOf(&e->val, &t[4], n - 4);
                }
            } else if (Is(t[2], "material")) {
                FMatIn *m = MS_PUSH(F->matIn, F->matInCount, F->matInCap);
                ok = m != NULL;
                if (ok) {
                    *m = (FMatIn){ .var = var, .mat = MS_StrDup(t[3].s) };
                    ok = m->mat && WordsOf(&m->keys, &t[4], n - 4);
                }
            } else if (Is(t[2], "swap") || (Is(t[2], "group") && n >= 7 && Is(t[4], "swap"))) {
                bool g = Is(t[2], "group");
                FSwap *x = MS_PUSH(F->swaps, F->swapCount, F->swapCap);
                ok = x != NULL;
                if (ok) {
                    *x = (FSwap){ .var = var, .group = g ? MS_StrDup(t[3].s) : NULL, .from = MS_StrDup(t[g ? 5 : 3].s),
                                  .to = MS_StrDup(t[g ? 6 : 4].s) };
                    ok = x->from && x->to && (!g || x->group);
                }
            } else if (Is(t[2], "group") && n >= 6) {
                FKey *k = NULL;
                for (int q = 0; q < F->keyCount && !k; q++)
                    if (F->keys[q].var == var && strcmp(F->keys[q].group, t[3].s) == 0) k = &F->keys[q];
                if (!k && (k = MS_PUSH(F->keys, F->keyCount, F->keyCap))) *k = (FKey){ .var = var, .group = MS_StrDup(t[3].s) };
                ok = k && k->group;
                if (ok && Is(t[4], "shadow")) { k->hasShadow = true; k->shadow = Is(t[5], "on"); }
                else if (ok) ok = (k->material = MS_StrDup(t[5].s)) != NULL;
            }
        }
    }
    LinesFree(&L);
    return ok;
}

// The material keys of the chain, in order (parents first, each in map order), each placed into the
// material's line that sets it last, else appended to its first line (F->edits)
static bool PlaceMaterialKeys(Flat *F)
{
    for (int c = 0; c < F->depth; c++)
        for (int i = 0; i < F->matInCount; i++) {
            const FMatIn *m = &F->matIn[i];
            if (m->var != F->chain[c]) continue;
            FMat *M = MatOf(F, m->mat);
            if (!M || M->n == 0) return false;
            Tok *kt = malloc(sizeof(Tok) * (size_t)(m->keys.n > 0 ? m->keys.n : 1));
            if (!kt) return false;
            for (int q = 0; q < m->keys.n; q++) kt[q] = (Tok){ m->keys.s[q], m->keys.q[q] };
            bool ok = true;
            for (int k = 0; ok && k < m->keys.n; ) {
                int nv = MatKeyValues(kt, k, m->keys.n);
                char *id = MatKeyId(kt, k, m->keys.n);
                ok = id != NULL;
                // An edit of this material's key already: replaced
                FMatEdit *e = NULL;
                for (int q = 0; ok && q < F->editCount && !e; q++) {
                    FMatEdit *x = &F->edits[q];
                    for (int r = 0; r < M->n && !e; r++)
                        if (x->file == M->file[r] && x->line == M->line[r] && strcmp(x->id, id) == 0) e = x;
                }
                if (ok && !e) {
                    // The line: the last of the material's lines that sets the key, else its first
                    int at = 0;
                    for (int r = M->n - 1; ok && r >= 0 && !at; r--) {
                        int size;
                        const char *text = MS_MapText(F->s, M->file[r], &size);
                        Lines L;
                        int bom;
                        ok = LinesOf(&L, text, size, &bom) && M->line[r] <= L.n &&
                             Split(&F->u, text + L.start[M->line[r] - 1], L.len[M->line[r] - 1]);
                        for (int q = 2; ok && q < F->u.n && !at; ) {
                            char *qid = MatKeyId(F->u.tok, q, F->u.n);
                            if (qid && strcmp(qid, id) == 0) at = r + 1;
                            free(qid);
                            q += 1 + MatKeyValues(F->u.tok, q, F->u.n);
                        }
                        LinesFree(&L);
                    }
                    int r = at > 0 ? at - 1 : 0;
                    e = ok ? MS_PUSH(F->edits, F->editCount, F->editCap) : NULL;
                    ok = e != NULL;
                    if (ok) *e = (FMatEdit){ .file = M->file[r], .line = M->line[r], .id = id };
                    id = NULL;
                } else if (e) WordsFree(&e->key);
                free(id);
                ok = ok && WordsOf(&e->key, &kt[k], 1 + nv);
                k += 1 + nv;
            }
            free(kt);
            if (!ok) return false;
        }
    return true;
}

// --- Writing a line

// The output text of one file (heap, grown)
typedef struct { char *b; int n, cap; } Out;

static bool Put(Out *o, const char *s, int len)
{
    if (!MS_RESERVE(o->b, o->cap, o->n + len + 1)) return false;
    memcpy(o->b + o->n, s, (size_t)len);
    o->n += len;
    o->b[o->n] = '\0';
    return true;
}

static bool PutS(Out *o, const char *s) { return Put(o, s, (int)strlen(s)); }

// Tokens as the map writes them (one blank between, strings in double quotes)
static bool PutToks(Out *o, const Tok *t, int n)
{
    bool ok = true;
    for (int i = 0; ok && i < n; i++) {
        if (i) ok = PutS(o, " ");
        ok = ok && (t[i].quoted ? PutS(o, "\"") && PutS(o, t[i].s) && PutS(o, "\"") : PutS(o, t[i].s));
    }
    return ok;
}

// --- Object lines

enum { K_BOX, K_BLOCK, K_STAIRS, K_WAFFLE, K_BARRIER, K_SHAPE, K_MODEL, K_LIGHT, K_FOG_BANK, K_PROBE, K_KINDS };
static const char *const KINDS[K_KINDS] = { "box", "block", "stairs", "waffle", "barrier", "shape", "model", "light", "fogbank", "probe" };

static int KindOf(Tok t)
{
    for (int k = 0; k < K_KINDS; k++) if (Is(t, KINDS[k])) return k;
    return -1;
}

// The values of key t[k] of an object line (the line's parser's reading)
static int KeyValues(const Tok *t, int k, int n)
{
    const char *key = t[k].s;
    int avail = n - k - 1, c = 0;
    if (t[k].quoted || avail <= 0) return 0;
    const Tok *v = &t[k + 1];
    if (strcmp(key, "pivot") == 0) c = IsNum(v[0]) ? 3 : Is(v[0], "face") ? 2 : Is(v[0], "edge") ? 3 : Is(v[0], "corner") ? 4 : 1;
    else if (strcmp(key, "collide") == 0) {
        if (Is(v[0], "box")) while (c < avail && Is(v[c], "box")) c += 7;
        else c = 1;
    } else if (strcmp(key, "material") == 0 || strncmp(key, "material.", 9) == 0 || strcmp(key, "model") == 0 ||
               strcmp(key, "shape") == 0 || strcmp(key, "origin") == 0 || strcmp(key, "shadow") == 0 || strcmp(key, "macro") == 0) c = 1;
    else if (strcmp(key, "movable") == 0) c = 0;
    else while (c < avail && IsNum(v[c])) c++;
    return c < avail ? c : avail;
}

// A key with its values in a line being rebuilt
// (t NULL: its tokens are `own`; never a pointer to own, which a grown or shifted list would leave behind)
typedef struct { const Tok *t; int n; Tok own[2]; } Part;

static const Tok *PartToks(const Part *x) { return x->t ? x->t : x->own; }

typedef struct {
    Part *p;
    int n, cap;
} Parts;

static int PartFind(const Parts *P, const char *key)
{
    for (int i = 0; i < P->n; i++) if (strcmp(PartToks(&P->p[i])[0].s, key) == 0) return i;
    return -1;
}

// Key `key` set to one value (a material name or on / off): the first part of the key replaced (the
// others dropped), else appended
static bool PartSet(Parts *P, const char *key, const char *value, bool quoted)
{
    int at = PartFind(P, key);
    if (at < 0) {
        if (!MS_RESERVE(P->p, P->cap, P->n + 1)) return false;
        at = P->n++;
    } else
        for (int i = P->n - 1; i > at; i--)
            if (strcmp(PartToks(&P->p[i])[0].s, key) == 0) { memmove(&P->p[i], &P->p[i + 1], sizeof(Part) * (size_t)(P->n - i - 1)); P->n--; }
    Part *x = &P->p[at];
    x->own[0] = (Tok){ key, false };
    x->own[1] = (Tok){ value, quoted };
    x->t = NULL;
    x->n = 2;
    return true;
}

// The value of a one-value key (NULL: not there)
static const char *PartValue(const Parts *P, const char *key)
{
    int at = PartFind(P, key);
    return at >= 0 && P->p[at].n > 1 ? PartToks(&P->p[at])[1].s : NULL;
}

// The material swap of `m` for an object of group g (NULL: none): the nearest variation of the chain
// that swaps it (the group's before the map's); m itself when none does
static const char *Swap(const Flat *F, const char *g, const char *m)
{
    if (!m) return NULL;
    for (int c = F->depth - 1; c >= 0; c--)
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < F->swapCount; i++) {
                const FSwap *x = &F->swaps[i];
                if (x->var != F->chain[c] || strcmp(x->from, m) != 0) continue;
                if (pass == 0 ? (g && x->group && strcmp(x->group, g) == 0) : !x->group) return x->to;
            }
    return m;
}

// Group g's keys in the target: the nearest variation of the chain that sets each one
static void GroupKeys(const Flat *F, const char *g, bool *hasShadow, bool *shadow, const char **material)
{
    *hasShadow = false;
    *material = NULL;
    for (int c = F->depth - 1; g && c >= 0; c--)
        for (int i = 0; i < F->keyCount; i++) {
            const FKey *k = &F->keys[i];
            if (k->var != F->chain[c] || strcmp(k->group, g) != 0) continue;
            if (k->hasShadow && !*hasShadow) { *hasShadow = true; *shadow = k->shadow; }
            if (k->material && !*material) *material = k->material;
        }
}

// The nearest variation of x's chain whose `in … material` lines give material m keys (0: none)
static int NearestMat(const Flat *F, const char *m, int x)
{
    for (int w = x; w > 0; w = F->s->variations[w].parent)
        for (int i = 0; i < F->matInCount; i++)
            if (F->matIn[i].var == w && strcmp(F->matIn[i].mat, m) == 0) return w;
    return 0;
}

// The material a line in a mix (F->v, not the map's variation) is drawn with for material m: m itself when
// m is the same in both variations, else its mix material "<m> (<v>)" (noted for the end of the main file).
// NULL when out of memory; m NULL stays NULL.
static const char *MixName(Flat *F, const char *m)
{
    if (!m || F->v == F->mapV || NearestMat(F, m, F->v) == NearestMat(F, m, F->mapV)) return m;
    char *name = MonoStrf("%s (%s)", m, MS_VariationName(F->s, F->v));
    if (!name) return NULL;
    for (int i = 0; i < F->mixCount; i++)
        if (strcmp(F->mixNames[i], name) == 0) { free(name); return F->mixNames[i]; }
    int mi = -1;
    for (int i = 0; i < F->matCount && mi < 0; i++) if (strcmp(F->mats[i].name, m) == 0) mi = i;
    if (mi < 0 || !MS_RESERVE(F->mixMat, F->mixMatCap, F->mixCount + 1) || !MS_RESERVE(F->mixVar, F->mixVarCap, F->mixCount + 1) ||
        !MS_RESERVE(F->mixNames, F->mixCap, F->mixCount + 1)) {
        free(name);
        return NULL;
    }
    F->mixMat[F->mixCount] = mi;
    F->mixVar[F->mixCount] = F->v;
    F->mixNames[F->mixCount++] = name;
    return name;
}

// An object line (t[0..n): its tokens; group, use: its file's scope) in the target: absent (a comment),
// or rebuilt with its variants, group keys and swaps written into it; untouched lines are copied
static bool ObjectLine(Flat *F, Out *o, const char *raw, int rawLen, Tok *t, int n, const char *group, const char *use)
{
    // The prefixes: id and repeat kept, only / except read and dropped
    Tok *pre = malloc(sizeof(Tok) * (size_t)n);
    Parts P = { 0 };
    if (!pre) return false;
    int np = 0, i = 0, pres = 0, presFirst = 0, presCount = 0;
    while (i < n && !t[i].quoted) {
        if (Is(t[i], "id")) { pre[np++] = t[i++]; if (i < n) pre[np++] = t[i++]; continue; }
        if (Is(t[i], "repeat")) {
            for (int k = 0; k < 5 && i < n; k++) pre[np++] = t[i++];
            if (i < n && Is(t[i], "from")) { pre[np++] = t[i++]; if (i < n) pre[np++] = t[i++]; }
            continue;
        }
        if (Is(t[i], "only") || Is(t[i], "except")) {
            pres = Is(t[i], "only") ? 1 : 2;
            presFirst = ++i;
            while (i < n && t[i].quoted) i++;
            presCount = i - presFirst;
            continue;
        }
        break;
    }
    int kw = i, kind = KindOf(t[kw]);
    bool ok = true;

    // A mix: a line of the group, or the entity's line, is written in its own variation (fog zones: the map's)
    int w = F->mapV;
    if (kind >= 0 && F->mixGroup && group && strcmp(group, F->mixGroup) == 0) w = F->mixGroupV;
    if (kind >= 0 && F->mixEntity > 0 && np >= 2 && Is(pre[0], "id") && strtol(pre[1].s, NULL, 10) == F->mixEntity) {
        if (np > 2 || kind == K_STAIRS || kind == K_WAFFLE) {
            fprintf(stderr, "monolith: --flatten-entity: line id %ld makes more than one object: pick a single-object line\n",
                    F->mixEntity);
            free(pre);
            return false;
        }
        w = F->mixEntityV;
    }
    if (w != F->v) {
        F->v = w;
        F->depth = 0;
        for (int x = w; x > 0; x = F->s->variations[x].parent) F->depth++;
        F->chain = malloc(sizeof(int) * (size_t)(F->depth > 0 ? F->depth : 1));
        if (!F->chain) { F->chain = F->mapChain; F->v = F->mapV; F->depth = F->mapDepth; free(pre); return false; }
        for (int x = w, k = F->depth; x > 0; x = F->s->variations[x].parent) F->chain[--k] = x;
        bool r = ObjectLine(F, o, raw, rawLen, t, n, group, use);
        free(F->chain);
        F->v = F->mapV;
        F->chain = F->mapChain;
        F->depth = F->mapDepth;
        free(pre);
        return r;
    }

    // Absent in the target: a comment
    if (pres) {
        bool named = false;
        for (int k = 0; k < presCount; k++) named = named || InChain(F, MS_FindVariation(F->s, t[presFirst + k].s));
        if ((pres == 1) != named) {
            ok = PutS(o, "# (absent in \"") && PutS(o, MS_VariationName(F->s, F->v)) && PutS(o, "\") ") && Put(o, raw, rawLen);
            free(pre);
            return ok;
        }
    }
    if (kind < 0) {         // a fog zone: the line without its prefix
        ok = pres ? PutToks(o, pre, np) && (np == 0 || PutS(o, " ")) && PutToks(o, &t[kw], n - kw) : Put(o, raw, rawLen);
        free(pre);
        return ok;
    }

    // The line as written: head (a shape's kind, a model's file, a light's type), numbers, keys
    int vat = n;
    for (int k = kw + 1; k < n && vat == n; k++) if (Is(t[k], "variant")) vat = k;
    bool changed = pres != 0 || vat < n;
    int h = kw + 1, need = kind == K_BOX || kind == K_BLOCK || kind == K_BARRIER || kind == K_SHAPE || kind == K_FOG_BANK || kind == K_PROBE ? 6 :
                           kind == K_STAIRS ? 7 : kind == K_WAFFLE ? 8 : 3;
    bool hasHead = kind == K_SHAPE || kind == K_MODEL || kind == K_LIGHT;
    Tok head = hasHead && h < vat ? t[h] : (Tok){ 0 };
    if (kind == K_LIGHT && Is(head, "spot")) need = 6;
    Tok nums[8];
    int nn = 0;
    for (int k = kw + 1 + (hasHead ? 1 : 0); ok && k < vat; ) {
        if (nn < need && IsNum(t[k])) { nums[nn++] = t[k++]; continue; }
        int c = KeyValues(t, k, vat);
        ok = MS_RESERVE(P.p, P.cap, P.n + 1);
        if (ok) P.p[P.n++] = (Part){ .t = &t[k], .n = 1 + c };
        k += 1 + c;
    }

    // The variants of the chain, in order: numbers replaced; keys replaced, added, removed
    bool setMaterial = false, setShadow = false;
    for (int c = 0; ok && c < F->depth; c++)
        for (int k = vat; k < n; ) {
            // one `variant "<v>"…` group: does it name chain[c]?
            int j = k + 1;
            bool mine = false;
            for (; j < n && t[j].quoted; j++) mine = mine || MS_FindVariation(F->s, t[j].s) == F->chain[c];
            int end = j;
            while (end < n && !Is(t[end], "variant")) end++;
            if (mine) {
                int q = j;
                if (q < end && IsNum(t[q])) {
                    for (nn = 0; q < end && IsNum(t[q]) && nn < 8; ) nums[nn++] = t[q++];
                }
                while (ok && q < end) {
                    bool no = Is(t[q], "no");
                    const Tok *key = &t[no ? q + 1 : q];
                    int vals = no ? 0 : KeyValues(t, q, end);
                    if (strcmp(key->s, "material") == 0 || strncmp(key->s, "material.", 9) == 0) setMaterial = true;
                    if (strcmp(key->s, "shadow") == 0) setShadow = true;
                    if (!no && ((kind == K_MODEL && strcmp(key->s, "model") == 0) || (kind == K_SHAPE && strcmp(key->s, "shape") == 0))) {
                        head = t[q + 1];
                    } else {
                        int at = -1, w = 0;
                        for (int r = 0; r < P.n; r++) {
                            if (strcmp(PartToks(&P.p[r])[0].s, key->s) == 0) { if (at < 0) at = w; continue; }
                            P.p[w++] = P.p[r];
                        }
                        P.n = w;
                        if (!no) {
                            ok = MS_RESERVE(P.p, P.cap, P.n + 1);
                            if (at < 0) at = P.n;
                            if (ok) {
                                memmove(&P.p[at + 1], &P.p[at], sizeof(Part) * (size_t)(P.n - at));
                                P.p[at] = (Part){ .t = &t[q], .n = 1 + vals };
                                P.n++;
                            }
                        }
                    }
                    q += no ? 2 : 1 + vals;
                }
            }
            k = end;
        }

    // The group keys (unless a variant set the key) and the swaps
    bool hasShadow, shadow = false;
    const char *gm;
    GroupKeys(F, group, &hasShadow, &shadow, &gm);
    if (setMaterial) gm = NULL;
    if (setShadow) hasShadow = false;
    if (ok && (kind <= K_WAFFLE || kind == K_SHAPE)) {
        const char *drawn = PartValue(&P, "material");
        if (!drawn) drawn = use;
        const char *m = MixName(F, Swap(F, group, gm ? gm : drawn));
        if (!m) ok = false;
        else if (strcmp(m, drawn) != 0) { ok = PartSet(&P, "material", m, true); changed = true; }
    } else if (ok && kind == K_MODEL) {
        const char *over = PartValue(&P, "material");
        if (!over && strcmp(use, "default") != 0) over = use;
        const char *m = MixName(F, Swap(F, group, gm ? gm : over));
        if (m && (!over || strcmp(m, over) != 0)) { ok = PartSet(&P, "material", m, true); changed = true; }
        for (int r = 0; ok && r < P.n; r++) {
            if (strncmp(PartToks(&P.p[r])[0].s, "material.", 9) != 0 || P.p[r].n < 2) continue;
            const char *sm = MixName(F, Swap(F, group, PartToks(&P.p[r])[1].s));
            if (!sm) { ok = false; break; }
            if (strcmp(sm, PartToks(&P.p[r])[1].s) == 0) continue;
            Part *x = &P.p[r];
            x->own[0] = PartToks(x)[0];
            x->own[1] = (Tok){ sm, true };
            x->t = NULL;
            x->n = 2;
            changed = true;
        }
    }
    if (ok && hasShadow && (kind == K_MODEL || kind == K_LIGHT)) {
        const char *cur = PartValue(&P, "shadow");
        const char *want = shadow ? "on" : "off";
        // (a light without the key has none, a model one: on)
        const char *had = cur ? cur : kind == K_MODEL ? "on" : "off";
        if (strcmp(had, want) != 0 || cur) { ok = PartSet(&P, "shadow", want, false); changed = changed || strcmp(had, want) != 0; }
    }

    // Untouched: copied as it is; else the rebuilt line
    if (ok && !changed) ok = Put(o, raw, rawLen);
    else if (ok) {
        ok = PutToks(o, pre, np) && (np == 0 || PutS(o, " ")) && PutToks(o, &t[kw], 1);
        if (ok && hasHead) ok = PutS(o, " ") && PutToks(o, &head, 1);
        if (ok && nn) ok = PutS(o, " ") && PutToks(o, nums, nn);
        for (int r = 0; ok && r < P.n; r++) ok = PutS(o, " ") && PutToks(o, PartToks(&P.p[r]), P.p[r].n);
    }
    free(pre);
    free(P.p);
    return ok;
}

static int CompareNames(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

// Mix material k in the order of the names (the runtime's order) as one `material` line (no newline): the
// material's lines as written (their keys in map order) with the keys of its variation's chain
static bool PutMixMaterial(Flat *F, Out *o, int k)
{
    char **names = malloc(sizeof(char *) * (size_t)F->mixCount);
    bool ok = names != NULL;
    for (int i = 0; ok && i < F->mixCount; i++) names[i] = F->mixNames[i];
    if (ok) qsort(names, (size_t)F->mixCount, sizeof(char *), CompareNames);
    int i = 0;
    while (ok && F->mixNames[i] != names[k]) i++;
    const FMat *M = ok ? &F->mats[F->mixMat[i]] : NULL;
    ok = ok && PutS(o, "material \"") && PutS(o, names[k]) && PutS(o, "\"");
    for (int r = 0; ok && r < M->n; r++) {
        int size, bom;
        const char *text = MS_MapText(F->s, M->file[r], &size);
        Lines L;
        ok = LinesOf(&L, text, size, &bom) && M->line[r] <= L.n &&
             Split(&F->u, text + L.start[M->line[r] - 1], L.len[M->line[r] - 1]);
        if (ok && F->u.n > 2) ok = PutS(o, " ") && PutToks(o, F->u.tok + 2, F->u.n - 2);
        LinesFree(&L);
    }
    int w = ok ? F->mixVar[i] : 0, depth = 0;
    for (int x = w; x > 0; x = F->s->variations[x].parent) depth++;
    for (int c = depth - 1; ok && c >= 0; c--) {
        int x = w;
        for (int q = 0; q < c; q++) x = F->s->variations[x].parent;
        for (int q = 0; ok && q < F->matInCount; q++) {
            const FMatIn *m = &F->matIn[q];
            if (m->var != x || strcmp(m->mat, M->name) != 0) continue;
            for (int z = 0; ok && z < m->keys.n; z++) {
                Tok v = { m->keys.s[z], m->keys.q[z] };
                ok = PutS(o, " ") && PutToks(o, &v, 1);
            }
        }
    }
    free(names);
    return ok;
}

// Pass 2: one file's lines in the target (its own scope: no group, the "default" material at its start)
static bool WriteFile(Flat *F, int file, const char *path)
{
    int size;
    const char *text = MS_MapText(F->s, file, &size);
    Lines L = { 0 };
    int bom;
    Out o = { 0 };
    char *group = NULL, *use = MS_StrDup("default");
    bool ok = use && LinesOf(&L, text, size, &bom) && (bom == 0 || Put(&o, text, bom));
    // A mix's materials go on the main file's `variation` lines and the blank and comment lines among and
    // right after them: defined where the runtime puts them in the material list, before every line that
    // uses them
    int slots = file == 0 ? 0 : -1, mixed = 0;
    for (int i = 0; ok && i < L.n; i++) {
        const char *raw = text + L.start[i];
        int len = L.len[i], line = i + 1;
        ok = Split(&F->t, raw, len);
        Tok *t = F->t.tok;
        int n = F->t.n;
        if (!ok) break;
        if (slots == 0 && n > 0 && Is(t[0], "variation")) slots = 1;
        if (slots == 1 && n > 0 && !Is(t[0], "variation")) slots = 2;
        if (slots == 1 && mixed < F->mixCount) {
            ok = PutMixMaterial(F, &o, mixed++) && PutS(&o, "\n");
            continue;
        }
        if (n == 0) { ok = Put(&o, raw, len) && PutS(&o, "\n"); continue; }

        // An env line or an `in … env` line that gets the target's value of its key
        const FEnv *win = NULL;
        bool envTarget = false;
        if (Is(t[0], "env") || (Is(t[0], "in") && n >= 4 && Is(t[2], "env"))) {
            const char *key = Is(t[0], "env") ? t[1].s : t[3].s;
            int best = -1;
            for (int k = 0; k < F->envCount; k++) {
                int pos = ChainPos(F, F->env[k].var);
                if (pos > best && strcmp(F->env[k].key, key) == 0) { best = pos; win = &F->env[k]; }
            }
            const FEnvLine *el = NULL;
            for (int k = 0; win && k < F->envLineCount && !el; k++) if (strcmp(F->envLines[k].key, key) == 0) el = &F->envLines[k];
            envTarget = win && (el ? el->file == file && el->line == line : win->file == file && win->line == line);
        }
        if (envTarget) {
            ok = PutS(&o, "env ") && PutS(&o, win->key);
            for (int k = 0; ok && k < win->val.n; k++) {
                Tok v = { win->val.s[k], win->val.q[k] };
                ok = PutS(&o, " ") && PutToks(&o, &v, 1);
            }
        } else if (Is(t[0], "variation") || Is(t[0], "in")) {
            ok = PutS(&o, "# ") && Put(&o, raw, len);
        } else if (Is(t[0], "material") && n >= 2) {
            // The chain's keys placed on this line: replaced where it sets them, else appended
            bool any = false;
            for (int k = 0; k < F->editCount && !any; k++) any = F->edits[k].file == file && F->edits[k].line == line;
            if (!any) ok = Put(&o, raw, len);
            else {
                ok = PutToks(&o, t, 2);
                bool *done = calloc((size_t)F->editCount + 1, sizeof(bool));
                ok = ok && done;
                for (int q = 2; ok && q < n; ) {
                    int nv = MatKeyValues(t, q, n);
                    char *id = MatKeyId(t, q, n);
                    const FMatEdit *e = NULL;
                    for (int k = 0; id && k < F->editCount; k++)
                        if (F->edits[k].file == file && F->edits[k].line == line && strcmp(F->edits[k].id, id) == 0) {
                            e = &F->edits[k];
                            done[k] = true;
                        }
                    // (the key's last occurrence on the line takes the value; earlier ones stay, overridden)
                    bool last = true;
                    for (int r = q + 1 + nv; e && r < n; ) {
                        char *rid = MatKeyId(t, r, n);
                        if (rid && strcmp(rid, id) == 0) last = false;
                        free(rid);
                        r += 1 + MatKeyValues(t, r, n);
                    }
                    free(id);
                    ok = PutS(&o, " ");
                    if (e && last)
                        for (int k = 0; ok && k < e->key.n; k++) {
                            Tok v = { e->key.s[k], e->key.q[k] };
                            ok = (k == 0 || PutS(&o, " ")) && PutToks(&o, &v, 1);
                        }
                    else ok = ok && PutToks(&o, &t[q], 1 + nv);
                    q += 1 + nv;
                }
                for (int k = 0; ok && k < F->editCount; k++) {
                    const FMatEdit *e = &F->edits[k];
                    if (done[k] || e->file != file || e->line != line) continue;
                    for (int q = 0; ok && q < e->key.n; q++) {
                        Tok v = { e->key.s[q], e->key.q[q] };
                        ok = PutS(&o, " ") && PutToks(&o, &v, 1);
                    }
                }
                free(done);
            }
        } else if (Is(t[0], "use") && n == 2) {
            free(use);
            ok = (use = MS_StrDup(t[1].s)) != NULL && Put(&o, raw, len);
        } else {
            // A group statement (its scope), a fog zone or an object line (with its prefixes), anything else as it is
            int k = 0;
            while (k < n && !t[k].quoted && (Is(t[k], "id") || Is(t[k], "repeat") || Is(t[k], "only") || Is(t[k], "except"))) {
                if (Is(t[k], "id")) k += 2;
                else if (Is(t[k], "repeat")) { k += 5; if (k < n && Is(t[k], "from")) k += 2; }
                else { k++; while (k < n && t[k].quoted) k++; }
            }
            if (k < n && Is(t[k], "group") && k + 1 < n) {
                free(group);
                ok = (group = MS_StrDup(t[k + 1].s)) != NULL && Put(&o, raw, len);
            } else if (k < n && (KindOf(t[k]) >= 0 || Is(t[k], "fogzone"))) ok = ObjectLine(F, &o, raw, len, t, n, group, use);
            else ok = Put(&o, raw, len);
        }
        ok = ok && PutS(&o, "\n");
    }
    LinesFree(&L);
    free(group);
    free(use);
    if (ok && path && file == 0 && mixed < F->mixCount) {
        fprintf(stderr, "monolith: --flatten-variation: %d mix materials, only %d lines from the first variation line on to "
                        "write them on\n", F->mixCount, mixed);
        ok = false;
    }
    if (ok && !path) {
        // (a dry pass: only the mix materials it names)
    } else if (ok) {
        // (a part's folder made as needed)
        const char *dir = GetDirectoryPath(path);
        if (dir[0] && !DirectoryExists(dir)) MakeDirectory(dir);
        FILE *f = fopen(path, "wb");
        ok = f && fwrite(o.b ? o.b : "", 1, (size_t)o.n, f) == (size_t)o.n;
        if (f && fclose(f) != 0) ok = false;
        if (!ok) fprintf(stderr, "monolith: --flatten-variation: cannot write %s\n", path);
    } else fprintf(stderr, "monolith: --flatten-variation: out of memory\n");
    free(o.b);
    return ok;
}

static void FlatFree(Flat *F)
{
    for (int i = 0; i < F->envCount; i++) { free(F->env[i].key); WordsFree(&F->env[i].val); }
    for (int i = 0; i < F->envLineCount; i++) free(F->envLines[i].key);
    for (int i = 0; i < F->matInCount; i++) { free(F->matIn[i].mat); WordsFree(&F->matIn[i].keys); }
    for (int i = 0; i < F->matCount; i++) { free(F->mats[i].name); free(F->mats[i].file); free(F->mats[i].line); }
    for (int i = 0; i < F->swapCount; i++) { free(F->swaps[i].group); free(F->swaps[i].from); free(F->swaps[i].to); }
    for (int i = 0; i < F->keyCount; i++) { free(F->keys[i].group); free(F->keys[i].material); }
    for (int i = 0; i < F->editCount; i++) { free(F->edits[i].id); WordsFree(&F->edits[i].key); }
    for (int i = 0; i < F->mixCount; i++) free(F->mixNames[i]);
    free(F->mixNames);
    free(F->mixMat);
    free(F->mixVar);
    free(F->env);
    free(F->envLines);
    free(F->matIn);
    free(F->mats);
    free(F->swaps);
    free(F->keys);
    free(F->edits);
    free(F->chain);
    free(F->t.buf);
    free(F->t.tok);
    free(F->u.buf);
    free(F->u.tok);
}

unsigned char FlattenVariation(const char *mapPath, const char *which, const char *outPath, const char *group,
                               const char *groupWhich, const char *entity, const char *entityWhich)
{
    // The map as written (its texts, its variations)
    MS_Scene *s = MS_Load(mapPath, &(MS_LoadOptions){ .noGpu = true });
    if (!s) {
        fprintf(stderr, "monolith: --flatten-variation: cannot load the map\n%s\n", MS_LastError());
        return 1;
    }
    if (MS_CompiledSource(s, NULL) != MS_SOURCE_TEXT) {
        fprintf(stderr, "monolith: --flatten-variation: %s is a compiled map: give its text (the .map file)\n", s->path);
        MS_Unload(s);
        return 1;
    }
    char *end;
    long n = strtol(which, &end, 10);
    int v = end != which && *end == '\0' && n >= 0 && n < MS_VariationCount(s) ? (int)n : MS_FindVariation(s, which);
    if (v < 0) {
        fprintf(stderr, "monolith: --flatten-variation %s: the map has no such variation (it has:", which);
        for (int k = 0; k < MS_VariationCount(s); k++) fprintf(stderr, " %d \"%s\"", k, MS_VariationName(s, k));
        fprintf(stderr, ")\n");
        MS_Unload(s);
        return 1;
    }

    // The chain (outermost parent first)
    Flat F = { .s = s, .v = v, .mapV = v };
    for (int w = v; w > 0; w = s->variations[w].parent) F.depth++;
    F.chain = malloc(sizeof(int) * (size_t)(F.depth > 0 ? F.depth : 1));
    bool ok = F.chain != NULL;
    for (int w = v, k = F.depth; ok && w > 0; w = s->variations[w].parent) F.chain[--k] = w;
    F.mapChain = F.chain;
    F.mapDepth = F.depth;

    // A mix: the group (by name) or the entity (an explicit id: `<id>:0`) in a variation of its own
    if (ok && group) {
        F.mixGroup = group;
        char *e2;
        long g = strtol(groupWhich, &e2, 10);
        F.mixGroupV = e2 != groupWhich && !*e2 && g >= 0 && g < MS_VariationCount(s) ? (int)g : MS_FindVariation(s, groupWhich);
        if (F.mixGroupV < 0 || MS_FindGroup(s, group) < 0) {
            fprintf(stderr, "monolith: --flatten-group \"%s\" %s: no such group or variation\n", group, groupWhich);
            ok = false;
        }
    }
    if (ok && entity) {
        long key = 0;
        int index = -1, used = 0;
        if (sscanf(entity, "%ld:%d%n", &key, &index, &used) != 2 || entity[used] || index != 0 || key <= 0 || key > 2147483647L) {
            fprintf(stderr, "monolith: --flatten-entity %s: give a line's explicit id and object 0 (<id>:0)\n", entity);
            ok = false;
        }
        F.mixEntity = key;
        char *e2;
        long ev = strtol(entityWhich, &e2, 10);
        F.mixEntityV = e2 != entityWhich && !*e2 && ev >= 0 && ev < MS_VariationCount(s) ? (int)ev : MS_FindVariation(s, entityWhich);
        if (ok && F.mixEntityV < 0) {
            fprintf(stderr, "monolith: --flatten-entity %s %s: no such variation\n", entity, entityWhich);
            ok = false;
        }
    }

    // Pass 1, the material keys placed, pass 2 per file
    ok = ok && Collect(&F, 0) && PlaceMaterialKeys(&F);
    if (!ok) fprintf(stderr, "monolith: --flatten-variation: out of memory\n");
    char *dir = MS_StrDup(GetDirectoryPath(outPath));     // (raylib's buffer is reused by every call)
    ok = ok && dir;
    // (the main file last: it ends with the mix materials every file's lines named)
    for (int i = MS_MapFileCount(s) - 1; ok && i >= 0; i--) {
        char *path = i == 0 ? MS_StrDup(outPath) : MonoStrf("%s/%s", dir[0] ? dir : ".", MS_MapFileAt(s, i)->path);
        ok = path && (i != 0 || WriteFile(&F, 0, NULL)) && WriteFile(&F, i, path);     // (the main file: a dry pass first)
        free(path);
    }
    free(dir);
    if (ok) printf("monolith: wrote %s in variation %d \"%s\" to %s (%d map-text file%s)\n", s->path, v, MS_VariationName(s, v),
                   outPath, MS_MapFileCount(s), MS_MapFileCount(s) == 1 ? "" : "s");
    FlatFree(&F);
    MS_Unload(s);
    return ok ? 0 : 1;
}
