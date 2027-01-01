// phone-shot: renders one viewpoint of a map's Android app (<export>/build/android/<map>.apk, or the web page as an
// app, build/android-web/<map>.apk), or with --all every
// viewpoint of every variation, on a phone connected by USB, and fetches the app's own pictures as PNGs, with the
// app's log. The only way an app is started on a phone in this repo: only packages named monolith.map.*, never while
// the phone is locked, no setting changed, no key or touch sent, no picture of the screen. It closes the app at the
// end, however the run ends.
// Reference: docs/code/phone-shot.md

#include "tool.h"

#include <ctype.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>

#define PACKAGE_PREFIX "monolith.map."      // the apps ./build.sh --android and --android-web name themselves
#define AFTER_ERROR 10                      // seconds of silence after an error that end the run

typedef struct {
    const char *apk;                        // NULL: --package names an app that is installed already
    const char *out;                        // the PNG, with `all` the folder for them (NULL: only the log and the checks)
    const char *log;
    const char *package, *serial, *adb;
    const char *view, *variation, *quality, *effectTime;
    const char *args;                       // more start arguments, separated by '|'
    int width, height, timeout, frames, time;
    bool all, keep;
} Options;

typedef struct {
    FILE *log;
    const char **items;                     // the pictures' file names, in the order they were made
    size_t count, capacity;
    int errors;
    bool done, crashed;
    bool away;                              // the app sent itself to the background, to be brought back
    time_t heard;
} Shots;

static volatile sig_atomic_t gStop;
static void OnSignal(int sig) { (void)sig; gStop = 1; }

// #region adb

// adb [-s <serial>] <args ...>
static void Adb(Nob_Cmd *cmd, const Options *o)
{
    nob_cmd_append(cmd, o->adb);
    if (o->serial) nob_cmd_append(cmd, "-s", o->serial);
}

// The output of `adb shell <command>` (a temp string without trailing blanks); "" when it fails
static const char *Shell(const Options *o, const char *command)
{
    Nob_Cmd cmd = {0};
    Nob_String_Builder out = {0};
    Adb(&cmd, o);
    nob_cmd_append(&cmd, "shell", command);
    int status = ToolCapture(&cmd, &out, (ToolIo){ .errToOut = true });
    while (out.count > 0 && isspace((unsigned char)out.items[out.count - 1])) out.count--;
    const char *text = status == 0 ? nob_temp_sprintf("%.*s", (int)out.count, out.items ? out.items : "") : "";
    nob_sb_free(out);
    nob_cmd_free(cmd);
    return text;
}

// The phone: the one named, else the only one connected
static const char *FindPhone(const Options *o)
{
    Nob_Cmd cmd = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&cmd, o->adb, "devices");
    if (ToolCapture(&cmd, &out, (ToolIo){0}) != 0) ToolDie(1, "%s devices failed", o->adb);
    nob_sb_append_null(&out);
    const char *found = NULL;
    int count = 0;
    char *line = strchr(out.items, '\n');           // (after "List of devices attached")
    while (line && *++line) {
        size_t n = strcspn(line, "\t\n");
        const char *state = line[n] == '\t' ? line + n + 1 : "";
        const char *serial = nob_temp_sprintf("%.*s", (int)n, line);
        if (n > 0 && *state && (!o->serial || strcmp(serial, o->serial) == 0)) {
            if (strncmp(state, "device", 6) != 0)
                ToolDie(1, "the phone %s is %.*s: allow USB debugging for this computer on its screen", serial, (int)strcspn(state, "\n"), state);
            found = serial;
            count++;
        }
        line = strchr(line, '\n');
    }
    if (!found) ToolDie(1, "%s", o->serial ? nob_temp_sprintf("the phone %s is not connected", o->serial) : "no phone connected (USB debugging on, the cable in?)");
    if (count > 1) ToolDie(1, "%d devices are connected: name one with --serial", count);
    nob_sb_free(out);
    nob_cmd_free(cmd);
    return found;
}

