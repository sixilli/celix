#include "core/transaction.h"

Status transaction_selection(Arena *a, const Transaction *t, const Selection *selection,
                             Selection *out) {
    *out = (Selection){0};
    if (t->selection.len == 0) return changeset_map_selection(a, &t->changes, selection, out);
    if (!selection_is_valid(&t->selection, t->changes.len_after)) return CX_ERR_INVALID_ARG;
    return selection_copy(a, &t->selection, out);
}

Status transaction_apply(Arena *a, const Transaction *t, Rope text, const Selection *selection,
                         Rope *out_text, Selection *out_selection) {
    Status st;

    *out_text = rope_empty(text.pool);
    // Settle the selection first: it can fail without anything to undo.
    st = transaction_selection(a, t, selection, out_selection);
    if (st == CX_OK) st = changeset_apply(&t->changes, text, out_text);
    if (st != CX_OK) *out_selection = (Selection){0};
    return st;
}
