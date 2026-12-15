#include "core/text.h"

#include "core/grapheme.h"
#include "core/num.h"
#include "core/str.h"

#include "test.h"

#define E_ACUTE "e\xCC\x81"                                  // e + combining acute, 3 bytes
#define CJK "\xE6\x97\xA5"                                   // wide, 3 bytes
#define FLAG "\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7"              // 8 bytes, one cluster
#define MAN "\xF0\x9F\x91\xA8"
#define ZWJ "\xE2\x80\x8D"
#define FAMILY MAN ZWJ MAN ZWJ MAN                           // 18 bytes, one cluster

static const TextColumns TAB4 = {4, false};

// Walking a rope by grapheme, forwards and backwards, must visit exactly
// the boundaries that segmenting the same text as one flat string gives.
static bool graphemes_match_flat(Arena *scratch, Rope r) {
    ArenaMark mark = arena_mark(scratch);
    Str flat;
    isize at = 0;
    bool ok = rope_to_str(scratch, r, &flat) == CX_OK;
    while (ok && at < flat.len) {
        isize next = grapheme_next(flat, at);
        if (text_next_grapheme(r, at) != next) ok = false;
        if (text_prev_grapheme(r, next) != at) ok = false;
        if (ok && text_cluster_columns(r, at, next, 0, (TextColumns){8, false}) !=
                      num_max(grapheme_width((Str){flat.ptr + at, next - at}, false), 1)) {
            ok = false;
        }
        at = next;
    }
    if (ok && (text_next_grapheme(r, r.len) != r.len || text_prev_grapheme(r, 0) != 0)) ok = false;
    arena_rewind(mark);
    return ok;
}

// A rope whose text is `unit` repeated until it is at least `min_len` long.
// Units of awkward lengths put chunk boundaries inside every kind of cluster.
static Status repeated(Arena *scratch, RopePool *pool, Str unit, isize min_len, Rope *out) {
    RopeBuilder b;
    Status st = CX_OK;
    isize len = 0;
    (void)scratch;
    rope_builder_init(&b, pool);
    while (len < min_len && st == CX_OK) {
        st = rope_builder_append(&b, unit);
        len += unit.len;
    }
    if (st != CX_OK) {
        Status cleanup = rope_builder_finish(&b, out);
        (void)cleanup;
        rope_release(out);
        return st;
    }
    return rope_builder_finish(&b, out);
}

static void test_text_graphemes(Arena *scratch, RopePool *pool) {
    // Each unit has a length that does not divide the leaf size, so over
    // 20,000 bytes the chunk boundaries fall at every offset within it.
    static const char *const UNITS[] = {
        "a" E_ACUTE "b",          // combining marks
        "x" FLAG,                 // flags: pairing depends on what precedes
        FLAG,                     // nothing but flags, so no certain boundary nearby
        FAMILY "!",               // long joined emoji
        CJK "a\r\n",              // wide characters and CR LF
        "plain ascii text\n",
        "a\xFF" CJK "\xE2\x82",   // ill-formed bytes
    };
    usize i;
    for (i = 0; i < ARRAY_COUNT(UNITS); i++) {
        Str unit = {(const u8 *)UNITS[i], (isize)strlen(UNITS[i])};
        Rope r;
        CHECK(repeated(scratch, pool, unit, 20000, &r) == CX_OK);
        CHECK(graphemes_match_flat(scratch, r));
        rope_release(&r);
    }
}

