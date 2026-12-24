// weakpc: runs a monolith bench or shot run as if on a weaker computer: a systemd user scope limits the CPU
// (quota over a short period, cores) and the memory, monolith's own --limit-gpu / --limit-vram the graphics
// card. Nothing outlives the program and no system setting is touched.
// Reference: docs/code/weakpc.md
#include "tool.h"
#include <sched.h>

#define QUOTA_PERIOD "3ms"      // short, so frames slow down evenly instead of stalling once per 100 ms

typedef struct {
    int cpu;            // percent of one core; 0 = no limit
    int cores;          // logical CPUs; 0 = all
    int ramMB;          // 0 = no limit
    double gpu;         // 0 = none
    int vramMB;         // 0 = none
} Limits;

static const Limits PROFILE_LOW = { .cpu = 40, .cores = 2, .ramMB = 4096, .gpu = 3.0, .vramMB = 1536 };
static const Limits PROFILE_MID = { .cpu = 70, .cores = 4, .ramMB = 8192, .gpu = 1.5, .vramMB = 3072 };

static const char *USAGE =
    "usage: weakpc [--profile low|mid] [--cpu <percent of one core>] [--cores <n>] [--ram <MB>]\n"
    "              [--gpu <factor>] [--vram <MB>] -- <monolith shot or headless bench command...>";

static double Number(const char *flag, const char *s, double lo, double hi)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end || !(v >= lo && v <= hi)) ToolDie(2, "%s: '%s' is not a number in %g .. %g", flag, s, lo, hi);
    return v;
}

// A monolith binary run with --shot, or a bench together with --headless: nothing else (no window)
static bool AllowedCommand(char **cmd, int n)
{
    const char *base = strrchr(cmd[0], '/');
    base = base ? base + 1 : cmd[0];
    if (strcmp(base, "monolith") != 0 && strncmp(base, "monolith-", 9) != 0) return false;
    bool shot = false, bench = false, headless = false;
    for (int i = 1; i < n; i++) {
        shot |= strcmp(cmd[i], "--shot") == 0;
        bench |= strcmp(cmd[i], "--bench") == 0 || strcmp(cmd[i], "--bench-still") == 0 || strcmp(cmd[i], "--bench-fly") == 0;
        headless |= strcmp(cmd[i], "--headless") == 0;
    }
    return shot || (bench && headless);
}

// Is `cpu` the first hardware thread of its core? (unknown: yes)
static bool FirstThread(int cpu)
{
    char path[128];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu);
    FILE *f = fopen(path, "r");
    if (!f) return true;
    int first = cpu;
    if (fscanf(f, "%d", &first) != 1) first = cpu;
    fclose(f);
    return first == cpu;
}

// "0,1,2": n of the CPUs this process may use, one per physical core before any second thread
static const char *PickCpus(int n)
{
    cpu_set_t set;
    if (sched_getaffinity(0, sizeof(set), &set) != 0) ToolDie(1, "sched_getaffinity: %s", strerror(errno));
    if (n > CPU_COUNT(&set)) n = CPU_COUNT(&set);
    Nob_String_Builder sb = {0};
    int got = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int c = 0; c < CPU_SETSIZE && got < n; c++) {
            if (!CPU_ISSET(c, &set) || FirstThread(c) != (pass == 0)) continue;
            nob_sb_appendf(&sb, "%s%d", got++ ? "," : "", c);
        }
    nob_sb_append_null(&sb);
    return sb.items;
}

