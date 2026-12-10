// A ring of bytes: the last so many bytes of a stream that never ends, such
// as what a child process logs, kept in a buffer of fixed size.
#ifndef CELIX_CORE_BYTE_RING_H
#define CELIX_CORE_BYTE_RING_H

#include "base/base.h"
#include "mem/arena.h"

// All zeroes is a ring with no room; byte_ring_init gives it some.
typedef struct ByteRing {
    u8 *buf;
    isize cap;
    isize start; // where the oldest byte is
    isize len;   // how many bytes are held
} ByteRing;

// An empty ring over `buf`, which the caller keeps for as long as the ring
// is used. `cap` must be above zero.
void byte_ring_init(ByteRing *r, u8 *buf, isize cap);
// Adds bytes at the end. When they do not fit, the oldest go.
void byte_ring_write(ByteRing *r, Str bytes);
// A copy of what is held, oldest first, in `a`. `out` is empty on failure.
MUST_CHECK Status byte_ring_read(const ByteRing *r, Arena *a, Str *out);

#endif
