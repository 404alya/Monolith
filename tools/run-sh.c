// tools/run-sh.c -> build/run-sh.o: the shell every Claude session's commands run through (the PreToolUse
// hook in .claude/settings.json). It behaves like `bash -c` but first checks the command line against the
// guard rails (AGENTS.md) and refuses with "run-sh: refused: <rule>: <word>; <what to do instead>", exit 126.
// A guard against ordinary mistakes, not a sandbox: the checks are simple on purpose. The decisions go to
// build/run-sh/logs/<date>.log; a benchmark holds build/run-sh/bench.lock. Written on nob.h with tools/tool.h.
// Reference: docs/code/run-sh.md

#include "tool.h"

#include <ctype.h>
#include <stddef.h>
#include <sys/file.h>

// #region Memory: one arena for everything

// Every string and array this program builds lives in one arena: a list of heap chunks freed together
// (FreeAll) before the program exits or execs bash. The checks build many small strings whose lifetimes
// all end with the program, so one arena keeps "zero leaks" (the leak check) without freeing each.
// Chunks are 64 KiB, or larger for a single big request: no limit on a command's length.
typedef struct Chunk {
    struct Chunk *next;
    size_t used, size;
    max_align_t data[];
} Chunk;

static Chunk *gChunks;

// n zeroed bytes from the arena (16-byte aligned); exits 126 when out of memory.
static void *Alloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!gChunks || gChunks->size - gChunks->used < n) {
        size_t size = n > 65536 ? n : 65536;
        Chunk *c = malloc(sizeof *c + size);
        if (!c) {
            fputs("run-sh: out of memory\n", stderr);
            exit(126);
        }
        c->next = gChunks;
        c->used = 0;
        c->size = size;
        gChunks = c;
    }
    void *p = (unsigned char *)gChunks->data + gChunks->used;
    gChunks->used += n;
    memset(p, 0, n);
    return p;
}

// Frees every chunk (the end of the program, or just before exec).
static void FreeAll(void)
{
    while (gChunks) {
        Chunk *next = gChunks->next;
        free(gChunks);
        gChunks = next;
    }
}

// A dynamic array's new storage, twice as large, with the old items copied (the old storage stays in the
// arena until the end). Used by PUSH.
static void *GrowArray(void *items, size_t count, size_t *capacity, size_t elem)
{
    size_t cap = *capacity ? *capacity * 2 : 8;
    void *n = Alloc(cap * elem);
    if (count) memcpy(n, items, count * elem);
    *capacity = cap;
    return n;
}

// Appends an item to a {items, count, capacity} array in the arena.
#define PUSH(da, item)                                                                                   \
    do {                                                                                                 \
        if ((da)->count == (da)->capacity) {                                                             \
            (da)->items = GrowArray((da)->items, (da)->count, &(da)->capacity, sizeof *(da)->items);    \
        }                                                                                                \
        (da)->items[(da)->count++] = (item);                                                             \
    } while (0)

// A growing string in the arena (not NUL-terminated until StrC).
typedef struct {
    char *items;
    size_t count, capacity;
} Str;

// A list of strings in the arena.
typedef struct {
    const char **items;
    size_t count, capacity;
} Strings;

// Appends n bytes of p.
static void StrAdd(Str *s, const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) PUSH(s, p[i]);
}

// Appends a NUL-terminated string.
static void StrAddC(Str *s, const char *p)
{
    StrAdd(s, p, strlen(p));
}

// The string's text, NUL-terminated (the terminator isn't counted, so more can be appended later).
static char *StrC(Str *s)
{
    PUSH(s, '\0');
    s->count--;
    return s->items;
}

// A copy of n bytes of p, NUL-terminated, in the arena.
static char *Dup(const char *p, size_t n)
{
    char *d = Alloc(n + 1);
    memcpy(d, p, n);
    return d;
}

// A copy of a NUL-terminated string in the arena.
static char *DupC(const char *p)
{
    return Dup(p, strlen(p));
}

// printf into the arena (any length).
NOB_PRINTF_FORMAT(1, 2) static char *Fmt(const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    int n = vsnprintf(NULL, 0, fmt, arg_ptr);
    va_end(arg_ptr);
    char *d = Alloc((size_t)(n < 0 ? 0 : n) + 1);
    va_start(arg_ptr, fmt);
    vsnprintf(d, (size_t)n + 1, fmt, arg_ptr);
    va_end(arg_ptr);
    return d;
}

// A heap string from libc (realpath, ToolNormalize) moved into the arena; NULL stays NULL.
static char *Adopt(char *heap)
{
    if (!heap) return NULL;
    char *d = DupC(heap);
    free(heap);
    return d;
}

// #endregion

// #region The decision

// The rules' names, as the refusal line prints them (docs/code/run-sh.md#the-rules: what each refuses and why).
#define RULE_DELETE "no deletion outside the scratch folder"
#define RULE_LOST   "no lost work"
#define RULE_WINDOW "no visible window"
#define RULE_SCREEN "never touch the screen"
#define RULE_BENCH  "benchmarks"
#define RULE_STAY   "stay in the repo"
#define RULE_SLOP   "leave .slop alone"
#define RULE_GUARD  "the guard's source"

// What to use instead, per refusal (the text after the ';'). The hints that name the scratch folder are
// built by HintTrash / HintUnseen / HintTmp / HintStay (region "Paths").
#define HINT_GAME "run monolith only with --shot <file>, --dump-boxes, --dump-scene, --dump-scene-diff, " \
                  "--dump-entities, --tri-report, --apply-edits, --inspect-model, --new-map, --export, --compile, " \
                  "--classify, --bake-surface, --flatten-variation, --dump-collision, --walk-to, --ask, --write-ids " \
                  "or --bench --headless " \
                  "(AGENTS.md)"
#define HINT_SLOP "`.slop/` holds the developer's slop.nvim markers, not project content (AGENTS.md): don't read, " \
                  "search or change it; leave it out of searches (`grep --exclude-dir=.slop`, `rg -g '!.slop'`)"

// The characters that make a word uncheckable: what bash would expand (variables, substitutions, globs,
// braces).
#define UNSEEN_CHARS "$`*?[{"

// The first refusal found ("run-sh: refused: <rule>: <word>; <hint>"), or NULL while the command passes.
static const char *gRefusal;
// True when the command runs a benchmark (monolith's --bench, an example's --bench, bench-export-ab): -c
// takes the benchmark lock.
static bool gBench;
// True once `export __GL_SYNC_TO_VBLANK=0` (or vblank_mode=0) appeared earlier in the line.
static bool gLineVsync;

// Appended to a hint that says to use `gio trash` when gio isn't in PATH: the advice would be a dead end, so
// the session stops and tells the developer instead of looking for another way to delete.
#define HINT_NO_GIO "; gio not found in PATH: install it (" TOOL_GIO_PACKAGES ")"

// Records a refusal (only the first one counts: it is the one the message names). PATH is searched for gio
// only here, for a hint that names `gio trash`, so an allowed command never pays for the lookup.
static void Refuse(const char *rule, const char *word, const char *hint)
{
    if (gRefusal) return;
    const char *noGio = strstr(hint, "gio trash") && !ToolInPath("gio") ? HINT_NO_GIO : "";
    gRefusal = Fmt("run-sh: refused: %s: %s; %s%s", rule, word, hint, noGio);
}

// #endregion

// #region Splitting

// One piece of a command line between separators: its words (quotes removed) and the files it writes
// with > / >>. Each has a mask next to it, as long as the text, that says how each character was quoted:
// '-' / '_' not, 'd' / 'D' in "…", 'q' in '…' or after a backslash (bash expands no $ there). The letter of a
// pair changes at every quote, so `$S''x` isn't read as `$Sx`.
// A segment with a `mark` is only a marker between two others: '(' or ')' (a subshell or $( ) starts or ends),
// '`', or the operator: ';' (also a newline), 'A' for &&, 'O' for ||, '|', '&'.
// `redirected`: a redirection stands before word `redirectedAt` (bash knows no keyword after one).
typedef struct {
    Strings words, masks, writes, writeMasks;
    size_t redirectedAt;
    bool redirected;
    char mark;
} Segment;

typedef struct {
    Segment *items;
    size_t count, capacity;
} Segments;

// The splitter's state: the text and position, the segments so far, the segment and word being read.
// `next` says what the word being read is: 'w' a word, '>' a file written, '-' a word to drop (an input
// file, a here-string), '<' a here-document's delimiter. `dup` marks a >& target (a digit or '-' is a
// descriptor, not a file). `heredocs` are the delimiters whose bodies start after the next newline, each
// with a first character '-' (<<-: leading tabs ignored) or ' ' and a second one 'q' (quoted: bash expands
// nothing in the body) or ' '. `parens` holds one character per open parenthesis: 'a' in an arithmetic
// (( … )), 's' in a substitution ($( ), <( )), 'f' in ${ command; }, else 'c'. `quotes` counts the opening and
// closing quotes (its second bit picks the mask's letter). `glued` is the position right after a substitution
// (the word goes on there), `ticks` whether a ` is open, `test` whether a [[ is.
typedef struct {
    const char *s;
    size_t pos;
    Segments out;
    Segment cur;
    Str word, mask;
    bool inWord, dup, heredocDash, ticks, test;
    char next;
    Strings heredocs;
    Str parens;
    size_t quotes, glued;
} Splitter;

// The command line for Mentions (region "Certain variables"): the bodies of the here-documents with a quoted
// delimiter are blanked, since nothing in them reaches this shell. Set by Split.
static char *gScan;

// True when the line has something this splitter may cut differently than bash does (a `${…}` or a subscript with
// a substitution in it, `${ command; }`, a here-document without its delimiter): then no variable of the line and
// no folder a relative deletion counts from is certain.
static bool gOdd;

// Appends a character to the word being read, with its mask.
static void WordChar(Splitter *sp, char c, char mask)
{
    PUSH(&sp->word, c);
    PUSH(&sp->mask, mask);
    sp->inWord = true;
}

// Is the text a non-empty run of digits (a descriptor number)?
static bool IsDigits(const char *t)
{
    if (!*t) return false;
    for (; *t; t++) {
        if (!isdigit((unsigned char)*t)) return false;
    }
    return true;
}

// Ends the word being read and files it where `next` says.
static void EndWord(Splitter *sp)
{
    if (!sp->inWord) return;
    const char *w = StrC(&sp->word), *m = StrC(&sp->mask);
    sp->word = sp->mask = (Str){0};
    sp->inWord = false;
    char next = sp->next;
    sp->next = 'w';
    if (next == 'w') {
        if (strcmp(w, "[[") == 0) sp->test = true;
        if (strcmp(w, "]]") == 0) sp->test = false;
        PUSH(&sp->cur.words, w);
        PUSH(&sp->cur.masks, m);
    } else if (next == '>') {
        if (!(sp->dup && (IsDigits(w) || strcmp(w, "-") == 0))) {
            PUSH(&sp->cur.writes, w);
            PUSH(&sp->cur.writeMasks, m);
        }
    } else if (next == '<') {
        // (the delimiter of <<$'E' and <<$"E" is E)
        const char *delim = w[0] == '$' && (m[0] == '-' || m[0] == '_') && m[1] && strchr("dDq", m[1]) ? w + 1 : w;
        PUSH(&sp->heredocs, Fmt("%c%c%s", sp->heredocDash ? '-' : ' ', strpbrk(m, "dDq") ? 'q' : ' ', delim));
    }
    sp->dup = false;
}

// Ends the segment being read (kept when it has words or writes), then adds a marker when `mark` is set.
static void EndSegment(Splitter *sp, char mark)
{
    EndWord(sp);
    sp->next = 'w';
    bool any = sp->cur.words.count || sp->cur.writes.count;
    if (any) PUSH(&sp->out, sp->cur);
    sp->cur = (Segment){0};
    // a newline right after && || | goes on with the same list
    char last = !any && sp->out.count ? sp->out.items[sp->out.count - 1].mark : 0;
    if (mark == ';' && last && strchr("AO|", last)) return;
    if (mark) PUSH(&sp->out, ((Segment){.mark = mark}));
}

// Does the (( right before `pos` open an arithmetic expression? As bash decides it: the parenthesis that
// closes the inner one is followed directly by another ")" (else they are two subshells).
static bool IsArithmetic(const char *s, size_t pos)
{
    size_t depth = 2;
    char quote = 0;
    for (; s[pos]; pos++) {
        char c = s[pos];
        if (c == '\\' && quote != '\'' && s[pos + 1]) pos++;
        else if (quote) quote = c == quote ? 0 : quote;
        else if (c == '\'' || c == '"') quote = c;
        else if (c == '(') depth++;
        else if (c == ')' && --depth == 1) return s[pos + 1] == ')';
    }
    return false;
}

// After a newline: skips the bodies of the here-documents opened on the line before, each up to its
// delimiter line (or the end of the text).
static void SkipHeredocs(Splitter *sp)
{
    for (size_t h = 0; h < sp->heredocs.count; h++) {
        const char *delim = sp->heredocs.items[h] + 2;
        bool dash = sp->heredocs.items[h][0] == '-';
        size_t body = sp->pos;
        bool joined = false, found = false;  // the line before ends in a backslash; the delimiter was there
        while (sp->s[sp->pos]) {
            const char *line = sp->s + sp->pos;
            const char *eol = strchr(line, '\n');
            size_t len = eol ? (size_t)(eol - line) : strlen(line);
            sp->pos += len + (eol ? 1 : 0);
            if (dash) {
                while (len > 0 && *line == '\t') line++, len--;
            }
            // (in an unquoted body bash joins a line that ends in a backslash with the next, which then isn't
            // the delimiter)
            if (!joined && len == strlen(delim) && strncmp(line, delim, len) == 0) {
                found = true;
                break;
            }
            size_t slashes = 0;
            while (slashes < len && line[len - 1 - slashes] == '\\') slashes++;
            joined = slashes % 2 == 1 && sp->heredocs.items[h][1] != 'q';
        }
        gOdd = gOdd || !found;
        if (sp->heredocs.items[h][1] == 'q') memset(gScan + body, ' ', sp->pos - body);
    }
    sp->heredocs.count = 0;
}

// A redirection operator at the character `c` ('<' or '>', already read): says what the next word is.
// A descriptor number right before it (2>) is not a word; <( and >( start a subshell.
static void Redirection(Splitter *sp, char c)
{
    if (sp->inWord && IsDigits(StrC(&sp->word))) {
        sp->word = sp->mask = (Str){0};
        sp->inWord = false;
    }
    EndWord(sp);
    if (!sp->cur.redirected) {
        sp->cur.redirected = true;
        sp->cur.redirectedAt = sp->cur.words.count;
    }
    const char *s = sp->s;
    if (s[sp->pos] == '(') {
        sp->pos++;
        PUSH(&sp->parens, 's');
        EndSegment(sp, '(');
        return;
    }
    if (c == '<') {
        if (s[sp->pos] == '<' && s[sp->pos + 1] == '<') {
            sp->pos += 2;  // <<< here-string: its word is data
            sp->next = '-';
        } else if (s[sp->pos] == '<') {
            sp->pos++;  // << here-document: its delimiter
            sp->heredocDash = s[sp->pos] == '-';
            if (sp->heredocDash) sp->pos++;
            sp->next = '<';
        } else {
            if (s[sp->pos] == '&' || s[sp->pos] == '>') sp->pos++;  // <& and <>
            sp->next = '-';
        }
        return;
    }
    if (s[sp->pos] == '>' || s[sp->pos] == '|') sp->pos++;  // >> and >|
    if (s[sp->pos] == '&') {
        sp->pos++;  // >&: a descriptor, or a file
        sp->dup = true;
    }
    sp->next = '>';
}

