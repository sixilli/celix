#include "core/gitconfig.h"

#include "core/str.h"

#include "test.h"

// True if `text` gives core.excludesFile as `want`, or none if `want` is NULL.
static bool excludes(Arena *a, const char *text, const char *want) {
    Str value;
    bool found;
    if (gitconfig_excludes_file(a, str_from_cstr(text), &value, &found) != CX_OK) return false;
    if (!want) return !found && value.len == 0;
    return found && str_eq(value, str_from_cstr(want));
}

void test_gitconfig(void) {
    Arena a;
    CHECK(arena_init(&a, MB(1)) == CX_OK);

    CHECK(excludes(&a, "", NULL));
    CHECK(excludes(&a, "[core]\n\tbare = false\n", NULL));
    CHECK(excludes(&a, "[core]\n\texcludesFile = ~/.gitignore_global\n", "~/.gitignore_global"));
    // Names are not case-sensitive; the last entry wins; other sections are no matter.
    CHECK(excludes(&a, "[CORE]\nEXCLUDESFILE=/a\n[user]\nexcludesfile = /no\n[core]\nexcludesFile = /b\n",
                   "/b"));
    CHECK(excludes(&a, "[core \"sub\"]\nexcludesFile = /no\n[core.sub]\nexcludesFile = /no\n", NULL));
    // Quotes, escapes, comments and trailing blanks.
    CHECK(excludes(&a, "[core]\nexcludesFile = \"/with space\"  \n", "/with space"));
    CHECK(excludes(&a, "[core]\nexcludesFile = /x # comment\n", "/x"));
    CHECK(excludes(&a, "[core]\nexcludesFile = \"/x # kept\" ; gone\n", "/x # kept"));
    CHECK(excludes(&a, "[core]\nexcludesFile = \"a \"  \n", "a "));
    CHECK(excludes(&a, "[core]\nexcludesFile = C:\\\\git\\\\ignore\n", "C:\\git\\ignore"));
    CHECK(excludes(&a, "[core]\r\nexcludesFile = /crlf\r\n", "/crlf"));
    CHECK(excludes(&a, "[core]\nexcludesFile = /one\\\ntwo\n", "/onetwo"));
    CHECK(excludes(&a, "# note\n; note\n[core] excludesFile = /same-line\n", "/same-line"));
    // An entry with no "=" is a true value, not a path.
    CHECK(excludes(&a, "[core]\nexcludesFile\n", NULL));
    arena_destroy(&a);
}
