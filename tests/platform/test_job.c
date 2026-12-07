// Background jobs: work on another thread, the result on this one.
#include "platform/job.h"

#include "port/thread.h"

#include "test.h"

typedef struct JobTest {
    // Written by the worker, read by the main thread only after `done`.
    u64 sum;
    int upto;
    // Main thread only.
    int done_calls;
    bool cancelled;
    bool nested_started;
    Loop *loop;
    // For the job that waits to be cancelled.
    Mutex lock;
    bool started; // guarded by `lock`
    bool gave_up; // guarded by `lock`
} JobTest;

static void sum_work(Job *job, void *user) {
    JobTest *t = user;
    int i;
    (void)job;
    for (i = 1; i <= t->upto; i++) t->sum += (u64)i;
}

static void sum_done(void *user, bool cancelled) {
    JobTest *t = user;
    t->done_calls++;
    t->cancelled = cancelled;
}

// Spins until it is told to stop.
static void wait_work(Job *job, void *user) {
    JobTest *t = user;
    mutex_lock(&t->lock);
    t->started = true;
    mutex_unlock(&t->lock);
    while (!job_is_cancelled(job)) {
    }
    mutex_lock(&t->lock);
    t->gave_up = true;
    mutex_unlock(&t->lock);
}

static bool has_started(JobTest *t) {
    bool started;
    mutex_lock(&t->lock);
    started = t->started;
    mutex_unlock(&t->lock);
    return started;
}

// Starts another job from inside a `done`.
static void chain_done(void *user, bool cancelled) {
    JobTest *t = user;
    Err err = {0};
    t->done_calls++;
    t->cancelled = cancelled;
    if (!t->nested_started) {
        t->nested_started = true;
        t->upto = 10;
        t->sum = 0;
        CHECK(job_start(t->loop, sum_work, chain_done, t, NULL, &err) == CX_OK);
    }
}

void test_job(void) {
    static JobTest tests[8];
    static JobTest waiting, chained, never;
    Arena perm;
    Loop *loop = NULL;
    Job *job = NULL;
    Err err = {0};
    usize i;

    CHECK(arena_init(&perm, MB(16)) == CX_OK);
    CHECK(loop_create(&perm, &loop, &err) == CX_OK);
    if (!loop) return;
    CHECK(job_live_count(loop) == 0);

    // Several at once: each does its own sum, and each is done once. The
    // loop runs until there is nothing left to wait for.
    for (i = 0; i < ARRAY_COUNT(tests); i++) {
        tests[i] = (JobTest){0};
        tests[i].upto = 1000 * (int)(i + 1);
        CHECK(job_start(loop, sum_work, sum_done, &tests[i], NULL, &err) == CX_OK);
    }
    CHECK(job_live_count(loop) == (isize)ARRAY_COUNT(tests));
    CHECK(tests[0].done_calls == 0); // nothing is delivered before the loop runs
    CHECK(loop_run(loop) == CX_OK);
    for (i = 0; i < ARRAY_COUNT(tests); i++) {
        u64 n = (u64)tests[i].upto;
        CHECK(tests[i].done_calls == 1 && !tests[i].cancelled && tests[i].sum == n * (n + 1) / 2);
    }
    CHECK(job_live_count(loop) == 0);

    // A job without a `done` is allowed.
    tests[0] = (JobTest){0};
    tests[0].upto = 5;
    CHECK(job_start(loop, sum_work, NULL, &tests[0], NULL, &err) == CX_OK);
    CHECK(loop_run(loop) == CX_OK && tests[0].sum == 15 && job_live_count(loop) == 0);

    // Cancelling a job that is running: the worker sees it and lets go.
    waiting = (JobTest){0};
    mutex_init(&waiting.lock);
    CHECK(job_start(loop, wait_work, sum_done, &waiting, &job, &err) == CX_OK && job != NULL);
    while (!has_started(&waiting)) {
    }
    CHECK(waiting.done_calls == 0);
    job_cancel(job);
    job_cancel(job); // harmless twice
    CHECK(loop_run(loop) == CX_OK);
    CHECK(waiting.done_calls == 1 && waiting.cancelled && waiting.gave_up);
    mutex_destroy(&waiting.lock);

    // A `done` may start the next job.
    chained = (JobTest){0};
    chained.loop = loop;
    chained.upto = 3;
    CHECK(job_start(loop, sum_work, chain_done, &chained, NULL, &err) == CX_OK);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(chained.done_calls == 2 && chained.sum == 55 && job_live_count(loop) == 0);

    // Destroying the loop with a job still going stops the job, waits for
    // it, and tells its owner it was cancelled.
    never = (JobTest){0};
    mutex_init(&never.lock);
    CHECK(job_start(loop, wait_work, sum_done, &never, NULL, &err) == CX_OK);
    while (!has_started(&never)) {
    }
    loop_destroy(loop);
    CHECK(never.done_calls == 1 && never.cancelled && never.gave_up);
    mutex_destroy(&never.lock);
    arena_destroy(&perm);
}
