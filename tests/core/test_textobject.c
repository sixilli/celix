#include "core/textobject.h"

#include "core/str.h"

#include "test.h"

typedef struct Ctx {
    Arena nodes;
    RopePool pool;
} Ctx;

// The text an object picks out of `text`, as a string in `out`. The
// object is asked for at the first place `at` is found in the text.
typedef bool (*ObjectFn)(Rope r, isize from, isize to, bool around, isize *out_from, isize *out_to);

static bool word_small(Rope r, isize from, isize to, bool around, isize *a, isize *b) {
    (void)to;
    return textobject_word(r, from, false, around, a, b);
}

static bool word_big(Rope r, isize from, isize to, bool around, isize *a, isize *b) {
    (void)to;
    return textobject_word(r, from, true, around, a, b);
}

static bool paragraph(Rope r, isize from, isize to, bool around, isize *a, isize *b) {
    (void)to;
    return textobject_paragraph(r, from, around, a, b);
}

static u32 g_open, g_close;

static bool pair(Rope r, isize from, isize to, bool around, isize *a, isize *b) {
    return textobject_pair(r, from, to, g_open, g_close, around, a, b);
}

// True if `fn`, asked at the `len` bytes where `at` first is in `text`,
// gives exactly `want`; with want NULL, if it finds nothing.
static bool gives(Ctx *ctx, ObjectFn fn, const char *text, const char *at, isize len, bool around,
                  const char *want) {
    Rope r;
    const char *where = strstr(text, at);
    isize pos = where ? where - text : 0, from = 0, to = 0;
    char got[256];
    bool found, ok;
    if (rope_from_str(&ctx->pool, str_from_cstr(text), &r) != CX_OK) {
        return false;
    }
    found = fn(r, pos, pos + len, around, &from, &to);
    if (found && to - from < (isize)sizeof got) {
        rope_copy(r, from, to, (u8 *)got);
        got[to - from] = 0;
    } else {
        got[0] = 0;
    }
    ok = want ? found && strcmp(got, want) == 0 : !found;
    if (!ok && found) fprintf(stderr, "  at '%s' in '%s': got '%s'\n", at, text, got);
    if (!ok && !found) fprintf(stderr, "  at '%s' in '%s': nothing, wanted '%s'\n", at, text, want ? want : "");
    rope_release(&r);
    return ok;
}

static void test_words(Ctx *ctx) {
    const char *line = "let foo_bar = a.b+c;  // end";
    // Inside: the run of letters, digits and underscores; or of other marks.
    CHECK(gives(ctx, word_small, line, "foo", 1, false, "foo_bar"));
    CHECK(gives(ctx, word_small, line, "o_bar", 1, false, "foo_bar"));
    CHECK(gives(ctx, word_small, line, "r = ", 1, false, "foo_bar"));
    CHECK(gives(ctx, word_small, line, "a.b", 1, false, "a"));
    CHECK(gives(ctx, word_small, line, ".b", 1, false, "."));
    CHECK(gives(ctx, word_small, line, "//", 1, false, "//"));
    // A big word is whatever is between blanks.
    CHECK(gives(ctx, word_big, line, ".b", 1, false, "a.b+c;"));
    CHECK(gives(ctx, word_big, line, "foo", 1, false, "foo_bar"));
    // Around: with the blanks after it, or failing those the blanks before.
    CHECK(gives(ctx, word_small, line, "foo", 1, true, "foo_bar "));
    CHECK(gives(ctx, word_big, line, ".b", 1, true, "a.b+c;  "));
    CHECK(gives(ctx, word_small, line, "end", 1, true, " end"));
    CHECK(gives(ctx, word_small, line, "a.b", 1, true, " a")); // none after: the one before
    CHECK(gives(ctx, word_small, line, "b+c", 1, true, "b"));  // none either side
    // On a blank: the blanks, whichever form is asked for.
    CHECK(gives(ctx, word_small, line, "  //", 1, false, "  "));
    CHECK(gives(ctx, word_small, line, "  //", 1, true, "  "));
    // Words stop at the ends of the line and of the text.
    CHECK(gives(ctx, word_small, "one\ntwo\n", "two", 1, false, "two"));
    CHECK(gives(ctx, word_small, "one\ntwo\n", "one", 1, true, "one"));
    CHECK(gives(ctx, word_small, "one\ntwo", "wo", 1, false, "two"));
    // Not only ASCII.
    CHECK(gives(ctx, word_small, "na\xC3\xAFve caf\xC3\xA9", "ve", 1, false, "na\xC3\xAFve"));
    // Nothing on a line break.
    CHECK(gives(ctx, word_small, "one\ntwo\n", "\n", 1, false, NULL));
    {
        Rope empty = rope_empty(&ctx->pool);
        isize a, b;
        CHECK(!textobject_word(empty, 0, false, false, &a, &b));
        CHECK(!textobject_paragraph(empty, 0, false, &a, &b));
    }
}

