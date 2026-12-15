#include "core/changeset.h"

#include "core/array.h"
#include "core/text.h"

// ---------------------------------------------------------------------------
// Building
// ---------------------------------------------------------------------------

// Appends a retain or delete of `n` bytes (nothing for none) to a change set
// that has room for one more step, merging with a preceding step of the same
// kind.
static void put_span(ChangeSet *cs, ChangeKind kind, isize n) {
    if (n == 0) return;
    if (cs->len > 0 && cs->items[cs->len - 1].kind == kind) {
        cs->items[cs->len - 1].len += n;
    } else {
        cs->items[cs->len++] = (ChangeOp){kind, n, NULL};
    }
    cs->len_before += n;
    if (kind == CHANGE_RETAIN) cs->len_after += n;
}

// Appends an insert of the `len` bytes at `text`, which are not copied, to a
// change set that has room for one more step. The insert joins the one
// before it where its bytes follow that one's in memory, instead of adding a
// step.
//
// Keeps the change set in canonical order: at any one position, inserted
// text comes before deleted text. "Delete then insert" and "insert then
// delete" produce the same text, and storing them one way means positions
// map the same way whichever order the steps arrived in.
static void put_insert(ChangeSet *cs, u8 *text, isize len) {
    isize at = cs->len;
    if (at > 0 && cs->items[at - 1].kind == CHANGE_DELETE) at--;
    if (at > 0 && cs->items[at - 1].kind == CHANGE_INSERT &&
        cs->items[at - 1].text + cs->items[at - 1].len == text) {
        cs->items[at - 1].len += len;
    } else {
        if (at < cs->len) cs->items[cs->len] = cs->items[at];
        cs->items[at] = (ChangeOp){CHANGE_INSERT, len, text};
        cs->len++;
    }
    cs->len_after += len;
}

Status changeset_retain(Arena *a, ChangeSet *cs, isize n) {
    ASSERT(n >= 0);
    if (n > 0) TRY(ARRAY_RESERVE(a, cs, cs->len + 1));
    put_span(cs, CHANGE_RETAIN, n);
    return CX_OK;
}

Status changeset_delete(Arena *a, ChangeSet *cs, isize n) {
    if (n > 0) TRY(ARRAY_RESERVE(a, cs, cs->len + 1));
    put_span(cs, CHANGE_DELETE, n);
    return CX_OK;
}

// The text is taken at the top of `a`, so it follows the insert before it
// in memory, and joins it, whenever that one's text is the newest thing in
// `a`.
Status changeset_insert(Arena *a, ChangeSet *cs, Str text) {
    u8 *dst;
    if (text.len == 0) return CX_OK;
    TRY(ARRAY_RESERVE(a, cs, cs->len + 1));
    dst = arena_push(a, (usize)text.len, 1);
    if (!dst) return CX_ERR_OOM;
    memcpy(dst, text.ptr, (usize)text.len);
    put_insert(cs, dst, text.len);
    return CX_OK;
}

