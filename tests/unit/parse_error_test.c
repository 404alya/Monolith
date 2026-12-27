// Error messages of the map-text parser (runtime/monolith_scene.c, region "Parser"): "<file>:<line>:
// <message>", built straight into the runtime's last error (MS_LastError), with no message buffer in
// between and no length limit. A bad token of any length (here up to 100 000 bytes) arrives whole and
// valid UTF-8; a successful load after a failure clears the message. Short messages keep their exact
// text. The messages of imports (a map in several map-text files) name the file that holds the line;
// LiveEditCases checks the file list, the hashes and a live edit of an imported file. Built like the
// editor (the runtime with MONOLITH_EDITOR) with ASan + UBSan:
//   ./build.sh test parse_error          (builds it and runs it in build/parse-error-test/)
//   parse_error_test <scratch folder>
#include "monolith_scene.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int fails, loads;
static char dir[1024];

// True if s is valid UTF-8 to its end (in particular: it doesn't end in half a character)
static bool WholeUtf8(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int n = *p < 0x80 ? 1 : *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : *p >= 0xC0 ? 2 : 0;
        if (n == 0) return false;
        for (int k = 1; k < n; k++) if ((p[k] & 0xC0) != 0x80) return false;
        p += n;
    }
    return true;
}

// Writes `text` as <dir>/<name>.map; its path in *path
static void WriteMap(const char *name, const char *text, char *path, int pathSize)
{
    snprintf(path, pathSize, "%s/%s.map", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fputs(text, f) == EOF) { printf("FAIL cannot write %s\n", path); exit(1); }
    fclose(f);
}

// Loads the map (no GPU): true if it was refused, as every map here must be (the reason in
// MS_LastError())
static bool Refused(const char *path)
{
    loads++;
    MS_Scene *s = MS_Load(path, &(MS_LoadOptions){ .noGpu = true });
    if (s) { MS_Unload(s); return false; }
    return true;
}

// The map must be refused with exactly "<path>:<line>: <message>"
static void ExpectExact(const char *what, const char *text, int line, const char *message)
{
    char path[1100], want[2048];
    WriteMap(what, text, path, sizeof(path));
    snprintf(want, sizeof(want), "%s:%d: %s", path, line, message);
    if (!Refused(path)) { printf("FAIL %s: loaded\n", what); fails++; }
    else if (strcmp(MS_LastError(), want) != 0) { printf("FAIL %s:\n  got  %s\n  want %s\n", what, MS_LastError(), want); fails++; }
    else printf("ok   %s: %s\n", what, MS_LastError());
}

// An older map: refused at `line` with the message that names the map's own path (format N)
static void ExpectOlder(const char *what, const char *text, int line, int format)
{
    char path[1100], message[1400];
    snprintf(path, sizeof(path), "%s/%s.map", dir, what);
    snprintf(message, sizeof(message), "map format %d is older than this monolith (4): run /migrate-map %s in "
             "Claude Code (docs/map-format.md \xC2\xA7" "1.3)", format, path);
    ExpectExact(what, text, line, message);
}

// A map refused with exactly "<path>: <message>" (no line: a message about the whole file)
static void ExpectFile(const char *what, const char *text, const char *message)
{
    char path[1100], want[2048];
    WriteMap(what, text, path, sizeof(path));
    snprintf(want, sizeof(want), "%s: %s", path, message);
    if (!Refused(path)) { printf("FAIL %s: loaded\n", what); fails++; }
    else if (strcmp(MS_LastError(), want) != 0) { printf("FAIL %s:\n  got  %s\n  want %s\n", what, MS_LastError(), want); fails++; }
    else printf("ok   %s: %s\n", what, MS_LastError());
}

// A long message: whole (it starts with "<path>:<line>: ", contains `token` and ends with `tail`),
// valid UTF-8, the same on a second failing load
static void ExpectLong(const char *what, const char *text, int line, const char *token, const char *tail)
{
    char path[1100], head[1200];
    WriteMap(what, text, path, sizeof(path));
    snprintf(head, sizeof(head), "%s:%d: ", path, line);
    if (!Refused(path)) { printf("FAIL %s: loaded\n", what); fails++; return; }
    const char *full = MS_LastError();
    size_t len = strlen(full), tailLen = strlen(tail);
    if (strncmp(full, head, strlen(head)) != 0 || !strstr(full, token) || len < tailLen ||
        strcmp(full + len - tailLen, tail) != 0 || !WholeUtf8(full)) {
        printf("FAIL %s: the message isn't whole: %.2000s\n", what, full); fails++; return;
    }
    printf("ok   %s: whole (%zu bytes, the token %zu): %.*s…%s\n", what, len, strlen(token),
           (int)strlen(head) + 24, full, full + len - tailLen - 8);
    char *first = MS_StrDup(full);      // (full is valid only until the next MS_* call)
    if (!first) exit(1);
    if (!Refused(path) || strcmp(MS_LastError(), first) != 0) { printf("FAIL %s: a second load gave another message\n", what); fails++; }
    free(first);
}

// Writes `text` as <dir>/<rel>, a map-text file another map imports (rel may name a subfolder of
// dir: it is made)
static void WritePart(const char *rel, const char *text)
{
    char path[1100];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    char *slash = strrchr(path, '/');
    if (slash && strchr(rel, '/')) {
        *slash = '\0';
        mkdir(path, 0755);
        *slash = '/';
    }
    FILE *f = fopen(path, "wb");
    if (!f || fputs(text, f) == EOF) { printf("FAIL cannot write %s\n", path); exit(1); }
    fclose(f);
}

// A map with imports, refused with exactly "<dir>/<errRel>:<line>: <message>": the message names the
// map-text file that holds the line (errRel: package-relative; the main file is <what>.map)
static void ExpectIn(const char *what, const char *text, const char *errRel, int line, const char *message)
{
    char path[1100], want[4096];
    WriteMap(what, text, path, sizeof(path));
    snprintf(want, sizeof(want), "%s/%s:%d: %s", dir, errRel, line, message);
    if (!Refused(path)) { printf("FAIL %s: loaded\n", what); fails++; }
    else if (strcmp(MS_LastError(), want) != 0) { printf("FAIL %s:\n  got  %s\n  want %s\n", what, MS_LastError(), want); fails++; }
    else printf("ok   %s: %s\n", what, MS_LastError());
}

// FNV-1a 64 of n bytes, continuing from h
static unsigned long long Fnv(unsigned long long h, const void *data, size_t n)
{
    for (size_t i = 0; i < n; i++) h = (h ^ ((const unsigned char *)data)[i]) * 1099511628211ULL;
    return h;
}

// A loaded map's boxes and hashes, for the main-cap cases: true if `path` loads and has the two boxes
// of `want` (any order of loads); *look gets the look hash
static bool SameBoxes(const char *path, const BoundingBox *want, unsigned long long *hash)
{
    loads++;
    MS_Scene *s = MS_Load(path, &(MS_LoadOptions){ .noGpu = true });
    if (!s) { printf("FAIL main-cap: refused: %s\n", MS_LastError()); return false; }
    bool same = s->boxCount == 2 && memcmp(s->boxes, want, sizeof(BoundingBox) * 2) == 0;
    if (hash) *hash = s->hash;
    MS_Unload(s);
    return same;
}

// The whole file (heap; *size its length)
static unsigned char *Bytes(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL cannot read %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    unsigned char *b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { printf("FAIL cannot read %s\n", path); exit(1); }
    fclose(f);
    *size = (size_t)n;
    return b;
}

