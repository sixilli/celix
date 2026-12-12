#include "editor/inlay_hints.h"

#include "core/num.h"
#include "core/sort.h"
#include "core/strbuf.h"
#include "core/text.h"

// Room for the hints of one answer and their labels.
#define INLAY_HINTS_RESERVE MB(64)

// A hint's place, and where it was in the answer: what hints are sorted by.
typedef struct Placed {
    isize pos;
    isize index;
} Placed;

static int compare_placed(const void *a, const void *b, void *ctx) {
    const Placed *x = a, *y = b;
    (void)ctx;
    if (x->pos != y->pos) return x->pos < y->pos ? -1 : 1;
    return x->index < y->index ? -1 : x->index > y->index;
}

Status inlay_hints_set(InlayHints *h, Arena *scratch, const InlayHint *hints, isize count,
                       Rope text, bool ambiguous_wide) {
    ArenaMark mark = arena_mark(scratch);
    Placed *order;
    isize i, kept = 0;
    Status st = CX_OK;

    inlay_hints_clear(h);
    h->ambiguous_wide = ambiguous_wide;
    if (count == 0) return CX_OK;
    if (!h->arena.base) TRY(arena_init(&h->arena, INLAY_HINTS_RESERVE));
    order = ARENA_ARRAY(scratch, Placed, count);
    h->items = ARENA_ARRAY(&h->arena, VirtualText, num_min(count, INLAY_HINTS_MAX));
    if (!order || !h->items) st = CX_ERR_OOM;
    for (i = 0; i < count && st == CX_OK; i++) {
        order[i] = (Placed){text_cluster_start(text, num_clamp(hints[i].pos, 0, text.len)), i};
    }
    if (st == CX_OK) sort_array(order, count, sizeof *order, compare_placed, NULL);
    for (i = 0; i < count && kept < INLAY_HINTS_MAX && st == CX_OK; i++) {
        const InlayHint *hint = &hints[order[i].index];
        StrBuf out;
        i32 columns = 0;
        strbuf_init(&out, &h->arena);
        if (hint->pad_left) st = strbuf_append(&out, S(" "));
        if (st == CX_OK) {
            st = virtual_text_append_label(&out, hint->label, INLAY_HINT_COLUMNS_MAX,
                                           ambiguous_wide, &columns);
        }
        if (st != CX_OK || columns == 0) continue;
        if (hint->pad_right) st = strbuf_append(&out, S(" "));
        columns += (hint->pad_left ? 1 : 0) + (hint->pad_right ? 1 : 0);
        h->items[kept++] =
            (VirtualText){order[i].pos, (i32)columns, (u8)hint->kind, strbuf_str(&out)};
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        inlay_hints_clear(h);
        return st;
    }
    h->count = kept;
    if (kept > 0) h->generation++;
    return CX_OK;
}

void inlay_hints_clear(InlayHints *h) {
    if (h->arena.base) arena_reset(&h->arena);
    if (h->count > 0) h->generation++;
    h->items = NULL;
    h->count = 0;
}

void inlay_hints_destroy(InlayHints *h) {
    if (h->arena.base) arena_destroy(&h->arena);
    *h = (InlayHints){0};
}

isize inlay_hints_edit(InlayHints *h, Rope before, const ChangeSet *changes) {
    ChangeMapper mapper = {changes, 0, 0, 0};
    ChangeLines lines = changeset_lines(changes, before);
    isize i, kept = 0, dropped = before.len;
    for (i = 0; i < h->count; i++) {
        VirtualText item = h->items[i];
        if (changeset_lines_touch(&lines, item.pos)) {
            dropped = num_min(dropped, item.pos);
            continue;
        }
        item.pos = changeset_mapper_map(&mapper, item.pos, ASSOC_AFTER);
        h->items[kept++] = item;
    }
    h->count = kept;
    return dropped;
}