// The position right after the `close` that ends what starts at `pos` (the body of a `${…}`, `$[…]` or a
// subscript), with bash's quotes and nested pairs inside; 0 when there is none, or when a substitution runs
// commands in there: those must be read as commands, so the caller falls back to plain splitting (gOdd).
static size_t SkipBody(const char *s, size_t pos, char close)
{
    while (s[pos] && s[pos] != close) {
        char c = s[pos++];
        if (c == '`' || (c == '$' && s[pos] == '(')) return 0;
        if (c == '\\' && s[pos]) pos++;
        if (c == '\'' || c == '"') {
            bool ansi = c == '\'' && pos > 1 && s[pos - 2] == '$';
            for (; s[pos] && s[pos] != c; pos++) {
                if (c == '"' && (s[pos] == '`' || (s[pos] == '$' && s[pos + 1] == '('))) return 0;
                if (s[pos] == '\\' && s[pos + 1] && (c == '"' || ansi)) pos++;
            }
            if (!s[pos++]) return 0;
        } else if ((c == '$' && s[pos] == '{') || (close == ']' && c == '[')) {
            pos = SkipBody(s, c == '$' ? pos + 1 : pos, c == '$' ? '}' : ']');
            if (!pos) return 0;
        }
    }
    return s[pos] ? pos + 1 : 0;
}

// Where the `[` right before sp->pos starts a subscript or `$[…]`, in which nothing is an operator
// (`a[1 << 2]=1`, `([1<<3]=1)`): the position after its `]`, else 0.
static size_t Subscript(const Splitter *sp)
{
    Str word = sp->word;
    bool dollar = word.count > 0 && word.items[word.count - 1] == '$' && sp->mask.items[word.count - 1] != 'q';
    for (size_t i = 0; i < word.count && !dollar; i++) {
        if (!(isalnum((unsigned char)word.items[i]) || word.items[i] == '_')) return 0;
    }
    size_t end = SkipBody(sp->s, sp->pos, ']');
    if (!end || dollar) return end;
    return sp->s[end] == '=' || (sp->s[end] == '+' && sp->s[end + 1] == '=') ? end : 0;
}

// Appends the text up to `end` to the word being read, as it stands.
static void WordUpTo(Splitter *sp, size_t end, char mask)
{
    while (sp->pos < end) WordChar(sp, sp->s[sp->pos++], mask);
}

// Cuts a command line into segments (docs/code/run-sh.md#how-it-reads-a-command, step 1).
static Segments Split(const char *s)
{
    Splitter sp = {.s = s, .next = 'w'};
    gScan = DupC(s);
    gOdd = false;
    char quote = 0;
    bool ansi = false;        // the quote is $'…'
    bool dollarMath = false;  // the last arithmetic is $(( … )), not (( … )): the word goes on after it
    while (s[sp.pos]) {
        char c = s[sp.pos++];

        // inside quotes: '…' is literal, in $'…' a backslash escapes; in "…" it keeps only " \ $ `
        if (quote && c == quote) {
            quote = 0;
            sp.quotes++;
            continue;
        }
        if (quote == '\'') {
            if (ansi && c == '\\' && s[sp.pos]) c = s[sp.pos++];
            WordChar(&sp, c, 'q');
            continue;
        }
        char plain = quote ? sp.quotes & 2 ? 'D' : 'd' : sp.quotes & 2 ? '_' : '-';
        if (quote == '"' && c == '\\' && s[sp.pos] && strchr("\"\\$`", s[sp.pos])) {
            WordChar(&sp, s[sp.pos++], 'q');
            continue;
        }

        // ${…}, with whatever is in it, belongs to the word; ${ command; } runs one (in quotes it isn't seen,
        // like a $( ) there)
        if (c == '$' && s[sp.pos] == '{') {
            bool command = s[sp.pos + 1] && strchr(" \t\n|", s[sp.pos + 1]);
            size_t end = command ? 0 : SkipBody(s, sp.pos + 1, '}');
            if (!end) gOdd = true;
            if (end) {
                WordChar(&sp, c, plain);
                WordUpTo(&sp, end, plain);
                continue;
            }
            if (command && !quote) {
                sp.pos += s[sp.pos + 1] == '|' ? 2 : 1;
                PUSH(&sp.parens, 'f');
                EndSegment(&sp, '(');
                continue;
            }
        }
        if (quote == '"') {
            WordChar(&sp, c, plain);
            continue;
        }

        // outside quotes: escapes, quotes, comments, blanks
        char inside = sp.parens.count ? sp.parens.items[sp.parens.count - 1] : 0;
        bool arithmetic = inside == 'a';
        if (c == '\\') {
            if (s[sp.pos] == '\n') sp.pos++;  // a line continuation
            else if (s[sp.pos]) WordChar(&sp, s[sp.pos++], 'q');
            continue;
        }
        if (c == '\'' || c == '"') {
            // (an odd number of $ in front: `$$'x'` is the process id and a plain '…')
            size_t dollars = 0;
            while (dollars < sp.word.count && sp.word.items[sp.word.count - 1 - dollars] == '$' &&
                   sp.mask.items[sp.word.count - 1 - dollars] == plain) dollars++;
            ansi = c == '\'' && dollars % 2 == 1;
            quote = c;
            sp.quotes++;
            sp.inWord = true;
            continue;
        }
        if (c == '[' && !arithmetic) {
            size_t end = Subscript(&sp);
            if (end) {
                WordChar(&sp, c, plain);
                WordUpTo(&sp, end, plain);
                continue;
            }
        }
        // (no comment in `$(true)#b`, nor in `[[ a =~ (#|b) ]]`)
        if (c == '#' && !sp.inWord && !arithmetic && !(sp.glued && sp.pos - 1 == sp.glued) &&
            !(sp.test && sp.pos > 1 && strchr("(|", s[sp.pos - 2]))) {
            while (s[sp.pos] && s[sp.pos] != '\n') sp.pos++;
            continue;
        }
        if (c == ' ' || c == '\t') {
            EndWord(&sp);
            continue;
        }

        // separators and redirections
        bool dollar = c == '$' && s[sp.pos] == '(';
        size_t open = sp.pos + (dollar ? 1 : 0);  // right after the first parenthesis
        if (c == '\n') {
            EndSegment(&sp, ';');
            SkipHeredocs(&sp);
        } else if ((dollar || (c == '(' && !sp.inWord)) && s[open] == '(' && IsArithmetic(s, open + 1)) {
            // $(( … )) and (( … )): no here-documents, writes or comments in there, but still words (a $( )
            // inside runs commands)
            sp.pos = open + 1;
            dollarMath = dollar;
            PUSH(&sp.parens, 'a');
            PUSH(&sp.parens, 'a');
            EndSegment(&sp, '(');
            EndSegment(&sp, '(');
        } else if (dollar || c == '(') {
            sp.pos = open;
            PUSH(&sp.parens, dollar ? 's' : arithmetic ? 'a' : 'c');
            EndSegment(&sp, '(');
        } else if (c == ')') {
            if (sp.parens.count) sp.parens.count--;
            if (inside == 's' || (inside == 'a' && dollarMath)) sp.glued = sp.pos;
            EndSegment(&sp, ')');
        } else if (c == '}' && inside == 'f' && !sp.inWord && !sp.cur.words.count) {
            sp.parens.count--;
            sp.glued = sp.pos;
            EndSegment(&sp, ')');
        } else if (c == '`') {
            sp.ticks = !sp.ticks;
            if (!sp.ticks) sp.glued = sp.pos;
            EndSegment(&sp, c);
        } else if (c == ';') {
            EndSegment(&sp, c);
        } else if (c == '|') {
            bool twice = s[sp.pos] == '|';
            if (twice || s[sp.pos] == '&') sp.pos++;  // || and |&
            EndSegment(&sp, twice ? 'O' : '|');
        } else if (c == '&') {
            bool twice = s[sp.pos] == '&';
            if (twice) sp.pos++;
            if (!twice && s[sp.pos] == '>') EndWord(&sp);  // &> writes: the '>' comes next
            else EndSegment(&sp, twice ? 'A' : '&');
        } else if ((c == '<' || c == '>') && arithmetic) {
            EndSegment(&sp, ';');  // a comparison or a shift
        } else if (c == '<' && s[sp.pos] == '<' && sp.test) {
            WordChar(&sp, c, plain);  // `[[ a =~ (<<E) ]]`
            WordUpTo(&sp, sp.pos + 1, plain);
        } else if (c == '<' || c == '>') {
            Redirection(&sp, c);
        } else {
            WordChar(&sp, c, plain);
        }
    }
    EndSegment(&sp, 0);
    return sp.out;
}

// #endregion

// #region Paths

// The repo root as named (gToolRoot) and as resolved: "stay in the repo" accepts either.
static const char *gRootReal;

// The last path component.
static const char *Base(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

// Is `path` `root` or inside it?
static bool Under(const char *path, const char *root)
{
    size_t n = strlen(root);
    if (n > 0 && root[n - 1] == '/') n--;
    return strncmp(path, root, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

// A leading `~` or `~/` replaced by $HOME (the word as it was when HOME isn't set).
static const char *Tilde(const char *p)
{
    const char *home = getenv("HOME");
    if (p[0] != '~' || (p[1] && p[1] != '/') || !home) return p;
    return Fmt("%s%s", home, p + 1);
}

// `path` made absolute against `cwd` (NULL when it is relative and cwd is unknown), lexically normalised.
static const char *Absolute(const char *cwd, const char *path)
{
    if (path[0] != '/' && !cwd) return NULL;
    const char *joined = path[0] == '/' ? path : Fmt("%s/%s", cwd, path);
    return Adopt(ToolNormalize(joined));
}

// Where a path really points (docs/code/run-sh.md#how-under-the-scratch-folder-is-decided): absolute against cwd, then
// each existing component replaced by its realpath (symlinks followed, `..` physical), the rest lexical.
// The last component is followed only when `followLast` or the path ends in '/'. NULL when the path is
// relative and the working directory unknown.
static const char *Resolve(const char *cwd, const char *path, bool followLast)
{
    if (path[0] != '/' && !cwd) return NULL;
    const char *abs = path[0] == '/' ? path : Fmt("%s/%s", cwd, path);
    size_t n = strlen(abs);
    if (n > 1 && abs[n - 1] == '/') followLast = true;

    // the components
    Strings parts = {0};
    for (const char *p = abs; *p;) {
        while (*p == '/') p++;
        const char *s = p;
        while (*p && *p != '/') p++;
        if (p > s) PUSH(&parts, Dup(s, (size_t)(p - s)));
    }

    // the walk: `cur` is a real directory while nothing was missing
    Str cur = {0};
    bool missing = false;
    for (size_t i = 0; i < parts.count; i++) {
        const char *c = parts.items[i];
        if (strcmp(c, ".") == 0) continue;
        if (strcmp(c, "..") == 0) {
            while (cur.count > 0 && cur.items[cur.count - 1] != '/') cur.count--;
            if (cur.count > 0) cur.count--;
            continue;
        }
        PUSH(&cur, '/');
        StrAddC(&cur, c);
        if (missing || (i + 1 == parts.count && !followLast)) continue;
        struct stat st;
        char *real = lstat(StrC(&cur), &st) == 0 ? Adopt(realpath(StrC(&cur), NULL)) : NULL;
        if (!real) {
            missing = true;  // missing, or a dangling link: the rest is lexical
            continue;
        }
        // the real path replaces everything walked so far (it is absolute)
        cur.count = 0;
        if (strcmp(real, "/") != 0) StrAddC(&cur, real);
    }
    return cur.count == 0 ? "/" : StrC(&cur);
}

// The scratch folder (docs/code/run-sh.md#the-scratch-folder): MonoScratchDir (src/scratch.h: $MONOLITH_TMP,
// else $HOME/tmp-work; made when missing; resolved), looked up once, on the first check that needs it. NULL
// when it can't be made, or when it is `/`, $HOME, or holds $HOME or the repo (deleting "under" it would
// reach everything): then no deletion is allowed and gScratchWhy says why.
static const char *gScratch;
static const char *gScratchWhy;
static bool gScratchLooked;

// The scratch folder, or NULL (gScratchWhy set).
static const char *Scratch(void)
{
    if (gScratchLooked) return gScratch;
    gScratchLooked = true;
    char *dir = MonoScratchDir();
    if (!dir) {
        int e = errno;
        const char *want = Adopt(MonoScratchWanted());
        gScratchWhy = Fmt("the scratch folder %s can't be made (%s)", want ? want : "($MONOLITH_TMP, else $HOME/tmp-work)",
                          strerror(e));
        return NULL;
    }
    const char *d = Adopt(dir);
    const char *home = getenv("HOME");
    const char *homeReal = home && home[0] == '/' ? Adopt(realpath(home, NULL)) : NULL;
    if (strcmp(d, "/") == 0 || (homeReal && Under(homeReal, d)) || Under(gRootReal, d) || Under(gToolRoot, d)) {
        gScratchWhy = Fmt("the scratch folder %s is / or holds $HOME or the repo: set MONOLITH_TMP to a folder of its own", d);
        return NULL;
    }
    gScratch = d;
    return gScratch;
}

// "under the scratch folder <path>/" for the hints, or why there is none.
static const char *ScratchPhrase(void)
{
    const char *s = Scratch();
    return s ? Fmt("under the scratch folder %s/ ($MONOLITH_TMP, else ~/tmp-work)", s)
             : Fmt("under the scratch folder, but there is none: %s", gScratchWhy);
}

// The deletion hint: the trash, and where rm is allowed.
static const char *HintTrash(void)
{
    return Fmt("move it to the trash with `gio trash <path>` (rm and the other deletion commands only take "
               "literal paths %s)", ScratchPhrase());
}

// A path run-sh can't check.
static const char *HintUnseen(void)
{
    return Fmt("run-sh.o can't check this path (a variable that isn't set once, to a literal path, as a statement of "
               "its own before it; $( ); a wildcard anywhere but in the last part of a folder's path; braces; names "
               "from stdin; or a relative path after a cd it can't follow); write each path out literally %s, or use "
               "`gio trash <path>`", ScratchPhrase());
}

// A deletion under /tmp (the developer, 2026-12-16: refused; the trash can't take /tmp, a tmpfs emptied on
// reboot).
static const char *HintTmp(void)
{
    return Fmt("/tmp is a tmpfs that empties on reboot and gio can't trash there: leave it; put scratch files "
               "%s, where rm is allowed", ScratchPhrase());
}

// A write outside the allowed places.
static const char *HintStay(void)
{
    const char *s = Scratch();
    return s ? Fmt("write only inside the repo, under the scratch folder %s/ ($MONOLITH_TMP, else ~/tmp-work) or "
                   "under /tmp/", s)
             : Fmt("write only inside the repo or under /tmp/ (%s)", gScratchWhy);
}

// Is a resolved path strictly under the scratch folder (not the folder itself)?
static bool UnderScratch(const char *resolved)
{
    const char *s = Scratch();
    return s && resolved && Under(resolved, s) && strlen(resolved) > strlen(s);
}

// Is a resolved path the repo or inside it?
static bool UnderRepo(const char *resolved)
{
    return Under(resolved, gToolRoot) || Under(resolved, gRootReal);
}

// True when the line could set any variable or change how a word splits (eval, source, HOME, IFS, …; region
// "Certain variables").
static bool gNoVars;
// How far the working directory carries a relative deletion (set for each segment by CheckSegment). `gDirViaVar`:
// a variable named the directory. `gDirFirm`: the shell is surely there when the command runs (Firm).
static bool gDirViaVar, gDirFirm;
// True when the line names HOME bare (it may set it): then $HOME isn't filled in, and `~` isn't certain.
static bool gHomeSet;

// Is this mask character outside quotes?
static bool Unquoted(char mask)
{
    return mask == '-' || mask == '_';
}

// Does a deletion of the word `w` rest on a certain variable: in the word, or in a cd before a relative one?
static bool ViaVar(const char *w)
{
    return strchr(w, '$') || (gDirViaVar && w[0] != '/' && w[0] != '~');
}

// May `path` (the word `w`, with its mask, filled in) be trusted to be the path bash uses? An absolute one yes;
// one with ~ when bash expands it to the same $HOME; a relative one when the working directory is firm (with a
// variable or a wildcard in it also only when nothing unseen could set a variable: a sourced file may cd, too).
static bool SurePath(const char *path, const char *w, const char *m)
{
    if (path[0] == '/') return true;
    if (path[0] == '~') return w[0] == '~' && path[1] == '/' && Unquoted(m[0]) && Unquoted(m[1]) && !gHomeSet;
    return gDirFirm && !(gNoVars && (ViaVar(w) || strpbrk(w, UNSEEN_CHARS)));
}

// Is `path` a literal folder strictly under the scratch folder, then one last part with a wildcard (`* ? [ ]`)?
// Not a last part that can match `..` (`.*`, `.?`, `..*`), and not one that ends in "/" (it follows links).
static bool ScratchWildcard(const char *cwd, const char *path)
{
    const char *last = Base(path);
    if (last == path || strpbrk(path, "$`{") || !strpbrk(last, "*?[")) return false;
    if (last[0] == '.' && strchr(".*?[", last[1])) return false;
    const char *folder = Dup(path, (size_t)(last - path));
    return !strpbrk(folder, UNSEEN_CHARS) && UnderScratch(Resolve(cwd, Tilde(folder), true));
}

static const char *Expand(const char *w, const char *m);

// A path a deletion removes: the word `w` with its mask, its certain variables filled in (`word` names it in the
// message). It must be checkable and resolve strictly under the scratch folder (never /tmp: HintTmp).
// `wildcard`: the command may take a wildcard in the last part (rm, rmdir and unlink: they never follow a match
// that is a link).
static void CheckDeletePath(const char *cwd, const char *w, const char *m, bool followLast, bool wildcard, const char *word)
{
    const char *path = Expand(w, m);
    bool sure = SurePath(path, w, m);
    if (wildcard && sure && ScratchWildcard(cwd, path)) return;
    const char *r = strpbrk(path, UNSEEN_CHARS) ? NULL : Resolve(cwd, Tilde(path), followLast);
    if (r && !sure && UnderScratch(r)) r = NULL;
    if (!r) Refuse(RULE_DELETE, word, HintUnseen());
    else if (!UnderScratch(r)) Refuse(RULE_DELETE, word, Under(r, "/tmp") ? HintTmp() : HintTrash());
}

// A path a command writes to ("stay in the repo"): only a literal path is checked, a relative one when the
// working directory is known. It must resolve into the repo, the scratch folder or /tmp, or be one of the
// terminal / descriptor devices. `followLast`: false for a link that is made or replaced itself (ln).
static void CheckWritePath(const char *cwd, const char *path, bool followLast, const char *word)
{
    if (strpbrk(path, UNSEEN_CHARS)) return;
    const char *p = Tilde(path);
    if (strcmp(p, "/dev/null") == 0 || strcmp(p, "/dev/stdout") == 0 || strcmp(p, "/dev/stderr") == 0 ||
        strcmp(p, "/dev/tty") == 0 || strncmp(p, "/dev/fd/", 8) == 0) {
        return;
    }
    const char *r = Resolve(cwd, p, followLast);
    if (!r || Under(r, "/tmp") || UnderRepo(r)) return;
    const char *s = Scratch();
    if (s && Under(r, s)) return;
    Refuse(RULE_STAY, word, HintStay());
}

// #endregion

// #region Checking a segment

// The command of a segment: its words from the command word on with their masks (Segment), whether vsync was
// switched off in front of it (NAME=value or env's), whether xargs runs it (its operands come from stdin),
// whether it goes on after a $( ) or ` ` (`open`: its last words are missing; `tailDeletes`: they hold a deletion,
// TailDeletes), and whether a wrapper runs it in another folder (`env -C`, `sudo -D`).
typedef struct {
    const char **w, **m;
    size_t n;
    bool vsync, xargs, open, tailDeletes, moved;
} Command;

// Does a list of words contain this flag, as a word of its own or as flag=value?
static bool Has(const char **a, size_t n, const char *flag)
{
    size_t fl = strlen(flag);
    for (size_t i = 0; i < n; i++) {
        if (strncmp(a[i], flag, fl) == 0 && (a[i][fl] == '\0' || a[i][fl] == '=')) return true;
    }
    return false;
}

// Does a short-option cluster (-xyz, not --long) among the words contain this letter?
static bool HasShort(const char **a, size_t n, char letter)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i][0] == '-' && a[i][1] != '-' && strchr(a[i] + 1, letter)) return true;
    }
    return false;
}

