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
//   - Given an event loop, a first parse under 4 MiB is tried on the
//     caller's thread within `budget_ms` first; if `budget_ms <= 0`, the
//     text is 4 MiB or larger, or any parse runs out of time, it is
//     carried on in the background as a job, on a snapshot of the text.
//     The document can be edited meanwhile; the edits are remembered and
//     the tree is told of them when it arrives. A tree there already goes
//     on colouring meanwhile, kept in step with the edits; with none there
//     is no colour until it arrives.
//   - With none, the parse is abandoned and the document goes without a
//     tree for the rest of the session.
//
// Text in another language inside the document's (the code in a Markdown
// fence, the inline text of its paragraphs) is a layer with a tree of its
// own, where the language's injection query (language.h) says. The layers
// are found again from the tree, and each parsed with the grammar of its
// language, by the update that brings the tree up to date, from the tree
// each had: within the same budget, and what does not fit goes on in the
// background the same way, the layer's earlier tree colouring meanwhile.
// With nowhere to do it, a layer that does not fit has no tree until the
// next change. A layer is found in another layer too, up to
// SYNTAX_LAYER_DEPTH_MAX deep. A language with no grammar installed is no
// layer: its text keeps the colours of the one around it. A layer's grammar
// is loaded when it is first found. Walking the tree, pairs and text objects
// use the document's own tree only.
#ifndef CELIX_SYNTAX_SYNTAX_H
#define CELIX_SYNTAX_SYNTAX_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "core/text.h"
#include "mem/arena.h"
#include "platform/loop.h"
#include "syntax/language.h"

// tree-sitter's; only syntax/ looks inside.
typedef struct TSParser TSParser;
typedef struct TSTree TSTree;
typedef struct TSQueryCursor TSQueryCursor;

// tree-sitter counts bytes in 32 bits. A longer document has no tree.
#define SYNTAX_MAX_BYTES ((isize)1 << 31)
// Size threshold used by tests for large-file background parsing;
// syntax_update itself tries foreground parsing within `budget_ms` for
// files under 4 MiB before falling back to the background.
#define SYNTAX_BACKGROUND_BYTES KB(256)

// Windowed parsing bounds: for documents larger than a small screenful when
// focus ranges are provided, syntax_update parses only windows of
// +-SYNTAX_WINDOW_MARGIN around each focus span, with SYNTAX_WINDOW_KEEP_MARGIN
// of hysteresis before re-windowing on scroll.
#define SYNTAX_WINDOW_BYTES ((isize)MB(2))
#define SYNTAX_WINDOW_MARGIN ((isize)KB(32))
#define SYNTAX_WINDOW_KEEP_MARGIN ((isize)KB(8))
#define SYNTAX_FOCUS_MAX 16

// A highlight of this many bytes or fewer is kept for the next call.
#define SYNTAX_CACHE_BYTES KB(256)

// The bounds of drawing brackets by depth (syntax_highlight): how many
// children of one node are walked before the range drawn, and how deep in
// the tree.
#define SYNTAX_RAINBOW_CHILDREN 1024
#define SYNTAX_RAINBOW_LEVELS 1024

// Where a parse, or the load of a language, may be done in the background,
// and who to tell when one is finished and the tree or the language is there
// to be used.
typedef LanguageBackground SyntaxBackground;

typedef struct SyntaxParse SyntaxParse; // a parse in the background

typedef struct SyntaxSpan {
    isize from;
    isize to;
} SyntaxSpan;

// How many layers deep text in other languages is looked for: a layer in the
// document's text is 1 deep, one in that 2.
#define SYNTAX_LAYER_DEPTH_MAX 4

