#include "syntax/scope.h"

typedef struct ScopeName {
    Str name;
    Scope scope;
} ScopeName;

// The first name given for a scope is the one it goes by; the others are
// what the same thing is called in queries written to other conventions.
static const ScopeName NAMES[] = {
    {S_INIT("attribute"), SCOPE_ATTRIBUTE},
    {S_INIT("tag.attribute"), SCOPE_ATTRIBUTE},
    {S_INIT("comment"), SCOPE_COMMENT},
    {S_INIT("constant"), SCOPE_CONSTANT},
    {S_INIT("constant.builtin"), SCOPE_CONSTANT_BUILTIN},
    {S_INIT("boolean"), SCOPE_CONSTANT_BUILTIN},
    {S_INIT("constructor"), SCOPE_CONSTRUCTOR},
    {S_INIT("escape"), SCOPE_ESCAPE},
    {S_INIT("string.escape"), SCOPE_ESCAPE},
    {S_INIT("constant.character.escape"), SCOPE_ESCAPE},
    {S_INIT("function"), SCOPE_FUNCTION},
    {S_INIT("function.builtin"), SCOPE_FUNCTION_BUILTIN},
    {S_INIT("function.special"), SCOPE_FUNCTION_SPECIAL},
    {S_INIT("function.macro"), SCOPE_FUNCTION_SPECIAL},
    {S_INIT("method"), SCOPE_FUNCTION},
    {S_INIT("keyword"), SCOPE_KEYWORD},
    {S_INIT("conditional"), SCOPE_KEYWORD},
    {S_INIT("repeat"), SCOPE_KEYWORD},
    {S_INIT("preproc"), SCOPE_KEYWORD},
    {S_INIT("import"), SCOPE_KEYWORD},
    {S_INIT("include"), SCOPE_KEYWORD},
    {S_INIT("exception"), SCOPE_KEYWORD},
    {S_INIT("label"), SCOPE_LABEL},
    {S_INIT("module"), SCOPE_MODULE},
    {S_INIT("namespace"), SCOPE_MODULE},
    {S_INIT("number"), SCOPE_NUMBER},
    {S_INIT("float"), SCOPE_NUMBER},
    {S_INIT("constant.numeric"), SCOPE_NUMBER},
    {S_INIT("operator"), SCOPE_OPERATOR},
    {S_INIT("property"), SCOPE_PROPERTY},
    {S_INIT("field"), SCOPE_PROPERTY},
    {S_INIT("variable.member"), SCOPE_PROPERTY},
    {S_INIT("variable.other.member"), SCOPE_PROPERTY},
    {S_INIT("punctuation"), SCOPE_PUNCTUATION},
    {S_INIT("delimiter"), SCOPE_PUNCTUATION},
    {S_INIT("tag.delimiter"), SCOPE_PUNCTUATION},
    {S_INIT("string"), SCOPE_STRING},
    {S_INIT("character"), SCOPE_STRING},
    {S_INIT("string.special"), SCOPE_STRING_SPECIAL},
    {S_INIT("string.regexp"), SCOPE_STRING_SPECIAL},
    {S_INIT("character.special"), SCOPE_STRING_SPECIAL},
    {S_INIT("tag"), SCOPE_TAG},
    {S_INIT("type"), SCOPE_TYPE},
    {S_INIT("type.builtin"), SCOPE_TYPE_BUILTIN},
    {S_INIT("variable"), SCOPE_VARIABLE},
    {S_INIT("variable.builtin"), SCOPE_VARIABLE_BUILTIN},
    {S_INIT("variable.parameter"), SCOPE_VARIABLE_PARAMETER},
    {S_INIT("parameter"), SCOPE_VARIABLE_PARAMETER},
};

Scope scope_from_exact_name(Str name) {
    usize i;
    for (i = 0; i < ARRAY_COUNT(NAMES); i++) {
        if (str_eq(NAMES[i].name, name)) return NAMES[i].scope;
    }
    return SCOPE_NONE;
}

Scope scope_from_name(Str name) {
    // The whole name, then the name without its last part, and so on.
    while (name.len > 0) {
        Scope scope = scope_from_exact_name(name);
        if (scope != SCOPE_NONE) return scope;
        while (name.len > 0 && name.ptr[name.len - 1] != '.') name.len--;
        if (name.len > 0) name.len--; // and the dot
    }
    return SCOPE_NONE;
}

const char *scope_name(Scope scope) {
    usize i;
    for (i = 0; i < ARRAY_COUNT(NAMES); i++) {
        if (NAMES[i].scope == scope) return (const char *)NAMES[i].name.ptr;
    }
    return "";
}
