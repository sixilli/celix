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

// `path` with a leading "~" (alone, or followed by a separator) replaced by
// `home`, as a shell does. "~user/x", a "~" anywhere else and an empty `home`
// leave the path as it is. Where nothing is replaced, `out` is `path`
// itself, not a copy; otherwise it is allocated in `a`.
MUST_CHECK Status path_expand_home(Arena *a, Str path, Str home, Str *out);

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

// The program a script's first line names, as a view into it: "sh" for
// "#!/bin/sh", and "node" for "#!/usr/bin/env -S FOO=1 node --inspect" (env's
// options and assignments are passed over). Empty if `line` is not a "#!"
// line or names nothing. Any version in the name stays: "python3.11".
Str path_interpreter(Str line);

// The last `count` steps of a path (`count` > 0), as a view into it:
// "src/core/rope.c" is "rope.c" for 1 and "core/rope.c" for 2. A path with
// no more steps than that is returned whole. The step after a trailing
// separator is empty, as with path_base.
Str path_tail(Str path, isize count);

// Whether `path` is `base` or lies inside it, comparing whole steps, any
// separator matching any other and a run of them after `base` skipped. If
// so, `out` is the part of `path` below `base` as a view into it ("." when
// they are the same place);
// otherwise `out` is `path` itself. Text only: neither is made plain first
// (path_normalize does that), and where the system ignores the case of ASCII
// letters (Windows), so does this. An empty `base` contains nothing.
bool path_relative(Str path, Str base, Str *out);

// Shortens, in place, every path in the `len` bytes of `text` that lies
// below `root` or else below `home`, as a person would write it: one below
// `root` loses `root` and the separators after it ("src/a.c"), one below
// `home` has `home` replaced by "~" ("~/notes/x.md"). A path counts where it
// starts a word (the byte before it is not path-like, as path_around has
// it, and not ':', which keeps URIs whole) and goes on past `root` or
// `home` to something path-like; `root` or `home` alone stays. Steps are
// compared as path_relative compares them. An empty `root` or `home`, or
// one that is only a separator, is not used. Returns the new length, never
// more than `len`. Neither `root` nor `home` may lie in `text`.
isize path_shorten_text(u8 *text, isize len, Str root, Str home);

// The run of path-like characters in `line` that holds the byte at `at`, as
// a view into `line`; empty if that byte is not one. Path-like are ASCII
// letters and digits, any byte of a multi-byte character, a separator, and
// `_ - . ~ + @ % #`. So "see ./src/a.c, then" around the `s` of "src" is
// "./src/a.c". Requires 0 <= at < line.len.
Str path_around(Str line, isize at);

// Iterates the entries of a PATH-style list (separated by CX_PATH_LIST_SEP),
// skipping empty entries. Start with *cursor = 0. Returns false when there
// are no more entries. `out` is a view into `list`.
bool path_list_next(Str list, isize *cursor, Str *out);

#endif
