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
//     (core.excludesFile of the git configuration, core/gitconfig.h, or
//     its default place), so that the list agrees with ripgrep. The
//     repository's .git/info/exclude and .git/config are not read where
//     `.git` is a file, as in a linked worktree.
// Symbolic links to directories are not followed, so a link back up the
// tree cannot make the walk go round for ever; links to files are listed.
//
// The walk may be given a limit on the files it lists, and it ends, with
// `truncated` set, when the scratch arena it is given has no room left for
// what it keeps (the directories being walked, the rules, the names found),
// so that a request made in the wrong place (a home directory, the root of a
// disk) costs a bounded amount of memory whatever the count. It touches
// nothing but the two arenas it is given and the file system, so it can be
// run on a worker thread; it can be told to stop.
#ifndef CELIX_EDITOR_FILE_WALK_H
#define CELIX_EDITOR_FILE_WALK_H

#include "base/base.h"
#include "mem/arena.h"
#include "platform/file.h"

typedef struct FileWalk {
    Str *paths; // relative to the root, '/' between directories, sorted
    isize count;
    bool truncated; // the limit was reached: there are more files than these
} FileWalk;

// Asked before each directory is read: true to give the walk up.
typedef bool (*FileWalkStopFn)(void *user);

// Walks the tree below `root` ("." for the current directory), stopping
// after `max_files` (0 for no limit but the scratch arena's); hidden entries other than .git are listed if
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

// One directory as the walk judges its entries, for listing a tree a
// directory at a time: the entries of `rel` below `root` ("" for the root
// itself, '/' between its steps), less the hidden ones unless `show_hidden`,
// .git always, and those that the rules from outside the root and the ignore
// files from the root down to `rel` leave out. Links are kept, whatever they
// lead to. In the system's order. The list and its names are in `a`, which
// also gets dir_read's working memory and may be one with little room, to
// bound what a huge directory costs (dir_read's CX_ERR_OOM then); `scratch`,
// a different arena, is left as it was found. dir_read's errors.
MUST_CHECK Status file_walk_dir(Arena *a, Arena *scratch, Str root, Str rel, bool show_hidden,
                                DirList *out, Err *err);

#endif
