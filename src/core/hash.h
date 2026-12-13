// Hash: a 64-bit hash of bytes that tells texts apart, not one that
// withstands an adversary.
//
// The bytes may come in pieces: however a run of bytes is cut, hash_add over
// its pieces in order gives what one hash_add over the whole would. The
// result is the same on every platform. Eight bytes at a time, about a
// gigabyte in a fifth of a second.
#ifndef CELIX_CORE_HASH_H
#define CELIX_CORE_HASH_H

#include "base/base.h"

typedef struct Hash {
    u64 state;
    u64 total; // bytes added
    u8 tail[8]; // the last `total % 8` bytes added, not yet mixed in
} Hash;

static inline Hash hash_start(void) {
    Hash h = {0x9E3779B97F4A7C15ULL, 0, {0}};
    return h;
}

void hash_add(Hash *h, Str bytes);
// The hash of everything added. `h` may go on being added to.
u64 hash_end(const Hash *h);

// The hash of `bytes` in one piece.
u64 hash_bytes(Str bytes);

#endif
