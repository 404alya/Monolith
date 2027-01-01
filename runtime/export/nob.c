// nob.c: the build program of this folder. ./build.sh compiles it into build/nob (when that is missing or older
// than nob.c or nob.h) and runs it with its own arguments; it is written on nob.h (next to it, LICENSES/nob.txt).
//
//   ./build.sh [--win | --web | --android | --android-web] [--from-source]
//                                        Linux -> build/linux/viewer; --win (MinGW-w64) -> build/win/viewer.exe;
//                                        --web (Emscripten) -> build/web/ (a web page);
//                                        --android (Android's SDK and NDK) -> build/android/@MAP@.apk, a native app;
//                                        --android-web (Android's SDK; Emscripten, or a build/web/ that is there)
//                                        -> build/android-web/@MAP@.apk, the web page as an app
//   with the last two: [--package <id>] [--label <text>] [--icon <png>] [--version <n>] [--quality <preset>]
//
// R3D, raylib and assimp come from prebuilt/ when they link, else they are built from r3d/ with CMake; the map
// package is copied next to the program (for the web: packed into index.data; for Android: into the APK). Exit
// codes: 0 built; 1 a step failed; 2 usage.
// Reference: monolith's docs/code/nob-export.md (in the monolith repository, not part of an export).

// sysconf, readlink, symlink and the other POSIX declarations, before any system header (nob.h only sets
// _POSIX_C_SOURCE when nothing else has picked a feature level).
#define _GNU_SOURCE

// nob.h would print "[INFO] CMD: ..." before every command; this program prints only its own progress lines.
#define NOB_NO_ECHO
// How build/nob rebuilds itself when nob.c or nob.h is newer than it (main(), nob__go_rebuild_urself): the
// compiler and flags ./build.sh compiles it with (${CC:-cc}, C11, all warnings, -O1), so both give the same
// program.
#define NOB_REBUILD_URSELF(binary_path, source_path) \
    (getenv("CC") && *getenv("CC") ? getenv("CC") : "cc"), \
    "-std=c11", "-Wall", "-Wextra", "-O1", "-o", (binary_path), (source_path)
#define NOB_IMPLEMENTATION
#include "nob.h"

#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>

// The map package this folder was made for: the folder <MAP_NAME>/ next to this file, copied next to the
// program after the build.
#define MAP_NAME "@MAP@"

// #region Messages and commands

// nob's own messages: errors and warnings to stderr, as "[ERROR] ..." / "[WARNING] ...". Its "[INFO]" lines
// are dropped (this program prints its own progress), and so is "command exited with exit code N" after a
// command that failed: the command has printed why, and the step that ran it says what happens next.
static void LogHandler(Nob_Log_Level level, const char *fmt, va_list arg_ptr)
{
    if (level == NOB_INFO || level == NOB_NO_LOGS) return;
    if (strcmp(fmt, "command exited with exit code %d") == 0) return;
    fprintf(stderr, level == NOB_WARNING ? "[WARNING] " : "[ERROR] ");
    vfprintf(stderr, fmt, arg_ptr);
    fprintf(stderr, "\n");
    fflush(stderr);
}

// A progress line on stdout.
NOB_PRINTF_FORMAT(1, 2) static void Say(const char *fmt, ...)
{
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    vprintf(fmt, arg_ptr);
    va_end(arg_ptr);
    putchar('\n');
    fflush(stdout);
}

// A message on stderr.
NOB_PRINTF_FORMAT(1, 2) static void SayErr(const char *fmt, ...)
{
    fflush(stdout);
    va_list arg_ptr;
    va_start(arg_ptr, fmt);
    vfprintf(stderr, fmt, arg_ptr);
    va_end(arg_ptr);
    fputc('\n', stderr);
    fflush(stderr);
}

// Runs one command to its end (resetting it for the next one) and says whether it succeeded. `log`: NULL leaves
// its output on the terminal; a path sends both its stdout and stderr there (`> log 2>&1`): this process's fds
// 1 and 2 point at the file while the command runs, so the child inherits one shared file description and the
// two streams don't overwrite each other.
static bool Run(Nob_Cmd *cmd, const char *log)
{
    int savedOut = -1, savedErr = -1, closeErr = 0;     // closeErr: reported once stderr is back
    fflush(stdout);
    fflush(stderr);
    if (log) {
        int fd = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd < 0) {
            SayErr("cannot write %s: %s", log, strerror(errno));
            cmd->count = 0;
            return false;
        }
        savedOut = dup(STDOUT_FILENO);
        savedErr = dup(STDERR_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (close(fd) != 0) closeErr = errno;
    }
    bool ok = nob_cmd_run_opt(cmd, (Nob_Cmd_Opt){0});
    if (log) {
        dup2(savedOut, STDOUT_FILENO);
        dup2(savedErr, STDERR_FILENO);
        if (close(savedOut) != 0 && !closeErr) closeErr = errno;
        if (close(savedErr) != 0 && !closeErr) closeErr = errno;
        if (closeErr) {
            SayErr("cannot write %s: %s", log, strerror(closeErr));
            ok = false;
        }
    }
    return ok;
}

// Prints a log file on stdout: all of it, or its last `lines` lines (0: all).
static void PrintLog(const char *path, size_t lines)
{
    Nob_String_Builder sb = {0};
    if (!nob_read_entire_file(path, &sb)) return;
    size_t start = 0;
    if (lines > 0 && sb.count > 0) {
        size_t seen = 0;
        size_t i = sb.count;
        if (sb.items[i - 1] == '\n') i--;   // the last line's own newline doesn't start another line
        while (i > 0) {
            if (sb.items[i - 1] == '\n' && ++seen == lines) break;
            i--;
        }
        start = i;
    }
    fwrite(sb.items + start, 1, sb.count - start, stdout);
    fflush(stdout);
    nob_sb_free(sb);
}

// #endregion

// #region Paths and files

// Lexical normalisation of an absolute path (what `cd dir && pwd` gives without following symlinks):
// collapses "//", drops ".", resolves ".." against the previous component. Returns a temp string.
static const char *NormalizeAbsolute(const char *path)
{
    Nob_String_Builder sb = {0};
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        const char *start = p;
        while (*p && *p != '/') p++;
        size_t n = (size_t)(p - start);
        if (n == 0 || (n == 1 && start[0] == '.')) continue;
        if (n == 2 && start[0] == '.' && start[1] == '.') {
            while (sb.count > 0 && sb.items[sb.count - 1] != '/') sb.count--;
            if (sb.count > 0) sb.count--;
            continue;
        }
        nob_da_append(&sb, '/');
        nob_sb_append_buf(&sb, start, n);
    }
    if (sb.count == 0) nob_da_append(&sb, '/');
    nob_sb_append_null(&sb);
    const char *result = nob_temp_strdup(sb.items);
    nob_sb_free(sb);
    return result;
}

// The current directory as the shell names it: $PWD when it is absolute and names this directory (a path
// through a symlink stays as typed), else getcwd().
static const char *LogicalCwd(void)
{
    const char *pwd = getenv("PWD");
    struct stat a, b;
    if (pwd && pwd[0] == '/' && stat(pwd, &a) == 0 && stat(".", &b) == 0 && a.st_dev == b.st_dev &&
        a.st_ino == b.st_ino) {
        return pwd;
    }
    const char *cwd = nob_get_current_dir_temp();
    if (!cwd) {
        SayErr("cannot read the current directory");
        exit(1);
    }
    return cwd;
}

// `mkdir -p path`: the directory and any missing parents (mode 0777 minus the umask, like mkdir).
static bool MkdirP(const char *path)
{
    Nob_String_Builder sb = {0};
    nob_sb_append_cstr(&sb, path);
    nob_sb_append_null(&sb);
    bool ok = true;
    for (size_t i = 1; i <= sb.count - 1 && ok; i++) {
        if (sb.items[i] != '/' && sb.items[i] != '\0') continue;
        char saved = sb.items[i];
        sb.items[i] = '\0';
        struct stat st;
        if (stat(sb.items, &st) != 0) {
            if (mkdir(sb.items, 0777) != 0 && errno != EEXIST) {
                SayErr("mkdir: cannot create directory '%s': %s", sb.items, strerror(errno));
                ok = false;
            }
        } else if (!S_ISDIR(st.st_mode)) {
            SayErr("mkdir: '%s' exists but is not a directory", sb.items);
            ok = false;
        }
        sb.items[i] = saved;
    }
    nob_sb_free(sb);
    return ok;
}

// A regular file (following symlinks), like the shell's [[ -f path ]].
static bool IsFile(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// `cp src dst` for one regular file: dst is created with src's mode (minus the umask), or truncated and
// overwritten when it exists (keeping its mode), as cp does without -p.
static bool CopyFile(const char *src, const char *dst)
{
    int in = open(src, O_RDONLY);
    if (in < 0) {
        SayErr("cp: cannot open '%s' for reading: %s", src, strerror(errno));
        return false;
    }
    struct stat st;
    fstat(in, &st);
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 07777);
    if (out < 0) {
        SayErr("cp: cannot create regular file '%s': %s", dst, strerror(errno));
        if (close(in) != 0) SayErr("cp: warning: closing '%s': %s", src, strerror(errno));
        return false;
    }
    bool ok = true;
    static char buf[1 << 16];
    for (;;) {
        ssize_t n = read(in, buf, sizeof buf);
        if (n == 0) break;
        if (n < 0) {
            SayErr("cp: error reading '%s': %s", src, strerror(errno));
            ok = false;
            break;
        }
        for (ssize_t done = 0; done < n;) {
            ssize_t m = write(out, buf + done, (size_t)(n - done));
            if (m < 0) {
                SayErr("cp: error writing '%s': %s", dst, strerror(errno));
                ok = false;
                break;
            }
            done += m;
        }
        if (!ok) break;
    }
    if (close(in) != 0) SayErr("cp: warning: closing '%s': %s", src, strerror(errno));
    if (close(out) != 0 && ok) {
        SayErr("cp: error writing '%s': %s", dst, strerror(errno));
        ok = false;
    }
    return ok;
}

