#include "core/hash.h"

#include "core/num.h"

#define HASH_K1 0x87C37B91114253D5ULL
#define HASH_K2 0x4CF5AD432745937FULL

static u64 load_le64(const u8 *p) {
    return (u64)p[0] | (u64)p[1] << 8 | (u64)p[2] << 16 | (u64)p[3] << 24 | (u64)p[4] << 32 |
           (u64)p[5] << 40 | (u64)p[6] << 48 | (u64)p[7] << 56;
}

static u64 mix_word(u64 state, u64 word) {
    word *= HASH_K1;
    word = (word << 31) | (word >> 33);
    state ^= word * HASH_K2;
    return ((state << 27) | (state >> 37)) * 5 + 0x52DCE729;
}

void hash_add(Hash *h, Str bytes) {
    isize at = 0, have = (isize)(h->total % 8);
    if (bytes.len == 0) return;
    h->total += (u64)bytes.len;
    if (have > 0) {
        isize take = num_min(8 - have, bytes.len);
        memcpy(h->tail + have, bytes.ptr, (usize)take);
        at = take;
        if (have + take < 8) return;
        h->state = mix_word(h->state, load_le64(h->tail));
    }
    for (; at + 8 <= bytes.len; at += 8) h->state = mix_word(h->state, load_le64(bytes.ptr + at));
    if (at < bytes.len) memcpy(h->tail, bytes.ptr + at, (usize)(bytes.len - at));
}

u64 hash_end(const Hash *h) {
    u64 x = h->state, last = 0;
    isize have = (isize)(h->total % 8), i;
    for (i = 0; i < have; i++) last |= (u64)h->tail[i] << (8 * i);
    if (have > 0) x = mix_word(x, last);
    x ^= h->total;
    x = (x ^ (x >> 33)) * 0xFF51AFD7ED558CCDULL;
    x = (x ^ (x >> 33)) * 0xC4CEB9FE1A85EC53ULL;
    return x ^ (x >> 33);
}

u64 hash_bytes(Str bytes) {
    Hash h = hash_start();
    hash_add(&h, bytes);
    return hash_end(&h);
}
