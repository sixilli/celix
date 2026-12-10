#include "core/changeset.h"

#include "core/array.h"

// ---------------------------------------------------------------------------
// Building
// ---------------------------------------------------------------------------

// Appends a retain or delete, merging with a preceding step of the same kind.
static Status push_span(Arena *a, ChangeSet *cs, ChangeKind kind, isize n) {
    ChangeOp op = {kind, n, NULL};
    if (n == 0) return CX_OK;
    if (cs->len > 0 && cs->items[cs->len - 1].kind == kind) {
        cs->items[cs->len - 1].len += n;
    } else {
        TRY(ARRAY_PUSH(a, cs, &op));
    }
    cs->len_before += n;
    if (kind == CHANGE_RETAIN) cs->len_after += n;
    return CX_OK;
}

Status changeset_retain(Arena *a, ChangeSet *cs, isize n) {
    return push_span(a, cs, CHANGE_RETAIN, n);
}

Status changeset_delete(Arena *a, ChangeSet *cs, isize n) {
    return push_span(a, cs, CHANGE_DELETE, n);
}

// Adds an insert of `len` bytes and returns where its text goes, for the
// caller to fill in. Keeps the change set in canonical order: at any one
// position, inserted text comes before deleted text. "Delete then insert"
// and "insert then delete" produce the same text, and storing them one way
// means positions map the same way whichever order the steps arrived in.
static Status insert_slot(Arena *a, ChangeSet *cs, isize len, u8 **out_text) {
    ChangeOp held = {CHANGE_DELETE, 0, NULL};
    bool have_held = false;
    u8 *text = NULL;

    *out_text = NULL;
    // Room for one more step, taken before the text is allocated so that
    // putting the held delete back below cannot fail.
    TRY(ARRAY_RESERVE(a, cs, cs->len + 1));
    if (cs->len > 0 && cs->items[cs->len - 1].kind == CHANGE_DELETE) {
        held = cs->items[--cs->len];
        have_held = true;
    }

    if (cs->len > 0 && cs->items[cs->len - 1].kind == CHANGE_INSERT) {
        // Appending to the previous insert: if its text is still the newest
        // thing in the arena, grow it in place instead of adding a step.
        ChangeOp *last = &cs->items[cs->len - 1];
        if (arena_try_extend(a, last->text, (usize)last->len, (usize)(last->len + len))) {
            text = last->text + last->len;
            last->len += len;
        }
    }
    if (!text) {
        text = arena_push(a, (usize)len, 1);
        if (text) {
            ChangeOp op = {CHANGE_INSERT, len, text};
            cs->items[cs->len++] = op;
        }
    }
    if (have_held) cs->items[cs->len++] = held;
    if (!text) return CX_ERR_OOM;
    cs->len_after += len;
    *out_text = text;
    return CX_OK;
}

Status changeset_insert(Arena *a, ChangeSet *cs, Str text) {
    u8 *dst;
    if (text.len == 0) return CX_OK;
    TRY(insert_slot(a, cs, text.len, &dst));
    memcpy(dst, text.ptr, (usize)text.len);
    return CX_OK;
}

Status changeset_from_edits(Arena *a, isize doc_len, const TextEdit *edits, isize count,
                            ChangeSet *out) {
    isize pos = 0, i;
    *out = (ChangeSet){0};
    for (i = 0; i < count; i++) {
        TextEdit e = edits[i];
        if (e.from < pos || e.to < e.from || e.to > doc_len) {
            *out = (ChangeSet){0};
            return CX_ERR_INVALID_ARG;
        }
        TRY(changeset_retain(a, out, e.from - pos));
        TRY(changeset_insert(a, out, e.text));
        TRY(changeset_delete(a, out, e.to - e.from));
        pos = e.to;
    }
    return changeset_retain(a, out, doc_len - pos);
}

Status changeset_identity(Arena *a, isize doc_len, ChangeSet *out) {
    *out = (ChangeSet){0};
    return changeset_retain(a, out, doc_len);
}

Status changeset_copy(Arena *a, const ChangeSet *cs, ChangeSet *out) {
    isize i;
    *out = (ChangeSet){0};
    TRY(ARRAY_RESERVE(a, out, cs->len));
    for (i = 0; i < cs->len; i++) {
        ChangeOp op = cs->items[i];
        switch (op.kind) {
        case CHANGE_RETAIN: TRY(changeset_retain(a, out, op.len)); break;
        case CHANGE_DELETE: TRY(changeset_delete(a, out, op.len)); break;
        case CHANGE_INSERT: TRY(changeset_insert(a, out, (Str){op.text, op.len})); break;
        }
    }
    return CX_OK;
}