// `cp -R src/. dst/` (dst is an existing folder): every entry of src, dot files included, merged into dst. A
// folder that exists in dst is entered, a missing one is created with its source mode; a file is overwritten
// in place; a symlink is copied as a symlink. Files in dst that src doesn't have are kept.
static bool CopyInto(const char *src, const char *dst)
{
    Nob_File_Paths children = {0};
    if (!nob_read_entire_dir(src, &children)) return false;
    bool ok = true;
    for (size_t i = 0; i < children.count && ok; i++) {
        const char *name = children.items[i];
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        size_t mark = nob_temp_save();
        const char *from = nob_temp_sprintf("%s/%s", src, name);
        const char *to = nob_temp_sprintf("%s/%s", dst, name);
        struct stat st, dt;
        bool exists = lstat(to, &dt) == 0;
        if (lstat(from, &st) != 0) {
            SayErr("cp: cannot stat '%s': %s", from, strerror(errno));
            ok = false;
        } else if (S_ISDIR(st.st_mode)) {
            // a folder: create it unless it is there, then merge its entries
            if (exists && !S_ISDIR(dt.st_mode)) {
                SayErr("cp: cannot overwrite non-directory '%s' with directory '%s'", to, from);
                ok = false;
            } else if (!exists && mkdir(to, st.st_mode & 07777) != 0) {
                SayErr("cp: cannot create directory '%s': %s", to, strerror(errno));
                ok = false;
            } else {
                ok = CopyInto(from, to);
            }
        } else if (S_ISLNK(st.st_mode)) {
            // a symlink: a link with the same target (an entry of that name already there is an error)
            char target[PATH_MAX];
            ssize_t n = readlink(from, target, sizeof target - 1);
            if (n < 0 || (target[n] = '\0', symlink(target, to) != 0)) {
                SayErr("cp: cannot create symbolic link '%s': %s", to, strerror(errno));
                ok = false;
            }
        } else if (S_ISREG(st.st_mode)) {
            ok = CopyFile(from, to);
        } else {
            SayErr("cp: '%s': not a regular file, directory or symbolic link", from);
            ok = false;
        }
        nob_temp_rewind(mark);
    }
    nob_da_free(children);
    return ok;
}

// #endregion

// #region The build

// This folder (absolute, no trailing slash), from this program's own path (<folder>/build/nob).
static const char *gHere;

// The path relative to this folder (for messages): unchanged when it isn't under it.
static const char *Relative(const char *path)
{
    size_t n = strlen(gHere);
    if (strncmp(path, gHere, n) == 0 && path[n] == '/') return path + n + 1;
    return path;
}

// The map package's entries copied into dst, but runtime/, the map's code
static bool CopyPackage(const char *src, const char *dst)
{
    Nob_File_Paths names = {0};
    if (!nob_read_entire_dir(src, &names)) return false;
    bool ok = true;
    for (size_t i = 0; i < names.count && ok; i++) {
        const char *name = names.items[i];
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || strcmp(name, "runtime") == 0) continue;
        const char *from = nob_temp_sprintf("%s/%s", src, name), *to = nob_temp_sprintf("%s/%s", dst, name);
        struct stat st;
        if (stat(from, &st) == 0 && S_ISDIR(st.st_mode)) ok = MkdirP(to) && CopyInto(from, to);
        else ok = CopyFile(from, to);
    }
    nob_da_free(names);
    return ok;
}

// What the target decides (set in main()): the compiler, the program's path and the link flags after -L<dir>.
static bool gWin;
static bool gWeb;
static bool gAndroid;
static bool gAndroidWeb;
static Nob_Cmd gCflags;
static Nob_Cmd gSources;
static const char *gExe;

// The map's own code, <map>/runtime/map.c (NULL: the package has none): one file, which includes the others of
// its folder
static const char *gMapCode;

// Finds the map's code and adds what tells viewer.c about it to gCflags. False when the file names another
// map's entry point: the package was renamed
static bool FindMapCode(void)
{
    const char *file = nob_temp_sprintf("%s/%s/runtime/map.c", gHere, MAP_NAME);
    if (!IsFile(file)) return true;
    char *ident = nob_temp_strdup(MAP_NAME);
    for (char *c = ident; *c; c++) if (!isalnum((unsigned char)*c)) *c = '_';
    Nob_String_Builder text = {0};
    if (!nob_read_entire_file(file, &text)) return false;
    nob_sb_append_null(&text);
    bool ok = true;
    for (const char *p = text.items; ok && (p = strstr(p, "\nMS_MAP_CODE(")) != NULL; ) {
        p += strlen("\nMS_MAP_CODE(");
        while (*p == ' ') p++;
        size_t n = 0;
        while (isalnum((unsigned char)p[n]) || p[n] == '_') n++;
        ok = n == strlen(ident) && strncmp(p, ident, n) == 0;
        if (!ok) SayErr("%s: MS_MAP_CODE(%.*s, ...): this map is called %s, so write MS_MAP_CODE(%s, ...)", file, (int)n, p, MAP_NAME, ident);
    }
    nob_sb_free(text);
    gMapCode = file;
    nob_cmd_append(&gCflags, nob_temp_sprintf("-DMAP_CODE=MS_MapCode_%s", ident));
    return ok;
}

// Compiles the map's code into `object` (nothing without one). Its functions have a fixed list of
// parameters, and few use them all: -Wno-unused-parameter
static bool CompileMapCode(const char *cc, const char *object, const char *const *extra)
{
    if (!gMapCode) return true;
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, cc);
    nob_da_append_many(&cmd, gCflags.items, gCflags.count);
    nob_cmd_append(&cmd, "-Wno-unused-parameter");
    for (size_t i = 0; extra && extra[i]; i++) nob_cmd_append(&cmd, extra[i]);
    nob_cmd_append(&cmd, "-c", gMapCode, "-o", object);
    bool ok = MkdirP(nob_temp_dir_name(object)) && Run(&cmd, NULL);
    nob_cmd_free(cmd);
    return ok;
}

// Compiles and links the viewer against the R3D, raylib and assimp libraries in `libDir`; true when the
// compiler succeeded (its own messages say why not).
static bool Link(const char *libDir)
{
    Nob_Cmd cmd = {0};
    const char *mapObject = nob_temp_sprintf("%s/build/%s-obj/map_code.o", gHere, gWin ? "win" : "linux");
    if (gWin) {
        if (!CompileMapCode("x86_64-w64-mingw32-gcc", mapObject, NULL)) return false;
        // -static: libgcc, libstdc++ (assimp) and winpthread go into the .exe too, leaving only system DLLs
        // (opengl32, gdi32, winmm, ...); -s strips it
        nob_cmd_append(&cmd, "x86_64-w64-mingw32-gcc");
        nob_da_append_many(&cmd, gCflags.items, gCflags.count);
        nob_da_append_many(&cmd, gSources.items, gSources.count);
        if (gMapCode) nob_cmd_append(&cmd, mapObject);
        nob_cmd_append(&cmd, "-o", gExe, "-s", "-static", nob_temp_sprintf("-L%s", libDir), "-lr3d", "-lraylib",
                       "-lassimp", "-lzlibstatic", "-lstdc++", "-lopengl32", "-lgdi32", "-lwinmm", "-lshell32", "-lm");
    } else {
        const char *cc = getenv("CC") && *getenv("CC") ? getenv("CC") : "cc";
        if (!CompileMapCode(cc, mapObject, NULL)) return false;
        nob_cmd_append(&cmd, cc);
        nob_da_append_many(&cmd, gCflags.items, gCflags.count);
        nob_da_append_many(&cmd, gSources.items, gSources.count);
        if (gMapCode) nob_cmd_append(&cmd, mapObject);
        nob_cmd_append(&cmd, "-o", gExe, nob_temp_sprintf("-L%s", libDir), "-lr3d", "-lraylib", "-lassimp",
                       "-lzlibstatic", "-lstdc++", "-lGL", "-lm", "-lpthread", "-ldl");
    }
    bool ok = Run(&cmd, NULL);
    nob_cmd_free(cmd);
    return ok;
}

// R3D with its vendored raylib and assimp as static libraries, built with CMake in `dir` from r3d/: configured
// once (when dir has no CMakeCache.txt yet), then an incremental build on every call. `args` are the configure
// arguments. Exits 1 with the step's log when configuring or building fails.
static void BuildR3D(const char *dir, Nob_Cmd *args)
{
    if (!MkdirP(dir)) exit(1);
    const char *r3d = nob_temp_sprintf("%s/r3d", gHere);

    // configure: cmake -S r3d -B <dir> <args> > <dir>/configure.log 2>&1, the whole log when it fails
    if (!IsFile(nob_temp_sprintf("%s/CMakeCache.txt", dir))) {
        Say("configuring R3D in %s ...", Relative(dir));
        const char *log = nob_temp_sprintf("%s/configure.log", dir);
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, "cmake", "-S", r3d, "-B", dir);
        nob_da_append_many(&cmd, args->items, args->count);
        if (!Run(&cmd, log)) {
            PrintLog(log, 0);
            exit(1);
        }
        nob_cmd_free(cmd);
    }

    // build: cmake --build <dir> -j<online CPUs> > <dir>/build.log 2>&1, its last 50 lines when it fails
    const char *log = nob_temp_sprintf("%s/build.log", dir);
    Say("building R3D, raylib and assimp from source (log: %s) ...", Relative(log));
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, "cmake", "--build", dir, nob_temp_sprintf("-j%ld", cpus > 0 ? cpus : 4));
    if (!Run(&cmd, log)) {
        PrintLog(log, 50);
        exit(1);
    }
    nob_cmd_free(cmd);
}

