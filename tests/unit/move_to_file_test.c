// The edit-script command move-to-file (docs/code/mapedit.md "move-to-file"): every case
// tests/move-to-file-cases/<name>.edits is an edit script run with --apply-edits on a fresh copy of the
// package tests/move-to-file (every file of it). Checked per case: --apply-edits exits 0, and the package's map-text files
// afterwards (move-to-file.map and every .map below it) are exactly the files of
// tests/move-to-file-cases/<name>/ (the same set of paths, each file byte for byte).
// MOVE_TO_FILE_WRITE=1 writes the expected folders instead of comparing (then read them before committing).
// The copies go into a new folder in the project scratch folder ($MONOLITH_TMP, else ~/tmp-work), removed when every case passed (kept, and
// named, when one failed): a part a case made must not be there for the next run.
// Usage: move_to_file_test <repo root>; needs build/linux/monolith.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <ftw.h>
#include <glob.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../src/scratch.h"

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

static bool CopyFile(const char *from, const char *to)
{
    size_t n;
    char *d = ReadText(from, &n);
    bool ok = d && WriteText(to, d, n);
    free(d);
    if (!ok) fprintf(stderr, "move_to_file_test: cannot copy %s to %s\n", from, to);
    return ok;
}

// A list of heap strings
typedef struct { char **v; int n, cap; } List;

static void ListAdd(List *l, const char *s)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        char **g = realloc(l->v, sizeof(char *) * (size_t)cap);
        if (!g) return;
        l->v = g;
        l->cap = cap;
    }
    char *d = strdup(s);
    if (d) l->v[l->n++] = d;
}

static void ListFree(List *l)
{
    for (int i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    *l = (List){ 0 };
}

static int RemoveOne(const char *path, const struct stat *s, int flag, struct FTW *f)
{
    (void)s; (void)flag; (void)f;
    return remove(path);
}

static int CmpStr(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// The files below dir (paths relative to it, '/'-separated) into *out; only ".map" files when mapsOnly
static void Walk(const char *dir, const char *rel, bool mapsOnly, List *out)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s%s%s", dir, rel[0] ? "/" : "", rel);
    DIR *d = opendir(path);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)); ) {
        if (e->d_name[0] == '.') continue;
        char r[4096], full[8192];
        snprintf(r, sizeof(r), "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        snprintf(full, sizeof(full), "%s/%s", dir, r);
        struct stat s;
        if (stat(full, &s) != 0) continue;
        if (S_ISDIR(s.st_mode)) Walk(dir, r, mapsOnly, out);
        else if (!mapsOnly || (strlen(r) > 4 && strcmp(r + strlen(r) - 4, ".map") == 0)) ListAdd(out, r);
    }
    closedir(d);
}

// Runs monolith with args (NULL-terminated), its output into log; its exit status (-1: not run)
static int Run(const char *monolith, const char *log, char **args)
{
    char *argv[16];
    int n = 0;
    argv[n++] = (char *)monolith;
    for (int i = 0; args[i] && n < 15; i++) argv[n++] = args[i];
    argv[n] = NULL;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        FILE *f = freopen(log, "w", stdout);
        if (!f || dup2(fileno(stdout), 2) < 0) _exit(127);
        execv(monolith, argv);
        _exit(127);
    }
    int status;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void Fail(const char *name, const char *what)
{
    printf("FAIL %s: %s\n", name, what);
    gFail = 1;
}

