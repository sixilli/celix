#include "core/glob.h"

#include "test.h"

static bool m(const char *pattern, const char *text) {
    return glob_match((Str){(const u8 *)pattern, (isize)strlen(pattern)},
                      (Str){(const u8 *)text, (isize)strlen(text)});
}

void test_glob(void) {
    // Plain text matches itself, all of it.
    CHECK(m("abc", "abc") && !m("abc", "abcd") && !m("abc", "ab") && !m("abc", "Abc"));
    CHECK(m("", "") && !m("", "a") && !m("a", ""));

    // "?" and "*" stay inside one path component.
    CHECK(m("a?c", "abc") && !m("a?c", "ac") && !m("a?c", "a/c"));
    CHECK(m("*.c", "main.c") && m("*.c", ".c") && !m("*.c", "main.h") && !m("*.c", "src/main.c"));
    CHECK(m("*", "anything") && m("*", "") && !m("*", "a/b"));
    CHECK(m("a*b*c", "aXXbYYc") && m("a*b*c", "abc") && !m("a*b*c", "aXXbYY"));
    CHECK(m("src/*.c", "src/main.c") && !m("src/*.c", "src/core/rope.c"));
    CHECK(m("*a", "aaa") && m("a*a", "aa") && !m("a*a", "a"));
    // "?" is one character, not one byte.
    CHECK(m("?", "\xC3\xA9") && m("a?b", "a\xE6\x97\xA5" "b") && !m("??", "\xC3\xA9"));

    // "**" crosses directories.
    CHECK(m("**/x.c", "x.c") && m("**/x.c", "a/x.c") && m("**/x.c", "a/b/c/x.c"));
    CHECK(!m("**/x.c", "a/yx.c"));
    CHECK(m("a/**", "a/b") && m("a/**", "a/b/c/d") && !m("a/**", "a") && !m("a/**", "b/a/c"));
    CHECK(m("a/**/b", "a/b") && m("a/**/b", "a/x/b") && m("a/**/b", "a/x/y/b"));
    CHECK(!m("a/**/b", "a/xb") && !m("a/**/b", "ab"));
    CHECK(m("**", "") && m("**", "a/b/c") && m("**/*.o", "build/x/y.o"));

    // Classes.
    CHECK(m("[abc]", "b") && !m("[abc]", "d") && !m("[abc]", "ab"));
    CHECK(m("[a-c]x", "bx") && !m("[a-c]x", "dx") && m("[a-cx-z]", "y"));
    CHECK(m("[!a-c]", "d") && !m("[!a-c]", "b") && m("[^a]", "b") && !m("[^a]", "a"));
    CHECK(m("[]]", "]") && m("[!]]", "a") && !m("[!]]", "]"));
    CHECK(m("[a-]", "-") && m("[a-]", "a") && m("*.[ch]", "x.h") && !m("*.[ch]", "x.o"));
    CHECK(!m("[a/]", "/") && !m("[!a]", "/")); // never a separator
    CHECK(m("[\xC3\xA0-\xC3\xA9]", "\xC3\xA5")); // ranges of characters, not bytes
    // An unclosed bracket is just a bracket.
    CHECK(m("a[b", "a[b") && !m("a[b", "ab"));

    // Escapes.
    CHECK(m("\\*", "*") && !m("\\*", "a") && m("a\\?", "a?") && !m("a\\?", "ab"));
    CHECK(m("\\[a]", "[a]") && m("[\\]]", "]") && m("\\\\", "\\"));

    // A pattern that would take for ever to work through gives up instead.
    CHECK(!m("*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b",
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
}
