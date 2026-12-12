// Grapheme clusters ("user-perceived characters") and their display width.
//
// A cursor moves by grapheme cluster, never by byte or code point: an
// accented letter, a flag or a family emoji is several code points and one
// cluster. Boundaries follow Unicode's extended grapheme cluster rules
// (UAX #29); the Unicode tables come from utf8proc.
//
// Ill-formed UTF-8 is treated as U+FFFD, one cluster per ill-formed sequence
// (see core/utf8.h), so these functions accept any bytes.
#ifndef CELIX_CORE_GRAPHEME_H
#define CELIX_CORE_GRAPHEME_H

#include "base/base.h"

// End of the cluster that starts at byte `at`. Requires 0 <= at < s.len and
// `at` on a cluster boundary. The result is in (at, s.len].
isize grapheme_next(Str s, isize at);

// Start of the cluster that ends at byte `at`, and whether the answer is
// certain. Requires 0 < at <= s.len and `at` on a cluster boundary; the
// result is in [0, at). Cluster rules only run forwards, so this looks back
// for a point where a boundary is guaranteed and segments from there. If it
// reaches the start of `s`
// without finding one, it has to assume `s` starts on a boundary, and sets
// `*out_certain` to false. A caller holding only part of a text can then
// retry with more of it.
isize grapheme_prev_checked(Str s, isize at, bool *out_certain);

// Columns one cluster occupies in a terminal: 0, 1 or 2. Control characters
// (including tab and newline) are 0; the renderer decides how to show them.
// A character of East Asian ambiguous width (Unicode's class A: Greek and
// Cyrillic letters, many symbols, the box-drawing lines) is 1, or 2 if
// `ambiguous_wide`: how the terminal draws them, which every width the
// editor works out for one screen has to agree on (the `ambiguous-width`
// setting). Every function here that measures takes it.
i32 grapheme_width(Str cluster, bool ambiguous_wide);

// Total display width of `s`.
isize grapheme_str_width(Str s, bool ambiguous_wide);

// The longest start of `s`, in whole clusters, that is no wider than
// `columns` (>= 0), as a view into `s`.
Str grapheme_fit_head(Str s, isize columns, bool ambiguous_wide);

// The longest end of `s`, in whole clusters, that is no wider than `columns`
// (>= 0), as a view into `s`.
Str grapheme_fit_tail(Str s, isize columns, bool ambiguous_wide);

#endif
