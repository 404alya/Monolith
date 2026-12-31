// android -- see android.h

#include "android.h"

#include <android/configuration.h>
#include <android/log.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <dirent.h>
#include <EGL/egl.h>
#include <errno.h>
#include <GLES3/gl3.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define LOG_TAG "viewer"

extern struct android_app *GetAndroidApp(void);     // raylib's Android platform

static struct {
    bool loading;               // AndroidBegin to AndroidLoaded: log lines answer the system's messages
    bool pumping;
    bool testLab;               // a test in Firebase Test Lab: an error is a crash (InTestLab, AndroidTestLoop)
    pthread_t thread;           // the program's own (libraries log from others too)
    char *error, *logged;       // AndroidError, AndroidLoggedError
    char *marker;               // the file that says a load is under way (AndroidLoadBegins)
    TouchControls *touch;
    int32_t (*raylibInput)(struct android_app *app, AInputEvent *event);
    void (*glueFocus)(ANativeActivity *activity, int focused);
    float scale;                // the window's pixels per pixel of the display (AndroidWindowSize)
} A = { .scale = 1.0f };

// #region Java

// Android's window and intent have no C interface: these few calls go through JNI. A call that fails leaves an
// exception, which is dropped, and gives NULL or 0
static JNIEnv *Env(void)
{
    JNIEnv *env = NULL;
    JavaVM *vm = GetAndroidApp()->activity->vm;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) (*vm)->AttachCurrentThread(vm, &env, NULL);
    return env;
}

static bool Failed(JNIEnv *env)
{
    if (!(*env)->ExceptionCheck(env)) return false;
    (*env)->ExceptionClear(env);
    return true;
}

// object.name() of the signature `type`; NULL when object is
static jobject CallObject(JNIEnv *env, jobject object, const char *name, const char *type)
{
    if (!object) return NULL;
    jclass c = (*env)->GetObjectClass(env, object);
    jmethodID m = (*env)->GetMethodID(env, c, name, type);
    (*env)->DeleteLocalRef(env, c);
    if (Failed(env) || !m) return NULL;
    jobject r = (*env)->CallObjectMethod(env, object, m);
    return Failed(env) ? NULL : r;
}

static int CallInt(JNIEnv *env, jobject object, const char *name)
{
    jclass c = (*env)->GetObjectClass(env, object);
    jmethodID m = (*env)->GetMethodID(env, c, name, "()I");
    (*env)->DeleteLocalRef(env, c);
    if (Failed(env) || !m) return 0;
    int r = (*env)->CallIntMethod(env, object, m);
    return Failed(env) ? 0 : r;
}

static jobject DecorView(JNIEnv *env)
{
    jobject window = CallObject(env, GetAndroidApp()->activity->clazz, "getWindow", "()Landroid/view/Window;");
    return CallObject(env, window, "getDecorView", "()Landroid/view/View;");
}

// On Android's own thread, the only one that may change a window: each time the app gets the focus, the
// status and navigation bars go away (a swipe from the edge shows them for a moment)
static void OnFocus(ANativeActivity *activity, int focused)
{
    JNIEnv *env = activity->env;
    if (focused && (*env)->PushLocalFrame(env, 16) == 0) {
        jobject view = DecorView(env);
        if (view) {
            jclass c = (*env)->GetObjectClass(env, view);
            jmethodID m = (*env)->GetMethodID(env, c, "setSystemUiVisibility", "(I)V");
            // LAYOUT_STABLE, LAYOUT_HIDE_NAVIGATION, LAYOUT_FULLSCREEN, HIDE_NAVIGATION, FULLSCREEN, IMMERSIVE_STICKY
            if (!Failed(env) && m) (*env)->CallVoidMethod(env, view, m, 0x100 | 0x200 | 0x400 | 0x2 | 0x4 | 0x1000);
            Failed(env);
        }
        (*env)->PopLocalFrame(env, NULL);
    }
    if (A.glueFocus) A.glueFocus(activity, focused);
}

