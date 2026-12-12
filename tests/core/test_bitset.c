#include "core/bitset.h"

#include "test.h"

void test_bitset(void) {
    Arena a;
    Bitset s, empty;

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    CHECK(bitset_init(&a, 130, &s) == CX_OK && s.bits == 130 && bitset_count(&s) == 0);
    bitset_set(&s, 0);
    bitset_set(&s, 63);
    bitset_set(&s, 64);
    bitset_set(&s, 129);
    CHECK(bitset_test(&s, 0) && bitset_test(&s, 63) && bitset_test(&s, 64) && bitset_test(&s, 129));
    CHECK(!bitset_test(&s, 1) && !bitset_test(&s, 62) && !bitset_test(&s, 128));
    CHECK(bitset_count(&s) == 4);
    bitset_set(&s, 64);
    CHECK(bitset_count(&s) == 4);
    bitset_clear(&s, 64);
    CHECK(!bitset_test(&s, 64) && bitset_test(&s, 63) && bitset_count(&s) == 3);

    CHECK(bitset_init(&a, 0, &empty) == CX_OK && bitset_count(&empty) == 0);
    CHECK(bitset_init(&a, (isize)1 << 50, &empty) == CX_ERR_OOM && empty.bits == 0);

    arena_destroy(&a);
}
