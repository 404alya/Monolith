// Switching variations at run time (docs/variations.md 10, `./build.sh test variations`): tests/variations
// loaded with build/linux/monolith (hidden windows: --shot, the dumps) in every pair the switch must not
// tell apart: a variation switched to from 0 against the same variation loaded directly, a switch back
// to 0, a switch with a turned group and the movable door, a group's and an entity's variation (and mix
// materials) against the mix flattened (--flatten-group / --flatten-entity) and loaded plainly. Each pair:
// the box, scene, entity (implicit keys of varied lines masked) and collision dumps equal and every
// viewpoint's shot 0 px apart, in both build modes (prebuild, on-switch) and both cache modes (kept,
// redraw). Needs ./build.sh first.
#include "monolith_scene.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static char root[1024], out[1024], monolith[1100], pkg[1100];
static int fails, pairs, views;

// Runs prog with args (NULL-terminated, at most 60) into log (NULL: /dev/null); the exit status (-1: not run)
static int Run(const char *prog, const char *log, const char *const *args)
{
    const char *argv[64];
    int n = 0;
    argv[n++] = prog;
    for (int i = 0; args[i] && n < 62; i++) argv[n++] = args[i];
    argv[n] = NULL;
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        FILE *f = freopen(log ? log : "/dev/null", "w", stdout);
        if (!f || dup2(fileno(stdout), 2) < 0) _exit(127);
        execv(prog, (char *const *)argv);
        _exit(127);
    }
    int status;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// The dumps and shots of one run of the package (args: the run's flags, NULL-terminated) into out/<tag>/
static bool Capture(const char *tag, const char *const *args)
{
    char dir[1200];
    snprintf(dir, sizeof(dir), "%s/%s", out, tag);
    const char *mk[] = { "-p", dir, NULL };
    Run("/usr/bin/mkdir", NULL, mk);
    static const char *const DUMPS[][2] = {
        { "--dump-boxes", "boxes" }, { "--dump-scene", "scene" }, { "--dump-entities", "entities" }, { "--dump-collision", "collision" },
    };
    bool ok = true;
    for (int k = 0; k < 4 + views; k++) {
        const char *a[64];
        int n = 0;
        for (int i = 0; args[i] && n < 56; i++) a[n++] = args[i];
        char file[1300], log[1300], view[16];
        if (k < 4) {
            snprintf(file, sizeof(file), "%s/%s", dir, DUMPS[k][1]);
            a[n++] = DUMPS[k][0];
            a[n++] = file;
        } else {
            snprintf(file, sizeof(file), "%s/v%d.png", dir, k - 3);
            snprintf(view, sizeof(view), "%d", k - 3);
            a[n++] = "--shot";
            a[n++] = file;
            a[n++] = "--view";
            a[n++] = view;
        }
        a[n] = NULL;
        snprintf(log, sizeof(log), "%s.log", file);
        if (Run(monolith, log, a) != 0) {
            printf("FAIL %s: monolith exited with an error (%s)\n", tag, log);
            ok = false;
        }
    }
    return ok;
}

// A text file's lines in a heap buffer (NULL: unreadable)
static char *ReadText(const char *path, long *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)*size + 1);
    if (b && fread(b, 1, (size_t)*size, f) != (size_t)*size) { free(b); b = NULL; }
    if (b) b[*size] = '\0';
    fclose(f);
    return b;
}

// A dump line as compared: the `map "<path>"` line dropped (NULL), an implicit key marked `~` masked (in
// both lines: masked in either), a mix material's line number masked
static void Normalise(char *l, bool masked)
{
    char *id = strstr(l, " id ");
    if (masked && id) {
        char *p = id + 4;
        if (*p == '~') memmove(p, p + 1, strlen(p));
        for (int k = 0; k < 8 && p[k]; k++) p[k] = 'X';
    }
    if (strncmp(l, "material ", 9) == 0 && strstr(l, " (")) {
        char *ln = strstr(l, " line ");
        if (ln) {
            char *e = ln + 6;
            while (*e && *e != ' ') e++;
            memmove(ln + 7, e, strlen(e) + 1);
            ln[6] = '?';
        }
    }
}