int AndroidArguments(char ***argv)
{
    static char *none[] = { "viewer", NULL };
    char **args = none;
    int count = 1;
    JNIEnv *env = Env();
    if ((*env)->PushLocalFrame(env, 16) == 0) {
        jobject intent = CallObject(env, GetAndroidApp()->activity->clazz, "getIntent", "()Landroid/content/Intent;");
        jstring text = NULL;
        if (intent) {
            jclass c = (*env)->GetObjectClass(env, intent);
            jmethodID m = (*env)->GetMethodID(env, c, "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;");
            if (!Failed(env) && m) text = (*env)->CallObjectMethod(env, intent, m, (*env)->NewStringUTF(env, "args"));
            if (Failed(env)) text = NULL;
        }
        const char *chars = text ? (*env)->GetStringUTFChars(env, text, NULL) : NULL;
        char *copy = chars ? strdup(chars) : NULL;      // (kept: args points into it)
        if (chars) (*env)->ReleaseStringUTFChars(env, text, chars);
        int most = 2;
        for (const char *p = copy; p && *p; p++) most += *p == '|';
        char **list = copy && *copy ? calloc((size_t)most + 1, sizeof(char *)) : NULL;
        if (list) { list[0] = "viewer"; args = list; }
        for (char *p = list ? copy : NULL; p && *p; ) {
            args[count++] = p;
            p = strchr(p, '|');
            if (p) *p++ = 0;
        }
        (*env)->PopLocalFrame(env, NULL);
    }
    *argv = args;
    return count;
}

// Firebase Test Lab sets the system setting "firebase.test.lab" on its phones
static bool InTestLab(void)
{
    bool yes = false;
    JNIEnv *env = Env();
    if ((*env)->PushLocalFrame(env, 16) != 0) { Failed(env); return false; }
    jobject resolver = CallObject(env, GetAndroidApp()->activity->clazz, "getContentResolver", "()Landroid/content/ContentResolver;");
    jclass c = (*env)->FindClass(env, "android/provider/Settings$System");
    jmethodID m = Failed(env) || !c ? NULL
        : (*env)->GetStaticMethodID(env, c, "getString", "(Landroid/content/ContentResolver;Ljava/lang/String;)Ljava/lang/String;");
    jstring value = !Failed(env) && m && resolver
        ? (*env)->CallStaticObjectMethod(env, c, m, resolver, (*env)->NewStringUTF(env, "firebase.test.lab")) : NULL;
    if (Failed(env)) value = NULL;
    const char *chars = value ? (*env)->GetStringUTFChars(env, value, NULL) : NULL;
    if (chars) {
        yes = strcmp(chars, "true") == 0;
        (*env)->ReleaseStringUTFChars(env, value, chars);
    }
    (*env)->PopLocalFrame(env, NULL);
    return yes;
}

bool AndroidTestLoop(void)
{
    bool yes = false;
    JNIEnv *env = Env();
    if ((*env)->PushLocalFrame(env, 16) != 0) { Failed(env); return false; }
    jobject intent = CallObject(env, GetAndroidApp()->activity->clazz, "getIntent", "()Landroid/content/Intent;");
    jstring action = CallObject(env, intent, "getAction", "()Ljava/lang/String;");
    const char *chars = action ? (*env)->GetStringUTFChars(env, action, NULL) : NULL;
    if (chars) {
        yes = strcmp(chars, "com.google.intent.action.TEST_LOOP") == 0;
        (*env)->ReleaseStringUTFChars(env, action, chars);
    }
    (*env)->PopLocalFrame(env, NULL);
    return yes;
}

TouchInsets AndroidInsets(void)
{
    TouchInsets in = { 0 };
    JNIEnv *env = Env();
    if (GetAndroidApp()->activity->sdkVersion < 28 || (*env)->PushLocalFrame(env, 16) != 0) return in;  // (28: getDisplayCutout)
    jobject insets = CallObject(env, DecorView(env), "getRootWindowInsets", "()Landroid/view/WindowInsets;");
    jobject cutout = CallObject(env, insets, "getDisplayCutout", "()Landroid/view/DisplayCutout;");
    if (cutout) in = (TouchInsets){ CallInt(env, cutout, "getSafeInsetLeft") * A.scale, CallInt(env, cutout, "getSafeInsetTop") * A.scale,
                                    CallInt(env, cutout, "getSafeInsetRight") * A.scale, CallInt(env, cutout, "getSafeInsetBottom") * A.scale };
    (*env)->PopLocalFrame(env, NULL);
    return in;
}

