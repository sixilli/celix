#include "platform/tty.h"

#include "test.h"

// The test suite normally runs with its output captured, so there is no
// terminal to exercise. What can be checked is that the absence of one is
// reported cleanly. With a real terminal attached, only the calls that
// change nothing are made; tools/key_probe.c is the hands-on test.
void test_tty(void) {
    TtyState state = {0};
    TtySize size;
    Err err = {0};

    // Leaving a mode that was never entered does nothing.
    tty_raw_leave(&state);
    CHECK(!state.saved);

    if (!tty_is_terminal()) {
        CHECK(tty_raw_enter(&state, &err) == CX_ERR_UNSUPPORTED);
        CHECK(!state.saved);
        CHECK(err.code == CX_ERR_UNSUPPORTED && err.msg[0] != 0);
        tty_raw_leave(&state);
    } else {
        CHECK(tty_size(&size) == CX_OK);
        CHECK(size.columns > 0 && size.rows > 0);
    }
    // Writing nothing always succeeds.
    CHECK(tty_write((Str){0}) == CX_OK);

    // The emergency restore does nothing when the terminal is not in raw
    // mode, however often it is asked; and the exit sequence has a size
    // limit that is reported rather than overrun.
    {
        u8 long_sequence[TTY_EXIT_SEQUENCE_MAX + 1];
        memset(long_sequence, 'x', sizeof long_sequence);
        tty_emergency_restore();
        tty_emergency_restore();
        CHECK(tty_set_exit_sequence(S("\x1B[?1049l")) == CX_OK);
        CHECK(tty_set_exit_sequence((Str){long_sequence, TTY_EXIT_SEQUENCE_MAX}) == CX_OK);
        CHECK(tty_set_exit_sequence((Str){long_sequence, TTY_EXIT_SEQUENCE_MAX + 1}) ==
              CX_ERR_OVERFLOW);
        CHECK(tty_set_exit_sequence((Str){0}) == CX_OK);
        tty_emergency_restore(); // still nothing to restore: nothing is written
    }
}
