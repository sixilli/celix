// Preview: the file of the item selected in a picker, drawn beside the list
// with the item's line in view and marked.
//
// The picker says where its items lead (Picker.place). An open buffer is
// shown from its document, coloured as it is in a window. Any other file is
// read on a worker thread (platform/job.h), at most PREVIEW_MAX_BYTES of it,
// into a slot of its own; `done`, on the main thread, makes its text, and the
// slot keeps it among the last PREVIEW_KEPT files read, so that going back
// and forth over a list reads each file once. Its colour comes from a syntax
// tree of its own, made as a window's is. A directory, a binary file, one too
// large and one that cannot be read are shown as a note. Without an event
// loop (tests, mostly) the file is read there and then.
//
// How a read crosses: a slot is the worker's from job_start until its `done`.
// Meanwhile the main thread reads only the slot's path and flags, which the
// worker does not write, and writes none of what the worker uses. A read no
// longer wanted (the selection has moved to another file, the picker has
// closed) is cancelled, and its slot is freed when its `done` comes. The
// slots belong to the editor, which outlives every read: when it ends it
// waits for them (preview_running).
#ifndef CELIX_EDITOR_PREVIEW_H
#define CELIX_EDITOR_PREVIEW_H

#include "base/base.h"
#include "core/grid.h"
#include "editor/document.h"
#include "mem/arena.h"
#include "platform/file.h"
#include "platform/job.h"

typedef struct Editor Editor;

// Files kept read.
#define PREVIEW_KEPT 8
// A longer file is not previewed.
#define PREVIEW_MAX_BYTES MB(1)
// The narrowest picker that has a preview beside its list, in columns; the
// two have half each.
#define PREVIEW_MIN_WIDTH 72
#define PREVIEW_NOTE_MAX 256

typedef struct PreviewFile {
    Editor *editor;
    Job *job;
    bool running;   // a read is queued or going, or its `done` has yet to run
    bool cancelled; // that read is no longer wanted
    bool ready;     // read: `doc` holds the text, or `note` says why it does not
    // The path, and while reading the file's bytes. The worker's while a
    // read is running; `bytes_from` is where the bytes go.
    Arena arena;
    ArenaMark bytes_from;
    Str path; // in `arena`; empty for a slot not in use
    // What identifies the file under any name, taken when the slot is
    // given its path, so that a lookup asks the system about the wanted
    // path only. `has_id` is false when the file was not there to ask.
    FileId id;
    bool has_id;
    // What the worker leaves.
    Str bytes;
    char note[PREVIEW_NOTE_MAX]; // empty when there is text to show
    // The text, for view_render, as a document of which only `ropes`, `text`,
    // `path`, the language and the syntax tree are used.
    Document doc;
    u64 used; // Preview.clock when last shown: the slot least recently shown goes first
} PreviewFile;

typedef struct Preview {
    bool enabled; // the "picker-preview" setting
    PreviewFile files[PREVIEW_KEPT];
    u64 clock;
    // The last path asked about, in `arena`, and the open buffer it is (its
    // id), or 0 for none: whether a path names an open buffer is asked of
    // the system once for each item shown, not at every frame.
    Arena arena;
    Str resolved_path;
    i32 resolved_buffer;
} Preview;

// Draws the preview of the item selected in the picker into the rectangle:
// a frame with the file's name on top, and inside it the text, or a note
// saying why there is none ("Reading" while it is read). Starts the read of
// a file not yet read. Nothing but the frame for an item that leads nowhere.
// The picker must have a `place` function.
MUST_CHECK Status preview_render(Editor *ed, Grid *g, i32 x, i32 y, i32 width, i32 height);

// Lets go of what was read and cancels the reads going on: when the picker
// closes, after which the files may change.
void preview_forget(Editor *ed);
// Reads not yet done, wanted or not: what uses memory that must not be freed
// under them.
isize preview_running(const Editor *ed);
// Frees the slots' memory, after preview_forget. None may be running.
void preview_destroy(Editor *ed);

#endif
