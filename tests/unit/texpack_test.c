// `./build.sh test texpack`: the texture pack (runtime/monolith_texpack.c): written and read back; cut off at every
// length; every byte of its header and index changed, as it is and with the hash put right, so that the check of each
// field is reached: always a message or a readable pack, never a read outside. Then the runtime's part without a
// window: which files an entry's key names, and that an entry whose image changed isn't used.
// Runs under ASan + UBSan. The runtime is included, not linked: its pack functions are static.
//   texpack_test <scratch folder>
// Reference: docs/code/monolith_texpack.md
#include "monolith_scene.c"

static int fails, checks;

static void Expect(const char *what, bool ok)
{
    checks++;
    if (ok) return;
    printf("FAIL %s\n", what);
    fails++;
}

static char dir[1024];

// A path in the scratch folder (one of a few buffers in turn)
static const char *At(const char *name)
{
    static char buf[4][1200];
    static int next;
    char *b = buf[next++ % 4];
    snprintf(b, sizeof(buf[0]), "%s/%s", dir, name);
    return b;
}

static void WriteFile(const char *path, const void *data, size_t size)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, size, f) != size) { printf("cannot write %s\n", path); exit(1); }
    fclose(f);
}

static unsigned char *ReadFile(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot read %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    rewind(f);
    unsigned char *b = malloc(*size + 1);
    if (!b || fread(b, 1, *size, f) != *size) exit(1);
    fclose(f);
    return b;
}

// The byte at `i` of texture t's levels
static unsigned char Texel(int t, size_t i) { return (unsigned char)(i * 7 + (size_t)t * 31 + i / 251); }

static const TPK_Entry MADE[] = {
    { .key = "textures/brick.png", .isColor = true, .solid = true, .width = 256, .height = 128, .levels = 9, .format = 4, .sourceSize = 1234, .sourceHash = 99 },
    { .key = "textures/brick.png", .isColor = false, .width = 256, .height = 128, .levels = 9, .format = 7, .sourceSize = 1234, .sourceHash = 99 },
    { .key = "models/a.glb|orm|ao.png||m.png", .width = 130, .height = 129, .levels = 1, .format = 4, .sourceSize = 5, .sourceHash = 6 },
    { .key = "a", .isColor = true, .width = 1, .height = 1, .levels = 1, .format = 4 },
    { .key = "wide.png", .isColor = true, .width = 1024, .height = 4, .levels = 11, .format = 4 },
};
#define MADE_COUNT ((int)(sizeof(MADE) / sizeof(MADE[0])))

static void WritePack(const char *path)
{
    TPK_Writer w;
    Expect("begin", !TPK_WriteBegin(&w, path));
    for (int t = 0; t < MADE_COUNT; t++) {
        size_t size = TPK_RangeSize(&MADE[t], 0, MADE[t].levels - 1);
        unsigned char *data = malloc(size);
        for (size_t i = 0; i < size; i++) data[i] = Texel(t, i);
        Expect("not written yet", !TPK_WriteHas(&w, MADE[t].key, MADE[t].isColor));
        Expect("add", !TPK_WriteAdd(&w, &MADE[t], data));
        Expect("written", TPK_WriteHas(&w, MADE[t].key, MADE[t].isColor));
        free(data);
    }
    Expect("end", !TPK_WriteEnd(&w, true));
}

// Reads everything an open pack offers (ASan sees a read or write outside)
static void ReadAll(const TPK_Pack *p)
{
    for (int e = 0; e < p->count; e++) {
        const TPK_Entry *E = &p->entries[e];
        size_t size = TPK_RangeSize(E, 0, E->levels - 1);
        unsigned char *all = malloc(size);
        Expect("the levels can be read", all && TPK_Read(p, e, 0, E->levels - 1, all));
        Expect("an entry is found by its key", TPK_Find(p, E->key, E->isColor) == e);
        free(all);
    }
}

