#include "mem/arena.h"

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

void test_arena(void) {
    Arena a;
    ArenaMark mark;
    u8 *p, *q;
    u64 *aligned;
    usize i;
    int all_zero = 1;

    CHECK(arena_init(&a, 0) == CX_ERR_INVALID_ARG);
    CHECK(arena_init(&a, SIZE_MAX) == CX_ERR_INVALID_ARG);
    CHECK(arena_init(&a, SIZE_MAX - KB(64) + 2) == CX_ERR_INVALID_ARG);
    CHECK(arena_init(&a, MB(1)) == CX_OK);
    CHECK(a.reserved >= MB(1));

    p = arena_push(&a, 3, 1);
    CHECK(p != NULL);
#if TEST_ASAN
    CHECK(p && !__asan_address_is_poisoned(p + 2));
    CHECK(p && __asan_address_is_poisoned(p + 3));
#endif
    aligned = arena_push(&a, sizeof(u64), _Alignof(u64));
    CHECK(aligned != NULL);
    CHECK(((usize)aligned & (_Alignof(u64) - 1)) == 0);
#if TEST_ASAN
    // Alignment padding between p[0..3) and aligned[8..16) stays poisoned.
    CHECK(p && __asan_address_is_poisoned(p + 3));
    CHECK(aligned && !__asan_address_is_poisoned(aligned));
#endif

    // Maximum supported alignment (4 KiB, smallest OS page size).
    q = arena_push(&a, 16, KB(4));
    CHECK(q != NULL);
    CHECK(((usize)q & (KB(4) - 1)) == 0);

    // Grows across several commit chunks and the memory is writable.
    q = arena_push(&a, KB(200), 1);
    CHECK(q != NULL);
    if (q) {
        memset(q, 0xAB, KB(200));
        CHECK(q[KB(200) - 1] == 0xAB);
    }

    mark = arena_mark(&a);
    p = arena_push(&a, 100, 1);
    CHECK(p != NULL);
#if TEST_ASAN
    CHECK(p && !__asan_address_is_poisoned(p));
    CHECK(p && !__asan_address_is_poisoned(p + 99));
#endif
    arena_rewind(mark);
    CHECK(a.used == mark.used);
#if TEST_ASAN
    // Rewound bytes are poisoned; bytes before the mark stay addressable.
    CHECK(q && !__asan_address_is_poisoned(q + KB(200) - 1));
    CHECK(p && __asan_address_is_poisoned(p + 16));
    CHECK(p && __asan_address_is_poisoned(p + 99));
#endif

    // Rewinding while keeping a slice from inside the rewound region.
    arena_reset(&a);
    p = arena_push(&a, 3, 1);
    mark = arena_mark(&a);
    CHECK(arena_push(&a, 40, 1) != NULL);
    q = arena_push(&a, 12, 1);
    CHECK(p && q);
    if (q) memcpy(q, "hello world!", 12);
    q = arena_rewind_keep(mark, q, 12, 8);
    CHECK(q != NULL && ((usize)q & 7) == 0);
    CHECK(q && memcmp(q, "hello world!", 12) == 0);
    CHECK(a.used == 8 + 12);
#if TEST_ASAN
    CHECK(p && !__asan_address_is_poisoned(p + 2));
    CHECK(p && __asan_address_is_poisoned(p + 3));
    CHECK(q && !__asan_address_is_poisoned(q));
    CHECK(q && !__asan_address_is_poisoned(q + 11));
    CHECK(q && __asan_address_is_poisoned(q + 12));
    CHECK(q && __asan_address_is_poisoned(q + 32));
#endif

    // Zeroed pushes are zero even over memory that was dirtied before.
    arena_reset(&a);
    CHECK(a.used == 0);
#if TEST_ASAN
    CHECK(__asan_address_is_poisoned(a.base));
    CHECK(__asan_address_is_poisoned(a.base + KB(4)));
#endif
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
        q[KB(300) - 1] = 1; // the extension is committed and unpoisoned
        CHECK(q[KB(300) - 1] == 1);
    }
#if TEST_ASAN
    CHECK(q && __asan_address_is_poisoned(q + KB(300)));
#endif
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
