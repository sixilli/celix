// PTY time-to-first-frame startup benchmark harness.
//
// Spawns a terminal editor inside a real pseudo-terminal (Windows ConPTY or
// POSIX forkpty), strips ANSI escape sequences from its output, and measures
// wall-clock time from process creation until a known text marker from the
// first rendered frame appears.
//
// Usage:
//   pty_bench [-n runs] [-w warmup] [-m marker] [--dump] -- exe [args...]
//
// Build:
//   Windows (MSVC):  cl /nologo /O2 /W4 pty_bench.c /Fe:pty_bench.exe
//   Linux:           cc -O2 -Wall -Wextra pty_bench.c -lutil -o pty_bench
//   macOS:           cc -O2 -Wall -Wextra pty_bench.c -o pty_bench

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int state; // 0=normal, 1=esc, 2=csi, 3=osc/dcs/apc/pm, 4=osc_esc
} AnsiStrip;

static size_t strip_ansi(AnsiStrip *st, const char *in, size_t n, char *out) {
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)in[i];
        switch (st->state) {
        case 0:
            if (c == 0x1b) {
                st->state = 1;
            } else {
                out[j++] = (char)c;
            }
            break;
        case 1:
            if (c == '[') {
                st->state = 2;
            } else if (c == ']' || c == 'P' || c == '_' || c == '^') {
                st->state = 3;
            } else {
                st->state = 0;
            }
            break;
        case 2: // CSI sequence ends with 0x40..0x7e
            if (c >= 0x40 && c <= 0x7e) st->state = 0;
            break;
        case 3: // OSC/DCS/APC/PM ends with BEL or ST (ESC \)
            if (c == 0x07) {
                st->state = 0;
            } else if (c == 0x1b) {
                st->state = 4;
            }
            break;
        case 4:
            st->state = 0;
            break;
        }
    }
    return j;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static double g_qpc_freq_ms;

static double now_ms(void) {
    LARGE_INTEGER li;
    QueryPerformanceCounter(&li);
    return (double)li.QuadPart / g_qpc_freq_ms;
}

