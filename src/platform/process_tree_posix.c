// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/process_internal.h"

#include <signal.h>
#include <sys/types.h>

void process_tree_prepare(uv_process_options_t *options) {
    // libuv's "detached" is setsid() in the child: a new session, and with
    // it a new process group, whose number is the child's own.
    options->flags |= UV_PROCESS_DETACHED;
}

void process_tree_attach(ProcessTree *tree, uv_process_t *child) {
    (void)tree;
    (void)child;
}

void process_tree_kill(ProcessTree *tree, uv_process_t *child) {
    (void)tree;
    // A negative number means the group. If that fails (the child had not
    // got as far as setsid, or has gone), the child alone; failure there
    // means it has already ended, which is what was wanted.
    if (child->pid <= 0 || kill(-(pid_t)child->pid, SIGKILL) != 0) {
        (void)uv_process_kill(child, SIGKILL);
    }
}

void process_tree_release(ProcessTree *tree) {
    (void)tree;
}
