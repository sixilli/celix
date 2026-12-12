// Scope: what a piece of source text is, as far as colouring it goes: a
// keyword, a string, a comment.
//
// A language's highlight query labels parts of the syntax tree with names
// such as "keyword" or "function.builtin". Names are dotted, most general
// part first, and query authors are free to invent finer ones. The queries
// celix comes with are nvim-treesitter's and use its names
// ("keyword.return", "variable.member"). The editor knows the fixed set
// below, each by one name and by what queries written to other conventions
// call it ("conditional" is "keyword", "field" is "property"); a name it
// does not know falls back to the longest leading part that it does
// ("function.method.call" is "function").
//
// A theme may style finer names than these (editor/theme.h): this set is
// what it is drawn with where it does not, and what the other names of a
// scope are taken to mean.
#ifndef CELIX_SYNTAX_SCOPE_H
#define CELIX_SYNTAX_SCOPE_H

#include "base/base.h"

typedef enum Scope {
    SCOPE_NONE, // ordinary text
    SCOPE_ATTRIBUTE,
    SCOPE_COMMENT,
    SCOPE_CONSTANT,
    SCOPE_CONSTANT_BUILTIN,
    SCOPE_CONSTRUCTOR,
    SCOPE_ESCAPE, // an escape sequence inside a string
    SCOPE_FUNCTION,
    SCOPE_FUNCTION_BUILTIN,
    SCOPE_FUNCTION_SPECIAL, // macros and the like
    SCOPE_KEYWORD,
    SCOPE_LABEL,
    SCOPE_MODULE,
    SCOPE_NUMBER,
    SCOPE_OPERATOR,
    SCOPE_PROPERTY,
    SCOPE_PUNCTUATION,
    SCOPE_STRING,
    SCOPE_STRING_SPECIAL,
    SCOPE_TAG,
    SCOPE_TYPE,
    SCOPE_TYPE_BUILTIN,
    SCOPE_VARIABLE,
    SCOPE_VARIABLE_BUILTIN,
    SCOPE_VARIABLE_PARAMETER,
    SCOPE_COUNT
} Scope;

// The scope a query's name for something stands for: see above.
Scope scope_from_name(Str name);
// The scope that goes by exactly this name, with no falling back:
// SCOPE_NONE for "function.method", which scope_from_name takes for
// SCOPE_FUNCTION.
Scope scope_from_exact_name(Str name);

// The name a scope goes by in themes: "function.builtin". "" for
// SCOPE_NONE.
const char *scope_name(Scope scope);

#endif
