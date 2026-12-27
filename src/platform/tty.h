// The controlling terminal: its mode, its size, writing to it and reading
// from it.
//
// Two halves, because of the startup sequence (see README, Performance):
//
//   - Mode, size and writing are direct operating-system calls. They work
//     before the event loop exists, so the first frame can be drawn without
//     waiting for it.
//   - Reading goes through the event loop and so becomes available a few
//     milliseconds later.
//
// Nothing here interprets what is read or written: bytes in, bytes out.
#ifndef CELIX_PLATFORM_TTY_H
#define CELIX_PLATFORM_TTY_H

#include "base/base.h"
#include "mem/arena.h"
#include "platform/loop.h"

// --- Direct ------------------------------------------------------------------

// True if both standard input and standard output are a terminal.
bool tty_is_terminal(void);

// True if standard output is a terminal and standard input is not: the
// program was handed text to edit, as `cmd | celix` does.
bool tty_input_is_piped(void);

// Makes standard input the terminal again, so that keys can be read from
// it after what was piped in has been taken: the controlling terminal
// (/dev/tty) on POSIX systems, the console (CONIN$) on Windows. What
// standard input was is closed. CX_ERR_UNSUPPORTED if there is no
// terminal to open, and then standard input is as it was.
MUST_CHECK Status tty_reopen_input(Err *err);

// The terminal's settings as they were found, for putting back.
typedef struct TtyState {
    u64 storage[16];
    bool saved;
} TtyState;

// Switches the terminal to raw mode: keys are delivered as they are
// pressed, unechoed and uninterpreted (Ctrl-C included), escape sequences
// are honoured on output, and text is UTF-8 in both directions.
// CX_ERR_UNSUPPORTED if there is no terminal.
MUST_CHECK Status tty_raw_enter(TtyState *state, Err *err);
// Puts the settings back. Does nothing if `state` was never entered.
void tty_raw_leave(TtyState *state);
// Tells the terminal's mode whether the program is to be sent mouse reports
// (the escape sequences that ask for them are the screen's). On Windows the
// console's own selection (quick-edit mode) would take the mouse away, so
// tty_raw_enter switches it off and this puts it back as it was found when
// `reporting` is false; with it true it stays off. Call it after
// tty_raw_enter; the settings put back by tty_raw_leave, or if the program
// dies, are those from before either. Does nothing on POSIX systems.
MUST_CHECK Status tty_set_mouse(TtyState *state, bool reporting, Err *err);

// --- Suspending ----------------------------------------------------------------

// Whether tty_suspend can do anything here: not on Windows, which has no job
// control.
bool tty_can_suspend(void);

// Stops the process, as a shell's Ctrl-Z would, and returns when it is
// continued (`fg`). The caller puts the terminal back as it found it first
// (tty_raw_leave) and sets it up again afterwards: nothing is done to it
// here. CX_ERR_UNSUPPORTED, doing nothing, where tty_can_suspend is false;
// CX_ERR_IO if the signal could not be sent.
MUST_CHECK Status tty_suspend(void);

// --- If the program dies -------------------------------------------------------
//
// From tty_raw_enter until tty_raw_leave the terminal is guarded: if the
// program ends abnormally (a crash, a failed assertion, a kill signal, the
// terminal window being closed) the terminal's settings are put back first,
// so the user is not left with a shell that does not echo. The handlers
// are platform/crash.h's, installed by tty_raw_enter.

#define TTY_EXIT_SEQUENCE_MAX 256

// Bytes to send to the terminal before its settings are put back in that
// case: whatever undoes what the program switched on (the alternate
// screen, mouse reporting). Copied. An empty string clears it.
// CX_ERR_OVERFLOW if longer than TTY_EXIT_SEQUENCE_MAX.
MUST_CHECK Status tty_set_exit_sequence(Str bytes);

// Does now what the guard would do, once: for code about to end the
// process on purpose. Does nothing if the terminal is not in raw mode.
void tty_emergency_restore(void);

typedef struct TtySize {
    i32 columns;
    i32 rows;
} TtySize;

MUST_CHECK Status tty_size(TtySize *out);

// Writes all of `bytes` to the terminal, waiting if it cannot take them at
// once. A frame is written with one call so that it arrives in one piece.
MUST_CHECK Status tty_write(Str bytes);

// --- Through the event loop ------------------------------------------------------

typedef struct TtyInput TtyInput;

// Called on the main thread with bytes as they arrive. `bytes` is valid
// only during the call.
typedef void (*TtyInputFn)(void *user, Str bytes);
// Called when the terminal has been resized; ask tty_size for the new size.
typedef void (*TtyResizeFn)(void *user);

// Called once, when input has ended or failed to be read: the terminal has
// gone away without a hangup signal. Nothing more is delivered after it.
typedef void (*TtyEndFn)(void *user);

// Starts delivering input and resize notices. The terminal must already be
// in raw mode. `on_resize` may be NULL.
MUST_CHECK Status tty_input_start(Loop *l, Arena *perm, TtyInputFn on_input,
                                  TtyResizeFn on_resize, TtyEndFn on_end, void *user,
                                  TtyInput **out, Err *err);
// Stops them. The loop must still be alive.
void tty_input_stop(TtyInput *t);

// Non-blocking check for a pending Ctrl-C in raw terminal input while the
// event loop is blocked on the main thread. Consumes the Ctrl-C if found,
// preserving any other input bytes for tty_input_drain_kept.
bool tty_input_poll_interrupt(TtyInput *t);
void tty_input_drain_kept(TtyInput *t);

#endif