static void test_text_lines_and_columns(Arena *scratch, RopePool *pool) {
    Rope r;
    (void)scratch;

    //                           0         1          2
    //                           012345 6789012 3 4 5678
    CHECK(rope_from_str(pool, S("first\nsecond\r\n\nlast"), &r) == CX_OK);
    CHECK(text_line_start(r, 0) == 0 && text_line_start(r, 5) == 0);
    CHECK(text_line_start(r, 6) == 6 && text_line_start(r, 12) == 6);
    CHECK(text_line_start(r, 14) == 14);
    CHECK(text_line_start(r, 15) == 15 && text_line_start(r, 19) == 15);
    CHECK(text_line_end(r, 0) == 5 && text_line_end(r, 5) == 5);
    CHECK(text_line_end(r, 6) == 12); // before the "\r\n"
    CHECK(text_line_end(r, 14) == 14); // an empty line
    CHECK(text_line_end(r, 15) == 19 && text_line_end(r, 19) == 19);
    CHECK(text_next_line_start(r, 0) == 6);
    CHECK(text_next_line_start(r, 6) == 14);
    CHECK(text_next_line_start(r, 16) == 19); // last line: the end of the text
    CHECK(text_last_line_start(r) == 15);
    rope_release(&r);
    // The empty line a final line break leaves is not the last one, unless
    // it is the only one.
    CHECK(rope_from_str(pool, S("a\nbc\n"), &r) == CX_OK);
    CHECK(text_last_line_start(r) == 2);
    rope_release(&r);
    CHECK(rope_from_str(pool, S("\n"), &r) == CX_OK);
    CHECK(text_last_line_start(r) == 0);
    rope_release(&r);
    CHECK(rope_from_str(pool, S(""), &r) == CX_OK);
    CHECK(text_last_line_start(r) == 0);
    rope_release(&r);

    // Indentation, from anywhere on the line.
    //                           0         1         2
    //                           0123456789012345 6789012345
    CHECK(rope_from_str(pool, S("  \tindented line\n\nplain\n   "), &r) == CX_OK);
    CHECK(text_indent_end(r, 12) == 3 && text_indent_end(r, 0) == 3);
    CHECK(text_indent_end(r, 17) == 17); // empty line
    CHECK(text_indent_end(r, 20) == 18); // none
    CHECK(text_indent_end(r, 24) == 27); // only blanks: the end of the line
    CHECK(text_line_is_blank(r, 17) && text_line_is_blank(r, 25) && !text_line_is_blank(r, 1));
    rope_release(&r);

    // The blanks a line ends with, before its line break.
    //                           0123 4 5 67 8 9
    CHECK(rope_from_str(pool, S("ab \t\r\nx\n\n   "), &r) == CX_OK);
    CHECK(text_trailing_start(r, 0) == 2 && text_trailing_start(r, 6) == 7);
    CHECK(text_trailing_start(r, 8) == 8);   // empty line
    CHECK(text_trailing_start(r, 10) == 9);  // only blanks: the start of the line
    rope_release(&r);

    // Columns: a tab stops at multiples of the tab width, wide characters
    // take two, combining marks none.
    CHECK(rope_from_str(pool, S("a\tb" CJK "c" E_ACUTE "d\n\tx"), &r) == CX_OK);
    CHECK(text_column_at(r, 0, TAB4) == 0);
    CHECK(text_column_at(r, 1, TAB4) == 1);
    CHECK(text_column_at(r, 2, TAB4) == 4);   // after the tab
    CHECK(text_column_at(r, 3, TAB4) == 5);   // after 'b'
    CHECK(text_column_at(r, 6, TAB4) == 7);   // after the wide character
    CHECK(text_column_at(r, 7, TAB4) == 8);   // after 'c'
    CHECK(text_column_at(r, 10, TAB4) == 9);  // after e + combining mark
    CHECK(text_column_at(r, 2, (TextColumns){8, false}) == 8);
    CHECK(text_column_at(r, 13, TAB4) == 4);  // second line, after its tab
    CHECK(text_column_at(r, 14, TAB4) == 5);

    CHECK(text_at_column(r, 0, 0, TAB4) == 0);
    CHECK(text_at_column(r, 0, 1, TAB4) == 1);
    CHECK(text_at_column(r, 0, 2, TAB4) == 1);   // inside the tab: stay before it
    CHECK(text_at_column(r, 0, 4, TAB4) == 2);
    CHECK(text_at_column(r, 0, 5, TAB4) == 3);
    CHECK(text_at_column(r, 0, 6, TAB4) == 3);   // inside the wide character
    CHECK(text_at_column(r, 0, 7, TAB4) == 6);
    CHECK(text_at_column(r, 0, 100, TAB4) == 11); // past the end: end of line
    CHECK(text_at_column(r, 12, 4, TAB4) == 13);
    CHECK(text_at_column(r, 12, 99, TAB4) == 14);
    rope_release(&r);

    // A character with no width of its own takes a column, for its stand-in.
    CHECK(rope_from_str(pool, S("a\x01" "b"), &r) == CX_OK);
    CHECK(text_column_at(r, 2, TAB4) == 2 && text_at_column(r, 0, 1, TAB4) == 1);
    rope_release(&r);

    // An ambiguous character ("°") takes two columns where they are wide.
    CHECK(rope_from_str(pool, S("a\xC2\xB0" "b"), &r) == CX_OK);
    CHECK(text_column_at(r, 3, TAB4) == 2);
    CHECK(text_column_at(r, 3, (TextColumns){4, true}) == 3);
    rope_release(&r);

    // An empty text.
    r = rope_empty(pool);
    CHECK(text_line_start(r, 0) == 0 && text_line_end(r, 0) == 0);
    CHECK(text_column_at(r, 0, TAB4) == 0 && text_at_column(r, 0, 5, TAB4) == 0);
}

