#include "platform/shutdown.h"

#include <signal.h>
#include <uv.h>

#include "platform/crash_internal.h"
#include "platform/loop_internal.h"
#include "platform/uv_status.h"

// The signals watched, with their names. libuv's headers give SIGHUP a
// number on Windows, where the C library has none.
static const struct {
    int number;
    const char *name;
} SHUTDOWN_SIGNALS[] = {
#ifdef _WIN32
    {SIGHUP, "SIGHUP"}, {SIGBREAK, "SIGBREAK"}, {SIGINT, "SIGINT"},
#else
    {SIGTERM, "SIGTERM"}, {SIGHUP, "SIGHUP"}, {SIGINT, "SIGINT"},
#endif
};

#define SHUTDOWN_SIGNAL_COUNT ARRAY_COUNT(SHUTDOWN_SIGNALS)

struct ShutdownWatch {
    uv_signal_t handles[SHUTDOWN_SIGNAL_COUNT];
    usize started; // the first `started` handles are open
    ShutdownFn fn;
    void *user;
};

static void signal_cb(uv_signal_t *handle, int signum) {
    ShutdownWatch *w = handle->data;
    usize i;
    for (i = 0; i < SHUTDOWN_SIGNAL_COUNT; i++) {
        if (SHUTDOWN_SIGNALS[i].number == signum) w->fn(w->user, signum, SHUTDOWN_SIGNALS[i].name);
    }
}

Status shutdown_watch_start(Loop *l, Arena *perm, ShutdownFn fn, void *user, ShutdownWatch **out,
                            Err *err) {
    ShutdownWatch *w = ARENA_NEW(perm, ShutdownWatch);
    *out = NULL;
    if (!w) return ERR(err, CX_ERR_OOM, "cannot allocate the watch for signals to end");
    w->fn = fn;
    w->user = user;
    for (w->started = 0; w->started < SHUTDOWN_SIGNAL_COUNT; w->started++) {
        uv_signal_t *h = &w->handles[w->started];
        int rc = uv_signal_init(&l->uv, h);
        if (rc < 0) {
            shutdown_watch_stop(w);
            return uv_fail(err, rc, "cannot watch for signals to end");
        }
        h->data = w;
        rc = uv_signal_start(h, signal_cb, SHUTDOWN_SIGNALS[w->started].number);
        if (rc < 0) {
            uv_close((uv_handle_t *)h, NULL);
            shutdown_watch_stop(w);
            return uv_fail(err, rc, "cannot watch for signals to end");
        }
        uv_unref((uv_handle_t *)h);
    }
#ifdef _WIN32
    crash_shutdown_watched(true);
#endif
    *out = w;
    return CX_OK;
}

void shutdown_watch_stop(ShutdownWatch *w) {
    usize i;
#ifdef _WIN32
    crash_shutdown_watched(false);
#endif
    // The memory is in an arena and outlives the close callbacks.
    for (i = 0; i < w->started; i++) {
        uv_handle_t *h = (uv_handle_t *)&w->handles[i];
        if (!uv_is_closing(h)) uv_close(h, NULL);
    }
    w->started = 0;
#ifndef _WIN32
    crash_signals_restore();
#endif
}
