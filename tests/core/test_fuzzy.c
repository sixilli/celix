#include "core/fuzzy.h"

#include "core/str.h"

#include "test.h"

// The score of `pattern` against `text`; INT32_MIN if it does not match.
static i32 score(const char *pattern, const char *text) {
    i32 value = 12345;
    if (!fuzzy_score(str_from_cstr(pattern), str_from_cstr(text), &value)) return INT32_MIN;
    return value;
}

static bool matches(const char *pattern, const char *text) {
    return score(pattern, text) != INT32_MIN;
}

// True if `pattern` matches `better` with a higher score than `worse`.
static bool prefers(const char *pattern, const char *better, const char *worse) {
    i32 a = score(pattern, better), b = score(pattern, worse);
    bool ok = a != INT32_MIN && b != INT32_MIN && a > b;
    if (!ok) fprintf(stderr, "  '%s': %s = %d, %s = %d\n", pattern, better, (int)a, worse, (int)b);
    return ok;
}

// True if the best match of `pattern` in `text` is at exactly these places,
// given as a string of the same length with 'x' under each matched byte.
static bool matched_at(Arena *a, const char *pattern, const char *text, const char *marks) {
    isize positions[FUZZY_PATTERN_MAX];
    char got[128];
    isize i, n = (isize)strlen(pattern), w = (isize)strlen(text);
    usize before = a->used;
    if (!fuzzy_positions(a, str_from_cstr(pattern), str_from_cstr(text), positions) ||
        a->used != before) {
        return false;
    }
    memset(got, ' ', (usize)w);
    got[w] = 0;
    for (i = 0; i < n; i++) got[positions[i]] = 'x';
    if (strcmp(got, marks) != 0) {
        fprintf(stderr, "  '%s' in '%s':\n   got  '%s'\n   want '%s'\n", pattern, text, got, marks);
        return false;
    }
    return true;
}

void test_fuzzy(void) {
    Arena a;
    char big[FUZZY_TEXT_MAX + 200];
    i32 value;

    CHECK(arena_init(&a, MB(4)) == CX_OK);

    // What matches: the letters, in order.
    CHECK(matches("edc", "src/editor/command.c") && matches("src", "src"));
    CHECK(!matches("cde", "src/ed.c") && !matches("abcd", "abc") && !matches("x", ""));
    CHECK(score("", "anything") == 0 && score("", "") == 0);
    // Case: ignored, until the pattern has a capital.
    CHECK(matches("readme", "README.md") && matches("README", "README.md"));
    CHECK(!matches("Readme", "README.md") && matches("rM", "readMe") && !matches("rM", "readme"));
    // Other scripts match exactly.
    CHECK(matches("\xC3\xA9t", "\xC3\xA9t\xC3\xA9") && !matches("\xC3\x89t", "\xC3\xA9t\xC3\xA9"));

    // What is preferred.
    CHECK(prefers("main", "src/main.c", "src/domain.c"));             // the start of a name
    CHECK(prefers("cmd", "command.c", "src/a/b/command.c"));          // less before it
    CHECK(prefers("rope", "core/rope.c", "core/r_o_p_e.c"));          // letters together
    CHECK(prefers("tr", "test_rope.c", "tester.c"));                  // starts of words
    CHECK(prefers("fb", "fooBar.c", "foobar.c"));                     // a capital starts a word
    CHECK(prefers("ec", "editor/command.c", "editor/second.c"));      // after a slash beats mid-word
    CHECK(prefers("x.c", "x.c", "xa.c"));                             // an exact name
    CHECK(prefers("abc", "abc", "abcd") && prefers("abc", "abcd", "abcde")); // less after it

    // Where the best match lies.
    CHECK(matched_at(&a, "edc", "src/editor/command.c", "    xx     x        "));
    CHECK(matched_at(&a, "etc", "src/editor/command.c", "    x  x   x        "));
    CHECK(matched_at(&a, "main", "domain/main.c", "       xxxx  "));
    CHECK(matched_at(&a, "ab", "xaxb_ab", "     xx"));
    CHECK(matched_at(&a, "fb", "foo_bar", "x   x  "));
    CHECK(matched_at(&a, "a", "a", "x"));
    {
        isize positions[4] = {-1, -1, -1, -1};
        CHECK(fuzzy_positions(&a, str_from_cstr(""), str_from_cstr("abc"), positions) &&
              positions[0] == -1);
        CHECK(!fuzzy_positions(&a, str_from_cstr("zz"), str_from_cstr("abc"), positions));
    }

    // Limits. A text too long to score still matches, last in line.
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = 0;
    big[300] = 'q';
    CHECK(fuzzy_score(str_from_cstr("aqa"), str_from_cstr(big), &value) &&
          value == FUZZY_SCORE_MIN);
    CHECK(!fuzzy_score(str_from_cstr("aqq"), str_from_cstr(big), &value));
    {
        isize positions[3];
        CHECK(fuzzy_positions(&a, str_from_cstr("aqa"), str_from_cstr(big), positions));
        CHECK(positions[0] == 0 && positions[1] == 300 && positions[2] == 301);
    }
    big[FUZZY_TEXT_MAX] = 0; // exactly at the limit: scored properly
    CHECK(fuzzy_score(str_from_cstr("aqa"), str_from_cstr(big), &value) && value > FUZZY_SCORE_MIN);
    // A pattern too long matches nothing.
    big[FUZZY_PATTERN_MAX + 1] = 0;
    CHECK(!fuzzy_score(str_from_cstr(big), str_from_cstr(big), &value));
    big[FUZZY_PATTERN_MAX] = 0;
    CHECK(fuzzy_score(str_from_cstr(big), str_from_cstr(big), &value));

    arena_destroy(&a);
}
