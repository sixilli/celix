#include "core/hash.h"

#include "test.h"

#define HASH_TEST_WANT 0xB977E2056075A196ULL

void test_hash(void) {
    Str all = S("The quick brown fox jumps over the lazy dog, twice over.");
    u64 whole = hash_bytes(all);
    isize cut, cut2;
    bool same = true;

    // However the bytes are cut, the hash is that of the whole.
    for (cut = 0; cut <= all.len; cut++) {
        for (cut2 = cut; cut2 <= all.len; cut2++) {
            Hash h = hash_start();
            hash_add(&h, (Str){all.ptr, cut});
            hash_add(&h, (Str){all.ptr + cut, cut2 - cut});
            hash_add(&h, (Str){all.ptr + cut2, all.len - cut2});
            if (hash_end(&h) != whole) same = false;
        }
    }
    CHECK(same);

    // The same on every platform (logs written on one are read on another),
    // and different for a byte changed, one added, or a zero byte where
    // there was none.
    CHECK(hash_bytes(all) == HASH_TEST_WANT);
    CHECK(hash_bytes(S("abc")) != hash_bytes(S("abd")));
    CHECK(hash_bytes(S("abc")) != hash_bytes(S("abc ")));
    CHECK(hash_bytes((Str){(const u8 *)"a\0", 2}) != hash_bytes(S("a")));
}
