// The edit ops on lines with variations and the variation ops (docs/variations.md 8.3, docs/code/mapedit.md
// "Variations"): every case tests/variation-edits/<name>.edits is an edit script run on a fresh copy of
// tests/variations, once with --apply-edits (the files written) and once with --edit-script (live, nothing
// written). Checked per case:
//   1. --apply-edits ends as the case expects (exit 0, or with `# fails: <text>` exit 1 with that text in
//      its output and the files unchanged);
//   2. the files it wrote differ from the package exactly as tests/variation-edits/<name>.diff says (a line
//      diff: `-<line> <old text>` / `+<line> <new text>` per changed file);
//   3. the scene the written files load (--dump-scene-diff, in the variation of `# args:`) equals the
//      scene the live run ends with (--edit-script ... --dump-scene-diff), and the live run wrote nothing.
// One more case, live-twice, compares pictures (LiveTwice).
// `# args: <words>` adds arguments to every run (e.g. --variation winter: the variation on screen).
// VARIATION_EDITS_WRITE=1 writes the .diff files instead of comparing (then read them before committing).
// Usage: variation_edits_test <repo root> <scratch folder>; needs build/linux/monolith.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <glob.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int gFail = 0;

static char *ReadText(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = NULL;
    size_t n = 0, cap = 0;
    for (;;) {
        if (n + 65536 + 1 > cap) {
            cap = (n + 65536 + 1) * 2;
            char *g = realloc(buf, cap);
            if (!g) { free(buf); fclose(f); return NULL; }
            buf = g;
        }
        size_t got = fread(buf + n, 1, 65536, f);
        n += got;
        if (got < 65536) break;
    }
    fclose(f);
    buf[n] = '\0';
    if (len) *len = n;
    return buf;
}

static bool WriteText(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

static bool CopyFile(const char *from, const char *to)
{
    size_t n;
    char *d = ReadText(from, &n);
    bool ok = d && WriteText(to, d, n);
    free(d);
    if (!ok) fprintf(stderr, "variation_edits_test: cannot copy %s to %s\n", from, to);
    return ok;
}

static bool MkdirP(const char *path)
{
    char *p = strdup(path);
    if (!p) return false;
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = '\0';
        if (mkdir(p, 0755) != 0 && errno != EEXIST) { free(p); return false; }
        *s = '/';
    }
    bool ok = mkdir(p, 0755) == 0 || errno == EEXIST;
    free(p);
    return ok;
}

// The package's files (the map texts, the models) into dir/variations (a fresh copy: every file written again)
static bool CopyPackage(const char *root, const char *dir)
{
    char src[4096], dst[4096];
    snprintf(dst, sizeof(dst), "%s/variations/parts", dir);
    if (!MkdirP(dst)) return false;
    snprintf(dst, sizeof(dst), "%s/variations/models", dir);
    if (!MkdirP(dst)) return false;
    const char *files[] = { "variations.map", "parts/camp.map", "MAP.md" };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        snprintf(src, sizeof(src), "%s/tests/variations/%s", root, files[i]);
        snprintf(dst, sizeof(dst), "%s/variations/%s", dir, files[i]);
        if (!CopyFile(src, dst)) return false;
    }
    snprintf(src, sizeof(src), "%s/tests/variations/models", root);
    DIR *d = opendir(src);
    if (!d) return false;
    bool ok = true;
    for (struct dirent *e; ok && (e = readdir(d)); ) {
        if (e->d_name[0] == '.') continue;
        char a[4096], b[4096];
        snprintf(a, sizeof(a), "%s/%s", src, e->d_name);
        snprintf(b, sizeof(b), "%s/variations/models/%s", dir, e->d_name);
        ok = CopyFile(a, b);
    }
    closedir(d);
    return ok;
}

// Runs monolith in folder cwd with args (NULL-terminated), its output into log; its exit status (-1: not run)
static int Run(const char *monolith, const char *cwd, const char *log, char **args)
{
    char *argv[64];
    int n = 0;
    argv[n++] = (char *)monolith;
    for (int i = 0; args[i] && n < 63; i++) argv[n++] = args[i];
    argv[n] = NULL;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (chdir(cwd) != 0) _exit(127);
        FILE *f = freopen(log, "w", stdout);
        if (!f || dup2(fileno(stdout), 2) < 0) _exit(127);
        execv(monolith, argv);
        _exit(127);
    }
    int status;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// The lines of text (in place: '\n' becomes '\0'; a trailing '\r' is kept out); *count of them
