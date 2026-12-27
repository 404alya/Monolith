// Corruption test of the compiled-map reader (runtime/monolith_scene.c, region "Compiled maps";
// the layout is docs/compiled-map.md): truncated files, flipped bytes, random damage, huge counts,
// bad offsets, bad indices, floats, strings and paths. Every damaged file must be refused with a
// "file: message" error or load as a valid scene; nothing may crash. Built like a game (the
// runtime without MONOLITH_EDITOR) with ASan + UBSan, which also report leaks:
//   ./build.sh test compiled           (builds it, compiles tests/models and tests/rotated, runs it on both)
//   compiled_test <package folder>       (a copy of a package with its <name>.mapb in it)
// A package with turned boxes (box turns, section 17) gets the box-turn cases; one without them
// the cases that need tests/models' uniforms, lights and model paths; one with two or more barriers
// (section 21, tests/barrier) the barrier cases; one with two or more shapes (section 22, tests/shapes)
// the shape cases, their paint entries among them. tests/variations (sections 25-39) gets the
// truncations, flips and random damage over its variations' records; tests/skylight (sections 40, 41) its
// stored volume's record.
#include "monolith_scene.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int fails, loads, accepted;
static char dir[1024], fuzzPath[1100];

// The header and section table fields this test changes (docs/compiled-map.md, section 2)
enum { H_VERSION = 8, H_SIZE = 12, H_ORDER = 16, H_FORMAT = 20, H_COUNT = 24, H_TABLE = 28, H_FILESIZE = 32 };
enum { S_STRINGS = 1, S_BOXES = 2, S_MATERIALS = 4, S_LIGHTS = 7, S_MODEL_FILES = 9, S_STATEMENTS = 13, S_ENV = 14,
       S_BOX_TURNS = 17, S_PAINT = 18, S_SOURCES = 19, S_FOG_ZONES = 20, S_BARRIERS = 21, S_SHAPES = 22,
       S_VARIATIONS = 25, S_VAR_LISTS = 26, S_VAR_ENV = 27, S_VAR_MATERIALS = 28, S_VAR_SWAPS = 29, S_VAR_GROUP_KEYS = 30,
       S_VAR_PRESENCE = 31, S_VAR_STMTS = 32, S_SKY = 40, S_SKY_BYTES = 41, S_FOG_BANKS = 42, S_PROBES = 44, S_SECTIONS = 45 };
// A material record and its line files, face layout, filter and padding bytes, its paint atlas path,
// paint filter and padding, noPrepass, drawDistance, paintGrid, the paint key's line and file, noShadow,
// paintRuntime and its padding
enum { MAT_SIZE = 220, MAT_FILE = 48, MAT_SHADER_FILE = 52, MAT_MAP_FILE = 56, MAT_UV_SCALE = 104, MAT_CULL = 124,
       MAT_UNIFORM_FIRST = 156, MAT_UNIFORM_COUNT = 160, MAT_UV_FACES = 172, MAT_FILTER = 178, MAT_PAD = 179, MAT_PAINT = 180,
       MAT_PAINT_FILTER = 184, MAT_PAD2 = 185, MAT_NO_PREPASS = 188, MAT_DRAW_DISTANCE = 192, MAT_PAINT_GRID = 196,
       MAT_NO_COLLIDE = 200, MAT_PAINT_LINE = 204, MAT_PAINT_FILE = 208,
       MAT_NO_SHADOW = 212, MAT_PAINT_RUNTIME = 216, MAT_PAD3 = 217 };
// A box record (corners, then its source reference: line, file, statement, group, material, copy, part)
// and a light record (its direction, clip switch and box, shadow biases, then the same reference)
enum { BOX_SIZE = 52, BOX_FILE = 28, BOX_STATEMENT = 32, BOX_GROUP = 36, BOX_MATERIAL = 40,
       LIGHT_SIZE = 128, LIGHT_DIRECTION = 16, LIGHT_CLIP = 64, LIGHT_CLIP_MIN = 68, LIGHT_CLIP_MAX = 80,
       LIGHT_DEPTH_BIAS = 92, LIGHT_SLOPE_BIAS = 96, LIGHT_FILE = 104 };
// A barrier record: corners as written, rotation, then the source reference (line, file, statement,
// group, material, copy, part)
enum { BAR_SIZE = 64, BAR_MIN = 0, BAR_MAX = 12, BAR_ROT = 24, BAR_FILE = 40, BAR_STATEMENT = 44, BAR_GROUP = 48,
       BAR_MATERIAL = 52 };
// A shape record: kind, the box as written, rotation, then the source reference (line, file, statement,
// group, material, copy, part); a paint record: material, kind, object, faces or slot, rectangle, filter,
// line, file
enum { SHAPE_SIZE = 68, SHAPE_KIND = 0, SHAPE_MIN = 4, SHAPE_MAX = 16, SHAPE_ROT = 28, SHAPE_FILE = 44, SHAPE_STATEMENT = 48,
       SHAPE_GROUP = 52, SHAPE_MATERIAL = 56 };
// A fog bank record: position, size, rotation, colour, density, softness, noise and its size, drift, then the
// source reference (line, file, statement, group, material, copy, part)
enum { BANK_SIZE = 96, BANK_POSITION = 0, BANK_EXTENT = 12, BANK_ROT = 24, BANK_DENSITY = 40, BANK_SOFT = 44, BANK_NOISE = 48,
       BANK_NOISE_SIZE = 52, BANK_DRIFT = 56, BANK_FILE = 72, BANK_STATEMENT = 76, BANK_GROUP = 80 };
// A probe record: position, size, rotation, eye, fade, then the source reference
enum { PROBE_SIZE = 80, PROBE_POSITION = 0, PROBE_EXTENT = 12, PROBE_ROT = 24, PROBE_EYE = 36, PROBE_FADE = 48, PROBE_FILE = 56,
       PROBE_STATEMENT = 60, PROBE_GROUP = 64 };
enum { PAINT_SIZE = 44, PAINT_KIND = 4, PAINT_OBJECT = 8, PAINT_FACES = 12 };
// A source record: path, the import line's file and line, padding, size, hash
enum { SRC_PATH = 0, SRC_IMPORT_FILE = 4, SRC_IMPORT_LINE = 8, SRC_PAD = 12, SRC_SIZE = 16, SRC_HASH = 24 };

static uint32_t Rd32(const unsigned char *b, uint32_t at) { uint32_t v; memcpy(&v, b + at, 4); return v; }
static void Wr32(unsigned char *b, uint32_t at, uint32_t v) { memcpy(b + at, &v, 4); }

// The table entry of section `id`: its offset in the file (the entry's own position in *entry)
static uint32_t Section(const unsigned char *b, int id, uint32_t *entry)
{
    uint32_t table = Rd32(b, H_TABLE);
    for (int i = 0; i < S_SECTIONS; i++)
        if (Rd32(b, table + 16 * i) == (uint32_t)id) {
            if (entry) *entry = table + 16 * i;
            return Rd32(b, table + 16 * i + 4);
        }
    return 0;
}

