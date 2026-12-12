// Virtual text: text drawn among the characters of a line that is not part of
// the document (a language server's inlay hints), and how it moves the screen
// columns of what comes after it.
//
// A piece is anchored at a cluster boundary `pos` of the text and is drawn
// just before the character there; at the end of a line, after its last
// character and before its line break. Pieces at one position are drawn in
// the order they are listed. A piece takes `columns` screen columns, and
// everything after it on its row moves right by as many: a tab after it
// reaches to the next tab stop counting them. Positions are the document's,
// so nothing that holds one (a cursor, a selection) is ever inside a piece.
//
// Walking a line, the pieces at a position and the character there are one
// unit: soft wrap never breaks a row between them, and a column of a piece is
// read as the character after it (wrap_at_column, view_byte_at).
#ifndef CELIX_CORE_VIRTUAL_TEXT_H
#define CELIX_CORE_VIRTUAL_TEXT_H

#include "base/base.h"
#include "core/strbuf.h"

// A piece that takes no `columns` (0) is not part of the line's layout: it
// is drawn after the end of the line's text, in whatever room the row has
// left, and moves nothing. Its `pos` is the line's end.
typedef struct VirtualText {
    isize pos;
    i32 columns; // its width on screen, the sum of its clusters' widths, or 0 (above)
    u8 kind;     // what it is, for its owner to style it by; nothing here reads it
    Str text;    // one line of UTF-8, each cluster of which has a width
} VirtualText;

// Pieces in ascending order of `pos`, those at one position in the order
// they are drawn. A NULL list, wherever one is taken, is an empty one.
typedef struct VirtualTexts {
    const VirtualText *items;
    isize count;
} VirtualTexts;

// The index of the first piece at `pos` or after it; the count if there is
// none. Binary search.
isize virtual_text_first(const VirtualTexts *v, isize pos);

// The columns the pieces at `pos` take together, 0 if there are none.
// `*io_index` says where to look from: -1 to search, or what the last call
// left in it, which for a position no lower than that call's costs a few
// steps and not a search. It is left at the first piece at `pos` or after it.
isize virtual_text_at(const VirtualTexts *v, isize pos, isize *io_index);

// The columns the pieces at positions in [from, to) take together.
isize virtual_text_columns_in(const VirtualTexts *v, isize from, isize to);

// Appends `label` to `out` as a piece's text: a line break or other control
// character becomes a space, bytes that are not UTF-8 become U+FFFD, and a
// cluster with no width of its own is left out. What would pass
// `max_columns` is cut, and the text ends in "…" (one column of the
// maximum). `*out_columns` is the width of what was appended, 0 for an empty
// label, counted as grapheme_width does with `ambiguous_wide`. On failure
// `out` holds what was appended before it and `*out_columns` is 0.
MUST_CHECK Status virtual_text_append_label(StrBuf *out, Str label, i32 max_columns,
                                            bool ambiguous_wide, i32 *out_columns);

#endif
