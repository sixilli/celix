// File picker: choosing a file to open from those below a directory.
//
// The list is everything file_walk.h lists. With an event loop it is
// gathered on a worker thread: the picker opens at once, empty, and fills
// when the walk is done. Without one (before the first frame, in tests)
// it is gathered there and then, up to a smaller limit.
#ifndef CELIX_EDITOR_FILE_PICKER_H
#define CELIX_EDITOR_FILE_PICKER_H

#include "base/base.h"
#include "editor/file_walk.h"
#include "mem/arena.h"
#include "platform/job.h"

typedef struct Editor Editor;

// More files than this and the list says so and stops. In the background
// the limit is what the picker can still filter without being felt (see
// README, Pickers); on the main thread it is what can be listed without
// being felt.
#define FILE_PICKER_MAX_FILES 200000
#define FILE_PICKER_MAX_FILES_ALONE 50000

// One walk on a worker thread. A walk that is no longer wanted goes on
// until it notices; meanwhile its arenas are in use, so there are a few of
// these and a new walk takes one that is free.
typedef struct FileListing {
    Editor *editor;
    Job *job;
    bool running;
    bool wanted; // false once the picker it was for has gone
    // The worker's, from when the job starts until it is done.
    Arena arena;
    Arena scratch;
    Str root;
    isize max_files;
    FileWalk walk;
    Status status;
} FileListing;

#define FILE_PICKER_LISTINGS 4

typedef struct FilePicker {
    FileListing listings[FILE_PICKER_LISTINGS];
    FileListing *current; // the one the open picker is waiting for, if any
    // Where the listed paths are from, in the picker's arena; empty if
    // that is the current directory, whose paths can be opened as they are.
    Str root;
} FilePicker;

// Opens the picker on the files below a directory: the current one, or
// with `from_workspace_root` the top of the project it is part of
// (workspace.h). `from`, if not empty, is used in place of the current
// directory.
MUST_CHECK Status file_picker_open(Editor *ed, Str from, bool from_workspace_root);

// Loses interest in a walk still going on, if there is one.
void file_picker_stop(Editor *ed);
// Walks still going on, wanted or not: what uses memory that must not be
// freed under them.
isize file_picker_running(const Editor *ed);
// Frees the walks' memory. None may be running.
void file_picker_destroy(Editor *ed);

#endif
