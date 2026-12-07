#include "platform/loop.h"

#include "test.h"

typedef struct LoopTestState {
    Loop *loop;
    LoopTimer *repeating;
    int order[16]; // ids of the callbacks, in the order they ran
    int count;
    int repeats;
    u64 started_ms;
    u64 slow_fired_after_ms;
} LoopTestState;

typedef struct LoopTestCall {
    LoopTestState *state;
    int id;
} LoopTestCall;

static void record(LoopTestState *s, int id) {
    if (s->count < (int)ARRAY_COUNT(s->order)) s->order[s->count] = id;
    s->count++;
}

static void on_call(void *user) {
    LoopTestCall *call = user;
    record(call->state, call->id);
}

static void on_slow(void *user) {
    LoopTestCall *call = user;
    record(call->state, call->id);
    call->state->slow_fired_after_ms = loop_now_ms(call->state->loop) - call->state->started_ms;
}

// Cancels itself after three runs, from inside its own callback.
static void on_repeat(void *user) {
    LoopTestState *s = user;
    s->repeats++;
    if (s->repeats == 3) {
        loop_timer_cancel(s->repeating);
        s->repeating = NULL;
    }
}

static void on_stop(void *user) {
    LoopTestState *s = user;
    record(s, 99);
    loop_stop(s->loop);
}

void test_loop(void) {
    Arena perm;
    Err err = {0};
    Loop *loop = NULL;
    LoopTestState s = {0};
    LoopTestCall first = {&s, 1}, second = {&s, 2}, slow = {&s, 3}, never = {&s, 4};
    LoopTimer *slow_timer = NULL, *never_timer = NULL, *cancelled = NULL;
    LoopTimer *first_timer = NULL, *second_timer = NULL, *stop_timer = NULL;

    CHECK(arena_init(&perm, MB(4)) == CX_OK);
    CHECK(loop_create(&perm, &loop, &err) == CX_OK);
    if (!loop) return;
    s.loop = loop;
    CHECK(loop_live_timers(loop) == 0);

    // A loop with nothing to wait for returns at once.
    CHECK(loop_run(loop) == CX_OK);

    // Timers with no delay run in the order they were made, before timers
    // that have one; a cancelled timer never runs.
    s.started_ms = loop_now_ms(loop);
    CHECK(loop_timer_start(loop, 30, 0, on_slow, &slow, &slow_timer, &err) == CX_OK);
    CHECK(loop_timer_start(loop, 5, 0, on_call, &never, &cancelled, &err) == CX_OK);
    CHECK(loop_timer_start(loop, 0, 0, on_call, &first, &first_timer, &err) == CX_OK);
    CHECK(loop_timer_start(loop, 0, 0, on_call, &second, &second_timer, &err) == CX_OK);
    CHECK(loop_live_timers(loop) == 4);
    loop_timer_cancel(cancelled);
    loop_timer_cancel(cancelled); // cancelling twice is harmless until it is freed

    CHECK(loop_run(loop) == CX_OK); // returns when the slow timer has fired
    CHECK(s.count == 3);
    CHECK(s.order[0] == 1 && s.order[1] == 2 && s.order[2] == 3);
    CHECK(s.slow_fired_after_ms >= 30 && s.slow_fired_after_ms < 2000);
    // The cancelled timer has been freed; fired one-shot timers stay until
    // they are cancelled.
    CHECK(loop_live_timers(loop) == 3);
    loop_timer_cancel(first_timer);
    loop_timer_cancel(second_timer);
    loop_timer_cancel(slow_timer);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(loop_live_timers(loop) == 0);

    // A repeating timer keeps the loop alive until it is cancelled.
    CHECK(loop_timer_start(loop, 1, 1, on_repeat, &s, &s.repeating, &err) == CX_OK);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(s.repeats == 3 && s.repeating == NULL);
    CHECK(loop_live_timers(loop) == 0);

    // loop_stop returns from loop_run with timers still pending, and the
    // loop can be run again afterwards.
    s.count = 0;
    CHECK(loop_timer_start(loop, 60000, 0, on_call, &never, &never_timer, &err) == CX_OK);
    CHECK(loop_timer_start(loop, 0, 0, on_stop, &s, &stop_timer, &err) == CX_OK);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(s.count == 1 && s.order[0] == 99);
    CHECK(loop_live_timers(loop) == 2); // the 60-second timer is still pending

    // Destroying the loop cancels what is left.
    loop_destroy(loop);
    CHECK(loop_live_timers(loop) == 0);
    CHECK(s.count == 1); // the pending timer never ran

    arena_destroy(&perm);
}
