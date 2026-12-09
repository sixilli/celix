// File walk: the files of a project, for choosing one to open.
//
// Lists the files below a directory, leaving out what someone picking a
// file to edit does not want to see:
//   - hidden entries (names starting with '.'), which covers .git, unless
//     they are asked for; .git itself is never listed;
//   - whatever the .gitignore and .ignore files met on the way down say
//     (core/ignore.h);
//   - inside a git repository (a `.git` at or above the root), also the
//     .gitignore and .ignore files of the directories above the root, the
//     repository's .git/info/exclude and the user's global excludes file
//     at its default place, so that the list agrees with ripgrep.
//     core.excludesFile is not read, nor .git/info/exclude of a linked
//     worktree, whose `.git` is a file.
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
// after `max_files`; hidden entries other than .git are listed if
// `show_hidden`. The result is allocated in `a`; `scratch`, which must
// be a different arena, is used heavily and left as it was found.
// A directory that cannot be read is passed over; a `root` that cannot be
// read is the error it is. `stop` may be NULL; if it says so, the walk
// ends with CX_ERR_CANCELLED.
MUST_CHECK Status file_walk(Arena *a, Arena *scratch, Str root, isize max_files,
                            bool show_hidden, FileWalkStopFn stop, void *stop_user, FileWalk *out, Err *err);

// The same walk in pieces, for showing files as they are found. A walker
// lives in `scratch`, which it keeps using, and must be left alone, until
// the walker is done with: the walker may be used from one thread at a
// time, and handed from one to another between calls. `root` is copied.
typedef struct FileWalker FileWalker;

// Reads the root and the rules from above it. The errors are file_walk's.
MUST_CHECK Status file_walker_begin(Arena *scratch, Str root, isize max_files, bool show_hidden,
                                    FileWalkStopFn stop, void *stop_user, FileWalker **out,
                                    Err *err);

// Finds up to `max_batch` more files (0 for as many as there are), in the
// order file_walk lists them, allocated in `a`, which is not the walker's
// scratch. `*out_done` says whether the walk is over, because everything
// has been seen or the limit reached (`out->truncated`). Asked to stop, it
// fails with CX_ERR_CANCELLED.
MUST_CHECK Status file_walker_next(FileWalker *w, Arena *a, isize max_batch, FileWalk *out,
                                   bool *out_done, Err *err);

#endif