// How many records section `id` has
static uint32_t SectionCount(const unsigned char *b, int id)
{
    uint32_t entry = 0;
    Section(b, id, &entry);
    return entry ? Rd32(b, entry + 8) : 0;
}

// Writes the bytes as fuzz.mapb and loads it without the GPU: true if it loaded. A refused file
// leaves its reason in MS_LastError(); a loaded one leaves it "" (a success clears it).
static bool Load(const unsigned char *b, size_t size)
{
    FILE *f = fopen(fuzzPath, "wb");
    if (!f || fwrite(b, 1, size, f) != size) { printf("FAIL cannot write %s\n", fuzzPath); exit(1); }
    fclose(f);
    loads++;
    MS_Scene *s = MS_Load(fuzzPath, &(MS_LoadOptions){ .noGpu = true });
    if (!MS_LastError()) { printf("FAIL MS_LastError() is NULL\n"); fails++; return s != NULL; }
    if (!s && !MS_LastError()[0]) { printf("FAIL a refused file gave no message\n"); fails++; }
    if (s && MS_LastError()[0]) { printf("FAIL a loaded file left a message: %s\n", MS_LastError()); fails++; }
    if (s) {
        // A scene that loaded must be usable: touch what a game reads
        volatile float sum = 0.0f;
        for (int i = 0; i < s->boxCount; i++) sum += s->boxes[i].min.x;
        for (int i = 0; i < s->entityCount; i++) sum += (float)MS_FindEntity(s, s->entityIds[i]);
        (void)sum;
        accepted++;
        MS_Unload(s);
    }
    return s != NULL;
}

// A damaged copy that must be refused
static void ExpectRefused(const char *what, const unsigned char *b, size_t size)
{
    if (Load(b, size)) { printf("FAIL %s: loaded\n", what); fails++; }
    else printf("ok   %s: %s\n", what, MS_LastError());
}

// A damaged copy that must be refused with a message containing `want`
static void ExpectMessage(const char *what, const unsigned char *b, size_t size, const char *want)
{
    if (Load(b, size)) { printf("FAIL %s: loaded\n", what); fails++; }
    else if (!strstr(MS_LastError(), want)) {
        printf("FAIL %s: the message lacks \"%s\": %s\n", what, want, MS_LastError());
        fails++;
    } else printf("ok   %s: %s\n", what, MS_LastError());
}

static unsigned char *Copy(const unsigned char *b, size_t size)
{
    unsigned char *c = malloc(size);
    if (!c) exit(1);
    memcpy(c, b, size);
    return c;
}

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

