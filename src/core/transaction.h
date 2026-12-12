// Transaction: one complete editing step, as data. The changes to the text
// together with where the selection should be afterwards.
//
// Commands build a transaction and hand it over to be applied; they do not
// modify the document themselves. That one path is where undo history,
// syntax-tree updates and language-server notifications hook in.
#ifndef CELIX_CORE_TRANSACTION_H
#define CELIX_CORE_TRANSACTION_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "core/selection.h"
#include "mem/arena.h"

typedef struct Transaction {
    ChangeSet changes;
    // The selection after the change. If it has no ranges (len == 0), the
    // old selection is carried through the changes instead.
    Selection selection;
} Transaction;

// The selection after `t`, in `a`: its own, or `selection` carried through
// its changes. CX_ERR_INVALID_ARG if its own does not fit the new text.
MUST_CHECK Status transaction_selection(Arena *a, const Transaction *t,
                                        const Selection *selection, Selection *out);

// Applies `t` to a document's text and selection. `text` and `selection`
// are unchanged. The caller owns `*out_text`; `*out_selection` is in `a`.
//
// CX_ERR_INVALID_ARG if the changes were built for a different text length,
// or the transaction's selection does not fit the new text. On failure
// `*out_text` is the empty rope and nothing is leaked.
MUST_CHECK Status transaction_apply(Arena *a, const Transaction *t, Rope text,
                                    const Selection *selection, Rope *out_text,
                                    Selection *out_selection);

#endif
