#include "mem/arena.h"

#include "mem/asan_internal.h"
#include "port/vm.h"

#define ARENA_COMMIT_CHUNK KB(64)
#define ARENA_MAX_ALIGN KB(4)

static usize align_up(usize n, usize align) {
    return (n + (align - 1)) & ~(align - 1);
}

static bool align_valid(usize align) {
    return align != 0 && (align & (align - 1)) == 0 && align <= ARENA_MAX_ALIGN;
}

Status arena_init(Arena *a, usize reserve_size) {
    void *base = NULL;
    memset(a, 0, sizeof *a);
    if (reserve_size == 0 || reserve_size > SIZE_MAX - (ARENA_COMMIT_CHUNK - 1)) {
        return CX_ERR_INVALID_ARG;
    }
    // 64 KiB is a multiple of every page size we target, and is the Windows
    // allocation granularity.
    reserve_size = align_up(reserve_size, ARENA_COMMIT_CHUNK);
    TRY(vm_reserve(reserve_size, &base));
    a->base = base;
    a->reserved = reserve_size;
    return CX_OK;
}

void arena_destroy(Arena *a) {
    if (a->base) {
        // Clear shadow memory before returning the address range to the OS so
        // a later mapping at the same address does not inherit stale poison.
        if (a->committed > 0) MEM_ASAN_UNPOISON(a->base, a->committed);
        vm_release(a->base, a->reserved);
    }
    memset(a, 0, sizeof *a);
}

// Moves the top of the arena up to `end` (which must be within the
// reservation), committing memory as needed. Newly committed bytes are
// poisoned until the caller unpoisons the exact slice it hands out.
static bool arena_set_used(Arena *a, usize end) {
    if (end > a->committed) {
        usize new_committed = align_up(end, ARENA_COMMIT_CHUNK);
        usize delta = new_committed - a->committed;
        if (vm_commit(a->base + a->committed, delta) != CX_OK) {
            return false;
        }
        MEM_ASAN_POISON(a->base + a->committed, delta);
        a->committed = new_committed;
    }
    a->used = end;
    if (end > a->peak) a->peak = end;
    return true;
}

void *arena_push(Arena *a, usize size, usize align) {
    usize start;
    usize end;
    ASSERT(align_valid(align));
    if (!align_valid(align)) return NULL;
    // `base` is page-aligned (at least ARENA_MAX_ALIGN), so aligning the
    // offset aligns the pointer.
    start = align_up(a->used, align);
    if (start > a->reserved || size > a->reserved - start) return NULL;
    end = start + size;
    if (!arena_set_used(a, end)) return NULL;
    if (size > 0) MEM_ASAN_UNPOISON(a->base + start, size);
    return a->base + start;
}

bool arena_try_extend(Arena *a, const void *ptr, usize old_size, usize new_size) {
    const u8 *block = ptr;
    usize start;
    if (!block || new_size < old_size || old_size > a->used) return false;
    if (block + old_size != a->base + a->used) return false; // not the last block
    start = a->used - old_size;
    if (new_size > a->reserved - start) return false;
    if (!arena_set_used(a, start + new_size)) return false;
    if (new_size > old_size) MEM_ASAN_UNPOISON(a->base + start + old_size, new_size - old_size);
    return true;
}

// Compared as integers: C orders only pointers into the same object.
bool arena_holds(const Arena *a, const void *ptr) {
    uintptr_t at = (uintptr_t)ptr, base = (uintptr_t)a->base;
    return a->base && at >= base && at - base < a->used;
}

void *arena_push_zero(Arena *a, usize size, usize align) {
    void *p = arena_push(a, size, align);
    if (p) memset(p, 0, size);
    return p;
}

void *arena_push_array(Arena *a, usize elem_size, usize count, usize align) {
    if (elem_size != 0 && count > SIZE_MAX / elem_size) return NULL;
    return arena_push(a, elem_size * count, align);
}

void arena_reset(Arena *a) {
    if (a->used > 0) MEM_ASAN_POISON(a->base, align_up(a->used, 8));
    a->used = 0;
}

ArenaMark arena_mark(Arena *a) {
    ArenaMark mark = {a, a->used};
    return mark;
}

void arena_rewind(ArenaMark mark) {
    Arena *a = mark.arena;
    ASSERT(mark.used <= a->used);
    if (mark.used < a->used) {
        // Rounding the upper end up to 8 stays within a->committed (a 64 KiB
        // multiple) and covers any partial ASan shadow granule at a->used.
        usize end = align_up(a->used, 8);
        MEM_ASAN_POISON(a->base + mark.used, end - mark.used);
    }
    a->used = mark.used;
}

void *arena_rewind_keep(ArenaMark mark, const void *src, usize size, usize align) {
    Arena *a = mark.arena;
    usize start, end, old_used = a->used;
    ASSERT(mark.used <= a->used);
    ASSERT(align_valid(align));
    if (!align_valid(align)) return NULL;
    start = align_up(mark.used, align);
    if (start > a->reserved || size > a->reserved - start) return NULL;
    end = start + size;
    // Commit and unpoison the destination before copying, while `src` is
    // still live inside the rewound region.
    if (end > a->committed && !arena_set_used(a, end)) return NULL;
    if (size > 0) {
        MEM_ASAN_UNPOISON(a->base + start, size);
        memmove(a->base + start, src, size);
    }
    if (start > mark.used) MEM_ASAN_POISON(a->base + mark.used, start - mark.used);
    if (end < old_used) {
        usize poison_end = align_up(old_used, 8);
        MEM_ASAN_POISON(a->base + end, poison_end - end);
    }
    a->used = end;
    if (end > a->peak) a->peak = end;
    return a->base + start;
}
