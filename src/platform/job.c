#include "platform/job.h"

#include <uv.h>

#include "platform/loop_internal.h"
#include "platform/uv_status.h"

// The worker threads are libuv's pool: started on first use, four of them
// unless the environment says otherwise.
struct Job {
    uv_work_t req; // must be first: libuv hands this back and we cast
    Loop *loop;
    JobWorkFn work;
    JobDoneFn done;
    void *user;
    bool cancelled; // guarded by loop->job_lock
};

void job_pool_init(Loop *l, Arena *perm) {
    pool_init(&l->jobs, perm, sizeof(Job), _Alignof(Job));
}

bool job_is_cancelled(Job *job) {
    bool cancelled;
    mutex_lock(&job->loop->job_lock);
    cancelled = job->cancelled || job->loop->closing;
    mutex_unlock(&job->loop->job_lock);
    return cancelled;
}

// On a worker thread.
static void work_cb(uv_work_t *req) {
    Job *job = (Job *)req;
    if (!job_is_cancelled(job)) job->work(job, job->user);
}

// On the main thread, after the work, or instead of it if it was taken
// off the queue before a worker got to it.
static void after_cb(uv_work_t *req, int status) {
    Job *job = (Job *)req;
    JobDoneFn done = job->done;
    void *user = job->user;
    bool cancelled = status == UV_ECANCELED || job_is_cancelled(job);
    // Freed first: `done` may start another job, or end the world.
    pool_free(&job->loop->jobs, job);
    if (done) done(user, cancelled);
}

Status job_start(Loop *l, JobWorkFn work, JobDoneFn done, void *user, Job **out, Err *err) {
    Job *job = pool_alloc_zero(&l->jobs);
    int rc;
    if (out) *out = NULL;
    if (!job) return ERR(err, CX_ERR_OOM, "cannot allocate a job");
    job->loop = l;
    job->work = work;
    job->done = done;
    job->user = user;
    rc = uv_queue_work(&l->uv, &job->req, work_cb, after_cb);
    if (rc < 0) {
        pool_free(&l->jobs, job);
        return uv_fail(err, rc, "cannot start a job");
    }
    if (out) *out = job;
    return CX_OK;
}

void job_cancel(Job *job) {
    mutex_lock(&job->loop->job_lock);
    job->cancelled = true;
    mutex_unlock(&job->loop->job_lock);
    // If no worker has picked it up, this takes it off the queue and the
    // work never runs; otherwise it fails, and the flag is what stops it.
    (void)uv_cancel((uv_req_t *)&job->req);
}

isize job_live_count(const Loop *l) {
    return l->jobs.live;
}
