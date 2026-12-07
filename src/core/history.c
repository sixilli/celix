#include "core/history.h"

#include "core/array.h"

Status history_init(History *h, Arena *a, isize doc_len, i64 time_ms) {
    Revision root = {0};
    *h = (History){0};
    if (doc_len < 0) return CX_ERR_INVALID_ARG;
    h->arena = a;
    root.parent = -1;
    root.last_child = -1;
    root.doc_len = doc_len;
    root.time_ms = time_ms;
    return ARRAY_PUSH(a, h, &root);
}

Status history_commit(History *h, const ChangeSet *changes, Rope before,
                      const Selection *selection_before, const Selection *selection_after,
                      i64 time_ms) {
    Revision rev = {0};
    ArenaMark mark;
    Status st;

    if (changes->len_before != h->items[h->current].doc_len || before.len != changes->len_before) {
        return CX_ERR_INVALID_ARG;
    }
    if (changeset_is_identity(changes)) return CX_OK;

    // Grow the revision array before taking the mark: rewinding past a
    // growth would leave `items` pointing at reclaimed memory.
    TRY(ARRAY_RESERVE(h->arena, h, h->len + 1));
    mark = arena_mark(h->arena);

    st = changeset_copy(h->arena, changes, &rev.forward);
    if (st == CX_OK) st = changeset_invert(h->arena, changes, before, &rev.inverse);
    if (st == CX_OK && selection_before) {
        st = selection_copy(h->arena, selection_before, &rev.before);
    }
    if (st == CX_OK && selection_after) st = selection_copy(h->arena, selection_after, &rev.after);
    if (st != CX_OK) {
        arena_rewind(mark);
        return st;
    }

    rev.parent = h->current;
    rev.last_child = -1;
    rev.doc_len = changes->len_after;
    rev.time_ms = time_ms;
    h->items[h->len] = rev;
    h->items[h->current].last_child = h->len;
    h->current = h->len;
    h->len++;
    return CX_OK;
}

isize history_undo_target(const History *h) {
    return h->items[h->current].parent;
}

isize history_redo_target(const History *h) {
    return h->items[h->current].last_child;
}

isize history_earlier_target(const History *h, isize steps) {
    isize target = steps >= h->current ? 0 : h->current - steps;
    return steps > 0 && target != h->current ? target : -1;
}

isize history_later_target(const History *h, isize steps) {
    isize last = h->len - 1;
    isize target = steps >= last - h->current ? last : h->current + steps;
    return steps > 0 && target != h->current ? target : -1;
}

isize history_revision_at(const History *h, i64 time_ms) {
    // Revisions are in the order they were made, so times never decrease.
    isize lo = 0, hi = h->len - 1;
    while (lo < hi) {
        isize mid = lo + (hi - lo + 1) / 2;
        if (h->items[mid].time_ms <= time_ms) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return lo;
}

// The nearest common ancestor of two revisions. A parent always has a
// smaller index than its children, so stepping up from whichever side is
// larger meets there.
static isize common_ancestor(const History *h, isize x, isize y) {
    while (x != y) {
        if (x > y) {
            x = h->items[x].parent;
        } else {
            y = h->items[y].parent;
        }
    }
    return x;
}

Status history_changes_to(const History *h, isize target, Arena *a, ChangeSet *out_changes,
                          const Selection **out_selection) {
    const Selection *selection = NULL;
    ChangeSet acc, next;
    isize ancestor, r, depth = 0, i;
    isize *down;

    *out_changes = (ChangeSet){0};
    *out_selection = NULL;
    if (target < 0 || target >= h->len) return CX_ERR_INVALID_ARG;

    ancestor = common_ancestor(h, h->current, target);
    for (r = target; r != ancestor; r = h->items[r].parent) depth++;

    TRY(changeset_identity(a, h->items[h->current].doc_len, &acc));

    // Up to the ancestor, undoing each revision on the way.
    for (r = h->current; r != ancestor; r = h->items[r].parent) {
        TRY(changeset_compose(a, &acc, &h->items[r].inverse, &next));
        acc = next;
        selection = &h->items[r].before;
    }

    // Down to the target, redoing each revision. The path is found by
    // walking up from the target, so record it and replay it backwards.
    down = ARENA_ARRAY(a, isize, depth);
    if (depth > 0 && !down) return CX_ERR_OOM;
    for (r = target, i = depth - 1; i >= 0; r = h->items[r].parent, i--) down[i] = r;
    for (i = 0; i < depth; i++) {
        TRY(changeset_compose(a, &acc, &h->items[down[i]].forward, &next));
        acc = next;
        selection = &h->items[down[i]].after;
    }

    *out_changes = acc;
    *out_selection = selection && selection->len > 0 ? selection : NULL;
    return CX_OK;
}

void history_move_to(History *h, isize target) {
    isize ancestor, r;
    ASSERT(target >= 0 && target < h->len);
    // Record the path taken, so that redo from any revision on it leads
    // back the way we came or went.
    ancestor = common_ancestor(h, h->current, target);
    for (r = h->current; r != ancestor; r = h->items[r].parent) {
        h->items[h->items[r].parent].last_child = r;
    }
    for (r = target; r != ancestor; r = h->items[r].parent) {
        h->items[h->items[r].parent].last_child = r;
    }
    h->current = target;
}

Status history_jump(History *h, isize target, Arena *a, ChangeSet *out_changes,
                    const Selection **out_selection) {
    TRY(history_changes_to(h, target, a, out_changes, out_selection));
    history_move_to(h, target);
    return CX_OK;
}
