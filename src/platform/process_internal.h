// For the files of platform/ that make up process.h only: the part of
// running a child that differs by system, which is making it possible to
// end the child together with everything it has started.
//
// A program asked to stop may have started others (a shell its command, a
// build tool its compiler). Ending only the first leaves the rest running,
// holding files and pipes. So each child is put in a group of its own:
//
//   Windows    a job object, which every process the child starts joins
//   elsewhere  a session and process group of its own, likewise inherited
//
// and killing means ending the group. A program that takes itself out of
// its group on purpose (a daemon) is not reached; that is what such a
// program is asking for.
//
// If the editor itself dies, Windows ends the children with it (libuv keeps
// them all in a job object that is killed when its last handle closes). A
// POSIX child in a session of its own is not ended by its parent's death,
// so the groups are also listed where the crash handler can reach them
// (process_tree_kill_all). PR_SET_PDEATHSIG would cover a parent killed by
// SIGKILL on Linux, but it must be set in the child between fork and exec,
// which libuv gives no hook for; macOS has no equivalent at all. A child
// left by a SIGKILL sees its standard input close, and a language server is
// told the editor's process id, so that both can end themselves.
#ifndef CELIX_PLATFORM_PROCESS_INTERNAL_H
#define CELIX_PLATFORM_PROCESS_INTERNAL_H

#include <uv.h>

#include "base/base.h"

typedef struct ProcessTree {
    void *group; // the job object on Windows; unused elsewhere
    i32 slot;    // POSIX: 1 + its place in the crash handler's list; 0 if not listed
} ProcessTree;

// Before the child is started: sets what must be asked for at that point.
// On POSIX it also sees that writing to a child that has gone does not end
// this process (SIGPIPE is ignored from then on).
void process_tree_prepare(uv_process_options_t *options);
// Straight after it has started. If the group cannot be made, killing
// falls back to ending the child alone.
void process_tree_attach(ProcessTree *tree, uv_process_t *child);
// Ends the child and everything in its group, at once.
void process_tree_kill(ProcessTree *tree, uv_process_t *child);
// When the child is finished with. Does not end anything.
void process_tree_release(ProcessTree *tree);
// POSIX only: kills every group listed, for the crash handler.
// Async-signal-safe. A child started while PROCESS_TREE_LISTED children
// are running is not listed, and is not reached.
#define PROCESS_TREE_LISTED 256
void process_tree_kill_all(void);

#endif