// Text in another language, and its tree.
typedef struct SyntaxLayer {
    Language *language;
    TSTree *tree; // NULL if it has none: not parsed in time, or it could not be
    u32 depth;
    // Where its text starts and ends, kept up with edits; whether an edit
    // has touched [start, end] since it was parsed; and a hash of where its
    // ranges are, from `start`: a layer found again in the same place with
    // the same shape and untouched is not parsed again.
    isize start;
    isize end;
    bool touched;
    u64 shape;
} SyntaxLayer;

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
    // The layers, in order of depth and then of where they start, in
    // `layers_arena` (reserved when first needed), and whether they are to
    // be found again: the text or the tree has changed since. One parser
    // serves them all.
    SyntaxLayer *layers;
    isize layer_count;
    Arena layers_arena;
    bool layers_stale;
    TSParser *layer_parser;
    // Counts every change to what a highlight would say: an edit, a new
    // tree or layer, a dropped one.
    u64 generation;
    // The scopes last given by syntax_highlight, and what they were for.
    Arena cache_arena; // reserved when first needed
    u8 *cache;
    isize cache_from;
    isize cache_to;
    u64 cache_generation;
    const void *cache_query;
    u32 cache_scopes_version; // the language's `scopes_version` then
    bool cache_rainbow;       // and `rainbow`
    u64 highlight_runs; // how many times the highlight query has run
    // Focus spans and active parse windows (when `windowed` is true).
    SyntaxSpan focus[SYNTAX_FOCUS_MAX];
    isize focus_count;
    SyntaxSpan win_spans[SYNTAX_FOCUS_MAX];
    isize win_count;
    bool windowed;
    // Whether syntax_highlight draws brackets by depth (see there). Set by
    // whoever draws, before asking.
    bool rainbow;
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

// Sets the byte ranges of interest (visible viewports and primary cursor)
// for windowed parsing. When `count > 0`, syntax_update parses only windows
// of +-SYNTAX_WINDOW_MARGIN around `spans` instead of the whole document;
// pass `count == 0` (`spans == NULL`) for full-document parsing.
void syntax_focus(Syntax *s, const SyntaxSpan *spans, isize count);

// True when `s` has focus spans and updating to `text_len` will build a
// fresh window tree rather than incrementally updating the current one.
bool syntax_needs_fresh_window(const Syntax *s, isize text_len);

// Brings the tree and its layers up to date with `text`, loading the
// language synchronously first if this is its first use, and the language
// of a layer when one is first found. Does nothing if nothing has changed.
//
// `background` may be NULL. With one, a first parse under 4 MiB is tried
// on the caller's thread within `budget_ms` first; if `budget_ms <= 0`,
// the text is 4 MiB or larger, or any parse does not fit the budget, it
// goes on in the background (see the top of this file): the call returns
// CX_OK with no tree yet, and `background->wake` is called when there is
// one. Without, CX_ERR_BUSY if parsing did not finish within `budget_ms`:
// the document has no tree from then on.
//
// An error from loading the language, or a layer's, is passed on, once (see
// language_load). `err` says what to tell the user. A language with no
// grammar installed is not an error; there is just no tree. Running out of
// memory while finding the layers drops them all, until the next change,
// and is passed on: the document's own colours stay. Uses `scratch` and
// leaves it as it found it.
MUST_CHECK Status syntax_update(Syntax *s, Languages *languages, Arena *scratch, Rope text,
                                i64 budget_ms, const SyntaxBackground *background, Err *err);

// True if there is a tree and it matches the text given to the last update.
bool syntax_is_current(const Syntax *s);
// True while a parse is going on in the background.
bool syntax_is_parsing(const Syntax *s);

// What each byte of [from, to) is: `*out_scopes` is an array of to - from
// values in `a`, each what the language's `capture_scope` says of the
// capture that painted it (see languages_set_scopes), 0 where the query has
// nothing to say; or NULL if there is no tree or no highlight query. The tree may be one
// not yet brought up to date (a parse is going on): it has been told of the
// edits, so its colour is close. The layers' highlight queries colour over
// the document's. Where captures overlap, the one whose pattern ranks
// higher ("#set! priority") wins; with the same rank, the one from the
// deeper layer, then the innermost, and among captures of the same node the
// one from the pattern written last in the query. Where the language has a
// locals query, a use of a name whose definition it knows (syntax/locals.h)
// is drawn as that kind of definition is, "variable.parameter" for a
// parameter, where the highlight query says no more of it than "variable"
// (or nothing) at no higher priority than LANGUAGE_PRIORITY: in the
// document's own tree only.
//
// With `s->rainbow`, each bracket the tree has as a token of its own, ()[]{},
// is drawn in `rainbow_scope[depth % rainbow_count]` (see Language), over
// what the query said, where depth is the number of brackets open around it
// among the nodes above it: brackets inside strings and comments are not
// tokens, so they are left alone, and so are those in an error node and
// closers with no opener. Each layer counts from 0 again. A node with over
// SYNTAX_RAINBOW_CHILDREN children is entered at the child at `from`, as if
// no bracket had been opened among those before it, and nesting deeper than
// SYNTAX_RAINBOW_LEVELS nodes is not drawn.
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