static int run_once(const wchar_t *cmdline_in, const char *marker, int dump, double *out_ms) {
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
    HPCON hpc = NULL;
    LPPROC_THREAD_ATTRIBUTE_LIST attr = NULL;
    STARTUPINFOEXW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    ZeroMemory(&pi, sizeof pi);

    if (!CreatePipe(&in_r, &in_w, NULL, 0)) return 0;
    if (!CreatePipe(&out_r, &out_w, NULL, 65536)) {
        CloseHandle(in_r);
        CloseHandle(in_w);
        return 0;
    }

    COORD size = {120, 40};
    HRESULT hr = CreatePseudoConsole(size, in_r, out_w, 0, &hpc);
    CloseHandle(in_r);
    CloseHandle(out_w);
    if (FAILED(hr)) {
        CloseHandle(in_w);
        CloseHandle(out_r);
        return 0;
    }

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
    attr = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_size);
    if (!attr || !InitializeProcThreadAttributeList(attr, 1, 0, &attr_size)) {
        free(attr);
        ClosePseudoConsole(hpc);
        CloseHandle(in_w);
        CloseHandle(out_r);
        return 0;
    }
    if (!UpdateProcThreadAttribute(attr, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof hpc,
                                   NULL, NULL)) {
        DeleteProcThreadAttributeList(attr);
        free(attr);
        ClosePseudoConsole(hpc);
        CloseHandle(in_w);
        CloseHandle(out_r);
        return 0;
    }

    si.StartupInfo.cb = sizeof si;
    // With STARTF_USESTDHANDLES and NULL handles, the child attaches to the
    // ConPTY console handles instead of inheriting this harness's pipes.
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.lpAttributeList = attr;

    wchar_t cmdline[4096];
    wcsncpy_s(cmdline, 4096, cmdline_in, _TRUNCATE);

    double t0 = now_ms();
    BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT, NULL,
                             NULL, &si.StartupInfo, &pi);
    if (!ok) {
        fprintf(stderr, "pty_bench: CreateProcessW failed: %lu\n", (unsigned long)GetLastError());
        DeleteProcThreadAttributeList(attr);
        free(attr);
        ClosePseudoConsole(hpc);
        CloseHandle(in_w);
        CloseHandle(out_r);
        return 0;
    }

    char raw[16384];
    char clean[16384];
    char acc[131072];
    size_t acc_len = 0;
    AnsiStrip st = {0};
    int found = 0;
    double t1 = 0;
    size_t mlen = strlen(marker);

    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(out_r, NULL, 0, NULL, &avail, NULL)) break;
        if (avail > 0) {
            DWORD to_read = avail < sizeof raw ? avail : (DWORD)sizeof raw;
            DWORD got = 0;
            if (!ReadFile(out_r, raw, to_read, &got, NULL) || got == 0) break;
            size_t cn = strip_ansi(&st, raw, got, clean);
            if (acc_len + cn >= sizeof acc - 1) {
                size_t keep = 1024;
                if (acc_len > keep) {
                    memmove(acc, acc + acc_len - keep, keep);
                    acc_len = keep;
                }
            }
            if (acc_len + cn < sizeof acc - 1) {
                memcpy(acc + acc_len, clean, cn);
                acc_len += cn;
                acc[acc_len] = '\0';
            }
            if (mlen > 0 && strstr(acc, marker) != NULL) {
                t1 = now_ms();
                found = 1;
                break;
            }
        } else {
            if (now_ms() - t0 > 5000.0) break;
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
                if (!PeekNamedPipe(out_r, NULL, 0, NULL, &avail, NULL) || avail == 0) break;
            }
            Sleep(0);
        }
    }

    if (dump) {
        printf("=== DUMP (found=%d, %.2f ms, %zu clean bytes) ===\n", found,
               found ? (t1 - t0) : (now_ms() - t0), acc_len);
        for (size_t i = 0; i < acc_len && i < 1000; i++) {
            unsigned char c = (unsigned char)acc[i];
            if (c >= 32 && c < 127) {
                putchar(c);
            } else if (c == '\n' || c == '\r') {
                putchar(' ');
            }
        }
        printf("\n=== END DUMP ===\n");
    }

    TerminateProcess(pi.hProcess, 0);
    CloseHandle(in_w);
    CloseHandle(out_r);
    ClosePseudoConsole(hpc);
    WaitForSingleObject(pi.hProcess, 2000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    DeleteProcThreadAttributeList(attr);
    free(attr);

    if (found) {
        *out_ms = t1 - t0;
        return 1;
    }
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    g_qpc_freq_ms = (double)freq.QuadPart / 1000.0;

    int runs = 30;
    int warmup = 3;
    int dump = 0;
    char marker[256] = "NOR";
    int cmd_start = -1;

    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"-n") == 0 && i + 1 < argc) {
            runs = _wtoi(argv[++i]);
        } else if (wcscmp(argv[i], L"-w") == 0 && i + 1 < argc) {
            warmup = _wtoi(argv[++i]);
        } else if (wcscmp(argv[i], L"-m") == 0 && i + 1 < argc) {
            WideCharToMultiByte(CP_UTF8, 0, argv[++i], -1, marker, sizeof marker, NULL, NULL);
        } else if (wcscmp(argv[i], L"--dump") == 0) {
            dump = 1;
            runs = 1;
            warmup = 0;
        } else if (wcscmp(argv[i], L"--") == 0) {
            cmd_start = i + 1;
            break;
        }
    }
    if (cmd_start < 0 || cmd_start >= argc || runs < 1 || warmup < 0) {
        fprintf(stderr, "usage: pty_bench [-n runs] [-w warmup] [-m marker] [--dump] -- exe [args...]\n");
        return 2;
    }

    wchar_t cmdline[4096] = {0};
    for (int i = cmd_start; i < argc; i++) {
        if (i > cmd_start) wcscat_s(cmdline, 4096, L" ");
        wcscat_s(cmdline, 4096, L"\"");
        wcscat_s(cmdline, 4096, argv[i]);
        wcscat_s(cmdline, 4096, L"\"");
    }

    double *samples = (double *)malloc((size_t)runs * sizeof(double));
    if (!samples) return 1;
    int ok_count = 0;
    for (int i = 0; i < warmup + runs; i++) {
        double ms = 0;
        if (!run_once(cmdline, marker, dump, &ms)) {
            fprintf(stderr, "pty_bench: run %d failed to see marker '%s'\n", i, marker);
            free(samples);
            return 1;
        }
        if (i >= warmup) samples[ok_count++] = ms;
    }

    if (!dump) {
        qsort(samples, (size_t)ok_count, sizeof(double), cmp_double);
        double sum = 0;
        for (int i = 0; i < ok_count; i++) sum += samples[i];
        int med = ok_count / 2;
        int p95 = (ok_count * 95) / 100;
        printf("n=%-3d  min %7.2f  median %7.2f  mean %7.2f  p95 %7.2f  max %7.2f  (ms)\n",
               ok_count, samples[0], samples[med], sum / ok_count, samples[p95],
               samples[ok_count - 1]);
    }
    free(samples);
    return 0;
}

