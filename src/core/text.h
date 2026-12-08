// Text: reading a rope as text rather than as bytes. Code points, grapheme
// clusters, lines and display columns at a byte position.
//
// This is where the rope (which knows only bytes and newlines) meets the
// Unicode modules (which know only contiguous strings). Motions, rendering
// and selections build on these functions and never touch chunks directly.
//
// All positions are byte offsets and are expected to lie on grapheme
// cluster boundaries unless stated.
#ifndef CELIX_CORE_TEXT_H
#define CELIX_CORE_TEXT_H

#include "base/base.h"
#include "core/rope.h"
#include "core/utf8.h"

// --- Code points -----------------------------------------------------------

// The code point starting at `at`. Requires 0 <= at < r.len.
Utf8Decoded text_codepoint_at(Rope r, isize at);
// Start of the code point that ends at `at`. Requires 0 < at <= r.len.
isize text_prev_codepoint(Rope r, isize at);

// --- Grapheme clusters -------------------------------------------------------

// End of the cluster starting at `at`; r.len if `at` is at the end.
isize text_next_grapheme(Rope r, isize at);
// Start of the cluster ending at `at`; 0 if `at` is at the start.
isize text_prev_grapheme(Rope r, isize at);
// Start of the cluster that holds the byte at `at`, which may be any byte
// of the text: for a position kept from before the text changed, which need
// no longer lie on a boundary. Past the end of the text, its end.
isize text_cluster_start(Rope r, isize at);

// Clusters longer than this many bytes are split, so that no input can make
// a single step unbounded. Real text is nowhere near it.
#define TEXT_CLUSTER_MAX 4096

// The bytes [from, to) as one string: a view straight into the rope when
// they lie within one chunk, otherwise a copy in `buf` (cut short at a
// code-point boundary if `buf` is too small).
// Requires 0 <= from <= to <= r.len.
Str text_slice(Rope r, isize from, isize to, u8 *buf, isize cap);

// --- Lines -------------------------------------------------------------------

// Start of the line containing `at`.
isize text_line_start(Rope r, isize at);
// End of the text of the line containing `at`: just before its line break
// ("\n" or "\r\n"), or r.len on the last line.
isize text_line_end(Rope r, isize at);
// Start of the next line; r.len if `at` is on the last line.
isize text_next_line_start(Rope r, isize at);

// --- Display columns -----------------------------------------------------------

// Columns the cluster [from, to) takes when drawn starting at `column`: its
// display width, except that a tab reaches to the next multiple of
// `tab_width`.
isize text_cluster_columns(Rope r, isize from, isize to, isize column, i32 tab_width);

// Column of `at` within its line, counting from 0, with wide characters
// counting 2 and a tab advancing to the next multiple of `tab_width`.
// Costs time proportional to the distance from the start of the line.
isize text_column_at(Rope r, isize at, i32 tab_width);
// The position on the line starting at `line_start` that is at `column`, or
// the nearest cluster boundary before it; the end of the line if the line is
// shorter.
isize text_at_column(Rope r, isize line_start, isize column, i32 tab_width);

// --- Character classes -----------------------------------------------------------

typedef enum CharClass {
    CHAR_EOL,   // line feed, carriage return
    CHAR_SPACE, // spaces and tabs
    CHAR_WORD,  // letters, digits, marks, underscore and other connectors
    CHAR_PUNCT  // everything else
} CharClass;

CharClass text_char_class(u32 codepoint);

// What kind of thing a word motion sees at a code point: TEXT_WORD_BLANK for
// spaces and tabs, TEXT_WORD_BREAK for line breaks, otherwise a value shared
// by characters that belong to the same kind of word. With `big`, all
// non-blank characters are one kind.
enum { TEXT_WORD_BREAK = -1, TEXT_WORD_BLANK = 0 };
int text_word_kind(u32 codepoint, bool big);

// The upper- or lower-case form of a code point; the code point itself if
// it has none. One code point in, one out: the few characters whose other
// case is longer (German sharp s) are left as they are.
u32 text_to_upper(u32 codepoint);
u32 text_to_lower(u32 codepoint);

#endif
