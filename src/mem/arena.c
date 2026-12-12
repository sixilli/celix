#include "mem/arena.h"

#include "port/vm.h"

#define ARENA_COMMIT_CHUNK KB(64)

static usize align_up(usize n, usize align) {
    return (n + (align - 1)) & ~(align - 1);
}

Status arena_init(Arena *a, usize reserve_size) {
    void *base = NULL;
    memset(a, 0, sizeof *a);
    if (reserve_size == 0) return CX_ERR_INVALID_ARG;
    // 64 KiB is a multiple of every page size we target, and is the Windows
    // allocation granularity.
    reserve_size = align_up(reserve_size, ARENA_COMMIT_CHUNK);
    TRY(vm_reserve(reserve_size, &base));
    a->base = base;
    a->reserved = reserve_size;
    return CX_OK;
}

void arena_destroy(Arena *a) {
    if (a->base) vm_release(a->base, a->reserved);
    memset(a, 0, sizeof *a);
}

// Moves the top of the arena up to `end` (which must be within the
// reservation), committing memory as needed.
static bool arena_set_used(Arena *a, usize end) {
    if (end > a->committed) {
        usize new_committed = align_up(end, ARENA_COMMIT_CHUNK);
        if (vm_commit(a->base + a->committed, new_committed - a->committed) != CX_OK) {
            return false;
        }
        a->committed = new_committed;
    }
    a->used = end;
    if (end > a->peak) a->peak = end;
    return true;
}

void *arena_push(Arena *a, usize size, usize align) {
    usize start;
    usize end;
    ASSERT(align != 0 && (align & (align - 1)) == 0);
    // `base` is page-aligned, so aligning the offset aligns the pointer.
    start = align_up(a->used, align);
    if (start > a->reserved || size > a->reserved - start) return NULL;
    end = start + size;
    if (!arena_set_used(a, end)) return NULL;
    return a->base + start;
}

bool arena_try_extend(Arena *a, const void *ptr, usize old_size, usize new_size) {
    const u8 *block = ptr;
    usize start;
    if (!block || new_size < old_size || old_size > a->used) return false;
    if (block + old_size != a->base + a->used) return false; // not the last block
    start = a->used - old_size;
    if (new_size > a->reserved - start) return false;
    return arena_set_used(a, start + new_size);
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
    a->used = 0;
}

ArenaMark arena_mark(Arena *a) {
    ArenaMark mark = {a, a->used};
    return mark;
}

void arena_rewind(ArenaMark mark) {
    ASSERT(mark.used <= mark.arena->used);
    mark.arena->used = mark.used;
}
