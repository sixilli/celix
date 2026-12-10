// Syntax: the syntax tree of one document, kept in step with its text, and
// what the tree says about how to colour it.
//
// The tree is tree-sitter's. It reads the text straight from the rope,
// without a copy, and when the text changes it is told what changed so
// that parsing again only has to look at what the change touched:
//
//   syntax_edit(&s, text_before, &changes);   // for every change, as made
//   ...
//   syntax_update(&s, languages, scratch, text_now, budget, &err);
//                                             // before the tree is used
//
// Any number of changes may go by between updates; the work is done once.
//
// Parsing a large file for the first time takes real time (see
// bench/results.md), so an update is given a budget. What happens to a
// parse that would overrun it depends on whether there is somewhere to do
// it in the background:
//
//   - Given an event loop, a first parse of a large text is not started
//     on the caller's thread at all, and any other parse that runs out of
//     time is carried on there: it runs as a job, on a snapshot of the
//     text. The document can be edited meanwhile; the edits are
//     remembered and the tree is told of them when it arrives. A tree
//     there already goes on colouring meanwhile, kept in step with the
//     edits; with none there is no colour until it arrives.
//   - With none, the parse is abandoned and the document goes without a
//     tree for the rest of the session.
#ifndef CELIX_SYNTAX_SYNTAX_H
#define CELIX_SYNTAX_SYNTAX_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "mem/arena.h"
#include "platform/loop.h"
#include "syntax/language.h"

// tree-sitter's; only syntax/ looks inside.
typedef struct TSParser TSParser;
typedef struct TSTree TSTree;
typedef struct TSQueryCursor TSQueryCursor;

// tree-sitter counts bytes in 32 bits. A longer document has no tree.
#define SYNTAX_MAX_BYTES ((isize)1 << 31)
// A first parse of this much text or more goes to the background when
// there is one. Smaller texts parse faster than the hand-over is worth:
// at about 10 MB a second this is some 25 ms.
#define SYNTAX_BACKGROUND_BYTES KB(256)

// A highlight of this many bytes or fewer is kept for the next call.
#define SYNTAX_CACHE_BYTES KB(256)

// Where a parse may be done in the background, and who to tell when one
// is finished and the tree is there to be used.
typedef struct SyntaxBackground {
    Loop *loop;
    void (*wake)(void *user); // may be NULL; called on the main thread
    void *user;
} SyntaxBackground;

typedef struct SyntaxParse SyntaxParse; // a parse in the background

typedef struct Syntax {
    Language *language; // NULL: plain text, and everything here does nothing
    TSParser *parser;
    TSTree *tree;          // NULL until the first update, and after giving up
    TSQueryCursor *cursor; // kept between uses
    bool stale;            // the text has changed since the tree was made
    bool gave_up;          // parsing took too long, or the text is too big
    // A parse in the background, and the edits made since it began, in
    // order, as tree-sitter wants to be told of them.
    SyntaxParse *parse;
    Arena edits_arena; // reserved when first needed
    void *edits;
    isize edit_count;
    isize edit_cap;
    // Counts every change to what a highlight would say: an edit, a new
    // tree, a dropped one.
    u64 generation;
    // The scopes last given by syntax_highlight, and what they were for.
    Arena cache_arena; // reserved when first needed
    u8 *cache;
    isize cache_from;
    isize cache_to;
    u64 cache_generation;
    const void *cache_query;
    u64 highlight_runs; // how many times the highlight query has run
} Syntax;

// A syntax with no tree yet. `language` may be NULL.
void syntax_init(Syntax *s, Language *language);
// Frees the tree. A parse in the background is told to stop and its
// result will be thrown away; it is still running until its job ends
// (see languages_destroy). Safe on a zeroed Syntax.
void syntax_destroy(Syntax *s);

// Says that the text is about to change: `before` is the text as it is,
// `changes` what is being done to it. Cheap; nothing is parsed.
void syntax_edit(Syntax *s, Rope before, const ChangeSet *changes);
// Says that the text has been replaced by something unrelated (a file was
// loaded over it): the tree is dropped and the next update starts afresh.
void syntax_reset(Syntax *s);

