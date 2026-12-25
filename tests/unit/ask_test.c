// Unit check of --ask (src/ask.c): a small room with known coordinates is written into the given folder
// and asked about with build/linux/monolith without --shot, once as it is (no window) and once with a
// model in it (a hidden window: the model's triangles); every bad question is refused with its
// file:line: message before the map loads. Arguments: the repo, a folder to write in.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char monolith[1200], out[1024];
static int fails;

static const char ROOM[] =
    "monolith 3\n"                                          // 1
    "material \"grey\" albedo 120 120 120\n"
    "spawn 0 0 3 180\n"
    "use \"grey\"\n"
    "group \"room\"\n"                                      // 5
    "box -10 -1 -10 10 0 10\n"
    "box -5 0 -4 -4.8 3 4\n"
    "box -5 3 -4 5 3.2 4\n"
    "group \"things\"\n"
    "box 1 0 1 2 0.8 3\n"                                   // 10
    "box 2.5 1.5 -3 3.5 1.9 -2 rot 45 0 0\n"
    "repeat 3 1 0.1 0 box -4 0 -3 -3.5 0.5 -2.5\n"
    "box -4.8 1 0 -4.6 1.4 0.4\n"
    "shape sphere 0 0 -2 1 1 1\n";                          // 14

static void Write(const char *path, const char *text, const char *more)
{
    FILE *f = fopen(path, "wb");
    if (!f || fputs(text, f) < 0 || fputs(more, f) < 0 || fclose(f) != 0) {
        printf("FAIL cannot write %s\n", path);
        exit(1);
    }
}

// monolith --map <map> --ask <file with the questions>; its output (heap string) and exit status
static char *Ask(const char *map, const char *questions, int *status)
{
    char file[1200], log[1200];
    snprintf(file, sizeof(file), "%s/questions.txt", out);
    snprintf(log, sizeof(log), "%s/answers.txt", out);
    Write(file, questions, "");
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        if (!freopen(log, "w", stdout) || dup2(fileno(stdout), 2) < 0) _exit(127);
        execl(monolith, monolith, "--map", map, "--ask", file, (char *)NULL);
        _exit(127);
    }
    int raw = 0;
    *status = pid > 0 && waitpid(pid, &raw, 0) > 0 && WIFEXITED(raw) ? WEXITSTATUS(raw) : -1;
    struct stat st;
    FILE *f = stat(log, &st) == 0 ? fopen(log, "rb") : NULL;
    char *text = calloc(1, f ? (size_t)st.st_size + 1 : 1);
    if (!text || (f && fread(text, 1, (size_t)st.st_size, f) != (size_t)st.st_size)) {
        printf("FAIL cannot read %s\n", log);
        exit(1);
    }
    if (f) fclose(f);
    return text;
}

// One question: the exit status, and the parts the output must hold in this order (NULL-terminated)
static void Expect(const char *map, const char *question, int want, const char *const *parts)
{
    int status;
    char *text = Ask(map, question, &status);
    bool ok = status == want;
    const char *at = text;
    for (int k = 0; ok && parts[k]; k++) {
        at = strstr(at, parts[k]);
        ok = at != NULL;
        if (ok) at += strlen(parts[k]);
    }
    printf("%s %.*s\n", ok ? "ok  " : "FAIL", (int)strcspn(question, "\n"), question);
    if (!ok) printf("     exit %d, wanted %d; %s", status, want, text), fails++;
    free(text);
}
#define SAYS(...) ((const char *const[]){ __VA_ARGS__, NULL })