// `main-cap <number>` (docs/map-format.md 2.10): each refused form with its file and line, and an
// accepted line that changes nothing, loaded from text and from the compiled map
static void MainCapCases(void)
{
#define TAKES "main-cap takes one number: main-cap <number> (at least 1, such as 2 or 1.5)"
#define BOX "box 0 0 0 1 1 1\n"
    ExpectExact("cap-missing", "monolith 4\nmain-cap\n" BOX, 2, TAKES);
    ExpectExact("cap-extra", "monolith 4\nmain-cap 2 3\n" BOX, 2, TAKES);
    ExpectExact("cap-string", "monolith 4\nmain-cap \"2\"\n" BOX, 2, TAKES);
    static const char *const bad[] = { "0.5", "0", "0.999", "-2", "+2", "two", "1e3", "0x2", "inf", "nan", "2.", ".5", "1.5.1", "1,5" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char what[32], text[128], message[128];
        snprintf(what, sizeof(what), "cap-bad-%zu", i);
        snprintf(text, sizeof(text), "monolith 4\nmain-cap %s\n" BOX, bad[i]);
        snprintf(message, sizeof(message), "main-cap: \"%s\" is not a number of at least 1 written as 2 or 1.5", bad[i]);
        ExpectExact(what, text, 2, message);
    }
    ExpectExact("cap-large", "monolith 4\nmain-cap 1431656\n" BOX, 2,
                "main-cap: 1431656 is too large (the line limit would overflow)");
    ExpectExact("cap-huge", "monolith 4\nmain-cap 99999999999999999999999999\n" BOX, 2,
                "main-cap: 99999999999999999999999999 is too large (the line limit would overflow)");
    ExpectExact("cap-twice", "monolith 4\nmain-cap 2\n" BOX "main-cap 2\n", 4,
                "main-cap is written once per map (the first is on line 2)");
    ExpectExact("cap-id", "monolith 4\nid 4 main-cap 2\n" BOX, 2, "main-cap takes no id or repeat prefix: main-cap <number>");
    ExpectExact("cap-repeat", "monolith 4\nrepeat 2 1 0 0 main-cap 2\n" BOX, 2,
                "main-cap takes no id or repeat prefix: main-cap <number>");

    // before the format line: the format line must come first
    char path[1100], head[1200];
    WriteMap("cap-first", "main-cap 2\nmonolith 4\n" BOX, path, sizeof(path));
    snprintf(head, sizeof(head), "%s:1: map format 1 is older", path);
    bool refused = Refused(path) && strncmp(MS_LastError(), head, strlen(head)) == 0;
    if (refused) printf("ok   cap-first: %s\n", MS_LastError());
    else { printf("FAIL cap-first: %s\n", MS_LastError()); fails++; }

    // in an imported file
    WritePart("parts/cap.map", "monolith 4\nmain-cap 2\n" BOX);
    ExpectIn("cap-part", "monolith 4\nimport \"parts/cap.map\"\n", "parts/cap.map", 2,
             "main-cap lines belong in the main map file (cap-part.map)");

    // Accepted: the same scene as with a comment of the same length in its place, from the text and from
    // the compiled map, which differs only in the text's two hashes (header and source record, 8 bytes each)
    const char *boxes = "box 0 0 0 1 1 1\nbox 2 0 0 3 1 1\n";
    const BoundingBox two[2] = { { { 0, 0, 0 }, { 1, 1, 1 } }, { { 2, 0, 0 }, { 3, 1, 1 } } };
    static const char *const good[] = { "main-cap 1", "main-cap 2", "main-cap 1.5", "main-cap 1431655.7" };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        unsigned char *bytes[2] = { NULL, NULL };
        size_t size[2] = { 0, 0 }, differ = 0;
        unsigned long long hash[2] = { 0, 0 };
        bool ok = true;
        for (int with = 0; ok && with < 2; with++) {
            char comment[32], text[256], compiled[1200];
            snprintf(comment, sizeof(comment), "#%*s", (int)strlen(good[i]) - 1, "");
            snprintf(text, sizeof(text), "monolith 4\n%s\n%s", with ? good[i] : comment, boxes);
            WriteMap("cap-ok", text, path, sizeof(path));
            snprintf(compiled, sizeof(compiled), "%s/cap-ok.mapb", dir);
            ok = SameBoxes(path, two, &hash[with]) && MS_Compile(path, compiled) && SameBoxes(compiled, two, NULL);
            if (ok) bytes[with] = Bytes(compiled, &size[with]);
        }
        for (size_t k = 0; ok && k < size[0] && k < size[1]; k++) differ += bytes[0][k] != bytes[1][k];
        ok = ok && size[0] == size[1] && differ > 0 && differ <= 16 && hash[0] != hash[1];
        if (ok) printf("ok   cap-ok %s: two boxes from text and compiled; %zu of %zu compiled bytes differ\n",
                       good[i], differ, size[0]);
        else { printf("FAIL cap-ok %s: %zu bytes differ, sizes %zu / %zu: %s\n", good[i], differ, size[0], size[1], MS_LastError()); fails++; }
        free(bytes[0]);
        free(bytes[1]);
    }
#undef TAKES
#undef BOX
}

// A check of the live-edit cases: prints ok / FAIL with what
static void Check(bool ok, const char *what)
{
    if (ok) printf("ok   %s\n", what);
    else { printf("FAIL %s (last error: %s)\n", what, MS_LastError()); fails++; }
}

