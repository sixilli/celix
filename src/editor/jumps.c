#include "editor/jumps.h"

// Selections that have dropped off the list stay in the arena as waste.
// Past this much in use, the live ones are repacked.
#define JUMPS_REPACK_AT MB(1)

Status jumps_init(Jumps *j) {
    memset(j, 0, sizeof *j);
    return arena_init(&j->arena, GB(1));
}

void jumps_destroy(Jumps *j) {
    arena_destroy(&j->arena);
    memset(j, 0, sizeof *j);
}

static bool same_place(const Jump *jump, i32 buffer_id, const Selection *selection) {
    isize i;
    if (jump->buffer_id != buffer_id || jump->selection.len != selection->len ||
        jump->selection.primary != selection->primary) {
        return false;
    }
    for (i = 0; i < selection->len; i++) {
        if (!range_eq(jump->selection.items[i], selection->items[i])) return false;
    }
    return true;
}

// Copies the live selections out to `scratch`, empties the arena and copies
// them back. If memory runs out the list is emptied: jumps are a
// convenience, and a list pointing at freed memory is not.
static void repack(Jumps *j, Arena *scratch) {
    ArenaMark mark = arena_mark(scratch);
    Selection saved[JUMPS_MAX];
    Status st = CX_OK;
    isize i;
    for (i = 0; i < j->len && st == CX_OK; i++) {
        st = selection_copy(scratch, &j->items[i].selection, &saved[i]);
    }
    arena_reset(&j->arena);
    for (i = 0; i < j->len && st == CX_OK; i++) {
        st = selection_copy(&j->arena, &saved[i], &j->items[i].selection);
    }
    if (st != CX_OK) {
        arena_reset(&j->arena);
        j->len = 0;
        j->current = 0;
    }
    arena_rewind(mark);
}

Status jumps_record(Jumps *j, Arena *scratch, i32 buffer_id, const Selection *selection) {
    Jump *slot;
    isize i;

    if (j->current > 0 && same_place(&j->items[j->current - 1], buffer_id, selection)) {
        // Already the place before the position. What lay ahead is still
        // discarded: something new is happening from here.
        j->len = j->current;
        return CX_OK;
    }
    j->len = j->current;
    if (j->len == JUMPS_MAX) {
        for (i = 0; i + 1 < j->len; i++) j->items[i] = j->items[i + 1];
        j->len--;
    }
    if (j->arena.used > JUMPS_REPACK_AT) repack(j, scratch);
    ASSERT(j->len >= 0 && j->len < JUMPS_MAX);
    slot = &j->items[j->len];
    slot->buffer_id = buffer_id;
    TRY(selection_copy(&j->arena, selection, &slot->selection));
    j->len++;
    j->current = j->len;
    return CX_OK;
}

Status jumps_backward(Jumps *j, Arena *scratch, i32 here_buffer, const Selection *here,
                      isize count, Jump *out, bool *out_moved) {
    *out_moved = false;
    *out = (Jump){0};
    if (count < 1) return CX_OK;
    if (j->current == j->len) {
        // From the head: make "here" the newest jump (it may be already)
        // and stand on it.
        if (j->len == 0) return CX_OK; // nowhere to go back to
        TRY(jumps_record(j, scratch, here_buffer, here));
        if (j->len < 2) return CX_OK; // "here" is all there is
        j->current = j->len - 1;
    }
    if (j->current == 0) return CX_OK;
    j->current -= count < j->current ? count : j->current;
    *out = j->items[j->current];
    *out_moved = true;
    return CX_OK;
}

bool jumps_forward(Jumps *j, isize count, Jump *out) {
    *out = (Jump){0};
    if (count < 1 || j->current + 1 >= j->len) return false;
    j->current = j->current + count < j->len ? j->current + count : j->len - 1;
    *out = j->items[j->current];
    return true;
}

void jumps_forget_buffer(Jumps *j, i32 buffer_id) {
    isize i, kept = 0, current = j->current;
    for (i = 0; i < j->len; i++) {
        if (j->items[i].buffer_id == buffer_id) {
            if (i < j->current) current--;
            continue;
        }
        j->items[kept++] = j->items[i];
    }
    j->len = kept;
    j->current = current < kept ? current : kept;
}
