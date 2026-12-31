// Arena: the default allocator. One contiguous virtual reservation, committed
// on demand, freed all at once (reset) or back to a mark (rewind).
#ifndef CELIX_MEM_ARENA_H
#define CELIX_MEM_ARENA_H

#include "base/base.h"

typedef struct Arena {
    u8 *base;
    usize reserved;  // bytes of address space
    usize committed; // bytes backed by memory
    usize used;
    usize peak; // high-water mark of `used`, for tuning reservations
} Arena;

typedef struct ArenaMark {
    Arena *arena;
    usize used;
} ArenaMark;

MUST_CHECK Status arena_init(Arena *a, usize reserve_size);
void arena_destroy(Arena *a);

// Allocation primitives return a pointer, NULL on failure (the documented
// exception to "return Status"). Callers turn NULL into CX_ERR_OOM.
// Memory from arena_push is NOT zeroed. `align` must be a power of two at
// most 4 KiB (the smallest OS page size across targets).
void *arena_push(Arena *a, usize size, usize align);
void *arena_push_zero(Arena *a, usize size, usize align);
void *arena_push_array(Arena *a, usize elem_size, usize count, usize align);

// Grows the most recent allocation in place. Returns false, changing
// nothing, if `ptr` is not the last block in the arena or there is no room;
// the caller then allocates a new block and copies.
bool arena_try_extend(Arena *a, const void *ptr, usize old_size, usize new_size);

// True if `ptr` points into memory `a` has handed out and not taken back.
bool arena_holds(const Arena *a, const void *ptr);

void arena_reset(Arena *a);
ArenaMark arena_mark(Arena *a);
void arena_rewind(ArenaMark mark);
// Rewinds to `mark`, keeping `size` bytes copied from `src` (which may lie
// inside the rewound region) in a freshly aligned block at `mark`. Returns
// NULL without changing the arena if the block does not fit.
void *arena_rewind_keep(ArenaMark mark, const void *src, usize size, usize align);

#define ARENA_NEW(a, T) ((T *)arena_push_zero((a), sizeof(T), _Alignof(T)))
#define ARENA_ARRAY(a, T, n) ((T *)arena_push_array((a), sizeof(T), (usize)(n), _Alignof(T)))

#endif
