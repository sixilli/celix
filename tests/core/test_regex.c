#include "core/regex.h"

#include "core/str.h"
#include "core/utf8.h"

#include "test.h"

// Compiles `pattern`, searches `text` from `from`, and says whether the
// first match is exactly [want_from, want_to). Pass -1, -1 for "no match".
static bool finds(const char *pattern, u32 flags, const char *text, isize from, isize want_from,
                  isize want_to) {
    Regex re;
    Str t = {(const u8 *)text, (isize)strlen(text)};
    bool found = false, ok;
    isize got_from = 0, got_to = 0;
    if (regex_compile(str_from_cstr(pattern), flags, &re, NULL) != CX_OK) {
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
    // Unless asked for.
    CHECK(finds("x*", REGEX_EMPTY_MATCHES, "aaxx", 0, 0, 0));
    CHECK(finds("x*", REGEX_EMPTY_MATCHES, "aaxx", 2, 2, 4));
    CHECK(finds("^", REGEX_EMPTY_MATCHES, "a\nb", 1, 2, 2));

    // Lines: "^" and "$" at every line, whatever ends it; "." stays on one.
    CHECK(finds("^b", 0, "ab\nb", 0, 3, 4));
    CHECK(finds("a$", 0, "ba\r\nb", 0, 1, 2));
    CHECK(finds("a$", 0, "ba\nb", 0, 1, 2));
    CHECK(finds("a.+", 0, "ab\r\ncd", 0, 0, 2));
    CHECK(finds("b\\nc", 0, "ab\ncd", 0, 1, 4)); // but a line break can be asked for
    CHECK(finds("^\\n", 0, "a\r\n\nb", 0, 3, 4)); // "\r\n" is one line break, not two
    CHECK(finds("^\\n", 0, "a\r\nb", 0, -1, -1));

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
        // A character said to be literal is one that needs no escape: unescaped,
        // it too matches itself.
        if (regex_is_literal((Str){(const u8 *)&text[1], 1})) {
            CHECK(regex_compile((Str){(const u8 *)&text[1], 1}, 0, &re, NULL) == CX_OK);
            CHECK(regex_find(&re, (Str){(const u8 *)text, 2}, 0, &found, &from, &to) == CX_OK);
            CHECK(found && to - from == 1 && from == (c == 'a' ? 0 : 1));
            regex_destroy(&re);
        }
    }
    CHECK(regex_is_literal(S("request 1043 ok")));
    CHECK(!regex_is_literal(S("a.b")) && !regex_is_literal(S("ab{2}")) &&
          !regex_is_literal(S("\\w")) && !regex_is_literal(S("(?i)x")));
    {
        StrBuf pattern;
        arena_reset(a);
        strbuf_init(&pattern, a);
        CHECK(regex_escape(&pattern, S("a.b*(c)")) == CX_OK);
        CHECK(str_eq(strbuf_str(&pattern), S("a\\.b\\*\\(c\\)")));
        CHECK(finds("a\\.b\\*\\(c\\)", 0, "axb a.b*(c)", 0, 4, 11));
    }
}

// The Lua pattern `lua` made into one of ours, which finds [from, to) in
// `text`: nothing if `from` is -1.
static void check_lua(Arena *a, const char *lua, const char *made, const char *text, isize from,
                      isize to) {
    StrBuf pattern;
    arena_reset(a);
    strbuf_init(&pattern, a);
    CHECK(regex_from_lua_pattern(&pattern, str_from_cstr(lua)) == CX_OK);
    if (!str_eq(strbuf_str(&pattern), str_from_cstr(made))) {
        fprintf(stderr, "  \"%s\" became \"%.*s\"\n", lua, (int)strbuf_str(&pattern).len,
                (const char *)strbuf_str(&pattern).ptr);
        g_test_failures++;
        return;
    }
    CHECK(finds(made, 0, text, 0, from, to));
}

