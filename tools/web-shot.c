// web-shot: renders one viewpoint of a web export (<export>/build/web), or with --all every viewpoint of every
// variation, in a headless browser and saves the page's own canvas as PNGs, with the page's log. The only way a
// browser is started in this repo: always headless, with a fresh profile in the scratch folder ($MONOLITH_TMP, else ~/tmp-work), never the developer's. It
// serves the folder on 127.0.0.1 only; the page's shot mode (?shot=1) sends its log and the frames back there.
// Reference: docs/code/web-shot.md

#include "tool.h"

#include <arpa/inet.h>
#include <ftw.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>

#define AFTER_ERROR 10                          // seconds of silence after an error that end the run
#define REQUEST_HEAD_MAX 16384                  // a request's line and headers
#define REQUEST_BODY_MAX (256u * 1024 * 1024)   // a frame (PNG) or a log line

// What the command line asks for
typedef struct {
    const char *dir;            // the folder to serve (absolute)
    const char *out;            // the PNG, with `all` the folder for them (NULL: only the log and the checks)
    const char *script;         // a JavaScript file the served index.html runs first (NULL: none)
    bool all;                   // several pictures: --all, or "all" for --view or --variation
    bool visitor;               // the page as a visitor gets it, without its shot mode (`script` drives it)
    const char *log;            // a copy of the log (NULL: stdout only)
    const char *browser;        // the browser's program
    const char *query;          // more URL parameters ("a=b&c=d")
    const char *view, *variation, *quality;
    int width, height, timeout;
    double scale;               // screen pixels per CSS pixel (with `visitor`: the shot mode has its own size)
    bool firefox;
} Options;

// Runs in every served page before anything of its own: WebGL 2 as the weakest GPU has it, 16 textures in a
// fragment shader (WebGL 2 guarantees no more, and Macs have no more; the GPUs here take 32). The page is told
// 16, so R3D picks the programs it picks there, and a program that uses more is an error: there it would not
// link, and nothing would be drawn. Only samplers the fragment shader names count (the vertex shader has 16 of
// its own). 0x8872: MAX_TEXTURE_IMAGE_UNITS.
static const char TEXTURE_LIMIT[] =
    "(() => {\n"
    "  if (!window.WebGL2RenderingContext) return;\n"
    "  const G = WebGL2RenderingContext.prototype, limit = 16;\n"
    "  const {getParameter, linkProgram} = G;\n"
    "  const samplers = new Set(['SAMPLER_2D', 'SAMPLER_3D', 'SAMPLER_CUBE', 'SAMPLER_2D_SHADOW', 'SAMPLER_2D_ARRAY',\n"
    "    'SAMPLER_2D_ARRAY_SHADOW', 'SAMPLER_CUBE_SHADOW', 'INT_SAMPLER_2D', 'INT_SAMPLER_3D', 'INT_SAMPLER_CUBE',\n"
    "    'INT_SAMPLER_2D_ARRAY', 'UNSIGNED_INT_SAMPLER_2D', 'UNSIGNED_INT_SAMPLER_3D', 'UNSIGNED_INT_SAMPLER_CUBE',\n"
    "    'UNSIGNED_INT_SAMPLER_2D_ARRAY'].map((name) => G[name]));\n"
    "  G.getParameter = function (name) {\n"
    "    return name === 0x8872 ? limit : getParameter.call(this, name);\n"
    "  };\n"
    "  G.linkProgram = function (program) {\n"
    "    const source = (this.getAttachedShaders(program) || [])\n"
    "      .filter((s) => this.getShaderParameter(s, this.SHADER_TYPE) === this.FRAGMENT_SHADER)\n"
    "      .map((s) => this.getShaderSource(s)).join('\\n');\n"
    "    linkProgram.call(this, program);\n"
    "    if (!this.getProgramParameter(program, this.LINK_STATUS)) return;\n"
    "    const used = [];\n"
    "    for (let i = this.getProgramParameter(program, this.ACTIVE_UNIFORMS) - 1; i >= 0; i--) {\n"
    "      const {name, type, size} = this.getActiveUniform(program, i), plain = name.replace(/\\[0\\]$/, '');\n"
    "      if (samplers.has(type) && new RegExp('\\\\b' + plain + '\\\\b').test(source))\n"
    "        for (let k = 0; k < size; k++) used.push(plain);\n"
    "    }\n"
    "    if (used.length > limit) fetch('_shot/error', {method: 'POST', body: `a fragment shader uses ${used.length} `\n"
    "      + `textures, WebGL 2 guarantees ${limit} (Macs have no more): ${used.sort().join(' ')}`});\n"
    "  };\n"
    "})();\n";

