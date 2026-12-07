// Shared by the files of platform/ that implement tty.h.
//
// The emergency restore: between tty_raw_enter and tty_raw_leave, the saved
// terminal settings and an exit sequence are kept where a crash handler can
// reach them. tty_guard.c owns that state; the per-platform files install
// the handlers and do the actual writing and restoring.
#ifndef CELIX_PLATFORM_TTY_INTERNAL_H
#define CELIX_PLATFORM_TTY_INTERNAL_H

#include "platform/tty.h"

// Called by tty_raw_enter and tty_raw_leave.
void tty_guard_arm(const TtyState *saved);
void tty_guard_disarm(void);

// Provided by the platform file. Both must be safe to call from a signal
// handler or from another thread: no allocation, no locks, no stdio.
void tty_platform_write_raw(const u8 *bytes, isize len);
void tty_platform_restore(const TtyState *state);
// Installs the handlers that call tty_emergency_restore. Called once.
void tty_platform_install_handlers(void);

#endif