static void test_regex_lua_pattern(Arena *a) {
    StrBuf pattern;

    check_lua(a, "^[A-Z][A-Z%d_]*$", "\\A[A-Z][A-Z[:digit:]_]*\\z", "MAX_2", 0, 5);
    check_lua(a, "^[A-Z][A-Z%d_]*$", "\\A[A-Z][A-Z[:digit:]_]*\\z", "Max", -1, -1);
    check_lua(a, "^%u", "\\A[[:upper:]]", "Type", 0, 1);
    // The start and end are the text's, not a line's.
    check_lua(a, "^%u", "\\A[[:upper:]]", "a\nB", -1, -1);
    check_lua(a, "x$", "x\\z", "x\ny", -1, -1);
    // "-" after a character is the shortest repeat; elsewhere it is itself.
    check_lua(a, "a.-b", "a(?s:.)*?b", "a1b2b", 0, 3);
    check_lua(a, "^[-][-](%s?)@", "\\A[-][-]([[:space:]]?)@", "-- @x", 0, 4);
    check_lua(a, "^-", "\\A\\-", "-x", 0, 1);
    // What our patterns give a meaning to and Lua's do not, and the other
    // way about.
    check_lua(a, "a|b{2}\\", "a\\|b\\{2\\}\\\\", "a|b{2}\\", 0, 7);
    check_lua(a, "%.%%$^", "\\.%\\$\\^", "a.%$^", 1, 5);
    check_lua(a, "[%]%a^]+", "[\\][:alpha:]\\^]+", "1]a^2", 1, 4);
    check_lua(a, "[]x]", "[\\]x]", "a]", 1, 2);
    check_lua(a, "%S+", "[[:^space:]]+", "  ab ", 2, 4);
    check_lua(a, "(%w)%1", "([[:alnum:]])\\1", "abba", 1, 3);

    arena_reset(a);
    strbuf_init(&pattern, a);
    CHECK(regex_from_lua_pattern(&pattern, S("%b()")) == CX_ERR_UNSUPPORTED);
    CHECK(regex_from_lua_pattern(&pattern, S("%f[%w]")) == CX_ERR_UNSUPPORTED);
    CHECK(regex_from_lua_pattern(&pattern, S("a%")) == CX_ERR_INVALID_ARG);
    CHECK(regex_from_lua_pattern(&pattern, S("[a-z")) == CX_ERR_INVALID_ARG);
    CHECK(regex_from_lua_pattern(&pattern, S("[%")) == CX_ERR_INVALID_ARG);
}

// What random patterns are made of: whatever looks past a window's edge
// (look-around, "\b", anchors, line breaks of every kind, characters of
// several bytes, repeats that run on) and what decides where a search may
// start again ("\G", the verbs).
static const char *const PATTERN_PIECES[] = {
    "a",       "b",          "ab",       "\\r",    "\\n",      "\\r\\n",  ".",       "\\w",
    "\\W",     "\\s",        "\\b",      "\\B",    "^",        "$",       "\\A",     "\\z",
    "\\Z",     "\\R",        "\\X",      "(?<=a)", "(?<!b)",   "(?<=\\r)", "(?<=ab|b)", "(?=b)",
    "(?!a)",   "(?=\\n)",    "(?s:.)",   "[^a]",   "\xC3\xA9", "\\G",     "(*SKIP)", "(*COMMIT)",
    "\\K",     "(a)\\1",     "(?s:.)*b", "a+",     "[ab]+$",   "^\\s*",   "(?<=^)a", "\\bb\\w*",
    "(?<=ab)", "(?<!a\\r\\n)", "(?<=\\w{3})", "(?<=\\X\\X)",
};
static const char *const REPEATS[] = {"", "", "", "", "*", "+", "?", "{2}", "{1,3}", "*?", "+?"};
static const char *const TEXT_PIECES[] = {
    "a", "b", "ab", "aaaa", " ", "\n", "\r\n", "\r", "\xC3\xA9", "\xE6\x97\xA5", "b\n", "\xFF",
};

#define PICK(rng, list) (list)[test_rand(rng) % (sizeof(list) / sizeof((list)[0]))]

// A random pattern of a few pieces, some repeated, some alternatives.
static Status random_pattern(Arena *a, u64 *rng, Str *out) {
    StrBuf p;
    isize pieces = 1 + (isize)(test_rand(rng) % 4), i;
    strbuf_init(&p, a);
    for (i = 0; i < pieces; i++) {
        const char *repeat = PICK(rng, REPEATS);
        if (i > 0 && test_rand(rng) % 5 == 0) TRY(strbuf_append_byte(&p, '|'));
        if (repeat[0]) {
            TRY(strbuf_appendf(&p, "(?:%s)%s", PICK(rng, PATTERN_PIECES), repeat));
        } else {
            TRY(strbuf_append(&p, str_from_cstr(PICK(rng, PATTERN_PIECES))));
        }
    }
    *out = strbuf_str(&p);
    return CX_OK;
}