// The run's outcome, filled while the page talks to the server
typedef struct {
    FILE *log;
    int frames;                 // PNGs that arrived and were written
    bool done;                  // the page said it is finished
    int errors;                 // errors the page or the browser's console reported
    bool renderer;              // the page named its WebGL renderer
    bool software;              // ... and it is one that draws on the CPU
    time_t heard;               // when the page or the browser last sent something (CLOCK_MONOTONIC)
} Run;

// #region The log

// One line of the log: to stdout and the --log file. `error`: it fails the run.
static void LogLine(Run *run, const char *text, size_t length, bool error)
{
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r')) length--;
    printf("%s%.*s\n", error ? "ERROR: " : "", (int)length, text);
    if (run->log) fprintf(run->log, "%s%.*s\n", error ? "ERROR: " : "", (int)length, text);
    if (error) run->errors++;

    // "renderer: <name>": the images and times of a software renderer say little about a real GPU
    if (run->renderer || length < 10 || strncmp(text, "renderer: ", 10) != 0) return;
    static const char *const software[] = {"SwiftShader", "llvmpipe", "softpipe", "lavapipe", "Software", "Basic Render"};
    run->renderer = true;
    for (size_t i = 0; i < NOB_ARRAY_LEN(software); i++)
        if (memmem(text, length, software[i], strlen(software[i]))) run->software = true;
}

// A line of the browser's own output. The page sends its own log; what only the browser's console has are
// WebGL's messages about rejected calls, and those fail the run
static void BrowserLine(Run *run, const char *line, size_t length)
{
    if (!memmem(line, length, "CONSOLE", 7) && !memmem(line, length, "console.", 8) &&
        !memmem(line, length, "JavaScript warning: ", 20)) return;
    const char *webgl = memmem(line, length, "[.WebGL-", 8);        // Chromium: the driver side's checks
    if (!webgl) webgl = memmem(line, length, "WebGL: ", 7);         // Chromium: the page side's
    if (!webgl) webgl = memmem(line, length, "WebGL warning: ", 15);    // Firefox
    if (!webgl) return;
    // Firefox words its advice on speed and filtering like its errors
    static const char *const advice[] = {"causes pipeline stalls", "incurring lazy initialization",
                                         "behavior is implementation-defined"};
    size_t rest = length - (size_t)(webgl - line);
    bool error = true;
    for (size_t i = 0; i < NOB_ARRAY_LEN(advice); i++)
        if (memmem(webgl, rest, advice[i], strlen(advice[i]))) error = false;
    LogLine(run, webgl, rest, error);
}

// #endregion

// #region The server

static bool SendAll(int fd, const void *data, size_t size)
{
    const char *p = data;
    while (size > 0) {
        ssize_t n = send(fd, p, size, MSG_NOSIGNAL);
        if (n <= 0) return false;
        p += n;
        size -= (size_t)n;
    }
    return true;
}

static void Reply(int fd, const char *status, const char *type, const void *body, size_t size)
{
    char head[512];
    int n = snprintf(head, sizeof(head), "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n", status, type, size);
    if (SendAll(fd, head, (size_t)n)) SendAll(fd, body, size);
}

