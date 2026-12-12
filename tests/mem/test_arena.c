#include "mem/arena.h"

#include "test.h"

void test_arena(void) {
    Arena a;
    ArenaMark mark;
    u8 *p, *q;
    u64 *aligned;
    usize i;
    int all_zero = 1;

    CHECK(arena_init(&a, 0) == CX_ERR_INVALID_ARG);
    CHECK(arena_init(&a, MB(1)) == CX_OK);
    CHECK(a.reserved >= MB(1));

    p = arena_push(&a, 3, 1);
    CHECK(p != NULL);
    aligned = arena_push(&a, sizeof(u64), _Alignof(u64));
    CHECK(aligned != NULL);
    CHECK(((usize)aligned & (_Alignof(u64) - 1)) == 0);

    // Grows across several commit chunks and the memory is writable.
    q = arena_push(&a, KB(200), 1);
    CHECK(q != NULL);
    if (q) {
        memset(q, 0xAB, KB(200));
        CHECK(q[KB(200) - 1] == 0xAB);
    }

    mark = arena_mark(&a);
    CHECK(arena_push(&a, 100, 1) != NULL);
    arena_rewind(mark);
    CHECK(a.used == mark.used);

    // Zeroed pushes are zero even over memory that was dirtied before.
    arena_reset(&a);
    CHECK(a.used == 0);
    p = arena_push_zero(&a, KB(4), 1);
    CHECK(p != NULL);
    for (i = 0; p && i < KB(4); i++) {
        if (p[i] != 0) all_zero = 0;
    }
    CHECK(all_zero);

    // Only the most recent block can grow in place.
    arena_reset(&a);
    p = arena_push(&a, 100, 1);
    q = arena_push(&a, 100, 1);
    CHECK(p && q);
    CHECK(!arena_try_extend(&a, p, 100, 200));
    CHECK(a.used == 200);
    CHECK(arena_try_extend(&a, q, 100, KB(300)));
    CHECK(a.used == 100 + KB(300));
    if (q) {
        q[KB(300) - 1] = 1; // the extension is committed
        CHECK(q[KB(300) - 1] == 1);
    }
    CHECK(!arena_try_extend(&a, q, KB(300), MB(2))); // beyond the reservation
    CHECK(!arena_try_extend(&a, NULL, 0, 10));
    CHECK(a.used == 100 + KB(300));

    // What it holds: what it handed out, up to its top, and nothing else.
    {
        u8 outside = 0;
        CHECK(arena_holds(&a, p) && arena_holds(&a, a.base + a.used - 1));
        CHECK(!arena_holds(&a, a.base + a.used) && !arena_holds(&a, &outside));
        CHECK(!arena_holds(&a, NULL));
    }

    // Exhaustion and overflow report failure instead of crashing.
    CHECK(arena_push(&a, MB(2), 1) == NULL);
    CHECK(arena_push_array(&a, 16, SIZE_MAX / 8, 8) == NULL);
    CHECK(a.peak >= KB(200));

    arena_destroy(&a);
    CHECK(a.base == NULL);
}