// #endregion

// #region The web build

// Emscripten's folder (the one holding emcc): from PATH, else from $EMSDK; NULL when neither has it.
static const char *EmscriptenDir(void)
{
    const char *path = getenv("PATH");
    for (const char *p = path; p && *p;) {
        size_t n = strcspn(p, ":");
        const char *emcc = nob_temp_sprintf("%.*s/emcc", (int)n, p);
        // (resolved: a distribution's /usr/bin/emcc links into the folder with the CMake toolchain file)
        char *real = n > 0 && access(emcc, X_OK) == 0 ? realpath(emcc, NULL) : NULL;
        if (real) {
            const char *dir = nob_temp_dir_name(real);
            free(real);
            return dir;
        }
        p += n + (p[n] == ':');
    }
    const char *emsdk = getenv("EMSDK");
    if (!emsdk || !*emsdk) return NULL;
    const char *dir = nob_temp_sprintf("%s/upstream/emscripten", emsdk);
    return access(nob_temp_sprintf("%s/emcc", dir), X_OK) == 0 ? dir : NULL;
}

// The first word of a small text file (a temp string); "" when there is none.
static const char *FirstWord(const char *path)
{
    Nob_String_Builder sb = {0};
    if (!IsFile(path) || !nob_read_entire_file(path, &sb)) return "";
    nob_sb_append_null(&sb);
    sb.items[strcspn(sb.items, " \t\r\n")] = '\0';
    const char *word = nob_temp_strdup(sb.items);
    nob_sb_free(sb);
    return word;
}

// `name` ends with `ext`, in any letter case.
static bool HasExtension(const char *name, const char *ext)
{
    size_t n = strlen(name), e = strlen(ext);
    return n > e && strcasecmp(name + n - e, ext) == 0;
}

// A licence text of the map package, by its name (the same words the export copies them by).
static bool IsLicence(const char *name)
{
    return strcasestr(name, "license") || strcasestr(name, "licence") || strcasestr(name, "copying");
}

// Such a file that is only text to read: the program never opens it. (A texture may be named
// license_plate.png.)
static bool IsLicenceText(const char *name)
{
    static const char *const text[] = {".txt", ".md", ".html", ".pdf", ".rst"};
    if (!IsLicence(name)) return false;
    for (size_t i = 0; i < NOB_ARRAY_LEN(text); i++) if (HasExtension(name, text[i])) return true;
    return !strchr(name, '.');
}

// Empties a folder this program filled (a file that is no longer in the package would stay otherwise).
static bool EmptyFolder(const char *folder)
{
    Nob_File_Paths names = {0};
    if (!nob_read_entire_dir(folder, &names)) return false;
    bool ok = true;
    for (size_t i = 0; i < names.count && ok; i++) {
        if (strcmp(names.items[i], ".") == 0 || strcmp(names.items[i], "..") == 0) continue;
        const char *path = nob_temp_sprintf("%s/%s", folder, names.items[i]);
        struct stat st;
        if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) ok = EmptyFolder(path);
        if (ok && remove(path) != 0) {
            SayErr("cannot remove '%s': %s", path, strerror(errno));
            ok = false;
        }
    }
    nob_da_free(names);
    return ok;
}

