#include "core/array.h"

#define ARRAY_MIN_CAP 8

Status array_reserve_raw(Arena *a, void *items_field, isize len, isize *cap, isize min_cap,
                         usize elem_size) {
    void *old_items;
    void *new_items;
    isize new_cap;
    usize old_bytes, new_bytes, align;

    ASSERT(elem_size > 0 && len >= 0 && len <= *cap);
    if (min_cap <= *cap) return CX_OK;

    new_cap = *cap < ARRAY_MIN_CAP ? ARRAY_MIN_CAP : *cap + *cap / 2;
    if (new_cap < min_cap) new_cap = min_cap;
    if ((usize)new_cap > SIZE_MAX / elem_size) return CX_ERR_OVERFLOW;
    old_bytes = (usize)*cap * elem_size;
    new_bytes = (usize)new_cap * elem_size;

    // The field is a `T *` for some T we cannot name; copying its bytes is
    // the way to read and write it without breaking aliasing rules.
    memcpy(&old_items, items_field, sizeof old_items);

    if (arena_try_extend(a, old_items, old_bytes, new_bytes)) {
        *cap = new_cap;
        return CX_OK;
    }

    // A type's alignment divides its size, so the lowest set bit of the size
    // is always enough.
    align = elem_size & (~elem_size + 1);
    if (align > CX_MAX_ALIGN) align = CX_MAX_ALIGN;
    new_items = arena_push(a, new_bytes, align);
    if (!new_items) return CX_ERR_OOM;
    if (len > 0) memcpy(new_items, old_items, (usize)len * elem_size);
    memcpy(items_field, &new_items, sizeof new_items);
    *cap = new_cap;
    return CX_OK;
}

Status array_push_raw(Arena *a, void *items_field, isize *len, isize *cap, const void *value,
                      usize elem_size) {
    u8 *items;
    if (*len == *cap) TRY(array_reserve_raw(a, items_field, *len, cap, *len + 1, elem_size));
    memcpy(&items, items_field, sizeof items);
    memcpy(items + (usize)*len * elem_size, value, elem_size);
    (*len)++;
    return CX_OK;
}
