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
// True if `s` ends with `suffix`, likewise.
bool str_ends_with(Str s, Str suffix);

// The place of the first `needle` in `s`, byte for byte; -1 if there is none.
// The empty string is found at 0.
isize str_find(Str s, Str needle);
// str_find, with the case of ASCII letters not counting (str_eq_ascii_case).
isize str_find_ascii_case(Str s, Str needle);
// `s` without the spaces, tabs and line breaks at its ends, as a view into it.
Str str_trim(Str s);
// Orders `x` and `y` byte by byte, as unsigned values, a prefix before the
// longer string: negative if `x` comes first, positive if `y` does, 0 if
// they are equal.
int str_compare(Str x, Str y);
// True if `x` and `y` are the same but for the case of ASCII letters: for
// names that are defined in ASCII to be compared so (protocol headers,
// file-name endings on Windows). Other bytes must be equal.
bool str_eq_ascii_case(Str x, Str y);
// `c` with ASCII capitals turned into lower case; every other byte, including
// those of 0x80 and above, is returned unchanged.
u8 str_ascii_lower(u8 c);
// The value 0-15 of the hexadecimal digit `c` (either case), or -1 if it is not one.
int str_hex_digit(u8 c);
// The next word of `s` at or after byte `*at`, where words are runs of bytes
// other than a space, tab or line break; `*at` moves past it. At the end of the text the result
// is empty and `*at` is `s.len`. The result views `s`.
Str str_next_word(Str s, isize *at);
// True if `word` is one of the words of `list` (see str_next_word). An empty
// `word` is never one.
bool str_has_word(Str list, Str word);
// str_has_word, with the case of ASCII letters not counting (str_eq_ascii_case).
bool str_has_word_ascii_case(Str list, Str word);

// The pieces of a string between separators, walked one at a time with no
// allocation; each piece views the string. Start with str_split, then call
// str_split_next until it is false.
typedef struct StrSplit {
    Str rest;
    Str sep;
    bool done;
} StrSplit;

// An iterator over the pieces of `s` between the non-empty string `sep`. n
// separators give n + 1 pieces, empty ones included: "a,,b" is "a", "" and
// "b", and the empty string is one empty piece.
StrSplit str_split(Str s, Str sep);
// The next piece into `*out`; false, with `*out` empty, once all were given.
bool str_split_next(StrSplit *it, Str *out);

MUST_CHECK Status str_copy(Arena *a, Str s, Str *out);
// NUL-terminated copy, for OS and library boundaries that require one.
MUST_CHECK Status str_to_cstr(Arena *a, Str s, char **out);
// out = a + b
MUST_CHECK Status str_concat(Arena *a, Str x, Str y, Str *out);
// out = parts[0] + sep + parts[1] + sep + ... An empty list gives an empty
// string.
MUST_CHECK Status str_join(Arena *a, const Str *parts, isize count, Str sep, Str *out);
// out = s repeated `times` times; empty if `times` is not positive.
// CX_ERR_OVERFLOW if the result could not be addressed.
MUST_CHECK Status str_repeat(Arena *a, Str s, isize times, Str *out);

#endif
