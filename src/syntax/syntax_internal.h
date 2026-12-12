// What the files of syntax/ share and nothing else sees: the checking of a
// query's conditions on a match (syntax.c).
#ifndef CELIX_SYNTAX_SYNTAX_INTERNAL_H
#define CELIX_SYNTAX_SYNTAX_INTERNAL_H

#include <tree_sitter/api.h>

#include "base/base.h"
#include "core/rope.h"
#include "mem/arena.h"
#include "syntax/language.h"

// True if every condition of `list`, those of the match's pattern, holds of
// `match` in `text`. Uses `scratch` and leaves it as it found it.
bool syntax_predicates_hold(const LanguagePredicates *list, const TSQueryMatch *match,
                            Arena *scratch, Rope text);

#endif
