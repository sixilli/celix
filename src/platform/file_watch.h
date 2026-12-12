// FileWatch: being told, on the main thread, that something in a directory
// may have changed.
//
// A watch is on a directory, not a file. Most editors save by writing a new
// file and renaming it over the old one; a watch on the file itself would
// stay with the old file (inotify follows the inode) and hear nothing more.
// A watch on the directory hears the rename, and every later write.
//
// The callback is told that something changed, not what. The name the OS
// reports for the entry is in its own spelling (a short 8.3 name on
// Windows, a case the file system ignores, a rename's old name), so the
// owner asks the disk about the files it cares for, and compares them by
// what it finds there. One change can arrive as several calls (a write in
// pieces, a rename seen from both names); the owner gathers them.
//
// Not started before the first frame: it needs the loop.
#ifndef CELIX_PLATFORM_FILE_WATCH_H
#define CELIX_PLATFORM_FILE_WATCH_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct Loop Loop;
typedef struct FileWatch FileWatch;

// `st` is CX_OK when something in the directory changed. Anything else is
// the watch failing: it may not call again, and its owner should stop it
// and fall back to asking the disk on its own.
typedef void (*FileWatchFn)(void *user, Status st);

// Watches the directory `dir` (UTF-8, any spelling the OS accepts). `fn`
// runs on the main thread, from the loop, until file_watch_stop. A watch
// alone does not keep loop_run going: it only says when something else the
// loop waits for should look again. `scratch`
// is left as found. Fails with the OS's reason where a directory cannot be
// watched (it is not there, the system's limit on watches is reached).
MUST_CHECK Status file_watch_start(Loop *l, Arena *scratch, Str dir, FileWatchFn fn, void *user,
                                   FileWatch **out, Err *err);

// Stops the watch: `fn` is not called again, even for a change the OS has
// already reported. The pointer must not be used afterwards. Safe to call
// from inside `fn`. Paired with file_watch_start; the loop stops any still
// running when it is destroyed.
void file_watch_stop(FileWatch *w);

// Watches currently allocated, for leak checks.
isize file_watch_live_count(const Loop *l);

#endif
