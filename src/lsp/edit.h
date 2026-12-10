// Edit: changes a language server asks to be made to a document, made
// into the editor's own replacements.
//
// A server sends a list of edits (formatting, completions, renames), each a
// range in the text as the server knows it and the text to put there. All
// the ranges are in that one text, not in the text as the edits before them
// leave it, and they come in any order. The editor wants byte offsets, in
// ascending order, that do not overlap (changeset_from_edits).
#ifndef CELIX_LSP_EDIT_H
#define CELIX_LSP_EDIT_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "core/text.h"
#include "lsp/position.h"
#include "mem/arena.h"

// One edit as a server says it: the text in `range` becomes `text`.
typedef struct LspEdit {
    LspRange range;
    Str text;
} LspEdit;

// The `count` edits a server made to `text`, the text as it was told of
// it, counting along lines in `encoding`, as replacements in `text`: `count`
// of them, in `a` (with some working space), ordered by where they start and
// then where they end. Edits that are the same range (inserts at one place)
// keep the server's order. The line breaks of their text are made `ending`'s.
// CX_ERR_INVALID_ARG, with `*out` NULL, if two overlap or a range ends
// before it starts: such a list cannot be made sense of, and none of it is
// to be applied.
MUST_CHECK Status lsp_edit_resolve(Arena *a, Rope text, LspEncoding encoding,
                                   TextLineEnding ending, const LspEdit *edits, isize count,
                                   TextEdit **out);

#endif
