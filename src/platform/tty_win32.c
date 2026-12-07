#include "platform/tty.h"

#include <signal.h>
#include <stdlib.h>

#include "platform/tty_internal.h"
#include "platform/win32_internal.h"

// What tty_raw_enter saves, stored in TtyState.
typedef struct TtySaved {
    DWORD input_mode;
    DWORD output_mode;
    UINT input_codepage;
    UINT output_codepage;
} TtySaved;

_Static_assert(sizeof(TtySaved) <= sizeof(((TtyState *)0)->storage), "TtyState is too small");

static HANDLE console_in(void) {
    return GetStdHandle(STD_INPUT_HANDLE);
}

static HANDLE console_out(void) {
    return GetStdHandle(STD_OUTPUT_HANDLE);
}

bool tty_is_terminal(void) {
    DWORD mode;
    return GetConsoleMode(console_in(), &mode) && GetConsoleMode(console_out(), &mode);
}

Status tty_raw_enter(TtyState *state, Err *err) {
    TtySaved saved;
    DWORD input_mode, output_mode;

    state->saved = false;
    if (!GetConsoleMode(console_in(), &saved.input_mode) ||
        !GetConsoleMode(console_out(), &saved.output_mode)) {
        return ERR(err, CX_ERR_UNSUPPORTED, "standard input and output are not a console");
    }
    saved.input_codepage = GetConsoleCP();
    saved.output_codepage = GetConsoleOutputCP();

    // Input: no line editing, no echo, Ctrl-C as a key; keys and mouse
    // reported as escape sequences, like every other terminal.
    input_mode = saved.input_mode;
    input_mode &= ~(DWORD)(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT |
                           ENABLE_QUICK_EDIT_MODE);
    input_mode |= ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS;
    // Output: interpret escape sequences, and do not move to the next line
    // on reaching the last column.
    output_mode = saved.output_mode;
    output_mode |= ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING |
                   DISABLE_NEWLINE_AUTO_RETURN;

    if (!SetConsoleMode(console_out(), output_mode)) {
        return ERR(err, CX_ERR_UNSUPPORTED,
                   "this console does not support escape sequences (Windows 10 or later is needed)");
    }
    if (!SetConsoleMode(console_in(), input_mode)) {
        SetConsoleMode(console_out(), saved.output_mode);
        return ERR(err, CX_ERR_UNSUPPORTED, "this console does not support raw escape-sequence input");
    }
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);

    memcpy(state->storage, &saved, sizeof saved);
    state->saved = true;
    tty_guard_arm(state);
    return CX_OK;
}

void tty_platform_restore(const TtyState *state) {
    TtySaved saved;
    memcpy(&saved, state->storage, sizeof saved);
    SetConsoleMode(console_in(), saved.input_mode);
    SetConsoleMode(console_out(), saved.output_mode);
    SetConsoleCP(saved.input_codepage);
    SetConsoleOutputCP(saved.output_codepage);
}

void tty_raw_leave(TtyState *state) {
    if (!state->saved) return;
    tty_guard_disarm();
    tty_platform_restore(state);
    state->saved = false;
}

Status tty_size(TtySize *out) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    *out = (TtySize){0};
    if (!GetConsoleScreenBufferInfo(console_out(), &info)) return CX_ERR_UNSUPPORTED;
    // The window, not the scroll-back buffer behind it.
    out->columns = info.srWindow.Right - info.srWindow.Left + 1;
    out->rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    return CX_OK;
}

Status tty_write(Str bytes) {
    HANDLE out = console_out();
    while (bytes.len > 0) {
        DWORD chunk = bytes.len > 0x10000000 ? 0x10000000U : (DWORD)bytes.len;
        DWORD written = 0;
        if (!WriteFile(out, bytes.ptr, chunk, &written, NULL) || written == 0) return CX_ERR_IO;
        bytes.ptr += written;
        bytes.len -= (isize)written;
    }
    return CX_OK;
}

void tty_platform_write_raw(const u8 *bytes, isize len) {
    DWORD written = 0;
    // One attempt: this runs while the process is dying.
    WriteFile(console_out(), bytes, (DWORD)len, &written, NULL);
}

// --- Dying with the terminal put back ----------------------------------------

// A crash: an access violation, a divide by zero, a stack overflow.
static LONG WINAPI on_unhandled_exception(EXCEPTION_POINTERS *info) {
    (void)info;
    tty_emergency_restore();
    return EXCEPTION_CONTINUE_SEARCH; // then die in the usual way
}

// The console window closing, the user logging off, Ctrl-Break. Windows
// calls this on a thread of its own.
static BOOL WINAPI on_console_event(DWORD event) {
    (void)event;
    tty_emergency_restore();
    return FALSE; // let the default handling end the process
}

// abort(), which is how a failed assertion ends.
static void on_abort(int signal_number) {
    (void)signal_number;
    tty_emergency_restore();
}

void tty_platform_install_handlers(void) {
    SetUnhandledExceptionFilter(on_unhandled_exception);
    SetConsoleCtrlHandler(on_console_event, TRUE);
    if (signal(SIGABRT, on_abort) == SIG_ERR) {
        // Then a failed assertion leaves the terminal as it was; nothing
        // else can be done about that here.
    }
    // No "abort() has been called" dialog box, and no error-reporting
    // pop-up: this is a terminal program.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
}
