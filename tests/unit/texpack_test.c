// `./build.sh test texpack`: the texture pack (submodules/mr3d/src/r3d_texture_pack.c, r3d_prepared_mesh.c): written and read back; cut off at every
// length; every byte of its header and index changed, as it is and with the hash put right, so that the check of each
// field is reached: always a message or a readable pack, never a read outside; a version 1 pack; the levels of a model
// file stored and read back, damaged and of another mesh. Then the runtime's part without a
// window: which files an entry's key names, and that an entry whose image changed isn't used.
// Runs under ASan + UBSan. The runtime is included, not linked: its pack functions are static.
//   texpack_test <scratch folder>
// Reference: submodules/mr3d/docs/texture_pack.md, docs/texture-pack.md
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

static const R3D_TexturePackEntry MADE[] = {
    { .key = "textures/brick.png", .isColor = true, .solid = true, .width = 256, .height = 128, .levels = 9, .format = 4, .sourceSize = 1234, .sourceHash = 99, .sourceStamp = 77 },
    { .key = "textures/brick.png", .isColor = false, .width = 256, .height = 128, .levels = 9, .format = 7, .sourceSize = 1234, .sourceHash = 99 },
    { .key = "models/a.glb|orm|ao.png||m.png", .width = 130, .height = 129, .levels = 1, .format = 4, .sourceSize = 5, .sourceHash = 6 },
    { .key = "a", .isColor = true, .width = 1, .height = 1, .levels = 1, .format = 4 },
    { .key = "models/a.glb|levels", .dataSize = 37 },
    { .key = "wide.png", .isColor = true, .width = 1024, .height = 4, .levels = 11, .format = 4 },
    { .key = "models/b.glb|levels", .dataSize = 16 },
};
#define MADE_COUNT ((int)(sizeof(MADE) / sizeof(MADE[0])))

// The bytes of entry e in the file
static size_t SizeOf(const R3D_TexturePackEntry *e) { return e->dataSize > 0 ? e->dataSize : R3D_GetTexturePackRangeSize(e, 0, e->levels - 1); }

static void WritePack(const char *path)
{
    R3D_TexturePackWriter w;
    Expect("begin", !R3D_BeginTexturePack(&w, path));
    for (int t = 0; t < MADE_COUNT; t++) {
        size_t size = SizeOf(&MADE[t]);
        unsigned char *data = malloc(size);
        for (size_t i = 0; i < size; i++) data[i] = Texel(t, i);
        Expect("not written yet", !R3D_IsInTexturePack(&w, MADE[t].key, MADE[t].isColor));
        Expect("add", !(MADE[t].dataSize > 0 ? R3D_AddTexturePackData(&w, MADE[t].key, data, size) : R3D_AddTexturePackLevels(&w, &MADE[t], data)));
        Expect("written", R3D_IsInTexturePack(&w, MADE[t].key, MADE[t].isColor));
        free(data);
    }
    Expect("end", !R3D_EndTexturePack(&w, true));
}

// Reads everything an open pack offers (ASan sees a read or write outside)
static void ReadAll(const R3D_TexturePack *p)
{
    for (int e = 0; e < p->count; e++) {
        const R3D_TexturePackEntry *E = &p->entries[e];
        unsigned char *all = malloc(SizeOf(E));
        bool data = E->dataSize > 0;
        Expect("an entry can be read", all && (data ? R3D_ReadTexturePackData(p, e, all) : R3D_ReadTexturePackLevels(p, e, 0, E->levels - 1, all)));
        Expect("but not as the other kind", data ? !R3D_ReadTexturePackLevels(p, e, 0, 0, all) : !R3D_ReadTexturePackData(p, e, all));
        Expect("an entry is found by its key", R3D_FindTexturePackEntry(p, E->key, E->isColor) == e);
        free(all);
    }
}