static char **Lines(char *text, int *count)
{
    int cap = 64;
    char **v = malloc(sizeof(char *) * (size_t)cap);
    *count = 0;
    for (char *p = text; v && *p; ) {
        if (*count == cap) {
            cap *= 2;
            char **g = realloc(v, sizeof(char *) * (size_t)cap);
            if (!g) { free(v); return NULL; }
            v = g;
        }
        v[(*count)++] = p;
        char *nl = strchr(p, '\n');
        if (!nl) break;
        *nl = '\0';
        if (nl > p && nl[-1] == '\r') nl[-1] = '\0';
        p = nl + 1;
    }
    return v;
}

// A line diff of a against b (the longest common subsequence), appended to *out: "-<line> <text>" for a
// line only a has, "+<line> <text>" for one only b has (1-based numbers of their own file)
static void Diff(char **a, int na, char **b, int nb, char **out, size_t *len)
{
    int *L = calloc((size_t)(na + 1) * (size_t)(nb + 1), sizeof(int));
    if (!L) return;
    for (int i = na - 1; i >= 0; i--)
        for (int j = nb - 1; j >= 0; j--)
            L[i * (nb + 1) + j] = strcmp(a[i], b[j]) == 0 ? L[(i + 1) * (nb + 1) + j + 1] + 1
                                : (L[(i + 1) * (nb + 1) + j] >= L[i * (nb + 1) + j + 1] ? L[(i + 1) * (nb + 1) + j] : L[i * (nb + 1) + j + 1]);
    int i = 0, j = 0;
    while (i < na || j < nb) {
        char *line = NULL;
        if (i < na && j < nb && strcmp(a[i], b[j]) == 0) { i++; j++; continue; }
        if (j >= nb || (i < na && L[(i + 1) * (nb + 1) + j] >= L[i * (nb + 1) + j + 1])) {
            if (asprintf(&line, "-%d %s\n", i + 1, a[i]) < 0) line = NULL;
            i++;
        } else {
            if (asprintf(&line, "+%d %s\n", j + 1, b[j]) < 0) line = NULL;
            j++;
        }
        if (!line) continue;
        size_t n = strlen(line);
        char *g = realloc(*out, *len + n + 1);
        if (g) { memcpy(g + *len, line, n + 1); *out = g; *len += n; }
        free(line);
    }
    free(L);
}

// The diff of the package's map texts in dir against the originals ("file <path>" before each file's lines)
static char *PackageDiff(const char *root, const char *dir)
{
    const char *files[] = { "variations.map", "parts/camp.map" };
    char *out = calloc(1, 1);
    size_t len = 0;
    for (size_t k = 0; out && k < sizeof(files) / sizeof(files[0]); k++) {
        char pa[4096], pb[4096];
        snprintf(pa, sizeof(pa), "%s/tests/variations/%s", root, files[k]);
        snprintf(pb, sizeof(pb), "%s/variations/%s", dir, files[k]);
        char *ta = ReadText(pa, NULL), *tb = ReadText(pb, NULL);
        if (!ta || !tb || strcmp(ta, tb) == 0) { free(ta); free(tb); continue; }
        int na, nb;
        char **la = Lines(ta, &na), **lb = Lines(tb, &nb);
        char *head = NULL;
        if (asprintf(&head, "file %s\n", files[k]) >= 0) {
            size_t n = strlen(head);
            char *g = realloc(out, len + n + 1);
            if (g) { memcpy(g + len, head, n + 1); out = g; len += n; }
            free(head);
        }
        if (la && lb) Diff(la, na, lb, nb, &out, &len);
        free(la);
        free(lb);
        free(ta);
        free(tb);
    }
    return out;
}

static void Fail(const char *name, const char *what)
{
    printf("FAIL %s: %s\n", name, what);
    gFail = 1;
}