static int CompareNames(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// The package's files for the web and for Android, from <folder>/<rel> down, in name order: what the program reads
// goes into `files` (its path in the package); the licence texts and ASSETS.md, which whoever passes the program on
// needs, go to <licences>/<rel>. The rest stays out: the map's source text (.map), notes (.md), its code
// (runtime/), hidden files.
static bool PackPackage(const char *folder, const char *rel, const char *licences, Nob_File_Paths *files)
{
    Nob_File_Paths names = {0};
    if (!nob_read_entire_dir(*rel ? nob_temp_sprintf("%s/%s", folder, rel) : folder, &names)) return false;
    qsort(names.items, names.count, sizeof(*names.items), CompareNames);
    bool ok = true;
    for (size_t i = 0; i < names.count && ok; i++) {
        const char *name = names.items[i];
        if (name[0] == '.' || (!*rel && strcmp(name, "runtime") == 0)) continue;     // (its code is compiled in)
        const char *at = *rel ? nob_temp_sprintf("%s/%s", rel, name) : name;
        const char *from = nob_temp_sprintf("%s/%s", folder, at);
        struct stat st;
        if (stat(from, &st) != 0) {
            SayErr("cannot read '%s': %s", from, strerror(errno));
            ok = false;
        } else if (S_ISDIR(st.st_mode)) {
            ok = PackPackage(folder, at, licences, files);
            continue;
        }
        if (ok && (IsLicence(name) || strcmp(at, "ASSETS.md") == 0)) {
            const char *to = nob_temp_sprintf("%s/%s", licences, at);
            ok = MkdirP(nob_temp_dir_name(to)) && CopyFile(from, to);
        }
        // (a texture pack holds BC7, which neither a browser nor a phone has)
        if (ok && !IsLicenceText(name) && !HasExtension(name, ".map") && !HasExtension(name, ".md") && !HasExtension(name, ".mapt"))
            nob_da_append(files, nob_temp_strdup(at));
    }
    nob_da_free(names);
    return ok;
}

// --preload-file <file>@<path in the page>: the file goes into index.data. An '@' of a path itself is written twice
static void AppendPreload(Nob_Cmd *link, const char *from, const char *to)
{
    Nob_String_Builder arg = {0};
    const char *parts[] = {from, to};
    for (size_t k = 0; k < NOB_ARRAY_LEN(parts); k++) {
        if (k > 0) nob_da_append(&arg, '@');
        for (const char *c = parts[k]; *c; c++) {
            if (*c == '@') nob_da_append(&arg, '@');
            nob_da_append(&arg, *c);
        }
    }
    nob_sb_append_null(&arg);
    nob_cmd_append(link, "--preload-file", nob_temp_strdup(arg.items));
    nob_sb_free(arg);
}

// Writes <out>/index.html from page.html: the sizes of the files it downloads, and a number made from their
// content, so that a browser never mixes the files of two builds.
static bool WritePage(const char *out)
{
    const char *files[] = {"index.wasm", "index.data", "index.js"};
    size_t sizes[NOB_ARRAY_LEN(files)];
    unsigned long long hash = 14695981039346656037ULL;      // FNV-1a 64
    for (size_t i = 0; i < NOB_ARRAY_LEN(files); i++) {
        Nob_String_Builder sb = {0};
        if (!nob_read_entire_file(nob_temp_sprintf("%s/%s", out, files[i]), &sb)) return false;
        sizes[i] = sb.count;
        for (size_t k = 0; k < sb.count; k++) hash = (hash ^ (unsigned char)sb.items[k]) * 1099511628211ULL;
        nob_sb_free(sb);
    }
    const char *values[][2] = {
        {"@WASM_BYTES@", nob_temp_sprintf("%zu", sizes[0])},
        {"@DATA_BYTES@", nob_temp_sprintf("%zu", sizes[1])},
        {"@BUILD@", nob_temp_sprintf("%016llx", hash)},
    };
    Nob_String_Builder page = {0}, html = {0};
    if (!nob_read_entire_file(nob_temp_sprintf("%s/page.html", gHere), &page)) return false;
    nob_sb_append_null(&page);
    for (const char *p = page.items; *p;) {
        size_t k = 0;
        while (k < NOB_ARRAY_LEN(values) && strncmp(p, values[k][0], strlen(values[k][0])) != 0) k++;
        if (k < NOB_ARRAY_LEN(values)) {
            nob_sb_append_cstr(&html, values[k][1]);
            p += strlen(values[k][0]);
        } else nob_da_append(&html, *p++);
    }
    bool ok = nob_write_entire_file(nob_temp_sprintf("%s/index.html", out), html.items, html.count);
    nob_sb_free(page);
    nob_sb_free(html);
    return ok;
}

// ./build.sh --web: build/web/ (index.html, .js, .wasm, .data and LICENSES/), a folder any web server can serve.
static int BuildWeb(bool fromSource)
{
    const char *em = EmscriptenDir();
    const char *version = "";
    if (!MkdirP(nob_temp_sprintf("%s/build/web-obj", gHere))) return 1;
    if (em) {
        const char *log = nob_temp_sprintf("%s/build/web-obj/emscripten-version.txt", gHere);
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, nob_temp_sprintf("%s/emcc", em), "-dumpversion");
        if (Run(&cmd, log)) version = FirstWord(log);
        nob_cmd_free(cmd);
    }
    if (!isdigit((unsigned char)version[0])) {
        SayErr("%s needs Emscripten (emcc), %s.", gAndroidWeb ? "--android-web" : "--web", em ? "and the one found doesn't run" :
               "and it is neither on PATH nor in $EMSDK");
        SayErr("Install it once:  git clone https://github.com/emscripten-core/emsdk ~/emsdk");
        SayErr("                  cd ~/emsdk && ./emsdk install latest && ./emsdk activate latest");
        SayErr("then in this shell: . ~/emsdk/emsdk_env.sh");
        if (gAndroidWeb) SayErr("Or copy a finished build/web/ folder of this map from another computer here: without Emscripten, --android-web packs it as it is.");
        return 1;
    }
    const char *out = nob_temp_sprintf("%s/build/web", gHere);
    const char *licences = nob_temp_sprintf("%s/LICENSES", out);
    if (!MkdirP(licences) || !EmptyFolder(licences)) return 1;

    // The viewer and the runtime. gnu11: Emscripten's EM_JS; -fwasm-exceptions: as the libraries are built
    // (assimp throws C++ exceptions)
    const char *names[] = {"viewer", "touch", "monolith_scene", "monolith_lod", "monolith_occlusion", "monolith_texpack", "monolith_texstream"};
    Nob_Cmd objects = {0};
    for (size_t i = 0; i < NOB_ARRAY_LEN(names); i++) {
        const char *object = nob_temp_sprintf("%s/build/web-obj/%s.o", gHere, names[i]);
        Say("compiling %s.c ...", names[i]);
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, nob_temp_sprintf("%s/emcc", em));
        nob_da_append_many(&cmd, gCflags.items, gCflags.count);
        nob_cmd_append(&cmd, "-std=gnu11", "-fwasm-exceptions", "-c", nob_temp_sprintf("%s/%s.c", gHere, names[i]),
                       "-o", object);
        if (!Run(&cmd, NULL)) return 1;
        nob_cmd_free(cmd);
        nob_cmd_append(&objects, object);
    }

    if (gMapCode) {
        const char *object = nob_temp_sprintf("%s/build/web-obj/map_code.o", gHere);
        const char *extra[] = {"-std=gnu11", "-fwasm-exceptions", NULL};
        Say("compiling %s/runtime/map.c ...", MAP_NAME);
        if (!CompileMapCode(nob_temp_sprintf("%s/emcc", em), object, extra)) return 1;
        nob_cmd_append(&objects, object);
    }

    // The map package, and every licence text next to the page: R3D's, raylib's ..., Emscripten's own (its C
    // library is linked in) and the map's
    Nob_File_Paths files = {0};
    const char *texts = nob_temp_sprintf("%s/LICENSES", gHere);
    if ((nob_file_exists(texts) == 1 && !CopyInto(texts, licences)) ||
        !PackPackage(nob_temp_sprintf("%s/%s", gHere, MAP_NAME), "", nob_temp_sprintf("%s/%s", licences, MAP_NAME),
                     &files)) return 1;
    const char *emLicences[][2] = {{"LICENSE", "emscripten.txt"}, {"system/lib/libc/musl/COPYRIGHT", "musl.txt"}};
    for (size_t i = 0; i < NOB_ARRAY_LEN(emLicences); i++) {
        const char *from = nob_temp_sprintf("%s/%s", em, emLicences[i][0]);
        if (IsFile(from) && !CopyFile(from, nob_temp_sprintf("%s/%s", licences, emLicences[i][1]))) return 1;
    }

    // The link, as C++ (assimp): WebGL 2 only, raylib's GLFW from Emscripten, memory that grows with the map;
    // page.html starts main() itself (INVOKE_RUN=0, callMain) and sets these fields of Module
    Nob_Cmd link = {0};
    nob_cmd_append(&link, nob_temp_sprintf("%s/em++", em), "-O2", "-fwasm-exceptions");
    nob_da_append_many(&link, objects.items, objects.count);
    nob_cmd_append(&link, "-o", nob_temp_sprintf("%s/index.js", out), "-sENVIRONMENT=web",
                   "-sMIN_WEBGL_VERSION=2", "-sMAX_WEBGL_VERSION=2", "-sUSE_GLFW=3",
                   "-sALLOW_MEMORY_GROWTH", "-sMAXIMUM_MEMORY=4GB", "-sSTACK_SIZE=1MB",
                   "-sINVOKE_RUN=0", "-sEXPORTED_RUNTIME_METHODS=callMain",
                   "-sINCOMING_MODULE_JS_API=canvas,print,printErr,onAbort,onRuntimeInitialized,wasmBinary");
    for (size_t i = 0; i < files.count; i++)
        AppendPreload(&link, nob_temp_sprintf("%s/%s/%s", gHere, MAP_NAME, files.items[i]), nob_temp_sprintf("/%s/%s", MAP_NAME, files.items[i]));

    // The libraries: the prebuilt ones only from this very Emscripten version (its C library and the code its
    // compiler writes change between versions), else built from r3d/ into a folder of that version
    const char *libs[] = {"-lr3d", "-lraylib", "-lassimp", "-lzlibstatic"};
    const char *prebuilt = nob_temp_sprintf("%s/prebuilt/web/lib", gHere);
    size_t base = link.count;
    bool linked = false;
    if (!fromSource && IsFile(nob_temp_sprintf("%s/libr3d.a", prebuilt))) {
        const char *with = FirstWord(nob_temp_sprintf("%s/emscripten-version.txt", prebuilt));
        if (strcmp(with, version) != 0) {
            Say("the prebuilt libraries are from Emscripten %s and this is %s: building them from r3d/ instead",
                *with ? with : "(unknown)", version);
        } else {
            Say("linking against the prebuilt libraries (prebuilt/web/lib) ...");
            nob_cmd_append(&link, nob_temp_sprintf("-L%s", prebuilt));
            nob_da_append_many(&link, libs, NOB_ARRAY_LEN(libs));
            Nob_Cmd cmd = {0};
            nob_da_append_many(&cmd, link.items, link.count);
            linked = Run(&cmd, NULL);
            nob_cmd_free(cmd);
            link.count = base;
            if (!linked) SayErr("linking against the prebuilt libraries failed (see above): building them from r3d/ instead");
        }
    }
    if (!linked) {
        // raylib's web platform on OpenGL ES 3.0 (= WebGL 2), without its own screenshot key (F12)
        const char *dir = nob_temp_sprintf("%s/build/r3d-web-%s", gHere, version);
        Nob_Cmd args = {0};
        nob_cmd_append(&args, nob_temp_sprintf("-DCMAKE_TOOLCHAIN_FILE=%s/cmake/Modules/Platform/Emscripten.cmake", em),
                       "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_SHARED_LIBS=OFF",
                       "-DPLATFORM=Web", "-DOPENGL_VERSION=ES 3.0",
                       "-DCMAKE_C_FLAGS=-fwasm-exceptions", "-DCMAKE_CXX_FLAGS=-fwasm-exceptions",
                       "-DR3D_RAYLIB_VENDORED=ON", "-DR3D_ASSIMP_VENDORED=ON", "-DASSIMP_BUILD_ZLIB=ON",
                       "-DASSIMP_BUILD_MINIZIP=ON", "-DR3D_BUILD_EXAMPLES=OFF", "-DR3D_GPU_PROFILER=OFF",
                       "-DR3D_WARNINGS_AS_ERRORS=OFF", "-DCUSTOMIZE_BUILD=ON", "-DSUPPORT_SCREEN_CAPTURE=OFF");
        BuildR3D(dir, &args);
        Say("linking ...");
        nob_cmd_append(&link, nob_temp_sprintf("-L%s/lib", dir));
        nob_da_append_many(&link, libs, NOB_ARRAY_LEN(libs));
        if (!Run(&link, NULL)) return 1;
    }
    if (!WritePage(out)) return 1;
    Say("built: build/web/ (a web page: put the folder on any web server; to try it here: "
        "python3 -m http.server 8000 --bind 127.0.0.1 --directory build/web, then open http://localhost:8000/)");
    return 0;
}

// #endregion

// #region The Android build

// The lowest Android version the app starts on: Android 8.0. From here on icons have one format (adaptive, drawn
// from XML: no pictures in five sizes), and the libraries are built for it. monolith's own ./build.sh --android has
// the same number: keep the two in step.
#define ANDROID_API "26"
// The version the app is made for: what Google Play asks of new apps
#define ANDROID_TARGET_API "35"

// What the command line may set
static struct {
    const char *package, *label, *icon, *version, *quality;
} gApp;

// The newest folder <parent>/<name> whose name (or what follows its last '-') starts with a number of at least
// `least` and that holds `file`; NULL when there is none
static const char *NewestFolder(const char *parent, const char *file, int least)
{
    Nob_File_Paths names = {0};
    if (nob_file_exists(parent) != 1 || !nob_read_entire_dir(parent, &names)) return NULL;
    const char *best = NULL;
    double bestVersion = least;
    for (size_t i = 0; i < names.count; i++) {
        const char *dash = strrchr(names.items[i], '-');
        double version = atof(dash ? dash + 1 : names.items[i]);
        const char *dir = nob_temp_sprintf("%s/%s", parent, names.items[i]);
        if (version < bestVersion || !IsFile(nob_temp_sprintf("%s/%s", dir, file))) continue;
        best = dir;
        bestVersion = version;
    }
    nob_da_free(names);
    return best;
}

// The tools of an Android build
typedef struct {
    const char *ndk, *ndkVersion;   // the C compiler's kit
    const char *tools, *platform;   // the SDK's build-tools/<version> and platforms/android-<n>/android.jar
    const char *java;               // the folder with jar, javac and keytool, "" for PATH
} AndroidTools;

static const char *EnvPath(const char *name)
{
    const char *value = getenv(name);
    return value && *value ? value : NULL;
}