static void RoundTrip(const char *path)
{
    R3D_TexturePack p;
    const char *wrong = R3D_OpenTexturePack(&p, path);
    Expect(wrong ? wrong : "open", !wrong);
    if (wrong) return;
    Expect("count", p.count == MADE_COUNT);
    for (int t = 0; t < MADE_COUNT && t < p.count; t++) {
        const R3D_TexturePackEntry *m = &MADE[t];
        int at = R3D_FindTexturePackEntry(&p, m->key, m->isColor);
        Expect("found", at == t);
        if (at != t) continue;
        const R3D_TexturePackEntry *e = &p.entries[at];
        Expect("fields", strcmp(e->key, m->key) == 0 && e->isColor == m->isColor && e->solid == m->solid && e->width == m->width &&
               e->height == m->height && e->levels == m->levels && e->dataSize == m->dataSize && e->format == m->format && e->sourceSize == m->sourceSize &&
               e->sourceHash == m->sourceHash && e->sourceStamp == m->sourceStamp);
        if (m->dataSize > 0) {
            unsigned char got[64];
            bool ok = R3D_ReadTexturePackData(&p, at, got);
            for (size_t i = 0; ok && i < m->dataSize; i++) ok = got[i] == Texel(t, i);
            Expect("the bytes of a data entry", ok);
            continue;
        }
        // Each range of levels: the bytes the writer got, the smallest level first
        for (int first = 0; first < e->levels; first++)
            for (int last = first; last < e->levels; last++) {
                size_t size = R3D_GetTexturePackRangeSize(e, first, last), from = (size_t)(e->offset[last] - e->offset[e->levels - 1]);
                unsigned char *got = malloc(size);
                bool ok = R3D_ReadTexturePackLevels(&p, at, first, last, got);
                for (size_t i = 0; ok && i < size; i++) ok = got[i] == Texel(t, from + i);
                Expect("the bytes of a range of levels", ok);
                free(got);
            }
        unsigned char none[16];
        Expect("no such level", !R3D_ReadTexturePackLevels(&p, at, 0, e->levels, none) && !R3D_ReadTexturePackLevels(&p, at, -1, 0, none) && !R3D_ReadTexturePackLevels(&p, at, 1, 0, none));
    }
    Expect("not there", R3D_FindTexturePackEntry(&p, "textures/brick", true) == -1 && R3D_FindTexturePackEntry(&p, "a", false) == -1 && R3D_FindTexturePackEntry(&p, "zz", true) == -1);
    ReadAll(&p);
    R3D_CloseTexturePack(&p);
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
    R3D_TexturePack p;

    // Cut off: all lengths of the header and the index, steps through the levels; and longer than it was
    int cuts = 0;
    for (size_t n = 0; n < size; n += n < 80 || n >= (size_t)indexAt - 1 ? 1 : 997) {
        WriteFile(damaged, good, n);
        const char *wrong = R3D_OpenTexturePack(&p, damaged);
        Expect("a pack that is cut off is refused", wrong != NULL);
        R3D_CloseTexturePack(&p);
        cuts++;
    }
    memcpy(bad, good, size);
    memset(bad + size, 0, 64);
    WriteFile(damaged, bad, size + 64);
    Expect("a pack with bytes behind it is refused", R3D_OpenTexturePack(&p, damaged) != NULL);

    // Cut off, with a size, an index place and a hash that agree with it
    for (size_t n = (size_t)indexAt; n < size; n++) {
        memcpy(bad, good, n);
        unsigned long long s = n;
        memcpy(bad + 16, &s, 8);
        PutHashRight(bad, n);
        WriteFile(damaged, bad, n);
        Expect("an index that is cut off is refused", R3D_OpenTexturePack(&p, damaged) != NULL);
        R3D_CloseTexturePack(&p);
    }

    // Every byte of the header and the index changed in several ways
    static const unsigned char FLIPS[] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0xff };
    int flips = 0, opened = 0;
    for (size_t i = 0; i < size; i = i + 1 == 64 ? (size_t)indexAt : i + 1)
        for (size_t k = 0; k < sizeof(FLIPS); k++) {
            memcpy(bad, good, size);
            bad[i] ^= FLIPS[k];
            WriteFile(damaged, bad, size);
            Expect("a changed byte in the header or index is noticed", R3D_OpenTexturePack(&p, damaged) != NULL);
            R3D_CloseTexturePack(&p);
            PutHashRight(bad, size);
            WriteFile(damaged, bad, size);
            if (!R3D_OpenTexturePack(&p, damaged)) {       // (a hash, a name, a flag, a format: any value is one)
                ReadAll(&p);
                opened++;
            }
            R3D_CloseTexturePack(&p);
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
                if (!R3D_OpenTexturePack(&p, damaged)) ReadAll(&p);
                R3D_CloseTexturePack(&p);
                flips++;
            }
    printf("%d lengths, %d changes (%d single ones readable with a right hash)\n", cuts, flips, opened);
    remove(damaged);
    free(good);
    free(bad);
}