// A map with an import, loaded and edited live (MS_EditSetText, noGpu): the file list, the lines of
// each file, the map text's hash (docs/code/monolith_scene.md, "Imports": path NUL size NUL bytes of
// each file), and an import taking the text given for its path (an error in it names the part's
// line; the scene stays as it was), else the file on disk
static void LiveEditCases(void)
{
    const char *mainText = "monolith 4\nbox 0 0 0 1 1 1\nimport \"parts/live.map\"\n";
    const char *partText = "monolith 4\nbox 2 0 0 3 1 1\n";
    char path[1100], want[2048];
    WritePart("parts/live.map", partText);
    WriteMap("live", mainText, path, sizeof(path));
    loads++;
    MS_Scene *s = MS_Load(path, &(MS_LoadOptions){ .noGpu = true });
    if (!s) { printf("FAIL live: refused: %s\n", MS_LastError()); fails++; return; }

    // The file list and the lines
    const MS_MapFile *mainFile = MS_MapFileAt(s, 0), *part = MS_MapFileAt(s, 1);
    Check(MS_MapFileCount(s) == 2 && mainFile && part && strcmp(mainFile->path, "live.map") == 0 &&
          strcmp(part->path, "parts/live.map") == 0 && part->importFile == 0 && part->importLine == 3 &&
          mainFile->importFile == -1 && MS_MapFileFind(s, "parts/live.map") == 1 && !MS_MapFileAt(s, 2),
          "live: two map-text files, the part imported at live.map:3");
    int len;
    const char *line = MS_LineText(s, 1, 2, &len);
    Check(line && len == 15 && memcmp(line, "box 2 0 0 3 1 1", 15) == 0 && !MS_LineText(s, 1, 3, &len) &&
          s->boxCount == 2 && s->boxRefs[1].file == 1 && s->boxRefs[1].line == 2 && s->boxRefs[0].file == 0,
          "live: the part's lines, its box at parts/live.map:2");
    unsigned long long h = 0xcbf29ce484222325ULL;
    const char *names[2] = { "live.map", "parts/live.map" }, *texts[2] = { mainText, partText };
    for (int i = 0; i < 2; i++) {
        char size[24];
        int n = snprintf(size, sizeof(size), "%zu", strlen(texts[i]));
        h = Fnv(h, names[i], strlen(names[i]) + 1);
        h = Fnv(h, size, (size_t)n + 1);
        h = Fnv(h, texts[i], strlen(texts[i]));
    }
    Check(s->hash == h && mainFile->hash == Fnv(0xcbf29ce484222325ULL, mainText, strlen(mainText)) &&
          part->hash == Fnv(0xcbf29ce484222325ULL, partText, strlen(partText)) && part->size == (long long)strlen(partText),
          "live: the combined hash and each file's own");
    bool watched = false;
    for (int i = 0; i < MS_DependencyCount(s); i++) {
        const char *dep = MS_Dependency(s, i);
        size_t n = strlen(dep);
        watched = watched || (n >= 14 && strcmp(dep + n - 14, "parts/live.map") == 0);
    }
    Check(watched, "live: the part is a dependency (hot reload watches it)");

    // A broken text given for the part: refused at the part's line, the scene unchanged
    const char *bad = "monolith 4\nbox 2 0 0 3 1 abc\n";
    MS_MapFileText files[2] = { { "live.map", mainText, (int)strlen(mainText) }, { "parts/live.map", bad, (int)strlen(bad) } };
    snprintf(want, sizeof(want), "%s/parts/live.map:2: bad number 'abc'", dir);
    Check(MS_EditSetText(s, files, 2, NULL) == MS_RELOAD_FAILED && strcmp(MS_LastError(), want) == 0 && s->boxCount == 2,
          "live: a broken part text is refused with the part's line");

    // A good one: the part's text is the given one (a box more), the hash follows it
    const char *more = "monolith 4\nbox 2 0 0 3 1 1\nbox 4 0 0 5 1 1\n";
    files[1].text = more;
    files[1].size = (int)strlen(more);
    int size;
    Check(MS_EditSetText(s, files, 2, NULL) == MS_RELOADED && s->boxCount == 3 && s->boxRefs[2].file == 1 &&
          s->boxRefs[2].line == 3 && strcmp(MS_MapText(s, 1, &size), more) == 0 && size == (int)strlen(more) &&
          MS_MapFileAt(s, 1)->hash == Fnv(0xcbf29ce484222325ULL, more, strlen(more)) && s->hash != h,
          "live: the text given for the part is parsed");

    // Only the main file's text: the part is read from disk again
    Check(MS_EditSetText(s, files, 1, NULL) == MS_RELOADED && s->boxCount == 2 && s->hash == h,
          "live: without a text for the part, the file on disk");
    MS_Unload(s);
}