// Finds them, the NDK only when `native`; false after saying what `option` needs installed
static bool FindAndroidTools(AndroidTools *t, const char *option, bool native)
{
    const char *sdk = EnvPath("ANDROID_HOME"), *ndk = EnvPath("ANDROID_NDK_HOME"), *java = EnvPath("JAVA_HOME");
    bool ok = true;
    if (!sdk) sdk = EnvPath("ANDROID_SDK_ROOT");
    if (!ndk && sdk) ndk = NewestFolder(nob_temp_sprintf("%s/ndk", sdk), "source.properties", 27);
    if (native && ndk && IsFile(nob_temp_sprintf("%s/source.properties", ndk))) {
        Nob_String_Builder sb = {0};
        if (nob_read_entire_file(nob_temp_sprintf("%s/source.properties", ndk), &sb)) {
            nob_sb_append_null(&sb);
            const char *at = strstr(sb.items, "Pkg.Revision = ");
            if (at) t->ndkVersion = nob_temp_sprintf("%.*s", (int)strcspn(at + 15, " \r\n"), at + 15);
        }
        nob_sb_free(sb);
    }
    t->ndk = ndk;
    if (native && (!t->ndkVersion || atoi(t->ndkVersion) < 27)) {
        SayErr("%s needs the Android NDK, r27 or newer (%s).", option, !ndk ? "neither $ANDROID_NDK_HOME nor $ANDROID_HOME/ndk has one"
               : t->ndkVersion ? nob_temp_sprintf("%s is %s", ndk, t->ndkVersion) : nob_temp_sprintf("%s is none", ndk));
        ok = false;
    }
    t->tools = sdk ? NewestFolder(nob_temp_sprintf("%s/build-tools", sdk), "aapt2", 35) : NULL;
    if (!t->tools) {
        SayErr("%s needs the Android SDK's build tools, 35 or newer (%s).", option, sdk ? nob_temp_sprintf("none in %s/build-tools", sdk) : "$ANDROID_HOME is not set");
        ok = false;
    }
    const char *platform = sdk ? NewestFolder(nob_temp_sprintf("%s/platforms", sdk), "android.jar", atoi(ANDROID_TARGET_API)) : NULL;
    if (!platform) {
        SayErr("%s needs the Android SDK's platform " ANDROID_TARGET_API " or newer (%s).", option, sdk ? nob_temp_sprintf("none in %s/platforms", sdk) : "$ANDROID_HOME is not set");
        ok = false;
    } else t->platform = nob_temp_sprintf("%s/android.jar", platform);
    t->java = java ? nob_temp_sprintf("%s/bin/", java) : "";
    bool jdk = java && access(nob_temp_sprintf("%s/bin/jar", java), X_OK) == 0 &&
               access(nob_temp_sprintf("%s/bin/javac", java), X_OK) == 0 && access(nob_temp_sprintf("%s/bin/keytool", java), X_OK) == 0;
    if (!java) {
        const char *path = getenv("PATH");
        for (const char *p = path; p && *p && !jdk; p += strcspn(p, ":"), p += *p == ':')
            jdk = access(nob_temp_sprintf("%.*s/jar", (int)strcspn(p, ":"), p), X_OK) == 0 &&
                  access(nob_temp_sprintf("%.*s/javac", (int)strcspn(p, ":"), p), X_OK) == 0;
    }
    if (!jdk) {
        SayErr("%s needs a Java development kit, 17 or newer (%s).", option, java ? nob_temp_sprintf("$JAVA_HOME, %s, has no bin/jar, bin/javac and bin/keytool", java) : "$JAVA_HOME is not set and PATH has no jar and javac");
        ok = false;
    }
    if (!ok) {
        SayErr("Android Studio installs them all (Settings, Android SDK: a platform, the build tools%s).", native ? ", \"NDK (Side by side)\"" : "");
        SayErr("Then: export ANDROID_HOME=<the SDK's folder>  JAVA_HOME=<a JDK; Android Studio has one in jbr/>");
    }
    return ok;
}

// The app's name for Android, monolith.map.<map>: small letters, digits and '_', a letter first
static const char *DefaultPackage(void)
{
    char *name = nob_temp_strdup(MAP_NAME);
    for (char *c = name; *c; c++) *c = isalnum((unsigned char)*c) ? (char)tolower((unsigned char)*c) : '_';
    return nob_temp_sprintf("monolith.map.%s%s", isalpha((unsigned char)name[0]) ? "" : "m", name);
}

// At least two parts, each a letter and then letters, digits and '_'
static bool IsPackageName(const char *name)
{
    int parts = 0;
    for (const char *p = name; ; p++) {
        if (!isalpha((unsigned char)*p)) return false;
        while (isalnum((unsigned char)*p) || *p == '_') p++;
        parts++;
        if (*p == '\0') return parts > 1;
        if (*p != '.') return false;
    }
}

// The name under the icon: the map's, as words
static const char *DefaultLabel(void)
{
    char *name = nob_temp_strdup(MAP_NAME);
    for (char *c = name; *c; c++) if (*c == '_' || *c == '-') *c = ' ';
    name[0] = (char)toupper((unsigned char)name[0]);
    return name;
}

// Fills in what the command line left out (the package's name ends in `suffix`) and checks the rest; 0, or the exit
// code after saying what is wrong
static int CheckApp(const char *suffix)
{
    if (!gApp.package) gApp.package = nob_temp_sprintf("%s%s", DefaultPackage(), suffix);
    if (!gApp.label) gApp.label = DefaultLabel();
    if (!gApp.version) gApp.version = "1";
    if (!IsPackageName(gApp.package)) {
        SayErr("--package %s: an app's name for Android has two or more parts of letters, digits and '_', each with a letter first (com.example.game)", gApp.package);
        return 2;
    }
    if (gApp.version[strspn(gApp.version, "0123456789")] || atoi(gApp.version) < 1) { SayErr("--version %s: a whole number from 1 on, higher for every release", gApp.version); return 2; }
    if (!gApp.quality) gApp.quality = "low";
    const char *presets[] = {"potato", "low", "medium", "high", "ultra"};
    bool known = false;
    for (size_t i = 0; i < NOB_ARRAY_LEN(presets); i++) known |= strcmp(gApp.quality, presets[i]) == 0;
    if (!known) { SayErr("--quality %s: potato, low, medium, high or ultra (what the app starts with)", gApp.quality); return 2; }
    if (gApp.icon && !IsFile(gApp.icon)) { SayErr("--icon %s: no such file", gApp.icon); return 1; }
    return 0;
}

// `text` for an XML attribute
static const char *XmlText(const char *text)
{
    Nob_String_Builder sb = {0};
    for (const char *c = text; *c; c++) {
        // aapt2 reads a leading @ or ? as a reference to a resource, and a backslash as the start of an escape
        if (*c == '\\' || (c == text && (*c == '@' || *c == '?'))) nob_da_append(&sb, '\\');
        if (*c == '&') nob_sb_append_cstr(&sb, "&amp;");
        else if (*c == '<') nob_sb_append_cstr(&sb, "&lt;");
        else if (*c == '"') nob_sb_append_cstr(&sb, "&quot;");
        else nob_da_append(&sb, *c);
    }
    nob_sb_append_null(&sb);
    const char *result = nob_temp_strdup(sb.items);
    nob_sb_free(sb);
    return result;
}

static bool WriteText(const char *path, const char *text)
{
    return MkdirP(nob_temp_dir_name(path)) && nob_write_entire_file(path, text, strlen(text));
}