// One case: the script, its expected diff, its header (`# args:`, `# fails:`)
static void Case(const char *root, const char *scratch, const char *monolith, const char *script)
{
    const char *base = strrchr(script, '/') ? strrchr(script, '/') + 1 : script;
    char name[256];
    snprintf(name, sizeof(name), "%.*s", (int)(strlen(base) - strlen(".edits")), base);
    char *text = ReadText(script, NULL);
    if (!text) { Fail(name, "cannot read the script"); return; }
    // The header: extra arguments, an expected failure
    char *extra[16];
    int nExtra = 0;
    char fails[512] = "";
    char *argsLine = strstr(text, "# args:");
    char *argsCopy = NULL;
    if (argsLine) {
        size_t n = strcspn(argsLine + 7, "\n");
        argsCopy = strndup(argsLine + 7, n);
        for (char *t = strtok(argsCopy, " \t"); t && nExtra < 15; t = strtok(NULL, " \t")) extra[nExtra++] = t;
    }
    char *failsLine = strstr(text, "# fails:");
    if (failsLine) {
        char *p = failsLine + 8;
        p += strspn(p, " ");
        snprintf(fails, sizeof(fails), "%.*s", (int)strcspn(p, "\n"), p);
    }

    char apply[4096], live[4096], log[4096], dumpA[4096], dumpL[4096];
    snprintf(apply, sizeof(apply), "%s/%s/apply", scratch, name);
    snprintf(live, sizeof(live), "%s/%s/live", scratch, name);
    if (!CopyPackage(root, apply) || !CopyPackage(root, live)) { Fail(name, "cannot copy tests/variations"); goto done; }

    // 1. --apply-edits
    char *args[40];
    int n = 0;
    args[n++] = "--apply-edits";
    args[n++] = (char *)script;
    args[n++] = "--map";
    args[n++] = "variations";
    for (int i = 0; i < nExtra; i++) args[n++] = extra[i];
    args[n] = NULL;
    snprintf(log, sizeof(log), "%s/%s/apply.log", scratch, name);
    int st = Run(monolith, apply, log, args);
    char *out = ReadText(log, NULL);
    if (fails[0]) {
        if (st != 1) Fail(name, "--apply-edits should have failed");
        else if (!out || !strstr(out, fails)) Fail(name, "--apply-edits failed without the expected message");
    } else if (st != 0) Fail(name, "--apply-edits failed (see apply.log)");
    if (out && (st != 0) != (fails[0] != 0)) printf("%s", out);
    free(out);

    // 2. the written files against the expected diff
    char *diff = PackageDiff(root, apply);
    char expPath[4096];
    snprintf(expPath, sizeof(expPath), "%s/tests/variation-edits/%s.diff", root, name);
    if (getenv("VARIATION_EDITS_WRITE")) {
        if (!diff || !WriteText(expPath, diff, strlen(diff))) Fail(name, "cannot write the expected diff");
        else printf("wrote %s\n", expPath);
    } else {
        char *want = ReadText(expPath, NULL);
        if (!want) Fail(name, "no expected diff (VARIATION_EDITS_WRITE=1 writes it)");
        else if (!diff || strcmp(want, diff) != 0) {
            Fail(name, "the written map differs from the expected diff:");
            printf("--- expected\n%s--- got\n%s", want, diff ? diff : "(none)\n");
        }
        free(want);
    }
    free(diff);

    // 3. the scene of the written files = the scene of the live run (in the variation of `# args:`)
    snprintf(dumpA, sizeof(dumpA), "%s/scene.txt", apply);
    snprintf(dumpL, sizeof(dumpL), "%s/scene.txt", live);
    n = 0;
    args[n++] = "--dump-scene-diff";
    args[n++] = "scene.txt";
    args[n++] = "--map";
    args[n++] = "variations";
    for (int i = 0; i < nExtra; i++) args[n++] = extra[i];
    args[n] = NULL;
    snprintf(log, sizeof(log), "%s/%s/dump.log", scratch, name);
    if (Run(monolith, apply, log, args) != 0) Fail(name, "--dump-scene-diff of the written map failed");
    n = 0;
    args[n++] = "--edit-script";
    args[n++] = (char *)script;
    args[n++] = "--dump-scene-diff";
    args[n++] = "scene.txt";
    args[n++] = "--map";
    args[n++] = "variations";
    for (int i = 0; i < nExtra; i++) args[n++] = extra[i];
    args[n] = NULL;
    snprintf(log, sizeof(log), "%s/%s/live.log", scratch, name);
    st = Run(monolith, live, log, args);
    if (st != (fails[0] ? 1 : 0)) Fail(name, "--edit-script did not end as --apply-edits did (see live.log)");
    if (!fails[0]) {
        char *a = ReadText(dumpA, NULL), *b = ReadText(dumpL, NULL);
        if (!a || !b || strcmp(a, b) != 0) Fail(name, "the live scene differs from the written map's (apply/scene.txt, live/scene.txt)");
        free(a);
        free(b);
    }
    char *liveDiff = PackageDiff(root, live);
    if (!liveDiff || liveDiff[0]) Fail(name, "--edit-script wrote the map");
    free(liveDiff);
    if (!gFail) printf("ok   %s\n", name);
done:
    free(argsCopy);
    free(text);
}

