// Soft wrap: where a line too long for its window is broken into rows on the
// screen, and how positions, rows and screen columns correspond.
//
// A row starts at a cluster boundary of a line. A line's first row starts at
// the line's start and has the whole `width` (the columns of text the window
// has, at least 1) for its text. Every later row of the line, a
// continuation, begins with wrap_prefix columns (the line's indentation and
// a mark) and has the rest. The columns of a row count from its first byte:
// a tab reaches to the next multiple of the tab width counted from where
// the row's text starts, which on a first row is the line's own column.
//
// A row ends after the last space or tab on it when that leaves no more than
// WRAP_REACH_MAX columns of the row empty, and no more than half of it;
// otherwise before the first cluster that does not fit (which, if it is a
// space or tab, then begins the next row). The end of a line
// (its line break, or the end of the text) takes one column, so that a
// cursor there has a cell. A row holds at least one cluster, however wide.
//
// A line longer than WRAP_ANCHOR_BYTES has forced row starts as well: one at
// the start of the cluster that holds each byte a multiple of
// WRAP_ANCHOR_BYTES from the line's start. The row before one ends there,
// however short that leaves it, and the rows after it depend on nothing
// before it; so the row that holds a position is found from the forced row
// start before the position, and what that costs is bounded by
// WRAP_ANCHOR_BYTES and not by the line's length. A line no longer than
// that has none, and where a row of any line starts still depends only on
// the text before wrap_row_extent of it, never on how long the line is.
//
// Every function that takes `virt` counts the virtual text it lists
// (core/virtual_text.h; NULL for none) among the columns: a piece and the
// cluster after it are one, which a row holds whole or not at all.
//
// The functions that take no WrapRows remember nothing: what is known of a
// line's rows is worked out again from its start, or from a row start the
// caller already has. A WrapRows, kept by the caller for one line, is what
// makes going back up a long line cost the rows moved and not the line's
// length: rows can only be found going forward, so the starts of some of
// them are kept.
#ifndef CELIX_CORE_WRAP_H
#define CELIX_CORE_WRAP_H

#include "base/base.h"
#include "core/rope.h"
#include "core/text.h"
#include "core/virtual_text.h"

// The most columns a row is left short of its width to break between words.
#define WRAP_REACH_MAX 20
// The columns of the mark that ends a continuation's prefix: an arrow and a
// space.
#define WRAP_MARK_COLUMNS 2
// The bytes between the forced row starts of a line, and so the length above
// which a line has any. 32 KB is several times the longest line that is
// written as a line (a paragraph of prose is a few kilobytes, a wide row of
// a table some ten), so those break between words only, as they always did;
// beyond it are minified or generated lines, where one row in some four
// hundred (at 80 columns) ending early is not noticed. Finding a row walks
// at most this much text, a quarter of a millisecond, where a line of 10 MB
// walked from its start took 70 ms. A smaller number buys shorter walks that
// are already short with more forced breaks in more lines; it must stay
// well above TEXT_CLUSTER_MAX, so that no two forced row starts fall in one
// cluster.
#define WRAP_ANCHOR_BYTES 32768
_Static_assert(WRAP_ANCHOR_BYTES >= 4 * TEXT_CLUSTER_MAX, "forced row starts must stay apart");

// The columns a continuation of the line starting at `line_start` begins
// with: the line's indentation and WRAP_MARK_COLUMNS, but never more than
// half of `width`, so that the text keeps at least half. Reads no more of
// the indentation than that.
i32 wrap_prefix(Rope r, isize line_start, i32 width, TextColumns cols);

// The row that starts at `from`, in a line whose text ends at `line_end`,
// with `room` columns for its text (at least 1). True if the line goes on
// in another row, whose start is then `*out_next`; false if this row holds
// the end of the line, with `*out_next` set to `line_end`.
bool wrap_row(Rope r, isize from, isize line_end, i32 room, TextColumns cols,
              const VirtualTexts *virt, isize *out_next);

