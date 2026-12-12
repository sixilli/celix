// DiskWatch: noticing that a buffer's file was changed or removed by another
// program, without waiting for a save to find out.
//
// A check is one file_stat per buffer, compared with what the document
// remembered of the file when it last read or wrote it, so the editor's own
// saves are never reported. What follows a change:
//   - a buffer with no unsaved changes is reloaded in place, as `:reload`
//     does, and a message says so; unless the `auto-reload` setting is off;
//   - otherwise nothing is touched: the message line says so once, and the
//     status line and the buffer line carry a mark (document_disk_state);
//   - a file that has gone is said once, and the buffer stays as it is; a
//     later save writes it again.
// A file seen changing while it is read (reloading it ends with
// CX_ERR_BUSY) is left for the next check, and `Editor.disk_unsettled`
// asks the application to poll until it has settled.
//
// When to check. Once the loop exists, the directory of each buffer's file
// is watched (platform/file_watch; a directory, not the file, so that a
// save by rename keeps being heard), one watch for all the buffers in it.
// A change there stirs the directory, and DISK_WATCH_SETTLE_MS after the
// first stir the files of its buffers are checked once, however many
// changes came meanwhile. A buffer whose directory has no working watch
// (it could not be made, it failed, or DISK_WATCH_DIRS_MAX are in use) is
// checked as before the watches: when the terminal reports focus, or by
// the application's timer while it does not.
//
// Nothing here looks at the disk before the first frame
// (`Editor.disk_watch_on`), and no watch is made before the loop is
// attached. Problems are said in the message line, as the callers are
// events with no one to return a Status to.
#ifndef CELIX_EDITOR_DISK_WATCH_H
#define CELIX_EDITOR_DISK_WATCH_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct Editor Editor;
typedef struct Buffer Buffer;
typedef struct FileWatch FileWatch;
typedef struct LoopTimer LoopTimer;

// Directories watched at once; the buffers of any more are polled.
#define DISK_WATCH_DIRS_MAX 64
// How long after the first change in a directory its files are looked at.
#define DISK_WATCH_SETTLE_MS 100

// One watched directory. `dir` is empty for a free slot. `watch` is NULL
// where it could not be made or has failed: the directory is kept, so that
// the attempt is not repeated after every key, and its buffers are polled.
typedef struct DiskWatchDir {
    Editor *ed;
    Str dir; // as the files' paths spell it, made absolute; in DiskWatch.names
    FileWatch *watch;
    bool stirred; // something in it changed since its buffers were checked
    bool used;    // disk_watch_sync's mark: some buffer's file is in it
} DiskWatchDir;

// Embedded in the Editor; a Buffer points at its directory
// (`Buffer.disk_dir`). The directories' names live in one of `names`; when a
// directory is let go, those still watched are copied into the other and
// the first is reset.
typedef struct DiskWatch {
    DiskWatchDir dirs[DISK_WATCH_DIRS_MAX];
    Arena names[2];
    i32 names_slot;
    LoopTimer *settle; // running from the first stir until the check
} DiskWatch;

// Looks at the file of `b`. Whether anything was shown or changed. A file
// another program changed under the buffer being edited, in normal mode (a
// question must not take the keys of someone typing), is asked about in the
// dialog: reload it, or write the buffer over it; Cancel leaves both as they
// are. Any other buffer or mode is told of it in the message line.
bool disk_watch_check_buffer(Editor *ed, Buffer *b);

// Looks at the files of all buffers, watched or not (a watch can be made
// and stay silent, as on a Windows drive seen from WSL): what focus coming
// back to the terminal calls. Whether anything was shown or changed.
bool disk_watch_check_all(Editor *ed);

// What the application's timer calls: while the terminal does not report
// focus, checks the buffers no working watch covers; while a file has not
// settled, all of them. Whether anything was shown or changed.
bool disk_watch_poll(Editor *ed);

// Brings the watches into line with the buffers' files: a directory a
// buffer is in is watched, and one no buffer is in any longer is let go.
// Cheap when nothing changed (no allocation for absolute paths). Called
// after every key and whenever a buffer is shown; nothing before the loop
// is attached.
void disk_watch_sync(Editor *ed);

// Stops every watch and the pending check, and gives back the names'
// memory. Part of editor_destroy.
void disk_watch_destroy(Editor *ed);

#endif
