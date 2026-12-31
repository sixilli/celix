#include "mem/pool.h"

#include "test.h"

#ifdef __SANITIZE_ADDRESS__
#define TEST_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TEST_ASAN 1
#else
#define TEST_ASAN 0
#endif
#else
#define TEST_ASAN 0
#endif

#if TEST_ASAN
#include <sanitizer/asan_interface.h>
#endif

typedef struct PoolTestNode {
    u64 value;
    struct PoolTestNode *next;
} PoolTestNode;

void test_pool(void) {
    Arena a;
    Pool pool, tiny;
    PoolTestNode *x, *y, *z, *again;
    u8 *byte_block;
    usize used_after_three;

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    pool_init(&pool, &a, sizeof(PoolTestNode), _Alignof(PoolTestNode));
    CHECK(pool.block_size >= sizeof(PoolTestNode));

    x = pool_alloc(&pool);
    y = pool_alloc(&pool);
    z = pool_alloc_zero(&pool);
    CHECK(x && y && z);
    CHECK(x != y && y != z && x != z);
    CHECK(((usize)x & (_Alignof(PoolTestNode) - 1)) == 0);
    CHECK(z && z->value == 0 && z->next == NULL);
    CHECK(pool.live == 3 && pool.total == 3);
    used_after_three = a.used;

    // Blocks are independent.
    if (x && y) {
        x->value = 1;
        y->value = 2;
        CHECK(x->value == 1 && y->value == 2);
    }

    // Freed blocks are reused, most recently freed first, without touching
    // the arena.
    pool_free(&pool, y);
    pool_free(&pool, x);
#if TEST_ASAN
    CHECK(__asan_address_is_poisoned(x));
    CHECK(__asan_address_is_poisoned(y));
    CHECK(!__asan_address_is_poisoned(z));
#endif
    CHECK(pool.live == 1);
    again = pool_alloc(&pool);
    CHECK(again == x);
#if TEST_ASAN
    CHECK(again && !__asan_address_is_poisoned(again));
#endif
    again = pool_alloc(&pool);
    CHECK(again == y);
    CHECK(a.used == used_after_three);
    CHECK(pool.live == 3 && pool.total == 3);

    // A block smaller than a pointer is rounded up so the free list fits.
    pool_init(&tiny, &a, 1, 1);
    CHECK(tiny.block_size >= sizeof(void *));
    byte_block = pool_alloc(&tiny);
    CHECK(byte_block != NULL);
    pool_free(&tiny, byte_block);
    CHECK(pool_alloc(&tiny) == byte_block);

    // Exhausting the arena reports failure.
    arena_destroy(&a);
    CHECK(arena_init(&a, KB(64)) == CX_OK);
    pool_init(&pool, &a, KB(48), 8);
    CHECK(pool_alloc(&pool) != NULL);
    CHECK(pool_alloc(&pool) == NULL);
    CHECK(pool.live == 1 && pool.total == 1);

    arena_destroy(&a);
}
