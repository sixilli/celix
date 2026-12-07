#include "platform/loop.h"

#include <uv.h>

#include "platform/loop_internal.h"
#include "platform/uv_status.h"

struct LoopTimer {
    uv_timer_t uv; // must be first: libuv hands this back and we cast
    Loop *loop;
    LoopTimerFn fn;
    void *user;
    bool one_shot_self_cancel; // made by loop_defer
    bool cancelled;
};

static void warmup_thread(void *arg) {
    // Creating any loop triggers the library's one-time setup. This loop is
    // never used; the setup is what we came for.
    uv_loop_t loop;
    (void)arg;
    if (uv_loop_init(&loop) == 0) (void)uv_loop_close(&loop);
}

void loop_warmup_start(LoopWarmup *w) {
    // Failing to start is fine: the setup then runs inside loop_create.
    w->started = thread_start(&w->thread, warmup_thread, NULL) == CX_OK;
}

void loop_warmup_finish(LoopWarmup *w) {
    if (!w->started) return;
    thread_join(&w->thread);
    w->started = false;
}

Status loop_create(Arena *perm, Loop **out, Err *err) {
    Loop *l;
    int rc;
    *out = NULL;
    l = ARENA_NEW(perm, Loop);
    if (!l) return ERR(err, CX_ERR_OOM, "cannot allocate the event loop");
    rc = uv_loop_init(&l->uv);
    if (rc < 0) return uv_fail(err, rc, "cannot create the event loop");
    pool_init(&l->timers, perm, sizeof(LoopTimer), _Alignof(LoopTimer));
    job_pool_init(l, perm);
    process_pool_init(l, perm);
    mutex_init(&l->job_lock);
    *out = l;
    return CX_OK;
}

uv_loop_t *loop_uv(Loop *l) {
    return &l->uv;
}

static void close_walk_cb(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (uv_is_closing(handle)) return;
    if (handle->type == UV_TIMER) {
        // Through the normal path, so that its memory goes back to the pool.
        loop_timer_cancel((LoopTimer *)handle);
    } else if (handle->type == UV_PROCESS) {
        // Its pipes are its own to close: see process.c.
        process_abandon_handle(handle);
    } else if (handle->type == UV_NAMED_PIPE && handle->data) {
        // A child process's pipe: closed with the process, above.
    } else {
        // Handles made elsewhere in platform/ live in arenas and need no
        // callback. Their owners should have closed them already; this is
        // the safety net that lets the loop shut down regardless.
        uv_close(handle, NULL);
    }
}

void loop_destroy(Loop *l) {
    int rc;
    // Jobs still running are told to stop, and are waited for: they may
    // be using memory that is about to go.
    mutex_lock(&l->job_lock);
    l->closing = true;
    mutex_unlock(&l->job_lock);
    uv_walk(&l->uv, close_walk_cb, NULL);
    // Let the close callbacks run, the children die and the jobs end.
    // Nothing else is left to wait for.
    (void)uv_run(&l->uv, UV_RUN_DEFAULT);
    rc = uv_loop_close(&l->uv);
    ASSERT(rc == 0);
    (void)rc;
    mutex_destroy(&l->job_lock);
}

Status loop_run(Loop *l) {
    // The return value only says whether handles were still active when the
    // loop was stopped, which is not a failure.
    (void)uv_run(&l->uv, UV_RUN_DEFAULT);
    return CX_OK;
}

void loop_turn(Loop *l) {
    (void)uv_run(&l->uv, UV_RUN_ONCE);
}

void loop_stop(Loop *l) {
    uv_stop(&l->uv);
}

u64 loop_now_ms(const Loop *l) {
    return uv_now(&l->uv);
}

static void timer_closed_cb(uv_handle_t *handle) {
    LoopTimer *t = (LoopTimer *)handle;
    pool_free(&t->loop->timers, t);
}

void loop_timer_cancel(LoopTimer *t) {
    if (t->cancelled) return;
    t->cancelled = true;
    uv_close((uv_handle_t *)&t->uv, timer_closed_cb);
}

static void timer_fired_cb(uv_timer_t *handle) {
    LoopTimer *t = (LoopTimer *)handle;
    LoopTimerFn fn = t->fn;
    void *user = t->user;
    // Cancel a deferred call before running it, so that the callback may do
    // anything at all, including destroying what `user` points to.
    if (t->one_shot_self_cancel) loop_timer_cancel(t);
    fn(user);
}

static Status timer_start(Loop *l, u64 delay_ms, u64 repeat_ms, LoopTimerFn fn, void *user,
                          bool self_cancel, LoopTimer **out, Err *err) {
    LoopTimer *t = pool_alloc_zero(&l->timers);
    int rc;
    if (out) *out = NULL;
    if (!t) return ERR(err, CX_ERR_OOM, "cannot allocate a timer");
    t->loop = l;
    t->fn = fn;
    t->user = user;
    t->one_shot_self_cancel = self_cancel;
    rc = uv_timer_init(&l->uv, &t->uv);
    if (rc < 0) {
        pool_free(&l->timers, t);
        return uv_fail(err, rc, "cannot create a timer");
    }
    rc = uv_timer_start(&t->uv, timer_fired_cb, delay_ms, repeat_ms);
    if (rc < 0) {
        loop_timer_cancel(t);
        return uv_fail(err, rc, "cannot start a timer");
    }
    if (out) *out = t;
    return CX_OK;
}

Status loop_timer_start(Loop *l, u64 delay_ms, u64 repeat_ms, LoopTimerFn fn, void *user,
                        LoopTimer **out, Err *err) {
    return timer_start(l, delay_ms, repeat_ms, fn, user, false, out, err);
}

Status loop_defer(Loop *l, LoopTimerFn fn, void *user, Err *err) {
    return timer_start(l, 0, 0, fn, user, true, NULL, err);
}

isize loop_live_timers(const Loop *l) {
    return l->timers.live;
}
