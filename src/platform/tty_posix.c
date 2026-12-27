// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/tty.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "platform/tty_internal.h"

_Static_assert(sizeof(struct termios) <= sizeof(((TtyState *)0)->storage),
               "TtyState is too small");

bool tty_is_terminal(void) {
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
}

bool tty_input_is_piped(void) {
    return !isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
}

Status tty_reopen_input(Err *err) {
    int fd;
    do {
        fd = open("/dev/tty", O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return ERR(err, CX_ERR_UNSUPPORTED, "no terminal to read keys from: %s", strerror(errno));
    if (dup2(fd, STDIN_FILENO) < 0) {
        int error = errno;
        (void)close(fd); // the failure to report is the dup2's
        return ERR(err, CX_ERR_IO, "cannot read keys from the terminal: %s", strerror(error));
    }
    (void)close(fd); // standard input is a copy of it now
    return CX_OK;
}

Status tty_raw_enter(TtyState *state, Err *err) {
    struct termios saved, raw;

    state->saved = false;
    if (!tty_is_terminal() || tcgetattr(STDIN_FILENO, &saved) != 0) {
        return ERR(err, CX_ERR_UNSUPPORTED, "standard input and output are not a terminal");
    }
    raw = saved;
    // Input arrives byte for byte: no CR to NL translation, no flow control
    // (Ctrl-S and Ctrl-Q are keys), no parity games, all eight bits.
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    // Output is sent as written: we send "\r\n" ourselves.
    raw.c_oflag &= ~(tcflag_t)OPOST;
    raw.c_cflag |= (tcflag_t)CS8;
    // No echo, no line editing, no signals from Ctrl-C or Ctrl-Z, no
    // special handling of Ctrl-V.
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    // A read returns as soon as one byte is available.
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) {
        return ERR(err, CX_ERR_IO, "cannot put the terminal into raw mode");
    }
    memcpy(state->storage, &saved, sizeof saved);
    state->saved = true;
    tty_guard_arm(state);
    return CX_OK;
}

Status tty_set_mouse(TtyState *state, bool reporting, Err *err) {
    // A POSIX terminal hands the mouse to the program that asks for reports
    // and keeps it otherwise; there is no mode of the terminal to change.
    (void)state;
    (void)reporting;
    (void)err;
    return CX_OK;
}

bool tty_can_suspend(void) {
    return true;
}

Status tty_suspend(void) {
    return raise(SIGTSTP) == 0 ? CX_OK : CX_ERR_IO;
}

void tty_platform_restore(const TtyState *state) {
    struct termios saved;
    memcpy(&saved, state->storage, sizeof saved);
    (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved); // nothing useful to do if this fails
}

void tty_platform_write_raw(const u8 *bytes, isize len) {
    // One attempt: this runs while the process is dying. write() is one of
    // the calls allowed in a signal handler.
    ssize_t ignored = write(STDOUT_FILENO, bytes, (size_t)len);
    (void)ignored;
}

Status tty_size(TtySize *out) {
    struct winsize ws;
    *out = (TtySize){0};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 || ws.ws_row == 0) {
        return CX_ERR_UNSUPPORTED;
    }
    out->columns = ws.ws_col;
    out->rows = ws.ws_row;
    return CX_OK;
}

Status tty_write(Str bytes) {
    while (bytes.len > 0) {
        ssize_t written = write(STDOUT_FILENO, bytes.ptr, (size_t)bytes.len);
        if (written < 0) {
            // Interrupted by a signal, or the terminal is momentarily full.
            if (errno == EINTR || errno == EAGAIN) continue;
            return CX_ERR_IO;
        }
        bytes.ptr += written;
        bytes.len -= written;
    }
    return CX_OK;
}

bool tty_platform_poll_interrupt(u8 *keep, isize cap, isize *io_kept) {
    struct pollfd pfd = {.fd = STDIN_FILENO, .events = POLLIN};
    isize i, kept;

    ASSERT(keep != NULL && cap >= 0 && io_kept != NULL && *io_kept >= 0 && *io_kept <= cap);
    if (*io_kept < cap && poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
        int flags = fcntl(STDIN_FILENO, F_GETFL);
        if (flags >= 0 && (flags & O_NONBLOCK) != 0) {
            ssize_t n;
            do {
                n = read(STDIN_FILENO, keep + *io_kept, (size_t)(cap - *io_kept));
            } while (n < 0 && errno == EINTR);
            if (n > 0) *io_kept += (isize)n;
        }
    }
    kept = *io_kept;
    for (i = 0; i < kept; i++) {
        isize seq_len = 0;
        if (keep[i] == 0x03) {
            seq_len = 1;
        } else if (kept - i >= 7 && memcmp(keep + i, "\x1b[99;5u", 7) == 0) {
            seq_len = 7;
        } else if (kept - i >= 10 && memcmp(keep + i, "\x1b[27;5;99~", 10) == 0) {
            seq_len = 10;
        }
        if (seq_len > 0) {
            isize tail = kept - i - seq_len;
            if (tail > 0) memmove(keep + i, keep + i + seq_len, (usize)tail);
            *io_kept = kept - seq_len;
            return true;
        }
    }
    return false;
}
