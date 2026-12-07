// Startup benchmark: runs a command many times and reports wall-clock time
// from "ask the OS for a process" to "process has exited".
//
//   startup_bench [-n runs] exe [args...]
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>

#include "base/base.h"
#include "port/clock.h"

#define MAX_RUNS 10000
#define WARMUP_RUNS 5

static u64 g_samples[MAX_RUNS];

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static char g_cmdline[8192];
static HANDLE g_nul = INVALID_HANDLE_VALUE;

static int spawn_prepare(int argc, char **argv) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    usize used = 0;
    int i;
    for (i = 0; i < argc; i++) {
        int n = snprintf(g_cmdline + used, sizeof g_cmdline - used, "%s\"%s\"", i ? " " : "",
                         argv[i]);
        if (n < 0 || (usize)n >= sizeof g_cmdline - used) return 0;
        used += (usize)n;
    }
    g_nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        &sa, OPEN_EXISTING, 0, NULL);
    return g_nul != INVALID_HANDLE_VALUE;
}

static int spawn_and_wait(char **argv, u64 *out_ns) {
    STARTUPINFOA si = {0};
    PROCESS_INFORMATION pi;
    char cmdline[sizeof g_cmdline];
    DWORD exit_code = 1;
    u64 start;
    (void)argv;
    memcpy(cmdline, g_cmdline, sizeof cmdline);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = g_nul;
    si.hStdOutput = g_nul;
    si.hStdError = g_nul;
    start = clock_now_ns();
    if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) return 0;
    WaitForSingleObject(pi.hProcess, INFINITE);
    *out_ns = clock_now_ns() - start;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exit_code == 0;
}

#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

static int spawn_prepare(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return 1;
}

static int spawn_and_wait(char **argv, u64 *out_ns) {
    int status = 0;
    u64 start = clock_now_ns();
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, 0);
            dup2(fd, 1);
            dup2(fd, 2);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) return 0;
    *out_ns = clock_now_ns() - start;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

static int cmp_u64(const void *a, const void *b) {
    u64 x = *(const u64 *)a, y = *(const u64 *)b;
    return (x > y) - (x < y);
}

static const char *base_name(const char *path) {
    const char *base = path;
    for (; *path; path++) {
        if (*path == '/' || *path == '\\') base = path + 1;
    }
    return base;
}

int main(int argc, char **argv) {
    int runs = 200;
    int first = 1;
    int i;
    u64 sum = 0;
    char label[64];

    if (argc >= 3 && strcmp(argv[1], "-n") == 0) {
        char *end = NULL;
        long asked = strtol(argv[2], &end, 10);
        runs = end != argv[2] && *end == 0 && asked >= 1 && asked <= MAX_RUNS ? (int)asked : 0;
        first = 3;
    }
    if (first >= argc || runs < 1 || runs > MAX_RUNS) {
        fprintf(stderr, "usage: startup_bench [-n runs (1..%d)] exe [args...]\n", MAX_RUNS);
        return 2;
    }
    if (!spawn_prepare(argc - first, argv + first)) {
        fprintf(stderr, "startup_bench: cannot prepare to spawn\n");
        return 1;
    }

    for (i = 0; i < WARMUP_RUNS + runs; i++) {
        u64 ns = 0;
        if (!spawn_and_wait(argv + first, &ns)) {
            fprintf(stderr, "startup_bench: '%s' failed to run or exited non-zero\n", argv[first]);
            return 1;
        }
        if (i >= WARMUP_RUNS) g_samples[i - WARMUP_RUNS] = ns;
    }

    qsort(g_samples, (usize)runs, sizeof g_samples[0], cmp_u64);
    for (i = 0; i < runs; i++) sum += g_samples[i];

    snprintf(label, sizeof label, "%s%s%s", base_name(argv[first]), first + 1 < argc ? " " : "",
             first + 1 < argc ? argv[first + 1] : "");
    {
        // Indices into the sorted samples: whole numbers on purpose.
        int median = runs / 2, p95 = (runs * 95) / 100;
        printf("%-28s n=%-5d min %7.3f  median %7.3f  mean %7.3f  p95 %7.3f  max %7.3f  (ms)\n",
               label, runs, (double)g_samples[0] / 1e6, (double)g_samples[median] / 1e6,
               (double)sum / (double)runs / 1e6, (double)g_samples[p95] / 1e6,
               (double)g_samples[runs - 1] / 1e6);
    }
    return 0;
}
