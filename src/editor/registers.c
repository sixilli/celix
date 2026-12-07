#include "editor/registers.h"

// Waste is tolerated up to this much, plus as much again as is in use.
#define REGISTERS_SLACK KB(256)

Status registers_init(Registers *r) {
    memset(r, 0, sizeof *r);
    TRY(arena_init(&r->arena[0], GB(1)));
    if (arena_init(&r->arena[1], GB(1)) != CX_OK) {
        arena_destroy(&r->arena[0]);
        return CX_ERR_OOM;
    }
    return CX_OK;
}

void registers_destroy(Registers *r) {
    arena_destroy(&r->arena[0]);
    arena_destroy(&r->arena[1]);
    memset(r, 0, sizeof *r);
}

// The index of the slot called `name`, or -1.
static isize find(const Registers *r, u32 name) {
    isize i;
    for (i = 0; i < r->len; i++) {
        if (r->slots[i].name == name) return i;
    }
    return -1;
}

static usize values_bytes(const Str *values, isize count) {
    usize total = (usize)count * sizeof(Str);
    isize i;
    for (i = 0; i < count; i++) total += (usize)values[i].len;
    return total;
}

// Copies `values` into `a`.
static Status copy_values(Arena *a, const Str *values, isize count, Str **out) {
    Str *copy;
    isize i;
    *out = NULL;
    if (count == 0) return CX_OK;
    copy = ARENA_ARRAY(a, Str, count);
    if (!copy) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        u8 *bytes = NULL;
        if (values[i].len > 0) {
            bytes = arena_push(a, (usize)values[i].len, 1);
            if (!bytes) return CX_ERR_OOM;
            memcpy(bytes, values[i].ptr, (usize)values[i].len);
        }
        copy[i] = (Str){bytes, values[i].len};
    }
    *out = copy;
    return CX_OK;
}

// Moves everything in use to the other arena and empties this one. If
// memory runs out part of the way, nothing has changed.
static Status compact(Registers *r) {
    Arena *to = &r->arena[1 - r->live];
    Str *moved[REGISTERS_MAX];
    isize i, n = r->len;
    ASSERT(n >= 0 && n <= REGISTERS_MAX);
    arena_reset(to);
    for (i = 0; i < n; i++) TRY(copy_values(to, r->slots[i].values, r->slots[i].count, &moved[i]));
    for (i = 0; i < n; i++) r->slots[i].values = moved[i];
    arena_reset(&r->arena[r->live]);
    r->live = 1 - r->live;
    return CX_OK;
}

Status registers_set(Registers *r, u32 name, const Str *values, isize count) {
    isize at = find(r, name);
    RegisterSlot *slot = at >= 0 ? &r->slots[at] : NULL;
    Arena *a = &r->arena[r->live];
    ArenaMark mark = arena_mark(a);
    Str *copy;
    Status st;

    if (!slot && r->len == REGISTERS_MAX) return CX_ERR_OVERFLOW;
    // Copy first: the values may be this very register's.
    st = copy_values(a, values, count, &copy);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }
    if (!slot) {
        slot = &r->slots[r->len++];
        *slot = (RegisterSlot){name, NULL, 0};
    }
    r->live_bytes -= values_bytes(slot->values, slot->count);
    slot->values = copy;
    slot->count = count;
    r->live_bytes += values_bytes(copy, count);

    if (a->used > 2 * r->live_bytes + REGISTERS_SLACK) {
        // Failing to tidy up is not failing to write: the waste stays, to
        // be dealt with on a later write.
        Status tidy = compact(r);
        (void)tidy;
    }
    return CX_OK;
}

bool registers_get(const Registers *r, u32 name, const Str **out_values, isize *out_count) {
    isize at = find(r, name);
    const RegisterSlot *slot = at >= 0 ? &r->slots[at] : NULL;
    *out_values = slot ? slot->values : NULL;
    *out_count = slot ? slot->count : 0;
    return slot && slot->count > 0;
}

Str registers_first(const Registers *r, u32 name) {
    const Str *values;
    isize count;
    return registers_get(r, name, &values, &count) ? values[0] : (Str){0};
}
