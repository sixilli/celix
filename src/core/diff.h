// Diff: the lines in which one text differs from another, as hunks, and
// what each line of the newer text is to the older (added, changed, or
// next to something removed).
//
// A line is its bytes up to and including its line break; the last line of
// a text that does not end in a line break has none, and an empty text has
// no lines. Two lines are the same when their bytes before the line break
// are, and either both have a line break or neither has: "\r\n" and "\n"
// count as the same line break, so that a file checked out with one and
// stored with the other does not differ everywhere.
#ifndef CELIX_CORE_DIFF_H
#define CELIX_CORE_DIFF_H

#include "base/base.h"
#include "mem/arena.h"

// Where the two texts differ: lines [old_from, old_to) of the old text were
// replaced by lines [new_from, new_to) of the new. Either range may be empty
// (lines added, or lines removed), not both.
typedef struct DiffHunk {
    isize old_from;
    isize old_to;
    isize new_from;
    isize new_to;
} DiffHunk;

// The work diff_lines does by default before it settles for a coarser
// answer: about 8 million steps (a step is a pair of lines compared, or one
// place tried on the edit graph), some tens of milliseconds. The record of
// the search takes at most 4 bytes a step, 32 MB.
#define DIFF_WORK_DEFAULT (1 << 23)

// The hunks that turn `old` into `new_text`, in ascending order, none
// touching another, in `perm`: `*out_count` of them. The lines both texts
// begin and end with are left out first; what is left between is diffed
// line by line (Myers' algorithm), which finds the fewest lines added and
// removed. If that would take more than `work_limit` steps
// (DIFF_WORK_DEFAULT, or fewer), the answer is one hunk from the first line
// that differs to the last: coarser, still correct, and `*out_exact` is
// false. Time is in proportion to the texts' length plus the steps taken;
// `scratch` holds about 40 bytes for each line between the common start and
// end, and the record of the search, and is left as it was found. Each text
// has fewer than 2^30 lines. CX_ERR_OOM if an arena runs out; then there are
// no hunks.
MUST_CHECK Status diff_lines(Arena *perm, Arena *scratch, Str old, Str new_text, isize work_limit,
                             DiffHunk **out_hunks, isize *out_count, bool *out_exact);

// What the diff gutter shows beside a line of the new text.
typedef enum DiffMark {
    DIFF_MARK_NONE,
    DIFF_MARK_ADDED,   // the line is new
    DIFF_MARK_CHANGED, // the line replaced others
    DIFF_MARK_REMOVED, // lines were removed just before it
    DIFF_MARK_COUNT
} DiffMark;

// The mark of line `line` of the new text, for the hunks diff_lines gave.
DiffMark diff_mark(const DiffHunk *hunks, isize count, isize line);

// The line of the old text that line `line` of the new text is, for the
// hunks diff_lines gave; -1 if it is not in the old text (added or changed).
isize diff_old_line(const DiffHunk *hunks, isize count, isize line);

// The first hunk whose new lines start after line `line` (forward), or the
// last that starts before it (backward): its index, or -1 if there is none.
isize diff_hunk_near(const DiffHunk *hunks, isize count, isize line, bool forward);

#endif