// The package name inside an APK, from the SDK's aapt2
static const char *ApkPackage(const char *apk)
{
    const char *sdk = ToolEnv("ANDROID_HOME", ""), *tool = "aapt2";
    if (*sdk) {
        Nob_File_Paths names = {0};
        const char *folder = nob_temp_sprintf("%s/build-tools", sdk);
        double best = 0.0;
        if (nob_file_exists(folder) == 1 && nob_read_entire_dir(folder, &names))
            for (size_t i = 0; i < names.count; i++) {
                const char *at = nob_temp_sprintf("%s/%s/aapt2", folder, names.items[i]);
                if (atof(names.items[i]) > best && access(at, X_OK) == 0) { best = atof(names.items[i]); tool = at; }
            }
        nob_da_free(names);
    }
    Nob_Cmd cmd = {0};
    Nob_String_Builder out = {0};
    nob_cmd_append(&cmd, tool, "dump", "packagename", apk);
    if (ToolCapture(&cmd, &out, (ToolIo){0}) != 0) ToolDie(1, "%s can't read %s (is $ANDROID_HOME the Android SDK's folder?)", tool, apk);
    nob_sb_append_null(&out);
    const char *name = nob_temp_sprintf("%.*s", (int)strcspn(out.items, "\r\n"), out.items);
    nob_sb_free(out);
    nob_cmd_free(cmd);
    return name;
}