// The steps and the text are each taken in one piece, sized by a first pass
// over the edits, so that an edit costs no allocation of its own.
Status changeset_from_edits(Arena *a, isize doc_len, const TextEdit *edits, isize count,
                            ChangeSet *out) {
    isize pos = 0, steps = 0, bytes = 0, i;
    u8 *text = NULL;

    *out = (ChangeSet){0};
    for (i = 0; i < count; i++) {
        const TextEdit *e = &edits[i];
        if (e->from < pos || e->to < e->from || e->to > doc_len) return CX_ERR_INVALID_ARG;
        steps += (e->from > pos) + (e->text.len > 0) + (e->to > e->from);
        bytes += e->text.len;
        pos = e->to;
    }
    TRY(ARRAY_RESERVE(a, out, steps + (doc_len > pos)));
    if (bytes > 0) {
        text = arena_push(a, (usize)bytes, 1);
        if (!text) {
            *out = (ChangeSet){0};
            return CX_ERR_OOM;
        }
    }
    pos = 0;
    for (i = 0; i < count; i++) {
        const TextEdit *e = &edits[i];
        put_span(out, CHANGE_RETAIN, e->from - pos);
        if (e->text.len > 0) {
            ASSERT(text);
            memcpy(text, e->text.ptr, (usize)e->text.len);
            put_insert(out, text, e->text.len);
            text += e->text.len;
        }
        put_span(out, CHANGE_DELETE, e->to - e->from);
        pos = e->to;
    }
    put_span(out, CHANGE_RETAIN, doc_len - pos);
    return CX_OK;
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

    // Each step of `cs` gives at most one of the inverse.
    TRY(ARRAY_RESERVE(a, out, cs->len));
    for (i = 0; i < cs->len; i++) {
        ChangeOp op = cs->items[i];
        switch (op.kind) {
        case CHANGE_RETAIN:
            put_span(out, CHANGE_RETAIN, op.len);
            pos += op.len;
            break;
        case CHANGE_INSERT: put_span(out, CHANGE_DELETE, op.len); break;
        case CHANGE_DELETE: {
            // Put back what was deleted, read from the original text.
            u8 *deleted = arena_push(a, (usize)op.len, 1);
            if (!deleted) {
                *out = (ChangeSet){0};
                return CX_ERR_OOM;
            }
            rope_copy(original, pos, pos + op.len, deleted);
            put_insert(out, deleted, op.len);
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
    // what becomes of it. `ia`/`ib` index the next steps, and `ra`/`rb` are
    // what is left of the current ones, with no length once used up.
    //
    // Each turn of the loop finishes a step of one or the other and adds at
    // most one to the result, so room for as many as the two have is taken
    // once. Copied text goes at the top of its arena, where it follows, and
    // so joins, an insert whose text is the newest thing there.
    ChangeOp ra = {CHANGE_RETAIN, 0, NULL}, rb = {CHANGE_RETAIN, 0, NULL};
    isize ia = 0, ib = 0;

    *out = (ChangeSet){0};
    if (first->len_after != second->len_before) return CX_ERR_INVALID_ARG;
    TRY(ARRAY_RESERVE(a, out, first->len + second->len));

    for (;;) {
        u8 *piece = NULL;
        bool copy = true;
        isize n;

        while (ra.len == 0 && ia < first->len) ra = first->items[ia++];
        while (rb.len == 0 && ib < second->len) rb = second->items[ib++];
        // Text `first` deletes never reaches Y, so `second` has no say.
        if (ra.len > 0 && ra.kind == CHANGE_DELETE) {
            put_span(out, CHANGE_DELETE, ra.len);
            ra.len = 0;
            continue;
        }
        if (rb.len > 0 && rb.kind == CHANGE_INSERT) {
            // Text `second` inserts comes from nowhere in Y.
            piece = rb.text;
            n = rb.len;
            rb.len = 0;
        } else {
            if (ra.len == 0 && rb.len == 0) break;
            // Lengths were checked above, so the two run out together.
            ASSERT(ra.len > 0 && rb.len > 0);

            // `ra` produces a stretch of Y (retain or insert) and `rb`
            // consumes one (retain or delete). Handle the part they share.
            // What `first` inserts and `second` deletes leaves nothing.
            n = ra.len < rb.len ? ra.len : rb.len;
            if (ra.kind == CHANGE_RETAIN) {
                put_span(out, rb.kind, n);
            } else {
                if (rb.kind == CHANGE_RETAIN) {
                    piece = ra.text;
                    copy = !arena_holds(text, ra.text);
                }
                ra.text += n;
            }
            ra.len -= n;
            rb.len -= n;
        }
        if (piece && copy) {
            u8 *dst = arena_push(n >= CHANGESET_SHARE_MIN ? text : a, (usize)n, 1);
            if (!dst) {
                *out = (ChangeSet){0};
                return CX_ERR_OOM;
            }
            memcpy(dst, piece, (usize)n);
            piece = dst;
        }
        if (piece) put_insert(out, piece, n);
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
    bool apart = true;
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
        if (i > 0 && !range_apart(out->items[i - 1], out->items[i])) apart = false;
    }
    out->len = sel->len;
    out->primary = sel->primary;
    if (!apart) selection_normalize(out);
    return CX_OK;
}
