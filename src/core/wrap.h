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
// Nothing here remembers anything: what is known of a line's rows is worked
// out again from its start, or from a row start the caller already has.
#ifndef CELIX_CORE_WRAP_H
#define CELIX_CORE_WRAP_H

#include "base/base.h"
#include "core/rope.h"

// The most columns a row is left short of its width to break between words.
#define WRAP_REACH_MAX 20
// The columns of the mark that ends a continuation's prefix: an arrow and a
// space.
#define WRAP_MARK_COLUMNS 2

// The columns a continuation of the line starting at `line_start` begins
// with: the line's indentation and WRAP_MARK_COLUMNS, but never more than
// half of `width`, so that the text keeps at least half. Reads no more of
// the indentation than that.
i32 wrap_prefix(Rope r, isize line_start, i32 width, i32 tab_width);

// The row that starts at `from`, in a line whose text ends at `line_end`,
// with `room` columns for its text (at least 1). True if the line goes on
// in another row, whose start is then `*out_next`; false if this row holds
// the end of the line, with `*out_next` set to `line_end`.
bool wrap_row(Rope r, isize from, isize line_end, i32 room, i32 tab_width, isize *out_next);

// The start of the row that holds `pos`. Walks the line from its start.
isize wrap_row_start(Rope r, isize pos, i32 width, i32 tab_width);

// Moves `*row`, a row start, `count` rows down (up, if negative), across
// lines, stopping at the text's first or last row. Returns the rows moved,
// negative going up.
isize wrap_step(Rope r, isize *row, isize count, i32 width, i32 tab_width);

// The rows from the row starting at `from` down to the row that holds `to`,
// which is not before it; `limit` if there are more.
isize wrap_count(Rope r, isize from, isize to, isize limit, i32 width, i32 tab_width);

// The position drawn at `column` of the row starting at `row`, counting the
// prefix of a continuation: the row's first cluster for a column in the
// prefix; the cluster covering the column; past the row's text, its last
// cluster if the line goes on, otherwise the end of the line.
isize wrap_at_column(Rope r, isize row, isize column, i32 width, i32 tab_width);

// `count` rows down (up, if negative) from `pos`, keeping the screen column
// where the rows allow, as motion_down does for lines. `*goal_column`
// carries the column aimed for, counting a continuation's prefix; pass a
// negative value to start a run. `pos` itself if there is no row to go to.
isize wrap_move(Rope r, isize pos, isize count, i32 width, i32 tab_width, isize *goal_column);

#endif