// A pack of version 1: one without data entries is read, one with them is refused
static void Version1(const char *path)
{
    size_t size;
    unsigned char *b = ReadFile(path, &size);
    const unsigned int one = 1;
    R3D_TexturePack p;
    R3D_TexturePackWriter w;
    memcpy(b + 8, &one, 4);
    PutHashRight(b, size);
    WriteFile(At("v1.mapt"), b, size);
    Expect("version 1 has no data entries", R3D_OpenTexturePack(&p, At("v1.mapt")) != NULL);
    free(b);
    unsigned char texel[16] = { 7 };
    R3D_BeginTexturePack(&w, At("v1.mapt"));
    R3D_AddTexturePackLevels(&w, &(R3D_TexturePackEntry){ .key = "x", .width = 1, .height = 1, .levels = 1 }, texel);
    Expect("written", !R3D_EndTexturePack(&w, true));
    // (its index record without the stamp: the last of 48 bytes, here behind one texture of 16)
    b = ReadFile(At("v1.mapt"), &size);
    memcpy(b + 8, &one, 4);
    memmove(b + 64 + 16 + 40, b + 64 + 16 + 48, size - (64 + 16 + 48));
    unsigned long long shorter = size -= 8;
    memcpy(b + 16, &shorter, 8);
    PutHashRight(b, size);
    WriteFile(At("v1.mapt"), b, size);
    Expect("version 1 is read", !R3D_OpenTexturePack(&p, At("v1.mapt")) && p.count == 1);
    ReadAll(&p);
    R3D_CloseTexturePack(&p);
    free(b);
}