void AndroidWindowSize(float scale, int *width, int *height)
{
    *width = *height = 0;
    A.scale = 1.0f;
    JNIEnv *env = Env();
    if (scale >= 1.0f || (*env)->PushLocalFrame(env, 16) != 0) return;
    jobject manager = CallObject(env, GetAndroidApp()->activity->clazz, "getWindowManager", "()Landroid/view/WindowManager;");
    jobject display = CallObject(env, manager, "getDefaultDisplay", "()Landroid/view/Display;");
    jclass metricsClass = (*env)->FindClass(env, "android/util/DisplayMetrics");
    jmethodID make = Failed(env) || !metricsClass ? NULL : (*env)->GetMethodID(env, metricsClass, "<init>", "()V");
    jobject metrics = make ? (*env)->NewObject(env, metricsClass, make) : NULL;
    int a = 0, b = 0;
    if (display && metrics) {
        jclass c = (*env)->GetObjectClass(env, display);
        jmethodID m = (*env)->GetMethodID(env, c, "getRealMetrics", "(Landroid/util/DisplayMetrics;)V");
        if (!Failed(env) && m) (*env)->CallVoidMethod(env, display, m, metrics);
        if (!Failed(env) && m) {
            a = (*env)->GetIntField(env, metrics, (*env)->GetFieldID(env, metricsClass, "widthPixels", "I"));
            b = (*env)->GetIntField(env, metrics, (*env)->GetFieldID(env, metricsClass, "heightPixels", "I"));
        }
    }
    Failed(env);
    (*env)->PopLocalFrame(env, NULL);
    int w = a > b ? a : b, h = a > b ? b : a;       // (the app is always landscape; the display may still be turning)
    if (h < 64) return;
    // The height nearest to the wish that keeps the display's shape exactly, else the nearest one
    int wish = (int)((float)h * scale + 0.5f), best = wish;
    for (int d = 0; d <= 8; d++) {
        if (w * (wish - d) % h == 0) { best = wish - d; break; }
        if (w * (wish + d) % h == 0) { best = wish + d; break; }
    }
    *height = best;
    *width = (int)((float)w * (float)best / (float)h + 0.5f);
    A.scale = (float)best / (float)h;
}

// #endregion

// #region The system's messages

// Answers what the system has sent, without waiting. Home, a call or the lock key during a load are handled
// here too: the load goes on, on a small surface of its own (raylib, R3D patch 68)
static void Pump(void)
{
    if (A.pumping || !pthread_equal(pthread_self(), A.thread)) return;
    A.pumping = true;
    struct android_app *app = GetAndroidApp();
    struct android_poll_source *source = NULL;
    while (ALooper_pollOnce(0, NULL, NULL, (void **)&source) >= 0) {
        if (source) source->process(app, source);
        if (app->destroyRequested || IsKeyDown(KEY_BACK)) AndroidEnd(0);
    }
    A.pumping = false;
}

static void OnLog(int level, const char *format, va_list args)
{
    int priority = level >= LOG_ERROR ? ANDROID_LOG_ERROR : level == LOG_WARNING ? ANDROID_LOG_WARN : ANDROID_LOG_INFO;
    if (level >= LOG_ERROR && !A.logged) {
        va_list again;
        va_copy(again, args);
        if (vasprintf(&A.logged, format, again) < 0) A.logged = NULL;
        va_end(again);
    }
    __android_log_vprint(priority, LOG_TAG, format, args);
    // An error after the load stops nothing, so Test Lab would call the run passed (during it: AndroidLoggedError)
    if (A.testLab && !A.loading && level >= LOG_ERROR && level != LOG_NONE)
        __android_log_assert(NULL, LOG_TAG, "an error while running: %s", A.logged ? A.logged : "see the log above");
    if (A.loading && level != LOG_NONE) Pump();
}

void AndroidBegin(void)
{
    A.thread = pthread_self();
    A.loading = true;
    A.testLab = InTestLab() || AndroidTestLoop();
    SetTraceLogCallback(OnLog);
    ANativeActivity *activity = GetAndroidApp()->activity;
    A.glueFocus = activity->callbacks->onWindowFocusChanged;
    activity->callbacks->onWindowFocusChanged = OnFocus;
}

