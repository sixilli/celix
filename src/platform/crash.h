// Dying well: what is done when the program is ended without meaning to
// end, by a crash (a fatal signal, an unhandled exception, abort() after a
// failed assertion) or, before the event loop watches for them, by a signal
// or console event from outside.
//
// In that order, using only what is safe at that point (in a POSIX signal
// handler: async-signal-safe calls, no allocation, no locks):
//
//   1. the terminal is put back (tty.h: the guard's exit sequence, then the
//      saved settings);
//   2. on POSIX systems the process groups of the children still running
//      are killed (process.h puts each child in one); on Windows the
//      children are in libuv's job object, which ends them with the process;
//   3. one line goes to the log file named with crash_set_log, saying what
//      ended the program;
//   4. the program ends as that signal or exception would have ended it.
//
// What is not done there: the user's modified buffers are not written. The
// handler can interrupt the main thread anywhere, in the middle of replacing
// a document's text or of the rope pool's free list, and the crash itself
// may be the sign of damaged memory; no point is known at which a walk of
// the documents would be sound. Recovery files are written on the orderly
// paths instead: a request to end (platform/shutdown.h) and a failed
// assertion on the main thread (editor/recovery.h).
#ifndef CELIX_PLATFORM_CRASH_H
#define CELIX_PLATFORM_CRASH_H

#include "base/base.h"
#include "mem/arena.h"

// Installs the handlers, once for the process; later calls do nothing.
// tty_raw_enter calls it too.
void crash_install(void);

// The file to append the crash line to, kept in `perm` (which must outlive
// the program's last chance to crash) in the form the system opens. Until
// it is called a crash is reported nowhere but the terminal.
MUST_CHECK Status crash_set_log(Arena *perm, Str path);

#endif