// One search both ways, from `from` in [lo, hi): false, and the difference
// said, if they disagree. Either one giving up (CX_ERR_BUSY) is no
// disagreement, since their allowances of work differ; `*out_to` is then -1.
static bool scan_agrees(Regex *re, RegexScan *scan, Str flat, Str pattern, isize lo, isize hi,
                        isize from, isize *out_to) {
    Str part = {flat.ptr + lo, hi - lo};
    bool found_flat = false, found_rope = false;
    isize from_flat = 0, to_flat = 0, from_rope = 0, to_rope = 0, i;
    Status st_flat = regex_find(re, part, from - lo, &found_flat, &from_flat, &to_flat);
    Status st_rope = regex_scan_find(scan, lo, hi, from, &found_rope, &from_rope, &to_rope);
    *out_to = -1;
    if (st_flat == CX_ERR_BUSY || st_rope == CX_ERR_BUSY) return true;
    if (st_flat == st_rope && found_flat == found_rope &&
        (!found_flat || (from_flat + lo == from_rope && to_flat + lo == to_rope))) {
        *out_to = found_flat ? to_rope : -1;
        return true;
    }
    fprintf(stderr,
            "  /%.*s/ on %d bytes [%d, %d) from %d, window %d: copied out %d %d [%d, %d), "
            "rope %d %d [%d, %d)\n",
            (int)pattern.len, (const char *)pattern.ptr, (int)flat.len, (int)lo, (int)hi,
            (int)from, (int)scan->first_window, (int)st_flat, (int)found_flat,
            (int)(from_flat + lo), (int)(to_flat + lo), (int)st_rope, (int)found_rope,
            (int)from_rope, (int)to_rope);
    fprintf(stderr, "  text:");
    for (i = 0; i < flat.len; i++) fprintf(stderr, " %02x", (unsigned)flat.ptr[i]);
    fprintf(stderr, "\n");
    return false;
}

// A RegexScan finds what regex_find finds on the same bytes copied out:
// random patterns over random texts, in windows down to a byte (so that
// nearly every match crosses one), walking every match as search does and
// jumping back as a backward search does.
// A RegexScanStopFn: counts the times it is asked in `*user`, and says stop
// the third time.
static bool stop_at_third(void *user) {
    int *asked = user;
    return ++*asked == 3;
}

