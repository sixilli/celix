// Ignore: which files a project's ignore files say to leave out.
//
// The rules are those of .gitignore, which .ignore files share:
//   - one pattern a line; blank lines and lines starting with # are skipped;
//   - a pattern with no '/' in it (other than at its end) matches a name in
//     any directory below the ignore file; otherwise it is relative to the
//     ignore file's own directory;
//   - a trailing '/' restricts the pattern to directories;
//   - a leading '!' takes back a match made by an earlier pattern;
//   - when several patterns match, the last one decides.
// Patterns are globs (core/glob.h).
//
// An IgnoreSet is filled from the ignore files met on the way down a
// directory tree and asked about each entry in turn. A caller that does
// not go into ignored directories gets git's behaviour for the files in
// them for free, and that is the only way this module provides it: an
// entry is judged by its own path alone, not by its parents'.
//
// Finding the files that feed a set (the parents' ignore files, git's own)
// is the caller's business: this module only judges paths.
#ifndef CELIX_CORE_IGNORE_H
#define CELIX_CORE_IGNORE_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct IgnoreRule {
    Str pattern;   // as a glob, without the '!' and the slashes at its ends
    Str base;      // the directory the rule is relative to; "" for the top
    bool negate;   // takes back an earlier match
    bool dir_only; // matches directories only
    bool anchored; // relative to `base`, rather than a name at any depth
} IgnoreRule;

typedef struct IgnoreSet {
    IgnoreRule *items;
    isize len;
    isize cap;
} IgnoreSet;

// Adds the rules in `text`, the contents of an ignore file that lives in
// directory `base` ("" for the top; otherwise a path with '/' separators
// and none at either end). The rules are views into `text` and `base`,
// which must outlive the set; the list itself grows in `a`. To forget the
// rules of a directory on the way back up, set `set->len` back to what it
// was before.
MUST_CHECK Status ignore_add(Arena *a, IgnoreSet *set, Str base, Str text);

// True if the entry at `path` (relative to the top, '/' separators) is
// ignored.
bool ignore_matches(const IgnoreSet *set, Str path, bool is_dir);

#endif
