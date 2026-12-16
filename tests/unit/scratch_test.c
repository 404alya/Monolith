// Unit check of the project's scratch folder (src/scratch.h; docs/code/run-sh.md "The scratch folder"):
// MONOLITH_TMP unset (-> $HOME/tmp-work), set, "~/…", missing parents, mode 0700, a folder that can't be
// made (an error, never /tmp), and MonoScratchTemp's "<scratch>/<tool>-XXXXXX". HOME points into the
// test's own folder, so the developer's ~/tmp-work is never touched. Runs under ASan + UBSan (leaks too)
// through ./build.sh test scratch; argument: the test's output folder.
#include "../../src/scratch.h"

#include <stdio.h>

static int fails;

static void Expect(const char *what, bool ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

// "<a><b>", heap
static char *Cat(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 1;
    char *s = malloc(n);
    if (s) snprintf(s, n, "%s%s", a, b);
    return s;
}

static bool IsDirMode(const char *path, mode_t mode)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == mode;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: scratch_test <out>\n");
        return 2;
    }
    char *out = realpath(argv[1], NULL);
    if (!out) {
        fprintf(stderr, "scratch_test: %s: %s\n", argv[1], strerror(errno));
        return 2;
    }
    // a fresh home of the test's own: <out>/home-<pid>
    char pid[32];
    snprintf(pid, sizeof pid, "/home-%ld", (long)getpid());
    char *home = Cat(out, pid);
    Expect("test home made", home && mkdir(home, 0700) == 0);
    setenv("HOME", home, 1);

    // 1. MONOLITH_TMP unset: $HOME/tmp-work, made with mode 0700
    unsetenv("MONOLITH_TMP");
    char *want = Cat(home, "/tmp-work");
    char *got = MonoScratchDir();
    Expect("unset: $HOME/tmp-work", got && strcmp(got, want) == 0);
    Expect("unset: made with mode 0700", IsDirMode(want, 0700));
    free(got);
    got = MonoScratchDir();
    Expect("unset: a second call finds it", got && strcmp(got, want) == 0);
    free(got);
    free(want);

    // 1b. MONOLITH_TMP empty counts as unset
    setenv("MONOLITH_TMP", "", 1);
    want = Cat(home, "/tmp-work");
    got = MonoScratchDir();
    Expect("empty: $HOME/tmp-work", got && strcmp(got, want) == 0);
    free(got);
    free(want);

    // 2. MONOLITH_TMP set: that folder, missing parents made, absolute (a "." and a trailing / resolved)
    want = Cat(home, "/a/b/scratch");
    char *set = Cat(home, "/a/./b/scratch/");
    setenv("MONOLITH_TMP", set, 1);
    got = MonoScratchDir();
    Expect("set: the folder, resolved", got && strcmp(got, want) == 0);
    Expect("set: made with mode 0700", IsDirMode(want, 0700));
    free(got);
    free(set);

    // 2b. MonoScratchTemp: <scratch>/<tool>-XXXXXX, a new private folder each time
    char *t1 = MonoScratchTemp("probe");
    char *t2 = MonoScratchTemp("probe");
    char *prefix = Cat(want, "/probe-");
    Expect("temp: under the scratch folder", t1 && strncmp(t1, prefix, strlen(prefix)) == 0 && strlen(t1) == strlen(prefix) + 6);
    Expect("temp: mode 0700", t1 && IsDirMode(t1, 0700));
    Expect("temp: a new folder each time", t1 && t2 && strcmp(t1, t2) != 0);
    if (t1) rmdir(t1);
    if (t2) rmdir(t2);
    free(t1);
    free(t2);
    free(prefix);
    free(want);

    // 2c. "~/x": $HOME/x
    setenv("MONOLITH_TMP", "~/tilde", 1);
    want = Cat(home, "/tilde");
    got = MonoScratchDir();
    Expect("tilde: ~/ means $HOME", got && strcmp(got, want) == 0);
    free(got);
    free(want);

    // 3. a folder that can't be made (a parent is a file): NULL, errno set, no fallback
    char *file = Cat(home, "/file");
    FILE *f = file ? fopen(file, "w") : NULL;
    if (f) fclose(f);
    set = Cat(file, "/scratch");
    setenv("MONOLITH_TMP", set, 1);
    errno = 0;
    got = MonoScratchDir();
    Expect("can't be made: NULL", got == NULL);
    Expect("can't be made: errno ENOTDIR", errno == ENOTDIR);
    free(got);
    errno = 0;
    got = MonoScratchTemp("probe");
    Expect("can't be made: MonoScratchTemp NULL too", got == NULL && errno != 0);
    free(got);
    free(set);

    // 3b. the scratch folder itself is a file: NULL, ENOTDIR
    setenv("MONOLITH_TMP", file, 1);
    got = MonoScratchDir();
    Expect("a file, not a folder: NULL", got == NULL && errno == ENOTDIR);
    free(got);
    free(file);

    // 3c. neither MONOLITH_TMP nor HOME: NULL, ENOENT
    unsetenv("MONOLITH_TMP");
    unsetenv("HOME");
    got = MonoScratchDir();
    Expect("no HOME: NULL, ENOENT", got == NULL && errno == ENOENT);
    free(got);

    free(home);
    free(out);
    printf(fails ? "scratch: %d FAILED\n" : "scratch: OK\n", fails);
    return fails ? 1 : 0;
}
