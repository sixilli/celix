// Str helpers: the ones that allocate, and comparisons beyond str_eq. The
// Str type itself lives in base.h.
#ifndef CELIX_CORE_STR_H
#define CELIX_CORE_STR_H

#include "base/base.h"
#include "mem/arena.h"

// A NUL-terminated string as a Str, without its NUL. For strings that
// are not literals (those are S("...")): S() refuses anything else, since
// sizeof would measure a pointer.
Str str_from_cstr(const char *s);

// True if `s` begins with `prefix`, byte for byte. Everything begins with
// the empty string.
bool str_starts_with(Str s, Str prefix);
// True if `x` and `y` are the same but for the case of ASCII letters: for
// names that are defined in ASCII to be compared so (protocol headers,
// file-name endings on Windows). Other bytes must be equal.
bool str_eq_ascii_case(Str x, Str y);

MUST_CHECK Status str_copy(Arena *a, Str s, Str *out);
// NUL-terminated copy, for OS and library boundaries that require one.
MUST_CHECK Status str_to_cstr(Arena *a, Str s, char **out);
// out = a + b
MUST_CHECK Status str_concat(Arena *a, Str x, Str y, Str *out);
// out = parts[0] + sep + parts[1] + sep + ... An empty list gives an empty
// string.
MUST_CHECK Status str_join(Arena *a, const Str *parts, isize count, Str sep, Str *out);

#endif