// Brings the tree up to date with `text`, loading the language first if
// this is its first use. Does nothing if nothing has changed.
//
// `background` may be NULL. With one, a parse that does not fit the budget
// goes on in the background (see the top of this file): the call returns
// CX_OK with no tree yet, and `background->wake` is called when there is
// one. Without, CX_ERR_BUSY if parsing did not finish within `budget_ms`:
// the document has no tree from then on.
//
// An error from loading the language is passed on, once (see
// language_load). `err` says what to tell the user. A language with no
// grammar installed is not an error; there is just no tree. Uses `scratch`
// and leaves it as it found it.
MUST_CHECK Status syntax_update(Syntax *s, Languages *languages, Arena *scratch, Rope text,
                                i64 budget_ms, const SyntaxBackground *background, Err *err);

// True if there is a tree and it matches the text given to the last update.
bool syntax_is_current(const Syntax *s);
// True while a parse is going on in the background.
bool syntax_is_parsing(const Syntax *s);

// What each byte of [from, to) is: `*out_scopes` is an array of to - from
// Scope values in `a`, SCOPE_NONE where the query has nothing to say, or
// NULL if there is no tree or no highlight query. The tree may be one
// not yet brought up to date (a parse is going on): it has been told of the
// edits, so its colour is close. Where captures overlap, the innermost
// wins, and among captures of the same node the one from the pattern
// written last in the query.
//
// The last answer (up to SYNTAX_CACHE_BYTES) is kept, and given again
// while the range and the tree are as they were.
//
// The cost is in proportion to the range, not the document: ask for what
// is on screen. Requires 0 <= from <= to <= text.len.
MUST_CHECK Status syntax_highlight(Syntax *s, Arena *a, Rope text, isize from, isize to,
                                   u8 **out_scopes);

// --- Walking the tree ---------------------------------------------------------
//
// A syntax tree's nodes are stretches of the text, one inside another: a
// name inside a call inside a statement inside a function. These go from
// one stretch to another. They need a tree that is up to date
// (syntax_update); with none, they find nothing.

typedef enum SyntaxStep {
    SYNTAX_PARENT,       // the node around: the smallest that covers more
    SYNTAX_FIRST_CHILD,  // the first node inside
    SYNTAX_NEXT_SIBLING, // the node after, under the same parent
    SYNTAX_PREV_SIBLING  // the node before
} SyntaxStep;

// Where `step` leads from [from, to). True, with the new range, if it
// leads anywhere; false, with the range as it was, if not (the top of the
// tree, a node with nothing in it, a range that is not a node's and so
// has no children). A range that is not exactly a node's counts as the
// smallest node that holds it. Siblings are named nodes only: punctuation
// and keywords are passed over. With no sibling in the direction asked
// for, the parent's is taken, and so on up.
bool syntax_step(const Syntax *s, SyntaxStep step, isize from, isize to, isize *out_from,
                 isize *out_to);

// True if the byte at `pos` is in a string, a character literal or a comment
// (what is substituted into a string, "${x}" or an f-string's "{x}", is
// not). False with no tree that is up to date.
bool syntax_in_literal(const Syntax *s, isize pos);

typedef struct SyntaxSpan {
    isize from;
    isize to;
} SyntaxSpan;

typedef enum SyntaxSet {
    SYNTAX_CHILDREN, // the nodes directly inside the range's node
    SYNTAX_SIBLINGS  // that node and all those beside it
} SyntaxSet;

// Several nodes at once, in order, in `a`: named nodes only. None (and
// CX_OK) if there is no tree, or nothing of the kind asked for.
MUST_CHECK Status syntax_nodes(const Syntax *s, Arena *a, SyntaxSet set, isize from, isize to,
                               SyntaxSpan **out_spans, isize *out_count);

// --- Text objects -------------------------------------------------------------
//
// What a language's text-object query (language.h) says a function, a type,
// a parameter or a comment is. These need a tree that is up to date, and a
// language that has such a query; with either missing they find nothing.

// True if the language has a text-object query at all (it is loaded with
// the language: see syntax_update).
bool syntax_has_objects(const Syntax *s);

// The smallest `object` that holds all of [from, to): the whole of it, or
// with `inside` what it holds (the whole, if the query marks no inside for
// it; and where the query marks an inside with no whole around it, that
// counts as an object for this purpose). False, with the range as it was, if the range is in no such object.
bool syntax_object_around(Syntax *s, LanguageObject object, bool inside, isize from, isize to,
                          isize *out_from, isize *out_to);

// The nearest `object` that starts after `pos` (or, going backward, before
// it), whole. `text_len` is the length of the text. False if there is none
// that way.
bool syntax_object_next(Syntax *s, LanguageObject object, bool forward, isize pos, isize text_len,
                        isize *out_from, isize *out_to);

#endif
