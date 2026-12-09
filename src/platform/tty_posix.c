// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/tty.h"

#include <errno.h>
#include <fcntl.h>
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

// --- Dying with the terminal put back ----------------------------------------

// Crashes, abort() (a failed assertion), and the signals that end a
// process from outside. The handler is removed as it runs (SA_RESETHAND),
// so raising the signal again gives it its usual effect.
static void on_fatal_signal(int signal_number) {
    tty_emergency_restore();
    // Nothing can be done in a signal handler if this fails.
    int failed = raise(signal_number);
    (void)failed;
}

void tty_platform_install_handlers(void) {
    static const int SIGNALS[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT,
                                  SIGTERM, SIGHUP, SIGQUIT, SIGINT};
    usize i;
    for (i = 0; i < ARRAY_COUNT(SIGNALS); i++) {
        struct sigaction action;
        memset(&action, 0, sizeof action);
        action.sa_handler = on_fatal_signal;
        sigemptyset(&action.sa_mask);
        action.sa_flags = (int)SA_RESETHAND;
        (void)sigaction(SIGNALS[i], &action, NULL); // best effort
    }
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
