#include "mem/heap.h"

#include "mem/asan_internal.h"

#define HEAP_ALIGN 16
#define HEAP_SMALL_MAX 256
#define HEAP_SMALL_CLASSES (HEAP_SMALL_MAX / HEAP_ALIGN)

// The class a block of `size` bytes (not 0) belongs to and, in `out_size`,
// what a block of that class holds. HEAP_CLASS_COUNT for a size past the
// largest class.
static usize heap_class(usize size, usize *out_size) {
    usize n = size - 1, exponent = 8, step, index;
    if (size <= HEAP_SMALL_MAX) {
        *out_size = (size + (HEAP_ALIGN - 1)) & ~(usize)(HEAP_ALIGN - 1);
        return *out_size / HEAP_ALIGN - 1;
    }
    while ((n >> (exponent + 1)) != 0) exponent++;
    // Four classes share the highest bit of `n`; the two bits below it say
    // which.
    step = n >> (exponent - 2);
    index = HEAP_SMALL_CLASSES + (exponent - 8) * 4 + (step & 3);
    *out_size = (step + 1) << (exponent - 2);
    return index < HEAP_CLASS_COUNT ? index : HEAP_CLASS_COUNT;
}

void heap_init(Heap *h, Arena *a, usize limit) {
    memset(h, 0, sizeof *h);
    h->arena = a;
    h->limit = limit;
}

void *heap_resize(Heap *h, void *block, usize old_size, usize new_size) {
    usize old_class = HEAP_CLASS_COUNT, new_class, old_bytes = 0, new_bytes;
    void *fresh;

    if (block) old_class = heap_class(old_size, &old_bytes);
    if (new_size == 0) {
        if (!block) return NULL;
        // A free block stores the next free block in its first bytes.
        memcpy(block, &h->free_lists[old_class], sizeof(void *));
        MEM_ASAN_POISON(block, old_bytes);
        h->free_lists[old_class] = block;
        h->used -= old_bytes;
        return NULL;
    }
    new_class = heap_class(new_size, &new_bytes);
    if (new_class == HEAP_CLASS_COUNT) return NULL;
    if (new_class == old_class) return block;
    if (new_bytes > old_bytes && new_bytes - old_bytes > h->limit - h->used) return NULL;

    fresh = h->free_lists[new_class];
    if (fresh) {
        MEM_ASAN_UNPOISON(fresh, new_bytes);
        memcpy(&h->free_lists[new_class], fresh, sizeof(void *));
    } else {
        fresh = arena_push(h->arena, new_bytes, HEAP_ALIGN);
        if (!fresh) return NULL;
    }
    h->used += new_bytes;
    if (block) {
        memcpy(fresh, block, old_size < new_size ? old_size : new_size);
        memcpy(block, &h->free_lists[old_class], sizeof(void *));
        MEM_ASAN_POISON(block, old_bytes);
        h->free_lists[old_class] = block;
        h->used -= old_bytes;
    }
    if (h->used > h->peak) h->peak = h->used;
    return fresh;
}
