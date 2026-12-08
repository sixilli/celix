// Path manipulation. Pure string work: nothing here touches the filesystem.
#ifndef CELIX_CORE_PATH_H
#define CELIX_CORE_PATH_H

#include "base/base.h"
#include "mem/arena.h"

static inline bool path_is_sep(u8 c) {
    return c == '/' || (CX_BACKSLASH_IS_SEP && c == '\\');
}

// out = dir + separator + name. No separator is added if `dir` already ends
// with one. An empty `dir` yields a copy of `name`.
MUST_CHECK Status path_join(Arena *a, Str dir, Str name, Str *out);

// True if the path says where it is by itself, whatever the current
// directory: it starts with a separator or, where there are drives, with
// a drive ("C:").
bool path_is_absolute(Str path);

// The same path written plainly, in `a`: separators are the system's and
// single, "." steps are dropped, and ".." steps take away the step before
// them (at the top of a full path there is nothing to take away, and they
// are dropped). "a/./b//../c" is "a/c"; a relative path that comes to
// nothing is ".". This is done on the text alone: where "b" is a link to
// somewhere else, "b/.." on disk is not "a", but here it is.
MUST_CHECK Status path_normalize(Arena *a, Str path, Str *out);

// The parts of a path, as views into it.
//
//   path               dir        base       extension
//   "src/core/rope.c"  "src/core" "rope.c"   "c"
//   "rope.c"           ""         "rope.c"   "c"
//   "/rope.tar.gz"     "/"        "rope.tar.gz" "gz"
//   "src/"             "src"      ""         ""
//   ".gitignore"       ""         ".gitignore" ""   (a leading dot is not an extension)
//
// The directory keeps its separator only when it is nothing else (a root).
Str path_dir(Str path);
Str path_base(Str path);
Str path_extension(Str path);

// The last `count` steps of a path (`count` > 0), as a view into it:
// "src/core/rope.c" is "rope.c" for 1 and "core/rope.c" for 2. A path with
// no more steps than that is returned whole. The step after a trailing
// separator is empty, as with path_base.
Str path_tail(Str path, isize count);

// Iterates the entries of a PATH-style list (separated by CX_PATH_LIST_SEP),
// skipping empty entries. Start with *cursor = 0. Returns false when there
// are no more entries. `out` is a view into `list`.
bool path_list_next(Str list, isize *cursor, Str *out);

#endif