int main(int argc, char **argv)
{
    if (argc < 3) return 1;
    snprintf(monolith, sizeof(monolith), "%s/build/linux/monolith", argv[1]);
    snprintf(out, sizeof(out), "%s", argv[2]);
    if (access(monolith, X_OK) != 0) {
        printf("FAIL no %s: run ./build.sh first\n", monolith);
        return 1;
    }
    char plain[1100], rock[1100], models[1100], from[1200], to[1200];
    snprintf(plain, sizeof(plain), "%s/plain.map", out);
    snprintf(rock, sizeof(rock), "%s/rock.map", out);
    snprintf(models, sizeof(models), "%s/models", out);
    snprintf(from, sizeof(from), "%s/tests/models/models/rock_largeA.glb", argv[1]);
    snprintf(to, sizeof(to), "%s/rock_largeA.glb", models);
    mkdir(models, 0755);
    if (access(to, F_OK) != 0 && symlink(from, to) != 0) {
        printf("FAIL cannot link %s\n", to);
        return 1;
    }
    Write(plain, ROOM, "");
    Write(rock, ROOM, "model \"models/rock_largeA.glb\" 3 0 3 scale 1 origin bottom\nmodel \"models/rock_largeA.glb\" 6 0.25 0 scale 1 origin bottom\n");

    Expect(plain, "near 1.5 1 2 0.5\n", 0, SAYS("ask: line 1: near 1.5 1 2 0.5\nask:   1 object of 1 map line", "ask:   0.200 m  plain.map:10  box  size 1 0.8 2"));
    Expect(plain, "near -3.75 0.25 -2.75 5\n", 0, SAYS("nearest first", "0.000 m  plain.map:12  3 x box", "nearest at -4 0 -3 .. -3.5 0.5 -2.5"));
    Expect(plain, "in 1.2 0.8 1.2 1.4 2 1.4\n", 0, SAYS("1 object of 1", "plain.map:10"));
    Expect(plain, "in 2.5 1.6 -3 2.6 1.8 -2.9\n", 0, SAYS("nothing there"));         // (the corner a turned box leaves free)
    Expect(plain, "\n# a comment\nline 12   # another\n", 0, SAYS("ask: line 3: line 12\n", "3 objects, all within -4 0 -3 .. -1.5 0.7 -2.5", "3 x box"));
    Expect(plain, "line plain.map:9\n", 0, SAYS("group \"things\"", "7 objects of 5 map lines"));
    Expect(plain, "line 2\n", 0, SAYS("material \"grey\"", "makes no object"));
    Expect(plain, "around 0 1 0\n", 0, SAYS("up   +y  2.000 m  plain.map:8", "down -y  1.000 m  plain.map:6", "+x       nothing", "-x       4.600 m  plain.map:13"));
    Expect(plain, "around 1.5 0.4 2\n", 0, SAYS("the point is inside plain.map:10"));
    Expect(plain, "ray 0 1 0 0 5 0\n", 0, SAYS("hits after 2.000 of 4.000 m, at 0 3 0: plain.map:8"));
    Expect(plain, "ray 0 1 0 0 2.9 0\n", 0, SAYS("free, 1.900 m"));
    Expect(plain, "under 10\n", 0, SAYS("ask:   rests on plain.map:6"));
    Expect(plain, "under 11\n", 0, SAYS("ask:   1.500 m above plain.map:6", "it floats"));
    Expect(plain, "under 12\n", 0, SAYS("1 of 3: 0.100 m above plain.map:6", "it floats", "1 of 3: 0.200 m above", "1 of 3: rests on"));
    Expect(plain, "under 13\n", 0, SAYS("1.000 m above plain.map:6", "touches plain.map:7"));
    Expect(plain, "under 14\n", 0, SAYS("plain.map:6"));
    Expect(plain, "fits 0 0 0\n", 0, SAYS("yes: floor at y 0.000, plain.map:6", "headroom 3.000 m under plain.map:8"));
    Expect(plain, "fits 3 0 -2.5\n", 0, SAYS("no: floor at y 0.000", "headroom 1.500 m (a player needs 1.75) under plain.map:11"));
    Expect(plain, "fits 1.5 0 2\n", 0, SAYS("no: in the way is plain.map:10", "up to y 0.800"));
    Expect(plain, "fits 50 0 0\n", 0, SAYS("no: there is no floor below"));
    Expect(plain, "under 99\nfits 0 0 0\n", 1, SAYS("error: the file has no line 99", "ask: line 2", "yes"));
    Expect(plain, "line parts/no.map:3\n", 1, SAYS("error: the map has no text file parts/no.map"));

    // With models: their triangles, so a hidden window
    Expect(rock, "near 3 0.1 3 0.3\nunder 15\nunder 16\n", 0, SAYS("model models/rock_largeA.glb", "rests on rock.map:6", "0.250 m above rock.map:6", "it floats"));

    Expect(plain, "near 1 2 3\n", 1, SAYS("questions.txt:1: radius is missing"));
    Expect(plain, "fits 0 0 0\nnear 1 2 3 0\n", 1, SAYS("questions.txt:2: radius: more than 0"));
    Expect(plain, "in 1 2 3 4 5\n", 1, SAYS("questions.txt:1: z1 is missing"));
    Expect(plain, "ray 1 2 3 1 2 3\n", 1, SAYS("questions.txt:1: the two points are the same"));
    Expect(plain, "under\n", 1, SAYS("questions.txt:1: the map line is missing"));
    Expect(plain, "under a.map:x\n", 1, SAYS("questions.txt:1: map line: 'x' is not a whole number"));
    Expect(plain, "fits 0 0 0 1\n", 1, SAYS("questions.txt:1: '1' is too much"));
    Expect(plain, "visible 3\n", 1, SAYS("questions.txt:1: 'visible' is no question"));
    Expect(plain, "# nothing\n", 1, SAYS("no question in the file"));

    printf(fails ? "%d FAILED\n" : "all ok\n", fails);
    return fails ? 1 : 0;
}
