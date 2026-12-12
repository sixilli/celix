// Shared by the files of platform/ that implement crash.h and shutdown.h.
#ifndef CELIX_PLATFORM_CRASH_INTERNAL_H
#define CELIX_PLATFORM_CRASH_INTERNAL_H

#include "base/base.h"

// Windows only. While `watched`, the console events libuv hands to the loop
// as signals (Ctrl-C, Ctrl-Break, the window closing) are left to it, for an
// orderly end; otherwise the crash handler restores the terminal and lets
// the process end. POSIX needs nothing of the kind: libuv's handler for a
// signal takes the place of the crash handler's while it is watched.
void crash_shutdown_watched(bool watched);

// POSIX only. Puts the crash handler back on the signals it covers, once
// installed (crash_install): libuv gives a signal its default action again
// when the last watch on it closes, which would end the process with the
// terminal as it is. Called as the watch for shutdown signals stops.
void crash_signals_restore(void);

#endif