// The manifest, and the icon: the PNG given, or three blocks drawn by Android itself from this XML. `web`: for the app
// around the web page (WebApp.java), else for the native one
static bool WriteManifest(const char *work, bool debuggable, bool web)
{
    // (the browser's part of Android stays offline too: no usage statistics, no list of dangerous sites)
    const char *forApp = web ? nob_temp_sprintf(
        "    <meta-data android:name=\"quality\" android:value=\"%s\"/>\n"
        "    <meta-data android:name=\"android.webkit.WebView.MetricsOptOut\" android:value=\"true\"/>\n"
        "    <meta-data android:name=\"android.webkit.WebView.EnableSafeBrowsing\" android:value=\"false\"/>\n", gApp.quality) : "";
    const char *manifest = nob_temp_sprintf(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<manifest xmlns:android=\"http://schemas.android.com/apk/res/android\" package=\"%s\" android:versionCode=\"%s\" android:versionName=\"%s\">\n"
        "  <uses-sdk android:minSdkVersion=\"" ANDROID_API "\" android:targetSdkVersion=\"" ANDROID_TARGET_API "\"/>\n"
        "  <uses-feature android:glEsVersion=\"0x00030000\" android:required=\"true\"/>\n"
        "  <uses-feature android:name=\"android.hardware.touchscreen\" android:required=\"false\"/>\n"
        "  <application android:label=\"%s\" android:icon=\"@mipmap/icon\" android:hasCode=\"true\" android:debuggable=\"%s\"\n"
        "      android:allowBackup=\"false\" android:extractNativeLibs=\"false\" android:isGame=\"true\" android:appCategory=\"game\"\n"
        "      android:theme=\"@style/app\">\n%s"
        "    <activity android:name=\"%s\" android:exported=\"true\" android:launchMode=\"singleTask\"\n"
        "        android:screenOrientation=\"sensorLandscape\" android:resizeableActivity=\"false\"\n"
        "        android:configChanges=\"orientation|keyboardHidden|keyboard|navigation|screenSize|screenLayout|smallestScreenSize|density|uiMode|fontScale|layoutDirection|locale\">\n%s"
        "      <intent-filter><action android:name=\"android.intent.action.MAIN\"/><category android:name=\"android.intent.category.LAUNCHER\"/></intent-filter>\n"
        // (a Game Loop test of Firebase Test Lab: android.h, AndroidTestLoop)
        "      <intent-filter><action android:name=\"com.google.intent.action.TEST_LOOP\"/><category android:name=\"android.intent.category.DEFAULT\"/>"
        "<data android:mimeType=\"application/javascript\"/></intent-filter>\n"
        "    </activity>\n"
        "  </application>\n"
        "</manifest>\n",
        gApp.package, gApp.version, gApp.version, XmlText(gApp.label), debuggable ? "true" : "false",
        forApp, web ? "monolith.WebApp" : "android.app.NativeActivity",
        web ? "" : "      <meta-data android:name=\"android.app.lib_name\" android:value=\"viewer\"/>\n");
    // (the picture goes under the camera hole too, on Android 9 and later: values-v28)
    static const char style[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<resources>\n"
        "  <style name=\"app\" parent=\"@android:style/Theme.NoTitleBar.Fullscreen\">\n"
        "    <item name=\"android:windowBackground\">@android:color/black</item>\n%s"
        "  </style>\n</resources>\n";
    bool ok = WriteText(nob_temp_sprintf("%s/AndroidManifest.xml", work), manifest) &&
              WriteText(nob_temp_sprintf("%s/res/values/style.xml", work), nob_temp_sprintf(style, "")) &&
              WriteText(nob_temp_sprintf("%s/res/values-v28/style.xml", work), nob_temp_sprintf(style,
                        "    <item name=\"android:windowLayoutInDisplayCutoutMode\">shortEdges</item>\n"));
    if (gApp.icon) {
        const char *to = nob_temp_sprintf("%s/res/mipmap-xxxhdpi/icon.png", work);
        return ok && MkdirP(nob_temp_dir_name(to)) && CopyFile(gApp.icon, to);
    }
    return ok && WriteText(nob_temp_sprintf("%s/res/mipmap-anydpi/icon.xml", work),
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<adaptive-icon xmlns:android=\"http://schemas.android.com/apk/res/android\">\n"
        "  <background android:drawable=\"@drawable/icon_back\"/>\n  <foreground android:drawable=\"@drawable/icon_front\"/>\n"
        "</adaptive-icon>\n") &&
        WriteText(nob_temp_sprintf("%s/res/drawable/icon_back.xml", work),
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<shape xmlns:android=\"http://schemas.android.com/apk/res/android\"><solid android:color=\"#FF20242C\"/></shape>\n") &&
        // A tall block between two low ones, each with a lit top, a front and a side in shade
        WriteText(nob_temp_sprintf("%s/res/drawable/icon_front.xml", work),
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<vector xmlns:android=\"http://schemas.android.com/apk/res/android\" android:width=\"108dp\" android:height=\"108dp\" android:viewportWidth=\"108\" android:viewportHeight=\"108\">\n"
        "  <path android:fillColor=\"#FFF2E6C8\" android:pathData=\"M46,34 L54,30 L62,34 L54,38 Z\"/>\n"
        "  <path android:fillColor=\"#FFC9A66B\" android:pathData=\"M46,34 L54,38 L54,78 L46,74 Z\"/>\n"
        "  <path android:fillColor=\"#FF7A5C3A\" android:pathData=\"M54,38 L62,34 L62,74 L54,78 Z\"/>\n"
        "  <path android:fillColor=\"#FFBFD0D8\" android:pathData=\"M28,58 L36,54 L44,58 L36,62 Z\"/>\n"
        "  <path android:fillColor=\"#FF8A9EA8\" android:pathData=\"M28,58 L36,62 L36,74 L28,70 Z\"/>\n"
        "  <path android:fillColor=\"#FF52636C\" android:pathData=\"M36,62 L44,58 L44,70 L36,74 Z\"/>\n"
        "  <path android:fillColor=\"#FFBFD0D8\" android:pathData=\"M64,58 L72,54 L80,58 L72,62 Z\"/>\n"
        "  <path android:fillColor=\"#FF8A9EA8\" android:pathData=\"M64,58 L72,62 L72,74 L64,70 Z\"/>\n"
        "  <path android:fillColor=\"#FF52636C\" android:pathData=\"M72,62 L80,58 L80,70 L72,74 Z\"/>\n"
        "</vector>\n");
}

// <work>/assets: the map's files in files/, their list files.txt (android.c, AndroidUnpack, says what is in it) and
// every licence text
static bool PackAssets(const char *work, const char *licences)
{
    const char *assets = nob_temp_sprintf("%s/assets", work), *package = nob_temp_sprintf("%s/%s", gHere, MAP_NAME);
    Nob_File_Paths files = {0};
    if (!PackPackage(package, "", nob_temp_sprintf("%s/%s", licences, MAP_NAME), &files)) return false;
    Nob_String_Builder lines = {0};
    unsigned long long hash = 14695981039346656037ULL, total = 0;      // FNV-1a 64
    bool ok = true;
    for (size_t i = 0; i < files.count && ok; i++) {
        Nob_String_Builder sb = {0};
        const char *line, *to = nob_temp_sprintf("%s/files/%s/%s", assets, MAP_NAME, files.items[i]);
        if (strchr(files.items[i], '\n')) { SayErr("%s: a file's name can't have a line break", files.items[i]); ok = false; break; }
        ok = nob_read_entire_file(nob_temp_sprintf("%s/%s", package, files.items[i]), &sb) && MkdirP(nob_temp_dir_name(to)) &&
             nob_write_entire_file(to, sb.items, sb.count);
        line = nob_temp_sprintf("%zu %s/%s\n", sb.count, MAP_NAME, files.items[i]);
        for (const char *c = line; *c; c++) hash = (hash ^ (unsigned char)*c) * 1099511628211ULL;
        for (size_t k = 0; k < sb.count; k++) hash = (hash ^ (unsigned char)sb.items[k]) * 1099511628211ULL;
        total += sb.count;
        nob_sb_append_cstr(&lines, line);
        nob_sb_free(sb);
    }
    nob_sb_append_null(&lines);
    ok = ok && WriteText(nob_temp_sprintf("%s/files.txt", assets), nob_temp_sprintf("%016llx %llu\n%s", hash, total, lines.items)) &&
         MkdirP(nob_temp_sprintf("%s/LICENSES", assets)) && CopyInto(licences, nob_temp_sprintf("%s/LICENSES", assets));
    nob_sb_free(lines);
    nob_da_free(files);
    return ok;
}

// Signs the APK. With $ANDROID_KEYSTORE: your key (its password in $ANDROID_KEYSTORE_PASS, the key's name in
// $ANDROID_KEY_ALIAS, its own password in $ANDROID_KEY_PASS when it has one); apksigner reads the passwords from
// the environment itself, so that they show in no list of processes. Without: the debug key that every Android
// tool on this computer shares, made when there is none: an app signed with another key can't replace this one.
static bool SignApk(const AndroidTools *t, const char *from, const char *to)
{
    Nob_Cmd cmd = {0};
    const char *store = EnvPath("ANDROID_KEYSTORE");
    if (!store) {
        const char *home = EnvPath("HOME");
        if (!home) { SayErr("$HOME is not set: there is no place for the debug key"); return false; }
        store = nob_temp_sprintf("%s/.android/debug.keystore", home);
        if (!IsFile(store)) {
            Say("making a debug key (%s) ...", store);
            nob_cmd_append(&cmd, nob_temp_sprintf("%skeytool", t->java), "-genkeypair", "-keystore", store, "-storepass", "android",
                           "-keypass", "android", "-alias", "androiddebugkey", "-keyalg", "RSA", "-keysize", "2048", "-validity", "10950",
                           "-dname", "CN=Android Debug,O=Android,C=US");
            if (!MkdirP(nob_temp_dir_name(store)) || !Run(&cmd, NULL)) return false;
        }
        nob_cmd_append(&cmd, nob_temp_sprintf("%s/apksigner", t->tools), "-J-enable-native-access=ALL-UNNAMED", "sign", "--ks", store, "--ks-pass", "pass:android",
                       "--ks-key-alias", "androiddebugkey", "--key-pass", "pass:android");
    } else {
        if (!EnvPath("ANDROID_KEYSTORE_PASS")) { SayErr("$ANDROID_KEYSTORE is set, so $ANDROID_KEYSTORE_PASS must hold its password"); return false; }
        nob_cmd_append(&cmd, nob_temp_sprintf("%s/apksigner", t->tools), "-J-enable-native-access=ALL-UNNAMED", "sign", "--ks", store, "--ks-pass", "env:ANDROID_KEYSTORE_PASS");
        if (EnvPath("ANDROID_KEY_ALIAS")) nob_cmd_append(&cmd, "--ks-key-alias", EnvPath("ANDROID_KEY_ALIAS"));
        if (EnvPath("ANDROID_KEY_PASS")) nob_cmd_append(&cmd, "--key-pass", "env:ANDROID_KEY_PASS");
    }
    nob_cmd_append(&cmd, "--v4-signing-enabled", "false", "--out", to, from);
    bool ok = Run(&cmd, NULL);
    nob_cmd_free(cmd);
    return ok;
}

// Compiles one Java file and makes it Android's: <work>/dex/classes.dex
static bool CompileJava(const AndroidTools *t, const char *work, const char *source)
{
    const char *classes = nob_temp_sprintf("%s/classes", work), *jar = nob_temp_sprintf("%s/classes.jar", work);
    if (!MkdirP(classes) || !MkdirP(nob_temp_sprintf("%s/dex", work))) return false;
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, nob_temp_sprintf("%sjavac", t->java), "-Xlint:-options", "--release", "11", "-cp", t->platform, "-d", classes, source);
    bool ok = Run(&cmd, NULL);
    nob_cmd_append(&cmd, nob_temp_sprintf("%sjar", t->java), "-c", "-f", jar, "-M", "-C", classes, ".");
    ok = ok && Run(&cmd, NULL);
    nob_cmd_append(&cmd, nob_temp_sprintf("%s/d8", t->tools), "--release", "--min-api", ANDROID_API, "--lib", t->platform,
                   "--output", nob_temp_sprintf("%s/dex", work), jar);
    ok = ok && Run(&cmd, NULL);
    nob_cmd_free(cmd);
    return ok;
}

