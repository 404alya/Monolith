// The sun's shadow maps (docs/architecture.md 7, `./build.sh test sunshadow`): pairs of hidden shots of
// build/linux/monolith that must be the same file, byte for byte:
// - a setting changed while running (the compact layout on and off, the sun shadow off and on) against the
//   same setting from the start: the maps are freed and loaded again;
// - a switch between variations with other suns, in both cache modes, in the compact layout;
// - the compact layout against two tiles per cascade on a level smaller than the cascades, where the far map
//   ends inside the blend band (a dark line there before the band faded each map over its own edge);
// - the same with a movable unit posed where the far map doesn't reach: the last cascade needs its own tile.
// Needs ./build.sh first.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    const char *what, *package, *view;
    const char *a[8], *b[8];        // the flags of the two runs, NULL-terminated
} Pair;

#define SET "--settings-set"
#define CHANGE "--settings-change"
static const Pair PAIRS[] = {
    { "compact switched on", "models", "1", { SET, "shadow_compact=on" }, { SET, "shadow_compact=off", CHANGE, "shadow_compact=on" } },
    { "compact switched off", "models", "1", { NULL }, { SET, "shadow_compact=on", CHANGE, "shadow_compact=off" } },
    { "sun shadow switched off", "models", "1", { SET, "sun_shadow=off" }, { CHANGE, "sun_shadow=off" } },
    { "sun shadow switched on", "models", "1", { SET, "shadow_compact=on" },
      { SET, "shadow_compact=on", SET, "sun_shadow=off", CHANGE, "sun_shadow=on" } },
    { "another sun, kept caches", "variations", "1", { SET, "shadow_compact=on", "--variation", "winter" },
      { SET, "shadow_compact=on", "--switch-variation", "winter", "--variation-caches", "kept" } },
    { "another sun, redrawn caches", "variations", "1", { SET, "shadow_compact=on", "--variation", "winter" },
      { SET, "shadow_compact=on", "--switch-variation", "winter", "--variation-caches", "redraw" } },
    { "there and back, kept caches", "variations", "1", { SET, "shadow_compact=on" },
      { SET, "shadow_compact=on", "--variation-caches", "kept", "--switch-variation", "winter@8", "--switch-variation", "0@16" } },
    { "a level smaller than the cascades", "rotated", "1", { SET, "shadow_compact=off" }, { SET, "shadow_compact=on" } },
    { "a unit outside the far map", "sun-far", "1", { "--pose", "arm", "180", SET, "shadow_compact=off" },
      { "--pose", "arm", "180", SET, "shadow_compact=on" } },
};

static bool Shot(const char *root, const char *file, const Pair *p, const char *const *flags)
{
    char monolith[1100], package[1100], log[1300];
    snprintf(monolith, sizeof(monolith), "%s/build/linux/monolith", root);
    snprintf(package, sizeof(package), "%s/tests/%s", root, p->package);
    snprintf(log, sizeof(log), "%s.log", file);
    const char *argv[24] = { monolith, "--no-settings", "--map", package, "--view", p->view, "--shot", file };
    int n = 8;
    for (int i = 0; i < 8 && flags[i]; i++) argv[n++] = flags[i];
    unlink(file);       // (a picture of an earlier run must not pass for this one)
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        if (!freopen(log, "w", stdout) || dup2(fileno(stdout), 2) < 0) _exit(127);
        execv(monolith, (char *const *)argv);
        _exit(127);
    }
    int status;
    return waitpid(pid, &status, 0) >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool SameFile(const char *a, const char *b)
{
    FILE *x = fopen(a, "rb"), *y = fopen(b, "rb");
    bool same = x && y;
    for (int c = 0; same && c != EOF;) {
        c = fgetc(x);
        same = c == fgetc(y);
    }
    if (x) fclose(x);
    if (y) fclose(y);
    return same;
}

// args: the repo root, the output folder
int main(int argc, char **argv)
{
    if (argc != 3) { printf("usage: sunshadow_test <repo root> <output folder>\n"); return 2; }
    int fails = 0, count = (int)(sizeof(PAIRS) / sizeof(PAIRS[0]));
    for (int i = 0; i < count; i++) {
        char a[1200], b[1200];
        snprintf(a, sizeof(a), "%s/%d-a.png", argv[2], i);
        snprintf(b, sizeof(b), "%s/%d-b.png", argv[2], i);
        const char *why = !Shot(argv[1], a, &PAIRS[i], PAIRS[i].a) || !Shot(argv[1], b, &PAIRS[i], PAIRS[i].b)
                        ? "monolith failed" : !SameFile(a, b) ? "the pictures differ" : NULL;
        if (why) { printf("FAIL %s: %s (%s, %s)\n", PAIRS[i].what, why, a, b); fails++; }
    }
    printf("sunshadow: %d of %d pairs equal\n", count - fails, count);
    return fails > 0;
}
