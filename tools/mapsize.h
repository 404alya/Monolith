// tools/mapsize.h: the line limit of map-text files (docs/request-queue.md section 5a), shared by
// request-queue (organize) and map-lines (the check a request session runs). A map-text file (the main file
// and every file it imports) is over when it has more than the limit's lines, however many `group`
// statements it holds. Include after tool.h.

#ifndef MONOLITH_MAPSIZE_H
#define MONOLITH_MAPSIZE_H

// The lines a map-text file may have before it counts (MONOLITH_ORGANIZE_LINES; 0 turns the check off).
#define ORGANIZE_LINES_DEFAULT 1500L

// One measured map-text file: its path as the output and the bundle name it (package-relative; as given
// when it lies outside the package), its lines (`wc -l`, plus a last line without a newline), its group
// statements, and whether it is over (more lines than the limit).
typedef struct {
    char *path;
    long lines, groups;
    bool over;
} MeasuredFile;

typedef struct {
    MeasuredFile *items;
    size_t count, capacity;
} MeasuredFiles;

// The files read so far (device and inode), so each is read once however it is named or imported.
typedef struct {
    struct { dev_t dev; ino_t ino; } *items;
    size_t count, capacity;
} FileIds;

// The limit from MONOLITH_ORGANIZE_LINES: a whole number >= 0 (unset or empty: the default; anything else
// is said on stderr and the default used).
static long OrganizeLimit(void)
{
    const char *v = ToolEnv("MONOLITH_ORGANIZE_LINES", "");
    if (!*v) return ORGANIZE_LINES_DEFAULT;
    char *end;
    errno = 0;
    long n = strtol(v, &end, 10);
    if (end == v || *end || n < 0 || errno) {
        ToolErr("MONOLITH_ORGANIZE_LINES=%s is not a whole number >= 0; using %ld", v, ORGANIZE_LINES_DEFAULT);
        return ORGANIZE_LINES_DEFAULT;
    }
    return n;
}

// The next word of a map line in [*p, end): blanks (space, tab, CR) skipped; *p moves past it. Returns its
// start and its length in *len (0 at the line's end).
static const char *NextWord(const char **p, const char *end, size_t *len)
{
    const char *s = *p;
    while (s < end && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
    const char *w = s;
    while (s < end && *s != ' ' && *s != '\t' && *s != '\r') s++;
    *len = (size_t)(s - w);
    *p = s;
    return w;
}

// Whether the word [w, w + len) is exactly `want`.
static bool WordIs(const char *w, size_t len, const char *want)
{
    return strlen(want) == len && memcmp(w, want, len) == 0;
}

// Whether an import path can't be followed: empty, absolute, or with a ".." part (it would leave the package;
// the map's loader refuses it with a line error of its own).
static bool OutsidePackage(const char *path)
{
    if (!*path || path[0] == '/') return true;
    for (const char *p = path; *p;) {
        size_t n = strcspn(p, "/");
        if (n == 2 && p[0] == '.' && p[1] == '.') return true;
        p += n;
        if (*p == '/') p++;
    }
    return false;
}

// The bytes of a file appended to sb; false (errno set) when it can't be read.
static bool MapRead(const char *path, Nob_String_Builder *sb)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) nob_sb_append_buf(sb, chunk, n);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

// Measures one map-text file and, recursively, every file it imports (`import "<package-relative path>"`,
// in their order): one "size <path> lines=<n> groups=<n> over=yes|no" line per file read, appended to
// `files` (with `sizes` false the size lines are not printed). A file already read (seen) is skipped silently; a missing or unreadable one, or an import that
// would leave the package, is named in a "skip <path> (<why>)" line. `full` is its path on disk, `shown`
// the path printed.
static void MeasureFile(const char *pkg, const char *full, const char *shown, long limit, MeasuredFiles *files,
                        FileIds *seen, bool sizes)
{
    struct stat st;
    if (stat(full, &st) != 0) {
        printf("skip %s (%s)\n", shown, strerror(errno));
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        printf("skip %s (not a file)\n", shown);
        return;
    }
    for (size_t i = 0; i < seen->count; i++) {
        if (seen->items[i].dev == st.st_dev && seen->items[i].ino == st.st_ino) return;
    }
    nob_da_reserve(seen, seen->count + 1);
    seen->items[seen->count].dev = st.st_dev;
    seen->items[seen->count].ino = st.st_ino;
    seen->count++;
    Nob_String_Builder sb = {0};
    if (!MapRead(full, &sb)) {
        printf("skip %s (%s)\n", shown, errno ? strerror(errno) : "cannot be read");
        nob_sb_free(sb);
        return;
    }

    // every line: count it, and look at its first words (group, id <n> group, import "...")
    long lines = 0, groups = 0;
    Nob_File_Paths imports = {0};
    for (size_t i = 0; i < sb.count;) {
        size_t lineEnd = i;
        while (lineEnd < sb.count && sb.items[lineEnd] != '\n') lineEnd++;
        lines++;
        const char *p = sb.items + i, *end = sb.items + lineEnd;
        size_t n;
        const char *w = NextWord(&p, end, &n);
        if (WordIs(w, n, "id")) {
            NextWord(&p, end, &n);  // the id's number
            w = NextWord(&p, end, &n);
        }
        if (WordIs(w, n, "group")) {
            groups++;
        } else if (WordIs(w, n, "import")) {
            while (p < end && (*p == ' ' || *p == '\t')) p++;
            const char *close = p < end && *p == '"' ? memchr(p + 1, '"', (size_t)(end - p - 1)) : NULL;
            if (close) nob_da_append(&imports, strndup(p + 1, (size_t)(close - p - 1)));
        }
        i = lineEnd + 1;
    }
    nob_sb_free(sb);

    bool over = lines > limit;
    if (sizes) printf("size %s lines=%ld groups=%ld over=%s\n", shown, lines, groups, over ? "yes" : "no");
    nob_da_append(files, ((MeasuredFile){strdup(shown), lines, groups, over}));

    for (size_t i = 0; i < imports.count; i++) {
        const char *imp = imports.items[i];
        if (OutsidePackage(imp)) {
            printf("skip %s (outside the package)\n", imp);
            continue;
        }
        char *child = strdup(nob_temp_sprintf("%s/%s", pkg, imp));
        MeasureFile(pkg, child, imp, limit, files, seen, sizes);
        free(child);
    }
    for (size_t i = 0; i < imports.count; i++) free((char *)imports.items[i]);
    nob_da_free(imports);
}

// Frees the measured files and the list.
static void FreeMeasured(MeasuredFiles *files)
{
    for (size_t i = 0; i < files->count; i++) free(files->items[i].path);
    nob_da_free(*files);
    *files = (MeasuredFiles){0};
}

#endif // MONOLITH_MAPSIZE_H
