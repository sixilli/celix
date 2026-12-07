#include "core/array.h"

#include "test.h"

typedef struct ArrayTestItem {
    u64 id;
    u8 tag;
} ArrayTestItem;

typedef ARRAY_OF(u32) U32Array;
typedef ARRAY_OF(ArrayTestItem) ItemArray;

void test_array(void) {
    Arena a;
    U32Array xs = {0};
    U32Array ys = {0};
    ItemArray items = {0};
    usize used_before;
    const u32 *first_items;
    u32 i;
    int ok = 1;

    CHECK(arena_init(&a, MB(4)) == CX_OK);

    // Push many, across several growths; contents survive.
    for (i = 0; i < 1000; i++) {
        if (ARRAY_PUSH(&a, &xs, &i) != CX_OK) ok = 0;
    }
    CHECK(ok);
    CHECK(xs.len == 1000 && xs.cap >= 1000);
    for (i = 0; i < 1000; i++) {
        if (xs.items[i] != i) ok = 0;
    }
    CHECK(ok);

    // The array is the last thing in the arena, so it grows in place.
    first_items = xs.items;
    CHECK(ARRAY_RESERVE(&a, &xs, 5000) == CX_OK);
    CHECK(xs.items == first_items);
    CHECK(xs.cap >= 5000 && xs.len == 1000);

    // Reserving what is already there costs nothing.
    used_before = a.used;
    CHECK(ARRAY_RESERVE(&a, &xs, 10) == CX_OK);
    CHECK(a.used == used_before);

    // Two arrays interleaved: the first can no longer grow in place, so it
    // moves, and both keep their contents.
    i = 42;
    CHECK(ARRAY_PUSH(&a, &ys, &i) == CX_OK);
    CHECK(ARRAY_RESERVE(&a, &xs, xs.cap + 1) == CX_OK);
    CHECK(xs.items != first_items);
    CHECK(xs.items[0] == 0 && xs.items[999] == 999);
    CHECK(ys.len == 1 && ys.items[0] == 42);

    // Struct elements are aligned and copied whole.
    for (i = 0; i < 20; i++) {
        ArrayTestItem item = {(u64)i * 1000, (u8)i};
        if (ARRAY_PUSH(&a, &items, &item) != CX_OK) ok = 0;
    }
    CHECK(ok && items.len == 20);
    CHECK(((usize)items.items & (_Alignof(ArrayTestItem) - 1)) == 0);
    CHECK(items.items[19].id == 19000 && items.items[19].tag == 19);

    // Popping is just len--.
    items.len--;
    CHECK(items.len == 19);

    // Failure leaves the array usable and unchanged.
    arena_destroy(&a);
    CHECK(arena_init(&a, KB(64)) == CX_OK);
    xs = (U32Array){0};
    i = 7;
    CHECK(ARRAY_PUSH(&a, &xs, &i) == CX_OK);
    CHECK(ARRAY_RESERVE(&a, &xs, 1000000) == CX_ERR_OOM);
    CHECK(xs.len == 1 && xs.items[0] == 7);
    CHECK(ARRAY_RESERVE(&a, &xs, PTRDIFF_MAX) == CX_ERR_OVERFLOW);

    arena_destroy(&a);
}