static bool detects(RopePool *pool, const char *text, bool want_found, i32 want) {
    Rope r;
    i32 indent = -1;
    bool found = false, ok = rope_from_str(pool, str_from_cstr(text), &r) == CX_OK;
    if (ok) found = text_detect_indent(r, &indent);
    rope_release(&r);
    ok = ok && found == want_found && indent == want;
    if (!ok) {
        fprintf(stderr, "  detected %d (%s) in \"%s\"\n", (int)indent, found ? "found" : "none",
                text);
    }
    return ok;
}

static void test_text_detect_indent(Arena *scratch, RopePool *pool) {
    Rope many, r;
    i32 indent;
    // Going in by four, coming out by eight, and a line out of step.
    CHECK(detects(pool, "a {\n    b {\n        c\n}\n   d\n    e\n", true, 4));
    // Tabs; the lines of a block comment do not count as spaces.
    CHECK(detects(pool, "/*\n * doc\n */\nf {\n\tx\n\ty\n}\n", true, 0));
    // A tie goes to the smaller step.
    CHECK(detects(pool, "a\n  b\nc\n    d\n", true, 2));
    // No evidence: no indentation, or spaces then a tab.
    CHECK(detects(pool, "a\n\nb\n", false, 0));
    CHECK(detects(pool, " \tx\n", false, 0));
    CHECK(detects(pool, "", false, 0));
    // Only the first lines are looked at.
    CHECK(repeated(scratch, pool, S("x\n"), (isize)2 * TEXT_INDENT_SAMPLE_LINES, &many) == CX_OK);
    CHECK(rope_insert(many, many.len, S("    y\n"), &r) == CX_OK);
    CHECK(!text_detect_indent(r, &indent) && indent == 0);
    rope_release(&r);
    rope_release(&many);
}

// Binary: a NUL among the first bytes, not one further on.
static void test_text_is_binary(Arena *scratch, RopePool *pool) {
    Rope r, many;
    CHECK(repeated(scratch, pool, S("text\n"), TEXT_BINARY_SAMPLE - 1, &many) == CX_OK);
    CHECK(!text_is_binary(many));
    CHECK(rope_insert(many, TEXT_BINARY_SAMPLE - 1, (Str){(const u8 *)"\0", 1}, &r) == CX_OK);
    CHECK(text_is_binary(r));
    rope_release(&r);
    CHECK(rope_insert(many, TEXT_BINARY_SAMPLE, (Str){(const u8 *)"\0", 1}, &r) == CX_OK);
    CHECK(!text_is_binary(r));
    rope_release(&r);
    rope_release(&many);
}

