// tools/leakcheck.c -> build/tools/leakcheck: runs monolith's main code paths (and the tools, the examples,
// run-sh.o) under LeakSanitizer (or ASan + UBSan with --asan) and exits 1 on any leak of ours. Required after
// any code change (AGENTS.md). Every run uses a hidden window or none; its scratch files go to the trash.
// Reference: docs/code/leakcheck.md

#include "tool.h"

#include <fnmatch.h>
#include <ftw.h>
#include <glob.h>
#include <locale.h>

// #region State

// The mode: "lsan" (the LeakSanitizer build) or "debug" (--asan: the ASan + UBSan build). It is also the
// argument of ./build.sh that builds the binary, and the word in "building (<mode>) ...".
static const char *gMode = "lsan";
// The logs folder (build/leakcheck/<stamp>/logs) and the scratch folder (build/leakcheck/<stamp>/tmp).
static const char *gLog;
static const char *gTmp;
// Set when a run exited with a status it shouldn't have, or hit an ASan / UBSan error.
static bool gFailed = false;

// The sanitizer options every run shares (LeakSanitizer reads them; ASan's leak check too):
//   exitcode=0                 the program's own exit status is kept (the leaks are judged from the report)
//   fast_unwind_on_malloc=0    R3D / raylib / the driver have no frame pointers, so unwind with DWARF to get
//                              the whole stack
//   malloc_context_size=40     enough frames to reach our code from deep inside a library
// No suppressions here: lsan_report.py classifies by the allocating frame.
#define SAN_COMMON "exitcode=0:fast_unwind_on_malloc=0:malloc_context_size=40"

// "<tmp>/<name>": a path in the scratch folder (a temp string).
static const char *T(const char *name)
{
    return nob_temp_sprintf("%s/%s", gTmp, name);
}

// #endregion

// #region Files (the script's printf > file, cat >> file, cp -r, grep -v, head)

// `printf '...' > path` (append = false) or `>> path` (append = true): writes text as it is. Prints why and
// returns false when the file can't be written (the script's redirection failed and the run after it failed
// in turn, which the check then reports).
static bool WriteText(const char *path, const char *text, bool append)
{
    FILE *f = fopen(path, append ? "ab" : "wb");
    if (!f) {
        ToolErr("%s: %s", path, strerror(errno));
        return false;
    }
    fputs(text, f);
    if (fclose(f) != 0) {
        ToolErr("%s: %s", path, strerror(errno));
        return false;
    }
    return true;
}

// `cat src >> dst` (append) or `cat src > dst`: the whole file. False (with the reason) when src can't be read.
static bool CatInto(const char *src, const char *dst, bool append)
{
    Nob_String_Builder sb = {0};
    if (!nob_read_entire_file(src, &sb)) {
        nob_sb_free(sb);
        return false;
    }
    FILE *f = fopen(dst, append ? "ab" : "wb");
    if (!f) {
        ToolErr("%s: %s", dst, strerror(errno));
        nob_sb_free(sb);
        return false;
    }
    fwrite(sb.items, 1, sb.count, f);
    nob_sb_free(sb);
    if (fclose(f) != 0) {
        ToolErr("%s: %s", dst, strerror(errno));
        return false;
    }
    return true;
}

// `head -c bytes src > dst`: the first `bytes` bytes of src (all of it when shorter).
static bool HeadBytes(const char *src, const char *dst, size_t bytes)
{
    Nob_String_Builder sb = {0};
    if (!nob_read_entire_file(src, &sb)) {
        nob_sb_free(sb);
        return false;
    }
    bool ok = nob_write_entire_file(dst, sb.items, sb.count < bytes ? sb.count : bytes);
    nob_sb_free(sb);
    return ok;
}

// `head -n lines src >> dst`: the first `lines` lines of src (each with its newline), appended.
static bool HeadLinesAppend(const char *src, const char *dst, size_t lines)
{
    Nob_String_Builder sb = {0};
    if (!nob_read_entire_file(src, &sb)) {
        nob_sb_free(sb);
        return false;
    }
    size_t end = 0, seen = 0;
    while (end < sb.count && seen < lines) {
        if (sb.items[end++] == '\n') seen++;
    }
    FILE *f = fopen(dst, "ab");
    if (!f) {
        ToolErr("%s: %s", dst, strerror(errno));
        nob_sb_free(sb);
        return false;
    }
    fwrite(sb.items, 1, end, f);
    nob_sb_free(sb);
    if (fclose(f) != 0) {
        ToolErr("%s: %s", dst, strerror(errno));
        return false;
    }
    return true;
}

// `grep -v '^<prefix>' src > dst`: every line of src that doesn't start with `prefix` (a fixed string: the
// script's pattern had no regex characters besides ^ and the dots of ".glb", which match themselves there).
static bool GrepOutPrefix(const char *src, const char *dst, const char *prefix)
{
    Nob_String_Builder sb = {0};
    if (!nob_read_entire_file(src, &sb)) {
        nob_sb_free(sb);
        return false;
    }
    FILE *f = fopen(dst, "wb");
    if (!f) {
        ToolErr("%s: %s", dst, strerror(errno));
        nob_sb_free(sb);
        return false;
    }
    size_t n = strlen(prefix);
    for (size_t i = 0; i < sb.count;) {
        size_t end = i;
        while (end < sb.count && sb.items[end] != '\n') end++;
        bool hasNl = end < sb.count;
        if (!(end - i >= n && memcmp(sb.items + i, prefix, n) == 0)) {
            fwrite(sb.items + i, 1, end - i, f);
            // grep ends every line it prints with a newline, also a last line that had none
            fputc('\n', f);
        }
        i = end + (hasNl ? 1 : 0);
    }
    nob_sb_free(sb);
    if (fclose(f) != 0) {
        ToolErr("%s: %s", dst, strerror(errno));
        return false;
    }
    return true;
}

// `cp -r src dst` (dst not there yet: it becomes the copy) and `cp -r src/. dst/` (dst there: the contents
// go into it): nob's recursive copy does both. Its own error messages say what failed.
static bool CopyTree(const char *src, const char *dst)
{
    return nob_copy_directory_recursively(src, dst);
}

// `mkdir -p path`, quietly for the callers that ignore a failure (the next run then fails and says so).
static void MkdirP(const char *path)
{
    (void)ToolMkdirP(path);
}

// #endregion

// #region "Is a source newer than the binary?" (the script's find ... -newer ... -print -quit)

// The walk's state (nftw passes no user pointer): the reference binary, whether only source-like names count
// and paths under a build/ folder are skipped, and the answer.
static const char *gWalkRef;
static bool gWalkFiltered;
static bool gWalkFound;

// One entry of the walk: newer than the reference (modification time, nanoseconds, like find -newer), and,
// for the filtered walk, a source-like name (*.c *.cpp *.h *.sh *.glsl *.vert *.frag) not under a build/
// folder (find's -not -path '*/build/*'). Stops the walk at the first hit (find's -print -quit).
static int WalkEntry(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    if (gWalkFiltered) {
        static const char *patterns[] = {"*.c", "*.cpp", "*.h", "*.sh", "*.glsl", "*.vert", "*.frag"};
        const char *base = path + ftw->base;
        bool named = false;
        for (size_t i = 0; i < NOB_ARRAY_LEN(patterns) && !named; i++) named = fnmatch(patterns[i], base, 0) == 0;
        if (!named || strstr(path, "/build/")) return FTW_CONTINUE;
    }
    if (type == FTW_NS) return FTW_CONTINUE;    // (gone during the walk: no stat to read)
    struct stat ref;
    if (stat(gWalkRef, &ref) != 0) {
        gWalkFound = true;
        return FTW_STOP;
    }
    bool newer = st->st_mtim.tv_sec != ref.st_mtim.tv_sec ? st->st_mtim.tv_sec > ref.st_mtim.tv_sec
                                                          : st->st_mtim.tv_nsec > ref.st_mtim.tv_nsec;
    if (newer) {
        gWalkFound = true;
        return FTW_STOP;
    }
    return FTW_CONTINUE;
}

// Whether anything under the `starts` (folders walked recursively, files tested themselves; missing ones are
// skipped, as find's errors went to /dev/null) is newer than `ref`. `filtered`: only source-like names, not
// under build/ (see WalkEntry). Symlinks are not followed (find's default -P).
static bool AnyNewer(const char *ref, const char **starts, size_t count, bool filtered)
{
    gWalkRef = ref;
    gWalkFiltered = filtered;
    gWalkFound = false;
    for (size_t i = 0; i < count && !gWalkFound; i++) {
        struct stat st;
        if (lstat(starts[i], &st) != 0) continue;
        nftw(starts[i], WalkEntry, 32, FTW_PHYS | FTW_ACTIONRETVAL);
    }
    return gWalkFound;
}

// The script's Newer(): the binary is missing (or not executable), or a source of monolith or the examples is
// newer than it: src/, runtime/, build.sh, nob.c, examples/, and R3D's src/, include/ and shaders/ (R3D's
// sources count too: build.sh then rebuilds the static library incrementally; so do the build program nob.c
// and its header, src/vendor/nob/nob.h, which is under src/).
static bool SourcesNewer(const char *root, const char *r3d, const char *binary)
{
    if (access(binary, X_OK) != 0) return true;
    const char *starts[] = {
        nob_temp_sprintf("%s/src", root),     nob_temp_sprintf("%s/runtime", root),
        nob_temp_sprintf("%s/build.sh", root), nob_temp_sprintf("%s/nob.c", root),
        nob_temp_sprintf("%s/examples", root), nob_temp_sprintf("%s/src", r3d),
        nob_temp_sprintf("%s/include", r3d),   nob_temp_sprintf("%s/shaders", r3d),
    };
    return AnyNewer(binary, starts, NOB_ARRAY_LEN(starts), true);
}

// #endregion

// #region Building with a sanitizer

// The compile of one small C program (the profiling tool, run-sh.o, a program of build/tools/) with the
// build's sanitizer: the flags of nob.c's ToolCommand plus -g, frame pointers and -fsanitize=<san> (leak in
// LSan mode, address,undefined with --asan). Its messages go to our stdout / stderr. False when it failed.
static bool CompileSanitized(const char *source, const char *binary, const char *san)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, ToolEnv("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Wno-missing-field-initializers",
                   "-g", "-O1", "-fno-omit-frame-pointer", nob_temp_sprintf("-fsanitize=%s", san), source, "-o",
                   binary);
    int status = ToolRun(&cmd, (ToolIo){0});
    nob_cmd_free(cmd);
    return status == 0;
}

// The programs of build/tools/ that get a sanitizer copy in <build folder>/tools/ (run-sh.o is built beside the
// monolith binary as before, leakcheck itself is the one running). The real ones in build/tools/ are never touched:
// ToolRebuildSelf only rebuilds a binary at its own place, so these copies stay sanitizer builds.
static const char *SAN_TOOLS[] = {
    "stub-terminal", "request-queue", "todo", "ai-todo", "stub-coordinator", "test-coordinator",
    "bench-export-ab", "old-monolith", "stub-classifier", "web-shot",
};

// build/tools/library links the vendored SQLite, sqlite-vec and llama.cpp, so its sanitizer copy is built
// apart from SAN_TOOLS: tools/library.c with the sanitizer, linked against the archive ./build.sh --tools
// library makes (build/tools-obj/library/libvendor.a, not instrumented: only our code is), with the vendored
// headers and libraries of nob.c's LIBRARY_INCLUDES / LIBRARY_LIBS (keep these in step).
static bool CompileLibrarySanitized(const char *root, const char *binary, const char *san)
{
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, "./build.sh", "--tools", "library");
    int status = ToolRun(&cmd, (ToolIo){.out = "/dev/null"});
    if (status != 0) {
        nob_cmd_free(cmd);
        return false;
    }
    nob_cmd_append(&cmd, ToolEnv("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Wno-missing-field-initializers",
                   "-g", "-O1", "-fno-omit-frame-pointer", nob_temp_sprintf("-fsanitize=%s", san),
                   nob_temp_sprintf("-I%s/src/vendor/sqlite", root), nob_temp_sprintf("-I%s/src/vendor/sqlite-vec", root),
                   nob_temp_sprintf("-I%s/src/vendor/llama.cpp/include", root),
                   nob_temp_sprintf("-I%s/src/vendor/llama.cpp/ggml/include", root),
                   nob_temp_sprintf("%s/tools/library.c", root),
                   nob_temp_sprintf("%s/build/tools-obj/library/libvendor.a", root), "-o", binary, "-lstdc++", "-lm",
                   "-lpthread");
    status = ToolRun(&cmd, (ToolIo){0});
    nob_cmd_free(cmd);
    return status == 0;
}

// #endregion

// #region Running one command (the script's Run)

// One environment variable to set for a run and its value before, so it can be put back afterwards.
typedef struct {
    const char *name;
    char *old;     // heap copy of the value before, or NULL when it wasn't set
} SavedEnv;

// setenv(name, value), remembering the old value in *saved.
static void SetFor(SavedEnv *saved, const char *name, const char *value)
{
    const char *old = getenv(name);
    saved->name = name;
    saved->old = old ? strdup(old) : NULL;
    setenv(name, value, 1);
}

// Puts a variable back as it was before SetFor.
static void Restore(SavedEnv *saved)
{
    if (saved->old) setenv(saved->name, saved->old, 1);
    else unsetenv(saved->name);
    free(saved->old);
    saved->old = NULL;
}

// Whether any file logs/<name>.* (the run's output and its sanitizer reports) holds "ERROR: AddressSanitizer"
// or "runtime error:" (the script's grep -lqE over "$LOG/$name".*): ASan / UBSan errors that aren't leaks.
static bool HasSanitizerError(const char *name)
{
    Nob_File_Paths files = {0};
    bool found = false;
    if (nob_read_entire_dir(gLog, &files)) {
        size_t n = strlen(name);
        for (size_t i = 0; i < files.count && !found; i++) {
            const char *f = files.items[i];
            if (strncmp(f, name, n) != 0 || f[n] != '.') continue;
            Nob_String_Builder sb = {0};
            if (nob_read_entire_file(nob_temp_sprintf("%s/%s", gLog, f), &sb)) {
                nob_sb_append_null(&sb);
                found = strstr(sb.items, "ERROR: AddressSanitizer") || strstr(sb.items, "runtime error:");
            }
            nob_sb_free(sb);
        }
    }
    nob_da_free(files);
    return found;
}

// Run <name> <expected exit status> <command>: runs the command with the sanitizer's options (log_path =
// logs/<name>, so its reports land in logs/<name>.<pid>), stdin from `in` (NULL: ours), stdout and stderr into
// logs/<name>.out; appends "<name> <status>" to logs/runs.txt (lsan_report.py lists the runs from it); a status
// other than `want`, or (--asan) an ASan / UBSan error in its logs, fails the check with a message on stderr.
// The command is freed.
static void RunIn(const char *name, int want, const char *in, Nob_Cmd *cmd)
{
    const char *logPath = nob_temp_sprintf("%s/%s", gLog, name);
    SavedEnv saved[3] = {0};
    size_t nSaved = 0;
    if (strcmp(gMode, "lsan") == 0) {
        SetFor(&saved[nSaved++], "LSAN_OPTIONS", nob_temp_sprintf("%s:log_path=%s", SAN_COMMON, logPath));
    } else {
        // ASan mode: ASan's leak check on, the same options, and UBSan's reports with stacks into the same
        // log files (ASan stops at its first error by default)
        SetFor(&saved[nSaved++], "ASAN_OPTIONS",
               nob_temp_sprintf("detect_leaks=1:%s:log_path=%s", SAN_COMMON, logPath));
        SetFor(&saved[nSaved++], "UBSAN_OPTIONS", nob_temp_sprintf("print_stacktrace=1:log_path=%s", logPath));
        SetFor(&saved[nSaved++], "LSAN_OPTIONS", SAN_COMMON);
    }
    int status = ToolRun(cmd, (ToolIo){.in = in, .out = nob_temp_sprintf("%s.out", logPath), .errToOut = true});
    for (size_t i = nSaved; i-- > 0;) Restore(&saved[i]);
    free(cmd->items);
    *cmd = (Nob_Cmd){0};

    WriteText(nob_temp_sprintf("%s/runs.txt", gLog), nob_temp_sprintf("%s %d\n", name, status), true);
    if (status != want) {
        ToolErr("%s exited with %d (expected %d); see %s.out", name, status, want, logPath);
        gFailed = true;
    }
    if (strcmp(gMode, "debug") == 0 && HasSanitizerError(name)) {
        ToolErr("%s: AddressSanitizer / UBSan error, see %s.*", name, logPath);
        gFailed = true;
    }
}

// RUN(name, want, program, args...): one run with our stdin (the script's `Run name want cmd...`).
#define RUN(name, want, ...)                     \
    do {                                         \
        Nob_Cmd run_ = {0};                      \
        nob_cmd_append(&run_, __VA_ARGS__);      \
        RunIn((name), (want), NULL, &run_);      \
    } while (0)