// Is a word one of the names in a NULL-terminated list?
static bool OneOf(const char *w, const char *const *list)
{
    for (; *list; list++) {
        if (strcmp(w, *list) == 0) return true;
    }
    return false;
}

// Is the word a shell assignment NAME=value?
static bool IsAssign(const char *w)
{
    if (!(isalpha((unsigned char)w[0]) || w[0] == '_')) return false;
    while (isalnum((unsigned char)*w) || *w == '_') w++;
    return *w == '=';
}

// Is the word an assignment in front of a command: NAME=value, NAME+=value or NAME[…]=value?
static bool IsPrefixAssign(const char *w)
{
    if (IsAssign(w)) return true;
    if (!(isalpha((unsigned char)w[0]) || w[0] == '_')) return false;
    while (isalnum((unsigned char)*w) || *w == '_') w++;
    if (*w == '[') {
        const char *end = strstr(w, "]=");
        if (!end) end = strstr(w, "]+=");
        if (!end) return false;
        w = end + 1;
    }
    return *w == '=' || (*w == '+' && w[1] == '=');
}

// Is the word an assignment that switches vsync off (__GL_SYNC_TO_VBLANK=0, vblank_mode=0)?
static bool IsVsyncOff(const char *w)
{
    return strcmp(w, "__GL_SYNC_TO_VBLANK=0") == 0 || strcmp(w, "vblank_mode=0") == 0;
}

// Is vsync already off in run-sh.o's own environment (exported by the caller)?
static bool EnvVsync(void)
{
    const char *a = getenv("__GL_SYNC_TO_VBLANK"), *b = getenv("vblank_mode");
    return (a && strcmp(a, "0") == 0) || (b && strcmp(b, "0") == 0);
}

// The wrappers that run the rest of the segment as a command, and their options that take a value.
static const char *const WRAPPERS[] = {"sudo", "doas", "env", "nice", "nohup", "timeout", "time", "command", "builtin",
                                       "exec", "xargs", "ionice", "setsid", "stdbuf", "taskset", "chrt", "strace",
                                       "ltrace", "valgrind", "busybox", "toybox", "flock", "unshare", "systemd-run",
                                       "prlimit", "watch", "chronic", "parallel", NULL};
static const char *const WRAPPER_VALUES[] = {
    "sudo -u", "sudo -g", "sudo -h", "sudo -p", "sudo -C", "sudo -D", "doas -u", "doas -C", "env -u", "env -C",
    "nice -n", "timeout -s", "timeout -k", "timeout --signal", "timeout --kill-after", "time -f", "time -o", "exec -a",
    "xargs -a", "xargs -d", "xargs -E", "xargs -I", "xargs -L", "xargs -n", "xargs -P", "xargs -s", "ionice -c",
    "ionice -n", "ionice -p", "stdbuf -i", "stdbuf -o", "stdbuf -e", "chrt -T", "chrt -P", "chrt -D", "strace -o",
    "strace -e", "strace -p", "strace -s", "strace -u", "strace -E", "strace -P", "strace -a", "strace -I", "strace -b",
    "strace -O", "strace -S", "strace -X", "ltrace -o", "ltrace -e", "ltrace -s", "ltrace -n", "ltrace -u", "ltrace -a",
    "ltrace -A", "ltrace -D", "ltrace -F", "ltrace -l", "ltrace -p", "ltrace -w", "ltrace -x", "env -a", "env --argv0",
    "env --unset", "env --chdir", "nice --adjustment", "stdbuf --input", "stdbuf --output", "stdbuf --error",
    "sudo --user", "sudo --group", "sudo --host", "sudo --prompt", "sudo --chdir", "exec -ca", "exec -la",
    "xargs --max-args", "xargs --max-procs", "xargs --max-chars", "xargs --max-lines", "xargs --arg-file",
    "xargs --delimiter", "xargs --process-slot-var", "ionice --class", "ionice --classdata", "flock -w", "flock -E",
    "flock --timeout", "flock --conflict-exit-code", "systemd-run -p", "systemd-run -u", "systemd-run --property",
    "systemd-run --unit", "systemd-run --slice", "watch -n", "watch --interval", "parallel -j", "parallel -a",
    "parallel --jobs", "parallel -n", "parallel -N", NULL};
// The wrappers with one word of their own before the command (a duration, a CPU mask or list, a priority, a lock).
static const char *const WRAPPER_OPERAND[] = {"timeout", "taskset", "chrt", "flock", NULL};
// The keywords that may stand in front of a command.
static const char *const KEYWORDS[] = {"if", "then", "do", "else", "elif", "while", "until", "!", "{", "coproc", "time", NULL};

// The deletion commands.
static const char *const DELETERS[] = {"rm", "rmdir", "unlink", "shred", NULL};

// Where the program behind `perf …` or `gdb --args …` stands (`i`: the word perf or gdb); `i` itself when there
// is none (`perf report`, `gdb <program>`). perf's options are known only in part: at one that isn't, the
// program is the word after `--`, else the first later word named monolith or like a deletion command.
static size_t BehindPerfOrGdb(const char **w, size_t n, size_t i)
{
    size_t k = i + 1;
    if (strcmp(Base(w[i]), "gdb") == 0) {
        while (k < n && strcmp(w[k], "--args") != 0 && strcmp(w[k], "-args") != 0) k++;
        return k + 1 < n ? k + 1 : i;
    }
    static const char *const runs[] = {"stat", "record", "trace", "mem", "c2c", "kmem", "lock", "sched", NULL};
    static const char *const values[] = {"-e", "-o", "-F", "-c", "-C", "-p", "-t", "-u", "-m", "-G", "-j", "-D", "-I", "-r",
                                         "-x", "-M", "-k", "--event", "--output", "--freq", "--count", "--cpu", "--pid",
                                         "--tid", "--uid", "--mmap-pages", "--call-graph", "--cgroup", "--repeat",
                                         "--delay", "--interval-print", "--field-separator", "--metrics", "--filter",
                                         "--timeout", "--clockid", "--max-size", NULL};
    static const char *const flags[] = {"-g", "-a", "-v", "-d", "-s", "-q", "-n", "-N", "-i", "-R", "-A", "-T", "-b", "-S",
                                        "-B", "--all-cpus", "--no-inherit", "--detailed", "--big-num", "--per-core",
                                        "--per-socket", "--per-thread", "--verbose", "--quiet", "--all-user",
                                        "--all-kernel", "--no-buildid", NULL};
    while (k < n && w[k][0] == '-') k++;  // perf's own options, before the subcommand
    if (k >= n || !OneOf(w[k], runs)) return i;
    while (k < n && OneOf(w[k], runs)) k++;  // `stat`, `mem record`
    for (; k < n && w[k][0] == '-'; k++) {
        if (strcmp(w[k], "--") == 0) return k + 1 < n ? k + 1 : i;
        if (OneOf(w[k], values)) k++;
        else if (!OneOf(w[k], flags) && !(w[k][1] == '-' ? strchr(w[k], '=') != NULL : OneOf(Dup(w[k], 2), values))) break;
    }
    if (k < n && w[k][0] != '-') return k;
    // not certain
    for (size_t j = k; j + 1 < n; j++) {
        if (strcmp(w[j], "--") == 0) return j + 1;
    }
    for (size_t j = k; j < n; j++) {
        const char *b = Base(w[j]);
        if (OneOf(b, DELETERS) || strcmp(b, "monolith") == 0 || strcmp(b, "monolith.exe") == 0) return j;
    }
    return i;
}

// Finds a segment's command (docs/code/run-sh.md#how-it-reads-a-command, step 2). False when the segment
// has none (only assignments, `command -v`).
static bool FindCommand(const Segment *seg, Command *c)
{
    const char **w = seg->words.items;
    size_t n = seg->words.count, i = 0;
    *c = (Command){0};

    // keywords (also `function f {`, `coproc NAME {`) and NAME=value words in front, and a {fd} of a redirection
    while (i < n && (OneOf(w[i], KEYWORDS) || strcmp(w[i], "function") == 0)) {
        bool named = strcmp(w[i], "function") == 0 || strcmp(w[i], "coproc") == 0;
        i += named && i + 2 < n && strcmp(w[i + 2], "{") == 0 ? 2 : 1;
    }
    for (; i < n && (IsPrefixAssign(w[i]) || (seg->redirected && w[i][0] == '{' && w[i][1] && strchr(w[i], '}'))); i++) {
        c->vsync = c->vsync || IsVsyncOff(w[i]);
    }

    // the wrappers, one after the other
    while (i < n) {
        const char *b = Base(w[i]);
        if (strcmp(b, "perf") == 0 || strcmp(b, "gdb") == 0) {
            size_t k = BehindPerfOrGdb(w, n, i);
            if (k == i) break;
            i = k;
            continue;
        }
        if (!OneOf(b, WRAPPERS)) break;
        c->xargs = c->xargs || strcmp(b, "xargs") == 0 || strcmp(b, "parallel") == 0;
        // its options (a bare `-` of env too), NAME=value words (env, sudo) and its own operand
        for (i++; i < n && w[i][0] == '-' && (w[i][1] || strcmp(b, "env") == 0);) {
            if (strcmp(w[i], "--") == 0) {
                i++;
                break;
            }
            if (strcmp(b, "command") == 0 && (strcmp(w[i], "-v") == 0 || strcmp(w[i], "-V") == 0)) {
                return false;  // only a lookup
            }
            c->moved = c->moved || strncmp(w[i], "--chdir", 7) == 0 || (strcmp(b, "env") == 0 && HasShort(w + i, 1, 'C')) ||
                       (strcmp(b, "sudo") == 0 && HasShort(w + i, 1, 'D'));
            i += OneOf(Fmt("%s %s", b, w[i]), WRAPPER_VALUES) ? 2 : 1;
        }
        if (strcmp(b, "env") == 0 || strcmp(b, "sudo") == 0) {
            for (; i < n && IsAssign(w[i]); i++) c->vsync = c->vsync || IsVsyncOff(w[i]);
        }
        if (OneOf(b, WRAPPER_OPERAND)) i++;
    }
    if (i >= n) return false;
    c->w = w + i;
    c->m = seg->masks.items + i;
    c->n = n - i;
    return true;
}

// #endregion

// #region Certain variables and the state of the line

