#include "core/regex.h"

#include "test.h"

// Compiles `pattern`, searches `text` from `from`, and says whether the
// first match is exactly [want_from, want_to). Pass -1, -1 for "no match".
static bool finds(const char *pattern, u32 flags, const char *text, isize from, isize want_from,
                  isize want_to) {
    Regex re;
    Str t = {(const u8 *)text, (isize)strlen(text)};
    bool found = false, ok;
    isize got_from = 0, got_to = 0;
    if (regex_compile((Str){(const u8 *)pattern, (isize)strlen(pattern)}, flags, &re, NULL) != CX_OK) {
        fprintf(stderr, "  pattern '%s' does not compile\n", pattern);
        return false;
    }
    ok = regex_find(&re, t, from, &found, &got_from, &got_to) == CX_OK;
    regex_destroy(&re);
    if (ok && want_from < 0) ok = !found;
    else if (ok) ok = found && got_from == want_from && got_to == want_to;
    if (!ok) {
        fprintf(stderr, "  '%s' on '%s': found=%d [%d, %d)\n", pattern, text, (int)found,
                (int)got_from, (int)got_to);
    }
    return ok;
}

static void test_regex_matching(void) {
    CHECK(finds("b+", 0, "aabbbcc bb", 0, 2, 5));
    CHECK(finds("b+", 0, "aabbbcc bb", 3, 3, 5)); // from the middle of a run
    CHECK(finds("b+", 0, "aabbbcc bb", 5, 8, 10));
    CHECK(finds("b+", 0, "aabbbcc bb", 10, -1, -1)); // from the very end
    CHECK(finds("z", 0, "aabbbcc", 0, -1, -1));
    CHECK(finds("a", 0, "", 0, -1, -1));

    // A match is never empty.
    CHECK(finds("x*", 0, "aaxx", 0, 2, 4));
    CHECK(finds("x*", 0, "aaaa", 0, -1, -1));
    CHECK(finds("", 0, "aaaa", 0, -1, -1));
    CHECK(finds("^", 0, "a\nb", 0, -1, -1));

    // Lines: "^" and "$" at every line, whatever ends it; "." stays on one.
    CHECK(finds("^b", 0, "ab\nb", 0, 3, 4));
    CHECK(finds("a$", 0, "ba\r\nb", 0, 1, 2));
    CHECK(finds("a$", 0, "ba\nb", 0, 1, 2));
    CHECK(finds("a.+", 0, "ab\r\ncd", 0, 0, 2));
    CHECK(finds("b\\nc", 0, "ab\ncd", 0, 1, 4)); // but a line break can be asked for

    // What comes before `from` is still there for the pattern to look at.
    CHECK(finds("\\bcat", 0, "concat cat", 3, 7, 10));
    CHECK(finds("(?<=x)a", 0, "xa", 1, 1, 2));

    // Unicode: classes and case go by code point, positions by byte.
    CHECK(finds("\\w+", 0, "  \xC3\xA9t\xC3\xA9 ", 0, 2, 7)); // "été"
    CHECK(finds("\xC3\x89", REGEX_CASELESS, "\xC3\xA9", 0, 0, 2));
    CHECK(finds(".", 0, "\xE6\x97\xA5", 0, 0, 3));
    // Bytes that are not UTF-8 are skipped, not an error.
    CHECK(finds("b", 0, "a\xFF\xFE" "b", 0, 3, 4));
    CHECK(finds(".", 0, "\xFF" "a", 0, 1, 2));
}

static void test_regex_case(void) {
    CHECK(finds("abc", 0, "ABC abc", 0, 4, 7));
    CHECK(finds("abc", REGEX_CASELESS, "ABC abc", 0, 0, 3));
    // Smart case: a capital in the pattern makes it exact.
    CHECK(finds("abc", REGEX_SMART_CASE, "ABC abc", 0, 0, 3));
    CHECK(finds("Abc", REGEX_SMART_CASE, "ABC abc Abc", 0, 8, 11));
    CHECK(finds("\xC3\x89t", REGEX_SMART_CASE, "\xC3\xA9t \xC3\x89t", 0, 4, 7));
    // The capital in an escape is not a letter to match.
    CHECK(finds("\\Wabc", REGEX_SMART_CASE, " ABC", 0, 0, 4));
    CHECK(finds("\\\\Abc", REGEX_SMART_CASE, "\\abc \\Abc", 0, 5, 9)); // an escaped backslash, then a capital
}

static void test_regex_errors(void) {
    Regex re;
    Err err = {0};
    bool found = true;
    isize from = 0, to = 0, i;
    char text[64];

    CHECK(regex_compile(S("a(b"), 0, &re, &err) == CX_ERR_INVALID_ARG);
    CHECK(err.code == CX_ERR_INVALID_ARG && strstr(err.msg, "parenthes") != NULL);
    CHECK(strstr(err.msg, "at character 4") != NULL);
    CHECK(re.code == NULL);
    regex_destroy(&re); // harmless on one that never compiled
    CHECK(regex_compile(S("[z-a]"), 0, &re, NULL) == CX_ERR_INVALID_ARG); // err may be NULL
    CHECK(regex_compile(S("\xFF"), 0, &re, NULL) == CX_ERR_INVALID_ARG);  // a pattern must be UTF-8

    // A pattern that would take longer than the universe has: abandoned,
    // promptly, and said to be.
    for (i = 0; i < 48; i++) text[i] = 'a';
    text[48] = 'b';
    text[49] = 0;
    CHECK(regex_compile(S("(a+)+$"), 0, &re, NULL) == CX_OK);
    CHECK(regex_find(&re, (Str){(const u8 *)text, 49}, 0, &found, &from, &to) == CX_ERR_BUSY);
    CHECK(!found);
    // The same regex is still usable afterwards.
    CHECK(regex_find(&re, S("xaa"), 0, &found, &from, &to) == CX_OK && found && from == 1 && to == 3);
    regex_destroy(&re);
}

static void test_regex_escape(Arena *a) {
    // Every printable ASCII character, escaped, matches itself and only
    // itself.
    int code;
    for (code = ' '; code <= '~'; code++) {
        char c = (char)code;
        StrBuf pattern;
        Regex re;
        char text[3] = {'a', c, 0};
        bool found = false;
        isize from = 0, to = 0;
        arena_reset(a);
        strbuf_init(&pattern, a);
        CHECK(regex_escape(&pattern, (Str){(const u8 *)&text[1], 1}) == CX_OK);
        if (regex_compile(strbuf_str(&pattern), 0, &re, NULL) != CX_OK) {
            fprintf(stderr, "  '%c' escaped does not compile\n", c);
            g_test_failures++;
            continue;
        }
        CHECK(regex_find(&re, (Str){(const u8 *)text, 2}, 0, &found, &from, &to) == CX_OK);
        // 'a' itself matches at 0; everything else at 1.
        CHECK(found && to - from == 1 && from == (c == 'a' ? 0 : 1));
        regex_destroy(&re);
    }
    {
        StrBuf pattern;
        arena_reset(a);
        strbuf_init(&pattern, a);
        CHECK(regex_escape(&pattern, S("a.b*(c)")) == CX_OK);
        CHECK(str_eq(strbuf_str(&pattern), S("a\\.b\\*\\(c\\)")));
        CHECK(finds("a\\.b\\*\\(c\\)", 0, "axb a.b*(c)", 0, 4, 11));
    }
}

void test_regex(void) {
    Arena a;
    CHECK(arena_init(&a, MB(1)) == CX_OK);
    test_regex_matching();
    test_regex_case();
    test_regex_errors();
    test_regex_escape(&a);
    arena_destroy(&a);
}
