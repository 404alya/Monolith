// tools/mapsize.h: the line limit of map-text files (docs/request-queue.md section 5a), shared by
// request-queue (organize) and map-lines (the check a request session runs). A map-text file (the main file
// and every file it imports) is over when it has more than its limit's lines, however many `group`
// statements it holds. The limit is one for every file, except that a `main-cap <number>` line in the main
// file multiplies it for that file (docs/map-format.md section 2.10). Include after tool.h.

#ifndef MONOLITH_MAPSIZE_H
#define MONOLITH_MAPSIZE_H

// The lines a map-text file may have before it counts (MONOLITH_ORGANIZE_LINES; 0 turns the check off).
#define ORGANIZE_LINES_DEFAULT 1500L

// One measured map-text file: its path as the output and the bundle name it (package-relative; as given
// when it lies outside the package), its lines (`wc -l`, plus a last line without a newline), its group
// statements, its limit (the normal one, or the main file's raised by `main-cap`), and whether it is over
// (more lines than that).
typedef struct {
    char *path;
    long lines, groups, limit;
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

// floor(limit x number) for a `main-cap` number [s, s + len), computed from its digits (no rounding errors;
// LONG_MAX when it doesn't fit). False when it isn't digits [ . digits ] or is below 1.
static bool CapProduct(const char *s, size_t len, long limit, long *out)
{
    size_t dot = 0;
    long whole = 0;
    bool wholeOver = false, atLeastOne = false;
    while (dot < len && s[dot] >= '0' && s[dot] <= '9') {
        int digit = s[dot] - '0';
        atLeastOne |= digit != 0;
        if (whole > (LONG_MAX - digit) / 10) wholeOver = true;
        else whole = whole * 10 + digit;
        dot++;
    }
    if (dot == 0 || !atLeastOne) return false;
    if (dot < len) {
        if (s[dot] != '.' || dot + 1 == len) return false;
        for (size_t i = dot + 1; i < len; i++) if (s[i] < '0' || s[i] > '9') return false;
    }
    // the fraction's part, from its last digit: (limit * d + part) / 10, split so that nothing overflows
    long part = 0;
    for (size_t i = len; i > dot + 1; i--) {
        long d = s[i - 1] - '0';
        part = limit / 10 * d + (limit % 10 * d + part) / 10;
    }
    if (limit > 0 && (wholeOver || whole > (LONG_MAX - part) / limit)) *out = LONG_MAX;
    else *out = whole * limit + part;
    return true;
}

// The main file's limit: the `main-cap <number>` line in its text, else `limit`. The tools have no map
// parser, so this reads that line by the loader's rules (runtime/monolith_scene.c, ParseMainCap: change
// both together); for one the loader would refuse, one line on stderr and `limit`.
static long MainCapLimit(const char *text, size_t size, const char *shown, long limit)
{
    long raised = limit, line = 0, firstCap = 0, badLine = 0;
    bool statement = false;
    const char *why = NULL;
    size_t i = size >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    while (i < size && !why) {
        size_t lineEnd = i;
        while (lineEnd < size && text[lineEnd] != '\n') lineEnd++;
        line++;
        // the line up to its comment (a quoted '#' can't be part of a main-cap line that loads)
        const char *p = text + i, *hash = memchr(p, '#', lineEnd - i), *end = hash ? hash : text + lineEnd;
        i = lineEnd + 1;
        size_t n;
        const char *w = NextWord(&p, end, &n);
        if (n == 0) continue;
        if (!WordIs(w, n, "main-cap")) {
            statement = true;
            continue;
        }
        const char *value = NextWord(&p, end, &n);
        size_t extra;
        NextWord(&p, end, &extra);
        long at1500, product;
        badLine = line;
        if (!statement) why = "it comes before the format line";
        else if (firstCap) why = "a second one";
        else if (n == 0 || extra != 0) why = "it takes one number";
        else if (!CapProduct(value, n, 1500, &at1500)) why = "not a number of at least 1 written as 2 or 1.5";
        else if (at1500 > INT32_MAX) why = "the number is too large";
        else if (CapProduct(value, n, limit, &product)) raised = product;
        firstCap = line;
    }
    if (!why) return raised;
    ToolErr("%s:%ld: main-cap: %s; using the normal limit of %ld lines", shown, badLine, why, limit);
    return limit;
}

// Measures one map-text file and, recursively, every file it imports (`import "<package-relative path>"`,
// in their order): one "size <path> lines=<n> groups=<n> over=yes|no" line per file read, appended to
// `files` (with `sizes` false the size lines are not printed). A file already read (seen) is skipped silently; a missing or unreadable one, or an import that
// would leave the package, is named in a "skip <path> (<why>)" line. `full` is its path on disk, `shown`
// the path printed. `limit` is the normal limit; `isMain` (the main file only) lets its `main-cap` line raise
// that file's, and its size line then has " limit=<n>" before " over=".
static void MeasureFile(const char *pkg, const char *full, const char *shown, long limit, bool isMain,
                        MeasuredFiles *files, FileIds *seen, bool sizes)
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
    long own = isMain ? MainCapLimit(sb.items, sb.count, shown, limit) : limit;
    nob_sb_free(sb);

    bool over = lines > own;
    if (sizes) {
        printf("size %s lines=%ld groups=%ld", shown, lines, groups);
        if (own != limit) printf(" limit=%ld", own);
        printf(" over=%s\n", over ? "yes" : "no");
    }
    nob_da_append(files, ((MeasuredFile){strdup(shown), lines, groups, own, over}));

    for (size_t i = 0; i < imports.count; i++) {
        const char *imp = imports.items[i];
        if (OutsidePackage(imp)) {
            printf("skip %s (outside the package)\n", imp);
            continue;
        }
        char *child = strdup(nob_temp_sprintf("%s/%s", pkg, imp));
        MeasureFile(pkg, child, imp, limit, false, files, seen, sizes);
        free(child);
    }
    for (size_t i = 0; i < imports.count; i++) free((char *)imports.items[i]);
    nob_da_free(imports);
}

// The main file's limit (the first file measured), or `limit` when none was.
static long MainLimit(const MeasuredFiles *files, long limit)
{
    return files->count > 0 ? files->items[0].limit : limit;
}

// The limit the files that are over share, or 0 when they have different ones; `limit` when none is over.
static long OverLimit(const MeasuredFiles *files, long limit)
{
    long shared = -1;
    for (size_t i = 0; i < files->count; i++) {
        const MeasuredFile *f = &files->items[i];
        if (!f->over) continue;
        if (shared >= 0 && shared != f->limit) return 0;
        shared = f->limit;
    }
    return shared >= 0 ? shared : limit;
}

// Frees the measured files and the list.
static void FreeMeasured(MeasuredFiles *files)
{
    for (size_t i = 0; i < files->count; i++) free(files->items[i].path);
    nob_da_free(*files);
    *files = (MeasuredFiles){0};
}

#endif // MONOLITH_MAPSIZE_H
