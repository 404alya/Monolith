// The id header (src/mapids.c) and the `macro` key: names, clashes, imported parts, the file on disk.
//   map_ids_test <scratch folder>
#include "mapids.h"
#include "msg.h"
#include <raylib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static const char *dir;

static void Check(bool ok, const char *name, const char *detail)
{
    printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", name, ok ? "" : ": ", ok ? "" : detail);
    if (!ok) failures++;
}

static void Put(const char *rel, const char *text)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    MakeDirectory(GetDirectoryPath(path));
    if (!SaveFileText(path, (char *)text)) { fprintf(stderr, "cannot write %s\n", path); exit(2); }
}

static MS_Scene *Load(const char *rel)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    return MS_Load(path, &(MS_LoadOptions){ .noGpu = true });
}

// Package `name` with this map text: the header has every string of want[] (NULL-ended), and none of `without`
static void Header(const char *name, const char *text, const char *const *want, const char *without)
{
    char rel[256];
    snprintf(rel, sizeof(rel), "%s/%s.map", name, name);
    Put(rel, text);
    MS_Scene *s = Load(rel);
    char *out = NULL;
    unsigned char r = s ? MapIdsText(s, &out) : 9;
    Check(r == 0, name, MS_LastError());
    for (int i = 0; out && want[i]; i++) Check(strstr(out, want[i]) != NULL, want[i], out);
    if (out && without) Check(!strstr(out, without), without, out);
    free(out);
    if (s) MS_Unload(s);
}

// The text is refused, by the load or by the header, with a message that has both parts
static void Refused(const char *name, const char *text, const char *a, const char *b)
{
    char rel[256];
    snprintf(rel, sizeof(rel), "%s/%s.map", name, name);
    Put(rel, text);
    MS_Scene *s = Load(rel);
    char *out = NULL;
    bool refused = !s || MapIdsText(s, &out) == 2;
    Check(refused && strstr(MS_LastError(), a) && strstr(MS_LastError(), b), name, MS_LastError());
    free(out);
    if (s) MS_Unload(s);
}

#define BOX "box 0 0 0 1 1 1\n"

// The body as a map of the current format (valid until the next call)
static char *Map(const char *body)
{
    static char *text;
    free(text);
    text = MonoStrf("monolith %d\n%s", MS_FORMAT_VERSION, body);
    if (!text) exit(2);
    return text;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: map_ids_test <scratch folder>\n"); return 2; }
    dir = argv[1];
    SetTraceLogLevel(LOG_ERROR);

    Check(MapIdHash("hysteria-whitespace") == 0x6760, "hash", "hysteria-whitespace isn't 6760");
    char *ident = MapIdent("voxel-test.2");
    Check(ident && strcmp(ident, "voxel_test_2") == 0, "identifier", ident ? ident : "NULL");
    free(ident);

    // Names: groups with an id, `macro` keys, nothing for ids without one; a rename keeps a macro
    unsigned int h = MapIdHash("names");
    char lift[64], door[64], line[64], gate[64];
    snprintf(door, sizeof(door), "#define GRP_DOOR_EAST_2_%04X ", h);
    snprintf(lift, sizeof(lift), "#define GRP_LIFT_%04X ", h);
    snprintf(line, sizeof(line), "#define LINE_LAMP_%04X ", h);
    snprintf(gate, sizeof(gate), "#define GRP_GATE_%04X ", h);
    Header("names", Map("id 7 group \"door: east (2)\"\n" BOX "id 9 group \"up and down\" macro LIFT pivot center\n" BOX
                        "group \"split\" macro GATE\n" BOX "group \"plain\"\nid 11 box 2 0 0 3 1 1\n"
                        "id 12 light point 0 5 0 color 255 255 255 energy 1 range 5 macro LAMP\nid 13 group \"split\"\n" BOX),
           (const char *const[]){ door, lift, line, gate, "7   // \"door: east (2)\"", "12   // light", "13   // \"split\"", NULL },
           "PLAIN");

    // An id in an imported part
    Put("whole/parts/a.map", Map("id 5 group \"far door\"\n" BOX));
    char far[64];
    snprintf(far, sizeof(far), "#define GRP_FAR_DOOR_%04X ", MapIdHash("whole"));
    Header("whole", Map("id 4 group \"near\"\n" BOX "import \"parts/a.map\"\n"), (const char *const[]){ far, NULL }, NULL);

    // Errors name both lines
    Refused("same-name", Map("id 1 group \"a b\"\n" BOX "id 2 group \"A-B\"\n" BOX), "same-name.map:4:", "same-name.map:2:");
    Refused("no-letter", Map("id 1 group \"--\"\n" BOX), "no-letter.map:2:", "macro NAME");
    Refused("macro-no-id", Map("box 0 0 0 1 1 1 macro DOOR\n"), "macro-no-id.map:2:", "macro names an id");
    Refused("group-no-id", Map("group \"a\" macro DOOR\n" BOX), "group-no-id.map:2:", "macro names an id");
    Refused("two-macros", Map("id 1 group \"a\" macro X\n" BOX "group \"a\" macro Y\n" BOX), "two-macros.map:4:", "line 2");
    Refused("bad-macro", Map("id 1 box 0 0 0 1 1 1 macro door\n"), "bad-macro.map:2:", "capital");
    Put("a-b/a-b.map", Map("id 1 group \"x\"\n" BOX));
    Refused("a_b", Map("id 1 group \"x\"\n" BOX), "a-b", "identifier");

    // The file: made with its folder, left alone when nothing changes, emptied when the ids go
    Put("disk/disk.map", Map("id 3 group \"door\"\n" BOX));
    MS_Scene *s = Load("disk/disk.map");
    char *path = s ? MapIdsPath(s) : NULL;
    if (path) remove(path);
    Check(s && MapIdsWrite(s) == 0 && FileExists(path), "written", MS_LastError());
    Check(s && MapIdsWrite(s) == 1, "unchanged", "written again");
    if (s) MS_Unload(s);
    Put("disk/disk.map", Map(BOX));
    s = Load("disk/disk.map");
    Check(s && MapIdsWrite(s) == 0, "ids gone", MS_LastError());
    char *text = path ? LoadFileText(path) : NULL;
    Check(text && !strstr(text, "GRP_") && strstr(text, "#endif"), "no macros left", text ? text : "no file");
    UnloadFileText(text);
    if (s) MS_Unload(s);
    Put("none/none.map", Map(BOX));
    s = Load("none/none.map");
    Check(s && MapIdsWrite(s) == 1, "no ids, no header", "written");
    if (s) MS_Unload(s);
    free(path);
    MS_ClearError();
    printf(failures ? "map_ids: %d FAILED\n" : "map_ids: OK\n", failures);
    return failures != 0;
}
