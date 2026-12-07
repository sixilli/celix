#include "platform/process_internal.h"

#include "platform/win32_internal.h"

void process_tree_prepare(uv_process_options_t *options) {
    (void)options;
}

void process_tree_attach(ProcessTree *tree, uv_process_t *child) {
    // An unnamed job with nothing set on it: it is only a handle on the
    // set of processes. (That children die with the editor is libuv's
    // doing: it keeps every child in a job of its own for that.)
    HANDLE job = CreateJobObjectW(NULL, NULL);
    tree->group = NULL;
    if (!job) return;
    // The child has been running for an instant already; anything it
    // started in that instant is outside the job. Windows offers no way
    // to close that gap through libuv.
    if (!AssignProcessToJobObject(job, child->process_handle)) {
        CloseHandle(job);
        return;
    }
    tree->group = job;
}

void process_tree_kill(ProcessTree *tree, uv_process_t *child) {
    // Failure of either means there is nothing left to end.
    if (tree->group && TerminateJobObject((HANDLE)tree->group, 1)) return;
    (void)uv_process_kill(child, 9); // any signal number ends a process here
}

void process_tree_release(ProcessTree *tree) {
    if (tree->group) CloseHandle((HANDLE)tree->group);
    tree->group = NULL;
}
