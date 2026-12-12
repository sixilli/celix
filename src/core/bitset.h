// Bitset: a fixed number of flags, one bit each, in an arena. For "which of
// these N things" where a bool array would be eight times the size.
#ifndef CELIX_CORE_BITSET_H
#define CELIX_CORE_BITSET_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct Bitset {
    u64 *words;
    isize bits;
} Bitset;

// A set of `bits` flags, all clear. CX_ERR_OOM if the arena cannot hold it;
// then `*out` is empty.
MUST_CHECK Status bitset_init(Arena *a, isize bits, Bitset *out);

// Each takes a position in [0, bits).
void bitset_set(Bitset *s, isize at);
void bitset_clear(Bitset *s, isize at);
bool bitset_test(const Bitset *s, isize at);

// The number of flags that are set.
isize bitset_count(const Bitset *s);

#endif