// The start of the row that holds `pos`. Walks the line from the forced row
// start before `pos`, or from the line's start if there is none, or, if
// `known` is nearer, from `known`: a row start in the line of `pos` that is
// not after it, which the caller has from an earlier walk.
isize wrap_row_start(Rope r, isize pos, isize known, i32 width, TextColumns cols,
                     const VirtualTexts *virt);

// Moves `*row`, a row start, `count` rows down (up, if negative), across
// lines, stopping at the text's first or last row. Returns the rows moved,
// negative going up.
isize wrap_step(Rope r, isize *row, isize count, i32 width, TextColumns cols,
                const VirtualTexts *virt);

// The rows from the row starting at `from` down to the row that holds `to`,
// which is not before it; `limit` if there are more.
isize wrap_count(Rope r, isize from, isize to, isize limit, i32 width, TextColumns cols,
                 const VirtualTexts *virt);

// The position drawn at `column` of the row starting at `row`, counting the
// prefix of a continuation: the row's first cluster for a column in the
// prefix; the cluster covering the column, or following the virtual text
// that does; past the row's text, its last cluster if the line goes on,
// otherwise the end of the line.
isize wrap_at_column(Rope r, isize row, isize column, i32 width, TextColumns cols,
                     const VirtualTexts *virt);

// `count` rows down (up, if negative) from `pos`, keeping the screen column
// where the rows allow, as motion_down does for lines. `*goal_column`
// carries the column aimed for, counting a continuation's prefix and the
// virtual text before `pos`; pass a negative value to start a run. `pos`
// itself if there is no row to go to.
// `known` is as for wrap_row_start; moving up a row of the line from there
// looks no further back than it, if the rows asked for lie after it, so that
// the cost is the distance from `known` and not the length of the line.
isize wrap_move(Rope r, isize pos, isize count, isize known, i32 width, TextColumns cols,
                const VirtualTexts *virt, isize *goal_column);

// The rows of one line whose starts are known, numbered from 0 at the first
// of them: the line's start, or in a line with forced row starts the one
// before the position it was made for. Zeroed, it knows nothing. `grid`
// holds the start of every `stride`th row from the first, which is
// `grid[0]` (stride doubles when it fills); `near` the
// starts of a run of consecutive rows, numbers `near_first` and on, which
// is where the last lookup ended. Valid for one text, width, TextColumns and
// virtual text: the owner clears it when the width, TextColumns or virtual
// text changes and calls wrap_rows_forget when the text does.
#define WRAP_ROWS_GRID 256
#define WRAP_ROWS_NEAR 64

typedef struct WrapRows {
    isize grid_count;
    isize stride;
    isize grid[WRAP_ROWS_GRID];
    isize near_first;
    isize near_count;
    isize near[WRAP_ROWS_NEAR];
    isize walked; // rows looked at since it was made, so that tests can count the work
} WrapRows;

// The position before which the text, as it is, decides that a row starts
// at `row`: a line's start needs only what is before it; any other row
// start depends on the clusters after it that the row before looked at to
// break between words (WRAP_REACH_MAX of them and the one that did not fit),
// and the line's end, taken as one more, if they reach it.
isize wrap_row_extent(Rope r, isize row);

// Forgets the starts in `w` that depend on text at or after `valid_to`, the
// position before which the text is as it was when they were found.
void wrap_rows_forget(WrapRows *w, Rope r, isize valid_to);

// As wrap_row_start, from the nearest start `w` has before `pos`; what it
// walks is added to `w`, which is made over if it is of another line, or of
// a part of the line that `pos` is before or more than two forced row
// starts past.
isize wrap_rows_start(WrapRows *w, Rope r, isize pos, i32 width, TextColumns cols,
                      const VirtualTexts *virt);

// As wrap_step. Going up within a line, the row is found from the nearest
// start `w` has before it, not from the line's start.
isize wrap_rows_step(WrapRows *w, Rope r, isize *row, isize count, i32 width, TextColumns cols,
                     const VirtualTexts *virt);

// As wrap_move, without a `known`, but for the use of `w` as wrap_rows_step has.
isize wrap_rows_move(WrapRows *w, Rope r, isize pos, isize count, i32 width, TextColumns cols,
                     const VirtualTexts *virt, isize *goal_column);

#endif
