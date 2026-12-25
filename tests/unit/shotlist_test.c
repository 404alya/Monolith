// Unit check of the --shot-list reader (src/shotlist.c) and of the flags with the same words: good
// ones, and every kind of bad one with its message. Runs under ASan + UBSan (leaks too) through ./build.sh test shotlist; the argument
// is a folder it may write in.
#include "shotlist.h"
#include "monolith_scene.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

static const ShotNames NONE, VIEWS = { .views = true }, IDS = { .ids = true }, SHEET = { .sheet = true }, DIFF = { .diff = true };

static void Expect(const char *what, bool ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

// Loads `text` as the list file `path`; the caller frees the list
static unsigned char Load(ShotList *l, const char *path, const char *text, ShotNames taken)
{
    FILE *f = fopen(path, "wb");
    if (!f || fputs(text, f) < 0 || fclose(f) != 0) {
        printf("FAIL cannot write %s\n", path);
        exit(1);
    }
    *l = (ShotList){ 0 };
    return ShotListLoad(l, path, taken);
}

// `text` is refused with "<path>:<line>: ..." and `says` in the message
static void Refused(const char *path, const char *text, ShotNames taken, int line, const char *says)
{
    ShotList l;
    unsigned char status = Load(&l, path, text, taken);
    char start[1100];
    snprintf(start, sizeof(start), "%s:%d: ", path, line);
    const char *error = status != 0 ? MS_LastError() : "";
    bool ok = status == 1 && strncmp(error, start, strlen(start)) == 0 && strstr(error, says);
    Expect(says, ok);
    if (!ok) printf("     got %d \"%s\"\n", status, error);
    ShotListFree(&l);
}

// The flag's words, split at blanks (at most 15); `used` words are taken. NULL error: read
static void Flag(const char *text, int used, const char *error)
{
    char words[200], *argv[16];
    int argc = 0, got = -1;
    snprintf(words, sizeof(words), "%s", text);
    for (char *w = strtok(words, " "); w && argc < 15; w = strtok(NULL, " ")) argv[argc++] = w;
    ShotList l = { 0 };
    MS_ClearError();
    unsigned char status = ShotListFlag(&l, argc, argv, &got);
    bool ok = error ? status == 1 && strstr(MS_LastError(), error) && strncmp(MS_LastError(), "monolith: --", 12) == 0
                    : status == 0 && l.count == 1 && got == used && l.cameras[0].name[0] == '\0' && l.cameras[0].line == 0;
    Expect(text, ok);
    if (!ok) printf("     got %d, %d words, \"%s\"\n", status, got, MS_LastError());
    ShotListFree(&l);
}

int main(int argc, char **argv)
{
    if (argc < 2) return 1;
    SetTraceLogLevel(LOG_NONE);
    char path[1024];
    snprintf(path, sizeof(path), "%s/list.txt", argv[1]);

    ShotList l;
    unsigned char status = Load(&l, path, "# cameras\n\n  stairs-north 1 1.62 -3.5 180 -10  # by the door\r\n"
                                          "Hall_2\t0 2 0 0 0 640x360\n7 1e1 0 0 0 90", NONE);
    Expect("a good list is read", status == 0 && l.count == 3);
    if (l.count == 3) {
        const ShotCamera *a = &l.cameras[0], *b = &l.cameras[1], *c = &l.cameras[2];
        Expect("name, line and eye", strcmp(a->name, "stairs-north") == 0 && a->line == 3 && a->point.x == 1.0f &&
                                     a->point.y == 1.62f && a->point.z == -3.5f);
        Expect("degrees to radians", fabsf(a->yaw - PI) < 1e-6f && fabsf(a->pitch + PI / 18.0f) < 1e-6f);
        Expect("no size: the shot's", a->width == 0 && a->height == 0);
        Expect("a size of its own", strcmp(b->name, "Hall_2") == 0 && b->width == 640 && b->height == 360);
        Expect("the last line needs no newline", strcmp(c->name, "7") == 0 && c->point.x == 10.0f && c->line == 5);
    }
    ShotListFree(&l);

    Refused(path, "a 0 0 0 0 0\n../b 0 0 0 0 0\n", NONE, 2, "only letters, digits, _ and -");
    Refused(path, "a/b 0 0 0 0 0\n", NONE, 1, "only letters, digits, _ and -");
    Refused(path, "a 0 0 0 0 0\n\nb 0 0 0 0 0\na 1 0 0 0 0\n", NONE, 4, "is taken by line 1");
    Refused(path, "3 0 0 0 0 0\n", VIEWS, 1, "--shot-views names its pictures with numbers");
    Refused(path, "a 0 0 0 0\n", NONE, 1, "pitch is missing");
    Refused(path, "a\n", NONE, 1, "eye x is missing");
    Refused(path, "a 0 zero 0 0 0\n", NONE, 1, "'zero' is not a number");
    Refused(path, "a 0 nan 0 0 0\n", NONE, 1, "'nan' is not a number");
    Refused(path, "a 0 2e6 0 0 0\n", NONE, 1, "out of range");
    Refused(path, "a 0 0 0 0 0 640\n", NONE, 1, "'640' is not a size");
    Refused(path, "a 0 0 0 0 0 640x-360\n", NONE, 1, "'640x-360' is not a size");
    Refused(path, "a 0 0 0 0 0 32x360\n", NONE, 1, "a side has 64 to 8192 pixels");
    Refused(path, "a 0 0 0 0 0 99999999999999999999x360\n", NONE, 1, "a side has 64 to 8192 pixels");
    Refused(path, "a 0 0 0 0 0 640x360 b\n", NONE, 1, "one camera per line");

    status = Load(&l, path, "spot look-at 1 2 -3\nline look-at-line ./parts/a.map:12 copy 3 640x360\nany look-at-line 7\n"
                            "gone look-at-line old:parts/b.map:9\nround orbit 1 2 3 4.5 6 320x180\n"
                            "floor plan 1.5 area 8 9 -8 -9\nside section z -2\n", NONE);
    Expect("every kind of line is read", status == 0 && l.count == 7);
    if (l.count == 7) {
        const ShotCamera *c = l.cameras;
        Expect("look-at", c[0].kind == SHOT_LOOK_AT && c[0].point.x == 1.0f && c[0].point.z == -3.0f);
        Expect("look-at-line with a file and a copy", c[1].kind == SHOT_LOOK_AT_LINE && strcmp(c[1].mapFile, "parts/a.map") == 0 &&
                                                      c[1].mapLine == 12 && c[1].copy == 3 && !c[1].old && c[1].width == 640);
        Expect("look-at-line of the main file", !c[2].mapFile && c[2].mapLine == 7 && c[2].copy == -1);
        Expect("a line of the old map", c[3].old && strcmp(c[3].mapFile, "parts/b.map") == 0 && c[3].mapLine == 9);
        Expect("orbit", c[4].kind == SHOT_ORBIT && c[4].distance == 4.5f && c[4].sides == 6 && c[4].height == 180);
        Expect("plan, its area put in order", c[5].kind == SHOT_PLAN && c[5].axis == 'y' && c[5].at == 1.5f && c[5].hasArea &&
                                              c[5].area[0] == -8.0f && c[5].area[1] == -9.0f && c[5].area[2] == 8.0f && c[5].area[3] == 9.0f);
        Expect("section", c[6].kind == SHOT_SECTION && c[6].axis == 'z' && c[6].at == -2.0f && !c[6].hasArea);
    }
    ShotListFree(&l);

    Refused(path, "a look-at 1 2\n", NONE, 1, "z is missing");
    Refused(path, "a look-at-line\n", NONE, 1, "the map line is missing");
    Refused(path, "a look-at-line b.map:x\n", NONE, 1, "'x' is not a whole number");
    Refused(path, "a look-at-line 0\n", NONE, 1, "map line: 0 is out of range");
    Refused(path, "a look-at-line 5 copy\n", NONE, 1, "copy is missing");
    Refused(path, "a orbit 0 0 0 0.1 4\n", NONE, 1, "at least 0.2 m");
    Refused(path, "a orbit 0 0 0 5 65\n", NONE, 1, "n: 65 is out of range");
    Refused(path, "a plan\n", NONE, 1, "y is missing");
    Refused(path, "a plan 1 area 0 0 0 5\n", NONE, 1, "the area is empty");
    Refused(path, "a plan 1 area 0 0 5\n", NONE, 1, " is missing");
    Refused(path, "a section y 1\n", NONE, 1, "x or z is not 'y'");
    Refused(path, "a orbit 0 0 0 5 4\na-3 0 0 0 0 0\n", NONE, 2, "is taken by line 1");
    Refused(path, "a-3 0 0 0 0 0\na orbit 0 0 0 5 4\n", NONE, 2, "a-3");
    Refused(path, "a-ids 0 0 0 0 0\n", IDS, 1, "behind a name");
    Refused(path, "sheet 0 0 0 0 0\n", SHEET, 1, "put -ids");
    Refused(path, "a-before 0 0 0 0 0\n", DIFF, 1, "put -ids");

    Flag("--look-at 1 2 3 --view 1", 3, NULL);
    Flag("--look-at-line parts/a.map:4 copy 2", 3, NULL);
    Flag("--orbit 1 2 3 4 5 --sheet 3", 5, NULL);
    Flag("--plan -1 area -2 -3 4 5 640x360 --shot-ids", 7, NULL);
    Flag("--section x -2.5", 2, NULL);
    Flag("--plan --view 1", 0, "y is missing");
    Flag("--look-at 1 2 --view 1", 0, "z is missing");
    Flag("--section x 1 2", 0, "'2' is not a size");

    char longName[200];
    memset(longName, 'n', 150);
    snprintf(longName + 150, sizeof(longName) - 150, " 0 0 0 0 0\n");
    Refused(path, longName, NONE, 1, "longer than 100 letters");

    Expect("a list without a camera is refused", Load(&l, path, "# nothing\n", NONE) == 1 && strstr(MS_LastError(), "no camera"));
    ShotListFree(&l);
    l = (ShotList){ 0 };
    Expect("a missing file is refused", ShotListLoad(&l, "no/such/list.txt", NONE) == 1 && strstr(MS_LastError(), "cannot read"));
    ShotListFree(&l);

    MS_ClearError();
    printf(fails ? "%d FAILED\n" : "all ok\n", fails);
    return fails ? 1 : 0;
}