static bool SameText(const char *a, const char *b, const char *what)
{
    long na, nb;
    char *x = ReadText(a, &na), *y = ReadText(b, &nb);
    bool same = x && y;
    char *sx = NULL, *sy = NULL;
    char *lx = x ? strtok_r(x, "\n", &sx) : NULL, *ly = y ? strtok_r(y, "\n", &sy) : NULL;
    while (same && (lx || ly)) {
        if (lx && strncmp(lx, "map \"", 5) == 0) { lx = strtok_r(NULL, "\n", &sx); continue; }
        if (ly && strncmp(ly, "map \"", 5) == 0) { ly = strtok_r(NULL, "\n", &sy); continue; }
        if (!lx || !ly) { same = false; break; }
        bool masked = strstr(lx, " id ~") || strstr(ly, " id ~");
        Normalise(lx, masked);
        Normalise(ly, masked);
        if (strcmp(lx, ly) != 0) {
            printf("  %s differs:\n    %.300s\n    %.300s\n", what, lx, ly);
            same = false;
        }
        lx = strtok_r(NULL, "\n", &sx);
        ly = strtok_r(NULL, "\n", &sy);
    }
    if (!x || !y) printf("  %s: missing\n", what);
    free(x);
    free(y);
    return same;
}

// Pixels that differ between two shots (-1: unreadable or another size)
static long PixelsApart(const char *a, const char *b)
{
    Image x = LoadImage(a), y = LoadImage(b);
    long diff = -1;
    if (x.data && y.data && x.width == y.width && x.height == y.height) {
        ImageFormat(&x, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        ImageFormat(&y, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        const unsigned char *p = x.data, *q = y.data;
        diff = 0;
        for (long i = 0; i < (long)x.width * x.height; i++) diff += memcmp(p + 4 * i, q + 4 * i, 4) != 0;
    }
    UnloadImage(x);
    UnloadImage(y);
    return diff;
}

// Compares two captures: every dump equal, every shot 0 px apart
static void Pair(const char *what, const char *a, const char *b)
{
    pairs++;
    bool ok = true;
    static const char *const FILES[] = { "boxes", "scene", "entities", "collision" };
    for (int k = 0; k < 4; k++) {
        char x[1300], y[1300];
        snprintf(x, sizeof(x), "%s/%s/%s", out, a, FILES[k]);
        snprintf(y, sizeof(y), "%s/%s/%s", out, b, FILES[k]);
        ok = SameText(x, y, FILES[k]) && ok;
    }
    for (int v = 1; v <= views; v++) {
        char x[1300], y[1300];
        snprintf(x, sizeof(x), "%s/%s/v%d.png", out, a, v);
        snprintf(y, sizeof(y), "%s/%s/v%d.png", out, b, v);
        long d = PixelsApart(x, y);
        if (d != 0) { printf("  view %d: %ld px apart\n", v, d); ok = false; }
    }
    if (!ok) fails++;
    printf("%s %s: %s vs %s\n", ok ? "ok  " : "FAIL", what, a, b);
}

// A copy of the package with a mix flattened into it (flags: the --flatten-* flags, NULL-terminated)
static bool Flatten(const char *dir, const char *const *flags)
{
    char to[1300], map[1300];
    snprintf(to, sizeof(to), "%s/%s", out, dir);
    snprintf(map, sizeof(map), "%s/variations.map", to);
    const char *cp[] = { "-aT", pkg, to, NULL };        // (over an earlier run's copy)
    if (Run("/usr/bin/cp", NULL, cp) != 0) return false;
    const char *a[32];
    int n = 0;
    a[n++] = "--map";
    a[n++] = pkg;
    for (int i = 0; flags[i]; i++) a[n++] = flags[i];
    a[n++] = "--out";
    a[n++] = map;
    a[n] = NULL;
    char log[1300];
    snprintf(log, sizeof(log), "%s.log", to);
    if (Run(monolith, log, a) != 0) { printf("FAIL flatten %s (%s)\n", dir, log); fails++; return false; }
    return true;
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: variations_test <repo root> <scratch folder>\n"); return 2; }
    SetTraceLogLevel(LOG_ERROR);
    snprintf(root, sizeof(root), "%s", argv[1]);
    snprintf(out, sizeof(out), "%s", argv[2]);
    snprintf(monolith, sizeof(monolith), "%s/build/linux/monolith", root);
    snprintf(pkg, sizeof(pkg), "%s/tests/variations", root);
    if (access(monolith, X_OK) != 0) { printf("FAIL %s is not built (./build.sh)\n", monolith); return 1; }
    MS_Scene *s = MS_Load(pkg, &(MS_LoadOptions){ .noGpu = true });
    if (!s) { printf("FAIL %s does not load: %s\n", pkg, MS_LastError()); return 1; }
    views = s->viewpointCount;
    int count = MS_VariationCount(s);
    MS_Unload(s);
    MS_ClearError();

    // The references: each variation loaded directly, and the mixes flattened
    char tag[64], v[16], at[32], at2[32];
    for (int k = 0; k < count; k++) {
        snprintf(tag, sizeof(tag), "direct%d", k);
        snprintf(v, sizeof(v), "%d", k);
        Capture(tag, (const char *[]){ "--map", pkg, "--variation", v, NULL });
    }
    Capture("direct1-pose", (const char *[]){ "--map", pkg, "--variation", "1", "--pose", "camp", "30", "--pose", "21:0", "45", NULL });
    char flatGroup[1200], flatTrees[1200], flatEntity[1200];
    snprintf(flatGroup, sizeof(flatGroup), "%s/flat-group/variations.map", out);
    snprintf(flatTrees, sizeof(flatTrees), "%s/flat-trees/variations.map", out);
    snprintf(flatEntity, sizeof(flatEntity), "%s/flat-entity/variations.map", out);
    if (Flatten("flat-group", (const char *[]){ "--flatten-variation", "0", "--flatten-group", "camp", "winter", NULL }))
        Capture("plain-group", (const char *[]){ "--map", flatGroup, "--variation", "0", NULL });
    if (Flatten("flat-trees", (const char *[]){ "--flatten-variation", "night", "--flatten-group", "trees", "thaw", NULL }))
        Capture("plain-trees", (const char *[]){ "--map", flatTrees, "--variation", "0", NULL });
    if (Flatten("flat-entity", (const char *[]){ "--flatten-variation", "winter", "--flatten-entity", "41:0", "night", NULL }))
        Capture("plain-entity", (const char *[]){ "--map", flatEntity, "--variation", "0", NULL });

    // Per mode: the switches and the mixes against them
    static const char *const BUILD[] = { "prebuild", "on-switch" }, *const CACHES[] = { "kept", "redraw" };
    for (int b = 0; b < 2; b++)
        for (int c = 0; c < 2; c++) {
            const char *mode[] = { "--variation-build", BUILD[b], "--variation-caches", CACHES[c] };
            char m[64], a[96];
            snprintf(m, sizeof(m), "%s-%s", BUILD[b], CACHES[c]);
            for (int k = 1; k < count; k++) {
                snprintf(at, sizeof(at), "%d@10", k);
                snprintf(a, sizeof(a), "switch%d-%s", k, m);
                Capture(a, (const char *[]){ "--map", pkg, mode[0], mode[1], mode[2], mode[3], "--switch-variation", at, NULL });
                snprintf(tag, sizeof(tag), "direct%d", k);
                Pair("switch from 0", tag, a);
            }
            snprintf(at, sizeof(at), "%d@5", count - 1);
            snprintf(at2, sizeof(at2), "0@12");
            snprintf(a, sizeof(a), "back-%s", m);
            Capture(a, (const char *[]){ "--map", pkg, mode[0], mode[1], mode[2], mode[3], "--switch-variation", at,
                                         "--switch-variation", at2, NULL });
            Pair("switch back to 0", "direct0", a);
            snprintf(a, sizeof(a), "pose-%s", m);
            Capture(a, (const char *[]){ "--map", pkg, mode[0], mode[1], mode[2], mode[3], "--pose", "camp", "30", "--pose", "21:0",
                                         "45", "--switch-variation", "1@10", NULL });
            Pair("switch with a turned group and the door", "direct1-pose", a);
            snprintf(a, sizeof(a), "group-%s", m);
            Capture(a, (const char *[]){ "--map", pkg, mode[0], mode[1], mode[2], mode[3], "--group-variation", "camp", "winter", NULL });
            Pair("group variation", "plain-group", a);
            snprintf(a, sizeof(a), "trees-%s", m);
            Capture(a, (const char *[]){ "--map", pkg, mode[0], mode[1], mode[2], mode[3], "--switch-variation", "night@8",
                                         "--group-variation", "trees", "thaw", NULL });
            Pair("group variation with mix materials, then the map switched", "plain-trees", a);
            snprintf(a, sizeof(a), "entity-%s", m);
            Capture(a, (const char *[]){ "--map", pkg, mode[0], mode[1], mode[2], mode[3], "--entity-variation", "41:0", "night",
                                         "--switch-variation", "winter@10", NULL });
            Pair("entity variation, then the map switched", "plain-entity", a);
        }
    printf("%s: %d pairs, %d failures\n", fails ? "FAILED" : "PASSED", pairs, fails);
    MS_ClearError();
    return fails ? 1 : 0;
}
