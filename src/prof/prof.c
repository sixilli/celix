#include "prof/prof.h"

#include "port/clock.h"

#define PROF_MARK_MAX 48

// Process-wide by nature; the one sanctioned piece of global mutable state.
static struct {
    u64 pre_main_ns;
    u64 time_ns[PROF_MARK_MAX];
    const char *label[PROF_MARK_MAX];
    u32 count;
} g_startup;

void prof_mark(const char *label) {
    if (g_startup.count == 0) g_startup.pre_main_ns = clock_process_age_ns();
    if (g_startup.count >= PROF_MARK_MAX) return;
    g_startup.time_ns[g_startup.count] = clock_now_ns();
    g_startup.label[g_startup.count] = label;
    g_startup.count++;
}

void prof_startup_report(FILE *f) {
    u64 t0, total;
    u32 i;
    if (g_startup.count == 0) return;
    t0 = g_startup.time_ns[0];
    total = g_startup.time_ns[g_startup.count - 1] - t0;
    fprintf(f, "startup trace (ms since main, delta)\n");
    for (i = 0; i < g_startup.count; i++) {
        u64 since = g_startup.time_ns[i] - t0;
        u64 delta = i ? g_startup.time_ns[i] - g_startup.time_ns[i - 1] : 0;
        fprintf(f, "  %8.3f  %8.3f  %s\n", (double)since / 1e6, (double)delta / 1e6,
                g_startup.label[i]);
    }
    fprintf(f, "in main:  %.3f ms\n", (double)total / 1e6);
    if (g_startup.pre_main_ns) {
        fprintf(f, "pre-main: %.3f ms (process creation, loader, C runtime)\n",
                (double)g_startup.pre_main_ns / 1e6);
    } else {
        fprintf(f, "pre-main: not available on this platform\n");
    }
}
