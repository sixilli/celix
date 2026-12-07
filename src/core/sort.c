#include "core/sort.h"

static void swap_items(u8 *a, u8 *b, usize size) {
    usize i;
    for (i = 0; i < size; i++) {
        u8 t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

// Heapsort: the item at `root` is moved down until neither child is larger.
static void sift_down(u8 *base, isize root, isize end, usize size, SortCompare compare,
                      void *ctx) {
    for (;;) {
        isize child = root * 2 + 1, largest = root;
        if (child < end && compare(base + (usize)largest * size, base + (usize)child * size, ctx) < 0) {
            largest = child;
        }
        if (child + 1 < end &&
            compare(base + (usize)largest * size, base + (usize)(child + 1) * size, ctx) < 0) {
            largest = child + 1;
        }
        if (largest == root) return;
        swap_items(base + (usize)root * size, base + (usize)largest * size, size);
        root = largest;
    }
}

void sort_array(void *items, isize count, usize size, SortCompare compare, void *ctx) {
    u8 *base = items;
    isize i;
    if (count < 2 || size == 0) return;
    for (i = count / 2 - 1; i >= 0; i--) sift_down(base, i, count, size, compare, ctx);
    for (i = count - 1; i > 0; i--) {
        swap_items(base, base + (usize)i * size, size);
        sift_down(base, 0, i, size, compare, ctx);
    }
}
