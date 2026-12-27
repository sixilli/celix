#include "platform/tty.h"

#include <fcntl.h>
#include <io.h>

#include "core/utf8.h"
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

bool tty_input_is_piped(void) {
    DWORD mode;
    return !GetConsoleMode(console_in(), &mode) && GetConsoleMode(console_out(), &mode);
}

Status tty_reopen_input(Err *err) {
    HANDLE console = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    int fd;

    if (console == INVALID_HANDLE_VALUE) {
        return ERR(err, CX_ERR_UNSUPPORTED, "no console to read keys from");
    }
    // The C runtime's descriptor 0 is what the event loop reads, and the
    // standard handle is what the rest of this file asks the console about.
    fd = _open_osfhandle((intptr_t)console, _O_RDONLY);
    if (fd < 0) {
        CloseHandle(console);
        return ERR(err, CX_ERR_IO, "cannot read keys from the console");
    }
    if (_dup2(fd, 0) != 0) {
        _close(fd);
        return ERR(err, CX_ERR_IO, "cannot read keys from the console");
    }
    _close(fd);
    console = (HANDLE)(intptr_t)_get_osfhandle(0);
    if (!SetStdHandle(STD_INPUT_HANDLE, console)) {
        return ERR(err, CX_ERR_IO, "cannot read keys from the console");
    }
    return CX_OK;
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

Status tty_set_mouse(TtyState *state, bool reporting, Err *err) {
    TtySaved saved;
    DWORD mode;

    memcpy(&saved, state->storage, sizeof saved);
    if (!GetConsoleMode(console_in(), &mode)) {
        return ERR(err, CX_ERR_IO, "cannot read the console's input mode");
    }
    // Quick-edit takes the mouse for the console's own selection, so the
    // program is sent no mouse reports while it is on.
    mode &= ~(DWORD)ENABLE_QUICK_EDIT_MODE;
    if (!reporting) mode |= saved.input_mode & ENABLE_QUICK_EDIT_MODE;
    if (!SetConsoleMode(console_in(), mode)) {
        return ERR(err, CX_ERR_IO, "cannot set the console's input mode");
    }
    return CX_OK;
}

bool tty_can_suspend(void) {
    return false;
}

Status tty_suspend(void) {
    return CX_ERR_UNSUPPORTED;
}

void tty_platform_restore(const TtyState *state) {
    TtySaved saved;
    memcpy(&saved, state->storage, sizeof saved);
    SetConsoleMode(console_in(), saved.input_mode);
    SetConsoleMode(console_out(), saved.output_mode);
    SetConsoleCP(saved.input_codepage);
    SetConsoleOutputCP(saved.output_codepage);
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

static bool match_vt_sequence(const INPUT_RECORD *recs, DWORD got, DWORD start, const char *seq,
                              DWORD *out_end) {
    DWORD idx = start;
    DWORD last = start;
    isize pos;

    for (pos = 0; seq[pos] != '\0'; pos++) {
        if (pos > 0) {
            while (idx < got && recs[idx].EventType == KEY_EVENT &&
                   !recs[idx].Event.KeyEvent.bKeyDown) {
                idx++;
            }
        }
        if (idx >= got || recs[idx].EventType != KEY_EVENT || !recs[idx].Event.KeyEvent.bKeyDown ||
            recs[idx].Event.KeyEvent.uChar.UnicodeChar != (WCHAR)(u8)seq[pos]) {
            return false;
        }
        last = idx;
        idx++;
    }
    *out_end = last;
    return true;
}

bool tty_platform_poll_interrupt(u8 *keep, isize cap, isize *io_kept) {
    HANDLE in = console_in();
    DWORD total = 0, got = 0, i, cc_start = 0, cc_end = 0;
    INPUT_RECORD recs[64];
    bool found = false;

    ASSERT(keep != NULL && cap >= 0 && io_kept != NULL && *io_kept >= 0 && *io_kept <= cap);
    if (!GetNumberOfConsoleInputEvents(in, &total) || total == 0) return false;
    if (!PeekConsoleInputW(in, recs, (DWORD)ARRAY_COUNT(recs), &got) || got == 0) return false;

    for (i = 0; i < got; i++) {
        const KEY_EVENT_RECORD *ke;
        if (recs[i].EventType != KEY_EVENT) continue;
        ke = &recs[i].Event.KeyEvent;
        if (!ke->bKeyDown) continue;
        if (ke->uChar.UnicodeChar == 0x03 ||
            ((ke->dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0 &&
             ke->wVirtualKeyCode == 'C')) {
            cc_start = i;
            cc_end = i;
            found = true;
            break;
        }
        if (ke->uChar.UnicodeChar == 0x1b &&
            (match_vt_sequence(recs, got, i, "\x1b[99;5u", &cc_end) ||
             match_vt_sequence(recs, got, i, "\x1b[27;5;99~", &cc_end))) {
            cc_start = i;
            found = true;
            break;
        }
    }
    if (!found) return false;

    {
        INPUT_RECORD consumed[64];
        DWORD want = cc_end + 1;
        DWORD done = 0;
        DWORD keep_limit;

        while (done < want) {
            DWORD n = 0;
            if (!ReadConsoleInputW(in, consumed + done, want - done, &n) || n == 0) break;
            done += n;
        }
        keep_limit = done < cc_start ? done : cc_start;
        for (i = 0; i < keep_limit; i++) {
            const KEY_EVENT_RECORD *ke;
            WCHAR ch;
            u8 enc[UTF8_MAX_BYTES];
            isize enc_len = 0;
            WORD repeat, r;

            if (consumed[i].EventType != KEY_EVENT) continue;
            ke = &consumed[i].Event.KeyEvent;
            ch = ke->uChar.UnicodeChar;
            if (!ke->bKeyDown || ch == 0) continue;
            if (utf8_encode((u32)ch, enc, &enc_len) != CX_OK) continue;
            repeat = ke->wRepeatCount > 0 ? ke->wRepeatCount : 1;
            for (r = 0; r < repeat; r++) {
                if (*io_kept + enc_len > cap) break;
                memcpy(keep + *io_kept, enc, (usize)enc_len);
                *io_kept += enc_len;
            }
        }
    }
    return true;
}
