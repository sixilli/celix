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

// Start of the cluster that ends at byte `at`. Requires 0 < at <= s.len and
// `at` on a cluster boundary. The result is in [0, at).
isize grapheme_prev(Str s, isize at);

// As grapheme_prev, and also reports whether the answer is certain. Cluster
// rules only run forwards, so this looks back for a point where a boundary
// is guaranteed and segments from there. If it reaches the start of `s`
// without finding one, it has to assume `s` starts on a boundary, and sets
// `*out_certain` to false. A caller holding only part of a text can then
// retry with more of it.
isize grapheme_prev_checked(Str s, isize at, bool *out_certain);

// Columns one cluster occupies in a terminal: 0, 1 or 2. Control characters
// (including tab and newline) are 0; the renderer decides how to show them.
i32 grapheme_width(Str cluster);

// Number of clusters in `s`.
isize grapheme_count(Str s);

// Total display width of `s`.
isize grapheme_str_width(Str s);

// Version of the Unicode standard the tables implement, e.g. "18.0.0".
const char *grapheme_unicode_version(void);

#endif
