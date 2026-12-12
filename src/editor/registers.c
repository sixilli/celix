#include "editor/registers.h"

#include "core/str.h"

// Waste is tolerated up to this much, plus as much again as is in use.
#define REGISTERS_SLACK KB(256)

Status registers_init(Registers *r) {
    memset(r, 0, sizeof *r);
    TRY(arena_init(&r->arena[0], GB(1)));
    Status st = arena_init(&r->arena[1], GB(1));
    if (st != CX_OK) arena_destroy(&r->arena[0]);
    return st;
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
    for (i = 0; i < count; i++) TRY(str_copy(a, values[i], &copy[i]));
    *out = copy;
    return CX_OK;
}

// Moves everything in use to the other arena and empties this one. If
// memory runs out part of the way, nothing has changed.
static Status compact(Registers *r) {
    Arena *to = &r->arena[1 - r->live];
    Str *moved[REGISTERS_MAX];
    isize i, n = r->len;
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

bool registers_history_get(const Registers *r, isize index, const Str **out_values,
                           isize *out_count) {
    u32 name;
    *out_values = NULL;
    *out_count = 0;
    if (index < 0 || index >= r->history_len) return false;
    name = REGISTERS_HISTORY_BASE +
           (u32)((r->history_pushes - 1 - (u64)index) % REGISTERS_HISTORY_MAX);
    return registers_get(r, name, out_values, out_count);
}

Status registers_history_push(Registers *r, const Str *values, isize count) {
    const Str *newest;
    isize newest_count, i;
    usize total = values_bytes(values, count);
    u32 name;
    bool same;

    if (count == 0 || total > REGISTERS_HISTORY_BYTES) return CX_OK;
    if (registers_history_get(r, 0, &newest, &newest_count) && newest_count == count) {
        for (same = true, i = 0; same && i < count; i++) same = str_eq(newest[i], values[i]);
        if (same) return CX_OK;
    }
    name = REGISTERS_HISTORY_BASE + (u32)(r->history_pushes % REGISTERS_HISTORY_MAX);
    TRY(registers_set(r, name, values, count));
    r->history_pushes++;
    if (r->history_len < REGISTERS_HISTORY_MAX) r->history_len++;

    // Over the byte bound, the oldest go, until only the newest is left.
    for (;;) {
        usize held = 0;
        for (i = 0; i < r->history_len; i++) {
            const Str *entry;
            isize entry_count;
            registers_history_get(r, i, &entry, &entry_count);
            held += values_bytes(entry, entry_count);
        }
        if (held <= REGISTERS_HISTORY_BYTES || r->history_len == 1) break;
        name = REGISTERS_HISTORY_BASE +
               (u32)((r->history_pushes - (u64)r->history_len) % REGISTERS_HISTORY_MAX);
        TRY(registers_set(r, name, NULL, 0));
        r->history_len--;
    }
    return CX_OK;
}