// One case: a fresh copy of the package, the script, the map-text files against the expected folder
static void Case(const char *root, const char *scratch, const char *monolith, const char *script)
{
    const char *base = strrchr(script, '/') ? strrchr(script, '/') + 1 : script;
    char name[256];
    snprintf(name, sizeof(name), "%.*s", (int)(strlen(base) - strlen(".edits")), base);
    char pkg[4096], src[4096], map[4096], log[4096], exp[4096];
    snprintf(pkg, sizeof(pkg), "%s/%s/move-to-file", scratch, name);
    snprintf(src, sizeof(src), "%s/tests/move-to-file", root);
    snprintf(exp, sizeof(exp), "%s/tests/move-to-file-cases/%s", root, name);
    if (!MkdirP(pkg)) { Fail(name, "cannot make the scratch folder"); return; }
    List files = { 0 };
    Walk(src, "", false, &files);
    for (int i = 0; i < files.n; i++) {
        char a[8192], b[8192];
        snprintf(a, sizeof(a), "%s/%s", src, files.v[i]);
        snprintf(b, sizeof(b), "%s/%s", pkg, files.v[i]);
        char *slash = strrchr(b, '/');
        *slash = '\0';
        bool ok = MkdirP(b);
        *slash = '/';
        if (!ok || !CopyFile(a, b)) { Fail(name, "cannot copy tests/move-to-file"); ListFree(&files); return; }
    }
    ListFree(&files);

    snprintf(map, sizeof(map), "%s/move-to-file.map", pkg);
    snprintf(log, sizeof(log), "%s/%s/apply.log", scratch, name);
    char *args[] = { "--apply-edits", (char *)script, "--map", map, NULL };
    if (Run(monolith, log, args) != 0) {
        Fail(name, "--apply-edits failed:");
        char *out = ReadText(log, NULL);
        printf("%s", out ? out : "(no output)\n");
        free(out);
        return;
    }

    List got = { 0 }, want = { 0 };
    Walk(pkg, "", true, &got);
    if (got.n > 1) qsort(got.v, (size_t)got.n, sizeof(char *), CmpStr);
    if (getenv("MOVE_TO_FILE_WRITE")) {
        for (int i = 0; i < got.n; i++) {
            char a[8192], b[8192];
            snprintf(a, sizeof(a), "%s/%s", pkg, got.v[i]);
            snprintf(b, sizeof(b), "%s/%s", exp, got.v[i]);
            char *slash = strrchr(b, '/');
            *slash = '\0';
            bool ok = MkdirP(b);
            *slash = '/';
            if (!ok || !CopyFile(a, b)) Fail(name, "cannot write the expected files");
        }
        printf("wrote %s\n", exp);
        ListFree(&got);
        return;
    }
    Walk(exp, "", false, &want);
    if (want.n > 1) qsort(want.v, (size_t)want.n, sizeof(char *), CmpStr);
    if (want.n == 0) Fail(name, "no expected files (MOVE_TO_FILE_WRITE=1 writes them)");
    bool same = got.n == want.n;
    for (int i = 0; same && i < got.n; i++) same = strcmp(got.v[i], want.v[i]) == 0;
    if (!same) {
        Fail(name, "the map-text files are not the expected ones:");
        for (int i = 0; i < want.n; i++) printf("  expected %s\n", want.v[i]);
        for (int i = 0; i < got.n; i++) printf("  got      %s\n", got.v[i]);
    }
    for (int i = 0; same && i < got.n; i++) {
        char a[8192], b[8192];
        snprintf(a, sizeof(a), "%s/%s", pkg, got.v[i]);
        snprintf(b, sizeof(b), "%s/%s", exp, got.v[i]);
        char *ta = ReadText(a, NULL), *tb = ReadText(b, NULL);
        if (!ta || !tb || strcmp(ta, tb) != 0) {
            char what[8192];
            snprintf(what, sizeof(what), "%s differs from the expected file:", got.v[i]);
            Fail(name, what);
            printf("--- expected (%s)\n%s--- got (%s)\n%s", b, tb ? tb : "(none)\n", a, ta ? ta : "(none)\n");
        }
        free(ta);
        free(tb);
    }
    ListFree(&got);
    ListFree(&want);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: move_to_file_test <repo root>\n");
        return 2;
    }
    const char *root = argv[1];
    char monolith[4096], pattern[4096];
    snprintf(monolith, sizeof(monolith), "%s/build/linux/monolith", root);
    if (access(monolith, X_OK) != 0) {
        fprintf(stderr, "move_to_file_test: %s is missing: run ./build.sh first\n", monolith);
        return 1;
    }
    snprintf(pattern, sizeof(pattern), "%s/tests/move-to-file-cases/*.edits", root);
    glob_t g;
    if (glob(pattern, 0, NULL, &g) != 0 || g.gl_pathc == 0) {
        fprintf(stderr, "move_to_file_test: no cases in %s\n", pattern);
        return 1;
    }
    char *scratch = MonoScratchTemp("move_to_file_test");
    if (!scratch) {
        char *want = MonoScratchWanted();
        fprintf(stderr, "move_to_file_test: cannot make a folder in the scratch folder %s: %s\n",
                want ? want : "($MONOLITH_TMP, $HOME/tmp-work)", strerror(errno));
        free(want);
        globfree(&g);
        return 1;
    }
    int failed = 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        int was = gFail;
        gFail = 0;
        Case(root, scratch, monolith, g.gl_pathv[i]);
        const char *base = strrchr(g.gl_pathv[i], '/') + 1;
        if (!gFail) printf("ok   %.*s\n", (int)(strlen(base) - strlen(".edits")), base);
        failed += gFail;
        gFail = gFail || was;
    }
    printf("%zu cases, %d failed\n", g.gl_pathc, failed);
    globfree(&g);
    if (gFail) printf("the copies: %s\n", scratch);
    else nftw(scratch, RemoveOne, 16, FTW_DEPTH | FTW_PHYS);
    free(scratch);
    return gFail;
}
