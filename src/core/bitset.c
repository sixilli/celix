#include "core/bitset.h"

Status bitset_init(Arena *a, isize bits, Bitset *out) {
    isize words = (bits + 63) / 64;
    *out = (Bitset){0};
    if (words > 0) {
        out->words = arena_push_array(a, sizeof(u64), (usize)words, _Alignof(u64));
        if (!out->words) return CX_ERR_OOM;
        memset(out->words, 0, (usize)words * sizeof(u64));
    }
    out->bits = bits;
    return CX_OK;
}

void bitset_set(Bitset *s, isize at) {
    ASSERT(at >= 0 && at < s->bits);
    s->words[at / 64] |= 1ULL << (at % 64);
}

void bitset_clear(Bitset *s, isize at) {
    ASSERT(at >= 0 && at < s->bits);
    s->words[at / 64] &= ~(1ULL << (at % 64));
}

bool bitset_test(const Bitset *s, isize at) {
    ASSERT(at >= 0 && at < s->bits);
    return (s->words[at / 64] >> (at % 64) & 1) != 0;
}

isize bitset_count(const Bitset *s) {
    isize i, n = 0;
    for (i = 0; i < (s->bits + 63) / 64; i++) {
        u64 w = s->words[i];
        while (w != 0) {
            w &= w - 1;
            n++;
        }
    }
    return n;
}
