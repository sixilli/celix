#include "core/sort.h"

#include "test.h"

typedef struct Pair {
    i32 key;
    i32 order; // where it started
} Pair;

static int by_key(const void *a, const void *b, void *ctx) {
    const Pair *x = a, *y = b;
    int *calls = ctx;
    (*calls)++;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

// The key of item `i` of `n`, for each shape of input: random, already
// sorted, reversed, all equal, and few distinct keys.
static i32 shaped_key(int shape, isize i, isize n, uint64_t *rng) {
    switch (shape) {
    case 0: return (i32)(test_rand(rng) % 100000);
    case 1: return (i32)i;
    case 2: return (i32)(n - i);
    case 3: return 7;
    default: return (i32)(test_rand(rng) % 4);
    }
}

static bool is_sorted(const Pair *items, isize count) {
    isize i;
    for (i = 1; i < count; i++) {
        if (items[i - 1].key > items[i].key) return false;
        if (items[i - 1].key == items[i].key && items[i - 1].order > items[i].order) return false;
    }
    return true;
}

void test_sort(void) {
    enum { N = 5000 };
    static Pair items[N];
    uint64_t rng = 42;
    int calls = 0, shape;
    isize i, n;

    // Nothing, one thing, and two either way round.
    sort_array(items, 0, sizeof items[0], by_key, &calls);
    items[0] = (Pair){5, 0};
    sort_array(items, 1, sizeof items[0], by_key, &calls);
    CHECK(calls == 0 && items[0].key == 5);
    items[1] = (Pair){3, 1};
    sort_array(items, 2, sizeof items[0], by_key, &calls);
    CHECK(items[0].key == 3 && items[1].key == 5);
    sort_array(items, 2, sizeof items[0], by_key, &calls);
    CHECK(items[0].key == 3 && items[1].key == 5);

    // Random, already sorted, reversed, all equal, and few distinct keys;
    // at several sizes. Sorted afterwards, with nothing lost, and without
    // the slow case some sorts have on ordered input.
    for (shape = 0; shape < 5; shape++) {
        for (n = 3; n <= N; n = n * 7 + 1) {
            int64_t sum = 0, sum_after = 0;
            for (i = 0; i < n; i++) {
                i32 key = shaped_key(shape, i, n, &rng);
                items[i] = (Pair){key, (i32)i};
                sum += key + i;
            }
            calls = 0;
            sort_array(items, n, sizeof items[0], by_key, &calls);
            for (i = 0; i < n; i++) sum_after += items[i].key + items[i].order;
            CHECK(is_sorted(items, n) && sum == sum_after);
            CHECK(calls < 64 * n); // n log n, with room: 2 * log2(5000) is about 25
        }
    }
}