// The names of the highlight query's captures that cover the byte at `pos`
// (the scopes a theme styles, "keyword.return"), one a line, the same name
// once, in the order the query gave them; or, with `winner_only`, only the
// one that colours it (see syntax_highlight for which that is), with no line
// break. Captures that mean nothing to the colouring are left out. Empty if
// there is no tree, no highlight query or nothing there. In `a`; a name is
// a view into the query.
MUST_CHECK Status syntax_scopes_at(Syntax *s, Arena *a, Rope text, isize pos, bool winner_only,
                                   Str *out);

// The most bytes syntax_subtree writes before it breaks off.
#define SYNTAX_SUBTREE_BYTES KB(64)

// The smallest node of the document's tree that holds [from, to) and all
// below it, named nodes only, as an indented S-expression with the field
// names: "(call_expression\n  function: (identifier)...)". Empty if the tree
// is not current (syntax_update). Broken off with "..." after
// SYNTAX_SUBTREE_BYTES. In `a`.
MUST_CHECK Status syntax_subtree(const Syntax *s, Arena *a, isize from, isize to, Str *out);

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

// --- Pairs --------------------------------------------------------------------
//
// Brackets and quotes found from the tree where it can say, and by counting
// characters (core/textobject.h) where it cannot. `text` is the text the tree
// was last brought up to date with.

// The innermost pair of `open` and `close` that has all of [from, to) within
// it, as textobject_pair has it (a range that is one of the two, or the whole
// pair, is within it); with both 0, the innermost of ( ) [ ] { }.
// `*out_open` and `*out_close` are where the two delimiters are.
//
// With a tree that is up to date, a pair is two one-character tokens under
// one node, so a bracket in a string or a comment is never the partner of
// one outside it, and an operator such as "<" has none. Inside a string, a
// comment, or a token the grammar does not break up (a run of prose), its
// own delimiters are counted first. Where the tree cannot say (none up to date,
// an error node) every bracket is counted, those in strings and comments
// passed over from code. False, with both `from`, if there is no such pair.
// The cost is in the depth of the tree and the number of children along the
// way, not in the length of the text, while the tree can say.
bool syntax_pair(const Syntax *s, Rope text, isize from, isize to, u32 open, u32 close,
                 isize *out_open, isize *out_close);

// The partner of the bracket at `pos`, one of ( ) [ ] { } < >, found as
// syntax_pair finds pairs. False, and `*out` is `pos`, if `pos` is not on a
// bracket or the bracket has no partner. Where brackets have to be counted
// (no tree up to date, an error node), only the bytes of [from, to) are
// looked at, as textobject_matching_bracket has it: that bounds the cost for
// a caller that asks every frame. A partner the tree gives may be outside them.
bool syntax_matching_bracket(const Syntax *s, Rope text, isize pos, isize from, isize to,
                             isize *out);

typedef enum SyntaxSet {
    SYNTAX_CHILDREN, // the nodes directly inside the range's node
    SYNTAX_SIBLINGS  // that node and all those beside it
} SyntaxSet;

// Several nodes at once, in order, in `a`: named nodes only. None (and
// CX_OK) if there is no tree, or nothing of the kind asked for.
MUST_CHECK Status syntax_nodes(const Syntax *s, Arena *a, SyntaxSet set, isize from, isize to,
                               SyntaxSpan **out_spans, isize *out_count);

// --- Node inspection and ad-hoc queries ---------------------------------------

typedef struct SyntaxNodeInfo {
    const char *type; // tree-sitter node type (static lifetime in grammar)
    isize from;       // start byte offset
    isize to;         // end byte offset
    u32 depth;        // depth from root (0 for root), disambiguates same-span parent/child
    bool named;       // ts_node_is_named
    bool has_error;   // ts_node_has_error
    bool is_missing;  // ts_node_is_missing
} SyntaxNodeInfo;

typedef struct SyntaxCapture {
    Str capture;      // capture name from query ("comment", "func.name"), in caller arena
    const char *type; // captured node's type
    isize from;       // start byte offset
    isize to;         // end byte offset
    u32 pattern;      // 0-based pattern index in query
} SyntaxCapture;