static bool IsOurs(const char *package)
{
    if (strncmp(package, PACKAGE_PREFIX, strlen(PACKAGE_PREFIX)) != 0 || !package[strlen(PACKAGE_PREFIX)]) return false;
    for (const char *c = package; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_' && *c != '.') return false;
    return true;
}

// Why the phone can't show an app now (its screen is off, it is locked), or NULL. It is never woken or unlocked from here
static const char *ClosedPhone(const Options *o)
{
    const char *power = Shell(o, "dumpsys power | grep mWakefulness="), *window = Shell(o, "dumpsys window | grep isKeyguardShowing");
    if (!strstr(power, "Awake")) return "the phone's screen is off: switch it on and unlock it";
    if (strstr(window, "isKeyguardShowing=true")) return "the phone is locked: unlock it";
    if (!strstr(window, "isKeyguardShowing=false")) return "this phone doesn't say whether it is locked (dumpsys window)";
    return NULL;
}

static void NeedOpenPhone(const Options *o)
{
    const char *why = ClosedPhone(o);
    if (why) ToolDie(3, "%s", why);
}

static void Close(const Options *o) { Shell(o, nob_temp_sprintf("am force-stop %s", o->package)); }

// #endregion

// #region The log

// One line of the app's log ("I/viewer  ( 1234): text", logcat's brief format), without the date
static void LogLine(Shots *run, const char *line)
{
    const char *text = strstr(line, "): ");
    text = text ? text + 3 : line;
    char level = line[0];
    // The system's crash report comes from another process, with the same letters and its own tag
    bool crash = strstr(line, "Fatal signal") || strstr(line, "FATAL EXCEPTION");
    bool ours = strncmp(line + 1, "/viewer", 7) == 0 || strncmp(line + 1, "/raylib", 7) == 0;
    // The runtime counts GL errors at its check points and also says so when there were none
    const char *gl = ours ? strstr(text, "GL errors ") : NULL;
    size_t n = strlen(text);
    bool glError = gl && !(n > 6 && strcmp(text + n - 6, ": none") == 0);
    bool error = crash || glError || (ours && !gl && (level == 'E' || level == 'F'));
    if (!ours && !error) {      // the driver and the system: only into the --log file
        if (run->log) fprintf(run->log, "%s\n", line);
        return;
    }
    printf("%s%s\n", error ? "ERROR: " : "", text);
    if (run->log) fprintf(run->log, "%s\n", line);
    run->crashed |= crash;
    run->errors += error;
    if (ours && strncmp(text, "viewer: shot: ", 14) == 0) {
        // (it becomes part of a command and of a path: letters, digits, '-' and '.' only)
        const char *name = text + 14;
        size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789-.");
        if (n > 0 && !name[n] && name[0] != '.') nob_da_append(run, strdup(name));
    }
    if (ours && strncmp(text, "viewer: shots done", 18) == 0) run->done = true;
    if (ours && strncmp(text, "viewer: in the background", 25) == 0) run->away = true;
}

// #endregion

static void Usage(void)
{
    fprintf(stderr,
            "usage: phone-shot <export>/build/android/<map>.apk [--out <png>] [--view <n>] [--variation <n|name>]\n"
            "       phone-shot <export>/build/android/<map>.apk --all [--out <folder>]\n"
            "                  [--quality [desktop-]<preset>] [--size <w> <h>] [--frames <n>] [--time <n>]\n"
            "                  [--effect-time <seconds>] [--args <a|b|c>] [--log <file>] [--timeout <seconds>]\n"
            "                  [--serial <phone>] [--adb <program>] [--uninstall]\n"
            "       phone-shot --package monolith.map.<name> ...    (an app that is installed already)\n");
    exit(2);
}

// Start arguments go through the phone's shell inside single quotes
static void AddArgument(Nob_String_Builder *args, const char *a)
{
    if (strchr(a, '\'')) ToolDie(2, "a start argument can't have a ' in it: %s", a);
    if (args->count > 0) nob_da_append(args, '|');
    nob_sb_append_cstr(args, a);
}

// Fetches the pictures. The folder is the app's own, on the phone's shared storage: adb may read it there
static int Fetch(const Options *o, const Shots *run)
{
    int fetched = 0;
    for (size_t i = 0; i < run->count && o->out; i++) {
        const char *to = o->all ? nob_temp_sprintf("%s/%s", o->out, run->items[i]) : o->out;
        Nob_Cmd cmd = {0};
        Nob_String_Builder said = {0};
        Adb(&cmd, o);
        nob_cmd_append(&cmd, "pull", nob_temp_sprintf("/sdcard/Android/data/%s/files/shot/%s", o->package, run->items[i]), to);
        if (ToolCapture(&cmd, &said, (ToolIo){ .errToOut = true }) == 0) {
            ToolSay("wrote %s", to);
            fetched++;
        } else ToolErr("could not fetch %s: %.*s", run->items[i], (int)said.count, said.items);
        nob_sb_free(said);
        nob_cmd_free(cmd);
    }
    return o->out ? fetched : (int)run->count;
}

int main(int argc, char **argv)
{
    ToolInit(argv, "phone-shot", "phone-shot");

    Options o = { .width = 1600, .height = 900, .timeout = 180, .frames = 30, .keep = true, .quality = "map" };   // (the app itself starts with a lighter preset)
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool more = i + 1 < argc;
        if (strcmp(a, "--size") == 0 && i + 2 < argc) { o.width = atoi(argv[++i]); o.height = atoi(argv[++i]); }
        else if (strcmp(a, "--out") == 0 && more) o.out = argv[++i];
        else if (strcmp(a, "--log") == 0 && more) o.log = argv[++i];
        else if (strcmp(a, "--view") == 0 && more) o.view = argv[++i];
        else if (strcmp(a, "--variation") == 0 && more) o.variation = argv[++i];
        else if (strcmp(a, "--quality") == 0 && more) o.quality = argv[++i];
        else if (strcmp(a, "--all") == 0) o.all = true;
        else if (strcmp(a, "--frames") == 0 && more) o.frames = atoi(argv[++i]);
        else if (strcmp(a, "--time") == 0 && more) o.time = atoi(argv[++i]);
        else if (strcmp(a, "--effect-time") == 0 && more) o.effectTime = argv[++i];
        else if (strcmp(a, "--args") == 0 && more) o.args = argv[++i];
        else if (strcmp(a, "--timeout") == 0 && more) o.timeout = atoi(argv[++i]);
        else if (strcmp(a, "--package") == 0 && more) o.package = argv[++i];
        else if (strcmp(a, "--serial") == 0 && more) o.serial = argv[++i];
        else if (strcmp(a, "--adb") == 0 && more) o.adb = argv[++i];
        else if (strcmp(a, "--uninstall") == 0) o.keep = false;
        else if (a[0] == '-' || o.apk) Usage();
        else o.apk = a;
    }
    if (!o.apk == !o.package || o.width < 64 || o.height < 64 || o.width > 8192 || o.height > 8192 || o.timeout < 1 || o.frames < 1 || o.time < 0) Usage();
    if (o.all && (o.view || o.variation)) Usage();
    if (o.all) o.view = o.variation = "all";
    o.all = (o.view && strcmp(o.view, "all") == 0) || (o.variation && strcmp(o.variation, "all") == 0);
    if (o.apk && nob_file_exists(o.apk) != 1) ToolDie(1, "no file %s: build the export with ./build.sh --android or --android-web first", o.apk);
    if (!o.adb) o.adb = ToolEnv("ADB", NULL);
    if (!o.adb) o.adb = *ToolEnv("ANDROID_HOME", "") && !ToolInPath("adb") ? nob_temp_sprintf("%s/platform-tools/adb", getenv("ANDROID_HOME")) : "adb";
    if (strchr(o.adb, '/') ? access(o.adb, X_OK) != 0 : !ToolInPath(o.adb))
        ToolDie(1, "no adb: name it with --adb or $ADB (it is in the Android SDK's platform-tools)");

    if (o.apk) o.package = ApkPackage(o.apk);
    if (!IsOurs(o.package)) ToolDie(1, "%s is not one of ours (" PACKAGE_PREFIX "*): not touched", o.package);
    o.serial = FindPhone(&o);
    NeedOpenPhone(&o);

    Shots run = {0};
    if (o.all && o.out && !ToolMkdirP(o.out)) return 1;
    if (o.log && !(run.log = fopen(o.log, "w"))) ToolDie(1, "cannot write %s", o.log);

    Nob_Cmd cmd = {0};
    if (o.apk) {
        Nob_String_Builder said = {0};
        Adb(&cmd, &o);
        nob_cmd_append(&cmd, "install", "-r", o.apk);
        // (the phone may ask its owner first: no longer than two minutes)
        Nob_Cmd limited = {0};
        nob_cmd_append(&limited, "timeout", "120");
        nob_da_append_many(&limited, cmd.items, cmd.count);
        cmd.count = 0;
        if (ToolCapture(&limited, &said, (ToolIo){ .errToOut = true }) != 0)
            ToolDie(1, "the phone did not take the app (does it ask on its screen?): %.*s", (int)said.count, said.items);
        nob_sb_free(said);
        nob_cmd_free(limited);
    } else if (!strstr(Shell(&o, nob_temp_sprintf("pm path %s", o.package)), "package:"))
        ToolDie(1, "%s is not installed on the phone", o.package);

    Nob_String_Builder args = {0};
    const char *fixed[] = { "--shot", nob_temp_sprintf("%d", o.frames), "--size", nob_temp_sprintf("%d", o.width), nob_temp_sprintf("%d", o.height) };
    for (size_t i = 0; i < NOB_ARRAY_LEN(fixed); i++) AddArgument(&args, fixed[i]);
    const char *given[][2] = { {"--view", o.view}, {"--variation", o.variation}, {"--quality", o.quality}, {"--effect-time", o.effectTime},
                               {"--time", o.time ? nob_temp_sprintf("%d", o.time) : NULL} };
    for (size_t i = 0; i < NOB_ARRAY_LEN(given); i++) if (given[i][1]) { AddArgument(&args, given[i][0]); AddArgument(&args, given[i][1]); }
    if (o.args) AddArgument(&args, o.args);
    nob_sb_append_null(&args);

    signal(SIGINT, OnSignal);
    signal(SIGTERM, OnSignal);
    signal(SIGHUP, OnSignal);
    Close(&o);          // (one of an earlier run would only come to the front, with its old arguments)
    // What a tap on the icon opens: Android's NativeActivity, or the class of the app that holds the web page
    const char *activity = Shell(&o, nob_temp_sprintf("cmd package resolve-activity --brief -c android.intent.category.LAUNCHER %s | tail -n 1", o.package));
    if (strncmp(activity, o.package, strlen(o.package)) != 0 || activity[strlen(o.package)] != '/' || strpbrk(activity, " '\"$;&|<>`\\\n"))
        ToolDie(1, "%s has nothing to start: %s", o.package, activity);
    if (o.time && !strstr(activity, "/android.app.NativeActivity"))
        ToolDie(1, "--time: only an app made with --android times its frames, and %s holds the web page", o.package);
    const char *said = Shell(&o, nob_temp_sprintf("am start -W -n %s --es args '%s'", activity, args.items));
    const char *process = Shell(&o, nob_temp_sprintf("pidof %s", o.package));
    int pid = atoi(process);
    if (!pid && !strstr(said, "Status: ok")) { Close(&o); ToolDie(1, "the app did not start: %s", said); }

    // The app's log only, by its process: the phone's other apps write there too. When it is gone already, what it
    // said is still there under its user number
    const char *user = Shell(&o, nob_temp_sprintf("pm list packages -U %s | grep -o 'package:%s uid:[0-9]*' | grep -o '[0-9]*$'", o.package, o.package));
    if (!*user) { Close(&o); ToolDie(1, "the phone doesn't say which user %s has", o.package); }
    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC) != 0) ToolDie(1, "pipe: %s", strerror(errno));
    Adb(&cmd, &o);
    nob_cmd_append(&cmd, "logcat", "-v", "brief", nob_temp_sprintf("--uid=%s", user), pid ? nob_temp_sprintf("--pid=%d", pid) : "-t1000");
    pid_t reader = ToolSpawn(&cmd, (ToolIo){0}, pipes[1], pipes[0]);
    cmd.count = 0;      // (ToolSpawn leaves the arguments in it)
    close(pipes[1]);
    if (reader < 0) { Close(&o); ToolDie(1, "adb logcat did not start"); }

    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    run.heard = t0.tv_sec;
    time_t checked = t0.tv_sec;
    Nob_String_Builder text = {0};
    bool late = false, silent = false, gone = false, ended = false;
    const char *closed = NULL;      // the phone was locked, or its screen went off, on the way
    while (!run.done && !run.crashed && !gStop && !late && !silent && !ended && !closed) {
        struct pollfd p = { .fd = pipes[0], .events = POLLIN };
        poll(&p, 1, 200);
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (p.revents) {
            char buffer[4096];
            ssize_t n = read(pipes[0], buffer, sizeof(buffer));
            if (n > 0) nob_sb_append_buf(&text, buffer, (size_t)n);
            else ended = true;
            size_t start = 0;
            for (size_t i = 0; i < text.count; i++) {
                if (text.items[i] != '\n') continue;
                text.items[i] = '\0';
                LogLine(&run, text.items + start);
                start = i + 1;
            }
            if (start > 0) {
                memmove(text.items, text.items + start, text.count - start);
                text.count -= start;
                run.heard = t.tv_sec;
            }
        } else if (gone) ended = true;          // (its last lines were read)
        // An app may not come back by itself. Started again it is the same one: it only comes to the front
        if (run.away) {
            run.away = false;
            sleep(2);
            closed = ClosedPhone(&o);
            if (!closed) Shell(&o, nob_temp_sprintf("am start -n %s", activity));
        }
        if (t.tv_sec - checked >= 2) {
            checked = t.tv_sec;
            gone = !*Shell(&o, nob_temp_sprintf("pidof %s", o.package));
        }
        late = t.tv_sec - t0.tv_sec >= o.timeout;
        silent = run.errors > 0 && t.tv_sec - run.heard >= AFTER_ERROR;
    }
    kill(reader, SIGTERM);
    waitpid(reader, NULL, 0);
    close(pipes[0]);

    int fetched = run.count ? Fetch(&o, &run) : 0;
    Close(&o);
    if (!o.keep) {
        Adb(&cmd, &o);
        nob_cmd_append(&cmd, "uninstall", o.package);
        if (ToolRun(&cmd, (ToolIo){ .out = "/dev/null" }) != 0) ToolErr("could not uninstall %s", o.package);
    }
    if (run.log) fclose(run.log);
    size_t made = run.count;
    for (size_t i = 0; i < run.count; i++) free((char *)run.items[i]);
    nob_da_free(run);
    nob_sb_free(args);
    nob_sb_free(text);
    nob_cmd_free(cmd);

    if (gStop) ToolDie(1, "stopped");
    if (closed) ToolDie(3, "%s", closed);
    if (run.crashed) ToolDie(1, "the app crashed (see above)");
    if (late) ToolDie(1, "the app was not done after %d s (--timeout)", o.timeout);
    if (run.errors) ToolDie(1, "%d error%s in the app's log", run.errors, run.errors == 1 ? "" : "s");
    if (!run.done) ToolDie(1, "the app ended before it was done");
    if (!made || fetched != (int)made) ToolDie(1, "%d of %zu pictures arrived", fetched, made);
    ToolSay("ok: %d picture%s%s%s", fetched, fetched == 1 ? "" : "s", o.out ? " in " : "", o.out ? o.out : "");
    return 0;
}
