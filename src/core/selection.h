// Selections: where the cursors are.
//
// A Range is a directed stretch of text from `anchor` (the end that stays
// put) to `head` (the end that moves). Both are byte offsets between bytes,
// so a range covers [min, max) and an empty range is a bare position.
// `goal` is the column a run of vertical moves aims the head at, so that
// each cursor keeps its own across shorter lines; negative when there is
// none. It is only meaningful while such a run lasts, which the caller
// keeps track of; ranges made anew have none.
//
// A Selection is one or more ranges, kept sorted and non-overlapping, one of
// which is the primary (the one the view follows). Every editing command
// applies to all ranges.
//
// This module knows nothing about text: whether a position falls on a
// grapheme boundary, or how wide a cursor is drawn, is the caller's concern.
#ifndef CELIX_CORE_SELECTION_H
#define CELIX_CORE_SELECTION_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct Range {
    isize anchor;
    isize head;
    isize goal;
} Range;

static inline Range range_new(isize anchor, isize head) {
    Range r = {anchor, head, -1};
    return r;
}

static inline Range range_point(isize at) {
    Range r = {at, at, -1};
    return r;
}

static inline isize range_from(Range r) {
    return r.anchor < r.head ? r.anchor : r.head;
}

static inline isize range_to(Range r) {
    return r.anchor < r.head ? r.head : r.anchor;
}

static inline isize range_len(Range r) {
    return range_to(r) - range_from(r);
}

static inline bool range_is_empty(Range r) {
    return r.anchor == r.head;
}

// An empty range counts as forward.
static inline bool range_is_forward(Range r) {
    return r.head >= r.anchor;
}

static inline bool range_eq(Range a, Range b) {
    return a.anchor == b.anchor && a.head == b.head;
}

// True if `b` can follow `a` in a normalised selection: it starts after `a`
// ends, or where `a` ends with neither of them empty (selection_normalize
// would otherwise merge the two, or put `b` first).
static inline bool range_apart(Range a, Range b) {
    isize a_to = range_to(a), b_from = range_from(b);
    return b_from > a_to || (b_from == a_to && !range_is_empty(a) && !range_is_empty(b));
}

// Always holds at least one range once built.
typedef struct Selection {
    Range *items;
    isize len;
    isize cap;
    isize primary; // index into items
} Selection;

static inline Range selection_primary(const Selection *s) {
    return s->items[s->primary];
}

// Builds a normalised selection from any ranges, in any order.
// CX_ERR_INVALID_ARG if there are none, a position is negative, or
// `primary` is not an index into them.
MUST_CHECK Status selection_from_ranges(Arena *a, const Range *ranges, isize count,
                                        isize primary, Selection *out);
MUST_CHECK Status selection_point(Arena *a, isize at, Selection *out);
MUST_CHECK Status selection_copy(Arena *a, const Selection *s, Selection *out);
// True if the two have the same ranges (range_eq) and the same primary.
bool selection_eq(const Selection *a, const Selection *b);

// Sorts the ranges, merges those that overlap, and keeps `primary` pointing
// at the range that contains the old primary. In place.
//
// Two ranges merge if they share text, or if one is empty and touches or
// lies inside the other. Two non-empty ranges that merely touch stay
// separate. A merged range takes its direction from the primary if the
// primary took part, otherwise from the earlier non-empty range.
void selection_normalize(Selection *s);

// The index of the first range that ends at or after `pos`, or `len` if
// none does. Relies on the selection being normalised (ends increase with
// the index), so it is a binary search.
isize selection_first_ending_at_or_after(const Selection *s, isize pos);

// True if the selection is normalised and lies within [0, doc_len].
bool selection_is_valid(const Selection *s, isize doc_len);

#endif
