// The event loop: the one place the main thread waits.
//
// Everything that happens in the editor happens in a callback run by this
// loop, on the main thread: input arriving, a timer firing, a child process
// producing output, a background job finishing. Callbacks must return
// promptly; anything slow belongs in a job.
//
// The loop wraps libuv. No libuv type appears above platform/.
#ifndef CELIX_PLATFORM_LOOP_H
#define CELIX_PLATFORM_LOOP_H

#include "base/base.h"
#include "mem/arena.h"
#include "port/thread.h"

typedef struct Loop Loop;

// --- Warm-up -----------------------------------------------------------------
//
// The first use of the event-loop library in a process does one-time setup
// that takes several milliseconds on Windows (networking, mostly). To keep
// that off the path to the first frame, start it on another thread as early
// as possible and collect it just before creating the loop:
//
//   LoopWarmup warmup;
//   loop_warmup_start(&warmup);      // returns immediately
//   ... load the file, draw the first frame: no loop needed ...
//   loop_warmup_finish(&warmup);     // waits only if it is still running
//   loop_create(...);
//
// Nothing between the two calls may use the loop or anything built on it.
typedef struct LoopWarmup {
    Thread thread;
    bool started;
} LoopWarmup;

// Best effort: if the thread cannot be started, the setup simply happens
// later, inside loop_create.
void loop_warmup_start(LoopWarmup *w);
// Call before loop_create. Harmless to call twice. A process that never
// needs the loop may exit without calling it; the thread ends with the
// process.
void loop_warmup_finish(LoopWarmup *w);

// The loop and everything it allocates live in `perm`.
MUST_CHECK Status loop_create(Arena *perm, Loop **out, Err *err);

// Stops all timers, kills child processes, tells jobs to stop and waits
// for them, and releases the loop's OS resources. Jobs get their `done`
// call, as cancelled; processes get no further calls. Call once the loop
// is no longer running.
void loop_destroy(Loop *l);

// Runs until loop_stop is called or there is nothing left to wait for
// (no timer, no job, no child process, no input).
MUST_CHECK Status loop_run(Loop *l);
// Waits for one thing to happen, runs its callbacks, and returns: for
// code that must wait for something of its own to finish (jobs it has
// cancelled, at teardown). Returns at once if there is nothing to wait for.
void loop_turn(Loop *l);
// Makes loop_run return once the current callback finishes.
void loop_stop(Loop *l);

// Milliseconds on the loop's monotonic clock, as of the current iteration.
// Use this, not the wall clock, for anything measured in the loop.
u64 loop_now_ms(const Loop *l);

// --- Timers ----------------------------------------------------------------

typedef struct LoopTimer LoopTimer;
typedef void (*LoopTimerFn)(void *user);

// Calls `fn(user)` after `delay_ms`, then every `repeat_ms` if that is not
// zero. The timer stays valid until loop_timer_cancel, including after a
// one-shot timer has fired.
MUST_CHECK Status loop_timer_start(Loop *l, u64 delay_ms, u64 repeat_ms, LoopTimerFn fn,
                                   void *user, LoopTimer **out, Err *err);
// Stops the timer and frees it. `fn` will not be called again. Safe to call
// from inside `fn`. The pointer must not be used afterwards.
void loop_timer_cancel(LoopTimer *t);

// Calls `fn(user)` once, on the next turn of the loop, and cleans up after
// itself. For work that must not run inside the current callback.
MUST_CHECK Status loop_defer(Loop *l, LoopTimerFn fn, void *user, Err *err);

// Timers currently allocated, for leak checks.
isize loop_live_timers(const Loop *l);

#endif
