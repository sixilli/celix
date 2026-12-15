#include "editor/jumps.h"

// Spans that have dropped off the list stay in the arena as waste. Past this
// much in use, the live ones are repacked.
#define JUMPS_REPACK_AT MB(1)

Status jumps_init(Jumps *j) {
    memset(j, 0, sizeof *j);
    return arena_init(&j->arena, GB(1));
}

// The list's jumps are parked in their documents only between operations:
// each one that changes the list takes them all out first, because moving a
// jump moves the spans a document points at, and puts them back after.
static void unpark_all(Jumps *j) {
    isize i;
    for (i = 0; i < j->len; i++) document_forget_spans(j->items[i].doc, &j->items[i].spans);
}

static void park_all(Jumps *j) {
    isize i;
    for (i = 0; i < j->len; i++) document_park_spans(j->items[i].doc, &j->items[i].spans);
}

void jumps_destroy(Jumps *j) {
    unpark_all(j);
    arena_destroy(&j->arena);
    memset(j, 0, sizeof *j);
}

static bool same_place(const Jump *jump, i32 buffer_id, const Selection *selection) {
    isize i;
    if (jump->buffer_id != buffer_id || jump_range_count(jump) != selection->len ||
        jump->primary != selection->primary) {
        return false;
    }
    for (i = 0; i < selection->len; i++) {
        if (!range_eq(jump_range(jump, i), selection->items[i])) return false;
    }
    return true;
}

// Copies the live spans out to `scratch`, empties the arena and copies them
// back. If memory runs out the list is emptied: jumps are a convenience, and
// a list pointing at freed memory is not. The jumps are not parked.
static void repack(Jumps *j, Arena *scratch) {
    ArenaMark mark = arena_mark(scratch);
    DocumentSpan *saved[JUMPS_MAX];
    Status st = CX_OK;
    isize len = j->len, i;
    for (i = 0; i < len && st == CX_OK; i++) {
        isize count = j->items[i].spans.count;
        saved[i] = ARENA_ARRAY(scratch, DocumentSpan, count);
        if (saved[i]) {
            memcpy(saved[i], j->items[i].spans.items, (usize)count * sizeof(DocumentSpan));
        } else {
            st = CX_ERR_OOM;
        }
    }
    arena_reset(&j->arena);
    for (i = 0; i < len && st == CX_OK; i++) {
        isize count = j->items[i].spans.count;
        j->items[i].spans.items = ARENA_ARRAY(&j->arena, DocumentSpan, count);
        if (j->items[i].spans.items) {
            memcpy(j->items[i].spans.items, saved[i], (usize)count * sizeof(DocumentSpan));
        } else {
            st = CX_ERR_OOM;
        }
    }
    if (st != CX_OK) {
        arena_reset(&j->arena);
        j->len = 0;
        j->current = 0;
    }
    arena_rewind(mark);
}

Status jumps_record(Jumps *j, Arena *scratch, Document *doc, i32 buffer_id,
                    const Selection *selection) {
    Status st = CX_OK;
    isize i;

    unpark_all(j);
    // What lay ahead is discarded: something new is happening from here.
    j->len = j->current;
    if (!(j->current > 0 && same_place(&j->items[j->current - 1], buffer_id, selection))) {
        DocumentSpan *spans;
        if (j->len == JUMPS_MAX) {
            for (i = 0; i + 1 < j->len; i++) j->items[i] = j->items[i + 1];
            j->len--;
        }
        if (j->arena.used > JUMPS_REPACK_AT) repack(j, scratch);
        ASSERT(j->len >= 0 && j->len < JUMPS_MAX);
        spans = ARENA_ARRAY(&j->arena, DocumentSpan, 2 * selection->len);
        if (!spans) {
            st = CX_ERR_OOM;
        } else {
            for (i = 0; i < selection->len; i++) {
                isize anchor = selection->items[i].anchor, head = selection->items[i].head;
                spans[2 * i] = (DocumentSpan){anchor, anchor, true};
                spans[2 * i + 1] = (DocumentSpan){head, head, true};
            }
            j->items[j->len] =
                (Jump){buffer_id, doc, {spans, 2 * selection->len, NULL}, selection->primary};
            j->len++;
            j->current = j->len;
        }
    }
    park_all(j);
    return st;
}

Status jumps_backward(Jumps *j, Arena *scratch, Document *here_doc, i32 here_buffer,
                      const Selection *here, isize count, Jump *out, bool *out_moved) {
    *out_moved = false;
    *out = (Jump){0};
    if (j->current == j->len) {
        // From the head: make "here" the newest jump (it may be already)
        // and stand on it.
        if (j->len == 0) return CX_OK; // nowhere to go back to
        TRY(jumps_record(j, scratch, here_doc, here_buffer, here));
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
    if (j->current + 1 >= j->len) return false;
    j->current = j->current + count < j->len ? j->current + count : j->len - 1;
    *out = j->items[j->current];
    return true;
}

void jumps_forget_buffer(Jumps *j, i32 buffer_id) {
    isize i, kept = 0, current = j->current;
    unpark_all(j);
    for (i = 0; i < j->len; i++) {
        if (j->items[i].buffer_id == buffer_id) {
            if (i < j->current) current--;
            continue;
        }
        j->items[kept++] = j->items[i];
    }
    j->len = kept;
    j->current = current < kept ? current : kept;
    park_all(j);
}
