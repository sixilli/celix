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
#ifndef CELIX_PLATFORM_PROCESS_INTERNAL_H
#define CELIX_PLATFORM_PROCESS_INTERNAL_H

#include <uv.h>

#include "base/base.h"

typedef struct ProcessTree {
    void *group; // the job object on Windows; unused elsewhere
} ProcessTree;

// Before the child is started: sets what must be asked for at that point.
void process_tree_prepare(uv_process_options_t *options);
// Straight after it has started. If the group cannot be made, killing
// falls back to ending the child alone.
void process_tree_attach(ProcessTree *tree, uv_process_t *child);
// Ends the child and everything in its group, at once.
void process_tree_kill(ProcessTree *tree, uv_process_t *child);
// When the child is finished with. Does not end anything.
void process_tree_release(ProcessTree *tree);

#endif