// RUN_STDIN(name, want, file, program, args...): the same with stdin from a file (the script's `<<< text`,
// written to that file first).
#define RUN_STDIN(name, want, in, ...)           \
    do {                                         \
        Nob_Cmd run_ = {0};                      \
        nob_cmd_append(&run_, __VA_ARGS__);      \
        RunIn((name), (want), (in), &run_);      \
    } while (0)

// A refused run must write nothing: fails the check when `path` exists after run `name`.
static void ExpectNothingWritten(const char *name, const char *path)
{
    if (!nob_file_exists(path)) return;
    ToolErr("%s: %s was written by a run that should have written nothing", name, path);
    gFailed = true;
}

// #endregion

// #region Clean-up and usage

// Moves what the runs created to the trash (never rm); a path that isn't there is skipped (the script's
// [[ -e ]] follows symlinks: a dangling one counts as not there). gio's own error text is dropped and ours
// printed instead.
static void Trash(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return;
    if (ToolTrash(path, true) != 0) ToolErr("could not move %s to the trash; remove it by hand", path);
}

// The usage line on stderr, exit 2.
static void Usage(void)
{
    ToolDie(2, "usage: build/tools/leakcheck [--no-build] [--asan] [--bench]");
}

// #endregion

int main(int argc, char **argv)
{
    // The name for messages ("leakcheck: ..."), the repo root from this program's path, and a rebuild of this
    // program first when tools/leakcheck.c, tools/tool.h or nob.h changed.
    ToolInit(argv, "leakcheck", "leakcheck");
    const char *root = gToolRoot;
    // cd "$ROOT": the runs name maps and tests relative to the repo root, as the script's did
    if (chdir(root) != 0) ToolDie(1, "cd %s: %s", root, strerror(errno));
    // glob order as bash's (maps/*/models/*.glb): the environment's collation
    setlocale(LC_COLLATE, "");

    // The flags, in any order and combination
    bool build = true, bench = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--no-build") == 0) build = false;
        else if (strcmp(argv[i], "--asan") == 0) gMode = "debug";
        else if (strcmp(argv[i], "--bench") == 0) bench = true;
        else Usage();
    }
    // gio: section 4 trashes tmp/ and the --new-map package; without it the run would fail only at the end,
    // minutes later, and leave both behind. Checked before anything is built or written.
    ToolNeedGio();
    bool lsan = strcmp(gMode, "lsan") == 0;
    // The sanitizer build's folder (./build.sh lsan / debug) and, in LSan mode, the examples' (./build.sh
    // examples lsan); --asan runs no examples (they have no ASan build)
    const char *binDir = strdup(nob_temp_sprintf("%s/build/%s", root, lsan ? "linux-lsan" : "linux-debug"));
    const char *exDir = strdup(nob_temp_sprintf("%s/examples/build/linux-lsan", root));
    const char *M = strdup(nob_temp_sprintf("%s/monolith", binDir));
    const char *san = lsan ? "leak" : "address,undefined";
    const char *r3d = strdup(ToolEnv("R3D_DIR", nob_temp_sprintf("%s/submodules/mr3d", root)));
    const char *toolDir = strdup(nob_temp_sprintf("%s/tools", binDir));

    // ---------------------------------------------------------------------------------------------------------
    // Section 1: build (incremental: only when a source is newer than the binary)
    if (build) {
        // monolith's sanitizer build; its progress output is dropped, its errors stay on stderr
        if (SourcesNewer(root, r3d, M)) {
            ToolSay("building (%s) ...", gMode);
            Nob_Cmd cmd = {0};
            nob_cmd_append(&cmd, "./build.sh", gMode);
            int status = ToolRun(&cmd, (ToolIo){.out = "/dev/null"});
            nob_cmd_free(cmd);
            if (status != 0) ToolDie(1, "./build.sh %s failed", gMode);
        }
        // the examples with LSan (examples/build/linux-lsan/), when an example's or the runtime's source changed
        if (lsan && SourcesNewer(root, r3d, nob_temp_sprintf("%s/01_minimal/minimal", exDir))) {
            Nob_Cmd cmd = {0};
            nob_cmd_append(&cmd, "./build.sh", "examples", "lsan");
            int status = ToolRun(&cmd, (ToolIo){.out = "/dev/null"});
            nob_cmd_free(cmd);
            if (status != 0) ToolDie(1, "./build.sh examples lsan failed");
        }
        // the profiling tool (./build.sh profile builds the real one): plain C, libc only, rebuilt when its
        // source is newer
        const char *profileSrc = nob_temp_sprintf("%s/tools/profile.c", root);
        const char *profileBin = nob_temp_sprintf("%s/profile", binDir);
        if (access(profileBin, X_OK) != 0 || ToolNewer(profileSrc, profileBin)) {
            if (!CompileSanitized(profileSrc, profileBin, san)) ToolDie(1, "building tools/profile.c failed");
        }
        // run-sh.o (tools/run-sh.c; ./build.sh --tools builds the real one) with the sanitizer, built every
        // time (a second or two): cheaper than tracking its dependencies, and the copy can never be stale
        if (!CompileSanitized(nob_temp_sprintf("%s/tools/run-sh.c", root), nob_temp_sprintf("%s/run-sh.o", binDir),
                              san)) {
            ToolDie(1, "building tools/run-sh.c failed");
        }
        // the other programs of build/tools/, the same way, into <build folder>/tools/ (about half a second
        // each). These copies don't rebuild themselves (ToolRebuildSelf: not at their own place).
        if (!ToolMkdirP(toolDir)) return 1;
        for (size_t i = 0; i < NOB_ARRAY_LEN(SAN_TOOLS); i++) {
            const char *src = nob_temp_sprintf("%s/tools/%s.c", root, SAN_TOOLS[i]);
            if (!CompileSanitized(src, nob_temp_sprintf("%s/%s", toolDir, SAN_TOOLS[i]), san)) {
                ToolDie(1, "building tools/%s.c failed", SAN_TOOLS[i]);
            }
        }
        // the library tool: its vendored archive first (./build.sh --tools library, only what is stale)
        if (!CompileLibrarySanitized(root, nob_temp_sprintf("%s/library", toolDir), san)) {
            ToolDie(1, "building tools/library.c failed");
        }
        // the paint unwrap test (tests/unit/paintunwrap_test.c) against the build's own xatlas object (the
        // build, nob.c, compiles it into <build folder>-obj/ with the same sanitizer), rebuilt when the test,
        // the unwrap, anything in runtime/ (folders included, as find listed them) or that object is newer
        const char *unwrapBin = nob_temp_sprintf("%s/paintunwrap_test", binDir);
        const char *xatlas = nob_temp_sprintf("%s-obj/xatlas.o", binDir);
        const char *unwrapDeps[] = {
            nob_temp_sprintf("%s/tests/unit/paintunwrap_test.c", root), nob_temp_sprintf("%s/src/paintunwrap.c", root),
            nob_temp_sprintf("%s/src/paintunwrap.h", root), nob_temp_sprintf("%s/runtime", root), xatlas,
        };
        if (access(unwrapBin, X_OK) != 0 || AnyNewer(unwrapBin, unwrapDeps, NOB_ARRAY_LEN(unwrapDeps), false)) {
            const char *libDir = nob_temp_sprintf("%s/build-linux", r3d);
            Nob_Cmd cmd = {0};
            nob_cmd_append(&cmd, ToolEnv("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                           "-Wno-missing-field-initializers", "-g", "-O1", "-fno-omit-frame-pointer",
                           nob_temp_sprintf("-fsanitize=%s", san), "-DMS_PATCHED_R3D", "-DMONOLITH_EDITOR",
                           nob_temp_sprintf("-I%s/include", r3d),
                           nob_temp_sprintf("-I%s/external/raylib/raylib/include", libDir),
                           nob_temp_sprintf("-I%s/runtime", root), nob_temp_sprintf("-I%s/src", root),
                           nob_temp_sprintf("%s/tests/unit/paintunwrap_test.c", root),
                           nob_temp_sprintf("%s/src/paintunwrap.c", root),
                           nob_temp_sprintf("%s/runtime/monolith_scene.c", root),
                           nob_temp_sprintf("%s/runtime/monolith_lod.c", root),
                           nob_temp_sprintf("%s/runtime/monolith_occlusion.c", root),
                           nob_temp_sprintf("%s/runtime/monolith_texpack.c", root),
                           nob_temp_sprintf("%s/runtime/monolith_texstream.c", root), xatlas, "-o", unwrapBin,
                           nob_temp_sprintf("-L%s/lib", libDir), "-lr3d", "-lraylib", "-lassimp", "-lzlibstatic",
                           "-l:libstdc++.a", "-lgcc_s", "-lGL", "-lm", "-lpthread", "-ldl");
            int status = ToolRun(&cmd, (ToolIo){0});
            nob_cmd_free(cmd);
            if (status != 0) ToolDie(1, "building tests/unit/paintunwrap_test.c failed");
        }
        // the stub terminal the --submit runs start instead of a terminal: the real program
        // (it keeps itself current once built), built when missing
        if (access(nob_temp_sprintf("%s/build/tools/stub-terminal", root), X_OK) != 0) {
            Nob_Cmd cmd = {0};
            nob_cmd_append(&cmd, "./build.sh", "--tools", "stub-terminal");
            int status = ToolRun(&cmd, (ToolIo){.out = "/dev/null"});
            nob_cmd_free(cmd);
            if (status != 0) ToolDie(1, "./build.sh --tools stub-terminal failed");
        }
    }
    // What the runs need, built now or by an earlier run (--no-build)
    if (access(M, X_OK) != 0) ToolDie(1, "%s missing (run without --no-build)", M);
    const char *PROFILE = strdup(nob_temp_sprintf("%s/profile", binDir));
    if (access(PROFILE, X_OK) != 0) ToolDie(1, "%s missing (run without --no-build)", PROFILE);
    const char *RUNSH = strdup(nob_temp_sprintf("%s/run-sh.o", binDir));
    if (access(RUNSH, X_OK) != 0) ToolDie(1, "%s missing (run without --no-build)", RUNSH);
    for (size_t i = 0; i < NOB_ARRAY_LEN(SAN_TOOLS); i++) {
        const char *bin = nob_temp_sprintf("%s/%s", toolDir, SAN_TOOLS[i]);
        if (access(bin, X_OK) != 0) ToolDie(1, "%s missing (run without --no-build)", bin);
    }
    const char *LIBRARY = strdup(nob_temp_sprintf("%s/library", toolDir));
    if (access(LIBRARY, X_OK) != 0) ToolDie(1, "%s missing (run without --no-build)", LIBRARY);
    const char *STUB = strdup(nob_temp_sprintf("%s/build/tools/stub-terminal", root));
    if (access(STUB, X_OK) != 0) {
        ToolDie(1, "build/tools/stub-terminal missing (run without --no-build, or ./build.sh --tools stub-terminal)");
    }

    // ---------------------------------------------------------------------------------------------------------
    // Section 2: the output folder build/leakcheck/<stamp>/ (logs stay; build/ is not committed), `latest`
    // pointing at it; tmp/ (shots, exports, copies) goes to the trash at the end
    char stamp[32];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(stamp, sizeof stamp, "%Y%m%d%H%M%S", &tm);
    const char *outDir = strdup(nob_temp_sprintf("%s/build/leakcheck/%s", root, stamp));
    gLog = strdup(nob_temp_sprintf("%s/logs", outDir));
    gTmp = strdup(nob_temp_sprintf("%s/tmp", outDir));
    if (!ToolMkdirP(gLog) || !ToolMkdirP(gTmp)) return 1;
    // ln -sfn <stamp> build/leakcheck/latest: a new link under a temporary name renamed over the old one (the
    // swap is atomic and needs no delete)
    {
        const char *latest = nob_temp_sprintf("%s/build/leakcheck/latest", root);
        const char *tmpLink = nob_temp_sprintf("%s.tmp.%ld", latest, (long)getpid());
        if (symlink(stamp, tmpLink) != 0 || rename(tmpLink, latest) != 0) {
            ToolErr("could not point build/leakcheck/latest at %s: %s", stamp, strerror(errno));
        }
    }
    // runs.txt starts empty: one "<name> <status>" line per run
    WriteText(nob_temp_sprintf("%s/runs.txt", gLog), "", false);

    // ---------------------------------------------------------------------------------------------------------
    // Section 3: the runs
    const char *REQ = strdup(T("requests"));   // the bundles' folder (inside tmp/: trashed with it)
    MkdirP(REQ);
    // Every run's AI classifier is the sanitizer copy of the stub (never a real `claude -p`; its own leaks are
    // reported with the run that started it), logging into tmp/; the developer's classifier settings stay out
    setenv("MONOLITH_CLASSIFIER", nob_temp_sprintf("%s/stub-classifier", toolDir), 1);
    setenv("MONOLITH_STUB_CLASSIFIER_LOG", T("stub-classifier.log"), 1);
    unsetenv("MONOLITH_STUB_CLASSIFIER");
    unsetenv("MONOLITH_CLASSIFIER_MODEL");
    unsetenv("MONOLITH_CLASSIFIER_FALLBACK");
    unsetenv("MONOLITH_CLASSIFIER_TIMEOUT");
    // nor the developer's choice of AI program and models
    unsetenv("MONOLITH_AI");
    unsetenv("MONOLITH_AI_PROGRAM");
    unsetenv("MONOLITH_MODEL_FAST");
    unsetenv("MONOLITH_MODEL_DEFAULT");
    unsetenv("MONOLITH_MODEL_HEAVY");
    // nor the developer's accounts: the runs with a fallback set their own (and their own requests folder)
    unsetenv("MONOLITH_CLAUDE_FALLBACK");
    unsetenv("MONOLITH_CLAUDE_ENV");
    unsetenv("MONOLITH_ACCOUNT");
    unsetenv("MONOLITH_STUB_LIMITED");
    unsetenv("MONOLITH_LIMIT_RETRY");

    ToolSay("running monolith (%s build) ...", gMode);
    RUN("dump-boxes", 0, M, "--dump-boxes", T("boxes.txt"));
    RUN("dump-scene", 0, M, "--dump-scene", T("scene.txt"));
    RUN("dump-scene-models", 0, M, "--dump-scene", T("scene-models.txt"), "--map", "tests/models");
    RUN("dump-scene-diff", 0, M, "--dump-scene-diff", T("scene-diff.txt"), "--map", "tests/models");
    // --walk-to: a way found, none found, a wrong point (no window); a model that collides, and pictures (hidden)
    RUN("walk-to", 0, M, "--map", "tests/rotated", "--walk-from", "2", "0", "-5", "--walk-to", "17", "5", "-5");
    RUN("walk-to-stuck", 1, M, "--map", "tests/rotated", "--walk-from", "2", "0", "-5", "--walk-to", "17", "5", "-5", "--walk-via", "17", "0", "-9");
    RUN("walk-to-inside", 1, M, "--map", "tests/rotated", "--walk-to", "0", "1", "-15");
    RUN("walk-to-shot", 0, M, "--map", "tests/models", "--walk-to", "0", "0", "3", "--shot", T("walk.png"), "--walk-every", "2");
    RUN("shot-view2", 0, M, "--shot", T("v2.png"), "--view", "2");
    RUN("shot-view5-camera", 0, M, "--shot", T("v5.png"), "--view", "5", "--shadow-camera", "--fog-cache", "1", "2");
    RUN("shot-models", 0, M, "--shot", T("models.png"), "--view", "1", "--map", "tests/models");
    RUN("shot-models-close", 0, M, "--shot", T("models2.png"), "--view", "2", "--map", "tests/models",
        "--shadow-always", "--no-prepass");
    RUN("shot-courtyard", 0, M, "--shot", T("courtyard.png"), "--view", "1", "--map", "examples/01_minimal/scene");
    // A list of cameras: two sizes, and a picture that can't be written (a folder has its name); then a bad list
    MkdirP(T("list-blocked.png"));
    WriteText(T("cameras.txt"), "one 0 3 8 180 -10\nblocked 0 3 8 0 0\nsmall 4 2 4 -135 0 320x180\n", false);
    WriteText(T("cameras-bad.txt"), "one 0 3 8 180 -10\none 0 3 8 0 0\n", false);
    RUN("shot-list", 1, M, "--shot", T("list.png"), "--view", "1", "--map", "tests/models", "--shot-list", T("cameras.txt"));
    RUN("shot-list-bad", 1, M, "--shot", T("list-bad.png"), "--map", "tests/models", "--shot-list", T("cameras-bad.txt"));
    // The cameras monolith finds, cuts, object pictures and a sheet; a line without an object; each flag; two maps
    WriteText(T("cameras-found.txt"), "spot look-at 0 1 3\nrock look-at-line 41 320x180\ntree look-at-line 36 copy 1\n"
                                      "round orbit -5 1 3 4 3 320x180\nplan plan 1\nside section z -2 area -8 -1 8 7 320x180\n", false);
    WriteText(T("cameras-lost.txt"), "none look-at-line 1\nold look-at-line old:134\nspot look-at 0 1 -2\n", false);
    RUN("shot-list-found", 0, M, "--shot", T("found.png"), "--view", "1", "--map", "tests/models", "--shot-list",
        T("cameras-found.txt"), "--shot-ids", "--sheet", "3");
    RUN("shot-diff", 1, M, "--shot", T("diff.png"), "--view", "1", "--map", "tests/models", "--shot-list", T("cameras-lost.txt"),
        "--shot-diff", "examples/01_minimal/scene", "--sheet", "3");
    RUN("shot-diff-missing", 1, M, "--shot", T("diff2.png"), "--map", "tests/models", "--shot-diff", "no/such/map");
    RUN("shot-look-at", 0, M, "--shot", T("at.png"), "--map", "tests/models", "--look-at", "0", "1", "3", "--shot-ids");
    RUN("shot-look-at-line", 1, M, "--shot", T("line.png"), "--map", "tests/models", "--look-at-line", "9999");
    RUN("shot-orbit", 0, M, "--shot", T("orbit.png"), "--map", "tests/models", "--orbit", "-5", "1", "3", "4", "3");
    RUN("shot-plan", 0, M, "--shot", T("plan.png"), "--map", "tests/models", "--plan", "1");
    RUN("shot-section", 0, M, "--shot", T("section.png"), "--map", "tests/models", "--section", "x", "0", "640x360");
    // Questions: every kind, beside a list of pictures; a map without models needs no window; a bad file
    WriteText(T("questions.txt"), "near 0 1 -2 5\nin -8 0 -10 8 3 0\nline 36\nline 34\naround 0 1 3\nray 0 1 9 0 1 -12\nunder 40\n"
                                  "under 36\nfits 0 0 9\nunder 9999\n", false);
    WriteText(T("questions-bad.txt"), "near 0 1 -2 5\nunder parts/a.map\n", false);
    RUN("ask-shot", 1, M, "--shot", T("ask.png"), "--map", "tests/models", "--ask", T("questions.txt"), "--shot-list", T("cameras.txt"));
    RUN("ask-models", 1, M, "--map", "tests/models", "--ask", T("questions.txt"));
    RUN("ask-no-window", 1, M, "--map", "tests/shapes", "--ask", T("questions.txt"));
    RUN("ask-bad", 1, M, "--map", "tests/models", "--ask", T("questions-bad.txt"));
    // (maps/pine_forest is a separate package: shot only when it is there)
    {
        struct stat st;
        if (stat("maps/pine_forest", &st) == 0 && S_ISDIR(st.st_mode)) {
            RUN("shot-pine-forest", 0, M, "--shot", T("pine.png"), "--view", "1", "--map", "maps/pine_forest");
            // Level 0 streaming: a budget too small for it, off, and a variation switch (the other set's meshes go)
            RUN("shot-stream-budget", 0, M, "--shot", T("pine-budget.png"), "--view", "1", "--map", "maps/pine_forest",
                "--settings-set", "stream_budget=1");
            RUN("shot-stream-off", 0, M, "--shot", T("pine-off.png"), "--view", "1", "--map", "maps/pine_forest",
                "--settings-set", "streaming=off");
            RUN("shot-stream-switch", 0, M, "--shot", T("pine-switch.png"), "--view", "1", "--map", "maps/pine_forest",
                "--switch-variation", "1@12");
        }
    }
    RUN("shot-render-scale", 0, M, "--shot", T("scale.png"), "--view", "2", "--render-scale", "0.5", "--upscale",
        "lanczos");
    RUN("shot-ao-baked", 0, M, "--shot", T("aobaked.png"), "--view", "1", "--ao", "baked");
    RUN("shot-ao-volume", 0, M, "--shot", T("aovol.png"), "--view", "2", "--map", "tests/models", "--ao-volume", "0.5",
        "0.6", "--render-scale", "0.75");
    RUN("reload-ao-volume", 0, M, "--shot", T("aovol2.png"), "--view", "1", "--ao", "baked", "--reload-test",
        "tests/models");

    // Graphics settings (settings.c, settingspanel.c, MS_Quality): every preset, a settings file written / read /
    // rejected, live changes incl. the renderer restart (shadow map size), the panel
    static const char *QUALITIES[] = {"potato", "low", "medium", "high", "ultra"};
    for (size_t i = 0; i < NOB_ARRAY_LEN(QUALITIES); i++) {
        const char *q = QUALITIES[i];
        RUN(nob_temp_sprintf("shot-quality-%s", q), 0, M, "--shot", T(nob_temp_sprintf("q-%s.png", q)), "--view", "1",
            "--quality", q);
    }
    RUN("settings-write", 0, M, "--settings", T("settings.ini"), "--settings-set", "preset=medium", "--settings-set",
        "bloom=off", "--settings-set", "fps_cap=monitor", "--dump-boxes", T("sb.txt"));
    RUN("settings-read", 0, M, "--shot", T("sr.png"), "--view", "2", "--settings", T("settings.ini"), "--quality",
        "low", "--render-scale", "0.6");
    WriteText(T("bad-settings.ini"), "preset = high\nbogus = 1\nrender_scale = abc\n", false);
    RUN("settings-bad-lines", 0, M, "--shot", T("sbad.png"), "--view", "2", "--settings", T("bad-settings.ini"));
    RUN("settings-bad-flag", 1, M, "--dump-boxes", T("sb2.txt"), "--settings-set", "nonsense=1");
    RUN("settings-restart", 0, M, "--shot", T("srs.png"), "--view", "2", "--quality", "low", "--settings-change",
        "preset=ultra");
    RUN("settings-restart-models", 0, M, "--shot", T("srm.png"), "--view", "1", "--map", "tests/models",
        "--settings-change", "shadow_size=4096", "--settings-change", "ao=baked", "--settings-change", "ssr=on",
        "--settings-change", "ssgi=on");
    RUN("settings-panel", 0, M, "--shot", T("panel.png"), "--view", "2", "--shot-hud", "--settings-panel", "--quality",
        "high");
    // --bench: a 10-frame headless bench, only when asked (one benchmark at a time on the machine)
    if (bench) {
        RUN("bench-window", 0, M, "--bench", "--headless", "--bench-frames", "10", "--bench-window", "4",
            "--no-profile", "--note", "leakcheck (not a measurement)");
    }
    RUN("reload-to-models", 0, M, "--shot", T("r1.png"), "--view", "2", "--reload-test", "tests/models");
    RUN("reload-to-default", 0, M, "--shot", T("r2.png"), "--view", "1", "--map", "tests/models", "--reload-test",
        "maps/monolith", "--frame-reuse");
    WriteText(T("broken.map"), "monolith 4\nbox 0 0 0 1 1 1\nbogus statement here\n", false);
    RUN("reload-to-broken", 0, M, "--shot", T("r3.png"), "--view", "1", "--map", "tests/models", "--reload-test",
        T("broken.map"));
    RUN("broken-map", 1, M, "--dump-boxes", T("broken.txt"), "--map", T("broken.map"));

    // A failing load whose message grows past any fixed size (the runtime's last error, MS_LastError): a package
    // folder with 60 long-named .map files and no <name>.map lists every one of them
    MkdirP(T("several"));
    for (int i = 1; i <= 60; i++) {
        WriteText(T(nob_temp_sprintf("several/candidate-%d-with-a-long-name-so-the-list-outgrows-old-buffers.map", i)),
                  "monolith 4\nbox 0 0 0 1 1 1\n", false);
    }
    RUN("several-maps", 1, M, "--dump-boxes", T("several.txt"), "--map", T("several"));
    RUN("reload-to-several", 0, M, "--shot", T("r4.png"), "--view", "1", "--map", "tests/models", "--reload-test",
        T("several"));

    // --bake-surface (bake.c): a shader with an MS_BAKE path, 3 levels into an atlas, then a map that reads the
    // tile through a data_sampler; and a material that doesn't exist (exit 1)
    MkdirP(T("bake/shaders"));
    WriteText(T("bake/shaders/s.glsl"),
              "#pragma usage opaque\nvoid fragment()\n{\n#ifdef MS_BAKE\n"
              "    ALBEDO = vec3(fract(POSITION.xy), float(MS_BAKE_LEVEL) / 8.0);\n#else\n    ALBEDO = vec3(0.5);\n"
              "#endif\n    ROUGHNESS = 0.5;\n}\n",
              false);
    WriteText(T("bake/bake.map"), "monolith 4\nmaterial \"s\" shader \"shaders/s.glsl\" alpha_cutoff 0\nbox 0 0 0 1 1 1\n",
              false);
    RUN("bake-surface", 0, M, "--map", T("bake"), "--bake-surface", "s", T("bake/tile"), "--bake-size", "64",
        "--bake-levels", "3", "--bake-face", "side");
    WriteText(T("bake/shaders/t.glsl"),
              "#pragma usage opaque\nuniform sampler2D u_tile;\nvoid fragment()\n{\n"
              "    ALBEDO = texelFetch(u_tile, ivec2(fract(POSITION.xz) * 64.0), 0).rgb;\n}\n",
              false);
    WriteText(T("bake/bake.map"),
              "material \"t\" shader \"shaders/t.glsl\" data_sampler u_tile \"tile.png\" alpha_cutoff 0\nuse \"t\"\n"
              "box 2 0 0 3 1 1\n",
              true);
    RUN("shot-data-sampler", 0, M, "--shot", T("bake.png"), "--map", T("bake"));
    RUN("bake-no-material", 1, M, "--map", T("bake"), "--bake-surface", "nope", T("bake/x"));

    // Manual edits (mapedit.c) on a copy; the last command fails on purpose (exit 1)
    CopyTree("tests/models", T("edit-models"));
    WriteText(T("edits.txt"),
              "select line 47\nmove 0 1 0\nselect line 36 copy 1\nmove 0.5 0 0\nturn 15\nselect line 32\nturn 90\n"
              "duplicate 0 0 3\nselect line 30 copy 2\nremove\nselect line 26\nadd \"models/tree_oak.glb\" 8 0 8\n"
              "undo\nundo\nredo\nprint\nselect id 1\nid 40\nselect line 26\nalso id 40\nid\nundo\n"
              "select line 9999\nremove\n",
              false);
    RUN("apply-edits", 1, M, "--apply-edits", T("edits.txt"), "--map", T("edit-models"));

    // Live edits (--edit-script: the working copy, MS_EditSetText, the caches redrawn in part, the preview,
    // save, and the rebase after an outside change with a step that no longer applies)
    CopyTree("tests/models", T("live-models"));
    GrepOutPrefix("tests/models/models.map", T("live-changed.map"), "repeat 3 4 0 0 model \"models/tree_oak.glb\"");
    WriteText(T("live-changed.map"), "group \"added on disk\"\nid 1 box 8 0 8 9 1 9\n", true);
    WriteText(T("live.txt"),
              nob_temp_sprintf("select line 30 copy 1\nalso line 36 copy 1\nalso line 45\npreview move 0 1 0\n"
                               "preview move 1 1 0\npreview end\npreview move 0.5 0 0\nmove 0.5 0 0\nundo\nredo\n"
                               "select line 34\nduplicate 0 0 3\nturn 90\nselect line 26\n"
                               "add \"models/rock_largeA.glb\" 2 0 5\nsave\nselect line 44\nmove 0 0 1\nselect id 1\n"
                               "move 0 1 0\nselect line 49\nremove\nprint\ndisk %s/live-changed.map\nprint\n"
                               "select line 30\n",
                               gTmp),
              false);
    RUN("edit-script-shot", 0, M, "--shot", T("live.png"), "--view", "1", "--map", T("live-models"), "--edit-script",
        T("live.txt"), "--fog-cache", "1", "2", "--ao-volume", "0.5", "0.6", "--shot-hud", "--edit-mode");
    CopyTree("tests/models", T("live-models2"));
    RUN("edit-script-dump", 0, M, "--dump-entities", T("live-entities.txt"), "--map", T("live-models2"),
        "--edit-script", T("live.txt"));
    RUN("edit-script-alone", 1, M, "--map", T("live-models2"), "--edit-script", T("live.txt"));

    // Shapes (tests/shapes): the generated meshes, their draws and paint, a compiled copy, the triangle report,
    // live edits of shape lines with a preview and shape-add
    RUN("shot-shapes", 0, M, "--shot", T("shapes.png"), "--view", "7", "--map", "tests/shapes");
    CopyTree("tests/shapes", T("shapes"));
    RUN("compile-shapes", 0, M, "--map", T("shapes"), "--compile", T("shapes/shapes.mapb"));
    RUN("shot-shapes-compiled", 0, M, "--shot", T("shapes-c.png"), "--view", "1", "--map", T("shapes/shapes.mapb"));
    RUN("tri-report-shapes", 0, M, "--tri-report", T("shapes-tri.txt"), "--map", "tests/shapes");
    WriteText(T("shapes-live.txt"),
              "select line 143\npreview move 1 0 0\npreview turn 30\npreview end\nmove 0 0 1\nturn 45\nselect id 31\n"
              "scale 1.2\nselect none\nshape-add capsule 0 0 -12 1 2 1\nundo\nredo\nselect line 161\nremove\n",
              false);
    RUN("edit-script-shapes", 0, M, "--shot", T("shapes-live.png"), "--view", "1", "--map", "tests/shapes", "--edit-script",
        T("shapes-live.txt"));
    // Shapes in the editor (docs/editor-tools.md 2.8, stream D): the picker's Shapes section (thumbnails)
    // placing a cylinder at the crosshair, a cone on the work plane with ALT (input shim) and its undo,
    // strokes on every kind's parts (first strokes allocate), face groups on a cylinder, save, a stroke
    // through the screen, the draw panel over a shape, --pick on one, a shape selected by a click
    // reflection probes (docs/reflection-probes.md): their pictures, a compiled copy, a reload, a variation switch, live edits
    RUN("shot-probes", 0, M, "--shot", T("probes.png"), "--view", "2", "--map", "tests/probes", "--reload-test", "tests/probes");
    CopyTree("tests/probes", T("probes"));
    RUN("compile-probes", 0, M, "--map", T("probes"), "--compile", T("probes/probes.mapb"));
    RUN("shot-probes-compiled", 0, M, "--shot", T("probes-c.png"), "--view", "2", "--variation", "1", "--map", T("probes/probes.mapb"));
    WriteText(T("probes-live.txt"),
              "probe-add 0 0 40 10 9 20 fade 1\nundo\nredo\nselect id 2\nprobe-set fade 3 eye 0 4 0\nscale 1 0.5 1\nturn 90 0 0\nremove\n", false);
    RUN("edit-script-probes", 0, M, "--shot", T("probes-live.png"), "--view", "1", "--map", "tests/probes", "--edit-script",
        T("probes-live.txt"));
    CopyTree("tests/shapes", T("shapes-place"));
    RUN("picker-shape", 0, M, "--shot", T("shapes-pick.png"), "--view", "2", "--shot-hud", "--map", T("shapes-place"),
        "--model-picker", "cylinder", "--model-picker-key", "enter");
    WriteText(T("shapes-place.in"),
              "at 800 700\nwait 3\npress I\nwait 3\npress C\npress O\npress N\npress E\nwait 3\ndown ALT\npress ENTER\nup ALT\n"
              "wait 3\ndown CTRL\npress Z\nup CTRL\nwait 3\n",
              false);
    RUN("picker-shape-plane", 0, M, "--shot", T("shapes-place.png"), "--shot-hud", "--view", "2", "--map", T("shapes-place"),
        "--edit-mode", "--input-script", T("shapes-place.in"), "--work-plane", "1.5");
    CopyTree("tests/shapes", T("shapes-paint"));
    WriteText(T("shapes-paint.txt"),
              "color 230 30 30 255\nsize 3\nstroke uv id 30:0 0 0.02 0.5 0.98 0.5\nstroke uv id 30:0 1 0.2 0.2 0.8 0.8\n"
              "stroke uv id 31:0 3 0.1 0.1 0.9 0.9\nstroke uv id 32:0 0 0 0.5 1 0.5\nstroke uv id 33:0 1 0.2 0.5 0.8 0.5\n"
              "stroke uv id 34:0 2 0 0.5 1 0.5\nstroke uv id 35:0 1 0.1 0.9 0.9 0.1\nfaces 0 0\n"
              "stroke uv id 30:0 2 0.2 0.8 0.8 0.2\nfaces 0 1 1\nresize\nprint\nsave\n"
              "stroke px 520 420 700 430\nhover px 600 380\nundo\nprint\n",
              false);
    RUN("paint-shapes", 0, M, "--shot", T("shapes-paint.png"), "--view", "2", "--map", T("shapes-paint"), "--paint-script",
        T("shapes-paint.txt"));
    RUN("draw-panel-shape", 0, M, "--shot", T("shapes-panel.png"), "--shot-hud", "--view", "2", "--map", "tests/shapes",
        "--draw-panel", "--cursor", "600", "400");
    RUN("pick-shape", 0, M, "--shot", T("shapes-pick2.png"), "--view", "2", "--eye", "-2", "1", "0", "--look", "180", "0", "--map",
        "tests/shapes", "--pick");
    WriteText(T("shapes-click.in"), "wait 2\nclick left\nwait 3\n", false);
    RUN("click-shape", 0, M, "--shot", T("shapes-click.png"), "--shot-hud", "--view", "2", "--eye", "-2", "1", "0", "--look", "180",
        "0", "--map", "tests/shapes", "--input-script", T("shapes-click.in"));

    // A step undone past the save point, then a new edit (the undone step moves to lost[]), then a change on
    // disk: the lost step is reported failed
    CopyTree("tests/models", T("lost-models"));
    CatInto("tests/models/models.map", T("lost-changed.map"), false);
    WriteText(T("lost-changed.map"), "# changed on disk\n", true);
    WriteText(T("lost.txt"),
              nob_temp_sprintf("select line 40\nturn 0 25 15\nsave\nundo\nselect line 30\nduplicate 0 0 -3\nprint\n"
                               "disk %s\nprint\n",
                               T("lost-changed.map")),
              false);
    RUN("edit-script-lost", 0, M, "--dump-boxes", T("lost-boxes.txt"), "--map", T("lost-models"), "--edit-script",
        T("lost.txt"));
    // A map in several map-text files (tests/imports: the main file, parts, a nested part): live edits of
    // objects in parts (the working copy per file), save, undo, duplicate; then move-to-file on the
    // single-file twin through --apply-edits (a new part, its self-check, undo, redo), and the compile
    CopyTree("tests/imports", T("imp-pkg"));
    WriteText(T("imp.txt"),
              "select group \"part a\"\nmove 0 1 0\nsave\nundo\nselect group \"part c (nested)\"\n"
              "duplicate 0 0 2\nprint\nselect line parts/b.map:6\nprint\n",
              false);
    // (the copies' folder names are not the map's: the map file is named, the package has two .map files)
    RUN("edit-script-imports", 0, M, "--dump-scene", T("imp-scene.txt"), "--map",
        nob_temp_sprintf("%s/imports.map", T("imp-pkg")), "--edit-script", T("imp.txt"));
    CopyTree("tests/imports", T("imp-flat"));
    WriteText(T("mtf.txt"), "select group \"part b\"\nmove-to-file \"parts/moved.map\"\nundo\nredo\n", false);
    RUN("apply-move-to-file", 0, M, "--apply-edits", T("mtf.txt"), "--map", nob_temp_sprintf("%s/imports-flat.map", T("imp-flat")));
    // Groups as units (docs/editor-tools.md 3): every group op with its self-check, undo and redo, live
    // across the parts (the main file's lines into a part's group, a new group, a copy, a delete), and
    // the groups panel (F6) driven by the input shim: filter, rename field, a delete armed and done
    WriteText(T("groups.txt"),
              "select group \"part a\"\ngroup-rename \"part a\" \"part a renamed\"\nundo\nredo\n"
              "group-duplicate \"part a renamed\" \"part a copy\" 0 0 4\nundo\nredo\n"
              "select group \"main: before the imports\"\ngroup-move \"part b\"\nundo\nredo\n"
              "select group \"main: after the imports\"\ngroup-new \"main: new\"\nundo\nredo\n"
              "group-delete \"part a copy\"\nundo\nredo\nprint\n",
              false);
    RUN("edit-script-groups", 0, M, "--dump-scene", T("groups-scene.txt"), "--map",
        nob_temp_sprintf("%s/imports.map", T("imp-pkg")), "--edit-script", T("groups.txt"));
    WriteText(T("groups-input.txt"),
              "wait 2\npress DOWN\ndown CTRL\npress R\nup CTRL\npress X\npress ENTER\nwait 2\npress DELETE\npress DELETE\n"
              "wait 2\ndown CTRL\npress D\nup CTRL\nwait 2\n",
              false);
    RUN("groups-panel", 0, M, "--shot", T("groups.png"), "--view", "1", "--map", nob_temp_sprintf("%s/imports.map", T("imp-pkg")),
        "--shot-hud", "--groups-panel", "part", "--input-script", T("groups-input.txt"));
    RUN("compile-imports", 0, M, "--map", nob_temp_sprintf("%s/imports.map", T("imp-pkg")), "--compile", nob_temp_sprintf("%s/imports.mapb", T("imp-pkg")));
    RUN("dump-entities", 0, M, "--dump-entities", T("entities.txt"), "--map", "tests/models");
    // Pivots, group ids and movable lines (docs/movable-objects.md): the dumps of tests/pivots (a GPU load with
    // its units and group records), its compiled map, and a load of that compiled map
    RUN("dump-pivots", 0, M, "--dump-scene", T("pivots-scene.txt"), "--map", "tests/pivots");
    RUN("dump-pivots-entities", 0, M, "--dump-entities", T("pivots-entities.txt"), "--map", "tests/pivots");
    CopyTree("tests/pivots", T("pivots-pkg"));
    RUN("compile-pivots", 0, M, "--map", "tests/pivots", "--compile", nob_temp_sprintf("%s/pivots.mapb", T("pivots-pkg")));
    RUN("dump-pivots-compiled", 0, M, "--dump-scene", T("pivots-compiled.txt"), "--map",
        nob_temp_sprintf("%s/pivots.mapb", T("pivots-pkg")));
    RUN("edit-mode-hud", 0, M, "--shot", T("edit.png"), "--view", "1", "--map", "tests/models", "--shot-hud",
        "--edit-mode", "--select", "36");
    RUN("edit-id-panel", 0, M, "--shot", T("edit-id.png"), "--view", "1", "--map", "tests/models", "--shot-hud",
        "--edit-mode", "--select", "30", "--edit-id", "57");

    // `id` and `id remove` (the last command fails on purpose: line 30 has no id any more); the id panel (F5)
    // open on the default map, filtered, and after live edits that give and remove ids (its rows rebuilt) with
    // the edit mode's number field open beside it
    CopyTree("tests/models", T("id-models"));
    WriteText(T("id.txt"), "select line 30\nid\nalso line 36\nid\nid remove\nundo\nredo\nselect line 30\nid remove\n",
              false);
    RUN("apply-id-remove", 1, M, "--apply-edits", T("id.txt"), "--map", T("id-models"));
    RUN("id-panel", 0, M, "--shot", T("idpanel.png"), "--view", "1", "--shot-hud", "--id-panel");
    RUN("keys-panel", 0, M, "--shot", T("keys.png"), "--view", "1", "--shot-hud", "--keys-panel", "grab");
    // the keybindings panel searching every section (wrapped rows, headings), and the HUD's key-hint
    // strip (keyhints.c) in edit mode with a selection and CTRL held, then F1 stepping through the HUD
    WriteText(T("keys-search.txt"), "wait 3\npress W\npress A\npress S\npress D\nwait 3\n", false);
    RUN("keys-panel-search", 0, M, "--shot", T("keys2.png"), "--view", "1", "--shot-hud", "--keys-panel", "",
        "--input-script", T("keys-search.txt"));
    WriteText(T("key-hints.txt"), "wait 3\ndown CTRL\nwait 3\nup CTRL\npress F1\nwait 2\npress F1\nwait 2\npress F1\nwait 3\n",
              false);
    RUN("key-hints", 0, M, "--shot", T("keyhints.png"), "--view", "1", "--map", "tests/shapes", "--shot-hud", "--key-hints",
        "--edit-mode", "--select", "139", "--input-script", T("key-hints.txt"));

    // The draw panel (docs/painting.md 13.2): drawn whole and one section; clicks through the input shim (the
    // hex field typed into, a number field applied by a click on the next one, a slider, buttons)
    RUN("draw-panel", 0, M, "--shot", T("drawpanel.png"), "--view", "1", "--shot-hud", "--draw-panel");
    RUN("draw-panel-color", 0, M, "--shot", T("drawpanel2.png"), "--view", "1", "--shot-hud", "--draw-panel", "color",
        "--shot-size", "1280", "720");
    // (the panel's layout at 1280 x 720 with maps/monolith's concrete wall as its target (a new rectangle): the
    // hex field, the R and G fields, the soft and square pens; a scripted --draw-panel shot goes through the
    // draw mode's own input, and its keys never reach the designer)
    WriteText(T("drawpanel.txt"),
              "at 155 435\nclick left\nwait 2\npress 3\npress C\npress 8\npress 0\npress F\npress F\npress ENTER\n"
              "wait 2\nat 266 335\nclick left\nwait 2\npress 7\nat 266 359\nclick left\nwait 3\npress ESCAPE\n"
              "at 155 241\nclick left\nwait 2\nat 100 241\nclick left\nwait 2\n",
              false);
    RUN("draw-panel-input", 0, M, "--shot", T("drawpanel3.png"), "--view", "1", "--shot-hud", "--draw-panel",
        "--shot-size", "1280", "720", "--input-script", T("drawpanel.txt"));
    RUN("draw-panel-bad", 1, M, "--shot", T("drawpanel4.png"), "--draw-panel", "nosuch");

    // Painting (docs/painting.md: the paint layer): --paint-script on a copy of tests/models with every pen on
    // the tile wall, the ground and the awning (a surface shader; first strokes allocate rectangles in their
    // materials' atlases), a stroke that goes on onto another face of the same box (one step), face groups, a
    // resize, the pixel look, models (the Kenney rock's "rock" override: its file is unwrapped first), undo /
    // redo, the eyedropper (an opaque paint texel, then the G-buffer albedo of a render), clear, save
    // (atlases, unwrap sidecars, the map, licence rows and sidecars), the hot reload's poll, and a stroke on
    // the sky, refused (the last command: exit 1); then a rebase on the saved copy (an atlas and the map
    // changed on disk, the stroke replayed); --apply-edits with a paint script (a hidden window) and with the
    // paint ops of the edit script; tests/rotated (a turned merged box, an instanced one) in paint
    // coordinates; the draw mode's HUD and brush cursor; strokes, undo, the eyedropper and leaving through the
    // input shim; a click on a model that needs an unwrap (the note, then the unwrap and the stroke a frame
    // later)
    CopyTree("tests/models", T("paint-models"));
    WriteText(T("paint.txt"),
              "pen square\nsize 16\ncolor 30 60 230 128\nstroke px 720 380 880 380\nstroke px 990 380 1000 400\n"
              "pen round\nsize 6\nstroke px 700 330 700 355\nfaces 0 0 1 1 2 2\ndensity 32\nresize\npixel on\n"
              "pen round\nsize 1\ncolor 200 30 30\nstroke px 600 600 1000 640\nsize 16\ncolor 200 30 30 128\n"
              "stroke px 600 620 1000 660 800 560\npen soft\nhardness 0.3\nstroke px 640 470 760 480\npen eraser\n"
              "stroke px 700 600 900 600\npen fill\ndab px 1000 520\ndab px 720 350\npick px 1000 520\n"
              "pick px 400 500\nundo\nundo\nredo\nprint\nsave\npoll\nprint\npen round\nsize 8\ncolor 20 200 20\n"
              "dab px 580 565\nclear\nsave\nprint\nstroke px 850 150 860 150\n",
              false);
    RUN("paint-script", 1, M, "--shot", T("paint.png"), "--view", "1", "--map", T("paint-models"), "--paint-script",
        T("paint.txt"));
    CatInto(T("paint-models/models.map"), T("paint-changed.map"), false);
    WriteText(T("paint-changed.map"), "# changed on disk\n", true);
    WriteText(T("paint-rebase.txt"),
              nob_temp_sprintf("pen round\nsize 8\nstroke px 600 470 700 480\n"
                               "put tests/models/textures/tiles.png textures/paint/ground.png\ndisk %s/paint-changed.map\n"
                               "print\n",
                               gTmp),
              false);
    RUN("paint-rebase", 0, M, "--shot", T("paint2.png"), "--view", "1", "--map", T("paint-models"), "--paint-script",
        T("paint-rebase.txt"));
    CopyTree("tests/models", T("paint-apply"));
    WriteText(T("paint-apply-edits.txt"), "select line 30 copy 1\nmove 0 0 1\n", false);
    WriteText(T("paint-apply.txt"), "pen round\nsize 4\nstroke px 700 700 900 720\nsave\nprint\n", false);
    RUN("paint-apply", 0, M, "--map", T("paint-apply"), "--apply-edits", T("paint-apply-edits.txt"), "--paint-script",
        T("paint-apply.txt"));
    // (the paint ops in an edit script: the atlases exist on disk, as an --apply-edits map needs them)
    CopyTree("tests/models", T("paint-ops"));
    MkdirP(T("paint-ops/textures/paint"));
    nob_copy_file(T("paint-models/textures/paint/ground.png"), T("paint-ops/textures/paint/ground.png"));
    WriteText(T("paint-ops.txt"),
              "select line 26\n"
              "paint-add \"ground\" \"textures/paint/ground.png\" faces +y,+z 0 0 64 64 nearest\n"
              "paint-add \"ground\" \"textures/paint/ground.png\" faces +z 68 0 32 32\n"
              "paint-set \"ground\" faces +y,+z,-x 0 0 64 64\npaint-remove \"ground\" faces -x\nselect line 40\n"
              "paint-add own slot 1 0 0 64 64 nearest\npaint-set own slot 1 trilinear\npaint-remove own\nundo\n"
              "select line 26\npaint-remove \"ground\"\n"
              "paint-add \"ground\" \"textures/paint/ground.png\" faces +q 0 0 4 4\n",
              false);
    RUN("paint-ops", 1, M, "--map", T("paint-ops"), "--apply-edits", T("paint-ops.txt"));
    CopyTree("tests/rotated", T("paint-rot"));
    WriteText(T("paint-rot.txt"),
              "color 200 30 30 160\nsize 12\nstroke uv entity d21aa771:0 4 0.2 0.5 0.8 0.5\n"
              "dab uv entity bf614502:0 2 0.5 0.5\ndab uv entity f0ae616b:0 4 0.5 0.5\npen fill\n"
              "dab uv id 3:0 0 0.5 0.5\nundo\nredo\nsave\nprint\n",
              false);
    RUN("paint-rot", 0, M, "--map", T("paint-rot"), "--apply-edits", "/dev/null", "--paint-script", T("paint-rot.txt"));
    // The paint grid (docs/painting.md 17): tests/models painted without a grid (a box face, a Kenney model
    // unwrapped at the density) and saved, then given `env paint.grid 24`: Fit to grid on both (hovered: the
    // box's entry is resampled onto its cells), a first stroke on a face's grid cells, a face group grown to
    // its cells, undo, save; then the panel's Grid section on it
    CopyTree("tests/models", T("paint-grid"));
    WriteText(T("paint-grid1.txt"), "pixel on\ncolor 30 60 230 255\npen square\nsize 3\nstroke px 720 380 880 380\npen round\n"
                                    "dab px 1000 520\nsave\nprint\n", false);
    RUN("paint-grid-before", 0, M, "--shot", T("paintgrid1.png"), "--view", "1", "--map", T("paint-grid"), "--paint-script",
        T("paint-grid1.txt"));
    WriteText(T("paint-grid/models.map"), "env paint.grid 24\n", true);
    WriteText(T("paint-grid2.txt"), "hover px 720 380\nresize\nhover px 1000 520\nresize\npen square\nsize 1\n"
                                    "stroke px 600 600 1000 640\nfaces 0 0 1 1 2 2\nundo\nprint\nsave\nprint\n", false);
    RUN("paint-grid", 0, M, "--shot", T("paintgrid2.png"), "--view", "1", "--map", T("paint-grid"), "--paint-script",
        T("paint-grid2.txt"));
    // Runtime paint (docs/painting.md 19): --runtime-paint-script on a copy of tests/runtime-paint: paint, stamp,
    // ray, read, clear, frame, print (a stamp image, an atlas that grows from 256 and a 1 MiB budget)
    CopyTree("tests/runtime-paint", T("runtime-paint"));
    WriteText(T("runtime-paint.txt"),
              "print\npaint -30 2 -8 0 1 0 0.9 0 220 30 30 255 over disc\npaint -30 1 -7 0 0 1 0.7 0 30 60 220 255 over square\n"
              "ray -19 1.2 -2 0 0 -1 0.8 0 220 30 30 255 over disc\nray -14 1.5 25 0 0 -1 0.5 0 220 30 30 255 over disc\n"
              "ray -30 1 25 0 0 -1 0.5 0 220 30 30 255 over disc\nstamp runtime-paint/stamps/heart8.png -26 2 -8 0 1 0 0.8 0 255 60 90 255 over\n"
              "paint -23 1.4 -23 0 0 1 0.35 0 250 220 30 255 multiply disc\npaint -28.97 2 -24 0 1 0 1t 0 0 160 255 255 replace square\n"
              "paint -30 2 -8 0 1 0 0.3 0 0 0 0 255 erase disc\nread -30 2 -8 0 1 0\nframe\nprint\nclear\nframe\nprint\n"
              "paint 60 -0.05 -10 0 1 0 0.5 0 220 30 30 255 over disc\npaint -30 2 -8 0 1 0 0.5 0 220 30 30 255 over disc\nframe\n", false);
    RUN("runtime-paint", 0, M, "--shot", T("runtime-paint.png"), "--view", "2", "--map", T("runtime-paint"), "--runtime-paint-script",
        T("runtime-paint.txt"));
    RUN("runtime-paint-ownuv", 0, M, "--shot", T("runtime-paint4.png"), "--view", "15", "--map", T("runtime-paint"),
        "--runtime-paint-script", T("runtime-paint/scripts/ownuv.txt"));
    RUN("runtime-paint-growth", 0, M, "--shot", T("runtime-paint2.png"), "--view", "2", "--map", T("runtime-paint"),
        "--runtime-paint-atlas", "256", "--runtime-paint-script", T("runtime-paint/scripts/growth.txt"));
    RUN("runtime-paint-full", 0, M, "--shot", T("runtime-paint3.png"), "--view", "2", "--map", T("runtime-paint"),
        "--runtime-paint-atlas", "256", "--runtime-paint-budget", "1", "--runtime-paint-script", T("runtime-paint/scripts/full.txt"));
    RUN("runtime-paint-dump", 0, M, "--map", T("runtime-paint"), "--runtime-paint", "--dump-scene", T("runtime-paint-dump.txt"));
    RUN("draw-panel-grid", 0, M, "--shot", T("drawpanel5.png"), "--view", "1", "--map", T("paint-grid"), "--shot-hud",
        "--draw-panel", "density", "--cursor", "800", "380");
    RUN("draw-mode-hud", 0, M, "--shot", T("drawmode.png"), "--view", "1", "--map", T("paint-models"), "--shot-hud",
        "--draw-mode", "--cursor", "800", "600");
    WriteText(T("paint-input.txt"),
              "at 600 600\nwait 2\ndown lmb\nmove 200 20 10\nup lmb\nwait 2\ndown CTRL\npress Z\nup CTRL\nwait 2\n"
              "press 4\nat 650 620\ndown lmb\nmove 150 0 5\nup lmb\nwait 2\ndown ALT\nclick left\nup ALT\nwait 2\n"
              "press X\npress B\nwait 2\npress B\nwait 2\n",
              false);
    CopyTree("tests/models", T("paint-input-models"));
    RUN("draw-mode-input", 0, M, "--shot", T("drawmode2.png"), "--view", "1", "--map", T("paint-input-models"),
        "--shot-hud", "--draw-mode", "--input-script", T("paint-input.txt"));
    CopyTree("tests/models", T("paint-unwrap-input"));
    WriteText(T("paint-unwrap-input.txt"), "at 800 370\nwait 2\nclick left\nwait 4\ndown CTRL\npress Z\nup CTRL\nwait 2\n",
              false);
    RUN("draw-unwrap-input", 0, M, "--shot", T("drawmode3.png"), "--view", "1", "--map", T("paint-unwrap-input"),
        "--shot-hud", "--draw-mode", "--input-script", T("paint-unwrap-input.txt"));

    // The brush cursor and the panel on real paint: the fill outline of a model's UV island (the slot's
    // triangles and islands cached), a ring across a model's triangles after its first stroke, and the panel on
    // a painted box whose faces were regrouped (live only: nothing is saved)
    CopyTree("tests/models", T("paint-cursor-models"));
    WriteText(T("paint-cursor1.txt"), "pen fill\n", false);
    RUN("draw-cursor-fill", 0, M, "--shot", T("drawcursor1.png"), "--view", "2", "--map", T("paint-cursor-models"),
        "--shot-hud", "--draw-mode", "--paint-script", T("paint-cursor1.txt"), "--cursor", "850", "150");
    WriteText(T("paint-cursor2.txt"), "pen round\nsize 16\ndab px 850 150\n", false);
    RUN("draw-cursor-model", 0, M, "--shot", T("drawcursor2.png"), "--view", "2", "--map", T("paint-cursor-models"),
        "--shot-hud", "--draw-mode", "--paint-script", T("paint-cursor2.txt"), "--cursor", "850", "150");
    WriteText(T("paint-cursor3.txt"), "pen square\nsize 8\ndab px 800 700\nfaces 0 0 0 1 0 0\n", false);
    RUN("draw-panel-paint", 0, M, "--shot", T("drawcursor3.png"), "--view", "2", "--map", T("paint-cursor-models"),
        "--shot-hud", "--draw-panel", "--paint-script", T("paint-cursor3.txt"), "--cursor", "800", "700");
    RUN("id-panel-filter", 0, M, "--shot", T("idpanel2.png"), "--view", "1", "--shot-hud", "--id-panel", "block");
    CopyTree("tests/models", T("id-models2"));
    WriteText(T("id-live.txt"), "select line 30\nid 5\nselect line 36\nalso line 40\nid\nselect id 5\nid remove\n", false);
    RUN("id-panel-live", 0, M, "--shot", T("idpanel3.png"), "--view", "1", "--map", T("id-models2"), "--shot-hud",
        "--id-panel", "tree", "--edit-script", T("id-live.txt"), "--edit-mode", "--select", "45", "--edit-id", "9");

    // The transform ops (mapedit.c) on a copy, the last command fails on purpose (a light can't be scaled);
    // live with turn / scale previews; the transform modal (transform.c) open, committed, cancelled
    CopyTree("tests/models", T("xform-models"));
    WriteText(T("xform.txt"),
              "select line 41\nturn 0 30 0\nscale 1.25\nselect line 40\nturn 0 0 15 local\nturn 10 20 30 pivot 1 0 1\n"
              "scale 1 2 1\nselect line 36 copy 1\nturn 37.5 pivot 0 0 -2\nselect line 32\nsize 0 0.5 3\n"
              "turn 90 pivot 0 0 -8\nselect line 30 copy 2\nscale 1.25 1 2\nselect line 30\nturn -90 pivot 0 0 -8\n"
              "undo\nredo\nselect line 49\nscale 2\n",
              false);
    RUN("apply-xform", 1, M, "--apply-edits", T("xform.txt"), "--map", T("xform-models"));
    CopyTree("tests/models", T("xform-live"));
    WriteText(T("xform-live.txt"),
              "select line 30\nalso line 36\nalso line 40\nalso line 45\npreview turn 90 pivot 0 0 0\n"
              "preview scale 1.5 pivot 0 0 0\npreview end\n",
              false);
    HeadLinesAppend(T("xform.txt"), T("xform-live.txt"), 18);
    RUN("edit-script-xform", 0, M, "--shot", T("xform.png"), "--view", "1", "--map", T("xform-live"), "--edit-script",
        T("xform-live.txt"), "--fog-cache", "1", "2", "--ao-volume", "0.5", "0.6");
    RUN("edit-modal-hud", 0, M, "--shot", T("modal.png"), "--view", "1", "--map", "tests/models", "--shot-hud",
        "--select", "30", "--select", "36", "--select", "40", "--edit-modal", "r xx 30");
    CopyTree("tests/models", T("modal-models"));
    RUN("edit-modal-commit", 0, M, "--shot", T("modal-commit.png"), "--view", "1", "--map", T("modal-models"),
        "--select", "30", "--select", "40", "--edit-modal", "s Y 1.5 commit");
    RUN("edit-modal-cancel", 0, M, "--shot", T("modal-cancel.png"), "--view", "1", "--map", "tests/models", "--select",
        "30", "--select", "40", "--select", "45", "--edit-modal", "g x 1.25 cancel");

    // The rotate gizmo and the R step / reset (docs/live-editing.md 11.10), on a model and on turned boxes
    RUN("gizmo-hover", 0, M, "--shot", T("gizmo.png"), "--view", "1", "--map", "tests/models", "--shot-hud", "--select",
        "40", "--edit-modal", "gizmo hover y");
    CopyTree("tests/models", T("gizmo-models"));
    RUN("gizmo-ring", 0, M, "--shot", T("gizmo-ring.png"), "--view", "1", "--map", T("gizmo-models"), "--shot-hud",
        "--select", "40", "--edit-modal", "ring y 37.5 commit");
    RUN("gizmo-ball", 0, M, "--shot", T("gizmo-ball.png"), "--view", "1", "--map", T("gizmo-models"), "--select", "40",
        "--edit-modal", "ball 30 -10 commit");
    RUN("gizmo-view", 0, M, "--shot", T("gizmo-view.png"), "--view", "1", "--map", T("gizmo-models"), "--select", "40",
        "--edit-modal", "ring view 20 cancel");
    CopyTree("tests/rotated", T("gizmo-rotated"));
    RUN("step-r90", 0, M, "--shot", T("step.png"), "--view", "1", "--map", T("gizmo-rotated"), "--select", "155",
        "--edit-modal", "r90");
    RUN("reset-rotation", 0, M, "--shot", T("reset.png"), "--view", "1", "--map", T("gizmo-rotated"), "--select", "147",
        "--edit-modal", "reset");
    RUN("gizmo-ring-box", 0, M, "--shot", T("gizmo-box.png"), "--view", "1", "--map", T("gizmo-rotated"), "--select",
        "142", "--edit-modal", "ring x 15 commit");

    // Turned boxes (box / block lines with `rot`): merged and instanced meshes, the caches, a reload, live edits
    // that add, change and drop a rotation, previews
    RUN("rotated-shot", 0, M, "--shot", T("rotated.png"), "--view", "2", "--map", "tests/rotated", "--fog-cache", "1",
        "2", "--ao-volume", "0.5", "0.6");
    RUN("rotated-reload", 0, M, "--shot", T("rotated-reload.png"), "--view", "1", "--map", "tests/rotated",
        "--reload-test", "tests/models");
    CopyTree("tests/rotated", T("rotated-live"));
    WriteText(T("rotated-live.txt"),
              "select line 147\npreview turn 0 30 0\npreview end\nturn 0 30 0 local\nrotation 0 0 0\nselect line 142\n"
              "turn 37.5\nturn -37.5\nundo\nselect line 149\nturn 15 pivot 0 0 0\n",
              false);
    RUN("rotated-edits", 0, M, "--shot", T("rotated-live.png"), "--view", "1", "--map", T("rotated-live"),
        "--edit-script", T("rotated-live.txt"), "--ao-volume", "0.5", "0.6");

    // The modal through the input shim (--input-script): a click selects a repeat copy, R / G / S with the
    // mouse, a lock, typed digits, LMB / ENTER / RMB, the cursor hidden and shown again, CTRL+S
    CopyTree("tests/models", T("input-models"));
    WriteText(T("input.txt"),
              "at 1180 440\nclick left\nwait 2\ndown ALT\npress R\nup ALT\nmove 140 0 10\nclick left\nwait 2\n"
              "press G\npress X\nmove 60 0 5\npress ENTER\npress S\nmove 80 0 5\nclick right\ndown ALT\npress R\n"
              "up ALT\npress Y\npress 4\npress 5\npress ENTER\nwait 2\ndown CTRL\npress S\nup CTRL\n",
              false);
    RUN("input-script", 0, M, "--shot", T("input.png"), "--view", "2", "--map", T("input-models"), "--shot-hud",
        "--edit-mode", "--frame-reuse", "--input-script", T("input.txt"));
    WriteText(T("input-square.txt"), "select line 32\nsize 2 0 2\n", false);
    CopyTree("tests/models", T("input-square"));
    RUN("input-square-prep", 0, M, "--apply-edits", T("input-square.txt"), "--map", T("input-square"));
    WriteText(T("input-noop.txt"), "at 860 352\ndown ALT\npress R\nup ALT\nclick left\n", false);
    RUN("input-noop", 0, M, "--shot", T("input-noop.png"), "--view", "1", "--map", T("input-square"), "--shot-hud",
        "--select", "32", "--edit-mode", "--input-script", T("input-noop.txt"));
    // The pen in snip mode (strokes by drags, removing them) and volume corners on the work plane (ALT, PGUP)
    WriteText(T("input-pen.txt"),
              "press C\npress D\npress A\nat 400 650\ndown lmb\nmove 120 -60 6\nup lmb\npress O\nat 1200 450\ndown lmb\n"
              "move 70 20 5\nup lmb\npress F\nat 700 200\ndown lmb\nmove 60 -10 4\nmove 40 40 4\nmove -60 10 4\nup lmb\n"
              "press BACKSPACE\ndown SHIFT\npress BACKSPACE\nup SHIFT\nat 300 300\ndown lmb\nmove 50 50 3\nup lmb\nwait 2\n"
              "press ESCAPE\nwait 3\npress V\nwait 2\ndown ALT\npress PAGE_UP\nclick left\nmove 100 20 4\nclick left\nup ALT\n"
              "move 0 -30 3\nclick left\nwait 2\n",
              false);
    RUN("input-pen", 0, M, "--shot", T("input-pen.png"), "--view", "2", "--shot-hud", "--input-script", T("input-pen.txt"));
    WriteText(T("input-bad.txt"), "press NOKEY\n", false);
    RUN("input-bad", 1, M, "--shot", T("input-bad.png"), "--input-script", T("input-bad.txt"));

    // The render inspector: outline modes, labels, its panel, buffer views, the draw filter (also with a live
    // edit, a preview and a reload while it hides something)
    RUN("inspect-material", 0, M, "--shot", T("insp1.png"), "--view", "2", "--shot-hud", "--inspect", "material",
        "--output-mode", "normal");
    RUN("inspect-shader-panel", 0, M, "--shot", T("insp2.png"), "--view", "1", "--map", "tests/models", "--shot-hud",
        "--inspect", "shader", "--inspector-panel", "--inspect-hide", "leaves", "--output-mode", "ssao");
    RUN("inspect-draw-isolate", 0, M, "--shot", T("insp3.png"), "--view", "1", "--map", "maps/pine_forest", "--inspect",
        "draw", "--inspect-isolate", "needles");
    CopyTree("tests/models", T("insp-models"));
    RUN("inspect-filter-edit", 0, M, "--shot", T("insp4.png"), "--view", "1", "--map", T("insp-models"),
        "--edit-script", T("live.txt"), "--inspect", "material", "--inspect-hide", "bark", "--fog-cache", "1", "2");
    RUN("inspect-filter-reload", 0, M, "--shot", T("insp6.png"), "--view", "1", "--map", "tests/models",
        "--inspect-hide", "rock", "--reload-test", "maps/pine_forest");
    RUN("inspect-bad-mode", 1, M, "--shot", T("insp5.png"), "--inspect", "nothing");

    // The model picker: thumbnails (the scene's files and one loaded for the render), filtered, freed and
    // rendered again by a reload, a renderer restart, ENTER (a live edit) and ESC
    RUN("picker-hud", 0, M, "--shot", T("pick1.png"), "--view", "1", "--map", "maps/pine_forest", "--shot-hud",
        "--model-picker");
    RUN("picker-loaded", 0, M, "--shot", T("pick2.png"), "--view", "2", "--shot-hud", "--model-picker", "sedan");
    RUN("picker-reload", 0, M, "--shot", T("pick3.png"), "--view", "1", "--map", "tests/models", "--model-picker",
        "--reload-test", "tests/models");
    RUN("picker-restart", 0, M, "--shot", T("pick4.png"), "--view", "1", "--map", "tests/models", "--model-picker",
        "rock", "--settings-change", "shadow_size=2048");
    CopyTree("tests/models", T("pick-models"));
    RUN("picker-enter", 0, M, "--shot", T("pick5.png"), "--view", "1", "--map", T("pick-models"), "--model-picker",
        "oak", "--model-picker-key", "enter");
    RUN("picker-close", 0, M, "--shot", T("pick6.png"), "--view", "1", "--map", "tests/models", "--model-picker",
        "--model-picker-key", "close");
    RUN("picker-bad-key", 1, M, "--shot", T("pick7.png"), "--model-picker", "--model-picker-key", "maybe");
    RUN("shot-hud", 0, M, "--shot", T("hud.png"), "--view", "2", "--shot-hud", "--select", "192", "--select", "198",
        "--region", "100", "100", "300", "200", "--region", "800", "300", "200", "200", "--volume", "-11", "0", "-34",
        "-7", "20", "34", "snip", "--volume", "3", "4", "12", "-4", "0", "4", "--type", "make it\\ntaller", "--pick",
        "--pick-at", "10", "10", "--pick-at", "1590", "890", "--sketch", "arrow", "2", "200", "700", "600", "500", "--sketch",
        "circle", "3", "1200", "400", "1260", "400", "--work-plane", "3");

    // --submit with the stub terminal (no window; MONOLITH_WORKSPACE empty: no workspace switch) into our own
    // requests folder: coordinator mode on the default map (its classifier still running when the editor quits:
    // queued on the default tier), per-request mode on tests/models (@heavy: no classifier), a cancel with no
    // coordinator (MONOLITH_CLAUDE that doesn't exist), a classified one queued, a cancel while classifying and
    // a classifier that fails before a per-request launch. `env` sets the variables for monolith only, as the
    // script did.
    const char *reqEnv = nob_temp_sprintf("MONOLITH_REQUESTS_DIR=%s", REQ);
    const char *termEnv = nob_temp_sprintf("MONOLITH_TERMINAL=%s", STUB);
    RUN("submit-default", 0, "env", reqEnv, termEnv, nob_temp_sprintf("MONOLITH_STUB_LOG=%s", T("stub1.txt")),
        "MONOLITH_WORKSPACE=", "MONOLITH_STUB_CLASSIFIER=slow", M, "--shot", T("s1.png"), "--view", "2", "--select", "192", "--select", "193", "--region",
        "100", "100", "300", "200", "--region", "800", "300", "200", "200", "--volume", "-11", "0", "-34", "-7", "20",
        "34", "--volume", "-4", "0", "4", "3", "4", "12", "snip", "--sketch", "free", "1", "300", "200", "400", "180", "450", "260", "380",
        "330", "305", "210", "--sketch", "line", "4", "100", "800", "700", "820", "--submit", "leakcheck: make these taller");
    RUN("submit-models", 0, "env", reqEnv, termEnv, nob_temp_sprintf("MONOLITH_STUB_LOG=%s", T("stub2.txt")),
        "MONOLITH_WORKSPACE=", "MONOLITH_LAUNCH=per-request", M, "--shot", T("s2.png"), "--view", "1", "--map",
        "tests/models", "--select", "36", "--region", "0", "0", "1600", "900", "--volume", "-50", "-1", "-50", "50", "30",
        "50", "--submit", "@heavy leakcheck: restyle the trees", "--submit-wait", "1", "--close-submitted");
    // (shapes: two selected, a region over them, a 3D snip around them: kind `shape` in every list)
    RUN("submit-shapes", 0, "env", reqEnv, termEnv, nob_temp_sprintf("MONOLITH_STUB_LOG=%s", T("stub4.txt")),
        "MONOLITH_WORKSPACE=", M, "--shot", T("s7.png"), "--view", "2", "--eye", "-2", "1", "0", "--look", "180", "0", "--map",
        "tests/shapes", "--select", "147", "--select", "149", "--region", "200", "300", "1200", "300", "--volume", "-12", "0", "-8",
        "12", "3", "-4", "snip", "--sketch", "line", "1", "300", "450", "1300", "450", "--submit", "leakcheck: make these shapes red");
    RUN("submit-cancel", 0, "env", reqEnv, termEnv, "MONOLITH_CLAUDE=/nonexistent/claude", "MONOLITH_WORKSPACE=", M,
        "--shot", T("s3.png"), "--view", "2", "--submit", "leakcheck: cancel me", "--submit-wait", "1",
        "--close-submitted");
    RUN("submit-classified", 0, "env", reqEnv, termEnv, "MONOLITH_STUB_CLASSIFIER=heavy", "MONOLITH_WORKSPACE=", M,
        "--shot", T("s4.png"), "--view", "2", "--select", "192", "--submit", "leakcheck: classified", "--submit-wait", "1");
    RUN("submit-cancel-classifying", 0, "env", reqEnv, termEnv, "MONOLITH_STUB_CLASSIFIER=slow", "MONOLITH_WORKSPACE=",
        M, "--shot", T("s5.png"), "--view", "2", "--submit", "leakcheck: cancel while classifying", "--submit-wait",
        "0.5", "--close-submitted");
    RUN("submit-classifier-fail", 0, "env", reqEnv, termEnv, nob_temp_sprintf("MONOLITH_STUB_LOG=%s", T("stub3.txt")),
        "MONOLITH_STUB_CLASSIFIER=fail", "MONOLITH_LAUNCH=per-request", "MONOLITH_WORKSPACE=", M, "--shot", T("s6.png"),
        "--view", "2", "--submit", "leakcheck: classifier fails", "--submit-wait", "1");
    // The usage-limit fallback (docs/request-queue.md, "Usage limit and the fallback account"), in a requests
    // folder of its own (the limit marker): a classified submit whose classifier hits the limit on main and
    // answers on the fallback (the coordinator then starts on the fallback: env words, --settings, the account
    // file), --classify with two fallbacks (main and the first limited), every account limited, and a
    // malformed MONOLITH_CLAUDE_FALLBACK (ignored with a warning)
    const char *limitReq = nob_temp_sprintf("MONOLITH_REQUESTS_DIR=%s", T("requests-limit"));
    const char *fbOne = nob_temp_sprintf("MONOLITH_CLAUDE_FALLBACK=CLAUDE_CONFIG_DIR=%s", T("fallback-config"));
    const char *fbTwo = nob_temp_sprintf("MONOLITH_CLAUDE_FALLBACK=CLAUDE_CONFIG_DIR=%s; CLAUDE_CONFIG_DIR=%s program=claude",
                                         T("fallback-config"), T("fallback-two"));
    RUN("submit-limit-fallback", 0, "env", limitReq, termEnv, fbOne, "MONOLITH_STUB_LIMITED=main",
        "MONOLITH_STUB_CLASSIFIER=heavy", "MONOLITH_WORKSPACE=", M, "--shot", T("s7.png"), "--view", "2", "--submit",
        "leakcheck: classifier limit", "--submit-wait", "1");
    RUN("classify-limit-two", 0, "env", nob_temp_sprintf("MONOLITH_REQUESTS_DIR=%s", T("requests-limit-two")), fbTwo,
        "MONOLITH_STUB_LIMITED=main,fallback-config", M, "--classify", "leakcheck: limit on two accounts");
    RUN("classify-limit-all", 0, "env", nob_temp_sprintf("MONOLITH_REQUESTS_DIR=%s", T("requests-limit-all")), fbOne,
        "MONOLITH_STUB_LIMITED=main,fallback-config", M, "--classify", "leakcheck: limit everywhere");
    RUN("classify-fallback-malformed", 0, "env", nob_temp_sprintf("MONOLITH_REQUESTS_DIR=%s", T("requests-limit-bad")),
        "MONOLITH_CLAUDE_FALLBACK=lower=x", "MONOLITH_CLAUDE_ENV=CLAUDE_CONFIG_DIR=~/.claude", M, "--classify",
        "leakcheck: malformed fallback");
    RUN("export-default", 0, M, "--export", T("export-default"));
    RUN("export-models", 0, M, "--export", T("export-models"), "--map", "tests/models");

    // Compiled maps: a copy of tests/models compiled, loaded (dumps, a shot with a reload), a damaged file, then
    // its source changed (stale: a warning when loaded, the export refuses it)
    const char *CM = strdup(T("compiled-models"));
    MkdirP(CM);
    CopyTree("tests/models", CM);
    const char *cmMapb = strdup(nob_temp_sprintf("%s/models.mapb", CM));
    RUN("compile", 0, M, "--compile", cmMapb, "--map", CM);
    RUN("compile-broken", 1, M, "--compile", T("broken.mapb"), "--map", T("missing-package"));
    RUN("dump-scene-compiled", 0, M, "--dump-scene", T("scene-compiled.txt"), "--map", cmMapb);
    RUN("shot-compiled", 0, M, "--shot", T("compiled.png"), "--view", "1", "--map", cmMapb, "--reload-test", cmMapb);
    HeadBytes(cmMapb, nob_temp_sprintf("%s/damaged.mapb", CM), 4000);
    RUN("compiled-damaged", 1, M, "--dump-boxes", T("damaged.txt"), "--map", nob_temp_sprintf("%s/damaged.mapb", CM));
    WriteText(nob_temp_sprintf("%s/models.map", CM), "# changed\n", true);
    RUN("compiled-stale", 0, M, "--dump-entities", T("stale.txt"), "--map", cmMapb);
    RUN("export-stale", 1, M, "--export", T("export-stale"), "--map", cmMapb);
    RUN("export-stale-map", 1, M, "--export", T("export-stale-map"), "--export-only", "map", "--map", cmMapb);
    ExpectNothingWritten("export-stale-map", T("export-stale-map"));

    // A texture pack (docs/streaming.md): written by an export, read whole, streamed (with reloads into itself and into a
    // map without a pack, and a limit below what the view needs), switched on and off live, ignored, and cut off
    RUN("export-texture-pack", 0, M, "--export", T("export-pack"), "--texture-pack", "--map", "tests/shapes");
    const char *TP = strdup(T("export-pack/shapes")), *tpMapb = strdup(T("export-pack/shapes/shapes.mapb"));
    RUN("shot-pack", 0, M, "--shot", T("pack.png"), "--view", "1", "--map", tpMapb);
    RUN("shot-pack-ignored", 0, M, "--shot", T("pack-no.png"), "--view", "1", "--map", tpMapb, "--no-texture-pack");
    RUN("shot-texture-stream", 0, M, "--shot", T("tex.png"), "--view", "1", "--shot-views", "--map", tpMapb,
        "--settings-set", "texture_streaming=on", "--reload-test", tpMapb);
    RUN("shot-texture-stream-reload", 0, M, "--shot", T("tex-reload.png"), "--view", "1", "--map", tpMapb,
        "--settings-set", "texture_streaming=on", "--reload-test", "tests/models");
    RUN("shot-texture-stream-budget", 0, M, "--shot", T("tex-budget.png"), "--view", "1", "--map", tpMapb,
        "--settings-set", "texture_streaming=on", "--settings-set", "texture_budget=1");
    RUN("shot-texture-stream-on", 0, M, "--shot", T("tex-on.png"), "--view", "1", "--map", tpMapb, "--settings-change",
        "texture_streaming=on");
    RUN("shot-texture-stream-off", 0, M, "--shot", T("tex-off.png"), "--view", "1", "--map", tpMapb, "--settings-set",
        "texture_streaming=on", "--settings-change", "texture_streaming=off");
    HeadBytes(nob_temp_sprintf("%s/shapes.mapt", TP), T("cut.mapt"), 4000);
    CatInto(T("cut.mapt"), nob_temp_sprintf("%s/shapes.mapt", TP), false);
    RUN("shot-pack-damaged", 0, M, "--shot", T("pack-cut.png"), "--view", "1", "--map", tpMapb, "--settings-set",
        "texture_streaming=on");

    // The sun's compact shadow maps: from the start, and switched live
    RUN("shot-sun-compact", 0, M, "--shot", T("compact.png"), "--view", "1", "--shot-views", "--map", "tests/sun-far",
        "--settings-set", "shadow_compact=on");
    RUN("shot-sun-compact-switch", 0, M, "--shot", T("compact-off.png"), "--view", "1", "--map", "tests/sun-far",
        "--settings-set", "shadow_compact=on", "--settings-change", "shadow_compact=off");

    // Parts of an export (docs/export.md "Exporting only a part"): the runtime without a map, the map package, both,
    // two exports in one command, an overwrite (an older runtime, a map package with an extra file and a file of
    // the "game" next to them), an overwrite that fails after the first export's old files were moved aside (the
    // second folder read-only: they are put back), and the refusals (exit 1, nothing written)
    RUN("export-runtime", 0, M, "--export", T("export-runtime"), "--export-only", "runtime");
    RUN("export-map", 0, M, "--export", T("export-map"), "--export-only", "map", "--map", "tests/models");
    RUN("export-runtime-map", 0, M, "--export", T("export-runtime-map"), "--export-only", "runtime,map", "--map",
        "tests/models");
    RUN("export-two", 0, M, "--map", "tests/models", "--export", T("export-two/src"), "--export-only", "runtime",
        "--export", T("export-two/assets"), "--export-only", "map");
    const char *ow = strdup(T("export-overwrite"));
    MkdirP(nob_temp_sprintf("%s/models", ow));
    WriteText(nob_temp_sprintf("%s/monolith_scene.h", ow), "// an older runtime\n", false);
    WriteText(nob_temp_sprintf("%s/models/extra.txt", ow), "no longer used\n", false);
    WriteText(nob_temp_sprintf("%s/main.c", ow), "// the game's own file\n", false);
    RUN("export-overwrite", 0, M, "--export", ow, "--export-only", "runtime,map", "--export-overwrite", "--map",
        "tests/models");
    const char *owRo = strdup(T("export-overwrite-ro"));
    MkdirP(owRo);
    WriteText(nob_temp_sprintf("%s/monolith_scene.h", owRo), "// an older runtime\n", false);
    chmod(owRo, 0555);
    RUN("export-overwrite-restore", 1, M, "--map", "tests/models", "--export", ow, "--export-only", "runtime,map",
        "--export-overwrite", "--export", owRo, "--export-only", "runtime", "--export-overwrite");
    chmod(owRo, 0755);
    ExpectNothingWritten("export-overwrite-restore", nob_temp_sprintf("%s/monolith_scene.c", owRo));
    ExpectNothingWritten("export-overwrite-restore", nob_temp_sprintf("%s.partial", owRo));
    ExpectNothingWritten("export-overwrite-restore", nob_temp_sprintf("%s.partial", ow));
    MkdirP(T("export-nonempty"));
    WriteText(T("export-nonempty/main.c"), "// the game's own file\n", false);
    RUN("export-nonempty", 1, M, "--export", T("export-nonempty"), "--export-only", "runtime");
    ExpectNothingWritten("export-nonempty", T("export-nonempty/monolith_scene.c"));
    RUN("export-unknown-part", 1, M, "--export", T("export-unknown"), "--export-only", "runtime,maps");
    ExpectNothingWritten("export-unknown-part", T("export-unknown"));
    RUN("export-only-first", 1, M, "--export-only", "runtime", "--export", T("export-only-first"));
    ExpectNothingWritten("export-only-first", T("export-only-first"));
    RUN("export-overlap", 1, M, "--map", "tests/models", "--export", T("export-overlap"), "--export",
        T("export-overlap/assets"), "--export-only", "map");
    ExpectNothingWritten("export-overlap", T("export-overlap"));
    RUN("export-second-fails", 1, M, "--map", "tests/models", "--export", T("export-second-ok"), "--export-only",
        "runtime", "--export", T("export-nonempty"), "--export-only", "map");
    ExpectNothingWritten("export-second-fails", T("export-second-ok"));
    RUN("inspect-model", 0, M, "--inspect-model", "tests/models/models/tree_oak.glb");
    RUN("inspect-missing", 1, M, "--inspect-model", T("missing.glb"));
    // --new-map by name (a package in maps/, trashed at the end) and by path (in tmp/)
    const char *newMap = strdup(nob_temp_sprintf("_leakcheck_%s", stamp));
    RUN("new-map", 0, M, "--new-map", newMap);
    RUN("new-map-path", 0, M, "--new-map", T("newmap_path"));
    // --classify: the AI path with the stub (an answer, garbage, a timeout), off, and an override
    RUN("classify", 0, M, "--classify", "make the pillar taller", "--select", "192");
    RUN("classify-garbage", 0, "env", "MONOLITH_STUB_CLASSIFIER=garbage", M, "--classify", "leakcheck: garbage");
    RUN("classify-timeout", 0, "env", "MONOLITH_STUB_CLASSIFIER=slow", "MONOLITH_CLASSIFIER_TIMEOUT=1", M, "--classify",
        "leakcheck: too slow");
    RUN("classify-off", 0, "env", "MONOLITH_CLASSIFIER=off", M, "--classify", "leakcheck: off");
    RUN("classify-override", 0, M, "--classify", "@fast leakcheck: override");

    // The profiling tool: its report on a cut-down real profile and bench report (tests/profile/), a missing
    // file, and a run it must refuse (it would open a window) before perf starts
    ToolSay("running the profiling tool ...");
    RUN("profile-report", 0, PROFILE, "--report-only", "tests/profile/perf.txt");
    RUN("profile-report-all", 0, PROFILE, "--report-only", "tests/profile/perf.txt", "--all", "--top", "5");
    RUN("profile-report-gpu", 0, PROFILE, "--report-only", "tests/profile/perf.txt", "--bench", "tests/profile/bench.md",
        "--finish-site", "Run+0x5c02");
    RUN("profile-report-gpu-all", 0, PROFILE, "--report-only", "tests/profile/perf.txt", "--bench",
        "tests/profile/bench.md", "--all");
    RUN("profile-missing", 1, PROFILE, "--report-only", T("missing-perf.txt"));
    RUN("profile-refuse", 2, PROFILE, "--bin", M, "refused", "--", "--view", "2");

    // The paint unwrap (src/paintunwrap.c + xatlas): the synthetic meshes, bad input and the model files of the
    // packages (R3D's importer in a hidden window); the sidecar round trip in tmp/. The models: every
    // maps/*/models/*.glb, then every *.gltf (two globs, each sorted, as bash expanded them)
    ToolSay("running the paint unwrap test ...");
    {
        Nob_Cmd cmd = {0};
        nob_cmd_append(&cmd, nob_temp_sprintf("%s/paintunwrap_test", binDir), "--scratch", gTmp);
        static const char *patterns[] = {"maps/*/models/*.glb", "maps/*/models/*.gltf"};
        for (size_t p = 0; p < NOB_ARRAY_LEN(patterns); p++) {
            glob_t g;
            if (glob(patterns[p], 0, NULL, &g) == 0) {
                for (size_t i = 0; i < g.gl_pathc; i++) {
                    struct stat st;
                    // [[ -f "$m" ]]: regular files only
                    if (stat(g.gl_pathv[i], &st) == 0 && S_ISREG(st.st_mode)) {
                        nob_cmd_append(&cmd, nob_temp_strdup(g.gl_pathv[i]));
                    }
                }
                globfree(&g);
            }
        }
        RunIn("paintunwrap", 0, NULL, &cmd);
    }

    // run-sh.o: every mode on allowed, refused and unterminated lines (--check and --hook run nothing; -c runs
    // harmless commands). Its log and benchmark lock go to tmp/run-sh, not build/run-sh. Then its unit test
    // (ASan + UBSan, with its own sanitizer build of run-sh.c on every case).
    ToolSay("running run-sh.o and its test ...");
    setenv("RUN_SH_DIR", T("run-sh"), 1);
    // an allowed line with a here-document, a pipe, redirections, every kind of expansion, loops and a case,
    // and a benchmark with an environment assignment
    const char *rsAllowed = "cat <<EOF | grep -c x > build/x.txt\n"
                            "$(echo {a,b} ${HOME:-/} $((1 + 2)))\n"
                            "EOF\n"
                            "for f in a b; do case $f in a) echo \"$f\";; esac; done; __GL_SYNC_TO_VBLANK=0 "
                            "build/linux/monolith --bench --headless --note x";
    // run-sh.o's scratch folder for these runs: tmp/run-sh-scratch (MONOLITH_TMP, docs/code/run-sh.md "The
    // scratch folder"), so the cases don't depend on the developer's ~/tmp-work
    const char *oldScratch = getenv("MONOLITH_TMP");
    char *savedScratch = oldScratch ? strdup(oldScratch) : NULL;
    const char *rsDir = strdup(T("run-sh-scratch"));
    setenv("MONOLITH_TMP", rsDir, 1);
    // a find deletion whose root leaves the scratch folder after a cd
    const char *rsRefused = strdup(nob_temp_sprintf("cd %s && find ../home -exec rm {} +", rsDir));
    // deletes under the scratch folder only: allowed
    const char *rsScratch = strdup(nob_temp_sprintf("rm -rf %s/a/x.png '%s/b' && find %s/c -delete", rsDir, rsDir, rsDir));
    // deletes under /tmp: refused (the developer, 2026-12-16)
    const char *rsTmp = "rm -rf /tmp/a/x.png";
    // the hook's JSON (each line ends with the newline bash's <<< adds): a Bash call, a Monitor call, bad JSON
    WriteText(T("run-sh-hook.json"),
              nob_temp_sprintf("{\"cwd\":\"%s\",\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"echo 'a b'\","
                               "\"description\":\"d\",\"run_in_background\":true}}\n",
                               root),
              false);
    WriteText(T("run-sh-monitor.json"), "{\"tool_name\":\"Monitor\",\"tool_input\":{\"command\":\"rm -rf src\"}}\n", false);
    WriteText(T("run-sh-bad.json"), "{\"tool_name\":\n", false);
    RUN("run-sh-allowed", 0, RUNSH, "--check", rsAllowed);
    RUN("run-sh-refused", 126, RUNSH, "--check", rsRefused);
    RUN("run-sh-scratch", 0, RUNSH, "--check", rsScratch);
    RUN("run-sh-tmp", 126, RUNSH, "--check", rsTmp);
    RUN("run-sh-unterminated", 0, RUNSH, "--check", "echo \"$(ls");
    RUN("run-sh-c", 7, RUNSH, "-c", "exit 7");
    RUN("run-sh-c-refused", 126, RUNSH, "-c", "git reset --hard");
    RUN_STDIN("run-sh-hook", 0, T("run-sh-hook.json"), RUNSH, "--hook");
    RUN_STDIN("run-sh-hook-monitor", 0, T("run-sh-monitor.json"), RUNSH, "--hook");
    RUN_STDIN("run-sh-hook-bad", 2, T("run-sh-bad.json"), RUNSH, "--hook");
    unsetenv("RUN_SH_DIR");
    if (savedScratch) setenv("MONOLITH_TMP", savedScratch, 1);
    else unsetenv("MONOLITH_TMP");
    free(savedScratch);
    free((char *)rsRefused), free((char *)rsScratch), free((char *)rsDir);
    RUN("run-sh-test", 0, "./build.sh", "test", "run_sh");

    // The other programs of build/tools/ (their sanitizer copies in <build folder>/tools/), on harmless inputs
    // only: nothing here writes outside tmp/, opens a window, benchmarks, builds an old commit or starts a
    // coordinator.
    ToolSay("running the tools ...");
    {
        const char *td = strdup(T("tools"));
        MkdirP(td);
        const char *tool[NOB_ARRAY_LEN(SAN_TOOLS)];
        for (size_t i = 0; i < NOB_ARRAY_LEN(SAN_TOOLS); i++) {
            tool[i] = strdup(nob_temp_sprintf("%s/%s", toolDir, SAN_TOOLS[i]));
        }
        enum { STUBT, RQ, TODO, AITODO, STUBC, TESTC, BENCHAB, OLDM, STUBCL, WEBSHOT };

        // stub-terminal: its argv into a log and a "window" counted; then MONOLITH_STUB_RUN, which hands the
        // process over to the command after -e (a plain echo)
        RUN("tool-stub-terminal", 0, "env", nob_temp_sprintf("MONOLITH_STUB_LOG=%s/stub-log.txt", td),
            nob_temp_sprintf("MONOLITH_STUB_OPENED=%s/stub-opened.txt", td), tool[STUBT], "--title", "leakcheck",
            "-e", "claude", "a b");
        RUN("tool-stub-terminal-run", 0, "env", nob_temp_sprintf("MONOLITH_STUB_RUN=%s/stub-run.txt", td), tool[STUBT],
            "-e", "echo", "leakcheck");

        // request-queue on a scratch requests folder: the usage text, an empty folder, two hand-made bundles (one
        // queued, one done: only the queued one is open), `wait` that reports the queued one, a second `wait`
        // that has nothing new (exit 3 after its timeout), and a bad id
        const char *rqEmpty = nob_temp_sprintf("MONOLITH_REQUESTS_DIR=%s/requests-empty", td);
        const char *rqDir = strdup(nob_temp_sprintf("%s/requests", td));
        const char *rqEnv = nob_temp_sprintf("MONOLITH_REQUESTS_DIR=%s", rqDir);
        MkdirP(nob_temp_sprintf("%s/requests-empty", td));
        MkdirP(nob_temp_sprintf("%s/20261113-120000-queued", rqDir));
        MkdirP(nob_temp_sprintf("%s/20261113-120100-done", rqDir));
        WriteText(nob_temp_sprintf("%s/20261113-120000-queued/state", rqDir), "queued 2026-11-13T12:00:00 game\n", false);
        WriteText(nob_temp_sprintf("%s/20261113-120000-queued/request.json", rqDir),
                  "{\n  \"format\": 6,\n  \"package\": \"maps/nonexistent\",\n"
                  "  \"prompt\": \"leakcheck: make it \\\"taller\\\"\\nand wider\",\n"
                  "  \"model\": { \"tier\": \"heavy\", \"name\": \"opus\", \"reason\": \"a \\\"tier\\\": \\\"x\\\" in it\", "
                  "\"override\": false, \"source\": \"classifier\", \"classifier\": \"ai\", \"classifierModel\": "
                  "\"claude-fable-5-2\", \"seconds\": 2.50 }\n}\n",
                  false);
        WriteText(nob_temp_sprintf("%s/20261113-120100-done/state", rqDir), "done 2026-11-13T12:01:00 coordinator\n",
                  false);
        WriteText(nob_temp_sprintf("%s/20261113-120100-done/request.json", rqDir),
                  "{\n  \"format\": 6,\n  \"package\": \"maps/nonexistent\",\n  \"prompt\": \"finished\"\n}\n",
                  false);
        RUN("tool-request-queue-usage", 2, "env", rqEnv, tool[RQ]);
        RUN("tool-request-queue-list-empty", 0, "env", rqEmpty, tool[RQ], "list");
        RUN("tool-request-queue-list", 0, "env", rqEnv, tool[RQ], "list");
        RUN("tool-request-queue-wait", 0, "env", rqEnv, tool[RQ], "wait", "--timeout", "5");
        RUN("tool-request-queue-wait-timeout", 3, "env", rqEnv, tool[RQ], "wait", "--timeout", "1");
        RUN("tool-request-queue-bad-id", 2, "env", rqEnv, tool[RQ], "claim", "../x");
        // a code change that waits for the developer: no, then yes, then a new run and its end (the code state is
        // read from the scratch folder, not from the repo)
        const char *rqCode = strdup(nob_temp_sprintf("MONOLITH_CODE_REPO=%s", td));
        MkdirP(nob_temp_sprintf("%s/20261113-120200-code", rqDir));
        WriteText(nob_temp_sprintf("%s/20261113-120200-code/state", rqDir), "claimed 2026-11-13T12:02:00 coordinator\n", false);
        WriteText(nob_temp_sprintf("%s/20261113-120200-code/needs-code.md", rqDir), "The engine has to change\n", false);
        WriteText(nob_temp_sprintf("%s/20261113-120200-code/request.json", rqDir),
                  "{\n  \"format\": 6,\n  \"package\": \"maps/nonexistent-2\",\n  \"prompt\": \"code\"\n}\n", false);
        RUN("tool-request-queue-set-approval", 0, "env", rqEnv, tool[RQ], "set", "20261113-120200-code", "approval");
        RUN("tool-request-queue-deny", 0, "env", rqEnv, tool[RQ], "deny", "20261113-120200-code");
        RUN("tool-request-queue-approve-refused", 2, "env", rqEnv, tool[RQ], "approve", "20261113-120200-code");
        RUN("tool-request-queue-set-approval-2", 0, "env", rqEnv, tool[RQ], "set", "20261113-120200-code", "approval");
        RUN("tool-request-queue-approve", 0, "env", rqEnv, tool[RQ], "approve", "20261113-120200-code");
        RUN("tool-request-queue-list-approved", 0, "env", rqEnv, tool[RQ], "list");
        RUN("tool-request-queue-requeue", 0, "env", rqEnv, tool[RQ], "requeue", "20261113-120200-code");
        RUN("tool-request-queue-claim", 0, "env", rqEnv, rqCode, tool[RQ], "claim", "20261113-120200-code");
        RUN("tool-request-queue-finish", 0, "env", rqEnv, rqCode, tool[RQ], "finish", "20261113-120200-code", "failed");
        // requests in parallel (docs/request-queue.md section 4b), on a package of their own: two that change the same
        // place; one lands a part and its end, the other conflicts, is merged badly (the markers stay), then fails
        const char *landRoot = realpath(td, NULL);      // (the work copies need an absolute scratch folder)
        const char *landPkg = strdup(nob_temp_sprintf("%s/landing", landRoot)), *landDir = strdup(nob_temp_sprintf("%s/requests-landing", landRoot));
        const char *landEnv[] = {
            strdup(nob_temp_sprintf("MONOLITH_REQUESTS_DIR=%s", landDir)), strdup(nob_temp_sprintf("MONOLITH_TMP=%s", landRoot)),
            "MONOLITH_GPU_FREE=20000", "GIT_AUTHOR_NAME=leakcheck", "GIT_AUTHOR_EMAIL=leakcheck@localhost", "GIT_COMMITTER_NAME=leakcheck",
            "GIT_COMMITTER_EMAIL=leakcheck@localhost",
        };
#define LAND(name, want, ...) \
    RUN(name, want, "env", landEnv[0], landEnv[1], landEnv[2], landEnv[3], landEnv[4], landEnv[5], landEnv[6], rqCode, tool[RQ], __VA_ARGS__)
        RUN("landing-new-map", 0, "env", landEnv[3], landEnv[4], landEnv[5], landEnv[6], "build/linux/monolith", "--new-map", landPkg);
        for (int i = 1; i <= 2; i++) {
            const char *bundle = strdup(nob_temp_sprintf("%s/20261113-12040%d-land", landDir, i));
            MkdirP(bundle);
            WriteText(nob_temp_sprintf("%s/state", bundle), "queued 2026-11-13T12:04:00 game\n", false);
            WriteText(nob_temp_sprintf("%s/request.json", bundle),
                      nob_temp_sprintf("{\n  \"format\": 6,\n  \"package\": \"%s\",\n  \"prompt\": \"land\"\n}\n", landPkg), false);
        }
        const char *landMap[2], *land1 = "20261113-120401-land", *land2 = "20261113-120402-land";
        for (int i = 0; i < 2; i++) landMap[i] = strdup(nob_temp_sprintf("%s/request-work/%s/landing/landing.map", landRoot, i ? land2 : land1));
        LAND("landing-load", 0, "load");
        LAND("landing-claim-1", 0, "claim", land1);
        LAND("landing-claim-2", 0, "claim", land2);
        WriteText(landMap[0], "# part one\n", true);
        WriteText(landMap[1], "# the other\n", true);
        WriteText(nob_temp_sprintf("%s/%s/parts.md", landDir, land1), "part one\n", false);
        WriteText(nob_temp_sprintf("%s/%s/result.md", landDir, land2), "did the other\n", false);
        LAND("landing-part", 0, "land", land1);
        WriteText(landMap[0], "# part two\n", true);
        WriteText(nob_temp_sprintf("%s/%s/result.md", landDir, land1), "did both parts\n", false);
        LAND("landing-changed", 1, "changed", land1);
        LAND("landing-finish", 0, "finish", land1, "done");
        LAND("landing-conflict", 3, "finish", land2, "done");
        LAND("landing-list", 0, "list");
        LAND("landing-merge", 0, "merge", land2);
        LAND("landing-markers-left", 3, "finish", land2, "done");
        LAND("landing-start", 0, "start");
        LAND("landing-failed", 0, "finish", land2, "failed");
#undef LAND
        // the usage limit: the hook's JSON on stdin (a reset time in its text), a subagent's report, the manual
        // switch, and both without MONOLITH_ACCOUNT (no fallback: exit 1)
        const char *hookJson = strdup(nob_temp_sprintf("%s/hook.json", td));
        WriteText(hookJson,
                  "{\"hook_event_name\":\"StopFailure\",\"error\":\"rate_limit\",\"error_details\":\"429 Too Many "
                  "Requests\",\"last_assistant_message\":\"You\\u2019ve hit your weekly limit \\u00b7 resets Mon 12:00am\"}\n",
                  false);
        RUN_STDIN("tool-request-queue-limit-hook", 0, hookJson, "env", rqEnv, "MONOLITH_ACCOUNT=main", tool[RQ], "limit",
                  "--hook");
        RUN("tool-request-queue-limit", 0, "env", rqEnv, "MONOLITH_ACCOUNT=main", tool[RQ], "limit");
        RUN("tool-request-queue-switch", 0, "env", rqEnv, "MONOLITH_ACCOUNT=.claude-personal", tool[RQ], "switch");
        RUN("tool-request-queue-limit-none", 1, "env", rqEnv, "MONOLITH_ACCOUNT=", tool[RQ], "limit");
        RUN("tool-request-queue-switch-none", 1, "env", rqEnv, "MONOLITH_ACCOUNT=", tool[RQ], "switch");

        // A scratch repo root for the programs that act on the repo itself (todo / ai-todo write the lists in the
        // root; stub-coordinator and test-coordinator start the queue and the editor from it): a folder with
        // build.sh and nob.c (what ToolInit looks for; placeholders, never run), copies of the two lists, the
        // Simple-Todo program linked in, and links to the sanitizer copies, run by the links' paths so their
        // root is this folder. todo / ai-todo run only `list` and arguments they refuse before todo.o starts.
        const char *sr = strdup(nob_temp_sprintf("%s/root", td));
        MkdirP(nob_temp_sprintf("%s/bin", sr));
        MkdirP(nob_temp_sprintf("%s/.claude", sr));
        MkdirP(nob_temp_sprintf("%s/submodules/simple-todo", sr));
        WriteText(nob_temp_sprintf("%s/build.sh", sr), "# placeholder: the leak check's scratch repo root\n", false);
        WriteText(nob_temp_sprintf("%s/nob.c", sr), "// placeholder: the leak check's scratch repo root\n", false);
        if (!CatInto("TODOs", nob_temp_sprintf("%s/TODOs", sr), false)) {
            WriteText(nob_temp_sprintf("%s/TODOs", sr), "", false);
        }
        if (!CatInto(".claude/TODOs", nob_temp_sprintf("%s/.claude/TODOs", sr), false)) {
            WriteText(nob_temp_sprintf("%s/.claude/TODOs", sr), "", false);
        }
        if (symlink(nob_temp_sprintf("%s/submodules/simple-todo/todo.o", root),
                    nob_temp_sprintf("%s/submodules/simple-todo/todo.o", sr)) != 0) {
            ToolErr("could not link todo.o into %s: %s", sr, strerror(errno));
        }
        const char *link[NOB_ARRAY_LEN(SAN_TOOLS)] = {0};
        for (size_t i = 0; i < NOB_ARRAY_LEN(SAN_TOOLS); i++) {
            link[i] = strdup(nob_temp_sprintf("%s/bin/%s", sr, SAN_TOOLS[i]));
            if (symlink(tool[i], link[i]) != 0) ToolErr("could not link %s: %s", link[i], strerror(errno));
        }
        // (only where submodules/simple-todo is checked out: a git worktree usually has it empty, and then both
        // programs stop with "not checked out" before their checks, exit 1)
        if (access(nob_temp_sprintf("%s/submodules/simple-todo/todo.o", root), X_OK) == 0) {
            RUN("tool-todo-list", 0, link[TODO], "list");
            RUN("tool-todo-rm-bad", 1, link[TODO], "rm", "1", "x1");
            RUN("tool-ai-todo-list", 0, link[AITODO], "list");
            RUN("tool-ai-todo-add-long", 1, link[AITODO], "add",
                "bug: a title that is far longer than the sixty characters an entry may have",
                "leakcheck: refused before anything is written");
            RUN("tool-ai-todo-add-lines", 1, link[AITODO], "add", "bug: two\nlines", "leakcheck");
        }
        // (stub-coordinator stops at its first step: no build/tools/request-queue in the scratch root; test-
        // coordinator at its first check: no build/linux/monolith there)
        RUN("tool-stub-coordinator-no-queue", 1, link[STUBC]);
        RUN("tool-test-coordinator-no-game", 1, link[TESTC]);

        // bench-export-ab: the usage text, --summarize on three hand-made report pairs (two views and the
        // overall row in each "## Results" table), and on a folder with none
        const char *ab = strdup(nob_temp_sprintf("%s/export-ab", td));
        MkdirP(ab);
        MkdirP(nob_temp_sprintf("%s/export-ab-empty", td));
        for (int pair = 1; pair <= 3; pair++) {
            for (int side = 0; side < 2; side++) {
                double base = 4.0 + 0.1 * pair + 0.25 * side;
                WriteText(nob_temp_sprintf("%s/%c-%d.md", ab, side ? 'B' : 'A', pair),
                          nob_temp_sprintf("# Bench (leakcheck fixture)\n\n## Results\n\n"
                                           "| View | Avg ms | p99 ms |\n|---|---|---|\n"
                                           "| 1 hall | %.3f | 9.0 |\n| 2 yard | %.3f | 9.5 |\n"
                                           "| **All** | **%.3f** | 9.5 |\n\n## Notes\n\n| x | 1 |\n",
                                           base, base + 1.0, base + 0.5),
                          false);
            }
        }
        RUN("tool-bench-export-ab-usage", 2, tool[BENCHAB]);
        RUN("tool-bench-export-ab-summarize", 0, tool[BENCHAB], "--summarize", ab);
        RUN("tool-bench-export-ab-summarize-empty", 1, tool[BENCHAB], "--summarize",
            nob_temp_sprintf("%s/export-ab-empty", td));

        // old-monolith: no argument, an option instead of a commit, a commit that doesn't exist (git rev-parse
        // only: nothing is created), and its rm stand-in (a link named rm: it only logs what it was asked to
        // delete)
        RUN("tool-old-monolith-usage", 1, tool[OLDM]);
        RUN("tool-old-monolith-option", 1, tool[OLDM], "--help");
        RUN("tool-old-monolith-no-commit", 2, tool[OLDM], "leakcheck-no-such-commit");
        MkdirP(nob_temp_sprintf("%s/shim", td));
        const char *rmShim = strdup(nob_temp_sprintf("%s/shim/rm", td));
        if (symlink(tool[OLDM], rmShim) != 0) ToolErr("could not link %s: %s", rmShim, strerror(errno));
        RUN("tool-old-monolith-rm-shim", 0, rmShim, "-rf", nob_temp_sprintf("%s/nothing-here", td));

        // web-shot: no argument, a folder without a page, a "browser" that ends at once, and one that behaves
        // like the page in shot mode (curl: it reads the page, sends a log line, a frame and "done", or an
        // error). No real browser starts.
        const char *page = strdup(nob_temp_sprintf("%s/web-page", td));
        MkdirP(page);
        MkdirP(nob_temp_sprintf("%s/web-empty", td));
        WriteText(nob_temp_sprintf("%s/index.html", page), "<!doctype html><title>leakcheck</title>\n", false);
        const char *fake = strdup(nob_temp_sprintf("%s/fake-browser", td));
        WriteText(fake,
                  "#!/bin/sh\n"
                  "for url; do :; done\n"     // (the last argument is the page's address)
                  "base=${url%%/index.html*}\n"
                  "curl -s \"$url\" >/dev/null\n"
                  "curl -s \"$base/../../etc/passwd\" --path-as-is >/dev/null\n"
                  "curl -s -d 'a log line' \"$base/_shot/log\"\n"
                  "case $url in *fail=1*) curl -s -d 'an error' \"$base/_shot/error\";; esac\n"
                  "printf '\\211PNG\\r\\n\\032\\nleakcheck' | curl -s --data-binary @- \"$base/_shot/frame\"\n"
                  "curl -s -d '' \"$base/_shot/done\"\n"
                  "sleep 5\n",
                  false);
        chmod(fake, 0755);
        const char *png = strdup(nob_temp_sprintf("%s/web-shot.png", td));
        RUN("tool-web-shot-usage", 2, tool[WEBSHOT]);
        RUN("tool-web-shot-no-page", 1, tool[WEBSHOT], nob_temp_sprintf("%s/web-empty", td));
        RUN("tool-web-shot-browser-gone", 1, tool[WEBSHOT], page, "--browser", "/bin/true");
        if (ToolInPath("curl")) {
            RUN("tool-web-shot-frame", 0, tool[WEBSHOT], page, "--browser", fake, "--out", png, "--variation", "a b");
            RUN("tool-web-shot-page-error", 1, tool[WEBSHOT], page, "--browser", fake, "--query", "fail=1");
        }
    }

    // The model catalog tool (build/tools/library) on scratch databases in tmp/library/ with the fixture
    // tests/library/catalog.jsonl: ingest (new, unchanged, refused), embed with the stub embedder, search with
    // filters, show for each source, pin, check, dump, eval, usage errors; a llama embed without the GGUF
    // (exit 3); and, when the GGUF is on disk ($MONOLITH_EMBED_DIR or ~/.cache/monolith/embed), the real model
    // on a second database: embed and a search.
    ToolSay("running the library tool ...");
    {
        const char *lib = strdup(T("library"));
        MkdirP(lib);
        const char *fixture = strdup(nob_temp_sprintf("%s/tests/library/catalog.jsonl", root));
        const char *db = strdup(nob_temp_sprintf("%s/stub.db", lib));
        const char *bad = strdup(nob_temp_sprintf("%s/bad.jsonl", lib));
        const char *queries = strdup(nob_temp_sprintf("%s/queries.jsonl", lib));
        WriteText(bad, "{\"id\": \"polyhaven-x\", \"source\": \"polyhaven\", \"shape_desc\": \"A red box\", \"bogus\": 1}\nnot json\n",
                  false);
        WriteText(queries,
                  "{\"q\": \"tree\", \"shape\": \"tall conifer\", \"words\": \"pine\", \"filters\": {\"max_tris\": 50000}, "
                  "\"expect\": [\"kenney-nature-kit/tree_pineTallA\", \"polyhaven-pine_tree_01\"]}\n"
                  "{\"q\": \"crate\", \"words\": \"crate\", \"expect\": [\"polyfork-crate-small\"]}\n",
                  false);
        RUN("library-usage", 2, LIBRARY, "--db", db);
        RUN("library-ingest", 0, LIBRARY, "--db", db, "--now", "2026-11-20", "ingest", fixture);
        RUN("library-ingest-same", 0, LIBRARY, "--db", db, "--now", "2026-11-21", "ingest", fixture);
        RUN("library-ingest-refused", 1, LIBRARY, "--db", db, "ingest", bad);
        RUN("library-check-no-vectors", 1, LIBRARY, "--db", db, "--embedder", "stub", "check");
        RUN("library-embed-no-gguf", 3, "env", nob_temp_sprintf("MONOLITH_EMBED_DIR=%s", lib), LIBRARY, "--db", db, "embed");
        RUN("library-embed-stub", 0, LIBRARY, "--db", db, "--embedder", "stub", "embed");
        RUN("library-search", 0, LIBRARY, "--db", db, "--embedder", "stub", "search", "--shape", "tall conifer", "--style",
            "flat facets", "--use", "forest edges", "--words", "pine tree", "--max-tris", "1000", "--max-size", "5",
            "--style-tag", "lowpoly", "--style-tag", "photoscan", "--source", "kenney", "--source", "polyhaven",
            "--weights", "1,0.5,1,2", "--limit", "5");
        RUN("library-search-cc0", 0, LIBRARY, "--db", db, "--embedder", "stub", "search", "--words", "crate box", "--cc0-only");
        RUN("library-search-usage", 2, LIBRARY, "--db", db, "search", "--max-tris", "10");
        RUN("library-search-other-embedder", 1, LIBRARY, "--db", db, "search", "--shape", "tree");
        RUN("library-show-polyhaven", 0, LIBRARY, "--db", db, "show", "polyhaven-pine_tree_01");
        RUN("library-show-kenney", 0, LIBRARY, "--db", db, "show", "kenney-nature-kit/rock_largeA");
        RUN("library-show-polyfork", 0, LIBRARY, "--db", db, "show", "polyfork-fox-base");
        RUN("library-show-unknown", 1, LIBRARY, "--db", db, "show", "polyfork-nothing");
        RUN("library-pin", 0, LIBRARY, "--db", db, "pin", "polyfork-fox-base",
            "abababababababababababababababababababababababababababababababab");
        RUN("library-pin-again", 1, LIBRARY, "--db", db, "pin", "polyfork-fox-base",
            "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd");
        RUN("library-check", 0, LIBRARY, "--db", db, "--embedder", "stub", "check");
        RUN("library-dump", 0, LIBRARY, "--db", db, "dump");
        RUN("library-eval", 0, LIBRARY, "--db", db, "--embedder", "stub", "eval", queries);
        // the real model, when it is there (it is outside the repo: library/EMBEDDING.md)
        const char *embedDir = getenv("MONOLITH_EMBED_DIR") && *getenv("MONOLITH_EMBED_DIR")
                                   ? getenv("MONOLITH_EMBED_DIR")
                                   : nob_temp_sprintf("%s/.cache/monolith/embed", ToolEnv("HOME", "/nonexistent"));
        if (access(nob_temp_sprintf("%s/Qwen3-Embedding-0.6B-Q8_0.gguf", embedDir), R_OK) == 0) {
            const char *real = strdup(nob_temp_sprintf("%s/llama.db", lib));
            RUN("library-llama-ingest", 0, LIBRARY, "--db", real, "--now", "2026-11-20", "ingest", fixture);
            RUN("library-llama-embed", 0, LIBRARY, "--db", real, "embed");
            RUN("library-llama-search", 0, LIBRARY, "--db", real, "--timing", "search", "--shape", "tall conifer tree",
                "--use", "forest edges");
            RUN("library-llama-check", 0, LIBRARY, "--db", real, "check");
        } else {
            ToolSay("library: no GGUF in %s: the real-model runs are skipped (library/EMBEDDING.md)", embedDir);
        }
    }

    // The examples (LSan mode only: they have no ASan build), each with --shot; 05 finds an entity by id
    if (lsan) {
        ToolSay("running the examples ...");
        RUN("ex-01-minimal", 0, nob_temp_sprintf("%s/01_minimal/minimal", exDir), "--shot", T("e1.png"));
        RUN("ex-01-minimal-v2", 0, nob_temp_sprintf("%s/01_minimal/minimal", exDir), "--shot", T("e1b.png"), "--view",
            "2");
        RUN("ex-01-minimal-quality", 0, nob_temp_sprintf("%s/01_minimal/minimal", exDir), "--shot", T("e1q.png"),
            "--view", "2", "--quality", "medium");
        RUN("ex-02-before", 0, nob_temp_sprintf("%s/02_existing_project/before", exDir), "--shot", T("e2a.png"));
        RUN("ex-02-after", 0, nob_temp_sprintf("%s/02_existing_project/after", exDir), "--shot", T("e2b.png"));
        RUN("ex-03-live-editing", 0, nob_temp_sprintf("%s/03_live_editing/live_editing", exDir), "--shot", T("e3.png"));
        RUN("ex-05-entities", 0, nob_temp_sprintf("%s/05_entities/entities", exDir), "--shot", T("e5.png"), "--find",
            "a7d95ba7:0");
        // 06: the doors swung about their hinges (a movable line's unit, a group's unit made on its first pose)
        // with the self-check: poses, rays, collisions, the refused group, the static caches untouched
        RUN("ex-06-doors", 0, nob_temp_sprintf("%s/06_doors/doors", exDir), "--shot", T("e6.png"), "--angle", "45",
            "--check");
        // 07: map variations: the self-check (every map variation, a group's and an entity's rebuild), then
        // timed map switches while it draws
        RUN("ex-07-variations", 0, nob_temp_sprintf("%s/07_variations/variations", exDir), "--shot", T("e7.png"),
            "--check", "--cycle", "0.1", "--camp", "thaw");
        // 08: runtime paint: marks painted along a path for 20 frames (the paint calls, the commits, the shadows)
        RUN("ex-08-runtime-paint", 0, nob_temp_sprintf("%s/08_runtime_paint/runtime_paint", exDir), "--shot", T("e8.png"),
            "--auto", "--view", "2");
        // 09: a map's own code: the self-check (steps at many frame rates, pause, own steps), its effect and text
        RUN("ex-09-map-code", 0, nob_temp_sprintf("%s/09_map_code/map_code", exDir), "--shot", T("e9.png"), "--time",
            "1.4", "--check");
    }

    // Map code in the editor (mapcode.c), on a copy with a list of accepted code of its own: not accepted; built,
    // loaded and unloaded; its behaviour on and off again (the code starts again); a reload of another map and
    // back to it by a renderer restart; code that doesn't compile
    {
        MkdirP(T("code"));
        MkdirP(T("code-broken"));
        CopyTree("examples/09_map_code/gate", T("code/gate"));
        CopyTree("examples/09_map_code/gate", T("code-broken/gate"));
        WriteText(T("code-broken/gate/runtime/map.c"), "int broken = nothing;\n", true);
        WriteText(T("code-keys.txt"), "press F7\nwait 30\npress F7\nwait 10\n", false);
        SavedEnv list = {0};
        SetFor(&list, "MONOLITH_ACCEPTED_MAP_CODE", T("accepted-map-code"));
        WriteText(T("accepted-map-code"), "", false);
        RUN("map-code-not-accepted", 0, M, "--shot", T("c0.png"), "--map", T("code/gate"), "--shot-hud");
        Nob_Cmd accept = {0};
        nob_cmd_append(&accept, "python3", "-I", "tests/map-code/accept.py", T("accepted-map-code"), T("code/gate"), T("code-broken/gate"));
        if (ToolRun(&accept, (ToolIo){0}) != 0) { ToolSay("tests/map-code/accept.py failed"); gFailed = true; }
        nob_cmd_free(accept);
        RUN("map-code", 0, M, "--shot", T("c1.png"), "--map", T("code/gate"), "--effect-time", "1.4");
        RUN("map-code-behaviour", 0, M, "--shot", T("c2.png"), "--map", T("code/gate"), "--map-behaviour", "90");
        RUN("map-code-keys", 0, M, "--shot", T("c3.png"), "--map", T("code/gate"), "--input-script", T("code-keys.txt"));
        // (unsaved edits are applied again on top of the map that F7 loads)
        WriteText(T("code-edits.txt"), "select line 45\nmove 0 1 0\n", false);
        RUN("map-code-keys-edited", 0, M, "--shot", T("c7.png"), "--map", T("code/gate"), "--edit-script",
            T("code-edits.txt"), "--input-script", T("code-keys.txt"));
        RUN("map-code-restart", 0, M, "--shot", T("c4.png"), "--map", T("code/gate"), "--settings-change", "shadow_size=4096");
        RUN("map-code-reload", 0, M, "--shot", T("c5.png"), "--map", T("code/gate"), "--reload-test", "tests/models");
        RUN("map-code-broken", 0, M, "--shot", T("c6.png"), "--map", T("code-broken/gate"), "--shot-hud");
        Restore(&list);
    }

    // ---------------------------------------------------------------------------------------------------------
    // Section 4: clean up what the runs created (to the trash, never rm): the package made in maps/, and
    // tmp/ with everything else
    Trash(nob_temp_sprintf("%s/maps/%s", root, newMap));
    Trash(gTmp);

    // ---------------------------------------------------------------------------------------------------------
    // Section 5: the report. lsan_report.py prints one line per run (from runs.txt) and the stack of every leak
    // of ours, and exits 1 when there is one.
    {
        size_t runs = 0;
        Nob_String_Builder sb = {0};
        if (nob_read_entire_file(nob_temp_sprintf("%s/runs.txt", gLog), &sb)) {
            for (size_t i = 0; i < sb.count; i++) runs += sb.items[i] == '\n';
        }
        nob_sb_free(sb);
        ToolSay("results (%zu runs; logs in %s/)", runs, gLog + strlen(root) + 1);
    }
    Nob_Cmd report = {0};
    nob_cmd_append(&report, "python3", nob_temp_sprintf("%s/tools/lsan_report.py", root),
                   nob_temp_sprintf("%s/tools/lsan.supp", root), gLog);
    int leaks = ToolRun(&report, (ToolIo){0});
    nob_cmd_free(report);
    if (leaks == 0 && !gFailed) {
        ToolSay("OK: zero leaks of ours");
        return 0;
    }
    if (leaks != 0) ToolSay("FAILED: leaks of ours (stacks above)");
    if (gFailed) ToolSay("FAILED: a run exited unexpectedly or hit a sanitizer error (see above)");
    return 1;
}