// A model file's levels: stored by ModelLodStore, read by R3D_PrepareMesh
static void Levels(void)
{
    R3D_Vertex verts[6] = { 0 };
    for (int i = 0; i < 6; i++) verts[i].position = (Vector3){ (float)i, (float)(i * i), 1.0f };
    uint32_t full[12] = { 0, 1, 2, 1, 2, 3, 2, 3, 4, 3, 4, 5 }, half[6] = { 0, 2, 4, 1, 3, 5 }, least[3] = { 0, 3, 5 }, other[3] = { 5, 4, 3 };
    R3D_MeshData md[3] = { { .vertices = verts, .indices = full, .vertexCount = 6, .indexCount = 12 },
                           { .vertices = verts, .indices = full, .vertexCount = 6, .indexCount = 9 },
                           { .vertices = verts, .indices = full, .vertexCount = 6, .indexCount = 3 } };
    // (the first mesh has more indices in a level than the last has at all: stepping over it is no damage)
    R3D_PreparedMesh made[3] = { { .mesh = 0, .levels = 2, .uvDensity = 0.5f, .level = { { half, 6, 0.25f }, { least, 3, 0.75f } } },
                                 { .mesh = 1, .levels = 0, .uvDensity = 2.0f },
                                 { .mesh = 2, .levels = 1, .uvDensity = 3.0f, .level = { { other, 3, 1.5f } } } };
    LodJob jobs[3] = { 0 };
    for (int j = 0; j < 3; j++) {
        R3D_PreparedMesh anew = R3D_PrepareMesh(&md[j], j, NULL, 0, true);
        Expect("made anew", !anew.stored && anew.hash != 0);
        made[j].hash = anew.hash;
        R3D_UnloadPreparedMesh(&anew);
        jobs[j].made = made[j];
    }
    MS_ModelFile file = { .path = "m.glb" };
    SceneData d = { .modelFiles = &file, .modelFileCount = 1 };
    struct PackOut out = { 0 };
    Expect("begin", !R3D_BeginTexturePack(&out.w, At("levels.mapt")));
    packOut = &out;
    ModelLodStore(&d, jobs, 3);
    packOut = NULL;
    Expect("levels written", !R3D_EndTexturePack(&out.w, true));

    R3D_TexturePack p;
    Expect("levels' pack", !R3D_OpenTexturePack(&p, At("levels.mapt")) && p.count == 1);
    int e = R3D_FindTexturePackEntry(&p, "m.glb|levels", false);
    if (e != 0) { Expect("levels found", false); return; }
    size_t size = p.entries[0].dataSize;
    uint32_t *good = malloc(size);
    Expect("levels read", R3D_ReadTexturePackData(&p, 0, good));
    R3D_CloseTexturePack(&p);
    for (int j = 0; j < 3; j++) {
        R3D_PreparedMesh M = R3D_PrepareMesh(&md[j], j, good, size, false);
        Expect("a mesh's levels are found", M.stored && M.levels == made[j].levels && M.uvDensity == made[j].uvDensity);
        for (int k = 0; M.stored && k < M.levels && k < made[j].levels; k++)
            Expect("and are as they were", M.level[k].indexCount == made[j].level[k].indexCount && M.level[k].error == made[j].level[k].error &&
                   memcmp(M.level[k].indices, made[j].level[k].indices, 4 * (size_t)M.level[k].indexCount) == 0);
        R3D_UnloadPreparedMesh(&M);
    }
    R3D_PreparedMesh missing = R3D_PrepareMesh(&md[0], 7, good, size, true);
    full[4] = 0;
    R3D_PreparedMesh changed = R3D_PrepareMesh(&md[0], 0, good, size, true);
    Expect("another mesh: not used", !changed.stored && !missing.stored && changed.hash != made[0].hash);
    R3D_UnloadPreparedMesh(&changed);
    R3D_UnloadPreparedMesh(&missing);
    full[4] = 2;

    // Cut off at every number, and every number changed: nothing outside the data or the vertices
    static const uint32_t NUMBERS[] = { 0, 1, 3, 6, 7, 0x7fffffffu, 0x80000000u, 0xfffffffdu, 0xffffffffu };
    for (size_t i = 0; i < size / 4; i++)
        for (size_t k = 0; k <= sizeof(NUMBERS) / sizeof(NUMBERS[0]); k++) {
            size_t n = k == 0 ? 4 * i : size;
            uint32_t *b = malloc(n > 0 ? n : 1);        // (its own size, so that ASan sees a read behind it)
            memcpy(b, good, n);
            if (k > 0) b[i] = NUMBERS[k - 1];
            for (int j = 0; j < 3; j++) {
                R3D_PreparedMesh M = R3D_PrepareMesh(&md[j], j, b, n, false);
                bool inside = true;
                for (int l = 0; l < M.levels; l++)
                    for (int v = 0; v < M.level[l].indexCount; v++) inside = inside && M.level[l].indices[v] < 6;
                Expect("only the mesh's vertices", inside);
                R3D_UnloadPreparedMesh(&M);
            }
            free(b);
        }
    free(good);
}

// What the writer refuses, and that nothing is left of a pack given up; an older one stays
static void Writer(const char *path)
{
    size_t before, after;
    unsigned char *old = ReadFile(path, &before), texel[16] = { 0 };
    R3D_TexturePackWriter w;
    R3D_TexturePackEntry e = { .key = "x", .width = 1, .height = 1, .levels = 1 };
    R3D_BeginTexturePack(&w, path);
    Expect("add one", !R3D_AddTexturePackLevels(&w, &e, texel));
    Expect("one twice is refused", R3D_AddTexturePackLevels(&w, &e, texel) != NULL);
    Expect("the error stays", R3D_EndTexturePack(&w, true) != NULL);
    R3D_BeginTexturePack(&w, At("none.mapt"));
    Expect("no empty data", R3D_AddTexturePackData(&w, "x", texel, 0) != NULL);
    R3D_EndTexturePack(&w, false);
    char partial[1300];
    snprintf(partial, sizeof(partial), "%s.partial", path);
    FILE *f = fopen(partial, "rb");
    Expect("no partial file is left", f == NULL);
    if (f) fclose(f);
    unsigned char *now = ReadFile(path, &after);
    Expect("the older pack is as it was", before == after && memcmp(old, now, before) == 0);
    free(old);
    free(now);
    Expect("a folder that isn't there", R3D_BeginTexturePack(&w, At("none/x.mapt")) != NULL);
    R3D_EndTexturePack(&w, false);
    R3D_TexturePack p;
    Expect("a pack that isn't there", R3D_OpenTexturePack(&p, At("none.mapt")) != NULL);
    // An empty pack is one
    Expect("empty", !R3D_BeginTexturePack(&w, At("empty.mapt")) && !R3D_EndTexturePack(&w, true));
    Expect("empty, read", !R3D_OpenTexturePack(&p, At("empty.mapt")) && p.count == 0 && R3D_FindTexturePackEntry(&p, "a", true) == -1);
    R3D_CloseTexturePack(&p);
}

