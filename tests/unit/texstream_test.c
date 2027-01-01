// `./build.sh test texstream`: which levels of its textures a scene needs (runtime/monolith_texstream.c), without a
// window or files: the level by distance, texel density and picture; the order of the loads; users and textures that
// are kept whole; the limit; nothing going back and forth at a border; reads that fail; an empty scene; and random
// scenes against a plain search over all users. Runs under ASan + UBSan.
// Reference: docs/code/monolith_texstream.md
#include "monolith_texstream.h"
#include "raymath.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int fails, checks;

static void Expect(const char *what, bool ok)
{
    checks++;
    if (ok) return;
    printf("FAIL %s\n", what);
    fails++;
}

static void ExpectInt(const char *what, int got, int want)
{
    checks++;
    if (got == want) return;
    printf("FAIL %s: %d, wanted %d\n", what, got, want);
    fails++;
}

// 512 pixels per metre at 1 m; a texture of 512 texels per metre then has level log2(distance - TXS_AHEAD)
static TXS_Camera CameraAt(float x) { return (TXS_Camera){ .position = { x, 0, 0 }, .forward = { 1, 0, 0 }, .pixels = 512.0f }; }

static BoundingBox BoxAt(float x) { return (BoundingBox){ { x, -1, -1 }, { x + 1, 1, 1 } }; }

// Everything TXS_Next says, until there is nothing more; the number of changes
static int Settle(TXS_Stream *s, TXS_Camera c)
{
    TXS_Change change;
    int n = 0;
    TXS_Look(s, &c, true);
    while (n < 10000 && TXS_Next(s, true, &change)) n++;
    Expect("settling ends", n < 10000);
    ExpectInt("nothing pending once settled", TXS_Pending(s), 0);
    return n;
}

static double Held(const TXS_Stream *s)
{
    double bytes = 0.0;
    for (int i = 0; i < s->textureCount; i++) bytes += TXS_Bytes(&s->textures[i], s->textures[i].first);
    return bytes;
}

static void TestTop(void)
{
    ExpectInt("top of 1024", TXS_Top(1024, 1024, 11), 4);
    ExpectInt("top of 64", TXS_Top(64, 64, 7), 0);
    ExpectInt("top of 2048 x 256", TXS_Top(2048, 256, 12), 5);
    ExpectInt("top of 1000 x 1000 (halved exactly three times)", TXS_Top(1000, 1000, 10), 3);
    ExpectInt("top of an odd size", TXS_Top(1023, 1024, 11), 0);
    ExpectInt("top of a texture with one level", TXS_Top(1024, 1024, 1), 0);
    ExpectInt("top of 4096 x 4", TXS_Top(4096, 4, 13), 2);
}

static void TestLevels(void)
{
    static const struct { float distance; int level; } AT[] = {
        { 0, 0 }, { 5, 0 }, { 8, 0 }, { 9.9f, 0 }, { 10.1f, 1 }, { 11.9f, 1 }, { 12.1f, 2 }, { 23.9f, 3 }, { 24.1f, 4 }, { 9000, 4 },
    };
    for (size_t i = 0; i < sizeof(AT) / sizeof(AT[0]); i++) {
        TXS_Stream s = { .limit = INFINITY };
        int t = TXS_AddTexture(&s, 1024, 1024, 11, 4);
        TXS_AddUser(&s, t, BoxAt(AT[i].distance), 512.0f);
        Settle(&s, CameraAt(0));
        ExpectInt("level by distance", s.textures[t].first, AT[i].level);
        TXS_Free(&s);
    }
    // The user that wants the most decides; one without a known density wants all, at any distance; none: the smallest
    TXS_Stream s = { .limit = INFINITY };
    int a = TXS_AddTexture(&s, 1024, 1024, 11, 4), b = TXS_AddTexture(&s, 1024, 1024, 11, 4), c = TXS_AddTexture(&s, 1024, 1024, 11, 0);
    TXS_AddUser(&s, a, BoxAt(500), 512.0f);
    TXS_AddUser(&s, a, BoxAt(13), 256.0f);      // (5 m x 256 / 512: level 1.3)
    TXS_AddUser(&s, a, BoxAt(20), 512.0f);
    TXS_AddUser(&s, b, BoxAt(5000), 0.0f);
    TXS_Camera flat = CameraAt(0);
    Settle(&s, flat);
    ExpectInt("the finest of several users", s.textures[a].first, 1);
    ExpectInt("an unknown density", s.textures[b].first, 0);
    ExpectInt("no user", s.textures[c].first, 4);
    Expect("held is the sum", fabs(s.held - Held(&s)) < 0.5);
    flat.flat = true;
    flat.pixels = 100.0f;       // (log2(256 / 100) = 1.4, 512: 2.4)
    s.textures[a].first = 4;
    Settle(&s, flat);
    ExpectInt("an orthographic picture", s.textures[a].first, 1);
    TXS_Free(&s);
}