bool changeset_is_identity(const ChangeSet *cs) {
    isize i;
    for (i = 0; i < cs->len; i++) {
        if (cs->items[i].kind != CHANGE_RETAIN) return false;
    }
    return true;
}

bool changeset_last_change(const ChangeSet *cs, isize *out_from, isize *out_to) {
    isize pos = 0, i;
    bool found = false;
    *out_from = *out_to = 0;
    for (i = 0; i < cs->len; i++) {
        ChangeOp op = cs->items[i];
        if (op.kind == CHANGE_RETAIN) {
            pos += op.len;
            continue;
        }
        // An insert and a delete side by side are one place.
        if (i == 0 || cs->items[i - 1].kind == CHANGE_RETAIN) *out_from = pos;
        if (op.kind == CHANGE_INSERT) pos += op.len;
        *out_to = pos;
        found = true;
    }
    return found;
}

isize changeset_first_change(const ChangeSet *cs) {
    if (cs->len == 0) return cs->len_before;
    return cs->items[0].kind == CHANGE_RETAIN ? cs->items[0].len : 0;
}

// ---------------------------------------------------------------------------
// Apply, invert
// ---------------------------------------------------------------------------

Status changeset_apply(const ChangeSet *cs, Rope text, Rope *out) {
    Rope current, next = rope_empty(text.pool);
    Status st = CX_OK;
    isize pos = 0, i;

    *out = rope_empty(text.pool);
    if (cs->len_before != text.len) return CX_ERR_INVALID_ARG;

    current = rope_retain(text);
    for (i = 0; i < cs->len && st == CX_OK; i++) {
        ChangeOp op = cs->items[i];
        switch (op.kind) {
        case CHANGE_RETAIN:
            pos += op.len;
            continue;
        case CHANGE_DELETE:
            st = rope_delete(current, pos, pos + op.len, &next);
            break;
        case CHANGE_INSERT:
            st = rope_insert(current, pos, (Str){op.text, op.len}, &next);
            pos += op.len;
            break;
        }
        if (st == CX_OK) {
            rope_release(&current);
            current = next;
        }
    }
    if (st != CX_OK) {
        rope_release(&current);
        return st;
    }
    *out = current;
    return CX_OK;
}