// UTF-8: characters of three bytes over many leaves are valid; one bad byte
// far into the text is not.
static void test_text_is_utf8(Arena *scratch, RopePool *pool) {
    Rope r, many;
    CHECK(repeated(scratch, pool, S("\xE2\x82\xAC"), 300000, &many) == CX_OK);
    CHECK(text_is_utf8(many));
    CHECK(rope_insert(many, (isize)3 * 90000, S("\xFF"), &r) == CX_OK);
    CHECK(!text_is_utf8(r));
    rope_release(&r);
    rope_release(&many);
}

// The first line break decides; with none, the caller's choice. Converting
// gives every kind of line break the one asked for, and copies nothing when
// there is nothing to change.
static void test_text_line_endings(Arena *scratch, RopePool *pool) {
    static const struct {
        const char *text;
        TextLineEnding want;
    } DETECT[] = {
        {"a\r\nb\nc\n", TEXT_LINE_ENDING_CRLF},
        {"a\nb\r\n", TEXT_LINE_ENDING_LF},
        {"\r\n", TEXT_LINE_ENDING_CRLF},
        {"a\rb", TEXT_LINE_ENDING_CRLF}, // no line break, so the fallback
    };
    Str s = S("a\r\nb\nc\rd\r"), out;
    isize i;
    for (i = 0; i < (isize)ARRAY_COUNT(DETECT); i++) {
        Rope r;
        CHECK(rope_from_str(pool, str_from_cstr(DETECT[i].text), &r) == CX_OK);
        CHECK(text_detect_line_ending(r, TEXT_LINE_ENDING_CRLF) == DETECT[i].want);
        rope_release(&r);
    }
    CHECK(text_convert_line_breaks(scratch, s, TEXT_LINE_ENDING_LF, &out) == CX_OK &&
          str_eq(out, S("a\nb\nc\nd\n")));
    CHECK(text_convert_line_breaks(scratch, s, TEXT_LINE_ENDING_CRLF, &out) == CX_OK &&
          str_eq(out, S("a\r\nb\r\nc\r\nd\r\n")));
    s = S("a\r\nb\r\n");
    CHECK(text_convert_line_breaks(scratch, s, TEXT_LINE_ENDING_CRLF, &out) == CX_OK &&
          out.ptr == s.ptr && out.len == s.len);
}

static void test_text_codepoints(RopePool *pool) {
    Rope r;
    Utf8Decoded d;

    CHECK(rope_from_str(pool, S("a" CJK "\xFF" "z"), &r) == CX_OK);
    d = text_codepoint_at(r, 1);
    CHECK(d.valid && d.codepoint == 0x65E5 && d.len == 3);
    d = text_codepoint_at(r, 4);
    CHECK(!d.valid && d.len == 1);
    CHECK(text_prev_codepoint(r, 1) == 0);
    CHECK(text_prev_codepoint(r, 4) == 1); // back over the three-byte character
    CHECK(text_prev_codepoint(r, 5) == 4); // back over the stray byte
    CHECK(text_prev_codepoint(r, 6) == 5);
    rope_release(&r);

    // Any byte of a cluster leads back to its start: inside a code point,
    // and at a later code point of the same cluster.
    CHECK(rope_from_str(pool, S("a" E_ACUTE FAMILY "z"), &r) == CX_OK);
    CHECK(text_cluster_start(r, 0) == 0 && text_cluster_start(r, 1) == 1);
    CHECK(text_cluster_start(r, 2) == 1 && text_cluster_start(r, 3) == 1);
    CHECK(text_cluster_start(r, 4) == 4 && text_cluster_start(r, 9) == 4);
    CHECK(text_cluster_start(r, 21) == 4 && text_cluster_start(r, 22) == 22);
    CHECK(text_cluster_start(r, 23) == 23 && text_cluster_start(r, 99) == 23);
    rope_release(&r);

    CHECK(text_char_class('a') == CHAR_WORD);
    CHECK(text_char_class('Z') == CHAR_WORD);
    CHECK(text_char_class('7') == CHAR_WORD);
    CHECK(text_char_class('_') == CHAR_WORD);
    CHECK(text_char_class('-') == CHAR_PUNCT);
    CHECK(text_char_class('(') == CHAR_PUNCT);
    CHECK(text_char_class(' ') == CHAR_SPACE);
    CHECK(text_char_class('\t') == CHAR_SPACE);
    CHECK(text_char_class('\n') == CHAR_EOL);
    CHECK(text_char_class('\r') == CHAR_EOL);
    CHECK(text_char_class(0xE9) == CHAR_WORD);    // e acute
    CHECK(text_char_class(0x65E5) == CHAR_WORD);  // CJK ideograph
    CHECK(text_char_class(0x0301) == CHAR_WORD);  // combining mark
    CHECK(text_char_class(0x00A0) == CHAR_SPACE); // no-break space
    CHECK(text_char_class(0x2014) == CHAR_PUNCT); // em dash
    CHECK(text_char_class(0x1F600) == CHAR_PUNCT); // emoji

    // Back over word characters only, and not past the text's start.
    CHECK(rope_from_str(pool, S("x->" CJK "a_1 b"), &r) == CX_OK);
    CHECK(text_word_start(r, 9) == 3 && text_word_start(r, 3) == 3);
    CHECK(text_word_start(r, 10) == 10 && text_word_start(r, 1) == 0);
    rope_release(&r);
}

