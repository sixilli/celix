#include "syntax/scope.h"

#include "core/str.h"

#include "test.h"

void test_scope(void) {
    int scope;

    CHECK(scope_from_name(S("keyword")) == SCOPE_KEYWORD);
    CHECK(scope_from_name(S("function.builtin")) == SCOPE_FUNCTION_BUILTIN);
    // An unknown finer name falls back to the longest part that is known.
    CHECK(scope_from_name(S("keyword.control.return")) == SCOPE_KEYWORD);
    CHECK(scope_from_name(S("function.builtin.static")) == SCOPE_FUNCTION_BUILTIN);
    CHECK(scope_from_name(S("function.method")) == SCOPE_FUNCTION);
    CHECK(scope_from_name(S("punctuation.bracket")) == SCOPE_PUNCTUATION);
    // Other conventions' names for the same things.
    CHECK(scope_from_name(S("delimiter")) == SCOPE_PUNCTUATION);
    CHECK(scope_from_name(S("function.macro")) == SCOPE_FUNCTION_SPECIAL);
    CHECK(scope_from_name(S("constant.numeric.integer")) == SCOPE_NUMBER);
    CHECK(scope_from_name(S("variable.other.member")) == SCOPE_PROPERTY);
    CHECK(scope_from_name(S("conditional")) == SCOPE_KEYWORD);
    CHECK(scope_from_name(S("repeat")) == SCOPE_KEYWORD);
    CHECK(scope_from_name(S("preproc")) == SCOPE_KEYWORD);
    CHECK(scope_from_name(S("import")) == SCOPE_KEYWORD);
    CHECK(scope_from_name(S("field")) == SCOPE_PROPERTY);
    CHECK(scope_from_name(S("method")) == SCOPE_FUNCTION);
    CHECK(scope_from_name(S("method.call")) == SCOPE_FUNCTION);
    CHECK(scope_from_name(S("parameter")) == SCOPE_VARIABLE_PARAMETER);
    CHECK(scope_from_name(S("variable.member")) == SCOPE_PROPERTY);
    CHECK(scope_from_name(S("keyword.conditional.ternary")) == SCOPE_KEYWORD);
    CHECK(scope_from_name(S("string.regexp")) == SCOPE_STRING_SPECIAL);
    CHECK(scope_from_name(S("character.special")) == SCOPE_STRING_SPECIAL);
    CHECK(scope_from_name(S("tag.attribute")) == SCOPE_ATTRIBUTE);
    CHECK(scope_from_name(S("tag.delimiter")) == SCOPE_PUNCTUATION);
    // Nothing known in it at all.
    CHECK(scope_from_name(S("embedded")) == SCOPE_NONE);
    CHECK(scope_from_name(S("none.keyword")) == SCOPE_NONE);
    CHECK(scope_from_name(S("keywords")) == SCOPE_NONE);
    CHECK(scope_from_name(S("")) == SCOPE_NONE && scope_from_name((Str){0}) == SCOPE_NONE);
    CHECK(scope_from_name(S(".")) == SCOPE_NONE && scope_from_name(S("keyword.")) == SCOPE_KEYWORD);

    // Exactly, with no falling back.
    CHECK(scope_from_exact_name(S("function")) == SCOPE_FUNCTION);
    CHECK(scope_from_exact_name(S("function.builtin")) == SCOPE_FUNCTION_BUILTIN);
    CHECK(scope_from_exact_name(S("namespace")) == SCOPE_MODULE);
    CHECK(scope_from_exact_name(S("function.method")) == SCOPE_NONE);
    CHECK(scope_from_exact_name(S("keyword.")) == SCOPE_NONE);
    CHECK(scope_from_exact_name(S("")) == SCOPE_NONE);

    // Every scope has a name, and the name leads back to it.
    CHECK(scope_name(SCOPE_NONE)[0] == 0);
    for (scope = SCOPE_NONE + 1; scope < SCOPE_COUNT; scope++) {
        const char *name = scope_name((Scope)scope);
        CHECK(name[0] != 0);
        CHECK(scope_from_name(str_from_cstr(name)) == (Scope)scope);
    }
    CHECK(strcmp(scope_name(SCOPE_FUNCTION_SPECIAL), "function.special") == 0);
}
