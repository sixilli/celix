// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/crash.h"

#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include "base/atomic.h"
#include "core/log.h"
#include "core/number.h"
#include "core/path.h"
#include "core/str.h"
#include "platform/crash_internal.h"
#include "platform/file.h"
#include "platform/process_internal.h"
#include "platform/tty.h"

// Big enough for the handler below, whose largest local is one log line.
#define CRASH_ALT_STACK_BYTES KB(64)

// Process-wide by nature: a signal handler has no argument through which to
// be handed anything. `log_path` is written by the main thread before
// `log_ready` says it may be read; the stack is the kernel's to use.
static struct {
    AtomicI32 installed;
    AtomicI32 log_ready;
    const char *log_path;
    _Alignas(CX_MAX_ALIGN) u8 alt_stack[CRASH_ALT_STACK_BYTES];
} g_crash;

static const struct {
    int number;
    const char *name;
} FATAL_SIGNALS[] = {
    {SIGSEGV, "SIGSEGV"}, {SIGBUS, "SIGBUS"},   {SIGFPE, "SIGFPE"}, {SIGILL, "SIGILL"},
    {SIGABRT, "SIGABRT"}, {SIGTERM, "SIGTERM"}, {SIGHUP, "SIGHUP"}, {SIGQUIT, "SIGQUIT"},
    {SIGINT, "SIGINT"},
};

// Everything here is async-signal-safe: write, open, close, kill,
// clock_gettime and raise are on POSIX's list, and the core/ functions
// used only compute into the buffers they are given. The handler is
// removed as it runs (SA_RESETHAND), so raising the signal again, which
// takes effect when the handler returns, gives it its usual effect; a
// second crash inside the handler does the same.
static void on_fatal_signal(int signal_number) {
    static const char HEAD[] = "ended by signal ";
    u8 message[96], line[LOG_LINE_MAX], digits[NUMBER_FORMAT_MAX];
    const char *name = "?";
    isize len = 0, n;
    usize i;
    int failed;

    tty_emergency_restore();
    process_tree_kill_all();
    if (atomic_i32_load(&g_crash.log_ready)) {
        struct timespec now;
        int fd;
        for (i = 0; i < ARRAY_COUNT(FATAL_SIGNALS); i++) {
            if (FATAL_SIGNALS[i].number == signal_number) name = FATAL_SIGNALS[i].name;
        }
        memcpy(message, HEAD, sizeof HEAD - 1);
        len = (isize)sizeof HEAD - 1;
        n = number_format_i64(signal_number, digits);
        memcpy(message + len, digits, (usize)n);
        len += n;
        message[len++] = ' ';
        message[len++] = '(';
        for (n = 0; name[n] != 0 && len < (isize)sizeof message - 1; n++) {
            message[len++] = (u8)name[n];
        }
        message[len++] = ')';
        if (clock_gettime(CLOCK_REALTIME, &now) != 0) now = (struct timespec){0};
        len = log_format_line(line, (i64)now.tv_sec * 1000 + (i64)now.tv_nsec / 1000000, LOG_ERROR,
                              (Str){message, len});
        fd = open(g_crash.log_path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0) {
            ssize_t written = write(fd, line, (size_t)len);
            (void)written; // nothing more can be done about a failure here
            (void)close(fd);
        }
    }
    failed = raise(signal_number);
    (void)failed;
}

void crash_signals_restore(void) {
    usize i;
    if (atomic_i32_load(&g_crash.installed) == 0) return;
    for (i = 0; i < ARRAY_COUNT(FATAL_SIGNALS); i++) {
        struct sigaction action;
        memset(&action, 0, sizeof action);
        action.sa_handler = on_fatal_signal;
        sigemptyset(&action.sa_mask);
        action.sa_flags = (int)(SA_RESETHAND | SA_ONSTACK);
        (void)sigaction(FATAL_SIGNALS[i].number, &action, NULL); // best effort
    }
}

void crash_install(void) {
    stack_t alt;
    if (atomic_i32_exchange(&g_crash.installed, 1) != 0) return;
    // A stack of its own, so that a crash from running out of stack can
    // still be handled; the main thread's only, which is the one that
    // recurses through parsers and the like.
    memset(&alt, 0, sizeof alt);
    alt.ss_sp = g_crash.alt_stack;
    alt.ss_size = sizeof g_crash.alt_stack;
    (void)sigaltstack(&alt, NULL); // without it the handler still runs on the usual stack
    crash_signals_restore();
}

Status crash_set_log(Arena *perm, Str path) {
    ArenaMark mark = arena_mark(perm);
    Str dir = path_dir(path);
    char *native;
    Status st = dir.len > 0 ? dir_create_all(perm, dir) : CX_OK;
    arena_rewind(mark);
    TRY(st);
    TRY(str_to_cstr(perm, path, &native));
    atomic_i32_store(&g_crash.log_ready, 0);
    g_crash.log_path = native;
    atomic_i32_store(&g_crash.log_ready, 1);
    return CX_OK;
}