void AndroidLoaded(void)
{
    A.loading = false;
    if (A.marker) remove(A.marker);
}

bool AndroidLoadBegins(void)
{
    if (!A.marker && asprintf(&A.marker, "%s/loading", GetAndroidApp()->activity->internalDataPath) < 0) {
        A.marker = NULL;
        return true;
    }
    bool ended = access(A.marker, F_OK) != 0;
    FILE *f = fopen(A.marker, "w");
    if (f) fclose(f);
    return ended;
}

void AndroidEnd(int status)
{
    struct android_app *app = GetAndroidApp();
    if (A.marker) remove(A.marker);
    ANativeActivity_finish(app->activity);
    // Until the system takes the activity down: ending before that looks like a crash to it
    for (int i = 0; i < 300 && !app->destroyRequested; i++) {
        struct android_poll_source *source = NULL;
        if (ALooper_pollOnce(10, NULL, NULL, (void **)&source) >= 0 && source) source->process(app, source);
    }
    _exit(status);
}

static int32_t OnInput(struct android_app *app, AInputEvent *event)
{
    int source = AInputEvent_getSource(event);
    if (A.touch && AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION &&
        (source & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN) {
        int action = AMotionEvent_getAction(event), what = action & AMOTION_EVENT_ACTION_MASK;
        size_t index = (size_t)(action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
        TouchAction one = what == AMOTION_EVENT_ACTION_DOWN || what == AMOTION_EVENT_ACTION_POINTER_DOWN ? TOUCH_DOWN
                        : what == AMOTION_EVENT_ACTION_UP || what == AMOTION_EVENT_ACTION_POINTER_UP ? TOUCH_UP
                        : what == AMOTION_EVENT_ACTION_CANCEL ? TOUCH_CANCEL : TOUCH_MOVE;
        for (size_t i = 0; i < AMotionEvent_getPointerCount(event); i++) {
            if (one != TOUCH_MOVE && i != index) continue;
            TouchEvent(A.touch, one, AMotionEvent_getPointerId(event, i),
                       (Vector2){ AMotionEvent_getX(event, i) * A.scale, AMotionEvent_getY(event, i) * A.scale });
        }
    }
    return A.raylibInput ? A.raylibInput(app, event) : 0;
}

void AndroidTouch(TouchControls *t)
{
    struct android_app *app = GetAndroidApp();
    A.touch = t;
    if (app->onInputEvent != OnInput) A.raylibInput = app->onInputEvent;
    app->onInputEvent = OnInput;
}

// #endregion

// #region Files

static bool Error(const char *format, ...) __attribute__((format(printf, 1, 2)));
static bool Error(const char *format, ...)
{
    char *text = NULL;
    va_list args;
    va_start(args, format);
    if (vasprintf(&text, format, args) < 0) text = NULL;
    va_end(args);
    free(A.error);
    A.error = text;
    return false;
}

const char *AndroidError(void) { return A.error ? A.error : "The graphics device could not be started."; }
const char *AndroidLoggedError(void) { return A.logged; }

static void RemoveTree(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir) { remove(path); return; }
    for (struct dirent *e; (e = readdir(dir)) != NULL; ) {
        char *at = NULL;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0 || asprintf(&at, "%s/%s", path, e->d_name) < 0) continue;
        RemoveTree(at);
        free(at);
    }
    closedir(dir);
    rmdir(path);
}

// A whole file of the APK as text (free it), or NULL
static char *AssetText(const char *name)
{
    AAsset *a = AAssetManager_open(GetAndroidApp()->activity->assetManager, name, AASSET_MODE_BUFFER);
    if (!a) return NULL;
    size_t size = (size_t)AAsset_getLength64(a), have = 0;
    char *text = malloc(size + 1);
    for (int n; text && have < size && (n = AAsset_read(a, text + have, size - have)) > 0; ) have += (size_t)n;
    AAsset_close(a);
    if (text) text[have] = 0;
    return text;
}