#else

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int run_once(char **argv, const char *marker, int dump, double *out_ms) {
    struct winsize ws = {0};
    ws.ws_col = 120;
    ws.ws_row = 40;
    int master = -1;

    double t0 = now_ms();
    pid_t pid = forkpty(&master, NULL, NULL, &ws);
    if (pid < 0) return 0;
    if (pid == 0) {
        setenv("TERM", "xterm-256color", 1);
        execvp(argv[0], argv);
        _exit(127);
    }

    char raw[16384];
    char clean[16384];
    char acc[131072];
    size_t acc_len = 0;
    AnsiStrip st = {0};
    int found = 0;
    double t1 = 0;
    size_t mlen = strlen(marker);

    for (;;) {
        double elapsed = now_ms() - t0;
        if (elapsed > 5000.0) break;
        struct pollfd pfd = {master, POLLIN, 0};
        int pr = poll(&pfd, 1, 50);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        ssize_t got = read(master, raw, sizeof raw);
        if (got <= 0) {
            if (got < 0 && errno == EINTR) continue;
            break;
        }
        size_t cn = strip_ansi(&st, raw, (size_t)got, clean);
        if (acc_len + cn >= sizeof acc - 1) {
            size_t keep = 1024;
            if (acc_len > keep) {
                memmove(acc, acc + acc_len - keep, keep);
                acc_len = keep;
            }
        }
        if (acc_len + cn < sizeof acc - 1) {
            memcpy(acc + acc_len, clean, cn);
            acc_len += cn;
            acc[acc_len] = '\0';
        }
        if (mlen > 0 && strstr(acc, marker) != NULL) {
            t1 = now_ms();
            found = 1;
            break;
        }
    }

    if (dump) {
        printf("=== DUMP (found=%d, %.2f ms, %zu clean bytes) ===\n", found,
               found ? (t1 - t0) : (now_ms() - t0), acc_len);
        for (size_t i = 0; i < acc_len && i < 1000; i++) {
            unsigned char c = (unsigned char)acc[i];
            if (c >= 32 && c < 127) {
                putchar(c);
            } else if (c == '\n' || c == '\r') {
                putchar(' ');
            }
        }
        printf("\n=== END DUMP ===\n");
    }

    kill(pid, SIGKILL);
    close(master);
    int status = 0;
    waitpid(pid, &status, 0);

    if (found) {
        *out_ms = t1 - t0;
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    int runs = 30;
    int warmup = 3;
    int dump = 0;
    const char *marker = "NOR";
    int cmd_start = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            runs = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-w") == 0 && i + 1 < argc) {
            warmup = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            marker = argv[++i];
        } else if (strcmp(argv[i], "--dump") == 0) {
            dump = 1;
            runs = 1;
            warmup = 0;
        } else if (strcmp(argv[i], "--") == 0) {
            cmd_start = i + 1;
            break;
        }
    }
    if (cmd_start < 0 || cmd_start >= argc || runs < 1 || warmup < 0) {
        fprintf(stderr, "usage: pty_bench [-n runs] [-w warmup] [-m marker] [--dump] -- exe [args...]\n");
        return 2;
    }

    double *samples = (double *)malloc((size_t)runs * sizeof(double));
    if (!samples) return 1;
    int ok_count = 0;
    for (int i = 0; i < warmup + runs; i++) {
        double ms = 0;
        if (!run_once(argv + cmd_start, marker, dump, &ms)) {
            fprintf(stderr, "pty_bench: run %d failed to see marker '%s'\n", i, marker);
            free(samples);
            return 1;
        }
        if (i >= warmup) samples[ok_count++] = ms;
    }

    if (!dump) {
        qsort(samples, (size_t)ok_count, sizeof(double), cmp_double);
        double sum = 0;
        for (int i = 0; i < ok_count; i++) sum += samples[i];
        int med = ok_count / 2;
        int p95 = (ok_count * 95) / 100;
        printf("n=%-3d  min %7.2f  median %7.2f  mean %7.2f  p95 %7.2f  max %7.2f  (ms)\n",
               ok_count, samples[0], samples[med], sum / ok_count, samples[p95],
               samples[ok_count - 1]);
    }
    free(samples);
    return 0;
}

#endif
