// The watchdog: a thread that notices when the main thread has stopped
// coming back to the event loop (a long computation, a deadlock, a wait
// that never ends) and says so in the log, so that a frozen session leaves
// a trace of when it froze.
//
// It touches nothing of the editor's. A timer on the loop advances one
// atomic counter (base/atomic.h), on the main thread; the watchdog reads it
// every quarter of `stall_ms`, and when it has not moved for `stall_ms`
// writes one line, and another when it moves again.
//
// The log is the main thread's (core/log keeps its lines in memory and the
// editor appends them to the file). The watchdog does not go through it: it
// opens the log file itself, to append (platform/file.h, FILE_APPEND), and
// writes each line, formatted as core/log formats them, with one call. Two
// handles appending to one file each land their writes whole at its end, so
// the two never mix within a line; the watchdog's lines may come before
// lines the main thread logged earlier and has not flushed yet.
#ifndef CELIX_PLATFORM_WATCHDOG_H
#define CELIX_PLATFORM_WATCHDOG_H

#include "base/base.h"
#include "mem/arena.h"
#include "platform/loop.h"

typedef struct Watchdog Watchdog;

// Starts the thread and the timer. `log_path` is copied. Start it after the
// first frame, just before the loop runs: until then the loop does not turn.
// Its timer keeps loop_run going while it watches.
MUST_CHECK Status watchdog_start(Loop *l, Arena *perm, Str log_path, u32 stall_ms,
                                 Watchdog **out, Err *err);
// Stops the thread, waiting for it, and the timer. Call it before
// loop_destroy.
void watchdog_stop(Watchdog *w);

#endif
