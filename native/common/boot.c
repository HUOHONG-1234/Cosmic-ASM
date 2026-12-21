#include "cb.h"
#include "boot.h"

#ifdef _WIN32
#include <windows.h>
static uint64_t now_ns(void) {
    static LARGE_INTEGER freq;
    static int have_freq;
    if (!have_freq) { QueryPerformanceFrequency(&freq); have_freq = 1; }
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return (uint64_t)((double)counter.QuadPart * 1e9 / (double)freq.QuadPart);
}
#else
#include <time.h>
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
#endif

#define BOOT_MAX_MARKS 16

static int g_enabled = -1;
static char g_names[BOOT_MAX_MARKS][24];
static uint64_t g_marks[BOOT_MAX_MARKS];
static int g_nmarks;

void boot_trace_force_enable(void) { g_enabled = 1; }

int boot_trace_enabled(void) {
    if (g_enabled < 0) g_enabled = env_flag("COSMIC_BOOT_TRACE") ? 1 : 0;
    return g_enabled;
}

uint64_t boot_trace_now_ns(void) { return now_ns(); }

void boot_trace_reset(void) { g_nmarks = 0; }

void boot_trace_mark(const char *stage) {
    if (!boot_trace_enabled()) return;
    if (g_nmarks >= BOOT_MAX_MARKS) return;
    snprintf(g_names[g_nmarks], sizeof(g_names[0]), "%s", stage);
    g_marks[g_nmarks] = now_ns();
    g_nmarks++;
}

void boot_trace_dump(const char *who) {
    if (!boot_trace_enabled() || g_nmarks == 0) return;
    fprintf(stderr, "[boot] %s:", who);
    uint64_t base = g_marks[0];
    for (int i = 0; i < g_nmarks; ++i) {
        fprintf(stderr, " %s=%.3fms", g_names[i], (double)(g_marks[i] - base) / 1e6);
    }
    fprintf(stderr, "\n");
    fflush(stderr);
}
