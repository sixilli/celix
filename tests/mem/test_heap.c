#include "mem/heap.h"

#include "test.h"

void test_heap(void) {
    Arena a;
    Heap heap;
    u8 *x, *y, *grown, *again, *big;
    usize arena_used, i;
    bool kept = true;

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    heap_init(&heap, &a, MB(1));

    x = heap_resize(&heap, NULL, 0, 40);
    y = heap_resize(&heap, NULL, 0, 40);
    CHECK(x && y && x != y);
    CHECK(((usize)x & 15) == 0 && ((usize)y & 15) == 0);
    CHECK(heap.used == 96); // two blocks of the 48-byte class

    // Within its class a block grows where it is.
    CHECK(heap_resize(&heap, x, 40, 48) == x);

    // Past its class it moves, with what it held, and its old place serves
    // the next block of that class without touching the arena.
    if (x) memset(x, 0x5A, 48);
    grown = heap_resize(&heap, x, 48, 3000);
    CHECK(grown && grown != x);
    for (i = 0; grown && i < 48; i++) kept = kept && grown[i] == 0x5A;
    CHECK(kept);
    arena_used = a.used;
    again = heap_resize(&heap, NULL, 0, 33);
    CHECK(again == x && a.used == arena_used);

    // A class's size is at most a quarter over what was asked for.
    CHECK(heap.used >= 96 + 3000 && heap.used <= 96 + 3000 + 3000 / 4);

    // Giving blocks back.
    CHECK(heap_resize(&heap, grown, 3000, 0) == NULL);
    CHECK(heap_resize(&heap, again, 33, 0) == NULL);
    CHECK(heap_resize(&heap, y, 40, 0) == NULL);
    CHECK(heap_resize(&heap, NULL, 0, 0) == NULL);
    CHECK(heap.used == 0 && heap.peak >= 96 + 3000);

    // The limit refuses, and leaves the block as it was.
    big = heap_resize(&heap, NULL, 0, KB(600));
    CHECK(big != NULL);
    if (big) big[KB(600) - 1] = 7;
    CHECK(heap_resize(&heap, big, KB(600), MB(2)) == NULL);
    CHECK(heap_resize(&heap, NULL, 0, KB(600)) == NULL);
    CHECK(big && big[KB(600) - 1] == 7);
    // Shrinking is never refused.
    CHECK(heap_resize(&heap, big, KB(600), KB(1)) != NULL);

    // So does the arena, when it is what runs out first.
    heap_init(&heap, &a, GB(1));
    CHECK(heap_resize(&heap, NULL, 0, MB(16)) == NULL);
    // And a size no class holds.
    CHECK(heap_resize(&heap, NULL, 0, (usize)1 << 50) == NULL);

    arena_destroy(&a);
}
