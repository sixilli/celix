// File walk: the files of a project, for choosing one to open.
//
// Lists the files below a directory, leaving out what someone picking a
// file to edit does not want to see:
//   - hidden entries (names starting with '.'), which covers .git;
//   - whatever the .gitignore and .ignore files met on the way down say
//     (core/ignore.h).
// Symbolic links to directories are not followed, so a link back up the
// tree cannot make the walk go round for ever; links to files are listed.
//
// The walk stops at a limit, so that a request made in the wrong place (a
// home directory, the root of a disk) costs a bounded amount of time and
// memory. It touches nothing but the two arenas it is given and the file
// system, so it can be run on a worker thread; it can be told to stop.
#ifndef CELIX_EDITOR_FILE_WALK_H
#define CELIX_EDITOR_FILE_WALK_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct FileWalk {
    Str *paths; // relative to the root, '/' between directories, sorted
    isize count;
    bool truncated; // the limit was reached: there are more files than these
} FileWalk;

// Asked before each directory is read: true to give the walk up.
typedef bool (*FileWalkStopFn)(void *user);

// Walks the tree below `root` ("." for the current directory), stopping
// after `max_files`. The result is allocated in `a`; `scratch`, which must
// be a different arena, is used heavily and left as it was found.
// A directory that cannot be read is passed over; a `root` that cannot be
// read is the error it is. `stop` may be NULL; if it says so, the walk
// ends with CX_ERR_CANCELLED.
MUST_CHECK Status file_walk(Arena *a, Arena *scratch, Str root, isize max_files,
                            FileWalkStopFn stop, void *stop_user, FileWalk *out, Err *err);

#endif