// Writes `text` as a map that loads: the load must succeed and leave MS_LastError() ""
static void ExpectCleared(const char *what, const char *text)
{
    char path[1100];
    WriteMap(what, text, path, sizeof(path));
    bool hadError = MS_LastError()[0] != 0;
    loads++;
    MS_Scene *s = MS_Load(path, &(MS_LoadOptions){ .noGpu = true });
    if (!s) { printf("FAIL %s: refused: %s\n", what, MS_LastError()); fails++; return; }
    MS_Unload(s);
    if (!hadError) { printf("FAIL %s: no error before the load to clear\n", what); fails++; }
    else if (MS_LastError()[0]) { printf("FAIL %s: the last error is still \"%s\"\n", what, MS_LastError()); fails++; }
    else printf("ok   %s: loaded after a failure, MS_LastError() is \"\"\n", what);
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: parse_error_test <scratch folder>\n"); return 2; }
    SetTraceLogLevel(LOG_ERROR);
    snprintf(dir, sizeof(dir), "%s", argv[1]);

    // Short messages: the exact text
    ExpectExact("short-number", "monolith 4\nbox 0 0 0 1 1 abc\n", 2, "bad number 'abc'");
    ExpectExact("short-keyword", "monolith 4\nenv fog.mode fuzzy\n", 2,
                "bad fog mode 'fuzzy' (expected disabled linear exp2 exp)");
    ExpectExact("short-format", "monolith 99\n", 1, "map format 99 is newer than this monolith (4): update monolith");

    // The paint grid (docs/painting.md 17.1): 0 or 1..1024 texels per metre, on a material and map-wide
    ExpectExact("paint-grid-low", "monolith 4\nmaterial \"a\" paint_grid 0.5\nbox 0 0 0 1 1 1\n", 2,
                "paint_grid must be 0 (none) or 1..1024 texels per metre");
    ExpectExact("paint-grid-high", "monolith 4\nmaterial \"a\" paint_grid 2000\nbox 0 0 0 1 1 1\n", 2,
                "paint_grid must be 0 (none) or 1..1024 texels per metre");
    ExpectExact("paint-grid-none", "monolith 4\nmaterial \"a\" paint_grid\nbox 0 0 0 1 1 1\n", 2,
                "material key 'paint_grid' takes 1 number");
    ExpectExact("env-paint-grid-low", "monolith 4\nenv paint.grid 0.25\nbox 0 0 0 1 1 1\n", 2,
                "paint.grid must be 0 (none) or 1..1024 texels per metre");
    ExpectExact("env-paint-grid-high", "monolith 4\nenv paint.grid 1025\nbox 0 0 0 1 1 1\n", 2,
                "paint.grid must be >= 0 and <= 1024");
    ExpectExact("env-paint-grid-negative", "monolith 4\nenv paint.grid -1\nbox 0 0 0 1 1 1\n", 2,
                "paint.grid must be >= 0 and <= 1024");
    // Runtime paint's opt-out (docs/painting.md 19.1): on / off on a material, 1 / 0 map-wide
    ExpectExact("paint-runtime-word", "monolith 4\nmaterial \"a\" paint_runtime maybe\nbox 0 0 0 1 1 1\n", 2,
                "bad switch 'maybe' (expected off on)");
    ExpectExact("env-paint-runtime-two", "monolith 4\nenv paint.runtime 2\nbox 0 0 0 1 1 1\n", 2,
                "paint.runtime must be 1 (materials take runtime paint) or 0");
    // The sun's shadow cascades (env shadow.cascades 1..4; 0 and 5 are refused)
    ExpectExact("env-shadow-cascades-zero", "monolith 4\nenv shadow.cascades 0\nbox 0 0 0 1 1 1\n", 2,
                "shadow.cascades must be 1..4");
    ExpectExact("env-shadow-cascades-five", "monolith 4\nenv shadow.cascades 5\nbox 0 0 0 1 1 1\n", 2,
                "shadow.cascades must be 1..4");
    // A light's shadow biases: one number each, not negative
    ExpectExact("light-depth-bias-negative", "monolith 4\nlight point 0 1 0 shadow on depthBias -0.1\nbox 0 0 0 1 1 1\n", 2,
                "light key 'depthBias' must not be negative");
    ExpectExact("light-slope-bias-none", "monolith 4\nlight point 0 1 0 slopeBias shadow on\nbox 0 0 0 1 1 1\n", 2,
                "light key 'slopeBias' takes one number");

    // The format line: exactly the current format (4). Without one a file is format 1, reported at
    // its first statement; a file of only comments has nothing to migrate
    ExpectOlder("format-none", "# an old map\n\nbox 0 0 0 1 1 1\n", 3, 1);
    ExpectOlder("format-2", "monolith 2\nbox 0 0 0 1 1 1\n", 1, 2);
    // (format 3 had weather keys: the message names the skill that says where they went)
    ExpectOlder("format-3", "monolith 3\nenv rain.strength 0.5\nbox 0 0 0 1 1 1\n", 1, 3);
    ExpectExact("format-5", "# a newer map\nmonolith 5\nbox 0 0 0 1 1 1\n", 2,
                "map format 5 is newer than this monolith (4): update monolith");
    ExpectExact("format-3-at", "monolith 4\nrepeat 2 0 0 1 at 0 0 5 box 0 0 0 1 1 1\n", 2,
                "unknown keyword 'at' (expected group, box, block, stairs, waffle, barrier, shape, model, light, "
                "fogbank, probe, material, use, env, fogzone, paint, import, spawn, viewpoint, note, variation, in, id or repeat)");
    ExpectFile("comments-only", "# nothing\n\n   # but comments\n", "map is empty (no boxes, models or shapes)");

    // Imports (docs/map-format.md 2.10): each file once (a second import names where it was first
    // imported; a cycle shows the chain of open files), inside the package, there, a .map file, one
    // quoted path; env / spawn / viewpoint only in the main file; each part with the current format
    // line (the migration named for the main file); an error in a part names the part and its line;
    // a duplicate id names both files' lines
    char msg[2048];
    WritePart("imp-a.map", "monolith 4\nbox 0 0 0 1 1 1\n");
    ExpectExact("import-twice", "monolith 4\nimport \"imp-a.map\"\nimport \"./imp-a.map\"\n", 3,
                "\"imp-a.map\" is already imported (at import-twice.map:2): a file is read once per map");
    ExpectExact("import-self", "monolith 4\nbox 0 0 0 1 1 1\nimport \"import-self.map\"\n", 3,
                "import cycle: \"import-self.map\" is already being read: import-self.map -> import-self.map");
    WritePart("cyc-a.map", "monolith 4\nimport \"cyc-b.map\"\n");
    WritePart("cyc-b.map", "monolith 4\nbox 0 0 0 1 1 1\nimport \"cyc-a.map\"\n");
    ExpectIn("import-cycle", "monolith 4\nimport \"cyc-a.map\"\n", "cyc-b.map", 3,
             "import cycle: \"cyc-a.map\" is already being read: cyc-a.map -> cyc-b.map -> cyc-a.map");
    ExpectExact("import-outside", "monolith 4\nimport \"../imp-a.map\"\n", 2,
                "path must stay inside the package: \"../imp-a.map\"");
    ExpectExact("import-missing", "monolith 4\nbox 0 0 0 1 1 1\nimport \"parts/nope.map\"\n", 3,
                "file not found: \"parts/nope.map\" (paths are relative to the package folder)");
    ExpectExact("import-not-map", "monolith 4\nimport \"textures/a.png\"\n", 2,
                "import: \"textures/a.png\" is not a map-text file (an imported file's name ends in .map)");
    ExpectExact("import-unquoted", "monolith 4\nimport imp-a.map\n", 2, "a path must be in double quotes: \"imp-a.map\"");
    ExpectExact("import-two-paths", "monolith 4\nimport \"imp-a.map\" \"cyc-a.map\"\n", 2,
                "import takes one path in double quotes: import \"parts/name.map\"");
    ExpectExact("import-none", "monolith 4\nimport\n", 2, "import takes one path in double quotes: import \"parts/name.map\"");
    ExpectExact("import-id-prefix", "monolith 4\nid 4 import \"imp-a.map\"\n", 2,
                "import takes no id or repeat prefix: import \"parts/name.map\"");
    ExpectExact("import-repeat-prefix", "monolith 4\nrepeat 3 1 0 0 import \"imp-a.map\"\n", 2,
                "import takes no id or repeat prefix: import \"parts/name.map\"");
    // Nesting cap: deep/d1.map imports deep/d2.map ... each one level deeper; the main file is
    // level 1, so deep/d256.map's import is the 257th open file
    for (int k = 1; k <= 257; k++) {
        char rel[64], text[128];
        snprintf(rel, sizeof(rel), "deep/d%d.map", k);
        snprintf(text, sizeof(text), "monolith 4\nbox 0 0 0 1 1 1\nimport \"deep/d%d.map\"\n", k + 1);
        WritePart(rel, text);
    }
    ExpectIn("import-too-deep", "monolith 4\nimport \"deep/d1.map\"\n", "deep/d255.map", 3,
             "imports nested more than 256 files deep");
    WritePart("parts/env.map", "monolith 4\nbox 0 0 0 1 1 1\nenv fog.density 0.01\n");
    WritePart("parts/spawn.map", "monolith 4\nspawn 0 0 3 0\n");
    WritePart("parts/view.map", "monolith 4\n\nviewpoint \"v\" 0 1 5 0 1 0\n");
    ExpectIn("import-env", "monolith 4\nimport \"parts/env.map\"\n", "parts/env.map", 3,
             "env lines belong in the main map file (import-env.map)");
    ExpectIn("import-spawn", "monolith 4\nbox 0 0 0 1 1 1\nimport \"parts/spawn.map\"\n", "parts/spawn.map", 2,
             "spawn lines belong in the main map file (import-spawn.map)");
    ExpectIn("import-viewpoint", "monolith 4\nbox 0 0 0 1 1 1\nimport \"parts/view.map\"\n", "parts/view.map", 3,
             "viewpoint lines belong in the main map file (import-viewpoint.map)");
    WritePart("parts/fogzone.map", "monolith 4\nfogzone 0 0 0 1 1 1 fade 5 fog.density 0.01\n");
    ExpectIn("import-fogzone", "monolith 4\nbox 0 0 0 1 1 1\nimport \"parts/fogzone.map\"\n", "parts/fogzone.map", 2,
             "fogzone lines belong in the main map file (import-fogzone.map)");
    // probe (docs/reflection-probes.md): its numbers, its keys and their ranges
    ExpectExact("probe-no-size", "monolith 4\nbox 0 0 0 1 1 1\nprobe 0 0 0 4 3\n", 3,
                "probe takes a place and a size: probe x y z sx sy sz");
    ExpectExact("probe-size", "monolith 4\nbox 0 0 0 1 1 1\nprobe 0 0 0 4 0 4\n", 3,
                "probe: the size must be above 0 and at most 10000");
    ExpectExact("probe-eye", "monolith 4\nbox 0 0 0 1 1 1\nprobe 0 0 0 4 3 4 eye 0 3.5 0\n", 3,
                "probe: eye must lie inside the box");
    ExpectExact("probe-eye-numbers", "monolith 4\nbox 0 0 0 1 1 1\nprobe 0 0 0 4 3 4 eye 0 1\n", 3,
                "probe key 'eye' takes 3 numbers, got 2");
    ExpectExact("probe-fade", "monolith 4\nbox 0 0 0 1 1 1\nprobe 0 0 0 4 3 4 fade -1\n", 3,
                "probe: fade takes 0 to 100");
    ExpectExact("probe-twice", "monolith 4\nbox 0 0 0 1 1 1\nprobe 0 0 0 4 3 4 fade 1 fade 2\n", 3,
                "probe: fade given twice");
    ExpectExact("probe-key", "monolith 4\nbox 0 0 0 1 1 1\nprobe 0 0 0 4 3 4 density 1\n", 3,
                "unknown probe key 'density' (eye rot fade)");
    ExpectExact("probe-pivot", "monolith 4\nbox 0 0 0 1 1 1\nprobe 0 0 0 4 3 4 pivot 0 0 0\n", 3,
                "a probe takes no pivot or movable");
    // fogbank (docs/fog-banks.md): its numbers, its keys and their ranges
    ExpectExact("fogbank-no-size", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1\n", 3,
                "fogbank takes a place, a size and a density: fogbank x y z sx sy sz density 0.12");
    ExpectExact("fogbank-no-density", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 soft 0.5\n", 3,
                "fogbank takes a place, a size and a density: fogbank x y z sx sy sz density 0.12");
    ExpectExact("fogbank-size", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 0 1 density 0.1\n", 3,
                "fogbank: each size must be above 0 metres and at most 1e6");
    ExpectExact("fogbank-density", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 density 11\n", 3,
                "fogbank: density must be 0 to 10 (per metre; 0.05 is thin, 0.3 hides what is behind)");
    ExpectExact("fogbank-soft", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 density 0.1 soft 1.5\n", 3,
                "fogbank: soft must be 0 to 1");
    ExpectExact("fogbank-noise", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 density 0.1 noise 2 1\n", 3,
                "fogbank: the noise amount must be 0 to 1");
    ExpectExact("fogbank-noise-size", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 density 0.1 noise 1 0\n", 3,
                "fogbank: the noise size must be 0.1 to 1000 metres");
    ExpectExact("fogbank-drift", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 density 0.1 drift 0 0 101\n", 3,
                "fogbank: drift must be at most 100 m/s along each axis");
    ExpectExact("fogbank-key", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 density 0.1 fade 2\n", 3,
                "unknown fogbank key 'fade' (density rot color soft noise drift)");
    ExpectExact("fogbank-twice", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 density 0.1 density 0.2\n", 3,
                "fogbank: density given twice");
    ExpectExact("fogbank-values", "monolith 4\nbox 0 0 0 1 1 1\nfogbank 0 0 0 1 1 1 density 0.1 rot 1 2\n", 3,
                "fogbank key 'rot' takes 3 numbers, got 2");
    ExpectExact("fogbank-far", "monolith 4\nbox 0 0 0 1 1 1\nrepeat 3 3e38 0 0 fogbank 0 0 0 1 1 1 density 0.1\n", 3,
                "fogbank: a copy's position is out of range");
    // fogzone (docs/map-format.md 2.6): the fade, the keys and their values
    ExpectExact("fogzone-no-fade", "monolith 4\nbox 0 0 0 1 1 1\nfogzone 0 0 0 1 1 1 fog.density 0.01\n", 3,
                "fogzone takes a box, a fade and fog keys: fogzone x0 y0 z0 x1 y1 z1 fade 20 fog.density 0.015 "
                "fog.color 114 94 230");
    ExpectExact("fogzone-key", "monolith 4\nbox 0 0 0 1 1 1\nfogzone 0 0 0 1 1 1 fade 5 fog.mode exp\n", 3,
                "fogzone: unknown key 'fog.mode' (fog.density, fog.color, fog.start, fog.end, fog.skyAffect, "
                "sun.color, sun.energy)");
    ExpectExact("fogzone-twice", "monolith 4\nbox 0 0 0 1 1 1\nfogzone 0 0 0 1 1 1 fade 5 fog.density 1 fog.density 2\n", 3,
                "fogzone: fog.density given twice");
    ExpectExact("fogzone-fade", "monolith 4\nbox 0 0 0 1 1 1\nfogzone 0 0 0 1 1 1 fade -1 fog.density 0.01\n", 3,
                "fogzone: fade must be 0 or more metres");
    ExpectExact("fogzone-density", "monolith 4\nbox 0 0 0 1 1 1\nfogzone 0 0 0 1 1 1 fade 5 fog.density -1\n", 3,
                "fog.density must be >= 0 and <= 1000000");
    ExpectExact("fogzone-sun-energy", "monolith 4\nbox 0 0 0 1 1 1\nfogzone 0 0 0 1 1 1 fade 5 sun.color 255 60 45 sun.energy -1\n", 3,
                "sun.energy must be >= 0 and <= 1000000");
    // barrier (docs/map-format.md 2.2): two corners and an optional rot, like a box line
    ExpectExact("barrier-few", "monolith 4\nbox 0 0 0 1 1 1\nbarrier 0 0 0 1 1\n", 3,
                "barrier takes two corners: barrier x0 y0 z0 x1 y1 z1 [rot y p r]");
    ExpectExact("barrier-many", "monolith 4\nbox 0 0 0 1 1 1\nbarrier 0 0 0 1 1 1 2\n", 3,
                "barrier takes two corners: barrier x0 y0 z0 x1 y1 z1 [rot y p r]");
    ExpectExact("barrier-rot", "monolith 4\nbox 0 0 0 1 1 1\nbarrier 0 0 0 1 1 1 rot 30 0\n", 3,
                "rot takes 3 numbers: rot yawDeg pitchDeg rollDeg");
    ExpectExact("barrier-number", "monolith 4\nbox 0 0 0 1 1 1\nbarrier 0 0 0 1 x 1\n", 3, "bad number 'x'");
    ExpectExact("barrier-string", "monolith 4\nbox 0 0 0 1 1 1\nbarrier \"a\" 0 0 1 1 1\n", 3, "unexpected string \"a\"");
    ExpectExact("barrier-overflow", "monolith 4\nbox 0 0 0 1 1 1\nrepeat 2 3e38 0 0 barrier 3e38 0 0 3.1e38 1 1\n", 3,
                "coordinate or size out of range");
    ExpectFile("barrier-only", "monolith 4\nbarrier 0 0 0 1 1 1\n", "map is empty (no boxes, models or shapes)");
    // shape (docs/map-format.md 2, Shapes): a known kind and a block's six numbers, an optional rot;
    // sx, sz > 0, sy > 0 (a plane: 0); a paint line names parts of the shape's kind
    static const char SHAPE_USAGE[] = "shape takes a kind and a block's six numbers: shape cube|sphere|cylinder|cone|capsule|plane "
                                      "cx y0 cz sx sy sz [rot y p r]";
    ExpectExact("shape-kind", "monolith 4\nbox 0 0 0 1 1 1\nshape cubes 0 0 0 1 1 1\n", 3,
                "unknown shape kind 'cubes' (cube, sphere, cylinder, cone, capsule or plane)");
    ExpectExact("shape-none", "monolith 4\nbox 0 0 0 1 1 1\nshape\n", 3, SHAPE_USAGE);
    ExpectExact("shape-few", "monolith 4\nbox 0 0 0 1 1 1\nshape cube 0 0 0 1 1\n", 3, SHAPE_USAGE);
    ExpectExact("shape-many", "monolith 4\nbox 0 0 0 1 1 1\nshape cube 0 0 0 1 1 1 2\n", 3, SHAPE_USAGE);
    ExpectExact("shape-rot", "monolith 4\nbox 0 0 0 1 1 1\nshape cone 0 0 0 1 1 1 rot 30 0\n", 3,
                "rot takes 3 numbers: rot yawDeg pitchDeg rollDeg");
    ExpectExact("shape-number", "monolith 4\nbox 0 0 0 1 1 1\nshape sphere 0 0 0 1 x 1\n", 3, "bad number 'x'");
    ExpectExact("shape-string", "monolith 4\nbox 0 0 0 1 1 1\nshape \"cube\" 0 0 0 1 1 1\n", 3, "unexpected string \"cube\"");
    ExpectExact("shape-width", "monolith 4\nbox 0 0 0 1 1 1\nshape sphere 0 0 0 0 1 1\n", 3,
                "a shape's sizes sx and sz must be > 0");
    ExpectExact("shape-depth", "monolith 4\nbox 0 0 0 1 1 1\nshape capsule 0 0 0 1 1 -1\n", 3,
                "a shape's sizes sx and sz must be > 0");
    ExpectExact("shape-height", "monolith 4\nbox 0 0 0 1 1 1\nshape cylinder 0 0 0 1 0 1\n", 3,
                "a shape's height sy must be > 0 (only a plane has none: 0)");
    ExpectExact("shape-plane-height", "monolith 4\nbox 0 0 0 1 1 1\nshape plane 0 0 0 2 1 2\n", 3,
                "a plane has no height: write 0");
    ExpectExact("shape-overflow", "monolith 4\nbox 0 0 0 1 1 1\nrepeat 2 3e38 0 0 shape cube 3e38 0 0 1 1 1\n", 3,
                "coordinate or size out of range");
    WritePart("textures/p.png", "an atlas (only its name is checked here)\n");
    ExpectExact("shape-paint-part", "monolith 4\nmaterial \"p\" paint \"textures/p.png\"\nuse \"p\"\nid 5 shape sphere 0 0 0 1 1 1\n"
                "paint \"p\" 5:0 top 0 0 4 4\n", 5, "paint: a sphere has no part top (its parts: surface)");
    ExpectExact("shape-paint-cone", "monolith 4\nmaterial \"p\" paint \"textures/p.png\"\nuse \"p\"\nid 5 shape cone 0 0 0 1 1 1\n"
                "paint \"p\" 5:0 side,+x 0 0 4 4\n", 5, "paint: a cone has no part +x (its parts: side bottom)");
    ExpectExact("shape-paint-twice", "monolith 4\nmaterial \"p\" paint \"textures/p.png\"\nuse \"p\"\nid 5 shape cylinder 0 0 0 1 1 1\n"
                "paint \"p\" 5:0 side 0 0 4 4\npaint \"p\" 5:0 top,side 8 0 4 4\n", 6,
                "paint: 5:0: a face of it is already in line 5's entry of p");
    ExpectExact("box-paint-part", "monolith 4\nmaterial \"p\" paint \"textures/p.png\"\nuse \"p\"\nid 5 box 0 0 0 1 1 1\n"
                "paint \"p\" 5:0 side 0 0 4 4\n", 5, "paint: side is not a face of a box (faces +x -x +y -y +z -z)");
    ExpectExact("shape-paint-slot", "monolith 4\nmaterial \"p\" paint \"textures/p.png\"\nuse \"p\"\nid 5 shape cube 0 0 0 1 1 1\n"
                "paint \"p\" 5:0 slot 0 0 0 4 4\n", 5, "paint: line 4 (id 5) makes no models (a box is painted by faces)");
    WritePart("parts/old.map", "monolith 2\nbox 0 0 0 1 1 1\n");
    WritePart("parts/none.map", "# no format line\nbox 0 0 0 1 1 1\n");
    snprintf(msg, sizeof(msg), "map format 2 is older than this monolith (4): run /migrate-map %s/import-old.map in "
             "Claude Code (docs/map-format.md \xC2\xA7" "1.3)", dir);
    ExpectIn("import-old", "monolith 4\nimport \"parts/old.map\"\n", "parts/old.map", 1, msg);
    snprintf(msg, sizeof(msg), "map format 1 is older than this monolith (4): run /migrate-map %s/import-format-none.map in "
             "Claude Code (docs/map-format.md \xC2\xA7" "1.3)", dir);
    ExpectIn("import-format-none", "monolith 4\nimport \"parts/none.map\"\n", "parts/none.map", 2, msg);
    WritePart("parts/bad.map", "monolith 4\n# a part\nbox 0 0 0 1 1 abc\n");
    ExpectIn("import-error-in-part", "monolith 4\nbox 0 0 0 1 1 1\nimport \"parts/bad.map\"\nbox 0 0 0 1 1 1\n",
             "parts/bad.map", 3, "bad number 'abc'");
    WritePart("parts/dup.map", "monolith 4\n\nid 5 box 0 0 0 1 1 1\n");
    ExpectIn("import-duplicate-id", "monolith 4\nid 5 box 0 0 0 1 1 1\nimport \"parts/dup.map\"\n", "parts/dup.map", 3,
             "duplicate id 5 (also at import-duplicate-id.map:2)");
    ExpectExact("duplicate-id", "monolith 4\nid 5 box 0 0 0 1 1 1\nid 5 box 0 0 0 1 1 1\n", 3, "duplicate id 5 (also on line 2)");
    // pivots, `movable` and group ids (docs/movable-objects.md 1): the forms and counts, a light, a group's
    // two pivots or two ids, an id shared by a group and a line (both ways) or by two groups, in another file
    ExpectExact("pivot-count", "monolith 4\nbox 0 0 0 1 1 1 pivot 1 2\n", 2, "pivot takes 3 numbers: pivot x y z");
    ExpectExact("pivot-count-many", "monolith 4\nbox 0 0 0 1 1 1 pivot 1 2 3 4\n", 2, "pivot takes 3 numbers: pivot x y z");
    ExpectExact("pivot-word", "monolith 4\nbox 0 0 0 1 1 1 pivot hinge\n", 2, "bad pivot 'hinge' (expected center face edge corner)");
    ExpectExact("pivot-axis-twice", "monolith 4\nbox 0 0 0 1 1 1 pivot edge -x +x\n", 2, "pivot edge names the x axis twice");
    ExpectExact("pivot-edge-one", "monolith 4\nbox 0 0 0 1 1 1 pivot edge -x\n", 2,
                "pivot edge takes two different axes: pivot edge -x -z");
    ExpectExact("pivot-corner-two", "monolith 4\nbox 0 0 0 1 1 1 pivot corner -x -y\n", 2,
                "pivot corner takes the three axes: pivot corner -x +y -z");
    ExpectExact("pivot-twice", "monolith 4\nbox 0 0 0 1 1 1 pivot center pivot face +y\n", 2, "only one pivot per line");
    ExpectExact("movable-twice", "monolith 4\nbox 0 0 0 1 1 1 movable movable\n", 2, "movable is written twice");
    ExpectExact("pivot-light", "monolith 4\nbox 0 0 0 1 1 1\nlight point 0 2 0 movable\n", 3,
                "a light turns with its group: it takes no pivot or movable");
    ExpectExact("group-movable", "monolith 4\nbox 0 0 0 1 1 1\ngroup \"a\" movable\n", 3,
                "movable is for object lines (every group can be turned as it is)");
    ExpectExact("group-two-pivots", "monolith 4\ngroup \"a\" pivot 0 0 0\nbox 0 0 0 1 1 1\ngroup \"a\" pivot edge -x -z\n", 4,
                "group \"a\" has two pivots: here and on line 2 (write it on one of its group lines)");
    ExpectExact("group-two-ids", "monolith 4\nid 40 group \"a\"\nbox 0 0 0 1 1 1\nid 41 group \"a\"\n", 4,
                "group \"a\" has two ids: 41 here and 40 on line 2 (write it on one of its group lines)");
    ExpectExact("group-id-line", "monolith 4\nid 40 box 0 0 0 1 1 1\nid 40 group \"a\"\n", 3, "duplicate id 40 (also on line 2)");
    ExpectExact("line-id-group", "monolith 4\nid 40 group \"a\"\nid 40 box 0 0 0 1 1 1\n", 3,
                "duplicate id 40 (also on line 2, group \"a\")");
    ExpectExact("group-id-groups", "monolith 4\nid 40 group \"a\"\nbox 0 0 0 1 1 1\nid 40 group \"b\"\n", 4,
                "duplicate id 40 (also on line 2, group \"a\")");
    WritePart("parts/door.map", "monolith 4\nid 40 group \"door\"\nbox 0 0 0 1 1 1\n");
    ExpectIn("import-group-id", "monolith 4\nimport \"parts/door.map\"\nid 40 box 0 0 0 1 1 1\n", "import-group-id.map", 3,
             "duplicate id 40 (also on line parts/door.map:2, group \"door\")");
    WritePart("parts/empty.map", "monolith 4\n# nothing\n");
    ExpectFile("import-empty", "monolith 4\nimport \"parts/empty.map\"\n", "map is empty (no boxes, models or shapes)");

    // `note` lines (editor-only text): the text, the position, the optional keys, the id's number space
    const char *noteSyntax = "note \"text\" x y z [size px] [color R G B]";
    char want[256];
    snprintf(want, sizeof(want), "note takes its text in double quotes: %s", noteSyntax);
    ExpectExact("note-no-text", "monolith 4\nbox 0 0 0 1 1 1\nnote 1 2 3\n", 3, want);
    ExpectExact("note-bare", "monolith 4\nbox 0 0 0 1 1 1\nnote\n", 3, want);
    ExpectExact("note-empty", "monolith 4\nbox 0 0 0 1 1 1\nnote \"\" 1 2 3\n", 3, "empty note text");
    snprintf(want, sizeof(want), "note takes a position after its text: %s", noteSyntax);
    ExpectExact("note-no-position", "monolith 4\nbox 0 0 0 1 1 1\nnote \"a\" 1 2\n", 3, want);
    ExpectExact("note-bad-number", "monolith 4\nbox 0 0 0 1 1 1\nnote \"a\" 1 two 3\n", 3, "bad number 'two'");
    snprintf(want, sizeof(want), "unexpected '4' after the note's position: %s", noteSyntax);
    ExpectExact("note-too-many", "monolith 4\nbox 0 0 0 1 1 1\nnote \"a\" 1 2 3 4\n", 3, want);
    ExpectExact("note-two-texts", "monolith 4\nbox 0 0 0 1 1 1\nnote \"a\" 1 2 3 \"b\"\n", 3,
                "unexpected string \"b\" (a note has one text)");
    ExpectExact("note-size-range", "monolith 4\nbox 0 0 0 1 1 1\nnote \"a\" 1 2 3 size 200\n", 3,
                "integer out of range: 200 (allowed 8..96)");
    ExpectExact("note-color-short", "monolith 4\nbox 0 0 0 1 1 1\nnote \"a\" 1 2 3 color 1 2\n", 3,
                "color takes 3 numbers: color R G B (0..255)");
    snprintf(want, sizeof(want), "a note takes no repeat (one line is one note): %s", noteSyntax);
    ExpectExact("note-repeat", "monolith 4\nbox 0 0 0 1 1 1\nrepeat 2 1 0 0 note \"a\" 1 2 3\n", 3, want);
    ExpectExact("note-id-line", "monolith 4\nid 40 box 0 0 0 1 1 1\nid 40 note \"a\" 1 2 3\n", 3, "duplicate id 40 (also on line 2)");
    ExpectExact("line-id-note", "monolith 4\nid 40 note \"a\" 1 2 3\nid 40 box 0 0 0 1 1 1\n", 3,
                "duplicate id 40 (also on line 2, a note)");
    ExpectExact("group-id-note", "monolith 4\nid 40 note \"a\" 1 2 3\nid 40 group \"g\"\nbox 0 0 0 1 1 1\n", 3,
                "duplicate id 40 (also on line 2, a note)");
    ExpectExact("note-id-note", "monolith 4\nbox 0 0 0 1 1 1\nid 40 note \"a\" 1 2 3\nid 40 note \"b\" 1 2 3\n", 4,
                "duplicate id 40 (also on line 3, a note)");
    ExpectFile("notes-only", "monolith 4\nnote \"a\" 1 2 3\n", "map is empty (no boxes, models or shapes)");
    WritePart("parts/note.map", "monolith 4\nid 40 note \"in a part\" 0 1 0\n");
    ExpectIn("import-note-id", "monolith 4\nimport \"parts/note.map\"\nid 40 box 0 0 0 1 1 1\n", "import-note-id.map", 3,
             "duplicate id 40 (also on line parts/note.map:2, a note)");

    // Variations (docs/variations.md 1.7): every message once. V: three variations (thaw inside winter)
    // and two materials on lines 1-6, the case's line is line 7
#define V "monolith 4\nvariation 1 \"w\"\nvariation 2 \"t\" parent \"w\"\nvariation 3 \"n\"\nmaterial \"a\"\nmaterial \"b\"\n"
#define B "box 0 0 0 1 1 1"
    ExpectExact("var-unknown", V "only \"x\" " B "\n", 7,
                "unknown variation \"x\" (declare it with a variation line before the lines that name it)");
    ExpectExact("var-after-use", "monolith 4\nonly \"q\" " B "\nvariation 1 \"q\"\n", 2,
                "unknown variation \"q\" (declare it with a variation line before the lines that name it)");
    ExpectExact("var-twice-number", V "variation 1 \"z\"\n", 7, "variation 1 is declared twice (also on line 2)");
    ExpectExact("var-twice-name", V "variation 4 \"w\"\n", 7, "the name \"w\" is variation 1's already (names are unique)");
    ExpectExact("var-gap", "monolith 4\nvariation 2 \"w\"\n" B "\n", 2,
                "variation 1 is missing (variations are numbered 1, 2, 3 ... without gaps)");
    ExpectExact("var-usage", V "variation 4\n", 7, "variation takes a number and a name: variation 1 \"winter\" [parent \"<name>\"]");
    WritePart("parts/var.map", "monolith 4\nvariation 1 \"w\"\n");
    ExpectIn("var-import", "monolith 4\nimport \"parts/var.map\"\n" B "\n", "parts/var.map", 2,
             "variation lines belong in the main map file (var-import.map)");
    ExpectExact("var-parent-unknown", V "variation 4 \"x\" parent \"zz\"\n", 7,
                "unknown parent \"zz\" (a parent is declared before its child)");
    ExpectExact("var-parent-after", "monolith 4\nvariation 2 \"x\"\nvariation 1 \"y\" parent \"x\"\n" B "\n", 3,
                "parent \"x\" is variation 2: a parent is declared before its child, with a lower number");
    ExpectExact("var-parent-zero", V "variation 4 \"x\" parent \"base\"\n", 7,
                "no parent means variation 0: leave out parent \"base\"");
    ExpectExact("var-zero-parent", V "variation 0 \"s\" parent \"w\"\n", 7, "variation 0 is the map as written: it takes no parent");
    ExpectExact("var-list-descendant", V "only \"w\" \"t\" " B "\n", 7,
                "only names \"w\" and \"t\", one inside the other (a list takes in a variation's descendants already)");
    ExpectExact("var-list-twice", V "except \"n\" \"n\" " B "\n", 7, "except names \"n\" twice");
    ExpectExact("var-only-except", V "only \"w\" except \"n\" " B "\n", 7,
                "a line takes one only or except (only and except on one line)");
    ExpectExact("var-only-group", V "only \"w\" group \"g\"\n", 7,
                "only and except are for object lines and fogzone lines (box, block, stairs, waffle, barrier, shape, model, "
                "light, fogbank, probe, fogzone)");
    ExpectExact("var-variant-use", V "use \"a\" variant \"w\"\n", 7,
                "variant is for object lines (box, block, stairs, waffle, barrier, shape, model, light, fogbank, probe)");
    ExpectExact("var-variant-base", V B " variant \"base\" rot 1 0 0\n", 7,
                "variant names a variation, not \"base\": variation 0 is the line as written");
    ExpectExact("var-variant-twice", V B " variant \"w\" rot 1 0 0 variant \"n\" \"w\" rot 2 0 0\n", 7,
                "two variants of \"w\" on one line");
    ExpectExact("var-variant-key", V B " variant \"w\" scale 2\n", 7,
                "variant: 'scale' is not a key a box line can vary (rot material pivot)");
    ExpectExact("var-variant-id", V B " variant \"w\" id 3\n", 7,
                "variant: id can't vary (an object's id, repeat, group and movable are the same in every variation)");
    ExpectExact("var-variant-movable", V B " movable variant \"w\" movable\n", 7,
                "variant: movable can't vary (an object's id, repeat, group and movable are the same in every variation)");
    ExpectExact("var-variant-keyword", V B " variant \"w\" model \"m.glb\"\n", 7,
                "variant: a box line can't become a model (write two lines with only / except)");
    ExpectExact("var-variant-count", V B " variant \"w\" 1 2 3\n", 7,
                "variant \"w\": a box line has 6 numbers, the variant gives 3 (give all of them, or none)");
    ExpectExact("var-variant-stairs", V "stairs 0 0 0 2 4 0.3 0.5 variant \"w\" 0 0 0 2 5 0.3 0.5\n", 7,
                "variant \"w\" makes 5 boxes, the line 4 (a variant keeps the line's objects: a stairs its steps, a waffle "
                "its fins and ledges)");
    ExpectExact("var-variant-absent", V "only \"n\" " B " variant \"w\" rot 1 0 0\n", 7,
                "variant \"w\": the line is not there in it (its only / except leaves it out)");
    ExpectExact("var-variant-no-names", V B " variant rot 1 0 0\n", 7,
                "variant takes the names of variations in double quotes: variant \"winter\" <numbers or keys>");
    ExpectExact("var-in-base", V "in \"base\" env fog.density 0.01\n", 7,
                "in names a variation, not \"base\": variation 0 is the map's own lines");
    ExpectExact("var-in-unknown", V "in \"w\" fog\n", 7, "in: unknown change 'fog' (env, material, swap or group)");
    ExpectExact("var-env-shadow-size", V "in \"w\" env shadow.size 2048\n", 7,
                "shadow.size can't vary: it is read once, before the renderer starts");
    ExpectExact("var-env-shadow-cascades", V "in \"w\" env shadow.cascades 2\n", 7,
                "shadow.cascades can't vary: it is read once, before the renderer starts");
    ExpectExact("var-env-range", V "in \"w\" env sun.range -1\n", 7, "sun.range must be > 0");
    ExpectExact("var-env-twice", V "in \"w\" env fog.density 0.01\nin \"w\" env fog.density 0.02\n", 8,
                "in \"w\" env fog.density is given twice (also on line 7)");
    WritePart("parts/varenv.map", "monolith 4\nin \"w\" env fog.density 0.01\n");
    ExpectIn("var-env-import", V "import \"parts/varenv.map\"\n" B "\n", "parts/varenv.map", 2,
             "in ... env lines belong in the main map file (var-env-import.map)");
    ExpectExact("var-swap-unknown", V "in \"w\" swap \"a\" \"zz\"\n", 7,
                "swap: unknown material \"zz\" (define it with 'material' before the line)");
    ExpectExact("var-swap-twice", V "in \"w\" swap \"a\" \"b\"\nin \"w\" swap \"a\" \"default\"\n", 8,
                "\"a\" is swapped twice in \"w\" (also on line 7)");
    ExpectExact("var-swap-self", V "in \"w\" swap \"a\" \"a\"\n", 7, "swap \"a\" to itself");
    ExpectExact("var-material-paint", V "in \"w\" material \"a\" paint \"x.png\"\n", 7,
                "paint atlases don't vary: in ... material takes every material key but paint, paint_filter, paint_grid "
                "and paint_runtime (got paint)");
    ExpectExact("var-material-paint-runtime", V "in \"w\" material \"a\" paint_runtime off\n", 7,
                "paint atlases don't vary: in ... material takes every material key but paint, paint_filter, paint_grid "
                "and paint_runtime (got paint_runtime)");
    ExpectExact("var-material-key", V "in \"w\" material \"a\" glow 1\n", 7, "unknown material key 'glow'");
    ExpectExact("var-group-none", V B "\nin \"w\" group \"g\" shadow on\n", 8, "in \"w\" group \"g\": no group has that name");
    ExpectExact("var-group-shadow", V "group \"g\"\n" B "\nin \"w\" group \"g\" shadow on\n", 9,
                "in \"w\" group \"g\" shadow: the group has no model or light line (boxes and shapes cast shadows by their "
                "material: swap it, or change it with in ... material)");
    ExpectExact("var-group-material", V "group \"g\"\nlight point 0 1 0\ngroup \"h\"\n" B "\nin \"w\" group \"g\" material \"a\"\n", 11,
                "in \"w\" group \"g\" material: the group has no box, shape or model line");
    ExpectExact("var-group-twice", V "group \"g\"\nlight point 0 1 0\n" B "\nin \"w\" group \"g\" shadow on\nin \"w\" group \"g\" shadow off\n", 11,
                "in \"w\" group \"g\" shadow is given twice (also on line 10)");
    ExpectExact("var-box-material", V B " material \"zz\"\n", 7, "unknown material \"zz\" (define it with 'material' before the line)");
    // a material a swap or a group key gives a line is defined before the line (the flattened map names it there)
    ExpectExact("var-swap-order", V B " material \"a\"\nmaterial \"c\"\nin \"w\" swap \"a\" \"c\"\n", 7,
                "material \"c\" (in \"w\", by the swap on line 9) is defined after this line (on line 8): define it before the "
                "first line it reaches");
    ExpectExact("var-group-material-order", V "group \"g\"\n" B " material \"a\"\nmaterial \"c\"\nin \"t\" group \"g\" material \"c\"\n", 8,
                "material \"c\" (in \"t\", by the group material key on line 10) is defined after this line (on line 9): define it "
                "before the first line it reaches");
#undef V
#undef B

    MainCapCases();
    LiveEditCases();

    // A bad token of 300 'é' (600 bytes) and 400 'x': longer than the parser's old message buffers
    char token[1200] = "", text[1400];
    for (int i = 0; i < 300; i++) strcat(token, "\xC3\xA9");
    for (int i = 0; i < 400; i++) strcat(token, "x");
    snprintf(text, sizeof(text), "monolith 4\nbox 0 0 0 1 1 %s\n", token);
    ExpectLong("long-number", text, 2, token, "x'");
    snprintf(text, sizeof(text), "monolith 4\n\nenv fog.mode %s\n", token);
    ExpectLong("long-keyword", text, 3, token, "' (expected disabled linear exp2 exp)");

    // No length limit at all: a token of 100 000 bytes
    size_t hugeLen = 100000;
    char *huge = malloc(hugeLen + 1), *hugeText = malloc(hugeLen + 64);
    if (!huge || !hugeText) exit(1);
    memset(huge, 'y', hugeLen);
    huge[hugeLen] = '\0';
    snprintf(hugeText, hugeLen + 64, "monolith 4\nbox 0 0 0 1 1 %s\n", huge);
    ExpectLong("huge-number", hugeText, 2, huge, "y'");
    free(hugeText);
    free(huge);

    // A success after the failures clears the last error
    ExpectCleared("loads", "monolith 4\nbox 0 0 0 1 1 1\nspawn 0 0 3 0\n");

    printf("%s: %d loads, %d failures\n", fails ? "FAILED" : "PASSED", loads, fails);
    MS_ClearError();
    return fails ? 1 : 0;
}