// The runtime: is the entry with this key used, for the files that are there now?
static int filesRead;          // ... and how many files that took reading
static bool Used(SceneData *d, const char *key)
{
    // (a fresh pack each time, as a load has it)
    struct TexturePack T = { 0 };
    if (R3D_OpenTexturePack(&T.file, At("sources.mapt"))) return false;
    T.use = calloc((size_t)T.file.count, sizeof(PackUse));
    int e = R3D_FindTexturePackEntry(&T.file, key, true);
    d->pack = &T;
    if (e >= 0) PackCheck(d, &e, 1);
    bool used = e >= 0 && T.use[e].usable == 1;
    d->pack = NULL;
    filesRead = 0;
    for (int i = 0; i < T.sourceCount; i++) filesRead += T.sources[i].read;
    for (int i = 0; i < T.sourceCount; i++) free(T.sources[i].path);
    free(T.sources);
    free(T.use);
    R3D_CloseTexturePack(&T.file);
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
    R3D_TexturePackWriter w;
    R3D_BeginTexturePack(&w, At("sources.mapt"));
    struct TexturePack made = { 0 };
    for (int k = 0; k < 4; k++) {
        PackUse U = { 0 }, *use = &U;
        R3D_TexturePackEntry e = { .key = KEYS[k], .isColor = true, .width = 1, .height = 1, .levels = 1 };
        unsigned char texel[16] = { 0 };
        Expect("sources", PackSourcesOf(&made, d.root, KEYS[k], &U) && PackReadSources(&made, &use, 1, true) &&
               PackSum(&made, &U, &e.sourceSize, &e.sourceHash));
        e.sourceStamp = PackStamp(&made, &U);
        Expect("how many sources", U.sourceCount == (k == 1 ? 2 : 1));
        Expect("their size", e.sourceSize == (unsigned long long)(k == 1 ? 11 : k == 2 ? 26 : 12));
        R3D_AddTexturePackLevels(&w, &e, texel);
    }
    Expect("sources written", !R3D_EndTexturePack(&w, true));
    Expect("a file is a source once", made.sourceCount == 4);
    for (int i = 0; i < made.sourceCount; i++) free(made.sources[i].path);
    free(made.sources);

    for (int k = 0; k < 4; k++) Expect("unchanged: used, without reading the files", Used(&d, KEYS[k]) && filesRead == 0);
    Expect("not in the pack: not used", !Used(&d, "other.png"));
    WriteFile(At("wall.png"), "wall pictures", 13);
    Expect("another size: not used", !Used(&d, KEYS[0]) && !Used(&d, KEYS[3]));
    Expect("the others still are", Used(&d, KEYS[1]) && Used(&d, KEYS[2]));
    WriteFile(At("wall.png"), "Wall picture", 12);
    Expect("the same size, other bytes: not used", !Used(&d, KEYS[0]) && !Used(&d, KEYS[3]));
    WriteFile(At("wall.png"), "wall picture", 12);
    Expect("back as it was: used, by its bytes", Used(&d, KEYS[0]) && filesRead == 1 && Used(&d, KEYS[3]));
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
    Version1(path);
    Levels();
    Writer(path);
    Sources();
    printf(fails ? "texpack: %d of %d checks FAILED\n" : "texpack: %d failed, %d checks: OK\n", fails, checks);
    return fails ? 1 : 0;
}
