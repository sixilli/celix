// POSIX feature macros for this file come from CMakeLists.txt.
#include "platform/process_internal.h"

#include <signal.h>
#include <string.h>
#include <sys/types.h>

#include "base/atomic.h"

// Process-wide by nature: the crash handler has no argument through which
// to be handed the children it is to end. The process group of each child
// running, 0 where a slot is free. Written by the main thread only (which
// starts and finishes with every child); read by the crash handler,
// whichever thread it runs on.
static AtomicI32 g_groups[PROCESS_TREE_LISTED];

void process_tree_prepare(uv_process_options_t *options) {
    struct sigaction ignore;
    // libuv's "detached" is setsid() in the child: a new session, and with
    // it a new process group, whose number is the child's own.
    options->flags |= UV_PROCESS_DETACHED;
    // A child that ends, or closes its input, while it is being written to
    // must cost a write that fails (process.c closes the input then), not
    // this process: what SIGPIPE does unless told otherwise is end the
    // writer, with no handler run and the terminal left as it is. Ignored
    // from the first child on, for good; libuv gives every child it starts
    // the default back.
    memset(&ignore, 0, sizeof ignore);
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGPIPE, &ignore, NULL);
}

void process_tree_attach(ProcessTree *tree, uv_process_t *child) {
    i32 i;
    tree->slot = 0;
    if (child->pid <= 0) return;
    for (i = 0; i < PROCESS_TREE_LISTED; i++) {
        if (atomic_i32_load(&g_groups[i]) != 0) continue;
        atomic_i32_store(&g_groups[i], (i32)child->pid);
        tree->slot = i + 1;
        return;
    }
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
    if (tree->slot > 0) atomic_i32_store(&g_groups[tree->slot - 1], 0);
    tree->slot = 0;
}

void process_tree_kill_all(void) {
    i32 i;
    for (i = 0; i < PROCESS_TREE_LISTED; i++) {
        i32 group = atomic_i32_load(&g_groups[i]);
        // A failure means the group has gone already.
        if (group > 0) (void)kill(-(pid_t)group, SIGKILL);
    }
}