static const char *ContentType(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (dot && strcmp(dot, ".html") == 0) return "text/html; charset=utf-8";
    if (dot && strcmp(dot, ".js") == 0) return "text/javascript";
    if (dot && strcmp(dot, ".wasm") == 0) return "application/wasm";
    return "application/octet-stream";
}

// A file of the served folder. Only plain names: no "..", no "%", nothing outside the folder
static void ServeFile(int fd, const Options *o, const char *path)
{
    if (strcmp(path, "/") == 0) path = "/index.html";
    if (path[0] != '/' || strstr(path, "..") || strchr(path, '%')) {
        Reply(fd, "403 Forbidden", "text/plain", "", 0);
        return;
    }
    size_t mark = nob_temp_save();
    const char *file = nob_temp_sprintf("%s%s", o->dir, path);
    struct stat st;
    Nob_String_Builder sb = {0};
    char *real = realpath(file, NULL);      // (a link must not lead out of the folder)
    size_t root = strlen(o->dir);
    bool ok = real && strncmp(real, o->dir, root) == 0 && real[root] == '/';
    free(real);
    if (ok && strcmp(path, "/index.html") == 0) {
        // (before anything of the page: <script> is valid up here. The --script is read for every request)
        nob_sb_append_cstr(&sb, "<!doctype html><script>");
        nob_sb_append_cstr(&sb, TEXTURE_LIMIT);
        nob_sb_append_cstr(&sb, "</script>\n");
        if (o->script) {
            nob_sb_append_cstr(&sb, "<script>");
            ok = nob_read_entire_file(o->script, &sb);
            nob_sb_append_cstr(&sb, "</script>\n");
        }
    }
    if (ok && stat(file, &st) == 0 && S_ISREG(st.st_mode) && nob_read_entire_file(file, &sb))
        Reply(fd, "200 OK", ContentType(file), sb.items, sb.count);
    else Reply(fd, "404 Not Found", "text/plain", "", 0);
    nob_sb_free(sb);
    nob_temp_rewind(mark);
}

// The number of a URL parameter ("...&<name>=<n>"), or `fallback`
static int QueryNumber(const char *query, const char *name, int fallback)
{
    size_t n = strlen(name);
    for (const char *p = query; *p; p += strcspn(p, "&"), p += *p == '&')
        if (strncmp(p, name, n) == 0 && p[n] == '=') return atoi(p + n + 1);
    return fallback;
}

// A picture from the page, written to --out: a file, or with --all <folder>/variation-<v>-view-<n>.png
static void SaveFrame(const Options *o, Run *run, const char *query, const char *body, size_t size)
{
    if (size <= 8 || memcmp(body, "\x89PNG\r\n\x1a\n", 8) != 0) {
        ToolErr("the page's frame is not a PNG (%zu bytes)", size);
        run->errors++;
        return;
    }
    size_t mark = nob_temp_save();
    const char *path = o->out;
    if (o->out && o->all) path = nob_temp_sprintf("%s/variation-%d-view-%d.png", o->out, QueryNumber(query, "variation", 0),
                                                  QueryNumber(query, "view", 0));
    if (path && !nob_write_entire_file(path, body, size)) run->errors++;
    else {
        run->frames++;
        if (path) ToolSay("wrote %s", path);
    }
    nob_temp_rewind(mark);
}