// A working directory: its path (NULL: unknown), whether a variable named it, and how sure it is that the shell
// is there (2 yes; 1 only until the end of its && list; 0 the cd may not have run). "Stay in the repo" uses the
// path alone; a relative deletion needs a firm one (Firm), and discarding work in a scratch repository a literal,
// sure one. `inList`: a cd stands earlier in this && / || list; `orElse`: … and a || after it, so what follows
// runs when that cd failed.
typedef struct {
    const char *path;
    bool viaVar, inList, orElse;
    int sure;
} Dir;

typedef struct {
    Dir *items;
    size_t count, capacity;
} Dirs;

// A variable whose value is certain (docs/code/run-sh.md#variables-whose-value-is-certain). `chain`: only until
// the end of the && list it is assigned in.
typedef struct {
    const char *name, *value;
    bool chain;
} Var;

typedef struct {
    Var *items;
    size_t count, capacity;
} Vars;

static Vars gVars;
// True when the line may change the directory where the walk doesn't see it: a cd in a loop, a condition or a
// function, pushd / popd, CDPATH, trap, a cd by another name (FindCds). And the place of the line's last cd.
static bool gCdHidden;
static size_t gLastCd;

typedef struct {
    size_t *items;
    size_t count, capacity;
} Sizes;

// Where the walk through the line stands: the working directory, the ones to go back to at each ')', how many
// compound commands (if, a loop, a function, { }) are open, and how many were at each open '(', whether an odd
// number of ` came before, and whether it lost count (a `case`: its patterns have unpaired parentheses).
typedef struct {
    Dir dir;
    Dirs saved;
    size_t compound;
    Sizes outside;
    bool ticks, lost;
} Walk;

// The length of the shell name at t (0: none).
static size_t NameLength(const char *t)
{
    size_t n = 0;
    if (isdigit((unsigned char)*t)) return 0;
    while (isalnum((unsigned char)t[n]) || t[n] == '_') n++;
    return n;
}

// How often the line names a variable other than as $NAME or ${NAME…}: every way to set it does (NAME=, read
// NAME, for NAME in, unset NAME, ((NAME=1)), printf -v NAME, …). Quoted text counts too: refusing is the safe
// side. A name right after `/`, `-` or `.` is a path or an option (SetsByOption has the options).
static size_t Mentions(const char *name)
{
    size_t n = strlen(name), count = 0;
    for (const char *p = gScan; (p = strstr(p, name)) != NULL; p += n) {
        char before = p > gScan ? p[-1] : ' ', after = p[n];
        if (isalnum((unsigned char)before) || before == '_' || isalnum((unsigned char)after) || after == '_') continue;
        if (before == '$' || strchr("/-.", before) || (before == '{' && p - gScan > 1 && p[-2] == '$')) continue;
        count++;
    }
    return count;
}

// The commands that set a variable by its name.
static const char *const SETTERS[] = {"read", "mapfile", "readarray", "getopts", "printf", "unset", "export", "declare",
                                      "typeset", "local", "readonly", "let", "wait", NULL};

// Does a setter have an option with this name attached (`read -aNAME`, `printf -vNAME`)?
static bool SetsByOption(const Segments *segs, const char *name)
{
    size_t n = strlen(name);
    for (size_t i = 0; i < segs->count; i++) {
        const Strings *w = &segs->items[i].words;
        bool setter = false;
        for (size_t k = 0; k < w->count; k++) {
            size_t len = strlen(w->items[k]);
            if (setter && w->items[k][0] == '-' && len > n + 1 && strcmp(w->items[k] + len - n, name) == 0) return true;
            setter = setter || OneOf(w->items[k], SETTERS);
        }
    }
    return false;
}

// Could the line set a variable that run-sh can't name, or change HOME or how words split? (gNoVars)
static bool SetsUnseen(const Segments *segs)
{
    size_t ifs = Mentions("IFS");
    if (gOdd || Mentions("HOME")) return true;
    for (size_t i = 0; i < segs->count; i++) {
        const Segment *s = &segs->items[i];
        for (size_t k = 0; k < s->words.count; k++) {
            if (strcmp(s->words.items[k], "eval") == 0 || strcmp(s->words.items[k], "source") == 0) return true;
        }
        Command c;
        if (!FindCommand(s, &c)) continue;
        if (strcmp(c.w[0], ".") == 0) return true;
        if (!OneOf(c.w[0], SETTERS)) continue;
        // `IFS= read …` changes only that read
        for (const char **w = s->words.items; w < c.w && strcmp(c.w[0], "read") == 0; w++) {
            if (strncmp(*w, "IFS=", 4) == 0 && ifs > 0) ifs--;
        }
        // a name that comes from an expansion: `declare "$n=x"`, `export $(cat .env)`
        char after = i + 1 < segs->count ? segs->items[i + 1].mark : ';';
        const char *last = c.w[c.n - 1];
        if ((after == '(' || after == '`') && (!last[0] || last[strlen(last) - 1] != '=')) return true;
        for (size_t k = 1; k < c.n; k++) {
            if (strcmp(c.w[0], "printf") == 0 && strncmp(c.w[k], "-v", 2) != 0 && strcmp(c.w[k - 1], "-v") != 0) continue;
            if (strpbrk(Dup(c.w[k], strcspn(c.w[k], "=")), "$`")) return true;
        }
    }
    return ifs > 0;
}

// The value of a certain variable, or NULL.
static const char *VarValue(const char *name)
{
    for (size_t i = 0; i < gVars.count; i++) {
        if (strcmp(gVars.items[i].name, name) == 0) return gVars.items[i].value;
    }
    return NULL;
}

// The variable that starts at w[0] == '$', as $NAME or ${NAME}, all of it quoted the same way and expanded by
// bash: its name, and in *len how many characters it takes. NULL for anything else.
static const char *VarAt(const char *w, const char *m, size_t *len)
{
    if (m[0] == 'q') return NULL;
    size_t brace = w[1] == '{' ? 1 : 0, n = 0, most = NameLength(w + 1 + brace);
    while (n < most && m[1 + brace + n] == m[0]) n++;
    *len = 1 + brace + n + brace;
    if (n == 0 || (brace && (w[2 + n] != '}' || m[1] != m[0] || m[2 + n] != m[0]))) return NULL;
    return Dup(w + 1 + brace, n);
}

// A word with its certain variables filled in. When one isn't certain the word comes back as it was, so its `$`
// makes it uncheckable.
static const char *Expand(const char *w, const char *m)
{
    if (!strchr(w, '$')) return w;
    // a ~ in front is $HOME only when it and the / after it are written outside quotes
    if (w[0] == '~' && !(Unquoted(m[0]) && w[1] == '/' && Unquoted(m[1]))) return w;
    Str out = {0};
    for (size_t i = 0; w[i];) {
        if (w[i] != '$') {
            PUSH(&out, w[i++]);
            continue;
        }
        size_t len;
        const char *name = VarAt(w + i, m + i, &len);
        const char *value = name ? VarValue(name) : NULL;
        if (!value) return w;
        StrAddC(&out, value);
        i += len;
    }
    return StrC(&out);
}

// A write target with $HOME or ${HOME} in front filled in, unless the line may set HOME.
static const char *ExpandHome(const char *w, const char *m)
{
    const char *home = getenv("HOME");
    size_t len;
    const char *name = w[0] == '$' && home && !gHomeSet ? VarAt(w, m, &len) : NULL;
    if (!name || strcmp(name, "HOME") != 0 || (w[len] && w[len] != '/')) return w;
    return Fmt("%s%s", home, w + len);
}

// The keywords that open and close a compound command.
static const char *const OPENERS[] = {"if", "while", "until", "for", "case", "select", "function", "coproc", "{", NULL};
static const char *const CLOSERS[] = {"fi", "done", "esac", "}", NULL};

// The compound commands that were open at the innermost open '('.
static size_t Outside(const Walk *wk)
{
    return wk->outside.count ? wk->outside.items[wk->outside.count - 1] : 0;
}

// Counts the compound commands that the segment's first words open or close. A closer counts only where a
// command starts (`echo $(date) done` closes nothing). One that bash wouldn't take for a keyword loses the count:
// after a redirection (`>x fi`), with a word after it, or closing what was opened outside its '(' (`A=(`, newline, `fi`).
static void CountCompound(Walk *wk, const Segments *segs, size_t i)
{
    const Segment *s = &segs->items[i];
    char before = i > 0 ? segs->items[i - 1].mark : ';';
    for (size_t k = 0; k < s->words.count && Unquoted(s->masks.items[k][0]); k++) {
        const char *w = s->words.items[k];
        bool keyword = OneOf(w, OPENERS) || OneOf(w, CLOSERS) || OneOf(w, KEYWORDS);
        if (keyword && s->redirected && s->redirectedAt <= k) {
            wk->lost = true;
            return;
        }
        if (OneOf(w, CLOSERS) && (k + 1 < s->words.count || wk->compound <= Outside(wk))) wk->lost = true;
        if (OneOf(w, OPENERS)) {
            wk->compound++;
            if (strcmp(w, "case") == 0) wk->lost = true;
            if (strcmp(w, "{") != 0 && strcmp(w, "if") != 0 && strcmp(w, "while") != 0 && strcmp(w, "until") != 0) return;
        } else if (OneOf(w, CLOSERS)) {
            if (before == ')' || before == '`') return;
            if (wk->compound == 0) wk->lost = true;
            else wk->compound--;
            return;
        } else if (!OneOf(w, KEYWORDS) && strcmp(w, "time") != 0) {
            return;
        }
    }
}

// Steps over a marker's parentheses and backticks: what a ')' ends no longer counts as open.
static void CountMark(Walk *wk, char mark)
{
    if (mark == '(') {
        PUSH(&wk->outside, wk->compound);
    } else if (mark == ')') {
        if (wk->outside.count == 0) wk->lost = true;
        else wk->outside.count--;
    } else if (mark == '`') {
        wk->ticks = !wk->ticks;
    }
}

// How sure it is that segment i, as a statement of its own, runs in this shell before what follows it: 2 yes;
// 1 only for the rest of its && list; 0 it may not run, or runs in a subshell (a compound command, a pipeline,
// after ||, in the background).
static int Standing(const Walk *wk, const Segments *segs, size_t i)
{
    if (wk->compound || wk->lost || wk->ticks) return 0;
    char before = i > 0 ? segs->items[i - 1].mark : ';';
    int sure = before == ';' || before == '(' ? 2 : before == 'A' ? 1 : 0;
    // the rest of its list, over the parentheses and compound commands in it: one that ends in & runs in the
    // background as a whole
    Walk list = {0};
    for (size_t k = i + 1; k < segs->count; k++) {
        char mark = segs->items[k].mark;
        if (k == i + 1 && mark != ';' && mark != 'A' && mark != 'O' && mark != ')') return 0;
        bool top = !list.compound && !list.outside.count && !list.ticks;
        if (top && (mark == ';' || mark == ')')) break;
        if ((top && mark == '&') || list.lost) return sure < 1 ? sure : 1;
        if (mark) CountMark(&list, mark);
        else CountCompound(&list, segs, k);
    }
    return sure;
}

// Looks through the whole line for the cds the walk can't follow (gCdHidden) and the last one (gLastCd). A cd in
// a subshell of its own (`for d in a b; do (cd $d && make); done`) moves nothing outside it.
static void FindCds(const Segments *segs)
{
    static const char *const movers[] = {"pushd", "popd", "trap", NULL};
    gCdHidden = Mentions("CDPATH") > 0;
    gLastCd = 0;
    // (a function called in a subshell runs its body in the subshell's folder)
    bool functions = Mentions("function") > 0;
    for (size_t i = 1; i < segs->count; i++) {
        functions = functions || (segs->items[i - 1].mark == '(' && segs->items[i].mark == ')');
    }
    Walk wk = {0};
    for (size_t i = 0; i < segs->count; i++) {
        const Segment *s = &segs->items[i];
        if (s->mark) {
            CountMark(&wk, s->mark);
            continue;
        }
        CountCompound(&wk, segs, i);
        Command c;
        bool found = FindCommand(s, &c), cd = found && strcmp(c.w[0], "cd") == 0;
        if (found && OneOf(c.w[0], movers)) gCdHidden = true;
        // `cd() {`, and the name anywhere but in front (`C=cd`, `alias x=cd`)
        if (cd && c.n == 1 && i + 1 < segs->count && segs->items[i + 1].mark == '(') gCdHidden = true;
        for (size_t k = 0; k < s->words.count; k++) {
            const char *w = s->words.items[k];
            size_t n = strlen(w);
            if ((strcmp(w, "cd") == 0 && !(cd && s->words.items + k == c.w)) || (n > 3 && strcmp(w + n - 3, "=cd") == 0)) {
                gCdHidden = true;
            }
        }
        if (!cd) continue;
        if (!wk.outside.count || functions) gLastCd = i;
        if (wk.lost || wk.ticks || wk.compound > Outside(&wk)) gCdHidden = true;
    }
}

// Is the shell surely in the walk's directory when segment i runs its command? Not after a cd that may not have
// run or only failed, and not in a loop or a function with a cd after it (its body runs again, or later).
static bool Firm(const Walk *wk, size_t i, const Command *c)
{
    return wk->dir.sure && !wk->dir.orElse && !gOdd && !gCdHidden && !c->moved &&
           !((wk->compound || wk->lost) && gLastCd > i);
}

// The variables bash or a cd sets by itself: never certain.
static bool IsShellVar(const char *name)
{
    static const char *const names[] = {"PWD", "OLDPWD", "HOME", "IFS", "PATH", "CDPATH", "REPLY", "MAPFILE", "OPTARG", "OPTIND",
                                        "COPROC", "RANDOM", "SRANDOM", "SECONDS", "LINENO", "DIRSTACK", "FUNCNAME", "GROUPS",
                                        "UID", "EUID", "PPID", "HISTCMD", "PIPESTATUS", "SHELLOPTS", "SHLVL", "_", NULL};
    return OneOf(name, names) || strncmp(name, "BASH", 4) == 0 || strncmp(name, "COMP_", 5) == 0 ||
           strncmp(name, "EPOCH", 5) == 0;
}

// The value of an assignment when it is a literal path (`~`, $HOME or a certain variable may stand in front) of
// plain characters: no blanks, wildcards, quotes or anything bash or rm would read. NULL otherwise.
static const char *AssignedValue(const char *v, const char *m)
{
    const char *front = "", *home = getenv("HOME");
    size_t len = 0;
    if (v[0] == '~') {
        if (!Unquoted(m[0]) || (v[1] && !(v[1] == '/' && Unquoted(m[1])))) return NULL;
        front = home;
        len = 1;
    } else if (v[0] == '$') {
        const char *name = VarAt(v, m, &len);
        if (!name) return NULL;
        front = strcmp(name, "HOME") == 0 ? home : VarValue(name);
    }
    if (!front) return NULL;
    const char *value = Fmt("%s%s", front, v + len);
    if (!value[0] || value[0] == '-') return NULL;
    for (const char *p = value; *p; p++) {
        if (!isalnum((unsigned char)*p) && !strchr("/._-+,@%=:", *p) && (unsigned char)*p < 0x80) return NULL;
    }
    return value;
}

// A segment of nothing but NAME=value words: keeps the variables whose value is certain from here on.
static void KeepVars(const Walk *wk, const Segments *segs, size_t i)
{
    const Segment *s = &segs->items[i];
    int sure = gNoVars || wk->saved.count ? 0 : Standing(wk, segs, i);
    if (!sure || !s->words.count || s->writes.count) return;
    for (size_t k = 0; k < s->words.count; k++) {
        size_t n = NameLength(s->words.items[k]);
        if (!IsAssign(s->words.items[k])) return;
        for (size_t j = 0; j <= n; j++) {
            if (!Unquoted(s->masks.items[k][j])) return;
        }
    }
    for (size_t k = 0; k < s->words.count; k++) {
        size_t n = NameLength(s->words.items[k]);
        const char *name = Dup(s->words.items[k], n);
        if (IsShellVar(name) || Mentions(name) != 1 || SetsByOption(segs, name)) continue;
        const char *value = AssignedValue(s->words.items[k] + n + 1, s->masks.items[k] + n + 1);
        if (value) PUSH(&gVars, ((Var){.name = name, .value = value, .chain = sure == 1}));
    }
}