// The smallest node covering [from, to) (named only if `named_only`), or false
// if there is no tree. Clamps [from, to] to the tree's byte range; when
// `from == to` before the end of the tree, inspects the byte at `from`.
bool syntax_node_at(const Syntax *s, isize from, isize to, bool named_only, SyntaxNodeInfo *out);

// Steps from the node at `(from, to, depth)` (`depth == UINT32_MAX` for the
// deepest node covering [from, to)) in the direction of `step`. Returns false
// with `*out` zeroed if there is no tree or no destination node.
bool syntax_node_step_info(const Syntax *s, SyntaxStep step, isize from, isize to, u32 depth,
                           bool named_only, SyntaxNodeInfo *out);

// Direct children (named only if `named_only`) of the node at
// `(from, to, depth)`, allocated in `a`.
MUST_CHECK Status syntax_node_children_info(const Syntax *s, Arena *a, isize from, isize to,
                                            u32 depth, bool named_only, SyntaxNodeInfo **out_items,
                                            isize *out_count);

// Compiles and runs an ad-hoc tree-sitter query `query_scm` over bytes
// [from, to) of `s->tree`, returning all matching captures in `a`. Evaluates
// standard predicates (#eq?, #any-of?, #contains?, #match?, #lua-match?,
// #has-parent?, #has-ancestor?, #kind-eq? and their not- forms). Uses
// `scratch` and leaves it as it found it.
MUST_CHECK Status syntax_query_range(Syntax *s, Arena *a, Arena *scratch, Rope text, Str query_scm,
                                     isize from, isize to, SyntaxCapture **out_items,
                                     isize *out_count, Err *err);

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

// --- Indentation --------------------------------------------------------------

#define SYNTAX_INDENT_NONE (-1)

// Where a line's text should start, as the language's indent query says.
typedef struct SyntaxIndent {
    // The column, counting from 0; SYNTAX_INDENT_NONE where the query has no
    // opinion.
    i32 column;
    // -1 if `column` stands on its own. Otherwise the byte (an opening
    // delimiter of "indent.align") that the column was measured from: it
    // moves with the indentation of the line that holds it.
    isize anchor;
} SyntaxIndent;

// Where the text of a line should start. `split` is where the line begins:
// the start of a line that is there, or where a line break is about to go.
// `content` is where its text starts (its first character that is not
// blank), or -1 for a line that is to be empty. `unit` is how many columns a
// level of indentation is, `cols` how columns are counted.
//
// The query's captures are nvim-treesitter's (language.h), and the tree is
// walked up from the line's first token; for an empty line, from the last
// token before it:
//
//   - indent.begin on a node that starts on an earlier line and holds the
//     line is one level; nodes starting on the same row count once. For an
//     empty line it counts only if the node is still open there: it goes on
//     past `split`, its last token is missing, or (unless the last token
//     before was an indent.end) the node has an error or the pattern sets
//     "indent.immediate".
//   - indent.end on the last token before an empty line (or on a node ending
//     with it) closes it: the walk starts instead from the first token of
//     that line, and only nodes still open count.
//   - indent.branch on a node the line starts with is a level back;
//     indent.dedent on one that started on an earlier line is a level back.
//   - indent.align: inside it, lines line up with the first character after
//     its opening delimiter ("#set! indent.open_delimiter"), and a line that
//     starts with its closing one with the opening one; where nothing follows
//     the opening delimiter on its line it is an indent.begin instead.
//   - indent.zero on a node the line starts with puts it at column 0.
//   - indent.auto and indent.ignore on a node the line is inside, or that
//     the last token before an empty line is in: no opinion.
//   - A token loose in an error node, where the query says nothing of either,
//     is part of nothing the tree can tell: no opinion.
//
// No opinion either with no tree up to date, no indent query, or where
// `split` is in a layer of another language: the layers are not asked (one
// of the document's own language, Rust's macro arguments, is taken as the
// document's tree has it). Uses `scratch` and leaves it as it found it. Requires 0 <= split
// <= text.len and, unless -1, split <= content < text.len.
MUST_CHECK Status syntax_indent(Syntax *s, Arena *scratch, Rope text, isize split, isize content,
                                i32 unit, TextColumns cols, SyntaxIndent *out);

#endif