// One request, read and answered. The page posts to /_shot/log (a line), /_shot/error (a line that fails the
// run), /_shot/frame?variation=<v>&view=<n> (a PNG) and /_shot/done.
static void ServeRequest(int fd, const Options *o, Run *run)
{
    struct timeval limit = { .tv_sec = 2 };      // (requests are answered one at a time)
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));

    char head[REQUEST_HEAD_MAX + 1];
    size_t have = 0;
    char *end = NULL;
    while (!end && have < REQUEST_HEAD_MAX) {
        ssize_t n = recv(fd, head + have, REQUEST_HEAD_MAX - have, 0);
        if (n <= 0) return;
        have += (size_t)n;
        head[have] = '\0';
        end = strstr(head, "\r\n\r\n");
    }
    if (!end) return;

    char method[8], target[2048];
    if (sscanf(head, "%7s %2047s", method, target) != 2) return;
    char *query = strchr(target, '?');
    if (query) *query++ = '\0';
    else query = target + strlen(target);
    if (strcmp(method, "GET") == 0) {
        ServeFile(fd, o, target);
        return;
    }
    if (strcmp(method, "POST") != 0) {
        Reply(fd, "405 Method Not Allowed", "text/plain", "", 0);
        return;
    }

    const char *field = strcasestr(head, "\r\nContent-Length:");
    size_t size = field && field < end ? strtoul(field + 17, NULL, 10) : 0;
    if (size > REQUEST_BODY_MAX) return;
    char *body = malloc(size + 1);
    if (!body) return;
    size_t got = have - (size_t)(end + 4 - head);
    if (got > size) got = size;
    memcpy(body, end + 4, got);
    while (got < size) {
        ssize_t n = recv(fd, body + got, size - got, 0);
        if (n <= 0) break;
        got += (size_t)n;
    }
    body[got] = '\0';
    if (got == size) {
        if (strcmp(target, "/_shot/log") == 0) LogLine(run, body, size, false);
        else if (strcmp(target, "/_shot/error") == 0) LogLine(run, body, size, true);
        else if (strcmp(target, "/_shot/frame") == 0) SaveFrame(o, run, query, body, size);
        else if (strcmp(target, "/_shot/done") == 0) run->done = true;
    }
    Reply(fd, "204 No Content", "text/plain", "", 0);
    free(body);
}

// A listening socket on 127.0.0.1, a free port
static int Listen(int *port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t size = sizeof(a);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, size) != 0 || listen(fd, 64) != 0 ||
        getsockname(fd, (struct sockaddr *)&a, &size) != 0) ToolDie(1, "cannot open a local port: %s", strerror(errno));
    *port = ntohs(a.sin_port);
    return fd;
}

// #endregion

// #region The browser

static volatile sig_atomic_t gStop;

static void OnSignal(int sig) { (void)sig; gStop = 1; }