static void test_paragraphs(Ctx *ctx) {
    const char *text = "one\ntwo\n\n  \nthree\nfour\n\nfive";
    // Inside: the lines with something on them, whole.
    CHECK(gives(ctx, paragraph, text, "one", 1, false, "one\ntwo\n"));
    CHECK(gives(ctx, paragraph, text, "wo", 1, false, "one\ntwo\n"));
    CHECK(gives(ctx, paragraph, text, "four", 1, false, "three\nfour\n"));
    CHECK(gives(ctx, paragraph, text, "five", 1, false, "five"));
    // Around: and the empty lines after, blanks and all.
    CHECK(gives(ctx, paragraph, text, "one", 1, true, "one\ntwo\n\n  \n"));
    CHECK(gives(ctx, paragraph, text, "three", 1, true, "three\nfour\n\n"));
    CHECK(gives(ctx, paragraph, text, "five", 1, true, "five")); // none after
    // On an empty line: the run of empty lines.
    CHECK(gives(ctx, paragraph, text, "  \n", 1, false, "\n  \n"));
    CHECK(gives(ctx, paragraph, text, "  \n", 1, true, "\n  \n"));
    // A text of one paragraph, with and without a line break at its end.
    CHECK(gives(ctx, paragraph, "only\n", "only", 1, false, "only\n"));
    CHECK(gives(ctx, paragraph, "only", "nly", 1, true, "only"));
}

// A skip function for bracket counts: true inside the stretches `user`, an
// array of from, to, from, to, ..., gives.
static bool in_strings(const void *user, isize pos) {
    const isize *s = user;
    return (pos >= s[0] && pos < s[1]) || (pos >= s[2] && pos < s[3]);
}

