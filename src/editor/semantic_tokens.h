// Semantic tokens: what a language server says each name and word of a
// document is (a parameter, a type, a macro), kept as stretches of the text
// with the theme's style of source text for each, for the view to lay over
// the syntax tree's colours (semantic_tokens_paint).
//
// A document holds the tokens of one answer at a time, and each answer
// replaces those before it. In between, every edit carries them along with
// the text, but for those it touched (one it reached into, or whose ends it
// put text at), which are dropped: what the server said of them may no
// longer hold, and the next answer says what does. So no token is ever drawn
// at a place it was not given for.
//
// Beside them is kept the answer they came from, as the server's numbers,
// which a server that can may answer the next question with changes to.
#ifndef CELIX_EDITOR_SEMANTIC_TOKENS_H
#define CELIX_EDITOR_SEMANTIC_TOKENS_H

#include "base/base.h"
#include "core/changeset.h"
#include "mem/arena.h"

// A token: the bytes [from, to) are drawn in the theme's style of source
// text `scope` (an index into Theme.scopes; never 0).
typedef struct SemanticSpan {
    isize from;
    isize to;
    u8 scope;
} SemanticSpan;

// The longest name of an answer that is kept; an answer with a longer one is
// kept without it, as if it had none.
#define SEMANTIC_TOKENS_ID_MAX 120

typedef struct SemanticTokens {
    Arena arena; // `items`; reserved when first needed
    SemanticSpan *items; // in order, none overlapping
    isize count;
    // The numbers of the answer they came from, and its name (empty if it has
    // none): in `answer_arena`, reserved when first needed. `answer_stamp`
    // grows whenever they change, so that a question can tell whether the
    // answer it named is still the one kept.
    Arena answer_arena;
    const u32 *answer;
    isize answer_count;
    u8 answer_id[SEMANTIC_TOKENS_ID_MAX];
    isize answer_id_len;
    u64 answer_stamp;
} SemanticTokens;

// Replaces the tokens with `spans`, which are in order of `from`; one that
// starts inside the one before is cut to start at its end, and is left out
// if nothing is left of it, as is one whose scope is 0. On failure there are
// none.
MUST_CHECK Status semantic_tokens_set(SemanticTokens *t, const SemanticSpan *spans, isize count);
// No tokens. Keeps the answer and the memory.
void semantic_tokens_clear(SemanticTokens *t);

// Keeps the numbers `answer` (copied) and their name `id`. On failure none is
// kept.
MUST_CHECK Status semantic_tokens_keep(SemanticTokens *t, Str id, const u32 *answer,
                                       isize count);
// No tokens and no answer kept.
void semantic_tokens_forget(SemanticTokens *t);
// Safe on a zeroed one.
void semantic_tokens_destroy(SemanticTokens *t);

// Carries the tokens through `changes`: those a change touches (it deletes
// any of their text, or inserts at or inside them) are dropped, the others
// move with their text.
void semantic_tokens_edit(SemanticTokens *t, const ChangeSet *changes);

// Lays the tokens over `scopes`, the scope of each byte of [from, to): each
// byte of a token there takes its scope.
void semantic_tokens_paint(const SemanticTokens *t, u8 *scopes, isize from, isize to);

#endif
