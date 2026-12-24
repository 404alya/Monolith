// map-lines: lists the map-text files of a package that are over the line limit, so a request session
// sees it while it works (docs/request-queue.md section 5a; the map-request and map-editing skills).
//
//   build/tools/map-lines <package folder | main .map file>
//
// Prints "over <path> lines=<n> groups=<n>" per file over its limit (" limit=<n>" added for a main file whose
// `main-cap` raises it), then one summary line. Exit 0: none is
// over (or the check is off: MONOLITH_ORGANIZE_LINES=0, <package>/.organize-off); 1: some file is over;
// 2: bad arguments or no main file.

#define TOOL_SHARED "tools/mapsize.h",
#include "tool.h"
#include "mapsize.h"

int main(int argc, char **argv)
{
    ToolInit(argv, "map-lines", "map-lines");
    if (argc != 2 || argv[1][0] == '-') {
        ToolErr("usage: map-lines <package folder | main .map file>");
        return 2;
    }
    char *arg = strdup(argv[1]);
    size_t len = strlen(arg);
    while (len > 1 && arg[len - 1] == '/') arg[--len] = '\0';
    char *pkg, *mainPath, *shown;
    struct stat st;
    if (stat(arg, &st) == 0 && S_ISDIR(st.st_mode)) {
        char *real = realpath(arg, NULL);
        if (!real) {
            ToolErr("%s: %s", arg, strerror(errno));
            return 2;
        }
        pkg = real;
        const char *slash = strrchr(real, '/');
        shown = strdup(nob_temp_sprintf("%s.map", slash ? slash + 1 : real));
        mainPath = strdup(nob_temp_sprintf("%s/%s", pkg, shown));
    } else {
        mainPath = realpath(arg, NULL);
        if (!mainPath) {
            ToolErr("%s: %s", arg, strerror(errno));
            return 2;
        }
        char *slash = strrchr(mainPath, '/');
        pkg = strndup(mainPath, (size_t)(slash - mainPath));
        shown = strdup(slash + 1);
    }
    if (stat(mainPath, &st) != 0 || !S_ISREG(st.st_mode)) {
        ToolErr("%s is not a map file", mainPath);
        return 2;
    }

    long limit = OrganizeLimit();
    int status = 0;
    if (limit == 0) {
        ToolSay("off (MONOLITH_ORGANIZE_LINES=0)");
    } else if (lstat(nob_temp_sprintf("%s/.organize-off", pkg), &st) == 0) {
        ToolSay("off (.organize-off in the package)");
    } else {
        MeasuredFiles files = {0};
        FileIds seen = {0};
        MeasureFile(pkg, mainPath, shown, limit, true, &files, &seen, false);
        size_t over = 0;
        for (size_t i = 0; i < files.count; i++) {
            const MeasuredFile *f = &files.items[i];
            if (!f->over) continue;
            printf("over %s lines=%ld groups=%ld", f->path, f->lines, f->groups);
            if (f->limit != limit) printf(" limit=%ld", f->limit);
            printf("\n");
            over++;
        }
        long mainLimit = MainLimit(&files, limit), shared = OverLimit(&files, limit);
        if (over > 0 && shared) ToolSay("%zu of %zu files over %ld lines: split them", over, files.count, shared);
        else if (over > 0) ToolSay("%zu of %zu files over their line limits (%ld lines, main file %ld): split them", over,
                                   files.count, limit, mainLimit);
        else if (mainLimit != limit) ToolSay("ok, no file over %ld lines, main file %ld (%zu files)", limit, mainLimit, files.count);
        else ToolSay("ok, no file over %ld lines (%zu files)", limit, files.count);
        status = over > 0;
        nob_da_free(seen);
        FreeMeasured(&files);
    }
    free(shown);
    free(mainPath);
    free(pkg);
    free(arg);
    return status;
}
