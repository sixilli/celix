#include "lsp/tokens.h"

#include <string.h>

#include "core/sort.h"

// An edit and where it was in the list, for putting them in order.
typedef struct OrderedEdit {
    const LspTokenEdit *edit;
    isize index;
} OrderedEdit;

static int compare_edits(const void *a, const void *b, void *ctx) {
    const OrderedEdit *x = a, *y = b;
    (void)ctx;
    if (x->edit->start != y->edit->start) return x->edit->start < y->edit->start ? -1 : 1;
    return x->index < y->index ? -1 : x->index > y->index;
}

Status lsp_tokens_apply_edits(Arena *a, const u32 *data, isize count, const LspTokenEdit *edits,
                              isize edit_count, u32 **out, isize *out_count) {
    ArenaMark mark;
    OrderedEdit *order;
    u32 *result;
    isize total = count, i, from = 0, n = 0;

    *out = NULL;
    *out_count = 0;
    for (i = 0; i < edit_count; i++) {
        const LspTokenEdit *e = &edits[i];
        if (e->start < 0 || e->delete_count < 0 || e->start > count ||
            e->delete_count > count - e->start) {
            return CX_ERR_INVALID_ARG;
        }
        total += e->count - e->delete_count;
    }
    result = ARENA_ARRAY(a, u32, total > 0 ? total : 1);
    if (!result) return CX_ERR_OOM;
    mark = arena_mark(a);
    order = ARENA_ARRAY(a, OrderedEdit, edit_count > 0 ? edit_count : 1);
    if (!order) {
        arena_rewind(mark);
        return CX_ERR_OOM;
    }
    for (i = 0; i < edit_count; i++) order[i] = (OrderedEdit){&edits[i], i};
    sort_array(order, edit_count, sizeof *order, compare_edits, NULL);
    for (i = 0; i < edit_count; i++) {
        const LspTokenEdit *e = order[i].edit;
        if (e->start < from) {
            arena_rewind(mark);
            return CX_ERR_INVALID_ARG;
        }
        if (e->start > from) {
            memcpy(result + n, data + from, (usize)(e->start - from) * sizeof *result);
        }
        n += e->start - from;
        if (e->count > 0) memcpy(result + n, e->data, (usize)e->count * sizeof *result);
        n += e->count;
        from = e->start + e->delete_count;
    }
    if (count > from) memcpy(result + n, data + from, (usize)(count - from) * sizeof *result);
    n += count - from;
    arena_rewind(mark);
    *out = result;
    *out_count = n;
    return CX_OK;
}

Status lsp_tokens_decode(Arena *a, Rope text, LspEncoding encoding, const u32 *data, isize count,
                         isize type_count, LspToken **out, isize *out_count) {
    LspPositionWalk walk = lsp_position_walk(text, encoding);
    LspToken *items;
    i64 line = 0, start = 0;
    isize i, n = 0;

    *out = NULL;
    *out_count = 0;
    if (count % LSP_TOKEN_NUMBERS != 0) return CX_ERR_INVALID_ARG;
    items = ARENA_ARRAY(a, LspToken, count > 0 ? count / LSP_TOKEN_NUMBERS : 1);
    if (!items) return CX_ERR_OOM;
    for (i = 0; i < count; i += LSP_TOKEN_NUMBERS) {
        const u32 *t = &data[i];
        isize character, end;
        LspToken token;
        if ((isize)t[3] >= type_count) return CX_ERR_INVALID_ARG;
        if (t[0] > 0) {
            line += t[0];
            start = t[1];
        } else {
            start += t[1];
        }
        if (line > text.newlines) break;
        // A line has no more units than bytes in either encoding: a place
        // further along is past its end, wherever exactly.
        character = start > text.len ? text.len : (isize)start;
        end = character + (isize)t[2] > text.len ? text.len : character + (isize)t[2];
        token.from = lsp_position_walk_to(&walk, (LspPosition){(isize)line, character});
        token.to = lsp_position_walk_to(&walk, (LspPosition){(isize)line, end});
        token.type = t[3];
        token.modifiers = t[4];
        if (token.to > token.from) items[n++] = token;
    }
    *out = items;
    *out_count = n;
    return CX_OK;
}