Status changeset_invert(Arena *a, const ChangeSet *cs, Rope original, ChangeSet *out) {
    isize pos = 0, i; // position in the original text

    *out = (ChangeSet){0};
    if (cs->len_before != original.len) return CX_ERR_INVALID_ARG;

    for (i = 0; i < cs->len; i++) {
        ChangeOp op = cs->items[i];
        switch (op.kind) {
        case CHANGE_RETAIN:
            TRY(changeset_retain(a, out, op.len));
            pos += op.len;
            break;
        case CHANGE_INSERT:
            TRY(changeset_delete(a, out, op.len));
            break;
        case CHANGE_DELETE: {
            // Put back what was deleted, read from the original text.
            u8 *deleted;
            TRY(insert_slot(a, out, op.len, &deleted));
            rope_copy(original, pos, pos + op.len, deleted);
            pos += op.len;
            break;
        }
        }
    }
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Compose
// ---------------------------------------------------------------------------

Status changeset_compose(Arena *a, const ChangeSet *first, const ChangeSet *second,
                         ChangeSet *out) {
    // `first` turns text X into Y; `second` turns Y into Z. Walk both at
    // once: `first` says where each stretch of Y came from, `second` says
    // what becomes of it. `ia`/`ib` index the current steps and `ua`/`ub`
    // count how much of each has been used.
    isize ia = 0, ib = 0, ua = 0, ub = 0;

    *out = (ChangeSet){0};
    if (first->len_after != second->len_before) return CX_ERR_INVALID_ARG;

    for (;;) {
        const ChangeOp *opa = ia < first->len ? &first->items[ia] : NULL;
        const ChangeOp *opb = ib < second->len ? &second->items[ib] : NULL;
        isize n, left_a, left_b;

        // Text `first` deletes never reaches Y, so `second` has no say.
        if (opa && opa->kind == CHANGE_DELETE) {
            TRY(changeset_delete(a, out, opa->len));
            ia++;
            continue;
        }
        // Text `second` inserts comes from nowhere in Y.
        if (opb && opb->kind == CHANGE_INSERT) {
            TRY(changeset_insert(a, out, (Str){opb->text, opb->len}));
            ib++;
            continue;
        }
        if (!opa && !opb) break;
        // Lengths were checked above, so the two run out together.
        ASSERT(opa && opb);

        // `opa` produces a stretch of Y (retain or insert) and `opb`
        // consumes one (retain or delete). Handle the part they share.
        left_a = opa->len - ua;
        left_b = opb->len - ub;
        n = left_a < left_b ? left_a : left_b;
        if (opa->kind == CHANGE_RETAIN) {
            if (opb->kind == CHANGE_RETAIN) {
                TRY(changeset_retain(a, out, n));
            } else {
                TRY(changeset_delete(a, out, n));
            }
        } else if (opb->kind == CHANGE_RETAIN) {
            TRY(changeset_insert(a, out, (Str){opa->text + ua, n}));
        }
        // Otherwise: inserted by `first`, deleted by `second`. Nothing.

        ua += n;
        ub += n;
        if (ua == opa->len) {
            ia++;
            ua = 0;
        }
        if (ub == opb->len) {
            ib++;
            ub = 0;
        }
    }
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Mapping positions
// ---------------------------------------------------------------------------

// Walks a change set once to map a non-decreasing series of positions.
typedef struct ChangeMapper {
    const ChangeSet *cs;
    isize op;      // current step
    isize old_pos; // where that step starts in the old text
    isize new_pos; // and in the new text
} ChangeMapper;

// Positions must be passed in non-decreasing order; for equal positions,
// ASSOC_BEFORE calls must come before ASSOC_AFTER ones.
static isize mapper_map(ChangeMapper *m, isize pos, Assoc assoc) {
    const ChangeSet *cs = m->cs;
    ASSERT(pos >= 0 && pos <= cs->len_before);
    // The walk only gets ahead of a position by crossing a deletion that
    // contains it, and such a position maps to where the walk now stands.
    if (pos < m->old_pos) pos = m->old_pos;
    while (m->op < cs->len) {
        ChangeOp op = cs->items[m->op];
        switch (op.kind) {
        case CHANGE_RETAIN:
            if (pos < m->old_pos + op.len) return m->new_pos + (pos - m->old_pos);
            m->old_pos += op.len;
            m->new_pos += op.len;
            break;
        case CHANGE_DELETE:
            // A position inside the deleted text collapses to its end, which
            // is the same place in the new text as its start.
            if (pos < m->old_pos + op.len) pos = m->old_pos + op.len;
            m->old_pos += op.len;
            break;
        case CHANGE_INSERT:
            if (pos == m->old_pos && assoc == ASSOC_BEFORE) return m->new_pos;
            m->new_pos += op.len;
            break;
        }
        m->op++;
    }
    return m->new_pos + (pos - m->old_pos);
}

isize changeset_map_pos(const ChangeSet *cs, isize pos, Assoc assoc) {
    ChangeMapper m = {cs, 0, 0, 0};
    return mapper_map(&m, pos, assoc);
}

Status changeset_map_selection(Arena *a, const ChangeSet *cs, const Selection *sel,
                               Selection *out) {
    ChangeMapper m = {cs, 0, 0, 0};
    isize i;

    *out = (Selection){0};
    TRY(ARRAY_RESERVE(a, out, sel->len));
    // The ranges are sorted and disjoint, so their ends form a
    // non-decreasing series and one walk of the change set maps them all.
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        isize from, to;
        if (range_to(r) > cs->len_before) {
            *out = (Selection){0};
            return CX_ERR_INVALID_ARG;
        }
        if (range_is_empty(r)) {
            from = to = mapper_map(&m, r.head, ASSOC_AFTER);
        } else {
            // Text inserted at either end stays outside the range.
            from = mapper_map(&m, range_from(r), ASSOC_AFTER);
            to = mapper_map(&m, range_to(r), ASSOC_BEFORE);
            if (to < from) to = from; // everything in between was deleted
        }
        out->items[i] = range_is_forward(r) ? range_new(from, to) : range_new(to, from);
    }
    out->len = sel->len;
    out->primary = sel->primary;
    selection_normalize(out);
    return CX_OK;
}