static void Screen(const char *text, float done)
{
    float unit = AndroidUnit();
    int size = TouchTextSize(unit, 18.0f), w = GetScreenWidth(), h = GetScreenHeight();
    BeginDrawing();
        ClearBackground((Color){ 18, 18, 20, 255 });
        DrawText(text, (w - MeasureText(text, size)) / 2, h / 2 - size * 2, size, RAYWHITE);
        if (done >= 0.0f) {
            Rectangle bar = { (float)w * 0.3f, (float)h * 0.5f, (float)w * 0.4f, 6.0f * unit };
            DrawRectangleRec(bar, (Color){ 60, 60, 64, 255 });
            DrawRectangleRec((Rectangle){ bar.x, bar.y, bar.width * done, bar.height }, RAYWHITE);
        }
    EndDrawing();
    if (IsKeyDown(KEY_BACK) || WindowShouldClose()) AndroidEnd(0);
}

void AndroidShowLoading(const char *text) { Screen(text, -1.0f); }

// One file out of the APK. `size`: what it must have in the end
static bool UnpackFile(const char *path, long long size, long long *done, long long total)
{
    for (char *slash = strchr(path, '/'); slash; slash = strchr(slash + 1, '/')) {
        char folder[1024];
        snprintf(folder, sizeof(folder), "%.*s", (int)(slash - path), path);
        if (mkdir(folder, 0700) != 0 && errno != EEXIST) return Error("Can't make the folder %s: %s.", folder, strerror(errno));
    }
    char *asset = NULL;
    if (asprintf(&asset, "files/%s", path) < 0) return Error("Not enough memory.");
    AAsset *a = AAssetManager_open(GetAndroidApp()->activity->assetManager, asset, AASSET_MODE_STREAMING);
    free(asset);
    if (!a) return Error("%s is missing in the app. Install it again.", path);
    FILE *f = fopen(path, "wb");
    if (!f) {
        AAsset_close(a);
        return Error("Can't write %s: %s.", path, strerror(errno));
    }
    static char buffer[1 << 16];
    static double shown;
    long long have = 0;
    bool ok = true;
    for (int n; ok && (n = AAsset_read(a, buffer, sizeof(buffer))) > 0; have += n, *done += n) {
        ok = fwrite(buffer, 1, (size_t)n, f) == (size_t)n;
        if (GetTime() - shown > 0.1) {
            Screen("Unpacking the map ...", (float)((double)*done / (double)(total > 0 ? total : 1)));
            shown = GetTime();
        }
    }
    AAsset_close(a);
    int why = errno;
    if (fclose(f) != 0) ok = false;
    if (!ok) return Error("Can't write %s: %s.", path, strerror(why));
    if (have != size) return Error("%s is damaged in the app. Install it again.", path);
    return true;
}

// assets/files.txt, written by nob.c: a number made from the files' content, the bytes of all of them, then a line
// "<bytes> <path>" for each; the files themselves are in assets/files/. <data>/files.done holds the number of the
// build whose files are unpacked, written last: without it, or with another build's, everything is unpacked again.
bool AndroidUnpack(void)
{
    const char *data = GetAndroidApp()->activity->internalDataPath;
    if ((mkdir(data, 0700) != 0 && errno != EEXIST) || chdir(data) != 0) return Error("Can't open the app's folder: %s.", strerror(errno));
    char *list = AssetText("files.txt");
    char build[64] = "", have[64] = "";
    long long total = 0, done = 0;
    int at = 0;
    if (!list || sscanf(list, "%63s %lld\n%n", build, &total, &at) != 2 || at == 0) {
        free(list);
        return Error("The app has no list of its files. Install it again.");
    }

    FILE *f = fopen("files.done", "r");
    if (f && fscanf(f, "%63s", have) != 1) have[0] = 0;
    if (f) fclose(f);
    bool ok = true;
    if (strcmp(build, have) != 0) {
        remove("files.done");
        RemoveTree("files");
        struct statvfs space;
        const long long spare = 16ll << 20;     // (what a file system needs besides the files)
        if (statvfs(".", &space) == 0) {
            long long there = (long long)space.f_bavail * (long long)space.f_frsize;
            if (there < total + spare)
                ok = Error("Not enough space: the map needs %lld MB, %lld MB are free.", (total + spare) >> 20, there >> 20);
        }
        if (ok && ((mkdir("files", 0700) != 0 && errno != EEXIST) || chdir("files") != 0)) ok = Error("Can't make a folder: %s.", strerror(errno));
        for (char *line = list + at; ok && *line; ) {
            char *end = strchr(line, '\n'), *path = strchr(line, ' ');
            if (end) *end = 0;
            if (path) ok = UnpackFile(path + 1, atoll(line), &done, total);
            line = end ? end + 1 : line + strlen(line);
        }
        if (ok) {
            // (on the disk before the number that vouches for them)
            sync();
            f = fopen("../files.done", "w");
            bool wrote = f && fprintf(f, "%s\n", build) > 0;
            if (f && fclose(f) != 0) wrote = false;
            if (!wrote) ok = Error("Can't write to the app's folder: %s.", strerror(errno));
        }
        TraceLog(LOG_INFO, "viewer: unpacked %lld bytes: %s", done, ok ? "done" : A.error);
    } else if (chdir("files") != 0) {
        remove("files.done");
        ok = Error("The unpacked files are gone. Start the app again.");
    }
    free(list);
    return ok;
}