// The APK is a zip: aapt2 starts it with the manifest and the icon, jar adds the Java code, the files (compressed) and,
// `native`, the program (not: Android maps it into memory as it is), zipalign puts each where that works, on 16 KB
// pages too
static bool PackApk(const AndroidTools *t, const char *work, const char *apk, bool native)
{
    const char *raw = nob_temp_sprintf("%s/raw.apk", work), *aligned = nob_temp_sprintf("%s/aligned.apk", work);
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, nob_temp_sprintf("%s/aapt2", t->tools), "compile", "--dir", nob_temp_sprintf("%s/res", work), "-o", nob_temp_sprintf("%s/res.zip", work));
    if (!Run(&cmd, NULL)) return false;
    nob_cmd_append(&cmd, nob_temp_sprintf("%s/aapt2", t->tools), "link", "-o", raw, "-I", t->platform, "--manifest",
                   nob_temp_sprintf("%s/AndroidManifest.xml", work), nob_temp_sprintf("%s/res.zip", work));
    if (!Run(&cmd, NULL)) return false;
    nob_cmd_append(&cmd, nob_temp_sprintf("%sjar", t->java), "-u", "-f", raw, "-M", "-C", nob_temp_sprintf("%s/dex", work), "classes.dex",
                   "-C", work, "assets");
    if (!Run(&cmd, NULL)) return false;
    if (native) {
        nob_cmd_append(&cmd, nob_temp_sprintf("%sjar", t->java), "-u", "-f", raw, "-0", "-M", "-C", work, "lib");
        if (!Run(&cmd, NULL)) return false;
    }
    nob_cmd_append(&cmd, nob_temp_sprintf("%s/zipalign", t->tools), "-P", "16", "-f", "4", raw, aligned);
    bool ok = Run(&cmd, NULL) && SignApk(t, aligned, apk);
    nob_cmd_free(cmd);
    return ok;
}

// What a finished app is called and how to try it
static void SayBuilt(const char *folder)
{
    Say("built: build/%s/%s.apk (%s, \"%s\"%s; to try it on a phone with USB debugging on: "
        "adb install -r build/%s/%s.apk)", folder, MAP_NAME, gApp.package, gApp.label,
        EnvPath("ANDROID_KEYSTORE") ? "" : ", signed with the debug key", folder, MAP_NAME);
}

// ./build.sh --android: build/android/<map>.apk and LICENSES/, for 64-bit ARM phones
static int BuildAndroid(bool fromSource)
{
    AndroidTools t = {0};
    if (!FindAndroidTools(&t, "--android", true)) return 1;
    int wrong = CheckApp("");
    if (wrong) return wrong;

    // work/ is filled afresh by every build; the objects are not in it
    const char *out = nob_temp_sprintf("%s/build/android", gHere), *obj = nob_temp_sprintf("%s/build/android-obj", gHere);
    const char *work = nob_temp_sprintf("%s/work", obj), *licences = nob_temp_sprintf("%s/LICENSES", out);
    const char *library = nob_temp_sprintf("%s/lib/arm64-v8a/libviewer.so", work);
    if (!MkdirP(licences) || !EmptyFolder(licences) || !MkdirP(work) || !EmptyFolder(work) || !MkdirP(nob_temp_dir_name(library))) return 1;

    // The program is a library that Android's NativeActivity loads: position-independent, everything else as on
    // the desktop. raylib brings the glue between the two (android_native_app_glue)
#ifdef __APPLE__
    const char *host = "darwin-x86_64";
#else
    const char *host = "linux-x86_64";
#endif
    const char *cc = nob_temp_sprintf("%s/toolchains/llvm/prebuilt/%s/bin/aarch64-linux-android" ANDROID_API "-clang", t.ndk, host);
    const char *glue = nob_temp_sprintf("-I%s/sources/android/native_app_glue", t.ndk);
    const char *names[] = {"viewer", "android", "touch", "monolith_scene", "monolith_lod", "monolith_occlusion", "monolith_texpack", "monolith_texstream"};
    Nob_Cmd objects = {0};
    for (size_t i = 0; i < NOB_ARRAY_LEN(names); i++) {
        const char *object = nob_temp_sprintf("%s/%s.o", obj, names[i]);
        Say("compiling %s.c ...", names[i]);
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, cc);
        nob_da_append_many(&cmd, gCflags.items, gCflags.count);
        nob_cmd_append(&cmd, nob_temp_sprintf("-DPHONE_QUALITY=\"%s\"", gApp.quality));    // (viewer.c)
        nob_cmd_append(&cmd, "-std=gnu11", "-fPIC", glue, "-c", nob_temp_sprintf("%s/%s.c", gHere, names[i]), "-o", object);
        if (!Run(&cmd, NULL)) return 1;
        nob_cmd_free(cmd);
        nob_cmd_append(&objects, object);
    }
    if (gMapCode) {
        const char *object = nob_temp_sprintf("%s/map_code.o", obj);
        const char *extra[] = {"-std=gnu11", "-fPIC", NULL};
        Say("compiling %s/runtime/map.c ...", MAP_NAME);
        if (!CompileMapCode(cc, object, extra)) return 1;
        nob_cmd_append(&objects, object);
    }

    // The link, as C++ (assimp), its library inside. -u: Android calls this function by name, nothing here does.
    // max-page-size: phones with 16 KB memory pages load nothing that is laid out for 4 KB
    Nob_Cmd link = {0};
    nob_cmd_append(&link, nob_temp_sprintf("%s++", cc), "-shared", "-s", "-static-libstdc++", "-Wl,--no-undefined",
                   "-Wl,-z,max-page-size=16384", "-u", "ANativeActivity_onCreate", "-o", library);
    nob_da_append_many(&link, objects.items, objects.count);

    // The libraries: the prebuilt ones only from an NDK of the same release (its C++ library's code is in them),
    // else built from r3d/ into a folder of this version
    const char *libs[] = {"-lr3d", "-lraylib", "-lassimp", "-lzlibstatic", "-lGLESv3", "-lEGL", "-lOpenSLES", "-llog", "-landroid", "-lm"};
    const char *prebuilt = nob_temp_sprintf("%s/prebuilt/android/lib", gHere);
    size_t base = link.count;
    bool linked = false;
    if (!fromSource && IsFile(nob_temp_sprintf("%s/libr3d.a", prebuilt))) {
        const char *with = FirstWord(nob_temp_sprintf("%s/ndk-version.txt", prebuilt));
        if (atoi(with) != atoi(t.ndkVersion)) {
            Say("the prebuilt libraries are from NDK %s and this is %s: building them from r3d/ instead", *with ? with : "(unknown)", t.ndkVersion);
        } else {
            Say("linking against the prebuilt libraries (prebuilt/android/lib) ...");
            nob_cmd_append(&link, nob_temp_sprintf("-L%s", prebuilt));
            nob_da_append_many(&link, libs, NOB_ARRAY_LEN(libs));
            Nob_Cmd cmd = {0};
            nob_da_append_many(&cmd, link.items, link.count);
            linked = Run(&cmd, NULL);
            nob_cmd_free(cmd);
            link.count = base;
            if (!linked) SayErr("linking against the prebuilt libraries failed (see above): building them from r3d/ instead");
        }
    }
    if (!linked) {
        const char *dir = nob_temp_sprintf("%s/build/r3d-android-%s", gHere, t.ndkVersion);
        Nob_Cmd args = {0};
        nob_cmd_append(&args, nob_temp_sprintf("-DCMAKE_TOOLCHAIN_FILE=%s/build/cmake/android.toolchain.cmake", t.ndk),
                       "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-" ANDROID_API, "-DANDROID_STL=c++_static",
                       "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_SHARED_LIBS=OFF",
                       "-DPLATFORM=Android", "-DOPENGL_VERSION=ES 3.0",
                       "-DR3D_RAYLIB_VENDORED=ON", "-DR3D_ASSIMP_VENDORED=ON", "-DASSIMP_BUILD_ZLIB=ON",
                       "-DASSIMP_BUILD_MINIZIP=ON", "-DR3D_BUILD_EXAMPLES=OFF", "-DR3D_GPU_PROFILER=OFF",
                       "-DR3D_WARNINGS_AS_ERRORS=OFF", "-DCUSTOMIZE_BUILD=ON", "-DSUPPORT_SCREEN_CAPTURE=OFF");
        BuildR3D(dir, &args);
        Say("linking ...");
        nob_cmd_append(&link, nob_temp_sprintf("-L%s/lib", dir));
        nob_da_append_many(&link, libs, NOB_ARRAY_LEN(libs));
        if (!Run(&link, NULL)) return 1;
    }

    // Every licence text, next to the APK and in it: R3D's, raylib's ..., the NDK's (its C++ library and the glue
    // are linked in) and the map's
    Say("packing the app ...");
    const char *texts = nob_temp_sprintf("%s/LICENSES", gHere);
    if (nob_file_exists(texts) == 1 && !CopyInto(texts, licences)) return 1;
    const char *ndkTexts[][2] = {{nob_temp_sprintf("toolchains/llvm/prebuilt/%s/NOTICE", host), "android-ndk.txt"},
                                 {"sources/android/native_app_glue/NOTICE", "native_app_glue.txt"}};
    for (size_t i = 0; i < NOB_ARRAY_LEN(ndkTexts); i++) {
        const char *from = nob_temp_sprintf("%s/%s", t.ndk, ndkTexts[i][0]);
        if (IsFile(from) && !CopyFile(from, nob_temp_sprintf("%s/%s", licences, ndkTexts[i][1]))) return 1;
    }
    if (!WriteManifest(work, !EnvPath("ANDROID_KEYSTORE"), false) || !PackAssets(work, licences)) return 1;

    // The app is C alone, but Firebase Test Lab refuses an APK without Java code ("One of your APKs that should
    // contain code has none"): one empty class. Nothing uses it.
    const char *source = nob_temp_sprintf("%s/java/monolith/Empty.java", work);
    if (!WriteText(source, "package monolith;\n\npublic final class Empty { private Empty() {} }\n") ||
        !CompileJava(&t, work, source) || !PackApk(&t, work, nob_temp_sprintf("%s/%s.apk", out, MAP_NAME), true)) return 1;
    SayBuilt("android");
    return 0;
}