static void RoundTrip(const char *path)
{
    TPK_Pack p;
    const char *wrong = TPK_Open(&p, path);
    Expect(wrong ? wrong : "open", !wrong);
    if (wrong) return;
    Expect("count", p.count == MADE_COUNT);
    for (int t = 0; t < MADE_COUNT && t < p.count; t++) {
        const TPK_Entry *m = &MADE[t];
        int at = TPK_Find(&p, m->key, m->isColor);
        Expect("found", at == t);
        if (at != t) continue;
        const TPK_Entry *e = &p.entries[at];
        Expect("fields", strcmp(e->key, m->key) == 0 && e->isColor == m->isColor && e->solid == m->solid && e->width == m->width &&
               e->height == m->height && e->levels == m->levels && e->format == m->format && e->sourceSize == m->sourceSize &&
               e->sourceHash == m->sourceHash);
        // Each range of levels: the bytes the writer got, the smallest level first
        for (int first = 0; first < e->levels; first++)
            for (int last = first; last < e->levels; last++) {
                size_t size = TPK_RangeSize(e, first, last), from = (size_t)(e->offset[last] - e->offset[e->levels - 1]);
                unsigned char *got = malloc(size);
                bool ok = TPK_Read(&p, at, first, last, got);
                for (size_t i = 0; ok && i < size; i++) ok = got[i] == Texel(t, from + i);
                Expect("the bytes of a range of levels", ok);
                free(got);
            }
        unsigned char none[16];
        Expect("no such level", !TPK_Read(&p, at, 0, e->levels, none) && !TPK_Read(&p, at, -1, 0, none) && !TPK_Read(&p, at, 1, 0, none));
    }
    Expect("not there", TPK_Find(&p, "textures/brick", true) == -1 && TPK_Find(&p, "a", false) == -1 && TPK_Find(&p, "zz", true) == -1);
    ReadAll(&p);
    TPK_Close(&p);
}

// The header's hash for what is in b now
static void PutHashRight(unsigned char *b, size_t size)
{
    unsigned long long at, h = Fnv1a64Update(FNV_OFFSET, b, 56);
    memcpy(&at, b + 24, 8);
    if (at > size) return;
    h = Fnv1a64Update(h, b + at, size - (size_t)at);
    memcpy(b + 56, &h, 8);
}