const char *AndroidPictureFolder(void)
{
    static char folder[1024];
    const char *out = GetAndroidApp()->activity->externalDataPath;
    if (!out) return NULL;
    snprintf(folder, sizeof(folder), "%s/shot", out);
    RemoveTree(folder);     // (nobody takes an old picture for a new one)
    mkdir(out, 0770);
    mkdir(folder, 0770);
    return folder;
}

// #endregion

// #region The screen

float AndroidUnit(void)
{
    int density = AConfiguration_getDensity(GetAndroidApp()->config);
    return (density > 0 && density < 0xfffe ? (float)density / 160.0f : 2.0f) * A.scale;    // (0xfffe, 0xffff: any, none)
}

void AndroidKeepAwake(void)
{
    ANativeActivity_setWindowFlags(GetAndroidApp()->activity, AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
}

void *AndroidGLProc(const char *name) { return (void *)eglGetProcAddress(name); }

bool AndroidHasFloatTargets(void)
{
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (int i = 0; i < count; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && strcmp(e, "GL_EXT_color_buffer_float") == 0) return true;
    }
    return false;
}

// Draws text broken into lines at most `width` wide; returns the y below it
static int DrawLines(const char *text, int x, int y, int width, int size)
{
    char line[512] = "";
    for (const char *p = text; *p; ) {
        size_t word = strcspn(p, " \n"), n = strlen(line);
        if (word > 200) word = 200;                     // (a long path is cut)
        char longer[1024];
        snprintf(longer, sizeof(longer), "%s%s%.*s", line, n ? " " : "", (int)word, p);
        if (n && (MeasureText(longer, size) > width || strlen(longer) >= sizeof(line))) {
            DrawText(line, x, y, size, RAYWHITE);
            y += size + size / 2;
            snprintf(line, sizeof(line), "%.*s", (int)word, p);
        } else snprintf(line, sizeof(line), "%s", longer);
        p += word;
        if (*p == '\n') {
            DrawText(line, x, y, size, RAYWHITE);
            y += size + size / 2;
            line[0] = 0;
        }
        if (*p == ' ' || *p == '\n') p++;
    }
    DrawText(line, x, y, size, RAYWHITE);
    return y + size + size / 2;
}

int AndroidFail(const char *text)
{
    __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "viewer: failed: %s", text);
    A.loading = false;
    if (A.marker) remove(A.marker);
    // Test Lab fails a run only for a crash; the message below would pass, since nobody there reads it
    if (A.testLab) __android_log_assert(NULL, LOG_TAG, "%s", text);
    float unit = AndroidUnit();
    int size = TouchTextSize(unit, 18.0f), small = TouchTextSize(unit, 14.0f);
    while (IsWindowReady() && !WindowShouldClose() && !IsKeyPressed(KEY_BACK) && !IsKeyPressed(KEY_ESCAPE)) {
        int x = GetScreenWidth() / 8, w = GetScreenWidth() * 3 / 4;
        BeginDrawing();
            ClearBackground((Color){ 18, 18, 20, 255 });
            int y = DrawLines(text, x, GetScreenHeight() / 4, w, size);
            DrawText("BACK closes the app.", x, y + size, small, GRAY);
        EndDrawing();
        WaitTime(0.05);
    }
    AndroidEnd(1);
    return 1;
}

// #endregion
