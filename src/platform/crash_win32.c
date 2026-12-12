#include "platform/crash.h"

#include <signal.h>
#include <stdlib.h>

#include "base/atomic.h"
#include "core/log.h"
#include "core/number.h"
#include "core/path.h"
#include "platform/crash_internal.h"
#include "platform/file.h"
#include "platform/tty.h"
#include "platform/win32_internal.h"

// Process-wide by nature: a crash handler has no argument through which to
// be handed anything. `log_path` is written by the main thread before
// `log_ready` says it may be read.
static struct {
    AtomicI32 installed;
    AtomicI32 log_ready;
    AtomicI32 shutdown_watched;
    const wchar_t *log_path;
} g_crash;

// Appends the line for `message` to the log, if one was named. Plain
// system calls, no allocation: it may run on a thread the crash has left
// with a damaged heap.
static void report(const u8 *message, isize len) {
    u8 line[LOG_LINE_MAX];
    FILETIME now;
    HANDLE file;
    DWORD written = 0;
    i64 ms;
    if (!atomic_i32_load(&g_crash.log_ready)) return;
    // FILETIME counts 100 ns units from 1601-01-01, 11644473600 s before 1970.
    GetSystemTimePreciseAsFileTime(&now);
    ms = (i64)((((u64)now.dwHighDateTime << 32) | now.dwLowDateTime) / 10000) - 11644473600000LL;
    len = log_format_line(line, ms, LOG_ERROR, (Str){message, len});
    file = CreateFileW(g_crash.log_path, FILE_APPEND_DATA,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    WriteFile(file, line, (DWORD)len, &written, NULL); // nothing more can be done if it fails
    CloseHandle(file);
}

// A crash: an access violation, a divide by zero, a stack overflow (if
// there is stack enough left to get here).
static LONG WINAPI on_unhandled_exception(EXCEPTION_POINTERS *info) {
    u8 message[64], digits[NUMBER_FORMAT_MAX];
    isize n = number_format_u64((u32)info->ExceptionRecord->ExceptionCode, 16, true, digits);
    tty_emergency_restore();
    memcpy(message, "crashed: exception 0x", 21);
    memcpy(message + 21, digits, (usize)n);
    report(message, 21 + n);
    return EXCEPTION_CONTINUE_SEARCH; // then die in the usual way
}

// The console window closing, the user logging off, Ctrl-Break. Windows
// calls this on a thread of its own. While platform/shutdown.h watches, the
// events libuv passes to the loop are left to it, wherever its handler is
// in the chain: it returns TRUE for them when it is asked first, and is
// asked next when this returns FALSE.
static BOOL WINAPI on_console_event(DWORD event) {
    static const char *const NAMES[] = {
        [CTRL_C_EVENT] = "Ctrl-C",
        [CTRL_BREAK_EVENT] = "Ctrl-Break",
        [CTRL_CLOSE_EVENT] = "the console window closing",
        [CTRL_LOGOFF_EVENT] = "the user logging off",
        [CTRL_SHUTDOWN_EVENT] = "the system shutting down",
    };
    u8 message[96];
    const char *name =
        event < ARRAY_COUNT(NAMES) && NAMES[event] ? NAMES[event] : "a console event";
    isize len, n;
    bool for_the_loop =
        event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT || event == CTRL_CLOSE_EVENT;
    if (for_the_loop && atomic_i32_load(&g_crash.shutdown_watched)) return FALSE;
    tty_emergency_restore();
    memcpy(message, "ended by ", 9);
    len = 9;
    for (n = 0; name[n] != 0 && len < (isize)sizeof message; n++) message[len++] = (u8)name[n];
    report(message, len);
    return FALSE; // let the default handling end the process
}

// abort(), which is how a failed assertion ends.
static void on_abort(int signal_number) {
    static const char MESSAGE[] = "ended by abort()";
    (void)signal_number;
    tty_emergency_restore();
    report((const u8 *)MESSAGE, (isize)sizeof MESSAGE - 1);
}

void crash_install(void) {
    if (atomic_i32_exchange(&g_crash.installed, 1) != 0) return;
    SetUnhandledExceptionFilter(on_unhandled_exception);
    SetConsoleCtrlHandler(on_console_event, TRUE);
    signal(SIGABRT, on_abort);
    // No "abort() has been called" dialog box, no error-reporting pop-up,
    // and no "has stopped working" box after a crash: this is a terminal
    // program, and a box would hold the process (and its console) open.
    // The error mode is inherited by the programs it starts.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(GetErrorMode() | SEM_NOGPFAULTERRORBOX);
}

void crash_shutdown_watched(bool watched) {
    atomic_i32_store(&g_crash.shutdown_watched, watched ? 1 : 0);
}

Status crash_set_log(Arena *perm, Str path) {
    ArenaMark mark = arena_mark(perm);
    Str dir = path_dir(path);
    wchar_t *native;
    Status st = dir.len > 0 ? dir_create_all(perm, dir) : CX_OK;
    arena_rewind(mark);
    TRY(st);
    TRY(win32_wide_path(perm, path, &native));
    atomic_i32_store(&g_crash.log_ready, 0);
    g_crash.log_path = native;
    atomic_i32_store(&g_crash.log_ready, 1);
    return CX_OK;
}
