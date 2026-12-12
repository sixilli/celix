// Git's text formats, read from buffers: the changed files `git status`
// lists, the `HEAD` file that names the current branch, the ref files and
// `packed-refs` that say which commit it is at, and the `.git` file that
// points a linked work tree or a submodule at its real git directory.
// Pure: the caller reads the files and runs git.
#ifndef CELIX_CORE_GIT_H
#define CELIX_CORE_GIT_H

#include "base/base.h"

typedef enum GitChangeKind {
    GIT_CHANGE_MODIFIED,
    GIT_CHANGE_ADDED,
    GIT_CHANGE_DELETED,
    GIT_CHANGE_RENAMED,
    GIT_CHANGE_UNTRACKED,
    GIT_CHANGE_CONFLICTED,
} GitChangeKind;

typedef struct GitChange {
    GitChangeKind kind;
    Str path; // a view into the data, relative to the top of the work tree, '/' separated
} GitChange;

// Reads the next record of `git status --porcelain=v1 -z` from `data`
// starting at `*at`, which is moved past it. `out->path` is empty at the end
// of the data. A renamed or copied file is given under its new name. The
// index's and the work tree's state are folded into one kind, the first that
// applies of: conflicted, untracked, renamed, deleted, added, modified.
// CX_ERR_INVALID_ARG for a record that is not in that format; `*at` is then
// not moved.
MUST_CHECK Status git_status_next(Str data, isize *at, GitChange *out);

// What the contents of a git directory's `HEAD` file say: the branch name
// (a view into `head`, without the "refs/heads/" in front), or for a
// detached head the first 7 characters of the commit id, with `*out_detached`
// set. CX_ERR_INVALID_ARG if it is neither.
MUST_CHECK Status git_head_parse(Str head, Str *out_name, bool *out_detached);

// What a `HEAD` file or a loose ref file says: either the ref it points to
// ("ref: refs/heads/main" gives "refs/heads/main" in `*out_ref`) or a full
// object id (in `*out_id`); the other is empty. Views into `contents`.
// CX_ERR_INVALID_ARG if it is neither.
MUST_CHECK Status git_ref_read(Str contents, Str *out_ref, Str *out_id);

// The object id that `packed` (the contents of a `packed-refs` file) gives
// the ref `ref` ("refs/heads/main"), a view into `packed`. CX_ERR_NOT_FOUND if
// it does not list the ref; CX_ERR_INVALID_ARG if its line for the ref does
// not start with an object id.
MUST_CHECK Status git_packed_ref(Str packed, Str ref, Str *out_id);

// What `git blame --porcelain` says of a line: the commit that last changed
// it, and that commit's author and first line of message.
typedef struct GitBlame {
    Str id; // the commit's full id
    Str author;
    i64 time;   // when the author made it, in seconds since 1970-01-01T00:00:00Z
    i64 offset; // the author's time zone, in seconds east of UTC
    Str summary;
} GitBlame;

// Reads the first line `git blame --porcelain` gives in `data`: its commit,
// and the author, author-time, author-tz and summary of the header after it,
// as views into `data`. CX_ERR_INVALID_ARG if it does not start with an
// object id, or one of those is missing or not in git's format; `*out` is
// then empty.
MUST_CHECK Status git_blame_parse(Str data, GitBlame *out);

// The directory a `.git` file points to, as written in it ("gitdir: PATH"),
// a view into `file`. Relative to the directory the file is in. CX_ERR_INVALID_ARG
// if the contents are not that.
MUST_CHECK Status git_dir_pointer(Str file, Str *out);

#endif
