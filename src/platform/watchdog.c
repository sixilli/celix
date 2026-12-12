#include "platform/watchdog.h"

#include <stdio.h>

#include "base/atomic.h"
#include "core/log.h"
#include "core/str.h"
#include "platform/file.h"
#include "port/clock.h"
#include "port/thread.h"

// After platform/file.h: windows.h, which it brings in, has macros named as
// some of FileMode's values.
#include <uv.h>

#define NS_PER_MS 1000000ULL

struct Watchdog {
    LoopTimer *beat_timer;
    AtomicI32 beat; // advanced by the main thread, read by the watchdog's
    u64 stall_ns;
    u64 check_ns;
    Thread thread;
    // `stopping` is read and written under `lock`; `wake` tells the thread
    // to look at it.
    uv_mutex_t lock;
    uv_cond_t wake;
    bool stopping;
    // The thread's own: the log's path, and what opening the file needs.
    Arena arena;
    Str log_path;
};

static void on_beat(void *user) {
    Watchdog *w = user;
    atomic_i32_inc(&w->beat);
}

// Appends one line to the log, at the level and in the form core/log gives
// its own. A failure is let go: the watchdog has nowhere else to say it.
static void watchdog_log(Watchdog *w, LogLevel level, const char *what, u64 ms) {
    char message[128];
    u8 line[LOG_LINE_MAX];
    ArenaMark mark = arena_mark(&w->arena);
    File file = {0};
    int n = snprintf(message, sizeof message, "%s %llu ms", what, (unsigned long long)ms);
    isize len = log_format_line(line, clock_unix_ms(), level,
                                (Str){(const u8 *)message, n < 0 ? 0 : (isize)n});
    if (file_open(&w->arena, w->log_path, FILE_APPEND, &file, NULL) == CX_OK) {
        Status written = file_write(&file, (Str){line, len});
        (void)written; // see above
        file_close(&file);
    }
    arena_rewind(mark);
}

static void watch(void *arg) {
    Watchdog *w = arg;
    i32 last = atomic_i32_load(&w->beat);
    u64 since = clock_now_ns(), checked = since;
    bool reported = false;

    uv_mutex_lock(&w->lock);
    while (!w->stopping) {
        u64 now;
        i32 beat;
        // A spurious or early wake is only an early look.
        (void)uv_cond_timedwait(&w->wake, &w->lock, w->check_ns);
        if (w->stopping) break;
        uv_mutex_unlock(&w->lock);
        now = clock_now_ns();
        beat = atomic_i32_load(&w->beat);
        if (now - checked > 2 * w->check_ns) {
            // This thread was held up as much as the main one: the whole
            // process was stopped (suspended with Ctrl-Z) or the machine
            // slept. That is no stall of the loop.
            since = now;
        }
        checked = now;
        if (beat != last) {
            if (reported) {
                watchdog_log(w, LOG_WARN, "the main loop turned again after",
                             (now - since) / NS_PER_MS);
            }
            last = beat;
            since = now;
            reported = false;
        } else if (!reported && now - since >= w->stall_ns) {
            watchdog_log(w, LOG_ERROR, "the main loop has not turned for",
                         (now - since) / NS_PER_MS);
            reported = true;
        }
        uv_mutex_lock(&w->lock);
    }
    uv_mutex_unlock(&w->lock);
}

Status watchdog_start(Loop *l, Arena *perm, Str log_path, u32 stall_ms, Watchdog **out,
                      Err *err) {
    Watchdog *w = ARENA_NEW(perm, Watchdog);
    u64 check_ms = stall_ms / 4 > 0 ? stall_ms / 4 : 1;
    Status st;

    *out = NULL;
    if (!w) return ERR(err, CX_ERR_OOM, "cannot allocate the watchdog");
    w->stall_ns = (u64)stall_ms * NS_PER_MS;
    w->check_ns = check_ms * NS_PER_MS;
    st = arena_init(&w->arena, MB(1));
    if (st == CX_OK) st = str_copy(&w->arena, log_path, &w->log_path);
    if (st != CX_OK) {
        if (w->arena.base) arena_destroy(&w->arena);
        return ERR(err, st, "cannot set up the watchdog: %s", status_name(st));
    }
    if (uv_mutex_init(&w->lock) != 0) {
        arena_destroy(&w->arena);
        return ERR(err, CX_ERR_OOM, "cannot set up the watchdog: no mutex");
    }
    if (uv_cond_init(&w->wake) != 0) {
        uv_mutex_destroy(&w->lock);
        arena_destroy(&w->arena);
        return ERR(err, CX_ERR_OOM, "cannot set up the watchdog: no condition variable");
    }
    st = loop_timer_start(l, check_ms, check_ms, on_beat, w, &w->beat_timer, err);
    if (st == CX_OK) {
        st = thread_start(&w->thread, watch, w);
        if (st != CX_OK) {
            loop_timer_cancel(w->beat_timer);
            st = ERR(err, st, "cannot start the watchdog's thread: %s", status_name(st));
        }
    }
    if (st != CX_OK) {
        uv_cond_destroy(&w->wake);
        uv_mutex_destroy(&w->lock);
        arena_destroy(&w->arena);
        return st;
    }
    *out = w;
    return CX_OK;
}

void watchdog_stop(Watchdog *w) {
    uv_mutex_lock(&w->lock);
    w->stopping = true;
    uv_cond_signal(&w->wake);
    uv_mutex_unlock(&w->lock);
    thread_join(&w->thread);
    loop_timer_cancel(w->beat_timer);
    uv_cond_destroy(&w->wake);
    uv_mutex_destroy(&w->lock);
    arena_destroy(&w->arena);
}
