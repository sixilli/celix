// Column index: the display columns of positions in a long line found
// without walking the line from its start. It keeps the columns of some
// cluster starts of the line it was last asked about, found on the way to
// earlier answers, and walks (text_column_walk) only from the nearest of them
// before what is asked.
#ifndef CELIX_CORE_COLUMN_INDEX_H
#define CELIX_CORE_COLUMN_INDEX_H

#include "base/base.h"
#include "core/rope.h"
#include "core/text.h"

// How many points an index keeps, and the bytes between them to begin with;
// when the points fill the line so far, every other one goes and the spacing
// doubles.
#define COLUMN_INDEX_POINTS 512
#define COLUMN_INDEX_STEP ((isize)KB(4))

// Point k is a cluster start of the line starting at `line_start`, no
// further than k * `step` bytes into it and no more than a cluster short of
// that, at column `column[k]` as text_column_at counts with `cols`; point 0
// is the line's start. Zeroed, it knows nothing. Valid for one text: its
// owner calls column_index_forget when the text changes.
typedef struct ColumnIndex {
    isize count; // 0 for an index of no line
    isize line_start;
    TextColumns cols;
    isize step;
    isize pos[COLUMN_INDEX_POINTS];
    isize column[COLUMN_INDEX_POINTS];
} ColumnIndex;

// Forgets what depends on text at or after `valid_to`, the position before
// which the text is as it was when it was found: the whole index if its line
// started after it, otherwise the points whose character reaches it.
void column_index_forget(ColumnIndex *ci, isize valid_to);

// text_column_at(r, at, cols), walked from the nearest point at or before
// `at` that `ci` has, or can find: the points from there to `at` are added on
// the way. `ci` is made over if it is for another line or other columns.
isize column_index_column(ColumnIndex *ci, Rope r, isize at, TextColumns cols);

#endif
