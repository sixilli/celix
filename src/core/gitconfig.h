// Git config: the one setting of a git configuration file the editor needs,
// core.excludesFile, found in the file's text.
//
// A configuration file is lines of sections ("[core]", "[core "name"]") and
// "key = value" entries, with "#" and ";" comments, values that may be
// quoted and carry backslash escapes, and a backslash at the end of a line
// to continue it. Section and key names are not case-sensitive. This reads
// no files and follows no "include": that is the caller's business.
#ifndef CELIX_CORE_GITCONFIG_H
#define CELIX_CORE_GITCONFIG_H

#include "base/base.h"
#include "mem/arena.h"

// The value of `excludesFile` in the `[core]` section of `text` (the last
// one, if it is given more than once), without its quotes and with its
// escapes resolved, in `a`. `*out_found` says whether there is one;
// `*out` is empty if not. An entry with no "=" (which git takes for a true
// value) is not a path and is passed over.
MUST_CHECK Status gitconfig_excludes_file(Arena *a, Str text, Str *out, bool *out_found);

#endif
