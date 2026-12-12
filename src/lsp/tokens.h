// Semantic tokens: what a language server says each name and word of a
// document is (a parameter, a type, a macro), as the protocol writes it down.
//
// An answer is a list of numbers, five to a token: the line, as a count of
// lines after the token before; where on its line it starts, counted from the
// token before if that is on the same line and from the line's start if not;
// its length; its type, an index into the names the server gave for types
// when it started (its legend); and its modifiers, one bit for each index into
// the names it gave for those. Places are counted in the server's encoding
// (lsp/position.h). A later answer may be given as changes to the numbers of
// the one before.
#ifndef CELIX_LSP_TOKENS_H
#define CELIX_LSP_TOKENS_H

#include "base/base.h"
#include "core/rope.h"
#include "lsp/position.h"
#include "mem/arena.h"

// How many numbers make one token.
#define LSP_TOKEN_NUMBERS 5

// A change to the numbers of an earlier answer (a SemanticTokensEdit):
// `delete_count` of them from `start` on give way to the `count` of `data`.
typedef struct LspTokenEdit {
    isize start;
    isize delete_count;
    const u32 *data;
    isize count;
} LspTokenEdit;

// A token as a stretch of the text it was given for, [from, to), with its
// type and the bits of its modifiers as the server numbers them.
typedef struct LspToken {
    isize from;
    isize to;
    u32 type;
    u32 modifiers;
} LspToken;

// The numbers `data` of an earlier answer with `edits` made to them, in `a`.
// The edits may come in any order; each is made to the numbers as they were
// before any of them. CX_ERR_INVALID_ARG if one reaches past the end of
// `data` or two overlap. On failure `*out` is NULL and `*out_count` 0.
MUST_CHECK Status lsp_tokens_apply_edits(Arena *a, const u32 *data, isize count,
                                         const LspTokenEdit *edits, isize edit_count, u32 **out,
                                         isize *out_count);

// The tokens the numbers `data` stand for in `text`, whose places are counted
// in `encoding`, in the order given, in `a`. A token that runs past the end
// of its line ends there; one of no length, and one on a line past the last
// with those after it, are left out. CX_ERR_INVALID_ARG if `count` is not a
// multiple of LSP_TOKEN_NUMBERS or a token's type is not below `type_count`.
// On failure `*out` is NULL and `*out_count` 0. Costs the length of the lines
// the tokens are on, not a walk from each line's start per token.
MUST_CHECK Status lsp_tokens_decode(Arena *a, Rope text, LspEncoding encoding, const u32 *data,
                                    isize count, isize type_count, LspToken **out,
                                    isize *out_count);

#endif