static void TestOrder(void)
{
    TXS_Stream s = { .limit = INFINITY };
    int t[6];
    for (int i = 0; i < 6; i++) t[i] = TXS_AddTexture(&s, 1024, 1024, 11, i == 5 ? 0 : 4);
    TXS_AddUser(&s, t[0], BoxAt(-10.5f), 512.0f);       // behind, 9.5 m: level 0
    TXS_AddUser(&s, t[1], BoxAt(9.5f), 512.0f);         // ahead, 9.5 m: level 0
    TXS_AddUser(&s, t[2], BoxAt(8.5f), 512.0f);         // ahead, nearer: level 0
    TXS_AddUser(&s, t[3], BoxAt(13), 512.0f);           // level 2
    TXS_AddUser(&s, t[4], BoxAt(9000), 1.0f);
    TXS_KeepWhole(&s, t[4], 1);
    TXS_Camera c = CameraAt(0);
    TXS_Change change;
    Expect("nothing before the first round", !TXS_Next(&s, true, &change));
    Expect("a round over few users", TXS_Look(&s, &c, false));
    ExpectInt("pending", TXS_Pending(&s), 5);
    static const int WANT[][2] = { { 4, 0 }, { 2, 0 }, { 1, 0 }, { 0, 0 }, { 3, 2 }, { 5, 3 } };    // (5: dropped one level late)
    for (int i = 0; i < 6; i++) {
        Expect("a change", TXS_Next(&s, true, &change));
        ExpectInt("order", change.texture, WANT[i][0]);
        ExpectInt("its level", change.first, change.texture == t[5] ? s.textures[t[5]].first : WANT[i][1]);
    }
    ExpectInt("a texture nobody uses", s.textures[t[5]].first, 4);
    TXS_KeepWhole(&s, t[4], -1);
    Settle(&s, c);
    ExpectInt("no longer kept whole (level 4.1: dropped one level late)", s.textures[t[4]].first, 3);
    TXS_Free(&s);
}

// The camera walks back and forth over a border: at most one load, no drop
static void TestBorder(void)
{
    TXS_Stream s = { .limit = INFINITY };
    int t = TXS_AddTexture(&s, 1024, 1024, 11, 4);
    TXS_AddUser(&s, t, BoxAt(100), 512.0f);
    int changes = 0;
    for (int k = 0; k < 200; k++) {
        TXS_Camera c = CameraAt((k & 1) ? 89.5f : 90.5f);       // (10.5 m: level 1; 9.5 m: level 0)
        TXS_Change change;
        TXS_Look(&s, &c, false);
        while (TXS_Next(&s, true, &change)) changes++;
    }
    ExpectInt("changes at a border", changes, 1);
    Settle(&s, CameraAt(88.1f));                                // (11.9 m: still not a full level away)
    ExpectInt("kept until a level later", s.textures[t].first, 0);
    Settle(&s, CameraAt(87.9f));
    ExpectInt("dropped a level later", s.textures[t].first, 1);
    TXS_Free(&s);
}

static void TestLimit(void)
{
    TXS_Stream s = { .limit = INFINITY };
    enum { N = 20 };
    for (int i = 0; i < N; i++) {
        TXS_AddTexture(&s, 1024, 1024, 11, 4);
        TXS_AddUser(&s, i, BoxAt(9.0f + (float)i), 512.0f);
    }
    double least = Held(&s);
    for (double mb = 0.0; mb < 24.0; mb += 0.5) {
        s.limit = mb * 1048576.0;
        Settle(&s, CameraAt(0));
        Expect("under the limit", s.held <= fmax(s.limit, least));
        Expect("held is the sum", fabs(s.held - Held(&s)) < 0.5);
        bool sorted = true;
        for (int i = 1; i < N; i++) sorted = sorted && s.textures[i].first >= s.textures[i - 1].first;
        Expect("the nearer has at least the levels of the farther", sorted);
    }
    // Two places in turn at a limit that holds only one of them: it settles, and going on standing changes nothing
    s.limit = 4.0 * 1048576.0;
    for (int k = 0; k < 10; k++) {
        TXS_Camera c = CameraAt((k & 1) ? 40.0f : 0.0f);
        Settle(&s, c);
        Expect("under the limit after moving", s.held <= s.limit);
        ExpectInt("standing still", Settle(&s, c), 0);
    }
    // Small steps back and forth at the limit: not a load and a drop at each
    int changes = 0;
    for (int k = 0; k < 100; k++) changes += Settle(&s, CameraAt((k & 1) ? 0.05f : 0.0f));
    Expect("little goes back and forth at the limit", changes < 60);
    // Without room, loads that need none still happen, and drops are only made when allowed
    TXS_KeepWhole(&s, N - 1, 1);
    Settle(&s, CameraAt(0));
    ExpectInt("kept whole over any limit", s.textures[N - 1].first, 0);
    TXS_Free(&s);
}

