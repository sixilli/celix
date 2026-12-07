// Sort: putting an array in order. The one implementation of sorting.
#ifndef CELIX_CORE_SORT_H
#define CELIX_CORE_SORT_H

#include "base/base.h"

// Negative if `a` belongs before `b`, positive if after, 0 if either way
// round will do. `ctx` is whatever the caller passed to sort_array.
typedef int (*SortCompare)(const void *a, const void *b, void *ctx);

// Sorts `count` items of `size` bytes each, in place, using no memory
// beyond the array. Takes time proportional to n log n whatever the input.
// Items that compare equal may end up in either order: a comparison that
// must not leave that to chance should compare something else as well
// (their original positions, say).
void sort_array(void *items, isize count, usize size, SortCompare compare, void *ctx);

#endif