// True if the changes of text_tidy_changes make `want` of `text`, and are the
// identity exactly when they leave it as it is.
static bool tidied_is(Arena *scratch, RopePool *pool, const char *text, bool trim, bool final_nl,
                      Str eol, const char *want) {
    ArenaMark mark = arena_mark(scratch);
    Rope r, tidied = {0};
    ChangeSet cs;
    bool ok = rope_from_str(pool, str_from_cstr(text), &r) == CX_OK;
    if (ok) ok = text_tidy_changes(scratch, r, trim, final_nl, eol, &cs) == CX_OK;
    if (ok) ok = changeset_apply(&cs, r, &tidied) == CX_OK;
    ok = ok && test_rope_is(scratch, tidied, str_from_cstr(want)) &&
         changeset_is_identity(&cs) == (strcmp(text, want) == 0);
    rope_release(&tidied);
    rope_release(&r);
    arena_rewind(mark);
    return ok;
}

static void test_text_tidy(Arena *scratch, RopePool *pool) {
    CHECK(tidied_is(scratch, pool, "a  \n\tb\t \nc", true, false, S("\n"), "a\n\tb\nc"));
    CHECK(tidied_is(scratch, pool, "a  \r\n \r\nb \t", true, false, S("\r\n"), "a\r\n\r\nb"));
    CHECK(tidied_is(scratch, pool, "a\nb", false, true, S("\n"), "a\nb\n"));
    CHECK(tidied_is(scratch, pool, "a\nb", false, true, S("\r\n"), "a\nb\r\n"));
    CHECK(tidied_is(scratch, pool, "a \nb  ", true, true, S("\n"), "a\nb\n"));
    // Blanks that are the whole last line leave the break before them as the end.
    CHECK(tidied_is(scratch, pool, "a\n  ", true, true, S("\n"), "a\n"));
    CHECK(tidied_is(scratch, pool, "a  \nb\n", false, false, S("\n"), "a  \nb\n"));
    CHECK(tidied_is(scratch, pool, "a\nb\n", true, true, S("\n"), "a\nb\n"));
    CHECK(tidied_is(scratch, pool, "", true, true, S("\n"), ""));
    CHECK(tidied_is(scratch, pool, "  ", true, true, S("\n"), ""));
}

void test_text(void) {
    Arena scratch, nodes;
    RopePool pool;

    CHECK(arena_init(&scratch, MB(16)) == CX_OK);
    CHECK(arena_init(&nodes, MB(16)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    test_text_codepoints(&pool);
    test_text_graphemes(&scratch, &pool);
    test_text_lines_and_columns(&scratch, &pool);
    test_text_detect_indent(&scratch, &pool);
    test_text_is_binary(&scratch, &pool);
    test_text_is_utf8(&scratch, &pool);
    test_text_line_endings(&scratch, &pool);
    test_text_tidy(&scratch, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&scratch);
}
