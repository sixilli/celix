// Recovery files: when the editor is made to end without the user's say (a
// request to end from outside, a failed assertion), each buffer with unsaved
// changes is written to a file of its own, so that the changes are not lost.
//
// Where: the buffer of the file at P goes to P followed by RECOVERY_SUFFIX
// ("notes.txt.celix-recovery"), in the same directory, with P's permissions
// where P exists. P itself is never written. A buffer with no file goes to
// "scratch-<process id>-<buffer id>.celix-recovery" in a directory the
// caller names (the application gives the log's). The text is written as
// UTF-8, whatever the file's encoding, with the line endings it has. A
// recovery file left from before is replaced.
//
// What then: opening a file with a recovery file beside it says so
// (undo_log_attach): on the message line, or in the question the file's undo
// log asks when it has unsaved edits to replay (editor/undo_log.h), never
// both. Nothing is restored by itself: taking what is wanted from it, and
// deleting it after, is the user's to do.
//
// A crash (a fatal signal, an unhandled exception) writes none: see
// platform/crash.h for why.
#ifndef CELIX_EDITOR_RECOVERY_H
#define CELIX_EDITOR_RECOVERY_H

#include "base/base.h"
#include "mem/arena.h"
#include "port/thread.h"

typedef struct Editor Editor;

#define RECOVERY_SUFFIX ".celix-recovery"

// The recovery file of the file at `path`, in `a`.
MUST_CHECK Status recovery_path(Arena *a, Str path, Str *out);

// Writes the recovery file of every buffer with unsaved changes; buffers
// with no file go in `scratch_dir`, or nowhere if it is empty. Each file
// written, and each that could not be, gets a line in the editor's log; a
// failure does not stop the others. `*out_written` counts the files written.
// Returns the first failure.
MUST_CHECK Status recovery_write_all(Editor *ed, Str scratch_dir, isize *out_written);

// The hook for a failed assertion: from recovery_arm until recovery_disarm,
// an assertion that fails on the thread that armed it (the main thread, the
// editor's owner) is logged, the recovery files are written and the log is
// flushed, before the process aborts. On any other thread nothing is done:
// the editor is not that thread's to read. Lives where `r` is put, which
// must not move while armed.
typedef struct Recovery {
    Editor *ed;
    Str scratch_dir;
    ThreadId owner;
    bool armed;
} Recovery;

void recovery_arm(Recovery *r, Editor *ed, Str scratch_dir);
void recovery_disarm(Recovery *r);

#endif
