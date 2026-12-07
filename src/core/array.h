// Growable array in an arena. The one implementation of "a list that grows".
//
//   typedef ARRAY_OF(u32) U32Array;
//   U32Array xs = {0};
//   u32 x = 7;
//   TRY(ARRAY_PUSH(arena, &xs, &x));
//   for (isize i = 0; i < xs.len; i++) use(xs.items[i]);
//
// Elements are stored contiguously in `items`; read and write them directly.
// To remove from the end, decrement `len`. Growing may move `items`, so do
// not keep element pointers across a push. Memory given up by a move stays
// in the arena until the arena is reset; an array that is the most recent
// allocation in its arena grows in place.
#ifndef CELIX_CORE_ARRAY_H
#define CELIX_CORE_ARRAY_H

#include "base/base.h"
#include "mem/arena.h"

#define ARRAY_OF(T)                                                            \
    struct {                                                                   \
        T *items;                                                              \
        isize len;                                                             \
        isize cap;                                                             \
    }

// Ensures room for `min_cap` elements in total.
#define ARRAY_RESERVE(arena, arr, min_cap)                                     \
    array_reserve_raw((arena), &(arr)->items, (arr)->len, &(arr)->cap, (min_cap),  \
                      sizeof *(arr)->items)

// Appends a copy of `*value_ptr`. The conditional exists only so that a
// pointer of the wrong type fails to compile.
#define ARRAY_PUSH(arena, arr, value_ptr)                                      \
    array_push_raw((arena), &(arr)->items, &(arr)->len, &(arr)->cap,           \
                   (1 ? (value_ptr) : (arr)->items), sizeof *(arr)->items)

// The untyped functions behind the macros, for containers built on this one
// (StrBuf, for example). `items_field` is the address of the `T *items`
// member.
MUST_CHECK Status array_reserve_raw(Arena *a, void *items_field, isize len, isize *cap,
                                    isize min_cap, usize elem_size);
MUST_CHECK Status array_push_raw(Arena *a, void *items_field, isize *len, isize *cap,
                                 const void *value, usize elem_size);

#endif