// The end of a && list: what was certain only inside it no longer is.
static void EndChain(Walk *wk)
{
    size_t kept = 0;
    for (size_t i = 0; i < gVars.count; i++) {
        if (!gVars.items[i].chain) gVars.items[kept++] = gVars.items[i];
    }
    gVars.count = kept;
    if (wk->dir.sure == 1) wk->dir.sure = 0;
}

// A cd: where the segments after it run.
static void ChangeDir(Walk *wk, const Segments *segs, size_t i, const Command *c)
{
    const char *home = getenv("HOME");
    size_t k = c->n > 1 && strcmp(c->w[1], "--") == 0 ? 2 : 1;
    int sure = Standing(wk, segs, i);
    bool orElse = wk->dir.orElse;
    if (c->open) {
        wk->dir = (Dir){.inList = true, .orElse = orElse};  // cd $(…)
        return;
    }
    if (k >= c->n) {
        wk->dir = (Dir){.path = home && home[0] == '/' ? home : NULL, .sure = sure, .inList = true, .orElse = orElse};
        return;
    }
    const char *to = Expand(c->w[k], c->m[k]);
    if (to[0] == '-' || strpbrk(to, UNSEEN_CHARS)) {
        wk->dir = (Dir){.inList = true, .orElse = orElse};
        return;
    }
    // (bash refuses a second operand, doesn't expand a quoted ~, and `~-` is another folder)
    if (k + 1 < c->n) sure = 0;
    if (to[0] == '~' && !(Unquoted(c->m[k][0]) && (!to[1] || (to[1] == '/' && Unquoted(c->m[k][1]))) && !gHomeSet)) sure = 0;
    bool viaVar = strchr(c->w[k], '$') != NULL;
    to = Tilde(to);
    if (to[0] != '/') {
        viaVar = viaVar || wk->dir.viaVar;
        if (wk->dir.sure < sure) sure = wk->dir.sure;
    }
    wk->dir = (Dir){.path = Absolute(wk->dir.path, to), .viaVar = viaVar, .sure = sure, .inList = true, .orElse = orElse};
}

// #endregion

// #region The rules

// Where the deletion command stands that find's -exec at word i runs, also behind wrappers (`-exec env rm`); 0:
// it runs none.
static size_t ExecDeleter(const Command *c, size_t i)
{
    if (i + 1 >= c->n) return 0;
    Segment run = {.words = {.items = c->w + i + 1, .count = c->n - i - 1}, .masks = {.items = c->m + i + 1, .count = c->n - i - 1}};
    Command e;
    return FindCommand(&run, &e) && OneOf(Base(e.w[0]), DELETERS) ? (size_t)(e.w - c->w) : 0;
}

// Does the command of segment i, which goes on after a $( ), <( ) or ` `, have a deletion of find's in its later
// words? They are the segments right after each closing marker.
static bool TailDeletes(const Segments *segs, size_t i)
{
    size_t depth = 0;
    bool ticks = false;
    for (size_t k = i + 1; k < segs->count; k++) {
        const Segment *s = &segs->items[k];
        if (s->mark == '(') depth++;
        else if (s->mark == ')' && depth > 0) depth--;
        else if (s->mark == '`') ticks = !ticks;
        else if (depth || ticks) continue;
        else if (s->mark) return false;
        for (size_t w = 0; w < s->words.count; w++) {
            if (strcmp(s->words.items[w], "-delete") == 0 || OneOf(Base(s->words.items[w]), DELETERS)) return true;
        }
    }
    return false;
}

// Rule "no deletion outside the scratch folder" for rm / rmdir / unlink / shred and find (git: RuleGit).
static void RuleDelete(const char *cwd, const Command *c)
{
    const char *b = Base(c->w[0]);
    if (OneOf(b, DELETERS)) {
        // with xargs the names come from stdin
        if (c->xargs) {
            Refuse(RULE_DELETE, Fmt("xargs %s", b), HintUnseen());
            return;
        }
        // every operand (options until --). shred follows a link: it takes no wildcard, and is checked where the
        // link points. `rmdir -p` removes the folders above too.
        bool ended = false, shred = strcmp(b, "shred") == 0;
        bool parents = false;
        for (size_t i = 1; i < c->n && strcmp(b, "rmdir") == 0; i++) {
            parents = parents || HasShort(c->w + i, 1, 'p') || strncmp(c->w[i], "--p", 3) == 0;  // (--par is enough)
        }
        if (c->open) Refuse(RULE_DELETE, Fmt("%s $(…)", c->w[0]), HintUnseen());
        for (size_t i = 1; i < c->n; i++) {
            const char *a = c->w[i];
            if (!ended && strcmp(a, "--") == 0) ended = true;
            else if (ended || a[0] != '-' || !a[1]) {
                const char *word = Fmt("%s %s", c->w[0], a);
                CheckDeletePath(cwd, a, c->m[i], shred, !shred && !parents, word);
                if (parents) Refuse(RULE_DELETE, word, "-p removes the folders above it too, up to the scratch folder itself: name each folder");
            }
        }
        return;
    }
    // xargs find, parallel git worktree remove, …: not seen; fd's -x / -X with a deletion command
    if (strcmp(b, "fd") == 0 || strcmp(b, "fdfind") == 0) {
        static const char *const runs[] = {"-x", "-X", "--exec", "--exec-batch", NULL};
        for (size_t i = 1; i + 1 < c->n; i++) {
            if (OneOf(c->w[i], runs) && OneOf(Base(c->w[i + 1]), DELETERS)) {
                Refuse(RULE_DELETE, Fmt("%s %s %s", b, c->w[i], c->w[i + 1]), HintUnseen());
            }
        }
        return;
    }
    if (strcmp(b, "find") != 0) return;

    // find: the roots are the words before the expression (after -H / -L / -P / -O / -D x); "." without
    static const char *const starts[] = {"-H", "-L", "-P", NULL};
    size_t i = 1;
    while (i < c->n && (OneOf(c->w[i], starts) || strncmp(c->w[i], "-O", 2) == 0 || strcmp(c->w[i], "-D") == 0)) {
        i += strcmp(c->w[i], "-D") == 0 ? 2 : 1;
    }
    size_t first = i;
    while (i < c->n && c->w[i][0] != '-' && strcmp(c->w[i], "(") != 0 && strcmp(c->w[i], "!") != 0) i++;
    size_t roots = i;
    // a deletion: -delete, or -exec / -execdir / -ok / -okdir running a deletion command
    static const char *const execs[] = {"-exec", "-execdir", "-ok", "-okdir", NULL};
    bool del = false;
    for (; i < c->n; i++) {
        if (strcmp(c->w[i], "-delete") == 0) del = true;
        if (OneOf(c->w[i], execs) && ExecDeleter(c, i) > 0) del = true;
    }
    if (c->open && (del || c->tailDeletes)) Refuse(RULE_DELETE, "find … $(…)", HintUnseen());
    if (!del) return;
    if (roots == first) CheckDeletePath(cwd, ".", "-", true, false, "find .");
    for (size_t k = first; k < roots; k++) {
        CheckDeletePath(cwd, c->w[k], c->m[k], true, false, Fmt("find %s", c->w[k]));
    }

    // the roots are only good for what find finds under them: no links followed, no other roots, and a deletion
    // command that gets {} (or what is under it), or a path that may be deleted by itself
    for (size_t k = 1; k < c->n; k++) {
        const char *o = c->w[k];
        if (strcmp(o, "-L") == 0 || strcmp(o, "-follow") == 0 || strcmp(o, "-files0-from") == 0) {
            Refuse(RULE_DELETE, Fmt("find %s", o),
                   strcmp(o, "-files0-from") == 0 ? HintUnseen()
                                                  : "it would delete what links point to, outside the folder: leave it out");
        }
        size_t deleter = OneOf(o, execs) ? ExecDeleter(c, k) : 0;
        if (!deleter) continue;
        bool inFolder = strcmp(o, "-execdir") == 0 || strcmp(o, "-okdir") == 0;  // (it runs in each file's folder)
        for (k = deleter + 1; k < c->n && strcmp(c->w[k], ";") != 0 && strcmp(c->w[k], "+") != 0; k++) {
            const char *a = c->w[k];
            if (a[0] == '-' || strcmp(a, "{}") == 0) continue;
            const char *word = Fmt("find %s … %s", o, a);
            if (strncmp(a, "{}/", 3) == 0 && !strstr(a, "..") && !strpbrk(a + 3, UNSEEN_CHARS)) continue;
            CheckDeletePath(inFolder ? NULL : cwd, a, c->m[k], true, false, word);
        }
    }
}

// The index of git's subcommand: the first word after git's own options (-C and -c take a value).
static size_t GitSub(const Command *c)
{
    static const char *const values[] = {"-C", "-c", "--git-dir", "--work-tree", "--namespace", "--config-env",
                                         "--attr-source", NULL};
    size_t i = 1;
    while (i < c->n && c->w[i][0] == '-') i += OneOf(c->w[i], values) ? 2 : 1;
    return i;
}

// A small text file's content without the newlines at its end, or NULL (silently: ToolReadTrimmed reports a
// file that isn't there).
static const char *ReadText(const char *path)
{
    return access(path, R_OK) == 0 ? Adopt(ToolReadTrimmed(path)) : NULL;
}

// The git folder of the checkout whose top folder is `top`: `top`/.git, or where that file points (`gitdir: …`, a
// worktree or a submodule). NULL when `top` has no .git.
static const char *GitFolder(const char *top)
{
    const char *dot = Fmt("%s/.git", strcmp(top, "/") == 0 ? "" : top);
    struct stat st;
    if (stat(dot, &st) != 0) return NULL;
    if (S_ISDIR(st.st_mode)) return Resolve(NULL, dot, true);
    const char *text = ReadText(dot);
    return text && strncmp(text, "gitdir: ", 8) == 0 ? Resolve(top, text + 8, true) : NULL;
}

// The folder above a resolved one ("/" stays).
static const char *Parent(const char *dir)
{
    const char *slash = strrchr(dir, '/');
    return slash == dir ? "/" : Dup(dir, (size_t)(slash - dir));
}

