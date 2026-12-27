// Glob: matching a path against a shell-style pattern, as .gitignore files
// and file-name rules use them.
//
//   ?       any one character except '/'
//   *       any run of characters except '/', possibly empty
//   **      any run of characters including '/': "a/**/b" matches a/b and
//           a/x/y/b, a leading "**/" matches in any directory, a trailing
//           "/**" matches everything inside
//   [abc]   one of these characters; [a-z] a range; [!abc] or [^abc] none
//           of them. Never matches '/'.
//   \x      the character x itself
//
// The pattern must match the whole of the text. Both use '/' between
// directories whatever the platform. Matching is exact about letter case.
#ifndef CELIX_CORE_GLOB_H
#define CELIX_CORE_GLOB_H

#include "base/base.h"

bool glob_match(Str pattern, Str text);

// True if `pattern` holds an unescaped glob wildcard: `*`, `?`, a closed
// `[...]` character class, or a closed `{a,b}` alternation with a comma.
bool glob_is_pattern(Str pattern);

// Matches `pattern` (`*`, `**`, `?`, `[...]`, `{a,b}` and `\x`) against a
// `/`-separated `path`, with ASCII smart case (case-insensitive unless
// `pattern` contains an ASCII capital letter):
//   - without `/`, against the path's base name (`*.go` matches `a/b.go`);
//   - with a leading `/`, anchored to the start of `path`;
//   - with `/` elsewhere, from the start of `path` (score 0) or after any
//     `/` in `path` (score -1).
// When `hits` is not NULL (`path.len` entries), sets the bytes matched by
// non-`*` parts of `pattern` to true, leaving any existing true entries intact.
bool glob_match_path(Str pattern, Str path, i32 *out_score, bool *hits);

#endif