// Messages longer than any fixed buffer (./build.sh test compiled makes the package "longname": a
// material whose texture lies three folders of 120 'é' deep). With the texture renamed away the load
// fails with "<file>: file not found: \"<~740 bytes>\" (…)", built in the runtime's last error: whole
// (no length limit, never cut, valid UTF-8), the same on a second failing load (nothing stale or
// appended), and cleared by the successful load once the texture is back.
static void MessageCases(const char *mapb)
{
    char tex[1400], away[1400];
    const char *E = "\xC3\xA9";     // é
    int n = snprintf(tex, sizeof(tex), "%s/textures/", dir);
    for (int f = 0; f < 3; f++) {
        for (int i = 0; i < 120; i++) n += snprintf(tex + n, sizeof(tex) - n, "%s", E);
        n += snprintf(tex + n, sizeof(tex) - n, "/");
    }
    snprintf(tex + n, sizeof(tex) - n, "tile.png");
    snprintf(away, sizeof(away), "%s.away", tex);
    if (rename(tex, away) != 0) { printf("FAIL cannot rename %s\n", tex); fails++; return; }

    // The whole message, longer than the 512 bytes callers used to give
    MS_Scene *s = MS_Load(mapb, &(MS_LoadOptions){ .noGpu = true });
    loads++;
    const char *full = MS_LastError();
    const char *tail = "(paths are relative to the package folder)";
    size_t len = strlen(full), tailLen = strlen(tail);
    if (s) { printf("FAIL loaded without its texture\n"); fails++; MS_Unload(s); }
    else if (strncmp(full, mapb, strlen(mapb)) != 0 || !strstr(full, tex + strlen(dir) + 1) || len <= 512 ||
             len < tailLen || strcmp(full + len - tailLen, tail) != 0 || !WholeUtf8(full)) {
        printf("FAIL the long message isn't whole: %s\n", full); fails++;
    } else printf("ok   long message whole (%zu bytes): %s\n", len, full);
    char *first = MS_StrDup(full);      // (full is valid only until the next MS_* call)
    if (!first) exit(1);

    // The same failing load again: the same message (a new one, nothing appended to the old)
    s = MS_Load(mapb, &(MS_LoadOptions){ .noGpu = true });
    loads++;
    if (s) { printf("FAIL loaded without its texture\n"); fails++; MS_Unload(s); }
    else if (strcmp(MS_LastError(), first) != 0) { printf("FAIL the second message differs: %s\n", MS_LastError()); fails++; }
    else printf("ok   the same message on a second failing load\n");
    free(first);

    // The texture back: the load succeeds and the last error is ""
    if (rename(away, tex) != 0) { printf("FAIL cannot rename %s back\n", away); fails++; return; }
    s = MS_Load(mapb, &(MS_LoadOptions){ .noGpu = true });
    loads++;
    if (!s) { printf("FAIL the package doesn't load with its texture: %s\n", MS_LastError()); fails++; }
    else if (MS_LastError()[0]) { printf("FAIL a success left the last error: %s\n", MS_LastError()); fails++; }
    else printf("ok   a successful load after the failure: MS_LastError() is \"\"\n");
    if (s) MS_Unload(s);
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: compiled_test <package folder with <name>.mapb>\n"); return 2; }
    SetTraceLogLevel(LOG_ERROR);
    snprintf(dir, sizeof(dir), "%s", argv[1]);
    snprintf(fuzzPath, sizeof(fuzzPath), "%s/fuzz.mapb", dir);
    char path[1200];
    const char *base = strrchr(dir, '/') ? strrchr(dir, '/') + 1 : dir;
    snprintf(path, sizeof(path), "%s/%s.mapb", dir, base);
    if (strcmp(base, "longname") == 0) {
        MessageCases(path);
        printf("%s: %d loads, %d failures\n", fails ? "FAILED" : "PASSED", loads, fails);
        MS_ClearError();
        return fails ? 1 : 0;
    }
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL cannot open %s\n", path); return 1; }
    fseek(f, 0, SEEK_END);
    size_t size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *orig = malloc(size);
    if (!orig || fread(orig, 1, size, f) != size) return 1;
    fclose(f);

    // The undamaged file loads
    if (!Load(orig, size)) { printf("FAIL the undamaged file: %s\n", MS_LastError()); return 1; }
    printf("ok   undamaged file (%zu bytes) loads\n", size);

    // Every truncation is refused
    int truncOk = 0;
    for (size_t n = 0; n < size; n++) {
        if (Load(orig, n)) { printf("FAIL truncated to %zu bytes: loaded\n", n); fails++; }
        else truncOk++;
    }
    printf("ok   %d truncations refused\n", truncOk);

    // Every byte flipped, one at a time: refused or a valid scene, never a crash
    int before = accepted;
    for (size_t i = 0; i < size; i++) {
        unsigned char *c = Copy(orig, size);
        c[i] ^= 0xFF;
        Load(c, size);
        free(c);
    }
    printf("ok   %zu single-byte flips (%d loaded as valid scenes)\n", size, accepted - before);

    // Random damage: 1..8 bytes set to random values (fixed seed)
    uint32_t seed = 12345;
    before = accepted;
    for (int k = 0; k < 2000; k++) {
        unsigned char *c = Copy(orig, size);
        seed = seed * 1664525u + 1013904223u;
        int n = 1 + (int)(seed >> 29);
        for (int j = 0; j < n; j++) {
            seed = seed * 1664525u + 1013904223u;
            size_t at = (seed >> 8) % size;
            seed = seed * 1664525u + 1013904223u;
            c[at] = (unsigned char)(seed >> 24);
        }
        Load(c, size);
        free(c);
    }
    printf("ok   2000 random damages (%d loaded as valid scenes)\n", accepted - before);


    // Targeted damage that must be refused
    unsigned char *c;
    #define CASE(what, change) do { c = Copy(orig, size); change; ExpectRefused(what, c, size); free(c); } while (0)
    CASE("magic", c[1] = 'X');
    // A version this runtime doesn't read, older or newer: the message names the file's version and
    // the one version read (the reader holds no layout asserts: the version and the record sizes are
    // the guard)
    uint32_t version = Rd32(orig, H_VERSION);
    char want[160];
    snprintf(want, sizeof(want), "compiled map version %u; this runtime reads compiled map version %u: compile the map again",
             version + 1, version);
    c = Copy(orig, size); Wr32(c, H_VERSION, version + 1); ExpectMessage("version + 1", c, size, want); free(c);
    snprintf(want, sizeof(want), "compiled map version %u; this runtime reads compiled map version %u: compile the map again",
             version - 1, version);
    c = Copy(orig, size); Wr32(c, H_VERSION, version - 1); ExpectMessage("version - 1", c, size, want); free(c);
    // The map format it was compiled from: exactly the runtime's (MS_FORMAT_VERSION, 4)
    snprintf(want, sizeof(want), "compiled map of map format 3; this runtime reads map format %d: compile the map again",
             MS_FORMAT_VERSION);
    c = Copy(orig, size); Wr32(c, H_FORMAT, 3); ExpectMessage("map format 3", c, size, want); free(c);
    snprintf(want, sizeof(want), "compiled map of map format 5 is newer than this runtime (%d): update monolith", MS_FORMAT_VERSION);
    c = Copy(orig, size); Wr32(c, H_FORMAT, 5); ExpectMessage("map format 5", c, size, want); free(c);
    CASE("header size", Wr32(c, H_SIZE, 60));
    CASE("big-endian byte order", Wr32(c, H_ORDER, 0x04030201u));
    CASE("map format 99", Wr32(c, H_FORMAT, 99));
    CASE("file size + 1", Wr32(c, H_FILESIZE, Rd32(c, H_FILESIZE) + 1));
    CASE("section count 15", Wr32(c, H_COUNT, 15));
    CASE("section table past the end", Wr32(c, H_TABLE, (uint32_t)size));
    for (int id = 1; id <= S_SECTIONS; id++) {
        uint32_t e;
        Section(orig, id, &e);
        char what[96];
        snprintf(what, sizeof(what), "section %d: count 0xFFFFFFFF", id);
        CASE(what, Wr32(c, e + 8, 0xFFFFFFFFu));
        snprintf(what, sizeof(what), "section %d: count past the end", id);
        CASE(what, Wr32(c, e + 8, (uint32_t)size));
        snprintf(what, sizeof(what), "section %d: offset past the end", id);
        CASE(what, Wr32(c, e + 4, (uint32_t)size + 8));
        snprintf(what, sizeof(what), "section %d: offset 0xFFFFFFF0", id);
        CASE(what, Wr32(c, e + 4, 0xFFFFFFF0u));
        snprintf(what, sizeof(what), "section %d: offset misaligned", id);
        CASE(what, Wr32(c, e + 4, Rd32(c, e + 4) + 2));
        snprintf(what, sizeof(what), "section %d: record size + 4", id);
        CASE(what, Wr32(c, e + 12, Rd32(c, e + 12) + 4));
        snprintf(what, sizeof(what), "section %d: unknown id", id);
        CASE(what, Wr32(c, e, 99));
    }
    uint32_t e0, e1;
    Section(orig, 1, &e0);
    Section(orig, 2, &e1);
    CASE("section id twice", Wr32(c, e1, Rd32(c, e0)));

    // A map with a stored sky-visibility volume (tests/skylight): its record { u32 dim[3], outBytes, edgeBytes,
    // pad; u64 key, hash; } and the packed bytes, then done. (Damage inside the packed bytes is found when the
    // volume is unpacked for the GPU, by their hash: such a file loads and bakes the volume again.)
    uint32_t skyE, sky = Section(orig, S_SKY, &skyE), skyBytesE;
    Section(orig, S_SKY_BYTES, &skyBytesE);
    if (Rd32(orig, skyE + 8) > 0) {
        CASE("sky light: width 0", Wr32(c, sky, 0));
        CASE("sky light: height 0xFFFFFFFF", Wr32(c, sky + 4, 0xFFFFFFFFu));
        CASE("sky light: more voxels than the cap", { for (int k = 0; k < 3; k++) Wr32(c, sky + 4 * k, 16384); });
        CASE("sky light: longer than the limit", Wr32(c, sky, 16385));
        CASE("sky light: value bytes past the section", Wr32(c, sky + 12, 0xFFFFFFFFu));
        CASE("sky light: edge bytes one too few", Wr32(c, sky + 16, Rd32(c, sky + 16) - 1));
        CASE("sky light: key 0", { Wr32(c, sky + 24, 0); Wr32(c, sky + 28, 0); });
        CASE("sky light: two records", Wr32(c, skyE + 8, 2));
        CASE("sky light: bytes without a record", Wr32(c, skyE + 8, 0));
        CASE("sky light: record without bytes", Wr32(c, skyBytesE + 8, 0));
        printf("%s: %d loads, %d valid scenes, %d failures\n", fails ? "FAILED" : "PASSED", loads, accepted, fails);
        free(orig);
        remove(fuzzPath);
        MS_ClearError();
        return fails ? 1 : 0;
    }

    // A map with variations (tests/variations): the parser's guarantees on the variations' sections,
    // then done (the package-specific cases below are other packages')
    uint32_t varE, vars = Section(orig, S_VARIATIONS, &varE), varCount = Rd32(orig, varE + 8);
    if (varCount > 0) {
        #define VCASE(what, change) do { c = Copy(orig, size); change; ExpectRefused(what, c, size); free(c); } while (0)
        uint32_t lists = Section(orig, S_VAR_LISTS, NULL), pres = Section(orig, S_VAR_PRESENCE, NULL);
        uint32_t stmts = Section(orig, S_VAR_STMTS, NULL), env = Section(orig, S_VAR_ENV, NULL);
        uint32_t mats = Section(orig, S_VAR_MATERIALS, NULL), swaps = Section(orig, S_VAR_SWAPS, NULL);
        uint32_t keys = Section(orig, S_VAR_GROUP_KEYS, NULL);
        VCASE("variation 0 with a parent", Wr32(c, vars + 4, 0));
        VCASE("variation 1 its own parent", Wr32(c, vars + 16 + 4, 1));
        VCASE("variation 1 named as 0", Wr32(c, vars + 16, Rd32(c, vars)));
        VCASE("variation 1 without a line", Wr32(c, vars + 16 + 8, 0));
        VCASE("only variation 0", Wr32(c, varE + 8, 1));
        VCASE("list: variation out of range", Wr32(c, lists, varCount));
        VCASE("presence kind 3", Wr32(c, pres + 8, 3));
        VCASE("presence of statement out of range", Wr32(c, pres + 4, 0x7FFFFFFFu));
        VCASE("presence list empty", Wr32(c, pres + 16, 0));
        VCASE("variant of variation 0", Wr32(c, stmts, 0));
        VCASE("variant making another box count", Wr32(c, stmts + 32, Rd32(c, stmts + 32) + 1));
        VCASE("variant keys out of range", Wr32(c, stmts + 56, 4096));
        if (SectionCount(orig, S_VAR_ENV) > 0) VCASE("variation env of variation 0", Wr32(c, env, 0));
        if (SectionCount(orig, S_VAR_MATERIALS) > 0) VCASE("variation material out of range", Wr32(c, mats + 4, 0x7FFFFFFFu));
        if (SectionCount(orig, S_VAR_MATERIALS) > 0) VCASE("variation material of variation 0", Wr32(c, mats, 0));
        if (SectionCount(orig, S_VAR_SWAPS) > 0) VCASE("swap to itself", Wr32(c, swaps + 12, Rd32(c, swaps + 8)));
        if (SectionCount(orig, S_VAR_SWAPS) > 0) VCASE("swap of variation 0", Wr32(c, swaps, 0));
        if (SectionCount(orig, S_VAR_GROUP_KEYS) > 0) VCASE("group key without a key", Wr32(c, keys + 8, 0));
        if (SectionCount(orig, S_VAR_GROUP_KEYS) > 0) VCASE("group key of variation 0", Wr32(c, keys, 0));
        #undef VCASE
        printf("ok   %u variations in the file\n", varCount);
        printf("%s: %d loads, %d valid scenes, %d failures\n", fails ? "FAILED" : "PASSED", loads, accepted, fails);
        free(orig);
        remove(fuzzPath);
        MS_ClearError();
        return fails ? 1 : 0;
    }

    uint32_t strE, strings = Section(orig, S_STRINGS, &strE), strCount = Rd32(orig, strE + 8);
    uint32_t mats = Section(orig, S_MATERIALS, NULL), boxes = Section(orig, S_BOXES, NULL);
    uint32_t stmts = Section(orig, S_STATEMENTS, NULL), env = Section(orig, S_ENV, NULL);
    CASE("string table without its final NUL", c[strings + strCount - 1] = 'x');
    CASE("control character in the string table", c[strings + strCount - 2] = 0x01);
    CASE("material name offset outside the string table", Wr32(c, mats, strCount));
    CASE("material name offset 0xFFFFFFFE", Wr32(c, mats, 0xFFFFFFFEu));
    CASE("material 0 not \"default\"", Wr32(c, mats, Rd32(c, mats + MAT_SIZE)));   // (material 1's name)
    // Face layouts (uv_faces) and the filter: only what the parser accepts
    static const unsigned char GAP[6] = { 0, 0, 3, 3, 3, 3 }, SIX[6] = { 6, 0, 1, 2, 3, 4 }, PART[6] = { 255, 0, 0, 0, 0, 0 },
                               ALL[6] = { 0, 1, 2, 3, 4, 5 };
    CASE("material uv_faces with a gap (0 0 3 3 3 3)", memcpy(c + mats + MAT_UV_FACES, GAP, 6));
    CASE("material uv_faces cell 6", memcpy(c + mats + MAT_UV_FACES, SIX, 6));
    CASE("material uv_faces partly none", memcpy(c + mats + MAT_UV_FACES, PART, 6));
    CASE("material filter 2", c[mats + MAT_FILTER] = 2);
    CASE("material padding 1", c[mats + MAT_PAD] = 1);
    // The paint atlas: a path inside the package that exists, paint_filter 0 / 1, padding 0
    CASE("material paint atlas offset outside the string table", Wr32(c, mats + MAT_PAINT, strCount));
    CASE("material paint atlas not a file", Wr32(c, mats + MAT_PAINT, Rd32(c, mats)));   // ("default")
    CASE("material paint_filter 2", c[mats + MAT_PAINT_FILTER] = 2);
    CASE("material padding 2 nonzero", c[mats + MAT_PAD2 + 2] = 1);
    CASE("material prepass flag 2", Wr32(c, mats + MAT_NO_PREPASS, 2));
    CASE("material collide flag 2", Wr32(c, mats + MAT_NO_COLLIDE, 2));
    CASE("material shadow flag 2", Wr32(c, mats + MAT_NO_SHADOW, 2));
    // The draw distance: 0 auto, -1 off, else above 0 and at most 1e6 m
    CASE("material draw distance -2", Wr32(c, mats + MAT_DRAW_DISTANCE, 0xC0000000u));
    CASE("material draw distance 2e6", Wr32(c, mats + MAT_DRAW_DISTANCE, 0x49F42400u));
    CASE("material draw distance NaN", Wr32(c, mats + MAT_DRAW_DISTANCE, 0x7FC00000u));
    // The paint grid: -1 not set, 0 none, else 1..1024 texels per metre
    CASE("material paint grid 0.5", Wr32(c, mats + MAT_PAINT_GRID, 0x3F000000u));
    CASE("material paint grid 2000", Wr32(c, mats + MAT_PAINT_GRID, 0x44FA0000u));
    CASE("material paint grid -2", Wr32(c, mats + MAT_PAINT_GRID, 0xC0000000u));
    CASE("material paint grid NaN", Wr32(c, mats + MAT_PAINT_GRID, 0x7FC00000u));
    CASE("material paint_runtime 2", c[mats + MAT_PAINT_RUNTIME] = 2);
    CASE("material paint_runtime -2", c[mats + MAT_PAINT_RUNTIME] = (unsigned char)-2);
    CASE("material padding 3 nonzero", c[mats + MAT_PAD3 + 1] = 1);
    {
        unsigned char *ok = Copy(orig, size);
        Wr32(ok, mats + MAT_PAINT_GRID, 0x41C00000u);      // (24)
        if (!Load(ok, size)) { printf("FAIL paint grid 24 on material 0: %s\n", MS_LastError()); fails++; }
        else printf("ok   paint grid 24 on material 0 loads\n");
        free(ok);
    }
    {
        unsigned char *ok = Copy(orig, size);
        ok[mats + MAT_PAINT_RUNTIME] = 0;                   // (paint_runtime off)
        if (!Load(ok, size)) { printf("FAIL paint_runtime off on material 0: %s\n", MS_LastError()); fails++; }
        else printf("ok   paint_runtime off on material 0 loads\n");
        free(ok);
    }
    // A layout needs uv_scale 1 1 (tests/models: material 2, "tiles", has 2 2); material 0 loads with one
    if (Rd32(orig, mats + 2 * MAT_SIZE + MAT_UV_SCALE) != 0x3F800000u)       // (its uvScale.x is not 1)
        CASE("uv_faces on a material with uv_scale 2 2", memcpy(c + mats + 2 * MAT_SIZE + MAT_UV_FACES, ALL, 6));
    {
        unsigned char *ok = Copy(orig, size);
        memcpy(ok + mats + MAT_UV_FACES, ALL, 6);
        ok[mats + MAT_FILTER] = 1;
        if (!Load(ok, size)) { printf("FAIL uv_faces 0 1 2 3 4 5 and filter nearest on material 0: %s\n", MS_LastError()); fails++; }
        else printf("ok   uv_faces 0 1 2 3 4 5 and filter nearest on material 0 load\n");
        free(ok);
    }
    CASE("material cull mode 7", Wr32(c, mats + MAT_CULL, 7));
    CASE("box material 9999", Wr32(c, boxes + BOX_MATERIAL, 9999));
    CASE("box statement -1", Wr32(c, boxes + BOX_STATEMENT, 0xFFFFFFFFu));
    CASE("box group 9999", Wr32(c, boxes + BOX_GROUP, 9999));
    CASE("box min.x NaN", Wr32(c, boxes, 0x7FC00000u));
    CASE("box min.x infinite", Wr32(c, boxes, 0x7F800000u));
    CASE("box min.x above max.x", Wr32(c, boxes, 0x7149F2CAu));     // (1e30)
    CASE("statement keys not unique", Wr32(c, stmts + 4, Rd32(c, stmts)));
    CASE("statement key 0", Wr32(c, stmts, 0));
    CASE("env key unknown", Wr32(c, env, Rd32(c, mats)));     // (the name "default")
    CASE("env value type wrong", Wr32(c, env + 4, Rd32(c, env + 4) + 1));

    // The map-text files (section "sources"): [0] repeats the header's source name, size and hash;
    // every line's file is one of them (tests/models and tests/rotated have one: the main file)
    uint32_t srcE, srcs = Section(orig, S_SOURCES, &srcE), srcCount = Rd32(orig, srcE + 8);
    uint32_t lightE, lights0 = Section(orig, S_LIGHTS, &lightE), mfE, modelFiles = Section(orig, S_MODEL_FILES, &mfE);
    if (srcCount == 1) {
        CASE("no sources", Wr32(c, srcE + 8, 0));
        CASE("source 0 not the header's name", Wr32(c, srcs + SRC_PATH, Rd32(c, mats)));      // ("default")
        CASE("source 0 size not the header's", Wr32(c, srcs + SRC_SIZE, Rd32(c, srcs + SRC_SIZE) + 1));
        CASE("source 0 hash not the header's", c[srcs + SRC_HASH] ^= 1);
        CASE("source 0 imported from file 0", Wr32(c, srcs + SRC_IMPORT_FILE, 0));
        CASE("source 0 imported at line 1", Wr32(c, srcs + SRC_IMPORT_LINE, 1));
        CASE("source padding 1", Wr32(c, srcs + SRC_PAD, 1));
        CASE("box file 1 (one source)", Wr32(c, boxes + BOX_FILE, 1));
        CASE("box file -1", Wr32(c, boxes + BOX_FILE, 0xFFFFFFFFu));
        CASE("material file 1", Wr32(c, mats + MAT_FILE, 1));
        CASE("material shader file -1", Wr32(c, mats + MAT_SHADER_FILE, 0xFFFFFFFFu));
        CASE("material map file 1", Wr32(c, mats + MAT_MAP_FILE + 8, 1));
        CASE("material paint file 1", Wr32(c, mats + MAT_PAINT_FILE, 1));
        CASE("material paint line -1", Wr32(c, mats + MAT_PAINT_LINE, 0xFFFFFFFFu));
        if (Rd32(orig, lightE + 8) > 0) CASE("light file 1", Wr32(c, lights0 + LIGHT_FILE, 1));
        if (Rd32(orig, mfE + 8) > 0) CASE("model file's line file 1", Wr32(c, modelFiles + 8, 1));
    } else {
        // A map in several map-text files (tests/imports: 4 sources, [1] imported from [0]): every
        // record names an import line of a file before it, each path once, at most 4 MB per file
        enum { SRC_REC = 32 };
        uint32_t last = srcs + SRC_REC * (srcCount - 1);
        CASE("source imported from itself", Wr32(c, last + SRC_IMPORT_FILE, srcCount - 1));
        CASE("source imported from a later one", Wr32(c, srcs + SRC_REC + SRC_IMPORT_FILE, 2));
        CASE("source imported from -2", Wr32(c, last + SRC_IMPORT_FILE, 0xFFFFFFFEu));
        CASE("source imported at line 0", Wr32(c, last + SRC_IMPORT_LINE, 0));
        CASE("source path twice", Wr32(c, last + SRC_PATH, Rd32(c, srcs + SRC_REC + SRC_PATH)));
        CASE("source path the main file's", Wr32(c, last + SRC_PATH, Rd32(c, srcs + SRC_PATH)));
        CASE("source larger than 4 MB", Wr32(c, last + SRC_SIZE, 4 * 1024 * 1024 + 1));
        CASE("source padding 1", Wr32(c, last + SRC_PAD, 1));
        char what[96];
        snprintf(what, sizeof(what), "box file %u (= the source count)", srcCount);
        CASE(what, Wr32(c, boxes + BOX_FILE, srcCount));
        CASE("material file = the source count", Wr32(c, mats + MAT_FILE, srcCount));
        // Valid: a box of the main file named as a line of the last file (any file, any line)
        unsigned char *ok = Copy(orig, size);
        Wr32(ok, boxes + BOX_FILE, srcCount - 1);
        if (!Load(ok, size)) { printf("FAIL box file %u (the last source): %s\n", srcCount - 1, MS_LastError()); fails++; }
        else printf("ok   box file %u (the last source) loads\n", srcCount - 1);
        free(ok);
        printf("ok   %u sources in the file\n", srcCount);
    }
    uint32_t barE, bars = Section(orig, S_BARRIERS, &barE), barCount = Rd32(orig, barE + 8);
    if (barCount >= 2) {
        // Barriers: corners as written (ordered, finite), a finite rotation, a valid reference, map order
        uint32_t stmtE, last = bars + BAR_SIZE * (barCount - 1);
        Section(orig, S_STATEMENTS, &stmtE);
        CASE("barrier corners unordered", Wr32(c, bars + BAR_MIN, 0x7F000000u));
        CASE("barrier min NaN", Wr32(c, bars + BAR_MIN + 4, 0x7FC00000u));
        CASE("barrier max infinite", Wr32(c, last + BAR_MAX + 8, 0x7F800000u));
        CASE("barrier rotation NaN", Wr32(c, bars + BAR_ROT + 4, 0x7FC00000u));
        CASE("barrier centre out of range", { Wr32(c, bars + BAR_MIN, 0x7F61B1E6u); Wr32(c, bars + BAR_MAX, 0x7F61B1E6u); });
        CASE("barrier file = the source count", Wr32(c, bars + BAR_FILE, srcCount));
        CASE("barrier statement = the statement count", Wr32(c, bars + BAR_STATEMENT, Rd32(orig, stmtE + 8)));
        CASE("barrier group -2", Wr32(c, bars + BAR_GROUP, 0xFFFFFFFEu));
        CASE("barrier material -1", Wr32(c, bars + BAR_MATERIAL, 0xFFFFFFFFu));
        CASE("barriers out of map order", Wr32(c, bars + BAR_SIZE + BAR_STATEMENT, Rd32(orig, bars + BAR_STATEMENT) - 1));
        CASE("more barriers than MS_MAX_OBJECTS", Wr32(c, barE + 8, 1000001u));
        // Loaded as valid: the first barrier turned (yaw 45)
        unsigned char *ok = Copy(orig, size);
        Wr32(ok, bars + BAR_ROT, 0x42340000u);
        if (!Load(ok, size)) { printf("FAIL barrier yaw 45: %s\n", MS_LastError()); fails++; }
        else printf("ok   barrier yaw 45 loads\n");
        free(ok);
        printf("ok   %u barriers in the file\n", barCount);
        // The game's runtime (this build: no parser, as --export ships it) on the compiled barriers: a player
        // box inside the first one collides, MS_Raycast passes through it, MS_RaycastBarriers hits it
        unsigned char *as = Copy(orig, size);
        FILE *bf = fopen(fuzzPath, "wb");
        bool written = bf && fwrite(as, 1, size, bf) == size;
        if (bf) fclose(bf);
        free(as);
        MS_Scene *bs = written ? MS_Load(fuzzPath, &(MS_LoadOptions){ .noGpu = true }) : NULL;
        if (!bs) { printf("FAIL the barrier package does not load: %s\n", MS_LastError()); fails++; }
        else {
            const MS_Barrier *b0 = &bs->barriers[0];
            Vector3 c = { (b0->box.min.x + b0->box.max.x) * 0.5f, (b0->box.min.y + b0->box.max.y) * 0.5f,
                          (b0->box.min.z + b0->box.max.z) * 0.5f };
            BoundingBox body = { { c.x - 0.05f, c.y - 0.05f, c.z - 0.05f }, { c.x + 0.05f, c.y + 0.05f, c.z + 0.05f } };
            int hit = MS_FirstCollision(bs, body);
            Vector3 from = { c.x, c.y, c.z + 5.0f }, dir = { 0, 0, -1 };
            MS_Hit r = MS_Raycast(bs, from, dir, 0.0f), rb = MS_RaycastBarriers(bs, from, dir, 0.0f);
            bool ok = hit == bs->barrierColliderFirst && (int)barCount == bs->barrierCount &&
                      r.obj.kind != MS_OBJ_BARRIER && rb.obj.kind == MS_OBJ_BARRIER && rb.obj.index == 0;
            if (!ok) { printf("FAIL compiled barriers: collision %d (want %d), raycast kind %d, barrier raycast %d:%d\n", hit,
                              bs->barrierColliderFirst, (int)r.obj.kind, (int)rb.obj.kind, rb.obj.index); fails++; }
            else printf("ok   compiled barriers block (collider %d), MS_Raycast passes, MS_RaycastBarriers hits\n", hit);
            MS_Unload(bs);
        }
    }
    uint32_t bankE, banks = Section(orig, S_FOG_BANKS, &bankE), bankCount = Rd32(orig, bankE + 8);
    if (bankCount >= 2) {
        // Fog banks: every number in the range the parser takes, a valid reference, map order
        uint32_t stmtE, last = banks + BANK_SIZE * (bankCount - 1);
        Section(orig, S_STATEMENTS, &stmtE);
        CASE("fog bank position NaN", Wr32(c, banks + BANK_POSITION + 4, 0x7FC00000u));
        CASE("fog bank size 0", Wr32(c, banks + BANK_EXTENT, 0));
        CASE("fog bank size infinite", Wr32(c, last + BANK_EXTENT + 8, 0x7F800000u));
        CASE("fog bank rotation NaN", Wr32(c, banks + BANK_ROT, 0x7FC00000u));
        CASE("fog bank density -1", Wr32(c, banks + BANK_DENSITY, 0xBF800000u));
        CASE("fog bank density 100", Wr32(c, banks + BANK_DENSITY, 0x42C80000u));
        CASE("fog bank soft 2", Wr32(c, banks + BANK_SOFT, 0x40000000u));
        CASE("fog bank noise NaN", Wr32(c, banks + BANK_NOISE, 0x7FC00000u));
        CASE("fog bank noise size 0", Wr32(c, banks + BANK_NOISE_SIZE, 0));
        CASE("fog bank drift infinite", Wr32(c, last + BANK_DRIFT + 8, 0xFF800000u));
        CASE("fog bank file = the source count", Wr32(c, banks + BANK_FILE, srcCount));
        CASE("fog bank statement = the statement count", Wr32(c, banks + BANK_STATEMENT, Rd32(orig, stmtE + 8)));
        CASE("fog bank group -2", Wr32(c, banks + BANK_GROUP, 0xFFFFFFFEu));
        CASE("fog banks out of map order", Wr32(c, banks + BANK_SIZE + BANK_STATEMENT, Rd32(orig, banks + BANK_STATEMENT) - 1));
        CASE("more fog banks than MS_MAX_OBJECTS", Wr32(c, bankE + 8, 1000001u));
        printf("ok   %u fog banks in the file\n", bankCount);
    }
    uint32_t probeE, probes = Section(orig, S_PROBES, &probeE), probeCount = Rd32(orig, probeE + 8);
    if (probeCount >= 2) {
        // Probes: as the fog banks, and the eye inside the box
        uint32_t stmtE, last = probes + PROBE_SIZE * (probeCount - 1);
        Section(orig, S_STATEMENTS, &stmtE);
        CASE("probe position NaN", Wr32(c, probes + PROBE_POSITION + 4, 0x7FC00000u));
        CASE("probe size 0", Wr32(c, probes + PROBE_EXTENT, 0));
        CASE("probe size infinite", Wr32(c, last + PROBE_EXTENT + 8, 0x7F800000u));
        CASE("probe rotation NaN", Wr32(c, probes + PROBE_ROT, 0x7FC00000u));
        CASE("probe eye NaN", Wr32(c, probes + PROBE_EYE, 0x7FC00000u));
        CASE("probe eye under the box", Wr32(c, probes + PROBE_EYE + 4, 0xBF800000u));
        CASE("probe eye beside the box", Wr32(c, probes + PROBE_EYE, 0x42C80000u));
        CASE("probe fade -1", Wr32(c, probes + PROBE_FADE, 0xBF800000u));
        CASE("probe fade NaN", Wr32(c, last + PROBE_FADE, 0x7FC00000u));
        CASE("probe file = the source count", Wr32(c, probes + PROBE_FILE, srcCount));
        CASE("probe statement = the statement count", Wr32(c, probes + PROBE_STATEMENT, Rd32(orig, stmtE + 8)));
        CASE("probe group -2", Wr32(c, probes + PROBE_GROUP, 0xFFFFFFFEu));
        CASE("probes out of map order", Wr32(c, probes + PROBE_SIZE + PROBE_STATEMENT, Rd32(orig, probes + PROBE_STATEMENT) - 1));
        CASE("more probes than MS_MAX_OBJECTS", Wr32(c, probeE + 8, 1000001u));
        printf("ok   %u probes in the file\n", probeCount);
    }
    uint32_t shapeE, shapes = Section(orig, S_SHAPES, &shapeE), shapeCount = Rd32(orig, shapeE + 8);
    if (shapeCount >= 2) {
        // Shapes: a known kind, the box as written (ordered, finite; sx, sz > 0, sy > 0 but a plane's 0), a
        // finite rotation, a valid reference with a material, map order
        uint32_t stmtE, last = shapes + SHAPE_SIZE * (shapeCount - 1), plane = 0;
        Section(orig, S_STATEMENTS, &stmtE);
        for (uint32_t i = shapeCount; i-- > 0; )
            if (Rd32(orig, shapes + SHAPE_SIZE * i + SHAPE_KIND) == 5) plane = shapes + SHAPE_SIZE * i;
        CASE("shape kind 6", Wr32(c, shapes + SHAPE_KIND, 6));
        CASE("shape kind 0xFFFFFFFF", Wr32(c, last + SHAPE_KIND, 0xFFFFFFFFu));
        CASE("shape corners unordered", Wr32(c, shapes + SHAPE_MIN, 0x7F000000u));
        CASE("shape min NaN", Wr32(c, shapes + SHAPE_MIN + 4, 0x7FC00000u));
        CASE("shape max infinite", Wr32(c, last + SHAPE_MAX + 8, 0x7F800000u));
        CASE("shape width 0", Wr32(c, shapes + SHAPE_MAX, Rd32(c, shapes + SHAPE_MIN)));
        CASE("shape depth 0", Wr32(c, shapes + SHAPE_MAX + 8, Rd32(c, shapes + SHAPE_MIN + 8)));
        CASE("shape height 0 (not a plane)", Wr32(c, shapes + SHAPE_MAX + 4, Rd32(c, shapes + SHAPE_MIN + 4)));
        if (plane) CASE("plane with a height", Wr32(c, plane + SHAPE_MAX + 4, 0x42C80000u));    // (100)
        else { printf("FAIL the shape package needs a plane\n"); fails++; }
        CASE("shape rotation NaN", Wr32(c, shapes + SHAPE_ROT + 4, 0x7FC00000u));
        CASE("shape centre out of range", { Wr32(c, shapes + SHAPE_MIN, 0x7F61B1E6u); Wr32(c, shapes + SHAPE_MAX, 0x7F61B1E7u); });
        CASE("shape file = the source count", Wr32(c, shapes + SHAPE_FILE, srcCount));
        CASE("shape statement = the statement count", Wr32(c, shapes + SHAPE_STATEMENT, Rd32(orig, stmtE + 8)));
        CASE("shape group -2", Wr32(c, shapes + SHAPE_GROUP, 0xFFFFFFFEu));
        CASE("shape material -1", Wr32(c, shapes + SHAPE_MATERIAL, 0xFFFFFFFFu));
        CASE("shapes out of map order", Wr32(c, shapes + SHAPE_SIZE + SHAPE_STATEMENT, Rd32(orig, shapes + SHAPE_STATEMENT) - 1));
        CASE("more shapes than MS_MAX_OBJECTS", Wr32(c, shapeE + 8, 1000001u));
        // Paint on shapes (kind 2): its parts' bits only, an object in range
        uint32_t paintE, paints = Section(orig, S_PAINT, &paintE), paintCount = Rd32(orig, paintE + 8), onShape = 0, onSphere = 0;
        for (uint32_t i = paintCount; i-- > 0; ) {
            uint32_t p = paints + PAINT_SIZE * i;
            if (Rd32(orig, p + PAINT_KIND) != 2) continue;
            onShape = p;
            uint32_t o = Rd32(orig, p + PAINT_OBJECT);
            if (o < shapeCount && Rd32(orig, shapes + SHAPE_SIZE * o + SHAPE_KIND) == 1) onSphere = p;
        }
        if (onShape && onSphere) {
            CASE("paint kind 3", Wr32(c, onShape + PAINT_KIND, 3));
            CASE("paint on shape = the shape count", Wr32(c, onShape + PAINT_OBJECT, shapeCount));
            CASE("paint on a shape: part bit 6", Wr32(c, onShape + PAINT_FACES, 0x40u));
            CASE("paint on a shape: no part", Wr32(c, onShape + PAINT_FACES, 0));
            CASE("paint on a sphere: part 1", Wr32(c, onSphere + PAINT_FACES, 2));
        } else { printf("FAIL the shape package needs paint on a sphere\n"); fails++; }
        // Loaded as valid: the first shape turned (yaw 45)
        unsigned char *ok = Copy(orig, size);
        Wr32(ok, shapes + SHAPE_ROT, 0x42340000u);
        if (!Load(ok, size)) { printf("FAIL shape yaw 45: %s\n", MS_LastError()); fails++; }
        else printf("ok   shape yaw 45 loads\n");
        free(ok);
        printf("ok   %u shapes in the file\n", shapeCount);
        // The game's runtime on the compiled shapes: a body inside the first one collides with its collider,
        // a ray down onto it hits the shape (its top part), the shapes are entities
        FILE *sf = fopen(fuzzPath, "wb");
        bool written = sf && fwrite(orig, 1, size, sf) == size;
        if (sf) fclose(sf);
        MS_Scene *ss = written ? MS_Load(fuzzPath, &(MS_LoadOptions){ .noGpu = true }) : NULL;
        if (!ss) { printf("FAIL the shape package does not load: %s\n", MS_LastError()); fails++; }
        else {
            const MS_Shape *s0 = &ss->shapes[0];
            Vector3 c0 = s0->shape.center;
            BoundingBox body = { { c0.x - 0.05f, c0.y - 0.05f, c0.z - 0.05f }, { c0.x + 0.05f, c0.y + 0.05f, c0.z + 0.05f } };
            int hit = MS_FirstCollision(ss, body);
            MS_Hit r = MS_Raycast(ss, (Vector3){ c0.x, c0.y + 10.0f, c0.z }, (Vector3){ 0, -1, 0 }, 0.0f);
            int e = MS_ObjectEntity(ss, (MS_ObjRef){ MS_OBJ_SHAPE, 0 });
            bool good = (int)shapeCount == ss->shapeCount && hit == ss->shapeColliderFirst && r.obj.kind == MS_OBJ_SHAPE &&
                        r.obj.index == 0 && fabsf(r.point.y - s0->box.max.y) < 1e-3f && e >= 0 &&
                        ss->entityObjects[e].kind == MS_OBJ_SHAPE && MS_ShapeTriangles(ss, 0) > 0;
            if (!good) { printf("FAIL compiled shapes: collision %d (want %d), raycast %d:%d at y %g (want %g), entity %d\n", hit,
                                ss->shapeColliderFirst, (int)r.obj.kind, r.obj.index, r.point.y, s0->box.max.y, e); fails++; }
            else printf("ok   compiled shapes collide (collider %d), MS_Raycast hits shape 0 at its top, entity %d\n", hit, e);
            MS_Unload(ss);
        }
    }
    if (srcCount > 1 || shapeCount > 0) {
        // (the package-specific cases below are tests/models' and tests/rotated's)
        printf("%s: %d loads, %d valid scenes, %d failures\n", fails ? "FAILED" : "PASSED", loads, accepted, fails);
        free(orig);
        remove(fuzzPath);
        MS_ClearError();
        return fails ? 1 : 0;
    }
    uint32_t turnsE, turns = Section(orig, S_BOX_TURNS, &turnsE), turnCount = Rd32(orig, turnsE + 8);
    if (turnCount >= 2) {
        // Box turns: { u32 box; f32 rotationDeg[3]; }, sorted by box, each box once, finite, not 0 0 0
        uint32_t boxE;
        Section(orig, S_BOXES, &boxE);
        uint32_t boxCount = Rd32(orig, boxE + 8);
        uint32_t b0 = Rd32(orig, turns), b1 = Rd32(orig, turns + 16);
        CASE("box turn: box out of range", Wr32(c, turns + 16 * (turnCount - 1), boxCount));
        CASE("box turn: box 0xFFFFFFFF", Wr32(c, turns, 0xFFFFFFFFu));
        CASE("box turns unsorted", { Wr32(c, turns, b1); Wr32(c, turns + 16, b0); });
        CASE("box turned twice", Wr32(c, turns + 16, b0));
        CASE("more box turns than boxes", Wr32(c, turnsE + 8, boxCount + 1));
        CASE("box turn yaw NaN", Wr32(c, turns + 4, 0x7FC00000u));
        CASE("box turn pitch infinite", Wr32(c, turns + 8, 0x7F800000u));
        CASE("box turn roll -infinite", Wr32(c, turns + 12, 0xFF800000u));
        CASE("box turn 0 0 0", { for (int k = 1; k < 4; k++) Wr32(c, turns + 4 * k, 0); });
        CASE("box turn -0 0 -0", { Wr32(c, turns + 4, 0x80000000u); Wr32(c, turns + 8, 0); Wr32(c, turns + 12, 0x80000000u); });
        // A turned box whose centre overflows: its written box is flat at x = 3e38 (the box record
        // alone is valid; the turned record is not)
        CASE("turned box centre out of range", { Wr32(c, boxes + BOX_SIZE * b0, 0x7F61B1E6u); Wr32(c, boxes + BOX_SIZE * b0 + 12, 0x7F61B1E6u); });
        // Loaded as valid: the same turns with another (finite) angle
        unsigned char *ok = Copy(orig, size);
        Wr32(ok, turns + 4, 0x42340000u);    // (yaw 45)
        if (!Load(ok, size)) { printf("FAIL box turn yaw 45: %s\n", MS_LastError()); fails++; }
        else printf("ok   box turn yaw 45 loads\n");
        free(ok);
        printf("ok   %u box turns in the file\n", turnCount);
    } else if (turnCount == 0) {
        // Damage the parser could never produce (found by review): shared uniform ranges, light directions
        uint32_t uniE, lights = lights0;
        Section(orig, 5, &uniE);
        // (tests/models: material 3, "awning", has the uniforms; light 1 is the spot light)
        uint32_t awning = mats + 3 * MAT_SIZE, bark = mats + 4 * MAT_SIZE;
        if (Rd32(orig, uniE + 8) > 0 && Rd32(orig, awning + MAT_UNIFORM_COUNT) > 0)
            CASE("two materials sharing one uniform range",
                 { Wr32(c, bark + MAT_UNIFORM_FIRST, Rd32(c, awning + MAT_UNIFORM_FIRST));
                   Wr32(c, bark + MAT_UNIFORM_COUNT, Rd32(c, awning + MAT_UNIFORM_COUNT)); });
        else { printf("FAIL the test package needs uniforms on material 3\n"); fails++; }
        if (Rd32(orig, lightE + 8) > 1) {
            uint32_t spot = lights + LIGHT_SIZE + LIGHT_DIRECTION;
            CASE("point light with a direction", Wr32(c, lights + LIGHT_DIRECTION, 0x3F800000u));
            CASE("spot light direction scaled", Wr32(c, spot, Rd32(c, spot) ^ 0x01000000u));
            CASE("spot light direction zero", { for (int k = 0; k < 3; k++) Wr32(c, spot + 4 * k, 0); });
            CASE("light clip box flat", { Wr32(c, lights + LIGHT_CLIP, 1);
                                          for (int k = 0; k < 3; k++) { Wr32(c, lights + LIGHT_CLIP_MIN + 4 * k, 0);
                                                                        Wr32(c, lights + LIGHT_CLIP_MAX + 4 * k, 0); } });
            CASE("light depth bias negative", Wr32(c, lights + LIGHT_DEPTH_BIAS, 0xBF000000u));   // -0.5
            CASE("light slope bias not finite", Wr32(c, lights + LIGHT_SLOPE_BIAS, 0x7F800000u)); // +inf
        } else { printf("FAIL the test package needs two lights\n"); fails++; }
        // A path that leaves the package: the first "models/" in the string table becomes "../els/"
        unsigned char *m = memmem(orig + strings, strCount, "models/", 7);
        if (m) CASE("path with ..", memcpy(c + (m - orig), "../", 3));
        else { printf("FAIL no \"models/\" path in the string table\n"); fails++; }
    } else { printf("FAIL a package with turned boxes needs two of them\n"); fails++; }

    printf("%s: %d loads, %d valid scenes, %d failures\n", fails ? "FAILED" : "PASSED", loads, accepted, fails);
    free(orig);
    remove(fuzzPath);
    MS_ClearError();
    return fails ? 1 : 0;
}
