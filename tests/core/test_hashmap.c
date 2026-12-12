#include "core/hashmap.h"

#include "test.h"

void test_hashmap(void) {
    Arena a, small;
    HashMap strs, ints, tiny;
    isize v = -1, i, kept = 0;
    Status st = CX_OK;
    u8 *keys;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    hashmap_init(&strs, HASHMAP_STR);
    hashmap_init(&ints, HASHMAP_INT);

    CHECK(!hashmap_get(&strs, hashkey_str(S("a")), &v) && v == 0);
    CHECK(hashmap_put(&a, &strs, hashkey_str(S("a")), 1) == CX_OK);
    CHECK(hashmap_put(&a, &strs, hashkey_str(S("")), 2) == CX_OK);
    CHECK(hashmap_put(&a, &strs, hashkey_str(S("ab")), 3) == CX_OK);
    CHECK(hashmap_get(&strs, hashkey_str(S("a")), &v) && v == 1);
    CHECK(hashmap_get(&strs, hashkey_str(S("")), &v) && v == 2);
    CHECK(hashmap_get(&strs, hashkey_str(S("ab")), &v) && v == 3);
    CHECK(!hashmap_get(&strs, hashkey_str(S("b")), &v));
    CHECK(hashmap_put(&a, &strs, hashkey_str(S("a")), 9) == CX_OK && strs.len == 3);
    CHECK(hashmap_get(&strs, hashkey_str(S("a")), &v) && v == 9);

    keys = arena_push(&a, 4000, 1);
    CHECK(keys != NULL);
    for (i = 0; i < 1000; i++) {
        u8 *k = keys + 4 * i;
        k[0] = 'k';
        k[1] = (u8)('0' + i / 100);
        k[2] = (u8)('0' + i / 10 % 10);
        k[3] = (u8)('0' + i % 10);
        CHECK(hashmap_put(&a, &strs, hashkey_str((Str){k, 4}), i) == CX_OK);
    }
    for (i = 0; i < 1000; i++) {
        CHECK(hashmap_get(&strs, hashkey_str((Str){keys + 4 * i, 4}), &v) && v == i);
    }
    CHECK(strs.len == 1003);

    CHECK(!hashmap_get(&ints, hashkey_int(0), &v));
    for (i = 0; i < 5000; i++) CHECK(hashmap_put(&a, &ints, hashkey_int((u64)i * 4096), i) == CX_OK);
    for (i = 0; i < 5000; i++) CHECK(hashmap_get(&ints, hashkey_int((u64)i * 4096), &v) && v == i);
    CHECK(!hashmap_get(&ints, hashkey_int(1), &v) && ints.len == 5000);
    CHECK(hashmap_put(&a, &ints, hashkey_int(UINT64_MAX), 7) == CX_OK);
    CHECK(hashmap_get(&ints, hashkey_int(UINT64_MAX), &v) && v == 7);

    // A table that cannot grow fails with the map as it was.
    CHECK(arena_init(&small, 64 * 1024) == CX_OK);
    hashmap_init(&tiny, HASHMAP_INT);
    for (i = 0; st == CX_OK && i < 100000; i++) {
        st = hashmap_put(&small, &tiny, hashkey_int((u64)i), i);
        if (st == CX_OK) kept = tiny.len;
    }
    CHECK(st == CX_ERR_OOM && tiny.len == kept && kept > 0);
    for (i = 0; i < kept; i++) CHECK(hashmap_get(&tiny, hashkey_int((u64)i), &v) && v == i);
    arena_destroy(&small);

    arena_destroy(&a);
}
