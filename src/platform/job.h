// Job: work done on another thread, with the result handed back on the
// main thread.
//
//   static void work(Job *job, void *user) { ... slow, on a worker ... }
//   static void done(void *user, bool cancelled) { ... on the main thread ... }
//   job_start(loop, work, done, user, &job, &err);
//
// Rules for `work` (see AGENTS.md, Threads):
//   - It touches nothing the main thread may touch meanwhile. It is given
//     what it needs in `user`: plain data, a rope snapshot, an arena of
//     its own. It leaves its result there for `done` to pick up.
//   - It asks job_is_cancelled now and then, and returns early if so.
//
// `done` runs exactly once for every job that was started, after `work`
// has returned or without `work` having run at all, and is told whether
// the job was cancelled; a cancelled job's result is to be thrown away.
// After `done` the Job pointer is dead.
//
// `cancelled` is what job_is_cancelled would answer when `done` runs, not
// whether `work` was cut short: it is true for a job cancelled after its work
// had run to the end, and for every job whose `done` runs once the loop is
// closing (loop_destroy), whether its work finished before that, finished
// meanwhile, or never ran. A job whose work has an effect outside its own record (a file
// written, a tree deleted) therefore records in `user` what it did, and its
// `done` reads that and not `cancelled` to know.
//
// There are a few worker threads, shared by all jobs. They are started by
// the first job, not before.
#ifndef CELIX_PLATFORM_JOB_H
#define CELIX_PLATFORM_JOB_H

#include "base/base.h"
#include "platform/loop.h"

typedef struct Job Job;
typedef void (*JobWorkFn)(Job *job, void *user);
typedef void (*JobDoneFn)(void *user, bool cancelled);

// `done` may be NULL. `user` must stay valid until `done` has run.
MUST_CHECK Status job_start(Loop *l, JobWorkFn work, JobDoneFn done, void *user, Job **out,
                            Err *err);

// Asks the job to stop. Its `done` still runs, with `cancelled` true, once
// the worker has let go: straight away if the work had not begun. Main
// thread only; harmless to call twice.
void job_cancel(Job *job);

// True once the job has been cancelled, or the loop is shutting down. The
// one thing here that `work` may call.
bool job_is_cancelled(Job *job);

// Jobs started whose `done` has not yet run, for leak checks.
isize job_live_count(const Loop *l);

#endif