static void test_pairs(Ctx *ctx) {
    const char *code = "f(a, g(b[1], c), d) { x = \"s (t) u\"; }";
    u32 open, close;

    CHECK(textobject_delimiters('(', &open, &close) && open == '(' && close == ')');
    CHECK(textobject_delimiters(')', &open, &close) && open == '(' && close == ')');
    CHECK(textobject_delimiters(']', &open, &close) && open == '[' && close == ']');
    CHECK(textobject_delimiters('{', &open, &close) && open == '{' && close == '}');
    CHECK(textobject_delimiters('>', &open, &close) && open == '<' && close == '>');
    CHECK(textobject_delimiters('"', &open, &close) && open == '"' && close == '"');
    CHECK(textobject_delimiters('\'', &open, &close) && textobject_delimiters('`', &open, &close));
    CHECK(!textobject_delimiters('a', &open, &close) && !textobject_delimiters('|', &open, &close));
    CHECK(!textobject_delimiters(0x65E5, &open, &close));

    // Brackets: the innermost pair around the place, by counting.
    g_open = '(';
    g_close = ')';
    CHECK(gives(ctx, pair, code, "b[1]", 1, false, "b[1], c"));
    CHECK(gives(ctx, pair, code, "b[1]", 1, true, "(b[1], c)"));
    CHECK(gives(ctx, pair, code, "a,", 1, false, "a, g(b[1], c), d"));
    CHECK(gives(ctx, pair, code, " d)", 2, false, "a, g(b[1], c), d"));
    // On a bracket itself, the pair it is half of.
    CHECK(gives(ctx, pair, code, "(b", 1, true, "(b[1], c)"));
    CHECK(gives(ctx, pair, code, "), d", 1, true, "(b[1], c)"));
    CHECK(gives(ctx, pair, code, "(a", 1, false, "a, g(b[1], c), d"));
    // A range that reaches outside one pair is in the one around that.
    CHECK(gives(ctx, pair, code, "c), d", 5, false, "a, g(b[1], c), d"));
    CHECK(gives(ctx, pair, code, "g(b[1], c)", 10, true, "(a, g(b[1], c), d)"));
    // A range that is a whole pair, or all that is inside one, is within it.
    CHECK(gives(ctx, pair, code, "(b[1], c)", 9, true, "(b[1], c)"));
    CHECK(gives(ctx, pair, code, "b[1], c", 7, true, "(b[1], c)"));
    // Counting knows nothing of strings: the pair in the string is a pair.
    CHECK(gives(ctx, pair, code, "t)", 1, false, "t"));
    // Outside every pair: nothing.
    CHECK(gives(ctx, pair, code, "f(", 1, false, NULL));
    CHECK(gives(ctx, pair, code, " { x", 1, false, NULL));
    CHECK(gives(ctx, pair, "a ) b ( c", "b", 1, false, NULL));
    CHECK(gives(ctx, pair, "(never closed", "never", 1, false, NULL));
    // Empty brackets have an empty inside.
    CHECK(gives(ctx, pair, "f()", "(", 1, false, ""));
    CHECK(gives(ctx, pair, "f()", ")", 1, true, "()"));

    g_open = '[';
    g_close = ']';
    CHECK(gives(ctx, pair, code, "1", 1, false, "1"));
    CHECK(gives(ctx, pair, code, "c)", 1, false, NULL));
    g_open = '{';
    g_close = '}';
    CHECK(gives(ctx, pair, code, "x =", 1, true, "{ x = \"s (t) u\"; }"));

    // Quotes: the first with the second on the line, the third with the fourth.
    g_open = g_close = '"';
    CHECK(gives(ctx, pair, code, "t)", 1, false, "s (t) u"));
    CHECK(gives(ctx, pair, code, "t)", 1, true, "\"s (t) u\""));
    CHECK(gives(ctx, pair, code, "\"s", 1, false, "s (t) u")); // on the quote
    CHECK(gives(ctx, pair, code, "x =", 1, false, NULL));
    CHECK(gives(ctx, pair, "say \"a\" and \"b\" now", "and", 1, false, NULL)); // between two pairs
    CHECK(gives(ctx, pair, "say \"a\" and \"b\" now", "b", 1, false, "b"));
    CHECK(gives(ctx, pair, "one \"two\nthree\" four", "two", 1, false, NULL)); // not across lines
    g_open = g_close = '\'';
    CHECK(gives(ctx, pair, "c = 'x';", "x", 1, true, "'x'"));

    // Whichever bracket is innermost.
    {
        Rope r;
        isize a = 0, b = 0;
        const char *at = strstr(code, "1]");
        CHECK(rope_from_str(&ctx->pool, str_from_cstr(code), &r) == CX_OK);
        CHECK(textobject_pair_within(r, 0, r.len, at - code, at - code + 1, 0, 0, NULL, NULL, &a,
                                     &b));
        CHECK(b - a == 2 && rope_byte_at(r, a) == '[');
        at = strstr(code, "c)");
        CHECK(textobject_pair_within(r, 0, r.len, at - code, at - code + 1, 0, 0, NULL, NULL, &a,
                                     &b));
        CHECK(rope_byte_at(r, a) == '(' && rope_byte_at(r, b) == ')' && b - a == 8);
        at = strstr(code, "x =");
        CHECK(textobject_pair_within(r, 0, r.len, at - code, at - code + 1, 0, 0, NULL, NULL, &a,
                                     &b));
        CHECK(rope_byte_at(r, a) == '{' && b == r.len - 1);
        CHECK(!textobject_pair_within(r, 0, r.len, 0, 1, 0, 0, NULL, NULL, &a, &b));
        // Only the bytes allowed are looked at.
        at = strstr(code, "1]");
        CHECK(!textobject_pair_within(r, at - code, r.len, at - code, at - code + 1, 0, 0, NULL,
                                      NULL, &a, &b));
        // Arguments that make no sense find nothing.
        CHECK(!textobject_pair(r, 5, 3, '(', ')', true, &a, &b));
        CHECK(!textobject_pair(r, 0, r.len + 1, '(', ')', true, &a, &b));
        CHECK(!textobject_pair(r, 3, 4, 0x65E5, 0x65E5, true, &a, &b));

        // The partner of a bracket, either way, within the bytes allowed.
        at = strstr(code, "g(");
        CHECK(textobject_matching_bracket(r, at - code + 1, 0, r.len, &a));
        CHECK(a == strstr(code, "), d") - code);
        CHECK(textobject_matching_bracket(r, a, 0, r.len, &b) && b == at - code + 1);
        CHECK(!textobject_matching_bracket(r, a, a - 2, r.len, &b) && b == a);
        CHECK(!textobject_matching_bracket(r, 0, 0, r.len, &b)); // not a bracket
        CHECK(!textobject_matching_bracket(r, strchr(code, '"') - code, 0, r.len, &b));
        rope_release(&r);

        // The bracket a place is inside, with no partner needed: closed
        // groups before it are passed over, and a bound stops the search.
        CHECK(rope_from_str(&ctx->pool, S("f(a, g(b), c"), &r) == CX_OK);
        CHECK(textobject_open_before(r, r.len, 0, '(', ')', &a) && a == 1);
        CHECK(textobject_open_before(r, 8, 0, '(', ')', &a) && a == 6);
        CHECK(textobject_open_before(r, 10, 0, '(', ')', &a) && a == 1);
        CHECK(!textobject_open_before(r, r.len, 2, '(', ')', &a) && a == r.len);
        CHECK(!textobject_open_before(r, 1, 0, '(', ')', &a) && a == 1);
        rope_release(&r);
    }

    // The innermost bracket pair, with what `skip` calls literal left out of
    // the count when the cursor is in code, and the reverse when it is not.
    {
        Rope r;
        isize a = 0, b = 0;
        isize strings[] = {5, 8, 10, 15};
        CHECK(rope_from_str(&ctx->pool, S("f(a, \")\", \"(b)\")"), &r) == CX_OK);
        CHECK(textobject_pair_within(r, 0, r.len, 2, 3, 0, 0, NULL, NULL, &a, &b) && a == 1 &&
              b == 6);
        CHECK(textobject_pair_within(r, 0, r.len, 2, 3, 0, 0, in_strings, strings, &a, &b) &&
              a == 1 && b == 15);
        CHECK(textobject_pair_within(r, 0, r.len, 12, 13, 0, 0, in_strings, strings, &a, &b) &&
              a == 11 && b == 13);
        rope_release(&r);
    }
}

void test_textobject(void) {
    static Ctx ctx;
    CHECK(arena_init(&ctx.nodes, MB(16)) == CX_OK);
    rope_pool_init(&ctx.pool, &ctx.nodes);
    test_words(&ctx);
    test_paragraphs(&ctx);
    test_pairs(&ctx);
    CHECK(rope_pool_live_nodes(&ctx.pool) == 0);
    rope_pool_destroy(&ctx.pool);
    arena_destroy(&ctx.nodes);
}
