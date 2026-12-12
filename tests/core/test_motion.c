#include "core/motion.h"

#include "core/text.h"

#include "test.h"

#define E_ACUTE "e\xCC\x81"
#define CJK "\xE6\x97\xA5"
#define FLAG "\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7"

static const TextColumns TAB4 = {4, false};

typedef isize (*WordMotion)(Rope r, isize pos, bool big);

// Applies a word motion repeatedly from `start` and checks each position it
// reaches against `want`, a list ended by -1.
static bool visits(Rope r, WordMotion motion, bool big, isize start, const isize *want) {
    isize pos = start, i;
    for (i = 0; want[i] >= 0; i++) {
        pos = motion(r, pos, big);
        if (pos != want[i]) return false;
    }
    return true;
}

typedef isize (*SubwordMotion)(Rope r, isize pos);

static bool subword_visits(Rope r, SubwordMotion motion, isize start, const isize *want) {
    isize pos = start, i;
    for (i = 0; want[i] >= 0; i++) {
        pos = motion(r, pos);
        if (pos != want[i]) return false;
    }
    return true;
}

#define SUBWORD_VISITS(r, motion, start, ...) \
    subword_visits(r, motion, start, (const isize[]){__VA_ARGS__, -1})

#define VISITS(r, motion, big, start, ...)                                     \
    visits(r, motion, big, start, (const isize[]){__VA_ARGS__, -1})