// Two live edits in a row, no frame between them, draw what the written map draws: no dump shows what the live
// path keeps on the GPU (the sky's light was lost here: R3D patch 63). A small map of its own: the
// fewer textures, the sooner GL gives a deleted one's name to the next
static void LiveTwice(const char *scratch, const char *monolith)
{
    static const char MAP[] = "monolith 4\nvariation 0 \"a\"\nvariation 1 \"b\"\nenv sun.direction 0.4 -0.6 -0.5\nspawn 0 0 14 180\n"
                              "viewpoint \"V\" 0 6 20 0 1 0\ngroup \"g\"\nbox -40 -1 -40 40 0 40\nid 5 box 1 0 -4 2 2 -3\n"
                              "only \"b\" box 5 0 5 6 1 6\n";
    static const char SCRIPT[] = "select id 5\nmove 1 0 0\nmove 1 0 0\n";
    const char *name = "live-twice";
    char dir[4096], path[4200], log[4200], *shot[2] = { NULL, NULL };
    size_t len[2] = { 0, 0 };
    snprintf(dir, sizeof(dir), "%s/%s", scratch, name);
    bool ok = MkdirP(dir);
    snprintf(path, sizeof(path), "%s/script.edits", dir);
    ok = ok && WriteText(path, SCRIPT, strlen(SCRIPT));
    snprintf(path, sizeof(path), "%s/m.map", dir);
    ok = ok && WriteText(path, MAP, strlen(MAP));
    if (!ok) { Fail(name, "cannot write the map"); return; }
    char *live[] = { "--map", "m.map", "--edit-script", "script.edits", "--shot", "live.png", NULL };
    char *apply[] = { "--map", "m.map", "--apply-edits", "script.edits", NULL };
    char *written[] = { "--map", "m.map", "--shot", "apply.png", NULL };
    char **runs[] = { live, apply, written };
    for (int i = 0; i < 3 && ok; i++) {
        snprintf(log, sizeof(log), "%s/run%d.log", dir, i + 1);
        ok = Run(monolith, dir, log, runs[i]) == 0;
    }
    for (int i = 0; i < 2 && ok; i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, i == 0 ? "live.png" : "apply.png");
        shot[i] = ReadText(path, &len[i]);
    }
    if (!ok || !shot[0] || !shot[1]) Fail(name, "a run failed (see live-twice/run*.log)");
    else if (len[0] != len[1] || memcmp(shot[0], shot[1], len[0]) != 0) Fail(name, "the live picture differs from the written map's (live.png, apply.png)");
    else printf("ok   %s\n", name);
    free(shot[0]);
    free(shot[1]);
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: variation_edits_test <repo root> <scratch folder>\n");
        return 2;
    }
    const char *root = argv[1], *scratch = argv[2];
    char monolith[4096], pattern[4096];
    snprintf(monolith, sizeof(monolith), "%s/build/linux/monolith", root);
    if (access(monolith, X_OK) != 0) {
        fprintf(stderr, "variation_edits_test: %s is missing: run ./build.sh first\n", monolith);
        return 1;
    }
    snprintf(pattern, sizeof(pattern), "%s/tests/variation-edits/*.edits", root);
    glob_t g;
    if (glob(pattern, 0, NULL, &g) != 0 || g.gl_pathc == 0) {
        fprintf(stderr, "variation_edits_test: no cases in %s\n", pattern);
        return 1;
    }
    int failedBefore = 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        int was = gFail;
        gFail = 0;
        Case(root, scratch, monolith, g.gl_pathv[i]);
        failedBefore += gFail;
        gFail = gFail || was;
    }
    const int was = gFail;
    gFail = 0;
    LiveTwice(scratch, monolith);
    failedBefore += gFail;
    gFail = gFail || was;
    printf("%zu cases, %d failed\n", g.gl_pathc + 1, failedBefore);
    globfree(&g);
    return gFail;
}