static void test_regex_scan_agrees(Arena *a) {
    Arena nodes;
    RopePool pool;
    u64 rng = 42;
    isize round, compared = 0, disagreements = 0;

    CHECK(arena_init(&nodes, MB(4)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    for (round = 0; round < 10000 && disagreements < 5; round++) {
        StrBuf t;
        Str pattern = {0}, flat;
        Regex re;
        RegexScan scan;
        Rope text;
        bool long_text = round % 10 == 0, empty;
        isize pieces = long_text ? 1500 : 1 + (isize)(test_rand(&rng) % 24);
        isize i, lo, hi, at, to = -1, window;

        arena_reset(a);
        strbuf_init(&t, a);
        for (i = 0; i < pieces; i++) {
            CHECK(strbuf_append(&t, str_from_cstr(PICK(&rng, TEXT_PIECES))) == CX_OK);
        }
        flat = strbuf_str(&t);
        // Empty matches are compared over valid text searched between
        // characters only: at an empty match beside a byte that is not UTF-8,
        // or inside a character, PCRE2 can answer differently in the two.
        empty = test_rand(&rng) % 3 == 0 && utf8_is_valid(flat);
        CHECK(random_pattern(a, &rng, &pattern) == CX_OK);
        if (regex_compile(pattern,
                          ((test_rand(&rng) % 4) ? 0U : (u32)REGEX_CASELESS) |
                              (empty ? (u32)REGEX_EMPTY_MATCHES : 0U),
                          &re, NULL) != CX_OK) {
            continue;
        }
        if (rope_from_str(&pool, flat, &text) != CX_OK) {
            g_test_failures++;
            regex_destroy(&re);
            break;
        }
        lo = (test_rand(&rng) % 2) ? 0 : (isize)(test_rand(&rng) % (u64)(flat.len + 1));
        hi = (test_rand(&rng) % 2) ? flat.len
                                   : lo + (isize)(test_rand(&rng) % (u64)(flat.len - lo + 1));
        while (empty && lo > 0 && lo < flat.len && utf8_is_continuation(flat.ptr[lo])) lo--;
        while (empty && hi > lo && hi < flat.len && utf8_is_continuation(flat.ptr[hi])) hi--;
        window = 1 + (isize)(test_rand(&rng) % (long_text ? 512 : 8));
        regex_scan_init(&scan, &re, a, text, window);
        for (at = lo; at <= hi;) {
            compared++;
            if (!scan_agrees(&re, &scan, flat, pattern, lo, hi, at, &to)) {
                disagreements++;
                break;
            }
            if (to < 0) break;
            // After an empty match, on from the next character.
            for (at = to > at ? to : at + 1; at < hi && utf8_is_continuation(flat.ptr[at]);) at++;
        }
        for (i = 0; i < 4 && disagreements < 5; i++) {
            at = lo + (isize)(test_rand(&rng) % (u64)(hi - lo + 1));
            while (empty && at > lo && utf8_is_continuation(flat.ptr[at])) at--;
            compared++;
            if (!scan_agrees(&re, &scan, flat, pattern, lo, hi, at, &to)) disagreements++;
        }
        regex_destroy(&re);
        rope_release(&text);
    }
    CHECK(disagreements == 0);
    CHECK(compared > 10000);

    // Memory is a window, not the text: searching a megabyte for what is not
    // there, and for what is only at its end.
    {
        StrBuf t;
        Regex re;
        RegexScan scan;
        Rope text;
        bool found = true;
        isize from = 0, to = 0, i;
        int asked = 0;
        arena_reset(a);
        strbuf_init(&t, a);
        for (i = 0; i < (isize)KB(256); i++) CHECK(strbuf_append(&t, S("abc\n")) == CX_OK);
        CHECK(strbuf_append(&t, S("xyz")) == CX_OK);
        CHECK(rope_from_str(&pool, strbuf_str(&t), &text) == CX_OK);
        CHECK(regex_compile(S("x+y?z"), 0, &re, NULL) == CX_OK);
        regex_scan_init(&scan, &re, a, text, REGEX_SCAN_WINDOW);
        CHECK(regex_scan_find(&scan, 0, text.len, 0, &found, &from, &to) == CX_OK);
        CHECK(found && from == text.len - 3 && to == text.len);
        CHECK(regex_scan_find(&scan, 0, text.len - 1, 0, &found, &from, &to) == CX_OK && !found);
        CHECK(scan.cap < 3 * REGEX_SCAN_WINDOW);

        // A search told to stop does, at the next window, with nothing found;
        // one that is asked and not told to finds what it would have.
        regex_scan_init(&scan, &re, a, text, REGEX_SCAN_WINDOW);
        regex_scan_stop_when(&scan, stop_at_third, &asked);
        found = true;
        CHECK(regex_scan_find(&scan, 0, text.len, 0, &found, &from, &to) == CX_ERR_CANCELLED);
        CHECK(!found && asked == 3);
        asked = -1000;
        CHECK(regex_scan_find(&scan, 0, text.len, 0, &found, &from, &to) == CX_OK);
        CHECK(found && from == text.len - 3 && asked > -1000 + 3);
        regex_destroy(&re);
        rope_release(&text);
    }

    // The groups of a match, in the rope, through windows a byte wide; and an
    // empty match at a line's end, which needs the byte after the window.
    {
        Regex re;
        RegexScan scan;
        Rope text;
        bool found = false;
        isize from = 0, to = 0;
        CHECK(rope_from_str(&pool, S("zab\ncd"), &text) == CX_OK);
        CHECK(regex_compile(S("(a)(x)?(b)"), 0, &re, NULL) == CX_OK);
        regex_scan_init(&scan, &re, a, text, 1);
        CHECK(regex_scan_find(&scan, 0, text.len, 0, &found, &from, &to) == CX_OK && found);
        CHECK(regex_scan_group(&scan, 0, &from, &to) && from == 1 && to == 3);
        CHECK(regex_scan_group(&scan, 3, &from, &to) && from == 2 && to == 3);
        CHECK(!regex_scan_group(&scan, 2, &from, &to) && from == 0 && to == 0);
        CHECK(!regex_scan_group(&scan, 9, &from, &to));
        regex_destroy(&re);
        CHECK(regex_compile(S("$"), REGEX_EMPTY_MATCHES, &re, NULL) == CX_OK);
        regex_scan_init(&scan, &re, a, text, 1);
        CHECK(regex_scan_find(&scan, 0, text.len, 0, &found, &from, &to) == CX_OK);
        CHECK(found && from == 3 && to == 3);
        CHECK(regex_scan_find(&scan, 0, text.len, 4, &found, &from, &to) == CX_OK);
        CHECK(found && from == 6 && to == 6);
        regex_destroy(&re);
        rope_release(&text);
    }
    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
}

void test_regex(void) {
    Arena a;
    CHECK(arena_init(&a, MB(4)) == CX_OK);
    test_regex_matching();
    test_regex_case();
    test_regex_errors();
    test_regex_escape(&a);
    test_regex_lua_pattern(&a);
    test_regex_scan_agrees(&a);
    arena_destroy(&a);
}