static void TestFailed(void)
{
    TXS_Stream s = { .limit = INFINITY };
    int t = TXS_AddTexture(&s, 1024, 1024, 11, 4);
    TXS_AddUser(&s, t, BoxAt(0), 512.0f);
    TXS_Camera c = CameraAt(0);
    TXS_Change change;
    TXS_Look(&s, &c, true);
    Expect("a load", TXS_Next(&s, true, &change) && change.first == 0);
    TXS_Failed(&s, t, 4);
    ExpectInt("the levels it had", s.textures[t].first, 4);
    Expect("held after a failure", fabs(s.held - Held(&s)) < 0.5);
    ExpectInt("not asked for again", Settle(&s, c), 0);
    TXS_Free(&s);
}

static void TestEmpty(void)
{
    TXS_Stream s = { .limit = 0.0 };
    ExpectInt("an empty scene", Settle(&s, CameraAt(0)), 0);
    TXS_AddTexture(&s, 1, 1, 1, 0);
    ExpectInt("one texel, no limit left", Settle(&s, CameraAt(0)), 0);
    TXS_Free(&s);
}

static float Random(float low, float high) { return low + (high - low) * (float)rand() / (float)RAND_MAX; }

// Random scenes, looked at in slices: what they settle to is what a plain search over the users says
static void TestRandom(void)
{
    srand(7);
    for (int round = 0; round < 60; round++) {
        TXS_Stream s = { .limit = INFINITY };
        int textures = 1 + rand() % 40, users = rand() % 9000;
        for (int i = 0; i < textures; i++) {
            int w = 1 << (rand() % 13), h = rand() % 3 ? w : 1 << (rand() % 13), levels = 1;
            while ((w | h) >> levels) levels++;
            TXS_AddTexture(&s, w, h, levels, rand() % (TXS_Top(w, h, levels) + 1));
        }
        for (int i = 0; i < users; i++) {
            Vector3 p = { Random(-900, 900), Random(-20, 20), Random(-900, 900) };
            TXS_AddUser(&s, rand() % textures, (BoundingBox){ p, { p.x + Random(0, 30), p.y + 3, p.z + 2 } }, Random(1, 900));
        }
        TXS_Camera c = { { Random(-900, 900), 2, Random(-900, 900) }, { 0, 0, 1 }, Random(200, 3000), round % 5 == 0 };
        int calls = 0;
        while (!TXS_Look(&s, &c, false)) calls++;
        ExpectInt("calls of a round", calls, users > 0 ? (users - 1) / TXS_SLICE : 0);
        TXS_Change change;
        while (TXS_Next(&s, true, &change)) {}
        for (int i = 0; i < textures; i++) {
            const TXS_Texture *t = &s.textures[i];
            float finest = INFINITY;
            for (int k = 0; k < users; k++) {
                const TXS_User *u = &s.users[k];
                if (u->texture != i) continue;
                float dx = c.position.x - Clamp(c.position.x, u->bounds.min.x, u->bounds.max.x);
                float dy = c.position.y - Clamp(c.position.y, u->bounds.min.y, u->bounds.max.y);
                float dz = c.position.z - Clamp(c.position.z, u->bounds.min.z, u->bounds.max.z);
                float d = c.flat ? 1.0f : sqrtf(dx * dx + dy * dy + dz * dz);
                finest = fminf(finest, d > 0.0f ? log2f(u->density * d / c.pixels) : -INFINITY);
            }
            // (never too small a picture: the first level isn't above the finest a pixel asks for)
            Expect("enough levels", (float)t->first <= fmaxf(finest, 0.0f) + 0.001f);
            Expect("within the texture", t->first >= 0 && t->first <= t->top);
        }
        TXS_Free(&s);
    }
}

int main(void)
{
    TestTop();
    TestLevels();
    TestOrder();
    TestBorder();
    TestLimit();
    TestFailed();
    TestEmpty();
    TestRandom();
    printf("texstream: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