void test_motion(void) {
    Arena nodes;
    RopePool pool;
    Rope r;
    isize goal;

    CHECK(arena_init(&nodes, MB(16)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    // --- Characters: by grapheme cluster, clamped at both ends ---
    CHECK(rope_from_str(&pool, S("a" E_ACUTE FLAG "z"), &r) == CX_OK); // 1 + 3 + 8 + 1
    CHECK(motion_right(r, 0, 1) == 1);
    CHECK(motion_right(r, 1, 1) == 4);
    CHECK(motion_right(r, 4, 1) == 12);
    CHECK(motion_right(r, 0, 3) == 12);
    CHECK(motion_right(r, 0, 99) == 13);
    CHECK(motion_right(r, 13, 1) == 13);
    CHECK(motion_right(r, 4, 0) == 4 && motion_right(r, 4, -2) == 4);
    CHECK(motion_left(r, 13, 1) == 12);
    CHECK(motion_left(r, 12, 1) == 4);
    CHECK(motion_left(r, 4, 1) == 1);
    CHECK(motion_left(r, 13, 99) == 0);
    CHECK(motion_left(r, 0, 1) == 0);
    rope_release(&r);

    // --- Between lines: the goal column survives short lines ---
    //   line 0: "a long first line"   (17 columns)
    //   line 1: "ab"
    //   line 2: ""
    //   line 3: "a" + wide + "cdefghijkl"
    CHECK(rope_from_str(&pool, S("a long first line\nab\n\na" CJK "cdefghijkl"), &r) == CX_OK);
    goal = -1;
    CHECK(motion_down(r, 10, 1, TAB4, &goal) == 20); // line 1 is short: its end
    CHECK(goal == 10);
    CHECK(motion_down(r, 20, 1, TAB4, &goal) == 21); // the empty line
    CHECK(motion_down(r, 21, 1, TAB4, &goal) == 33); // column 10 again, past the wide character
    CHECK(motion_down(r, 33, 1, TAB4, &goal) == 33); // already on the last line
    CHECK(motion_up(r, 33, 3, TAB4, &goal) == 10);   // and back to where it began
    CHECK(motion_up(r, 10, 1, TAB4, &goal) == 10);   // already on the first line
    CHECK(motion_down(r, 10, 99, TAB4, &goal) == 33); // clamped to the last line

    // A goal that falls inside a wide character lands before it.
    goal = -1;
    CHECK(motion_down(r, 2, 3, TAB4, &goal) == 23);
    CHECK(goal == 2);
    // A fresh run takes its goal from where it starts.
    goal = -1;
    CHECK(motion_up(r, 22, 1, TAB4, &goal) == 21 && goal == 0);
    CHECK(motion_down(r, 5, 0, TAB4, &goal) == 5);
    rope_release(&r);

    // --- Words ---
    //                            0         1         2
    //                            01234567890123456789012345
    CHECK(rope_from_str(&pool, S("foo.bar(baz_1,  qux)\n  end"), &r) == CX_OK);
    // Small words: runs of word characters and runs of punctuation.
    CHECK(VISITS(r, motion_next_word_start, false, 0, 3, 4, 7, 8, 13, 16, 19, 20, 23, 26, 26));
    CHECK(VISITS(r, motion_prev_word_start, false, 26, 23, 21, 19, 16, 13, 8, 7, 4, 3, 0, 0));
    CHECK(VISITS(r, motion_next_word_end, false, 0, 3, 4, 7, 8, 13, 14, 19, 20, 26, 26));
    // Big words: runs of anything that is not blank.
    CHECK(VISITS(r, motion_next_word_start, true, 0, 16, 20, 23, 26, 26));
    CHECK(VISITS(r, motion_prev_word_start, true, 26, 23, 21, 16, 0, 0));
    CHECK(VISITS(r, motion_next_word_end, true, 0, 14, 20, 26, 26));
    // From the middle of a word, and from blank space.
    CHECK(motion_next_word_start(r, 1, false) == 3);
    CHECK(motion_prev_word_start(r, 2, false) == 0);
    CHECK(motion_prev_word_start(r, 10, false) == 8);
    CHECK(motion_next_word_end(r, 9, false) == 13);
    CHECK(motion_next_word_start(r, 15, false) == 16);
    CHECK(motion_prev_word_start(r, 15, false) == 13);
    CHECK(motion_next_word_end(r, 14, false) == 19);
    // Words do not reach across lines: a motion stops at the end of a line,
    // or the start of one, and the next one steps over the line break.
    CHECK(motion_prev_word_start(r, 22, false) == 21);
    CHECK(motion_prev_word_start(r, 21, false) == 19);
    CHECK(motion_next_word_start(r, 19, false) == 20);
    CHECK(motion_next_word_start(r, 20, false) == 23);
    CHECK(motion_next_word_end(r, 20, false) == 26);
    CHECK(motion_skip_line_breaks(r, 20, true) == 21 && motion_skip_line_breaks(r, 21, false) == 20);
    CHECK(motion_skip_line_breaks(r, 5, true) == 5 && motion_skip_line_breaks(r, 5, false) == 5);
    // The starts of the words in a range: not a word's middle, however the
    // range begins; nothing from blanks or line breaks.
    {
        isize starts[16];
        CHECK(motion_word_starts(r, 0, r.len, false, starts, 16) == 9 && starts[8] == 23);
        CHECK(starts[0] == 0 && starts[1] == 3 && starts[5] == 13 && starts[7] == 19);
        CHECK(motion_word_starts(r, 5, 14, false, starts, 16) == 3 && starts[0] == 7);
        CHECK(motion_word_starts(r, 0, r.len, true, starts, 16) == 3 && starts[1] == 16);
        CHECK(motion_word_starts(r, 0, r.len, false, starts, 3) == 3 && starts[2] == 4);
        CHECK(motion_word_starts(r, 14, 16, false, starts, 16) == 0);
        CHECK(motion_word_end(r, 0, false) == 3 && motion_word_end(r, 3, false) == 4);
        CHECK(motion_word_end(r, 16, true) == 20 && motion_word_end(r, 23, false) == 26);
    }
    rope_release(&r);

    // Words in other scripts: letters with marks and ideographs are word
    // characters; an emoji flag is punctuation.
    CHECK(rope_from_str(&pool, S("caf" E_ACUTE " " CJK CJK FLAG "x"), &r) == CX_OK); // 6 1 6 8 1
    CHECK(VISITS(r, motion_next_word_start, false, 0, 7, 13, 21, 22));
    CHECK(VISITS(r, motion_prev_word_start, false, 22, 21, 13, 7, 0));
    CHECK(VISITS(r, motion_next_word_end, false, 0, 6, 13, 21, 22));
    rope_release(&r);

    // --- Sub-words: camelCase and snake_case parts, runs of capitals, digits ---
    CHECK(rope_from_str(&pool, S("fooBar_baz2 HTTPServer\nx"), &r) == CX_OK);
    CHECK(SUBWORD_VISITS(r, motion_next_subword_start, 0, 3, 7, 10, 12, 16, 22, 24, 24));
    CHECK(SUBWORD_VISITS(r, motion_prev_subword_start, 24, 23, 16, 12, 10, 7, 3, 0, 0));
    CHECK(SUBWORD_VISITS(r, motion_next_subword_end, 0, 3, 6, 10, 11, 16, 22, 24, 24));
    rope_release(&r);

    // --- Paragraphs: the lines with something on them and the blank lines after ---
    // Line starts: 0 2 4 5 7 9 11 12; the text is 13 bytes.
    CHECK(rope_from_str(&pool, S("a\nb\n\n \nc\nd\n\ne"), &r) == CX_OK);
    CHECK(motion_next_paragraph(r, 0, 1) == 7 && motion_next_paragraph(r, 3, 1) == 7);
    CHECK(motion_next_paragraph(r, 4, 1) == 7); // from a blank line, past the blank lines
    CHECK(motion_next_paragraph(r, 7, 1) == 12 && motion_next_paragraph(r, 12, 1) == 13);
    CHECK(motion_next_paragraph(r, 0, 2) == 12 && motion_next_paragraph(r, 0, 99) == 13);
    CHECK(motion_prev_paragraph(r, 13, 1) == 12 && motion_prev_paragraph(r, 12, 1) == 7);
    CHECK(motion_prev_paragraph(r, 10, 1) == 7); // inside a paragraph: its start
    CHECK(motion_prev_paragraph(r, 6, 1) == 0);  // a blank line belongs to the paragraph above
    CHECK(motion_prev_paragraph(r, 13, 3) == 0 && motion_prev_paragraph(r, 0, 1) == 0);
    CHECK(motion_next_paragraph(r, 0, 0) == 0);
    rope_release(&r);

    // An empty text and a text of only blanks.
    r = rope_empty(&pool);
    goal = -1;
    CHECK(motion_right(r, 0, 1) == 0 && motion_left(r, 0, 1) == 0);
    CHECK(motion_down(r, 0, 1, TAB4, &goal) == 0 && motion_up(r, 0, 1, TAB4, &goal) == 0);
    CHECK(motion_next_word_start(r, 0, false) == 0);
    CHECK(motion_prev_word_start(r, 0, false) == 0);
    CHECK(motion_next_word_end(r, 0, false) == 0);
    CHECK(text_line_start(r, 0) == 0 && text_line_end(r, 0) == 0);
    CHECK(rope_from_str(&pool, S("  \n  "), &r) == CX_OK);
    CHECK(motion_next_word_start(r, 0, false) == 2);
    CHECK(motion_next_word_end(r, 0, false) == 2);
    CHECK(motion_next_word_start(r, 2, false) == 5);
    CHECK(motion_prev_word_start(r, 5, false) == 3);
    CHECK(motion_prev_word_start(r, 3, false) == 0);
    rope_release(&r);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
}
