// For the other files of platform/ only: what is inside a Loop. Nothing
// outside platform/ may include this.
#ifndef CELIX_PLATFORM_LOOP_INTERNAL_H
#define CELIX_PLATFORM_LOOP_INTERNAL_H

#include <uv.h>

#include "mem/pool.h"
#include "platform/loop.h"
#include "port/thread.h"

struct Loop {
    uv_loop_t uv;
    // libuv handles and requests must stay at one address until their last
    // callback has run, which is after the call that ends them returns.
    // That lifetime does not nest, so they come from pools rather than an
    // arena. The pools are used by the main thread only.
    Pool timers;
    Pool jobs;
    Pool processes;
    // Guards the one thing worker threads read: whether a job has been
    // told to stop, which every job has once the loop is closing.
    Mutex job_lock;
    bool closing;
};

uv_loop_t *loop_uv(Loop *l);

// Each sets up its pool in a new loop (job.c, process.c).
void job_pool_init(Loop *l, Arena *perm);
void process_pool_init(Loop *l, Arena *perm);

// process_abandon for a process known only by its libuv handle: for
// shutting the loop down (process.c).
void process_abandon_handle(uv_handle_t *handle);

#endif