// Starts the browser headless with the fresh profile, its output in a pipe. Its own process group, so that
// every one of its processes can be stopped; it dies with this program too.
static pid_t StartBrowser(const Options *o, const char *profile, const char *url, int *output)
{
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) ToolDie(1, "pipe: %s", strerror(errno));
    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, o->browser);
    if (o->firefox) {
        // (the prefs: WebGL's messages to stderr, no first-run pages or updates)
        FILE *prefs = fopen(nob_temp_sprintf("%s/user.js", profile), "w");
        if (!prefs) ToolDie(1, "cannot write the profile's user.js");
        fprintf(prefs, "user_pref(\"devtools.console.stdout.content\", true);\n"
                       "user_pref(\"browser.dom.window.dump.enabled\", true);\n"
                       "user_pref(\"javascript.options.showInConsole\", true);\n"
                       "user_pref(\"browser.shell.checkDefaultBrowser\", false);\n"
                       "user_pref(\"datareporting.policy.dataSubmissionEnabled\", false);\n"
                       "user_pref(\"app.update.enabled\", false);\n"
                       "user_pref(\"network.captive-portal-service.enabled\", false);\n"
                       "user_pref(\"network.connectivity-service.enabled\", false);\n"
                       "user_pref(\"webgl.force-enabled\", true);\n"
                       "user_pref(\"webgl.max-warnings-per-context\", 1000);\n"
                       "user_pref(\"layout.css.devPixelsPerPx\", \"%g\");\n", o->scale);
        fclose(prefs);
        nob_cmd_append(&cmd, "--headless", "--no-remote", "--profile", profile,
                       nob_temp_sprintf("--width=%d", o->width), nob_temp_sprintf("--height=%d", o->height), url);
    } else {
        // (Brave changes ~500 pixels of every canvas a page reads, by 1/255, against fingerprinting: off here, or
        // no two pictures are equal. Other Chromium browsers ignore the keys.)
        const char *folder = nob_temp_sprintf("%s/Default", profile);
        FILE *prefs = ToolMkdirP(folder) ? fopen(nob_temp_sprintf("%s/Preferences", folder), "w") : NULL;
        if (!prefs) ToolDie(1, "cannot write the profile's Preferences");
        fprintf(prefs, "{\"profile\":{\"content_settings\":{\"exceptions\":{"
                       "\"braveShields\":{\"*,*\":{\"setting\":2}},\"fingerprintingV2\":{\"*,*\":{\"setting\":1}}}}}}\n");
        fclose(prefs);
        nob_cmd_append(&cmd, "--headless=new", nob_temp_sprintf("--user-data-dir=%s", profile),
                       "--no-first-run", "--no-default-browser-check", "--disable-background-networking", "--disable-breakpad",
                       "--disable-component-update", "--disable-sync", "--disable-extensions", "--mute-audio",
                       "--host-resolver-rules=MAP * ~NOTFOUND , EXCLUDE 127.0.0.1",
                       "--ignore-gpu-blocklist", "--enable-gpu", "--ozone-platform=headless",
                       "--use-gl=angle", "--use-angle=gl-egl",     // the GPU without a display
                       nob_temp_sprintf("--force-device-scale-factor=%g", o->scale), "--disable-gpu-watchdog",
                       nob_temp_sprintf("--window-size=%d,%d", o->width, o->height),
                       "--enable-logging=stderr", "--log-level=0", url);
    }
    nob_da_append(&cmd, NULL);

    pid_t pid = fork();
    if (pid < 0) ToolDie(1, "fork: %s", strerror(errno));
    if (pid == 0) {
        setpgid(0, 0);
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        // Settings, caches and crash reports outside the profile would go to the developer's folders
        setenv("XDG_CONFIG_HOME", profile, 1);
        setenv("XDG_CACHE_HOME", profile, 1);
        // No display to open a window on, whatever the browser makes of its flags. Firefox reaches
        // the GPU only through the display connection, so it is told twice to be headless instead
        if (o->firefox) setenv("MOZ_HEADLESS", "1", 1);
        else {
            unsetenv("DISPLAY");
            unsetenv("WAYLAND_DISPLAY");
        }
        execvp(cmd.items[0], (char *const *)cmd.items);
        _exit(127);
    }
    nob_cmd_free(cmd);
    setpgid(pid, pid);
    close(fds[1]);
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    *output = fds[0];
    return pid;
}