int main(int argc, char **argv)
{
    ToolInit(argv, "weakpc", "weakpc");

    Limits lim = { 0 }, given = { 0 };
    int i = 1;
    for (; i < argc && strcmp(argv[i], "--") != 0; i++) {
        const char *a = argv[i];
        if (i + 1 >= argc) ToolDie(2, "%s\n%s", a, USAGE);
        const char *v = argv[++i];
        if (strcmp(a, "--profile") == 0) {
            if (strcmp(v, "low") == 0) lim = PROFILE_LOW;
            else if (strcmp(v, "mid") == 0) lim = PROFILE_MID;
            else ToolDie(2, "--profile: low or mid, not '%s'", v);
        }
        else if (strcmp(a, "--cpu") == 0) given.cpu = (int)Number(a, v, 1, 100000);
        else if (strcmp(a, "--cores") == 0) given.cores = (int)Number(a, v, 1, CPU_SETSIZE);
        else if (strcmp(a, "--ram") == 0) given.ramMB = (int)Number(a, v, 256, 1e7);
        else if (strcmp(a, "--gpu") == 0) given.gpu = Number(a, v, 1, 16);
        else if (strcmp(a, "--vram") == 0) given.vramMB = (int)Number(a, v, 64, 1e6);
        else ToolDie(2, "unknown option '%s'\n%s", a, USAGE);
    }
    // (single options override the profile's)
    if (given.cpu) lim.cpu = given.cpu;
    if (given.cores) lim.cores = given.cores;
    if (given.ramMB) lim.ramMB = given.ramMB;
    if (given.gpu > 0) lim.gpu = given.gpu;
    if (given.vramMB) lim.vramMB = given.vramMB;

    char **cmdArgs = argv + i + 1;
    int cmdCount = argc - i - 1;
    if (i >= argc || cmdCount < 1) ToolDie(2, "no command after --\n%s", USAGE);
    if (!AllowedCommand(cmdArgs, cmdCount))
        ToolDie(2, "only a monolith --shot run or a --bench --headless run is allowed (a window would open otherwise)");

    const bool scope = lim.cpu || lim.cores || lim.ramMB;
    if (scope) ToolNeed("systemd-run", "the CPU and memory limits are a systemd user scope");

    Nob_Cmd cmd = {0};
    Nob_String_Builder note = {0};
    if (scope) {
        nob_cmd_append(&cmd, "systemd-run", "--user", "--scope", "--quiet", "--collect");
        if (lim.cpu) {
            nob_cmd_append(&cmd, "-p", nob_temp_sprintf("CPUQuota=%d%%", lim.cpu), "-p", "CPUQuotaPeriodSec=" QUOTA_PERIOD);
            nob_sb_appendf(&note, "CPU %d%% of one core (period " QUOTA_PERIOD "); ", lim.cpu);
        }
        if (lim.cores) {
            const char *cpus = PickCpus(lim.cores);
            nob_cmd_append(&cmd, "-p", nob_temp_sprintf("AllowedCPUs=%s", cpus));
            nob_sb_appendf(&note, "CPUs %s; ", cpus);
        }
        if (lim.ramMB) {
            nob_cmd_append(&cmd, "-p", nob_temp_sprintf("MemoryMax=%dM", lim.ramMB), "-p", "MemorySwapMax=0");
            nob_sb_appendf(&note, "RAM %d MB, no swap; ", lim.ramMB);
        }
        nob_cmd_append(&cmd, "--");
    }
    for (int k = 0; k < cmdCount; k++) nob_cmd_append(&cmd, cmdArgs[k]);
    if (lim.gpu > 1.0) nob_cmd_append(&cmd, "--limit-gpu", nob_temp_sprintf("%g", lim.gpu));
    if (lim.vramMB) nob_cmd_append(&cmd, "--limit-vram", nob_temp_sprintf("%d", lim.vramMB));

    // NVIDIA: glFinish sleeps instead of spinning, or the wait for the GPU would eat the CPU quota
    if (setenv("__GL_YIELD", "USLEEP", 0) != 0) ToolDie(1, "setenv: %s", strerror(errno));
    // (the bench report's "Limit: scope" row; the scope inherits the environment)
    if (note.count >= 2) note.count -= 2;      // (the trailing "; ")
    nob_sb_append_null(&note);
    if (setenv("MONOLITH_WEAKPC", note.items, 1) != 0) ToolDie(1, "setenv: %s", strerror(errno));
    ToolSay("%s", scope ? note.items : "no CPU / memory limit");
    ToolExec(&cmd);
}