// ./build.sh --android-web: build/android-web/<map>.apk and LICENSES/: the web page of --web, unchanged, in an app of
// one Java file (WebApp.java). No machine code of our own, so one APK is for every phone, and no NDK is needed
static int BuildAndroidWeb(bool fromSource)
{
    AndroidTools t = {0};
    if (!FindAndroidTools(&t, "--android-web", false)) return 1;
    int wrong = CheckApp(".web");
    if (wrong) return wrong;

    // The page: built first, or, on a computer without Emscripten, the one that is there
    const char *web = nob_temp_sprintf("%s/build/web", gHere);
    const char *files[] = {"index.html", "index.js", "index.wasm", "index.data"};
    bool there = nob_get_file_type(nob_temp_sprintf("%s/LICENSES", web)) == NOB_FILE_DIRECTORY;
    for (size_t i = 0; i < NOB_ARRAY_LEN(files); i++) there &= IsFile(nob_temp_sprintf("%s/%s", web, files[i]));
    if (there && !fromSource && !EmscriptenDir()) Say("no Emscripten here: packing build/web/ as it is");
    else {
        int failed = BuildWeb(fromSource);
        if (failed) return failed;
    }

    // The page and every licence text (build/web/LICENSES has those of the page, the map and Emscripten)
    Say("packing the app ...");
    const char *out = nob_temp_sprintf("%s/build/android-web", gHere), *work = nob_temp_sprintf("%s/build/android-web-obj/work", gHere);
    const char *licences = nob_temp_sprintf("%s/LICENSES", out), *assets = nob_temp_sprintf("%s/assets", work);
    if (!MkdirP(licences) || !EmptyFolder(licences) || !MkdirP(work) || !EmptyFolder(work) || !MkdirP(nob_temp_sprintf("%s/web", assets)) ||
        !MkdirP(nob_temp_sprintf("%s/LICENSES", assets))) return 1;
    for (size_t i = 0; i < NOB_ARRAY_LEN(files); i++)
        if (!CopyFile(nob_temp_sprintf("%s/%s", web, files[i]), nob_temp_sprintf("%s/web/%s", assets, files[i]))) return 1;
    const char *texts = nob_temp_sprintf("%s/LICENSES", web);
    if (!CopyInto(texts, licences) || !CopyInto(texts, nob_temp_sprintf("%s/LICENSES", assets)) ||
        !WriteManifest(work, !EnvPath("ANDROID_KEYSTORE"), true) || !CompileJava(&t, work, nob_temp_sprintf("%s/WebApp.java", gHere)) ||
        !PackApk(&t, work, nob_temp_sprintf("%s/%s.apk", out, MAP_NAME), false)) return 1;
    SayBuilt("android-web");
    return 0;
}

// #endregion

int main(int argc, char **argv)
{
    nob_set_log_handler(LogHandler);

    // This folder from the program's path (<folder>/build/nob): ./build.sh runs it by its absolute path; run
    // directly, the path is taken relative to the current directory. Lexically normalised, so a folder
    // reached through a symlink keeps the name it was reached by.
    if (!strchr(argv[0], '/')) {
        SayErr("run me by my path (./build.sh, or build/nob in this folder)");
        return 1;
    }
    const char *self = argv[0][0] == '/' ? argv[0] : nob_temp_sprintf("%s/%s", LogicalCwd(), argv[0]);
    self = NormalizeAbsolute(self);
    gHere = nob_temp_dir_name(nob_temp_dir_name(self));

    // Rebuild build/nob first when nob.c or nob.h is newer than it (only when it is run directly: ./build.sh
    // already compiled it), by absolute paths so it works from any directory
    nob__go_rebuild_urself(argc, argv, nob_temp_sprintf("%s/nob.c", gHere), nob_temp_sprintf("%s/nob.h", gHere),
                           NULL);

    // The options: --win, --web, --android or --android-web, and --from-source, in any order; anything else is a usage error
    bool fromSource = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--win") == 0) {
            gWin = true;
        } else if (strcmp(argv[i], "--web") == 0) {
            gWeb = true;
        } else if (strcmp(argv[i], "--android") == 0) {
            gAndroid = true;
        } else if (strcmp(argv[i], "--android-web") == 0) {
            gAndroidWeb = true;
        } else if (strcmp(argv[i], "--package") == 0 && i + 1 < argc) {
            gApp.package = argv[++i];
        } else if (strcmp(argv[i], "--label") == 0 && i + 1 < argc) {
            gApp.label = argv[++i];
        } else if (strcmp(argv[i], "--icon") == 0 && i + 1 < argc) {
            gApp.icon = argv[++i];
        } else if (strcmp(argv[i], "--version") == 0 && i + 1 < argc) {
            gApp.version = argv[++i];
        } else if (strcmp(argv[i], "--quality") == 0 && i + 1 < argc) {
            gApp.quality = argv[++i];
        } else if (strcmp(argv[i], "--from-source") == 0) {
            fromSource = true;
        } else {
            SayErr("usage: ./build.sh [--win | --web | --android | --android-web] [--from-source]\n"
                   "       for Android: [--package <id>] [--label <text>] [--icon <png>] [--version <n>]\n"
                   "                    [--quality potato|low|medium|high|ultra]");
            return 2;
        }
    }
    if (gWin + gWeb + gAndroid + gAndroidWeb > 1) {
        SayErr("usage: ./build.sh [--win | --web | --android | --android-web] [--from-source] (one target at a time)");
        return 2;
    }
    if (!gAndroid && !gAndroidWeb && (gApp.package || gApp.label || gApp.icon || gApp.version || gApp.quality)) {
        SayErr("--package, --label, --icon, --version and --quality belong to --android and --android-web");
        return 2;
    }

    // R3D with its vendored raylib and assimp, as static libraries (the CMake options of a source build).
    // MS_PATCHED_R3D (below) tells the scene runtime that this is MR3D, monolith's modified R3D.
    Nob_Cmd cmakeArgs = {0};
    nob_cmd_append(&cmakeArgs, "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_SHARED_LIBS=OFF", "-DR3D_RAYLIB_VENDORED=ON",
                   "-DR3D_ASSIMP_VENDORED=ON", "-DASSIMP_BUILD_ZLIB=ON", "-DR3D_BUILD_EXAMPLES=OFF",
                   "-DR3D_WARNINGS_AS_ERRORS=OFF");

    // The public R3D headers and raylib's (the same files raylib installs), and the sources
    const char *r3d = nob_temp_sprintf("%s/r3d", gHere);
    nob_cmd_append(&gCflags, "-std=c11", "-O2", "-Wall", "-Wextra", "-Wno-missing-field-initializers",
                   "-DMS_PATCHED_R3D", nob_temp_sprintf("-I%s", gHere), nob_temp_sprintf("-I%s/include", r3d),
                   nob_temp_sprintf("-I%s/external/raylib/src", r3d));
    nob_cmd_append(&gSources, nob_temp_sprintf("%s/viewer.c", gHere), nob_temp_sprintf("%s/monolith_scene.c", gHere),
                   nob_temp_sprintf("%s/monolith_lod.c", gHere), nob_temp_sprintf("%s/monolith_occlusion.c", gHere),
                   nob_temp_sprintf("%s/monolith_texpack.c", gHere), nob_temp_sprintf("%s/monolith_texstream.c", gHere));

    if (!FindMapCode()) return 1;

    if (gWeb) return BuildWeb(fromSource);
    if (gAndroid) return BuildAndroid(fromSource);
    if (gAndroidWeb) return BuildAndroidWeb(fromSource);

    // Per target: the output folder, the program, where a source build of the libraries goes and its extra
    // CMake options
    const char *target, *out, *sourceLibs;
    if (gWin) {
        target = "win";
        out = nob_temp_sprintf("%s/build/win", gHere);
        gExe = nob_temp_sprintf("%s/viewer.exe", out);
        sourceLibs = nob_temp_sprintf("%s/build/r3d-mingw", gHere);
        nob_cmd_append(&cmakeArgs, nob_temp_sprintf("-DCMAKE_TOOLCHAIN_FILE=%s/cmake/mingw-w64-x86_64.cmake", gHere));
    } else {
        target = "linux";
        out = nob_temp_sprintf("%s/build/linux", gHere);
        gExe = nob_temp_sprintf("%s/viewer", out);
        sourceLibs = nob_temp_sprintf("%s/build/r3d-linux", gHere);
        // ASSIMP_BUILD_MINIZIP: assimp's bundled unzip (a system minizip can be found whose headers aren't
        // where assimp looks)
        nob_cmd_append(&cmakeArgs, "-DASSIMP_BUILD_MINIZIP=ON");
    }
    if (!MkdirP(out)) return 1;

    // The prebuilt libraries first, when this folder has them for the target and --from-source wasn't given;
    // a failed link falls back to building them from r3d/
    const char *prebuilt = nob_temp_sprintf("%s/prebuilt/%s/lib", gHere, target);
    bool linked = false;
    if (!fromSource && IsFile(nob_temp_sprintf("%s/libr3d.a", prebuilt))) {
        Say("linking against the prebuilt libraries (prebuilt/%s/lib) ...", target);
        linked = Link(prebuilt);
        if (!linked) SayErr("linking against the prebuilt libraries failed (see above): building them from r3d/ instead");
    }
    if (!linked) {
        BuildR3D(sourceLibs, &cmakeArgs);
        if (!Link(nob_temp_sprintf("%s/lib", sourceLibs))) return 1;
    }

    // The map package next to the program (without its code, which is compiled in), so the output folder runs anywhere
    const char *pkgOut = nob_temp_sprintf("%s/%s", out, MAP_NAME);
    if (!MkdirP(pkgOut) || !CopyPackage(nob_temp_sprintf("%s/%s", gHere, MAP_NAME), pkgOut)) return 1;
    Say("built: %s (run it; the map package is next to it)", Relative(gExe));
    return 0;
}
