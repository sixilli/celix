// File picker: choosing a file to open from those below a directory.
//
// The list is everything file_walk.h lists, the files open in a buffer
// first (so that with nothing typed they are what is shown). With an event loop it is
// gathered on a worker thread: the picker opens at once, with the open
// files, and fills as the walk goes on. Without one (before the first
// frame, in tests) it is gathered there and then, up to a smaller limit.
//
// How the files cross: the walk is a series of jobs, each finding one
// batch of paths into the listing's own arena and ending. `done` runs on
// the main thread, copies the batch into the picker and starts the next
// job. The listing is only ever used by one thread at a time, and the job
// start and end are what hand it over; no lock or shared structure is added.
#ifndef CELIX_EDITOR_FILE_PICKER_H
#define CELIX_EDITOR_FILE_PICKER_H

#include "base/base.h"
#include "editor/file_walk.h"
#include "mem/arena.h"
#include "platform/job.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;

// In the background there is no limit on the files, only on memory: a
// walk keeps what it needs in an arena that reserves FILE_PICKER_WALK_BYTES,
// and the picker its items in one that reserves a gigabyte (picker.h). When
// either is full the list says "(there are more)" and stops, with what it
// has. On the main thread, which a long listing would hold up, it stops after
// FILE_PICKER_MAX_FILES_ALONE files.
#define FILE_PICKER_WALK_BYTES GB(1)
#define FILE_PICKER_MAX_FILES_ALONE 50000
// Files found by one job. The first batch is what the picker shows first,
// so it is small; a walk of a big tree is many jobs.
#define FILE_PICKER_BATCH 1000

// One walk, as a series of jobs on worker threads. A walk that is no longer
// wanted goes on until its job notices; meanwhile its arenas are in use, so
// there are a few of these and a new walk takes one that is free.
typedef struct FileListing {
    Editor *editor;
    Job *job;
    bool running; // a job is queued or running, or its `done` has yet to run
    // The worker's while a job is running, the main thread's between jobs.
    Arena arena;   // the batch
    Arena scratch; // the walker
    Str root;          // in scratch
    bool show_hidden;  // as it was when the walk began
    FileWalker *walker; // made by the first job
    Job *working;       // the job running now, as the worker knows it: what the walker asks
    FileWalk batch;
    bool finished; // the last batch has come
    isize found;   // files in all the batches so far
    Status status;
} FileListing;

#define FILE_PICKER_LISTINGS 4

typedef struct FilePicker {
    FileListing listings[FILE_PICKER_LISTINGS];
    FileListing *current; // the one the open picker is waiting for, if any
    // Where the listed paths are from, in the picker's arena; empty if
    // that is the current directory, whose paths can be opened as they are.
    Str root;
    isize open_count; // items first in the picker that are open buffers' files
    bool show_hidden; // list hidden files too (the "file-picker-show-hidden" setting)
} FilePicker;

// Opens the picker on the files below a directory: the current one, or
// with `from_workspace_root` the top of the project it is part of
// (workspace.h). `from`, if not empty, is used in place of the current
// directory.
MUST_CHECK Status file_picker_open(Editor *ed, Str from, bool from_workspace_root);

// With the file picker open: flips whether hidden files are listed and
// lists again from the same root, keeping what was typed. With another
// picker open it says so and does nothing.
MUST_CHECK Status file_picker_toggle_hidden(const CommandContext *cc);

// Loses interest in a walk still going on, if there is one.
void file_picker_stop(Editor *ed);
// Walks still going on, wanted or not: what uses memory that must not be
// freed under them.
isize file_picker_running(const Editor *ed);
// Frees the walks' memory. None may be running.
void file_picker_destroy(Editor *ed);

#endif
