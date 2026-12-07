#include "core/transaction.h"

Status transaction_apply(Arena *a, const Transaction *t, Rope text, const Selection *selection,
                         Rope *out_text, Selection *out_selection) {
    Status st;

    *out_text = rope_empty(text.pool);
    *out_selection = (Selection){0};

    // Settle the selection first: it can fail without anything to undo.
    if (t->selection.len > 0) {
        if (!selection_is_valid(&t->selection, t->changes.len_after)) return CX_ERR_INVALID_ARG;
        st = selection_copy(a, &t->selection, out_selection);
    } else {
        st = changeset_map_selection(a, &t->changes, selection, out_selection);
    }
    if (st == CX_OK) st = changeset_apply(&t->changes, text, out_text);
    if (st != CX_OK) *out_selection = (Selection){0};
    return st;
}
