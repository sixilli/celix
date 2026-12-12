// Locals: which definition a name in a document stands for, and where else
// that definition is named, worked out from the document's syntax tree and
// its language's locals query (language.h), without a language server.
//
// The query's captures are nvim-treesitter's: @local.scope marks a node
// whose definitions are not seen outside it, @local.definition.<kind> a name
// being defined, @local.reference a name being used ("#set!
// definition.<kind>.scope" moves a definition out of the scope it is in: to
// the one around that with "parent", to the whole file with "global"). The
// whole file is a scope whether the query says so or not.
//
// A name stands for the definitions of the same text in the innermost of the
// scopes around it that has any, wherever in that scope they are, and of
// those for the last one before it (else the first after it). One name and
// the others that stand for a definition in the same scope with the same
// text are one thing.
//
// The work is bounded: only the text of the largest node around the place
// asked about that is no larger than a reach is looked at (for a range, the
// same around each end, and what is between), so that every scope inside it
// is seen whole. Where the answer depends on text beyond it (a scope larger
// than the reach that has no such definition within it), the answer is that
// it is not known, not a guess. Each of these is pure: the tree and the
// query, nothing else. Only the document's own tree is looked at, not the
// layers of other languages inside it.
#ifndef CELIX_SYNTAX_LOCALS_H
#define CELIX_SYNTAX_LOCALS_H

#include "base/base.h"
#include "core/rope.h"
#include "mem/arena.h"
#include "syntax/language.h"
#include "syntax/syntax.h"

// The reach of the commands: a file of up to this is looked at whole. Some
// 50 ms of C at most.
#define LOCALS_REACH ((isize)MB(1))
// The reach of highlighting: a function of up to this is looked at whole,
// so that its parameters are known all through it. About 1 ms of C at most,
// for each frame that is drawn anew.
#define LOCALS_HIGHLIGHT_REACH ((isize)KB(16))

// A use of a name whose definition is known, and that definition's kind.
typedef struct LocalsUse {
    isize from;
    isize to;
    LanguageLocal kind;
} LocalsUse;

// Where the name at byte `pos` is defined: `*out_found` and the definition's
// span, or false if that is not known (no tree that is up to date, no locals
// query, no name there, or not within LOCALS_REACH of it). On a definition,
// that definition. Uses `a` for what it works out, and leaves it there.
MUST_CHECK Status locals_definition(Syntax *s, Arena *a, Rope text, isize pos, bool *out_found,
                                    SyntaxSpan *out);

// Every place that names what the name at byte `pos` names, its definitions
// and its uses, in order, in `a`: none if that is not known as for
// locals_definition, or the scope of the definitions is larger than
// LOCALS_REACH (some would be missed). The spans and what it took to find them are left
// in `a`.
MUST_CHECK Status locals_references(Syntax *s, Arena *a, Rope text, isize pos,
                                    SyntaxSpan **out_spans, isize *out_count);

// Each use of a name in [from, to) whose definition is known, in `a`, with
// LOCALS_HIGHLIGHT_REACH as the reach: for highlighting. The tree
// may be one told of edits and not parsed again, as syntax_highlight has it.
// None with no tree or no locals query. What it took is left in `a`.
// Requires 0 <= from <= to <= text.len.
MUST_CHECK Status locals_uses(Syntax *s, Arena *a, Rope text, isize from, isize to,
                              LocalsUse **out_uses, isize *out_count);

#endif