static void Damage(const char *path)
{
    size_t size;
    unsigned char *good = ReadFile(path, &size), *bad = malloc(size + 64);
    const char *to = At("damaged.mapt");
    char damaged[1200];
    snprintf(damaged, sizeof(damaged), "%s", to);
    unsigned long long indexAt;
    memcpy(&indexAt, good + 24, 8);
    TPK_Pack p;

    // Cut off: all lengths of the header and the index, steps through the levels; and longer than it was
    int cuts = 0;
    for (size_t n = 0; n < size; n += n < 80 || n >= (size_t)indexAt - 1 ? 1 : 997) {
        WriteFile(damaged, good, n);
        const char *wrong = TPK_Open(&p, damaged);
        Expect("a pack that is cut off is refused", wrong != NULL);
        TPK_Close(&p);
        cuts++;
    }
    memcpy(bad, good, size);
    memset(bad + size, 0, 64);
    WriteFile(damaged, bad, size + 64);
    Expect("a pack with bytes behind it is refused", TPK_Open(&p, damaged) != NULL);

    // Cut off, with a size, an index place and a hash that agree with it
    for (size_t n = (size_t)indexAt; n < size; n++) {
        memcpy(bad, good, n);
        unsigned long long s = n;
        memcpy(bad + 16, &s, 8);
        PutHashRight(bad, n);
        WriteFile(damaged, bad, n);
        Expect("an index that is cut off is refused", TPK_Open(&p, damaged) != NULL);
        TPK_Close(&p);
    }

    // Every byte of the header and the index changed in several ways
    static const unsigned char FLIPS[] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0xff };
    int flips = 0, opened = 0;
    for (size_t i = 0; i < size; i = i + 1 == 64 ? (size_t)indexAt : i + 1)
        for (size_t k = 0; k < sizeof(FLIPS); k++) {
            memcpy(bad, good, size);
            bad[i] ^= FLIPS[k];
            WriteFile(damaged, bad, size);
            Expect("a changed byte in the header or index is noticed", TPK_Open(&p, damaged) != NULL);
            TPK_Close(&p);
            PutHashRight(bad, size);
            WriteFile(damaged, bad, size);
            if (!TPK_Open(&p, damaged)) {       // (a hash, a name, a flag, a format: any value is one)
                ReadAll(&p);
                opened++;
            }
            TPK_Close(&p);
            flips++;
        }

    // Extreme numbers in every field
    static const unsigned long long NUMBERS[] = { 0, 1, 15, 0x7fffffffull, 0x80000000ull, 0xffffffffull, 0x7fffffffffffffffull,
                                                  0x8000000000000000ull, 0xfffffffffffffff0ull, 0xffffffffffffffffull };
    for (size_t i = 0; i + 4 <= size; i = i + 4 == 64 ? (size_t)indexAt : i + 4)
        for (size_t k = 0; k < sizeof(NUMBERS) / sizeof(NUMBERS[0]); k++)
            for (size_t bytes = 4; bytes <= 8 && i + bytes <= size; bytes += 4) {
                memcpy(bad, good, size);
                memcpy(bad + i, &NUMBERS[k], bytes);
                PutHashRight(bad, size);
                WriteFile(damaged, bad, size);
                if (!TPK_Open(&p, damaged)) ReadAll(&p);
                TPK_Close(&p);
                flips++;
            }
    printf("%d lengths, %d changes (%d single ones readable with a right hash)\n", cuts, flips, opened);
    remove(damaged);
    free(good);
    free(bad);
}

// What the writer refuses, and that nothing is left of a pack given up; an older one stays
static void Writer(const char *path)
{
    size_t before, after;
    unsigned char *old = ReadFile(path, &before), texel[16] = { 0 };
    TPK_Writer w;
    TPK_Entry e = { .key = "x", .width = 1, .height = 1, .levels = 1 };
    TPK_WriteBegin(&w, path);
    Expect("add one", !TPK_WriteAdd(&w, &e, texel));
    Expect("one twice is refused", TPK_WriteAdd(&w, &e, texel) != NULL);
    Expect("the error stays", TPK_WriteEnd(&w, true) != NULL);
    char partial[1300];
    snprintf(partial, sizeof(partial), "%s.partial", path);
    FILE *f = fopen(partial, "rb");
    Expect("no partial file is left", f == NULL);
    if (f) fclose(f);
    unsigned char *now = ReadFile(path, &after);
    Expect("the older pack is as it was", before == after && memcmp(old, now, before) == 0);
    free(old);
    free(now);
    Expect("a folder that isn't there", TPK_WriteBegin(&w, At("none/x.mapt")) != NULL);
    TPK_WriteEnd(&w, false);
    TPK_Pack p;
    Expect("a pack that isn't there", TPK_Open(&p, At("none.mapt")) != NULL);
    // An empty pack is one
    Expect("empty", !TPK_WriteBegin(&w, At("empty.mapt")) && !TPK_WriteEnd(&w, true));
    Expect("empty, read", !TPK_Open(&p, At("empty.mapt")) && p.count == 0 && TPK_Find(&p, "a", true) == -1);
    TPK_Close(&p);
}

// The runtime: is the entry with this key used, for the files that are there now?
static bool Used(SceneData *d, const char *key)
{
    // (a fresh pack each time, as a load has it)
    struct TexturePack T = { 0 };
    if (TPK_Open(&T.file, At("sources.mapt"))) return false;
    T.use = calloc((size_t)T.file.count, sizeof(PackUse));
    int e = TPK_Find(&T.file, key, true);
    d->pack = &T;
    if (e >= 0) PackCheck(d, &e, 1);
    bool used = e >= 0 && T.use[e].usable == 1;
    d->pack = NULL;
    for (int i = 0; i < T.sourceCount; i++) free(T.sources[i].path);
    free(T.sources);
    free(T.use);
    TPK_Close(&T.file);
    return used;
}