static void StopBrowser(pid_t pid)
{
    kill(-pid, SIGTERM);
    for (int i = 0; i < 30; i++) {
        if (waitpid(pid, NULL, WNOHANG) == pid) { pid = 0; break; }
        nanosleep(&(struct timespec){ .tv_nsec = 100000000 }, NULL);
    }
    if (pid) {
        kill(-pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }
}

static int RemoveEntry(const char *path, const struct stat *st, int kind, struct FTW *f)
{
    (void)st; (void)kind; (void)f;
    return remove(path);
}

// #endregion

static void Usage(void)
{
    fprintf(stderr,
            "usage: web-shot <export>/build/web [--out <png>] [--view <n>] [--variation <n|name>]\n"
            "       web-shot <export>/build/web --all [--out <folder>]\n"
            "                [--quality potato|low|medium|high|ultra] [--size <w> <h>] [--log <file>]\n"
            "                [--query <a=b&c=d>] [--script <file.js> [--visitor [--scale <f>]]]\n"
            "                [--browser <program>] [--timeout <seconds>]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    ToolInit(argv, "web-shot", "web-shot");

    Options o = { .browser = NULL, .width = 1600, .height = 900, .timeout = 180, .scale = 1.0 };
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--size") == 0 && i + 2 < argc) { o.width = atoi(argv[++i]); o.height = atoi(argv[++i]); }
        else if (strcmp(a, "--out") == 0 && i + 1 < argc) o.out = argv[++i];
        else if (strcmp(a, "--log") == 0 && i + 1 < argc) o.log = argv[++i];
        else if (strcmp(a, "--view") == 0 && i + 1 < argc) o.view = argv[++i];
        else if (strcmp(a, "--variation") == 0 && i + 1 < argc) o.variation = argv[++i];
        else if (strcmp(a, "--quality") == 0 && i + 1 < argc) o.quality = argv[++i];
        else if (strcmp(a, "--all") == 0) o.all = true;
        else if (strcmp(a, "--script") == 0 && i + 1 < argc) o.script = argv[++i];
        else if (strcmp(a, "--visitor") == 0) o.visitor = true;
        else if (strcmp(a, "--scale") == 0 && i + 1 < argc) o.scale = atof(argv[++i]);
        else if (strcmp(a, "--query") == 0 && i + 1 < argc) o.query = argv[++i];
        else if (strcmp(a, "--browser") == 0 && i + 1 < argc) o.browser = argv[++i];
        else if (strcmp(a, "--timeout") == 0 && i + 1 < argc) o.timeout = atoi(argv[++i]);
        else if (a[0] == '-' || o.dir) Usage();
        else o.dir = a;
    }
    if (!o.dir || o.width < 64 || o.height < 64 || o.timeout < 1 || !(o.scale >= 0.5 && o.scale <= 4)) Usage();
    if ((o.all && (o.view || o.variation)) || (o.visitor && !o.script)) Usage();
    if (o.all) o.view = o.variation = "all";
    o.all = (o.view && strcmp(o.view, "all") == 0) || (o.variation && strcmp(o.variation, "all") == 0);
    o.dir = realpath(o.dir, NULL);
    if (!o.dir || !nob_file_exists(nob_temp_sprintf("%s/index.html", o.dir)))
        ToolDie(1, "no index.html in that folder: build the export with ./build.sh --web first");
    if (!o.browser) {
        static const char *const known[] = { "chromium", "google-chrome-stable", "brave", "firefox" };
        for (size_t i = 0; i < NOB_ARRAY_LEN(known) && !o.browser; i++) if (ToolInPath(known[i])) o.browser = known[i];
        if (!o.browser) ToolDie(1, "no browser found (chromium, google-chrome-stable, brave, firefox); name one with --browser");
    }
    if (o.script && !nob_file_exists(o.script)) ToolDie(1, "no file %s (--script)", o.script);
    if (o.all && o.out && !ToolMkdirP(o.out)) return 1;
    const char *base = strrchr(o.browser, '/');
    o.firefox = strncmp(base ? base + 1 : o.browser, "firefox", 7) == 0;

    Run run = {0};
    if (o.log && !(run.log = fopen(o.log, "w"))) ToolDie(1, "cannot write %s", o.log);

    int port = 0, server = Listen(&port);
    char *profile = MonoScratchTemp("web-shot");
    if (!profile) {
        char *want = MonoScratchWanted();
        ToolDie(1, "can't make the browser's profile in the scratch folder %s: %s", want ? want : "($MONOLITH_TMP, $HOME/tmp-work)", strerror(errno));
    }

    Nob_String_Builder url = {0};
    nob_sb_appendf(&url, "http://127.0.0.1:%d/index.html?", port);
    if (!o.visitor) nob_sb_appendf(&url, "shot=1&width=%d&height=%d&", o.width, o.height);
    const char *params[][2] = {{"view", o.view}, {"variation", o.variation}, {"quality", o.quality}};
    for (size_t i = 0; i < NOB_ARRAY_LEN(params); i++) {
        if (!params[i][1]) continue;
        nob_sb_appendf(&url, "%s=", params[i][0]);
        for (const char *c = params[i][1]; *c; c++) nob_sb_appendf(&url, "%%%02X", (unsigned char)*c);
        nob_da_append(&url, '&');
    }
    if (o.query) nob_sb_append_cstr(&url, o.query);
    nob_sb_append_null(&url);

    signal(SIGINT, OnSignal);
    signal(SIGTERM, OnSignal);
    signal(SIGHUP, OnSignal);       // (its terminal was closed)
    int output = -1;
    pid_t pid = StartBrowser(&o, profile, url.items, &output);

    // Serve until the page is done, the browser is gone, the time is up, or nothing more comes after an error
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    Nob_String_Builder text = {0};
    bool exited = false, late = false, silent = false;
    run.heard = t0.tv_sec;
    while (!run.done && !gStop && !exited && !late && !silent) {
        struct pollfd p[2] = { { .fd = server, .events = POLLIN }, { .fd = output, .events = POLLIN } };
        poll(p, output >= 0 ? 2 : 1, 200);
        if (p[0].revents & POLLIN) {
            int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
            if (fd >= 0) {
                ServeRequest(fd, &o, &run);
                close(fd);
                clock_gettime(CLOCK_MONOTONIC, &t);
                run.heard = t.tv_sec;
            }
        }
        if (output >= 0 && p[1].revents) {
            char buffer[4096];
            ssize_t n = read(output, buffer, sizeof(buffer));
            if (n > 0) nob_sb_append_buf(&text, buffer, (size_t)n);
            else if (n == 0) { close(output); output = -1; }
            size_t start = 0;
            for (size_t i = 0; i < text.count; i++) {
                if (text.items[i] != '\n') continue;
                BrowserLine(&run, text.items + start, i - start);
                start = i + 1;
            }
            if (start > 0) {                    // (no output yet: no buffer either)
                memmove(text.items, text.items + start, text.count - start);
                text.count -= start;
            }
        }
        exited = waitpid(pid, NULL, WNOHANG) == pid;
        clock_gettime(CLOCK_MONOTONIC, &t);
        late = t.tv_sec - t0.tv_sec >= o.timeout;
        silent = run.errors > 0 && t.tv_sec - run.heard >= AFTER_ERROR;
    }
    if (!exited) StopBrowser(pid);
    close(server);
    // The browser's last child processes may still write into the profile: try until it is gone
    for (int i = 0; i < 50 && nob_file_exists(profile) == 1; i++) {
        if (i > 0) nanosleep(&(struct timespec){ .tv_nsec = 100000000 }, NULL);
        nftw(profile, RemoveEntry, 16, FTW_DEPTH | FTW_PHYS);
    }
    if (nob_file_exists(profile) == 1) ToolErr("could not remove the browser's profile %s", profile);
    free(profile);
    if (run.log) fclose(run.log);
    nob_sb_free(url);
    nob_sb_free(text);
    free((char *)o.dir);

    if (gStop) ToolDie(1, "stopped");
    if (exited && !run.done) ToolDie(1, "the browser (%s) ended before the page was done", o.browser);
    if (late) ToolDie(1, "the page was not done after %d s (--timeout)", o.timeout);
    if (run.software) ToolErr("warning: a software renderer drew this (see \"renderer:\" above), not the GPU");
    if (run.errors) ToolDie(1, "%d error%s in the page's log", run.errors, run.errors == 1 ? "" : "s");
    if (!run.frames && !o.visitor) ToolDie(1, "the page sent no frame");
    ToolSay("ok: %d picture%s%s%s", run.frames, run.frames == 1 ? "" : "s", o.out ? " in " : "", o.out ? o.out : "");
    return 0;
}
