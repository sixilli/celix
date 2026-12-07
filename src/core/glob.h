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

#endif