// Is `dir` in a repository of its own under the scratch folder, where work may be thrown away? The folder must
// be there, named literally and sure (Dir), and .git found before the scratch folder itself. The .git must lie
// under the scratch folder too, or be a linked worktree's (it has `commondir`): a copied submodule's still
// belongs to the checkout in the repo.
static bool InScratchRepo(const Dir *dir)
{
    struct stat st;
    if (!dir->path || dir->viaVar || !dir->sure || stat(dir->path, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    for (const char *d = Resolve(NULL, dir->path, true); UnderScratch(d); d = Parent(d)) {
        const char *git = GitFolder(d);
        if (git) return UnderScratch(git) || stat(Fmt("%s/commondir", git), &st) == 0;
        if (stat(Fmt("%s/.git", d), &st) == 0) return false;
    }
    return false;
}

// Is `name` a branch, a tag or a remote's branch of the repository `cwd` is in? Read from its files (refs/ and
// packed-refs) without running git.
static bool IsBranch(const char *cwd, const char *name)
{
    const char *git = NULL;
    for (const char *d = Resolve(NULL, cwd, true); !(git = GitFolder(d)) && strcmp(d, "/") != 0;) d = Parent(d);
    if (!git) return false;
    const char *common = ReadText(Fmt("%s/commondir", git));
    if (common) git = Resolve(git, common, true);
    static const char *const places[] = {"refs/heads", "refs/tags", "refs/remotes"};
    const char *packed = ReadText(Fmt("%s/packed-refs", git));
    for (size_t i = 0; i < 3; i++) {
        struct stat st;
        const char *ref = Fmt("%s/%s", places[i], name);
        if (stat(Fmt("%s/%s", git, ref), &st) == 0 && S_ISREG(st.st_mode)) return true;
        for (const char *p = packed; p && (p = strstr(p, ref)) != NULL; p++) {
            char after = p[strlen(ref)];
            if (p > packed && p[-1] == ' ' && (after == '\n' || after == '\0')) return true;
        }
    }
    return false;
}

// The path a `git checkout` overwrites, or NULL when it only switches branches (docs/code/run-sh.md, "git
// checkout"): with two operands the second is one; a single operand is one when it exists as a file or folder
// and isn't a branch, or when no branch can have that name (a wildcard, `:/`).
static const char *CheckoutPath(const char *cwd, const char **a, size_t n)
{
    if (HasShort(a, n, 'b') || HasShort(a, n, 'B') || Has(a, n, "--orphan")) return NULL;
    const char *first = NULL;
    for (size_t i = 0; i < n; i++) {
        if (a[i][0] == '-') continue;
        if (first) return a[i];
        first = a[i];
    }
    if (!first || strpbrk(first, "$`{")) return NULL;
    if (first[0] == ':' || strpbrk(first, "*?[")) return first;
    const char *path = Absolute(cwd, Tilde(first));
    struct stat st;
    return path && lstat(path, &st) == 0 && !IsBranch(cwd ? cwd : "/", first) ? first : NULL;
}

// Rules "no deletion outside the scratch folder" and "no lost work" for git.
static void RuleGit(const Walk *wk, const Command *c)
{
    // git's own options before the subcommand: `cwd` is where a worktree's path counts from, `where` the
    // repository, and `elsewhere` says that an option or a variable names another one
    size_t i = GitSub(c);
    const char *cwd = wk->dir.path;
    Dir where = wk->dir;
    bool elsewhere = strstr(gScan, "GIT_DIR") || strstr(gScan, "GIT_WORK_TREE") || getenv("GIT_DIR") || getenv("GIT_WORK_TREE");
    for (size_t k = 1; k < i && k < c->n; k++) {
        const char *o = c->w[k];
        if (strncmp(o, "--git-dir", 9) == 0 || strncmp(o, "--work-tree", 11) == 0) elsewhere = true;
        if (strcmp(o, "-c") == 0 && k + 1 < c->n && strncasecmp(c->w[k + 1], "core.worktree", 13) == 0) elsewhere = true;
        if (strcmp(o, "-c") == 0) k++;
        if (strcmp(o, "-C") != 0 || k + 1 >= c->n) continue;
        const char *to = Tilde(c->w[++k]);
        cwd = Absolute(cwd, c->w[k]);
        where.path = strpbrk(to, UNSEEN_CHARS) ? NULL : Absolute(where.path, to);
        if (to[0] == '/') where.viaVar = false, where.sure = 2;
    }
    if (i >= c->n) return;
    const char *sub = c->w[i];
    const char **r = c->w + i + 1;
    size_t rn = c->n - i - 1;

    if (strcmp(sub, "clean") == 0 && !Has(r, rn, "--dry-run") && !HasShort(r, rn, 'n')) {
        Refuse(RULE_DELETE, "git clean",
               "it deletes untracked files for good: look with `git clean -n`, then `gio trash` what should go");
    } else if (strcmp(sub, "rm") == 0 && !Has(r, rn, "--cached")) {
        Refuse(RULE_DELETE, "git rm",
               "use `git rm --cached <path>` (the file stays), or `gio trash <path>` and let git see it gone");
    } else if (strcmp(sub, "worktree") == 0 && rn > 0 && strcmp(r[0], "remove") == 0) {
        if (c->open) Refuse(RULE_DELETE, "git worktree remove $(…)", HintUnseen());
        for (size_t k = 1; k < rn; k++) {
            if (r[k][0] != '-') {
                CheckDeletePath(cwd, r[k], c->m[i + 1 + k], true, false, Fmt("git worktree remove %s", r[k]));
            }
        }
    } else if (strcmp(sub, "reset") == 0 && Has(r, rn, "--hard")) {
        if (elsewhere || !InScratchRepo(&where)) {
            Refuse(RULE_LOST, "git reset --hard",
                   "it throws away uncommitted work: `git stash` keeps it; ask the developer before discarding");
        }
    } else if (strcmp(sub, "checkout") == 0) {
        const char *force = Has(r, rn, "--force") ? "--force" : Has(r, rn, "-f") ? "-f" : NULL;
        const char *path = Has(r, rn, "--") ? "--" : Has(r, rn, ".") ? "." : CheckoutPath(where.path, r, rn);
        if (path && !force && !elsewhere && InScratchRepo(&where)) path = NULL;
        if (path || force) {
            Refuse(RULE_LOST, Fmt("git checkout %s", path ? path : force),
                   "it overwrites uncommitted changes: `git stash` keeps them; ask the developer before discarding");
        }
    } else if (strcmp(sub, "switch") == 0) {
        const char *force = Has(r, rn, "--discard-changes") ? "--discard-changes" : Has(r, rn, "--force") ? "--force"
                          : Has(r, rn, "-f") ? "-f" : NULL;
        if (force) {
            Refuse(RULE_LOST, Fmt("git switch %s", force),
                   "it throws away uncommitted work: `git stash` keeps it; ask the developer before discarding");
        }
    } else if (strcmp(sub, "restore") == 0 && (Has(r, rn, "--worktree") || HasShort(r, rn, 'W') ||
                                               (!Has(r, rn, "--staged") && !HasShort(r, rn, 'S')))) {
        Refuse(RULE_LOST, "git restore",
               "only `git restore --staged <path>` (unstage) is allowed: discarding changes needs the developer");
    } else if (strcmp(sub, "stash") == 0 && rn > 0 && (strcmp(r[0], "drop") == 0 || strcmp(r[0], "clear") == 0)) {
        Refuse(RULE_LOST, Fmt("git stash %s", r[0]), "the stashed work would be lost: leave the stash, or ask the developer");
    }
}

// monolith's arguments (after `monolith`, `build.sh run`, ...): it must not open a window, and a benchmark
// must be headless, vsync-off, with a note. `word` names it in the message.
static void CheckGame(const char *word, const char **a, size_t n, bool vsync)
{
    if (Has(a, n, "--bench")) {
        gBench = true;
        if (!Has(a, n, "--headless")) {
            Refuse(RULE_BENCH, Fmt("%s --bench", word), "add --headless (AGENTS.md, the benchmarking skill)");
        }
        if (!vsync) {
            Refuse(RULE_BENCH, Fmt("%s --bench", word),
                   "put __GL_SYNC_TO_VBLANK=0 in front of the command (vblank_mode=0 on Mesa)");
        }
        bool note = false;
        for (size_t i = 0; i < n; i++) {
            if (strcmp(a[i], "--note") == 0 && i + 1 < n && a[i + 1][0]) note = true;
            if (strncmp(a[i], "--note=", 7) == 0 && a[i][7]) note = true;
        }
        if (!note) Refuse(RULE_BENCH, Fmt("%s --bench", word), "add --note \"what changed\"");
        if (Has(a, n, "--headless")) return;
    }
    static const char *const windowless[] = {"--shot", "--dump-boxes", "--dump-scene", "--dump-scene-diff",
                                             "--dump-entities", "--tri-report", "--apply-edits", "--inspect-model",
                                             "--new-map", "--export", "--compile", "--classify", "--bake-surface",
                                             "--flatten-variation", "--dump-collision", "--walk-to", "--ask", "--write-ids",
                                             // (opens no window, but monolith refuses it in an agent's shell:
                                             // HINT_GAME doesn't suggest it)
                                             "--accept-map-code", NULL};
    for (const char *const *f = windowless; *f; f++) {
        if (Has(a, n, *f)) return;
    }
    // what sessions meant most often: the flags' list, or a windowless flag that is only complete at run time
    const char *hint = HINT_GAME;
    if (Has(a, n, "--help") || Has(a, n, "-h")) hint = "monolith has no --help: read docs/command-line.md for its flags; " HINT_GAME;
    for (size_t i = 0; i < n; i++) {
        if (strncmp(a[i], "--", 2) == 0 && strchr(a[i], '$')) {
            hint = Fmt("run-sh.o can't see which flag `%s` becomes: write the flag out, one command for each; " HINT_GAME, a[i]);
        }
    }
    Refuse(RULE_WINDOW, word, hint);
}

// Rules "no visible window" and "benchmarks" for monolith (also under wine, `build.sh run`, `nob run`) and
// the examples.
static void RuleWindow(const char *cwd, const Command *c, bool vsync)
{
    const char *b = Base(c->w[0]);
    size_t k = 0;  // the program's word: the command, or wine's program
    if (strcmp(b, "wine") == 0 || strcmp(b, "wine64") == 0) {
        k = 1;
        while (k < c->n && c->w[k][0] == '-') k++;
        if (k >= c->n) return;
        b = Base(c->w[k]);
    }
    const char *word = c->w[k];
    const char **a = c->w + k + 1;
    size_t n = c->n - k - 1;

    if (strcmp(b, "monolith") == 0 || strcmp(b, "monolith.exe") == 0) {
        CheckGame(word, a, n, vsync);
    } else if (strcmp(b, "build.sh") == 0 || strcmp(b, "nob") == 0) {
        size_t i = n > 0 && strcmp(a[0], "--win") == 0 ? 1 : 0;
        if (i < n && strcmp(a[i], "run") == 0) CheckGame(Fmt("%s run", word), a + i + 1, n - i - 1, vsync);
    } else if (strcmp(b, "bench-export-ab") == 0) {
        gBench = true;
    } else if (strchr(word, '/')) {
        // the plain examples open a window; their test builds (linux-test, linux-lsan) don't
        const char *abs = Absolute(cwd, word);
        const char *where = abs ? abs : word;
        if (strstr(where, "examples/build/linux/") || strstr(where, "examples/build/win/")) {
            Refuse(RULE_WINDOW, word,
                   "the plain examples always open a window: run only their test build "
                   "(examples/build/linux-test/<example>/<program> --shot <file>)");
        } else if ((strstr(where, "examples/build/linux-test/") || strstr(where, "examples/build/linux-lsan/")) &&
                   Has(a, n, "--bench")) {
            gBench = true;
            if (!vsync) Refuse(RULE_BENCH, Fmt("%s --bench", word), "put __GL_SYNC_TO_VBLANK=0 in front of the command");
        }
    }
}

// The browsers, and the launchers that open one.
static const char *const BROWSERS[] = {"firefox", "firefox-esr", "firefox-developer-edition", "librewolf", "zen-browser",
                                       "chromium", "chromium-browser", "google-chrome", "google-chrome-stable",
                                       "google-chrome-beta", "google-chrome-unstable", "brave", "brave-browser",
                                       "microsoft-edge", "microsoft-edge-stable", "vivaldi", "vivaldi-stable", "opera",
                                       "epiphany", "falkon", "qutebrowser", "xdg-open", "x-www-browser",
                                       "sensible-browser", "emrun", "emrun.py", NULL};

// Rule "no visible window" for browsers: only build/tools/web-shot starts one (headless, a fresh profile).
// Asking one for its version is fine.
static void RuleBrowser(const Command *c)
{
    if (!OneOf(Base(c->w[0]), BROWSERS)) return;
    if (c->n == 2 && (strcmp(c->w[1], "--version") == 0 || strcmp(c->w[1], "--help") == 0)) return;
    Refuse(RULE_WINDOW, c->w[0],
           "never start a browser yourself, also not headless: `build/tools/web-shot <export>/build/web --view <n> "
           "--out <png>` renders a web export's page without a window (docs/code/web-shot.md)");
}

// Rule "never touch the screen": i3-msg / swaymsg only with -t get_* and no payload; xdotool, wmctrl never.
static void RuleScreen(const Command *c)
{
    const char *b = Base(c->w[0]);
    if (strcmp(b, "xdotool") == 0 || strcmp(b, "wmctrl") == 0) {
        Refuse(RULE_SCREEN, b, "never move windows, focus or workspaces (AGENTS.md); `i3-msg -t get_tree` reads the tree");
        return;
    }
    if (strcmp(b, "i3-msg") != 0 && strcmp(b, "swaymsg") != 0) return;
    const char *type = NULL;
    bool payload = false;
    for (size_t k = 1; k < c->n; k++) {
        const char *o = c->w[k];
        if ((strcmp(o, "-t") == 0 || strcmp(o, "--type") == 0) && k + 1 < c->n) type = c->w[++k];
        else if (strncmp(o, "--type=", 7) == 0) type = o + 7;
        else if (strncmp(o, "-t", 2) == 0 && o[2]) type = o + 2;
        else if (strcmp(o, "-s") == 0 || strcmp(o, "--socket") == 0) k++;
        else if (o[0] != '-') payload = true;
    }
    if (!type || strncmp(type, "get_", 4) != 0 || payload) {
        Refuse(RULE_SCREEN, b, "only reading is allowed: `i3-msg -t get_tree` (get_workspaces, get_outputs, ...)");
    }
}

// The options that take a value, of the commands RuleStay looks at.
static const char *const STAY_VALUES[] = {
    "tee -m", "tee -d", "tee -r", "tee -t", "mkdir -m", "mkdir -d", "mkdir -r", "mkdir -t", "touch -m", "touch -d",
    "touch -r", "touch -t", "cp -S", "mv -S", "ln -S", "install -m", "install -o", "install -g", "install -S",
    "sed -e", "sed -f", "sed -l", "sed --expression", "sed --file", "rsync -e", "rsync -f", "rsync -B", "rsync -M",
    "rsync -T", "rsync --exclude", "rsync --include", "rsync --filter", "rsync --exclude-from", "rsync --include-from",
    "rsync --files-from", "rsync --rsh", "rsync --temp-dir", "rsync --compare-dest", "rsync --copy-dest",
    "rsync --link-dest", "rsync --log-file", "rsync --out-format", "rsync --bwlimit", "rsync --max-size",
    "rsync --min-size", "rsync --chmod", "rsync --chown", "rsync --partial-dir", "rsync --backup-dir", "rsync --suffix",
    "rsync --timeout", "rsync --port", "rsync --info", "rsync --debug", "rsync --rsync-path", NULL};

// Where a short -t (the target folder of cp, mv, ln and install) stands in an option word: the text after it,
// or NULL. The letters in front of it must be options without a value (`-rt`, not `-groot`).
static const char *TargetOption(const char *o)
{
    if (o[0] != '-' || o[1] == '-') return NULL;
    const char *p = o + 1 + strspn(o + 1, "abdDfiHlLnpPrRsuvxZcC");
    return *p == 't' ? p + 1 : NULL;
}

// Does this sed option word edit files in place (`-i`, `-i.bak`, `-Ei`, `--in-place`)?
static bool SedInPlace(const char *o)
{
    if (strncmp(o, "--in-place", 10) == 0) return true;
    return o[0] == '-' && o[1] != '-' && o[1 + strspn(o + 1, "nrEsuz")] == 'i';
}

// Rule "stay in the repo" for the commands that write their operands: cp / mv / ln / install / rsync (the last
// of two or more, or -t's folder), tee / mkdir / touch / install -d (every one), sed -i (every file). And
// `rsync --delete` into the repo, which is a deletion.
static void RuleStay(const char *cwd, const Command *c)
{
    static const char *const copies[] = {"cp", "mv", "ln", "install", "rsync", NULL};
    static const char *const all[] = {"tee", "mkdir", "touch", "sed", NULL};
    const char *b = Base(c->w[0]);
    bool copy = OneOf(b, copies), each = OneOf(b, all), rsync = strcmp(b, "rsync") == 0, sed = strcmp(b, "sed") == 0;
    if (!copy && !each) return;

    // the options, and the operands' places in c->w
    size_t *operands = Alloc(c->n * sizeof *operands), count = 0;
    const char *target = NULL;
    bool ended = false, inPlace = false, script = false, deletes = false, dry = false;
    for (size_t k = 1; k < c->n; k++) {
        const char *o = c->w[k];
        if (ended || o[0] != '-' || !o[1]) {
            operands[count++] = k;
            continue;
        }
        if (strcmp(o, "--") == 0) {
            ended = true;
            continue;
        }
        if (sed) {
            inPlace = inPlace || SedInPlace(o);
            script = script || strncmp(o, "--expression", 12) == 0 || strncmp(o, "--file", 6) == 0 ||
                     (o[1] != '-' && strchr("ef", o[1 + strspn(o + 1, "nrEsuz")]) && o[1 + strspn(o + 1, "nrEsuz")]);
        }
        if (rsync) {
            deletes = deletes || strcmp(o, "--del") == 0 || strncmp(o, "--delete", 8) == 0;
            dry = dry || strcmp(o, "--dry-run") == 0 || HasShort(&o, 1, 'n');
        }
        if (copy && !rsync) {
            const char *t = TargetOption(o);
            if (t && *t) target = t;
            else if ((t || strcmp(o, "--target-directory") == 0) && k + 1 < c->n) target = ExpandHome(c->w[k + 1], c->m[k + 1]);
            if (strncmp(o, "--target-directory=", 19) == 0) target = o + 19;
            if (t && !*t) k++;
            if (strcmp(o, "--target-directory") == 0) k++;
        }
        if (strcmp(b, "install") == 0 && (HasShort(&o, 1, 'd') || strcmp(o, "--directory") == 0)) each = true;
        if (OneOf(Fmt("%s %s", b, o), STAY_VALUES)) k++;
    }

    if (target) {
        CheckWritePath(cwd, target, true, Fmt("%s -t %s", b, target));
        return;
    }
    if (each) {
        if (sed && !inPlace) return;
        for (size_t i = sed && !script ? 1 : 0; i < count; i++) {
            const char *o = c->w[operands[i]];
            CheckWritePath(cwd, ExpandHome(o, c->m[operands[i]]), true, Fmt("%s %s", b, o));
        }
        return;
    }
    if (count < 2 || c->open) return;  // (with a $( ) at its end, the target isn't among the words)
    const char *last = c->w[operands[count - 1]], *path = ExpandHome(last, c->m[operands[count - 1]]);
    if (rsync) {
        const char *colon = strchr(last, ':'), *slash = strchr(last, '/');
        if (colon && (!slash || colon < slash)) return;  // another machine
        const char *r = deletes && !dry && !strpbrk(path, UNSEEN_CHARS) ? Resolve(cwd, Tilde(path), true) : NULL;
        if (r && UnderRepo(r) && !UnderScratch(r)) {
            Refuse(RULE_DELETE, Fmt("rsync --delete %s", last),
                   "it deletes what the source doesn't have: look with `--dry-run`, copy without --delete, and `gio trash` "
                   "what should go");
        }
    }
    CheckWritePath(cwd, path, strcmp(b, "ln") != 0, Fmt("%s %s", b, last));
}

// Does a word name a path with a `.slop` component (`.slop`, `.slop/x`, `a/.slop`, `/r/.slop/x`)?
static bool NamesSlop(const char *w)
{
    for (const char *p = w; (p = strstr(p, ".slop")) != NULL; p += 5) {
        if ((p == w || p[-1] == '/') && (p[5] == '\0' || p[5] == '/')) return true;
    }
    return false;
}

// Rule "the guard's source": any word or > / >> target whose last component is run-sh.c (reading it
// needs the developer's approval: the Read tool asks, the shell can't, so it refuses). `git add` is fine.
static void RuleGuard(const Segment *seg)
{
    Command c;
    if (FindCommand(seg, &c) && strcmp(Base(c.w[0]), "git") == 0 && c.n > 1 && strcmp(c.w[1], "add") == 0) return;
    static const char *const hint = "reading or changing the guard's source needs the developer's approval: "
                                    "ask them, then use the Read / Edit tools, which prompt for it";
    for (size_t i = 0; i < seg->words.count; i++) {
        if (strcmp(Base(seg->words.items[i]), "run-sh.c") == 0) Refuse(RULE_GUARD, seg->words.items[i], hint);
    }
    for (size_t i = 0; i < seg->writes.count; i++) {
        if (strcmp(Base(seg->writes.items[i]), "run-sh.c") == 0) {
            Refuse(RULE_GUARD, Fmt("> %s", seg->writes.items[i]), hint);
        }
    }
}

// Is word i of a grep (`inverted`: with -v) the pattern, not a file? The pattern is -e's value, else the first
// operand (when no word gives patterns with -e or -f).
static bool IsInvertedPattern(const Command *c, size_t i)
{
    static const char *const values[] = {"-A", "-B", "-C", "-m", "-d", "-D", "-g", "-t", "-T", "--include", "--exclude",
                                         "--exclude-dir", NULL};
    if (!HasShort(c->w, c->n, 'v') && !Has(c->w, c->n, "--invert-match")) return false;
    const char *w = c->w[i], *before = c->w[i - 1];
    if (strncmp(w, "--regexp=", 9) == 0 || strcmp(before, "--regexp") == 0) return true;
    if (before[0] == '-' && before[1] && before[1] != '-' && before[strlen(before) - 1] == 'e') return true;  // -e, -ve
    if (HasShort(c->w, c->n, 'e') || HasShort(c->w, c->n, 'f') || Has(c->w, c->n, "--regexp") || Has(c->w, c->n, "--file")) {
        return false;
    }
    size_t k = 1;
    while (k < c->n && c->w[k][0] == '-' && strcmp(c->w[k], "--") != 0) k += OneOf(c->w[k], values) ? 2 : 1;
    if (k < c->n && strcmp(c->w[k], "--") == 0) k++;
    return i == k;
}

// Is word i of a find the value of a path test that leaves the path out: `-not -path X`, `! -path X`,
// `-path X -prune`, or in a `( … )` with one of those around it?
static bool IsPruned(const Command *c, size_t i)
{
    static const char *const tests[] = {"-path", "-ipath", "-wholename", "-iwholename", "-name", "-iname", "-regex", "-iregex", NULL};
    if (i < 2 || !OneOf(c->w[i - 1], tests)) return false;
    size_t first = i - 1, last = i;  // the test, then the ( … ) around it
    for (int level = 0; level < 2; level++) {
        if (strcmp(c->w[first - 1], "!") == 0 || strcmp(c->w[first - 1], "-not") == 0) return true;
        if (last + 1 < c->n && strcmp(c->w[last + 1], "-prune") == 0) return true;
        while (first > 1 && strcmp(c->w[first], "(") != 0 && strcmp(c->w[first], ")") != 0) first--;
        while (last + 1 < c->n && strcmp(c->w[last], ")") != 0 && strcmp(c->w[last], "(") != 0) last++;
        if (strcmp(c->w[first], "(") != 0 || strcmp(c->w[last], ")") != 0) return false;
    }
    return false;
}

// Does word i of the command name `.slop` only to leave it out of what the command reads?
static bool LeavesSlopOut(const Command *c, size_t i)
{
    static const char *const greps[] = {"grep", "egrep", "fgrep", "rg", NULL};
    const char *b = Base(c->w[0]);
    if (i == 0) return false;
    if (OneOf(b, greps)) return IsInvertedPattern(c, i);
    if (strcmp(b, "find") == 0) return IsPruned(c, i);
    if (strcmp(b, "rsync") == 0 || strcmp(b, "tar") == 0) {
        return strncmp(c->w[i], "--exclude=", 10) == 0 || strcmp(c->w[i - 1], "--exclude") == 0;
    }
    if (strcmp(b, "git") != 0) return false;
    size_t sub = GitSub(c);
    return i > sub && strcmp(c->w[sub], "check-ignore") == 0;  // (it reads nothing in there)
}

// Rule "leave .slop alone": any word or > / >> target naming a path inside `.slop/`, unless the word leaves it
// out. `git add` is fine (every commit includes `.slop/`, AGENTS.md).
static void RuleSlop(const Segment *seg)
{
    Command c;
    bool found = FindCommand(seg, &c);
    if (found && strcmp(Base(c.w[0]), "git") == 0 && c.n > 1 && strcmp(c.w[1], "add") == 0) return;
    size_t start = found ? (size_t)(c.w - seg->words.items) : seg->words.count;
    for (size_t i = 0; i < seg->words.count; i++) {
        if (!NamesSlop(seg->words.items[i]) || (i > start && LeavesSlopOut(&c, i - start))) continue;
        Refuse(RULE_SLOP, seg->words.items[i], HINT_SLOP);
    }
    for (size_t i = 0; i < seg->writes.count; i++) {
        if (NamesSlop(seg->writes.items[i])) Refuse(RULE_SLOP, Fmt("> %s", seg->writes.items[i]), HINT_SLOP);
    }
}

// Checks segment i in the state the walk is in; a cd changes the working directory.
static void CheckSegment(Walk *wk, const Segments *segs, size_t i)
{
    const Segment *seg = &segs->items[i];
    const char *cwd = wk->dir.path;
    RuleSlop(seg);
    RuleGuard(seg);
    // MONOLITH_ALLOW_WINDOW=… anywhere, and the files the segment writes with > / >>
    for (size_t k = 0; k < seg->words.count; k++) {
        if (strncmp(seg->words.items[k], "MONOLITH_ALLOW_WINDOW=", 22) == 0) {
            Refuse(RULE_WINDOW, "MONOLITH_ALLOW_WINDOW",
                   "never set it: a session must not open a window (AGENTS.md); run monolith with --shot <file> "
                   "or another windowless flag");
        }
    }
    for (size_t k = 0; k < seg->writes.count; k++) {
        const char *to = seg->writes.items[k];
        CheckWritePath(cwd, ExpandHome(to, seg->writeMasks.items[k]), true, Fmt("> %s", to));
    }
    KeepVars(wk, segs, i);
    Command c;
    if (gRefusal || !FindCommand(seg, &c)) return;
    const char *b = Base(c.w[0]);
    char after = i + 1 < segs->count ? segs->items[i + 1].mark : ';';
    c.open = after == '(' || (after == '`' && !wk->ticks);  // (a second ` ends the command)
    c.tailDeletes = c.open && TailDeletes(segs, i);

    if (strcmp(b, "cd") == 0) {
        ChangeDir(wk, segs, i, &c);
        return;
    }
    // export and its kin: MONOLITH_ALLOW_WINDOW never, vsync off for the rest of the line
    static const char *const exports[] = {"export", "declare", "typeset", "readonly", "local", NULL};
    if (OneOf(b, exports)) {
        for (size_t k = 1; k < c.n; k++) {
            if (strncmp(c.w[k], "MONOLITH_ALLOW_WINDOW", 21) == 0) {
                Refuse(RULE_WINDOW, "MONOLITH_ALLOW_WINDOW",
                       "never set it: a session must not open a window (AGENTS.md)");
            }
            if (IsVsyncOff(c.w[k])) gLineVsync = true;
        }
        return;
    }

    // the rules
    gDirViaVar = wk->dir.viaVar;
    gDirFirm = Firm(wk, i, &c);
    RuleDelete(cwd, &c);
    if (strcmp(b, "git") == 0) RuleGit(wk, &c);
    RuleWindow(cwd, &c, c.vsync || gLineVsync || EnvVsync());
    RuleBrowser(&c);
    RuleScreen(&c);
    RuleStay(cwd, &c);
}

// The decision for one command line, with `cwd` as its working directory: NULL when allowed, else the
// refusal line. Sets gBench when it runs a benchmark. A subshell's or $( )'s cd ends with it.
static const char *Decide(const char *command, const char *cwd)
{
    gRefusal = NULL;
    gBench = false;
    gLineVsync = false;
    Segments segs = Split(command);
    gVars = (Vars){0};
    gHomeSet = Mentions("HOME") > 0;
    gNoVars = SetsUnseen(&segs);
    FindCds(&segs);
    Walk wk = {.dir = {.path = cwd && cwd[0] == '/' ? cwd : NULL, .sure = 2}};
    for (size_t i = 0; i < segs.count && !gRefusal; i++) {
        char mark = segs.items[i].mark;
        CountMark(&wk, mark);
        if (mark == '(') {
            PUSH(&wk.saved, wk.dir);
        } else if (mark == ')') {
            if (wk.saved.count) wk.dir = wk.saved.items[--wk.saved.count];
        } else if (mark == ';' || mark == 'O' || mark == '&') {
            EndChain(&wk);
            if (mark == 'O') {
                wk.dir.orElse = wk.dir.orElse || wk.dir.inList;
            } else {
                // (a list in a subshell or a { } still belongs to the || in front of it)
                wk.dir.orElse = wk.dir.orElse && (wk.compound || (wk.saved.count && wk.saved.items[wk.saved.count - 1].orElse));
                wk.dir.inList = false;
            }
        } else if (!mark) {
            CountCompound(&wk, &segs, i);
            CheckSegment(&wk, &segs, i);
        }
    }
    return gRefusal;
}

// #endregion

// #region Log and benchmark lock

// The folder of the log and the lock: $RUN_SH_DIR or <repo>/build/run-sh.
static const char *StateDir(void)
{
    const char *d = getenv("RUN_SH_DIR");
    return d && d[0] ? d : Fmt("%s/build/run-sh", gToolRoot);
}

// Appends text with \, tab and newline escaped (\\, \t, \n): one field of a tab-separated line.
static void StrAddEscaped(Str *line, const char *text)
{
    for (const char *p = text; *p; p++) {
        if (*p == '\\') StrAddC(line, "\\\\");
        else if (*p == '\n') StrAddC(line, "\\n");
        else if (*p == '\t') StrAddC(line, "\\t");
        else PUSH(line, *p);
    }
}

// One field of a log line: StrAddEscaped, and every other control character too (\r, \x1b), so a line of the
// log is one line in every program that reads it.
static void LogField(Str *line, const char *text)
{
    for (const char *p = text; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\r') StrAddC(line, "\\r");
        else if ((c < 0x20 && c != '\n' && c != '\t') || c == 0x7f) StrAddC(line, Fmt("\\x%02x", c));
        else StrAddEscaped(line, (const char[]){*p, '\0'});
    }
}

// The day's log file, open for appending: <StateDir>/logs/<YYYY-MM-DD>.log, readable only by its owner. The
// day's first line makes it (and the folders), and takes other users' access from the old single `log` as
// well. -1 when it can't be made.
static int OpenLog(const char *day)
{
    const char *dir = StateDir(), *file = Fmt("%s/logs/%s.log", dir, day);
    int fd = open(file, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (fd >= 0 || errno != ENOENT) return fd;
    // ToolMkdirP reports its failure; the log must stay silent, so stderr is muted for it
    int saved = dup(STDERR_FILENO), null = open("/dev/null", O_WRONLY);
    if (null >= 0) dup2(null, STDERR_FILENO);
    ToolMkdirP(Fmt("%s/logs", dir));
    if (saved >= 0) dup2(saved, STDERR_FILENO);
    if (saved >= 0) close(saved);
    if (null >= 0) close(null);
    int old = chmod(Fmt("%s/log", dir), 0600);  // (there may be none)
    (void)old;
    return open(file, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
}

// Appends one line to the day's log (docs/code/run-sh.md#the-log: the format). A log that can't be written is
// skipped silently: the command still runs (the log is for auditing, not a guard).
static void LogDecision(const char *mode, const char *command, const char *cwd, const char *decision)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    const char *day = Fmt("%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    Str line = {0};
    StrAddC(&line, Fmt("%sT%02d:%02d:%02d\t%s\t", day, tm.tm_hour, tm.tm_min, tm.tm_sec, mode));
    LogField(&line, decision ? decision : "allowed");
    PUSH(&line, '\t');
    LogField(&line, cwd ? cwd : "?");
    PUSH(&line, '\t');
    LogField(&line, command);
    PUSH(&line, '\n');
    // one write() with O_APPEND: lines of sessions running at once don't interleave
    int fd = OpenLog(day);
    if (fd < 0) return;
    ssize_t w = write(fd, line.items, line.count);
    (void)w;
    close(fd);
}

// Takes the benchmark lock for the rest of this process and everything it execs: an fd without
// O_CLOEXEC, flock'ed. False when another run holds it.
static bool TakeBenchLock(void)
{
    const char *dir = StateDir();
    ToolMkdirP(dir);
    int fd = open(Fmt("%s/bench.lock", dir), O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        ToolErr("can't open the benchmark lock %s/bench.lock: %s", dir, strerror(errno));
        return false;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return false;
    }
    return true;  // fd stays open: bash and its children inherit it, and the lock ends with the last of them
}

// #endregion

// #region -c and --check

// run-sh.o -c '<command>' [args] (run) or --check '<command>': decide in the current directory and log;
// --check prints the decision; -c takes the benchmark lock when needed and execs bash, or prints the refusal.
static int CheckAndRun(bool run, int argc, char **argv)
{
    const char *command = argv[2];
    char *cwd = ToolLogicalCwd();
    const char *where = cwd ? DupC(cwd) : NULL;
    free(cwd);
    const char *refusal = Decide(command, where);
    if (run && !refusal && gBench && !TakeBenchLock()) {
        refusal = "run-sh: refused: " RULE_BENCH ": --bench; another benchmark is running (one at a time, "
                  "AGENTS.md): wait for it to end";
    }
    // (the hook has logged a command it passed on to -c, so -c logs only what it refuses)
    if (!run || refusal) LogDecision(run ? "-c" : "--check", command, where, refusal);
    if (!run || refusal) {
        if (run) fprintf(stderr, "%s\n", refusal);
        else printf("%s\n", refusal ? refusal : "run-sh: allowed");
        FreeAll();
        return refusal ? 126 : 0;
    }
    // bash -c '<command>' [args...]: the arguments after the command are $0, $1, ... as with bash -c
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, "bash", "-c", command);
    for (int i = 3; i < argc; i++) nob_cmd_append(&cmd, argv[i]);
    FreeAll();
    ToolExec(&cmd);  // returns only on failure (it exits 127 / 126)
    return 126;
}

// #endregion

// #region --hook: the PreToolUse hook

// A JSON value as the hook needs it: its type, its source span (copied verbatim into the answer), the
// decoded text of a string, and an object's members.
typedef struct JMember JMember;

typedef struct {
    char type;            // 'o' object, 'a' array, 's' string, 'n' number, 'b' true/false, 'z' null
    size_t start, end;    // the value's source text
    const char *str;      // 's': the decoded text
    struct {
        JMember *items;
        size_t count, capacity;
    } members;            // 'o'
} JValue;

struct JMember {
    const char *key;
    JValue value;
};

typedef struct {
    const char *s;
    size_t n, pos;
    const char *error;
} JReader;

// Steps over JSON whitespace.
static void JSpace(JReader *r)
{
    while (r->pos < r->n && strchr(" \t\r\n", r->s[r->pos])) r->pos++;
}

// Records the first JSON error and returns false.
static bool JFail(JReader *r, const char *what)
{
    if (!r->error) r->error = what;
    return false;
}

// Four hex digits at r->pos into *out (r->pos moves past them); false when they aren't there.
static bool JHex4(JReader *r, unsigned long *out)
{
    if (r->pos + 4 > r->n) return false;
    unsigned long v = 0;
    for (size_t i = 0; i < 4; i++) {
        int c = tolower((unsigned char)r->s[r->pos + i]);
        int d = isdigit(c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        v = v * 16 + (unsigned long)d;
    }
    r->pos += 4;
    *out = v;
    return true;
}

// Appends a code point as UTF-8.
static void AddUtf8(Str *s, unsigned long c)
{
    // the lead byte carries the length; each continuation byte 6 bits, highest first
    static const unsigned char lead[] = {0x00, 0xC0, 0xE0, 0xF0};
    int extra = c < 0x80 ? 0 : c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    PUSH(s, (char)(lead[extra] | (c >> (6 * extra))));
    for (int i = extra - 1; i >= 0; i--) PUSH(s, (char)(0x80 | ((c >> (6 * i)) & 0x3F)));
}

// A JSON string at r->pos, decoded (\uXXXX with surrogate pairs to UTF-8). A NUL in it is refused: a
// command can't hold one.
static bool JString(JReader *r, const char **out)
{
    if (r->pos >= r->n || r->s[r->pos] != '"') return JFail(r, "a string was expected");
    r->pos++;
    Str w = {0};
    for (;;) {
        if (r->pos >= r->n) return JFail(r, "unterminated string");
        unsigned char c = (unsigned char)r->s[r->pos++];
        if (c == '"') break;
        if (c < 0x20) return JFail(r, "a control character in a string");
        if (c != '\\') {
            PUSH(&w, (char)c);
            continue;
        }
        if (r->pos >= r->n) return JFail(r, "unterminated string");
        char e = r->s[r->pos++];
        switch (e) {
        case '"': case '\\': case '/': PUSH(&w, e); break;
        case 'b': PUSH(&w, '\b'); break;
        case 'f': PUSH(&w, '\f'); break;
        case 'n': PUSH(&w, '\n'); break;
        case 'r': PUSH(&w, '\r'); break;
        case 't': PUSH(&w, '\t'); break;
        case 'u': {
            unsigned long cp, lo;
            if (!JHex4(r, &cp)) return JFail(r, "a bad \\u escape");
            // a high surrogate followed by \u and a low one: one code point
            if (cp >= 0xD800 && cp < 0xDC00 && r->pos + 6 <= r->n && r->s[r->pos] == '\\' && r->s[r->pos + 1] == 'u') {
                size_t back = r->pos;
                r->pos += 2;
                if (JHex4(r, &lo) && lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                else r->pos = back;
            }
            if (cp == 0) return JFail(r, "a NUL character in a string");
            AddUtf8(&w, cp);
            break;
        }
        default: return JFail(r, "a bad escape in a string");
        }
    }
    *out = StrC(&w);
    return true;
}

// Any JSON value at r->pos (objects keep their members, arrays are only skipped).
static bool JRead(JReader *r, JValue *v, int depth)
{
    if (depth > 64) return JFail(r, "nested too deep");
    JSpace(r);
    if (r->pos >= r->n) return JFail(r, "a value was expected");
    v->start = r->pos;
    char c = r->s[r->pos];
    if (c == '{' || c == '[') {
        // an object (members kept) or an array (items read and dropped)
        char close = c == '{' ? '}' : ']';
        v->type = c == '{' ? 'o' : 'a';
        r->pos++;
        JSpace(r);
        if (r->pos < r->n && r->s[r->pos] == close) {
            r->pos++;
        } else {
            for (;;) {
                JSpace(r);
                JMember m = {0};
                if (v->type == 'o') {
                    if (!JString(r, &m.key)) return false;
                    JSpace(r);
                    if (r->pos >= r->n || r->s[r->pos] != ':') return JFail(r, "':' was expected");
                    r->pos++;
                }
                if (!JRead(r, &m.value, depth + 1)) return false;
                if (v->type == 'o') PUSH(&v->members, m);
                JSpace(r);
                if (r->pos < r->n && r->s[r->pos] == ',') {
                    r->pos++;
                    continue;
                }
                if (r->pos < r->n && r->s[r->pos] == close) {
                    r->pos++;
                    break;
                }
                return JFail(r, v->type == 'o' ? "',' or '}' was expected" : "',' or ']' was expected");
            }
        }
    } else if (c == '"') {
        v->type = 's';
        if (!JString(r, &v->str)) return false;
    } else if (strncmp(r->s + r->pos, "true", 4) == 0 || strncmp(r->s + r->pos, "null", 4) == 0) {
        v->type = c == 't' ? 'b' : 'z';
        r->pos += 4;
    } else if (strncmp(r->s + r->pos, "false", 5) == 0) {
        v->type = 'b';
        r->pos += 5;
    } else if (c == '-' || isdigit((unsigned char)c)) {
        v->type = 'n';
        while (r->pos < r->n && strchr("+-.eE0123456789", r->s[r->pos])) r->pos++;
    } else {
        return JFail(r, "an unknown value");
    }
    v->end = r->pos;
    return true;
}

// An object's member by key, or NULL.
static const JValue *JGet(const JValue *o, const char *key)
{
    if (!o || o->type != 'o') return NULL;
    for (size_t i = 0; i < o->members.count; i++) {
        if (strcmp(o->members.items[i].key, key) == 0) return &o->members.items[i].value;
    }
    return NULL;
}

// A string member's text, or NULL.
static const char *JGetStr(const JValue *o, const char *key)
{
    const JValue *v = JGet(o, key);
    return v && v->type == 's' ? v->str : NULL;
}

// Appends s as a JSON string (", \, control characters escaped; UTF-8 passed through).
static void JPutString(Str *out, const char *s)
{
    PUSH(out, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"': StrAddC(out, "\\\""); break;
        case '\\': StrAddC(out, "\\\\"); break;
        case '\n': StrAddC(out, "\\n"); break;
        case '\r': StrAddC(out, "\\r"); break;
        case '\t': StrAddC(out, "\\t"); break;
        default:
            if (*p < 0x20) StrAddC(out, Fmt("\\u%04x", *p));
            else PUSH(out, (char)*p);
        }
    }
    PUSH(out, '"');
}

// A word quoted for the shell ('…' with ' written as '\'').
static const char *ShellQuote(const char *s)
{
    Str q = {0};
    PUSH(&q, '\'');
    for (; *s; s++) {
        if (*s == '\'') StrAddC(&q, "'\\''");
        else PUSH(&q, *s);
    }
    PUSH(&q, '\'');
    return StrC(&q);
}

// The path the rewritten command names: <repo>/build/run-sh.o (quoted when it holds characters the shell
// would read).
static const char *WrapperPath(void)
{
    const char *p = Fmt("%s/build/run-sh.o", gToolRoot);
    for (const char *c = p; *c; c++) {
        if (!(isalnum((unsigned char)*c) || strchr("/._-+", *c))) return ShellQuote(p);
    }
    return p;
}

// Is the command already exactly `<this run-sh.o> -c '<text>' [args]`: one segment without writes, its
// first word an absolute path resolving to this program or to <repo>/build/run-sh.o?
static bool AlreadyWrapped(const char *command)
{
    Segments segs = Split(command);
    for (size_t i = 1; i < segs.count; i++) {
        if (!segs.items[i].mark || strchr("()`", segs.items[i].mark)) return false;
    }
    if (!segs.count || segs.items[0].mark || segs.items[0].writes.count) return false;
    const Strings *w = &segs.items[0].words;
    if (w->count < 3 || strcmp(w->items[1], "-c") != 0) return false;
    const char *first = w->items[0];
    if (first[0] != '/' || strpbrk(first, "$`")) return false;
    const char *real = Adopt(realpath(first, NULL));
    const char *self = Adopt(realpath(gToolSelf, NULL));
    const char *canonical = Adopt(realpath(Fmt("%s/build/run-sh.o", gToolRoot), NULL));
    return real && ((self && strcmp(real, self) == 0) || (canonical && strcmp(real, canonical) == 0));
}

// Prints the hook's deny answer with the reason.
static void HookDeny(const char *reason)
{
    Str out = {0};
    StrAddC(&out, "{\"hookSpecificOutput\":{\"hookEventName\":\"PreToolUse\",\"permissionDecision\":\"deny\","
                  "\"permissionDecisionReason\":");
    JPutString(&out, reason);
    StrAddC(&out, "}}\n");
    fwrite(out.items, 1, out.count, stdout);
}

// Does the hook rewrite commands in this permission mode? Measured in Claude Code 2.1.323: allow rules
// and the read-only auto-approval (ls, git status) are matched against the rewritten command, so in the
// modes that ask (default, acceptEdits, plan) every wrapped command would need approval. There the hook only
// checks (refused: deny; allowed: unchanged, the normal permission flow), unless `--rewrite all`. The modes
// that never ask (bypassPermissions: request sessions and the coordinator; dontAsk; auto, whose classifier
// approves wrapped commands) and an unknown or missing mode are rewritten.
static bool RewriteInMode(const char *mode, bool all)
{
    if (all || !mode) return true;
    return !(strcmp(mode, "default") == 0 || strcmp(mode, "acceptEdits") == 0 || strcmp(mode, "plan") == 0);
}

// $MONOLITH_GUARD_PROOF names a file: one line per command the hook decided, "allowed" or "refused", a tab,
// the command (docs/code/run-sh.md#the-proof-file). Whoever started the session compares it with the commands
// the program reports, so a hook that was skipped is noticed. False when the line can't be written.
static bool WriteProof(const char *command, bool refused)
{
    const char *path = getenv("MONOLITH_GUARD_PROOF");
    if (!path || !path[0]) return true;
    Str line = {0};
    StrAddC(&line, refused ? "refused\t" : "allowed\t");
    StrAddEscaped(&line, command);
    PUSH(&line, '\n');
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    bool ok = write(fd, line.items, line.count) == (ssize_t)line.count;
    return close(fd) == 0 && ok;
}

// run-sh.o --hook [codex | --rewrite all]: the PreToolUse answer for one tool call
// (docs/code/run-sh.md#the-hook). allowWord: the rewrite also says permissionDecision "allow" (Codex takes
// no updatedInput without it).
static int Hook(bool rewriteAll, bool allowWord)
{
    // the tool call's JSON, all of stdin
    Nob_String_Builder in = {0};
    char buf[65536]; // TODO:
    for (;;) {
        ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        nob_sb_append_buf(&in, buf, (size_t)n);
    }
    const char *text = Dup(in.items ? in.items : "", in.count);
    size_t len = in.count;
    nob_sb_free(in);

    // the parts the hook needs
    JReader r = {.s = text, .n = len};
    JValue root = {0};
    if (!JRead(&r, &root, 0) || root.type != 'o') {
        ToolErr("--hook: can't read the tool call's JSON on stdin (%s); the call is blocked. Turn the hook off "
                "in /hooks if this keeps happening.", r.error ? r.error : "not an object");
        FreeAll();
        return 2;
    }
    const char *tool = JGetStr(&root, "tool_name");
    const JValue *input = JGet(&root, "tool_input");
    const char *command = JGetStr(input, "command");
    const char *cwd = JGetStr(&root, "cwd");
    // only Bash and Monitor run shell commands; a Monitor on a WebSocket has no command
    if (!tool || (strcmp(tool, "Bash") != 0 && strcmp(tool, "Monitor") != 0) || !command) {
        FreeAll();
        return 0;
    }

    // the decision: deny, pass unchanged, or rewrite
    const char *refusal = Decide(command, cwd);
    LogDecision(Fmt("--hook %s", tool), command, cwd, refusal);
    if (!WriteProof(command, refusal != NULL)) {
        ToolErr("--hook: can't write the proof file $MONOLITH_GUARD_PROOF (%s); the call is blocked.", strerror(errno));
        FreeAll();
        return 2;
    }
    if (refusal) {
        HookDeny(refusal);
        FreeAll();
        return 0;
    }
    if (AlreadyWrapped(command) || !RewriteInMode(JGetStr(&root, "permission_mode"), rewriteAll)) {
        FreeAll();
        return 0;
    }

    // the rewrite: tool_input with "command" replaced, every other member copied as it was written
    Str out = {0};
    StrAddC(&out, "{\"hookSpecificOutput\":{\"hookEventName\":\"PreToolUse\",");
    if (allowWord) StrAddC(&out, "\"permissionDecision\":\"allow\",");
    StrAddC(&out, "\"updatedInput\":{");
    for (size_t i = 0; i < input->members.count; i++) {
        const JMember *m = &input->members.items[i];
        if (i) PUSH(&out, ',');
        JPutString(&out, m->key);
        PUSH(&out, ':');
        if (strcmp(m->key, "command") == 0) {
            JPutString(&out, Fmt("%s -c %s", WrapperPath(), ShellQuote(command)));
        } else {
            StrAdd(&out, text + m->value.start, m->value.end - m->value.start);
        }
    }
    StrAddC(&out, "}}}\n");
    fwrite(out.items, 1, out.count, stdout);
    fflush(stdout);
    FreeAll();
    return 0;
}

// #endregion

// The usage text, on stderr.
static void Usage(void)
{
    fprintf(stderr,
            "usage: run-sh.o -c '<command line>' [arg0 [args...]]   check, then run it with bash -c\n"
            "       run-sh.o --check '<command line>'             only print the decision\n"
            "       run-sh.o --hook [--rewrite unprompted|all]    the PreToolUse hook (JSON on stdin)\n"
            "       run-sh.o --hook codex                         the same, its answers in Codex's form\n"
            "The rules, the log (build/run-sh/logs/<date>.log) and the limits: docs/code/run-sh.md.\n");
}

// Rebuilds itself when its source changed (ToolInit), then runs the mode its arguments name: -c, --check,
// --hook or --help; anything else is a usage error (exit 2).
int main(int argc, char **argv)
{
    // name, repo root, rebuild when tools/run-sh.c, tools/tool.h, src/scratch.h or nob.h is newer than this binary
    ToolInit(argv, "run-sh", "run-sh");
    gRootReal = Adopt(realpath(gToolRoot, NULL));
    if (!gRootReal) gRootReal = gToolRoot;
    // (gRootReal lives in the arena, which CheckAndRun / Hook free at their end; nothing reads
    // it after that)

    if (argc >= 3 && strcmp(argv[1], "-c") == 0) return CheckAndRun(true, argc, argv);
    if (argc == 3 && strcmp(argv[1], "--check") == 0) return CheckAndRun(false, argc, argv);
    if (argc == 2 && strcmp(argv[1], "--hook") == 0) return Hook(false, false);
    if (argc == 3 && strcmp(argv[1], "--hook") == 0 && strcmp(argv[2], "codex") == 0) return Hook(false, true);
    if (argc == 4 && strcmp(argv[1], "--hook") == 0 && strcmp(argv[2], "--rewrite") == 0) {
        if (strcmp(argv[3], "all") == 0) return Hook(true, false);
        if (strcmp(argv[3], "unprompted") == 0) return Hook(false, false);
    }
    FreeAll();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        Usage();
        return 0;
    }
    Usage();
    return 2;
}
