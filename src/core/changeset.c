#include "core/changeset.h"

#include "core/array.h"
#include "core/text.h"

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

// Adds an insert of `len` bytes, its step in `a`. With `shared`, the step's
// text is those bytes, which are not copied; otherwise room for the text is
// taken in `into` and returned in `*out_text`, for the caller to fill in.
// Either way the insert joins the one before it where its bytes follow that
// one's in memory, or can be made to by growing that one's in place (when
// its text is the newest thing in `into`), instead of adding a step.
//
// Keeps the change set in canonical order: at any one position, inserted
// text comes before deleted text. "Delete then insert" and "insert then
// delete" produce the same text, and storing them one way means positions
// map the same way whichever order the steps arrived in.
static Status insert_step(Arena *a, Arena *into, ChangeSet *cs, u8 *shared, isize len,
                          u8 **out_text) {
    ChangeOp held = {CHANGE_DELETE, 0, NULL};
    bool have_held = false;
    u8 *dst = NULL;

    *out_text = NULL;
    // Room for one more step, taken before the text is allocated so that
    // putting the held delete back below cannot fail.
    TRY(ARRAY_RESERVE(a, cs, cs->len + 1));
    if (cs->len > 0 && cs->items[cs->len - 1].kind == CHANGE_DELETE) {
        held = cs->items[--cs->len];
        have_held = true;
    }

    if (cs->len > 0 && cs->items[cs->len - 1].kind == CHANGE_INSERT) {
        ChangeOp *last = &cs->items[cs->len - 1];
        if (shared ? last->text + last->len == shared
                   : arena_try_extend(into, last->text, (usize)last->len,
                                      (usize)(last->len + len))) {
            dst = last->text + last->len;
            last->len += len;
        }
    }
    if (!dst) {
        dst = shared ? shared : arena_push(into, (usize)len, 1);
        if (dst) {
            ChangeOp op = {CHANGE_INSERT, len, dst};
            cs->items[cs->len++] = op;
        }
    }
    if (have_held) cs->items[cs->len++] = held;
    if (!dst) return CX_ERR_OOM;
    cs->len_after += len;
    *out_text = dst;
    return CX_OK;
}

Status changeset_insert(Arena *a, ChangeSet *cs, Str text) {
    u8 *dst;
    if (text.len == 0) return CX_OK;
    TRY(insert_step(a, a, cs, NULL, text.len, &dst));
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

bool changeset_single_edit(const ChangeSet *cs, TextEdit *out) {
    isize pos = 0, i;
    bool found = false;
    *out = (TextEdit){0};
    for (i = 0; i < cs->len; i++) {
        ChangeOp op = cs->items[i];
        if (op.kind == CHANGE_RETAIN) {
            pos += op.len;
            continue;
        }
        if (!found) {
            out->from = out->to = pos;
            found = true;
        } else if (cs->items[i - 1].kind == CHANGE_RETAIN ||
                   (op.kind == CHANGE_INSERT && out->text.len > 0)) {
            *out = (TextEdit){0};
            return false;
        }
        if (op.kind == CHANGE_INSERT) {
            out->text = (Str){op.text, op.len};
        } else {
            out->to += op.len;
            pos += op.len;
        }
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

// One pass: the kept stretches of `text` and the inserted text go into a
// builder in order, which shares every node of `text` lying wholly inside
// a kept stretch.
Status changeset_apply(const ChangeSet *cs, Rope text, Rope *out) {
    RopeBuilder b;
    Status st = CX_OK;
    isize pos = 0, i;

    *out = rope_empty(text.pool);
    if (cs->len_before != text.len) return CX_ERR_INVALID_ARG;

    rope_builder_init(&b, text.pool);
    for (i = 0; i < cs->len && st == CX_OK; i++) {
        ChangeOp op = cs->items[i];
        switch (op.kind) {
        case CHANGE_RETAIN:
            st = rope_builder_append_rope(&b, text, pos, pos + op.len);
            pos += op.len;
            break;
        case CHANGE_DELETE: pos += op.len; break;
        case CHANGE_INSERT: st = rope_builder_append(&b, (Str){op.text, op.len}); break;
        }
    }
    // The builder keeps the first failure, and finish reports it.
    return rope_builder_finish(&b, out);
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
            TRY(insert_step(a, a, out, NULL, op.len, &deleted));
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

// Below this many bytes, text is copied into `a` rather than kept in `text`:
// a short piece costs less to copy than the step it would add, and copies
// placed side by side in `a` join into one step, as typing at many cursors
// makes them.
#define CHANGESET_SHARE_MIN ((isize)KB(1))

Status changeset_compose(Arena *a, Arena *text, const ChangeSet *first, const ChangeSet *second,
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
            u8 *dst;
            TRY(insert_step(a, opb->len >= CHANGESET_SHARE_MIN ? text : a, out, NULL, opb->len,
                            &dst));
            memcpy(dst, opb->text, (usize)opb->len);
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
            u8 *piece = opa->text + ua, *dst;
            if (arena_holds(text, opa->text)) {
                TRY(insert_step(a, text, out, piece, n, &dst));
            } else {
                TRY(insert_step(a, n >= CHANGESET_SHARE_MIN ? text : a, out, NULL, n, &dst));
                memcpy(dst, piece, (usize)n);
            }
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

isize changeset_mapper_map(ChangeMapper *m, isize pos, Assoc assoc) {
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

ChangeLines changeset_lines(const ChangeSet *cs, Rope text) {
    return (ChangeLines){cs, text, 0, 0, -1, -1};
}

bool changeset_lines_touch(ChangeLines *w, isize pos) {
    const ChangeSet *cs = w->cs;
    while (w->to < pos && w->op < cs->len) {
        isize start;
        if (cs->items[w->op].kind == CHANGE_RETAIN) {
            w->at += cs->items[w->op++].len;
            continue;
        }
        start = w->at;
        for (; w->op < cs->len && cs->items[w->op].kind != CHANGE_RETAIN; w->op++) {
            if (cs->items[w->op].kind == CHANGE_DELETE) w->at += cs->items[w->op].len;
        }
        w->from = text_line_start(w->text, start);
        w->to = text_line_end(w->text, w->at);
    }
    return pos >= w->from && pos <= w->to;
}

isize changeset_map_pos(const ChangeSet *cs, isize pos, Assoc assoc) {
    ChangeMapper m = {cs, 0, 0, 0};
    return changeset_mapper_map(&m, pos, assoc);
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
            from = to = changeset_mapper_map(&m, r.head, ASSOC_AFTER);
        } else {
            // Text inserted at either end stays outside the range.
            from = changeset_mapper_map(&m, range_from(r), ASSOC_AFTER);
            to = changeset_mapper_map(&m, range_to(r), ASSOC_BEFORE);
            if (to < from) to = from; // everything in between was deleted
        }
        out->items[i] = range_is_forward(r) ? range_new(from, to) : range_new(to, from);
    }
    out->len = sel->len;
    out->primary = sel->primary;
    selection_normalize(out);
    return CX_OK;
}