static void Sources(void)
{
    char root[1100];
    snprintf(root, sizeof(root), "%s/", dir);
    SceneData d = { .root = root };
    WriteFile(At("wall.png"), "wall picture", 12);
    WriteFile(At("ao.png"), "ao", 2);
    WriteFile(At("rough.png"), "roughness", 9);
    WriteFile(At("tree.glb"), "a model with images inside", 26);
    static const char *const KEYS[] = { "wall.png", "tree.glb|orm|ao.png|.\\rough.png|", "tree.glb|albedo|*0:77", "tree.glb|albedo|wall.png" };

    // Each entry with its sources as they are now
    TPK_Writer w;
    TPK_WriteBegin(&w, At("sources.mapt"));
    struct TexturePack made = { 0 };
    for (int k = 0; k < 4; k++) {
        PackUse U = { 0 }, *use = &U;
        TPK_Entry e = { .key = KEYS[k], .isColor = true, .width = 1, .height = 1, .levels = 1 };
        unsigned char texel[16] = { 0 };
        Expect("sources", PackSourcesOf(&made, d.root, KEYS[k], &U) && PackReadSources(&made, &use, 1) &&
               PackSum(&made, &U, &e.sourceSize, &e.sourceHash));
        Expect("how many sources", U.sourceCount == (k == 1 ? 2 : 1));
        Expect("their size", e.sourceSize == (unsigned long long)(k == 1 ? 11 : k == 2 ? 26 : 12));
        TPK_WriteAdd(&w, &e, texel);
    }
    Expect("sources written", !TPK_WriteEnd(&w, true));
    Expect("a file is a source once", made.sourceCount == 4);
    for (int i = 0; i < made.sourceCount; i++) free(made.sources[i].path);
    free(made.sources);

    for (int k = 0; k < 4; k++) Expect("unchanged: used", Used(&d, KEYS[k]));
    Expect("not in the pack: not used", !Used(&d, "other.png"));
    WriteFile(At("wall.png"), "wall pictures", 13);
    Expect("another size: not used", !Used(&d, KEYS[0]) && !Used(&d, KEYS[3]));
    Expect("the others still are", Used(&d, KEYS[1]) && Used(&d, KEYS[2]));
    WriteFile(At("wall.png"), "Wall picture", 12);
    Expect("the same size, other bytes: not used", !Used(&d, KEYS[0]) && !Used(&d, KEYS[3]));
    WriteFile(At("wall.png"), "wall picture", 12);
    Expect("back as it was: used", Used(&d, KEYS[0]) && Used(&d, KEYS[3]));
    WriteFile(At("rough.png"), "Roughness", 9);
    Expect("one of several changed: not used", !Used(&d, KEYS[1]));
    remove(At("rough.png"));
    Expect("one of several missing: not used", !Used(&d, KEYS[1]));
    WriteFile(At("tree.glb"), "a model with images Inside", 26);
    Expect("an image inside a changed model: not used", !Used(&d, KEYS[2]));
}

int main(int argc, char **argv)
{
    if (argc != 2) { printf("usage: texpack_test <scratch folder>\n"); return 2; }
    snprintf(dir, sizeof(dir), "%s", argv[1]);
    char path[1200];
    snprintf(path, sizeof(path), "%s", At("made.mapt"));
    WritePack(path);
    RoundTrip(path);
    Damage(path);
    Writer(path);
    Sources();
    printf(fails ? "texpack: %d of %d checks FAILED\n" : "texpack: %d failed, %d checks: OK\n", fails, checks);
    return fails ? 1 : 0;
}
