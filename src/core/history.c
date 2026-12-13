#include "core/history.h"

#include "core/array.h"

Status history_init(History *h, Arena *a, isize doc_len, i64 time_ms) {
    Revision root = {0};
    *h = (History){0};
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

Status history_add_spilled(History *h, isize parent, isize doc_len, i64 time_ms) {
    Revision rev = {0};
    ASSERT(parent >= 0 && parent < h->len && time_ms >= h->items[h->len - 1].time_ms);
    rev.parent = parent;
    rev.last_child = -1;
    rev.doc_len = doc_len;
    rev.time_ms = time_ms;
    rev.spilled = true;
    TRY(ARRAY_PUSH(h->arena, h, &rev));
    h->items[parent].last_child = h->len - 1;
    return CX_OK;
}

// What the changes and selections of a revision take up in the arena.
static usize revision_bytes(const Revision *r) {
    usize n = (usize)(r->forward.len + r->inverse.len) * sizeof(ChangeOp) +
              (usize)(r->before.len + r->after.len) * sizeof(Range);
    isize i;
    for (i = 0; i < r->forward.len; i++) {
        if (r->forward.items[i].kind == CHANGE_INSERT) n += (usize)r->forward.items[i].len;
    }
    for (i = 0; i < r->inverse.len; i++) {
        if (r->inverse.items[i].kind == CHANGE_INSERT) n += (usize)r->inverse.items[i].len;
    }
    return n;
}

// Copies the revisions of `from` into `a` as `*out` (its arena is not
// changed), all but the changes and selections of the first `spill` (the
// root excepted), which are spilled.
static Status copy_revisions(const History *from, Arena *a, isize spill, History *out) {
    isize i;
    *out = *from;
    out->items = NULL;
    out->len = 0;
    out->cap = 0;
    TRY(ARRAY_RESERVE(a, out, from->len + 1));
    for (i = 0; i < from->len; i++) {
        const Revision *r = &from->items[i];
        Revision copy = *r;
        if (i > 0 && (i < spill || r->spilled)) {
            copy.forward = copy.inverse = (ChangeSet){0};
            copy.before = copy.after = (Selection){0};
            copy.spilled = true;
        } else {
            TRY(changeset_copy(a, &r->forward, &copy.forward));
            TRY(changeset_copy(a, &r->inverse, &copy.inverse));
            if (r->before.len > 0) TRY(selection_copy(a, &r->before, &copy.before));
            if (r->after.len > 0) TRY(selection_copy(a, &r->after, &copy.after));
        }
        out->items[out->len++] = copy;
    }
    return CX_OK;
}

Status history_spill(History *h, Arena *temp, isize stored, isize *out_spilled) {
    usize total = 0, spilled = 0;
    isize upto = 1, count = 0, i;
    History kept;
    Arena old;

    *out_spilled = 0;
    for (i = 1; i < h->len; i++) total += revision_bytes(&h->items[i]);
    while (upto < stored && upto < h->len && (count == 0 || spilled < total / 2)) {
        if (!h->items[upto].spilled) {
            spilled += revision_bytes(&h->items[upto]);
            count++;
        }
        upto++;
    }
    if (count == 0) return CX_OK;
    TRY(copy_revisions(h, temp, upto, &kept));
    // The history's arena, where it is kept, takes over the new memory, and
    // `temp` the old.
    old = *h->arena;
    *h->arena = *temp;
    *temp = old;
    *h = kept;
    *out_spilled = count;
    return CX_OK;
}

Status history_fetch_wanted(const History *h, isize target, Arena *a, HistoryFetch *out) {
    isize ancestor, up = 0, down = 0, r, n = 0;
    *out = (HistoryFetch){0};
    if (target < 0 || target >= h->len) return CX_ERR_INVALID_ARG;
    ancestor = common_ancestor(h, h->current, target);
    for (r = h->current; r != ancestor; r = h->items[r].parent) {
        if (h->items[r].spilled) up++;
    }
    for (r = target; r != ancestor; r = h->items[r].parent) {
        if (h->items[r].spilled) down++;
    }
    if (up + down == 0) return CX_OK;
    out->indexes = ARENA_ARRAY(a, isize, up + down);
    out->revisions = (Revision *)arena_push_zero(a, (usize)(up + down) * sizeof(Revision),
                                                 _Alignof(Revision));
    if (!out->indexes || !out->revisions) {
        *out = (HistoryFetch){0};
        return CX_ERR_OOM;
    }
    // Each way up is in descending order, and the two share no revision:
    // merged from their ends, they come out ascending.
    {
        isize x = h->current, y = target, at = up + down;
        while (at > 0) {
            while (x != ancestor && !h->items[x].spilled) x = h->items[x].parent;
            while (y != ancestor && !h->items[y].spilled) y = h->items[y].parent;
            if (y == ancestor || (x != ancestor && x > y)) {
                out->indexes[--at] = x;
                x = h->items[x].parent;
            } else {
                out->indexes[--at] = y;
                y = h->items[y].parent;
            }
            n++;
        }
    }
    out->count = n;
    return CX_OK;
}

// The revision `r` with its changes: from the history, or for a spilled one
// from `fetched`.
static const Revision *revision_changes(const History *h, const HistoryFetch *fetched, isize r) {
    isize lo = 0, hi;
    if (!h->items[r].spilled) return &h->items[r];
    ASSERT(fetched);
    hi = fetched->count - 1;
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        if (fetched->indexes[mid] < r) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    ASSERT(fetched->count > 0 && fetched->indexes[lo] == r);
    return &fetched->revisions[lo];
}

Status history_changes_to(const History *h, isize target, const HistoryFetch *fetched, Arena *a,
                          ChangeSet *out_changes, const Selection **out_selection) {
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
        const Revision *rev = revision_changes(h, fetched, r);
        TRY(changeset_compose(a, a, &acc, &rev->inverse, &next));
        acc = next;
        selection = &rev->before;
    }

    // Down to the target, redoing each revision. The path is found by
    // walking up from the target, so record it and replay it backwards.
    down = ARENA_ARRAY(a, isize, depth);
    if (depth > 0 && !down) return CX_ERR_OOM;
    for (r = target, i = depth - 1; i >= 0; r = h->items[r].parent, i--) down[i] = r;
    for (i = 0; i < depth; i++) {
        const Revision *rev = revision_changes(h, fetched, down[i]);
        TRY(changeset_compose(a, a, &acc, &rev->forward, &next));
        acc = next;
        selection = &rev->after;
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
