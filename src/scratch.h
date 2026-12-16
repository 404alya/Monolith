// The project's scratch folder: where every tool, test and session of monolith puts temporary files
// (worktrees, baseline shots, profile data, leak-check runs, test folders, the classifier's files).
// $MONOLITH_TMP when it is set and not empty, else $HOME/tmp-work; a leading "~/" means $HOME. It is
// created (with its missing parents, mode 0700) when it doesn't exist and made absolute with realpath.
// When it can't be made the answer is an error, never a fallback to /tmp: /tmp is a tmpfs on the
// developer's machine (it uses RAM and is emptied on reboot). The design note: docs/code/run-sh.md,
// "The scratch folder". tools/fetch_asset.py has the Python twin (ScratchDir); keep the two in step.
//
// Header-only (`static inline`, libc + POSIX only), Linux only: included by tools/tool.h (so every
// program in tools/ has it, run-sh among them) and by src/launcher.c (left out of the Windows build).

#ifndef MONOLITH_SCRATCH_H
#define MONOLITH_SCRATCH_H

// realpath, mkdtemp: the builds that include this header define it already (tools/tool.h, the editor's
// flags); this covers the header on its own
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

// The folder MonoScratchDir would use, as configured (not created, not resolved): a heap string the caller
// frees, NULL when neither MONOLITH_TMP nor HOME is set (errno ENOENT) or out of memory. For messages.
static inline char *MonoScratchWanted(void)
{
    const char *env = getenv("MONOLITH_TMP");
    const char *home = getenv("HOME");
    const char *base = NULL, *rest = NULL;
    if (env && env[0]) {
        if (env[0] == '~' && (env[1] == '/' || env[1] == '\0')) {
            if (!home || !home[0]) { errno = ENOENT; return NULL; }
            base = home;
            rest = env + 1;     // "" or "/…"
        } else {
            base = env;
            rest = "";
        }
    } else {
        if (!home || !home[0]) { errno = ENOENT; return NULL; }
        base = home;
        rest = "/tmp-work";
    }
    size_t n = strlen(base) + strlen(rest) + 1;
    char *path = malloc(n);
    if (!path) return NULL;
    snprintf(path, n, "%s%s", base, rest);
    return path;
}

// mkdir -p with mode 0700 for every folder it makes. False (errno set) when a part can't be made or is
// not a folder.
static inline bool MonoScratchMkdirs(char *path)
{
    size_t len = strlen(path);
    for (size_t i = 1; i <= len; i++) {
        if (path[i] != '/' && path[i] != '\0') continue;
        char saved = path[i];
        path[i] = '\0';
        struct stat st;
        bool ok = true;
        if (stat(path, &st) != 0) {
            if (mkdir(path, 0700) != 0 && errno != EEXIST) ok = false;
        } else if (!S_ISDIR(st.st_mode)) {
            errno = ENOTDIR;
            ok = false;
        }
        path[i] = saved;
        if (!ok) return false;
    }
    return true;
}

// The scratch folder, absolute and existing: a heap string (no trailing slash) the caller frees. NULL with
// errno set when it is not configured (ENOENT), can't be made, or is not a folder (ENOTDIR).
static inline char *MonoScratchDir(void)
{
    char *want = MonoScratchWanted();
    if (!want) return NULL;
    if (!MonoScratchMkdirs(want)) {
        int e = errno;
        free(want);
        errno = e;
        return NULL;
    }
    char *real = realpath(want, NULL);
    int e = errno;
    free(want);
    if (!real) { errno = e; return NULL; }
    struct stat st;
    if (stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) {
        free(real);
        errno = ENOTDIR;
        return NULL;
    }
    return real;
}

// A new private subfolder of the scratch folder, "<scratch>/<tool>-XXXXXX" made with mkdtemp (the rule for
// every tool's scratch): a heap string the caller frees (and removes when done), NULL with errno set.
static inline char *MonoScratchTemp(const char *tool)
{
    char *dir = MonoScratchDir();
    if (!dir) return NULL;
    size_t n = strlen(dir) + strlen(tool) + sizeof("/-XXXXXX");
    char *path = malloc(n);
    if (!path) { free(dir); return NULL; }
    snprintf(path, n, "%s/%s-XXXXXX", dir, tool);
    free(dir);
    if (!mkdtemp(path)) {
        int e = errno;
        free(path);
        errno = e;
        return NULL;
    }
    return path;
}

#endif
