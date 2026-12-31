// The commands behind the default keymap, one group at a time.
#include "editor/editor.h"

#include "editor_fixture.h"

#define INDENT_FILE "celix_test_indent.txt"
#define VIM_FILE_A "celix_test_vim_a.txt"
#define VIM_FILE_B "celix_test_vim_b.txt"

// Starts a fixture holding `text`, in normal mode with the cursor on the
// first character.
// ---------------------------------------------------------------------------

static void test_yank_and_paste(void) {
    static Fixture f; // too big for the stack
    Range two[2] = {range_new(0, 2), range_new(3, 5)};
    Range mixed_yank[2] = {range_new(0, 3), range_new(6, 8)};
    Range mixed_put[2] = {range_new(3, 5), range_new(6, 8)};
    Selection sel;

    if (!start_with(&f, "one two\n")) return;

    // Nothing yanked yet.
    press(&f, "p");
    CHECK(f.ed.message_is_error && message_text(&f, "Nothing has been yanked"));
    CHECK(text_is(&f, "one two\n"));

    // Yank a word and paste it after and before; the pasted text is selected.
    press(&f, "w y");
    CHECK(sel_is(&f, "0-4") && message_text(&f, "Yanked 1 selection"));
    press(&f, "p");
    CHECK(text_is(&f, "one one two\n") && sel_is(&f, "4-8"));
    press(&f, "P");
    CHECK(text_is(&f, "one one one two\n") && sel_is(&f, "4-8"));
    press(&f, "u u");
    CHECK(text_is(&f, "one two\n"));

    // Whole lines are pasted as lines, below or above.
    press(&f, "g g x y p");
    CHECK(text_is(&f, "one two\none two\n") && sel_is(&f, "8-16"));
    press(&f, "g g l l P");
    CHECK(text_is(&f, "one two\none two\none two\n") && sel_is(&f, "0-8"));
    press(&f, "u u");

    // Deleting yanks; the Alt form does not.
    press(&f, "g g w d");
    CHECK(text_is(&f, "two\n"));
    press(&f, "e A-d");
    CHECK(text_is(&f, "\n"));
    press(&f, "P");
    CHECK(text_is(&f, "one \n")); // what "d" removed, not what "A-d" removed

    // Replace the selection with the yanked text.
    press(&f, "% d i");
    type(&f, "alpha beta");
    press(&f, "esc g g w y w R");
    CHECK(text_is(&f, "alpha alpha ") && sel_is(&f, "6-12"));

    // Change yanks too, and "A-c" does not.
    press(&f, "g g w c");
    CHECK(f.ed.mode == MODE_INSERT);
    press(&f, "esc w A-c esc p");
    CHECK(text_is(&f, "alpha ")); // "alpha " yanked by "c", pasted at the end
    fixture_end(&f);

    // Several selections: each is yanked, and each gets its own text back.
    if (!start_with(&f, "ab cd\n")) return;
    CHECK(selection_from_ranges(&f.check, two, 2, 0, &sel) == CX_OK);
    CHECK(document_set_selection(f.ed.doc, &sel) == CX_OK);
    press(&f, "y");
    CHECK(message_text(&f, "Yanked 2 selections"));
    press(&f, "p");
    CHECK(text_is(&f, "abab cdcd\n") && sel_is(&f, "2-4* 7-9"));
    fixture_end(&f);

    // Lines and other text yanked together are pasted as plain text.
    if (!start_with(&f, "ab\ncd ef\n")) return;
    CHECK(selection_from_ranges(&f.check, mixed_yank, 2, 0, &sel) == CX_OK);
    CHECK(document_set_selection(f.ed.doc, &sel) == CX_OK);
    press(&f, "y");
    CHECK(selection_from_ranges(&f.check, mixed_put, 2, 0, &sel) == CX_OK);
    CHECK(document_set_selection(f.ed.doc, &sel) == CX_OK);
    press(&f, "p");
    CHECK(text_is(&f, "ab\ncdab\n efef\n"));
    fixture_end(&f);

    // A count repeats the text at each selection, for "p" and "R" alike.
    if (!start_with(&f, "one two\n")) return;
    press(&f, "w y 3 p");
    CHECK(text_is(&f, "one one one one two\n"));
    press(&f, "2 R");
    CHECK(text_is(&f, "one one one two\n"));
    fixture_end(&f);

    // A line at the end of a text with no final line break still starts a line.
    if (!start_with(&f, "b")) return;
    press(&f, "x y p");
    CHECK(text_is(&f, "b\nb"));
    fixture_end(&f);
}

static void test_find_character(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "hello world, hello\nnext line\n")) return;

    // To a character, and to just short of it.
    press(&f, "f o");
    CHECK(sel_is(&f, "0-5"));
    press(&f, "f o"); // from the cursor, on to the next one
    CHECK(sel_is(&f, "4-8"));
    press(&f, "g g t ,");
    CHECK(sel_is(&f, "0-11"));
    // Backwards.
    press(&f, "g l F w");
    CHECK(sel_is(&f, "18-6"));
    press(&f, "g l T w");
    CHECK(sel_is(&f, "18-7"));
    // Till pressed again from next to its target, or repeated, goes on to the next one.
    press(&f, "g g t o");
    CHECK(sel_is(&f, "0-4"));
    press(&f, "t o");
    CHECK(sel_is(&f, "3-7"));
    press(&f, "A-.");
    CHECK(sel_is(&f, "6-17"));
    press(&f, "g l T o");
    CHECK(sel_is(&f, "18-8"));
    press(&f, "T o");
    CHECK(sel_is(&f, "9-5"));

    // A count picks a later occurrence, and survives the wait for the key.
    press(&f, "g g 2 f o");
    CHECK(sel_is(&f, "0-8"));
    press(&f, "g g 3 f l");
    CHECK(sel_is(&f, "0-10"));

    // Repeating the last one.
    press(&f, "g g f l");
    CHECK(sel_is(&f, "0-3"));
    press(&f, "A-.");
    CHECK(sel_is(&f, "2-4"));
    press(&f, "A-.");
    CHECK(sel_is(&f, "3-10"));

    // It searches past the end of the line, and Enter stands for a line break.
    press(&f, "g g f n");
    CHECK(sel_is(&f, "0-20"));
    press(&f, "g g f enter");
    CHECK(sel_is(&f, "0-19"));

    // Not found: nothing moves. Escape instead of a character: cancelled,
    // and the next key is an ordinary command again.
    press(&f, "g g f Z");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "f esc l");
    CHECK(sel_is(&f, "1-2") && f.ed.mode == MODE_NORMAL);

    // In select mode the selection is extended rather than replaced.
    press(&f, "g g l v f w");
    CHECK(sel_is(&f, "1-7"));
    press(&f, "esc");

    // Replace every selected character with one character.
    press(&f, "g g f o r x");
    CHECK(text_is(&f, "xxxxx world, hello\nnext line\n") && sel_is(&f, "0-5"));
    press(&f, "% r -");
    CHECK(text_is(&f, "------------------\n---------\n")); // line breaks survive
    press(&f, "u r esc");
    CHECK(text_is(&f, "xxxxx world, hello\nnext line\n"));
    fixture_end(&f);

    // A character with a combining mark is one character to replace.
    if (!start_with(&f, "e\xcc\x81z\n")) return;
    press(&f, "r x");
    CHECK(text_is(&f, "xz\n"));
    fixture_end(&f);
}

static void test_case_and_lines(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "Hello World\n")) return;

    press(&f, "w ~");
    CHECK(text_is(&f, "hELLO World\n") && sel_is(&f, "0-6"));
    press(&f, "% `");
    CHECK(text_is(&f, "hello world\n"));
    press(&f, "A-`");
    CHECK(text_is(&f, "HELLO WORLD\n") && sel_is(&f, "0-12"));
    fixture_end(&f);

    // Case of letters outside ASCII.
    if (!start_with(&f, "\xC3\xA9t\xC3\xA9")) return; // e-acute t e-acute
    press(&f, "% A-`");
    CHECK(text_is(&f, "\xC3\x89T\xC3\x89"));
    press(&f, "~");
    CHECK(text_is(&f, "\xC3\xA9t\xC3\xA9"));
    fixture_end(&f);

    // Indenting works on whole lines, whatever part of them is selected,
    // and leaves empty lines alone.
    if (!start_with(&f, "a\n  b\n\nc\n")) return;
    press(&f, "% >");
    CHECK(text_is(&f, "\ta\n\t  b\n\n\tc\n"));
    press(&f, "<");
    CHECK(text_is(&f, "a\n  b\n\nc\n"));
    press(&f, "<"); // the second line still has spaces to lose
    CHECK(text_is(&f, "a\nb\n\nc\n"));
    press(&f, "<"); // nothing left to remove
    CHECK(text_is(&f, "a\nb\n\nc\n"));
    press(&f, "g g 2 >");
    CHECK(text_is(&f, "\t\ta\nb\n\nc\n"));
    press(&f, "u u u u");
    CHECK(text_is(&f, "a\n  b\n\nc\n"));

    // Joining: the line break and the next line's indentation become a space.
    press(&f, "g g J");
    CHECK(text_is(&f, "a b\n\nc\n"));
    press(&f, "% J"); // joining onto an empty line adds no space
    CHECK(text_is(&f, "a b c\n"));
    fixture_end(&f);
}

static void test_selection_shapes(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "ab\ncd\nef\n")) return;

    // Whole lines.
    press(&f, "l X");
    CHECK(sel_is(&f, "0-3"));
    press(&f, "x");
    CHECK(sel_is(&f, "0-6"));
    press(&f, "g g 2 x");
    CHECK(sel_is(&f, "0-6")); // a count: two lines
    press(&f, "g g l v j j v");
    CHECK(sel_is(&f, "1-8"));
    press(&f, "A-x"); // the whole lines inside it
    CHECK(sel_is(&f, "3-6"));
    press(&f, "A-x"); // already whole lines
    CHECK(sel_is(&f, "3-6"));

    // One selection per line, then moving the primary around.
    press(&f, "% A-s");
    CHECK(sel_is(&f, "0-2* 3-5 6-8"));
    press(&f, ")");
    CHECK(sel_is(&f, "0-2 3-5* 6-8"));
    press(&f, ") )");
    CHECK(sel_is(&f, "0-2* 3-5 6-8")); // wraps round
    press(&f, "(");
    CHECK(sel_is(&f, "0-2 3-5 6-8*"));
    press(&f, "A-,");
    CHECK(sel_is(&f, "0-2 3-5*"));
    press(&f, ",");
    CHECK(sel_is(&f, "3-5"));
    press(&f, "A-,"); // the last one cannot be removed
    CHECK(sel_is(&f, "3-5") && f.ed.message_is_error);

    // Merging, and direction.
    press(&f, "% A-s A-minus");
    CHECK(sel_is(&f, "0-8"));
    press(&f, "A-;");
    CHECK(sel_is(&f, "8-0"));
    press(&f, "A-:");
    CHECK(sel_is(&f, "0-8"));
    press(&f, "A-:");
    CHECK(sel_is(&f, "0-8"));

    // A copy of the selection on the next and previous lines.
    press(&f, "g g C");
    CHECK(sel_is(&f, "0-1 3-4*"));
    press(&f, "C");
    CHECK(sel_is(&f, "0-1 3-4 6-7*"));
    press(&f, "i X esc");
    CHECK(text_is(&f, "Xab\nXcd\nXef\n")); // three cursors, one keystroke
    press(&f, "u , A-C");
    CHECK(sel_is(&f, "3-4* 6-7"));
    fixture_end(&f);

    // A copy skips lines too short to hold it.
    if (!start_with(&f, "long line\nx\n\nlong line\n")) return;
    press(&f, "g l C");
    CHECK(sel_is(&f, "8-9 21-22*"));
    fixture_end(&f);

    // A count adds that many copies, each on the next line that can hold one.
    if (!start_with(&f, "ab\ncd\n\nef\ngh\n")) return;
    press(&f, "l 2 C");
    CHECK(sel_is(&f, "1-2 4-5 8-9*"));
    cursor_at(&f, 11);
    press(&f, "2 A-C");
    CHECK(sel_is(&f, "4-5* 8-9 11-12"));
    fixture_end(&f);

    // A selection of whole lines ends at the next line start; the copy goes one line down.
    if (!start_with(&f, "a\nb\nc\n")) return;
    press(&f, "x C");
    CHECK(sel_is(&f, "0-2 2-4*"));
    fixture_end(&f);

    if (!start_with(&f, "ab\n\ncd\n")) return;
    press(&f, "g g j C");
    CHECK(sel_is(&f, "3-4 4-5*"));
    fixture_end(&f);

    // Trimming blank space from the ends.
    if (!start_with(&f, "  word  \n\n")) return;
    press(&f, "% _");
    CHECK(sel_is(&f, "2-6"));
    press(&f, "g g v l esc _"); // nothing but blanks: falls back to the cursor
    CHECK(sel_is(&f, "1-2"));
    fixture_end(&f);
}

static void test_goto_and_scrolling(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    int i;
    if (!fixture_start(&f)) return;
    press(&f, "i");
    for (i = 0; i < 40; i++) type(&f, "line of text\n");
    press(&f, "esc g g");
    // 40 lines, 13 bytes each, and the empty one after them; the screen shows 6.

    // Lines by number.
    press(&f, "5 G");
    CHECK(sel_is(&f, "52-53"));
    press(&f, "G");
    CHECK(sel_is(&f, "507-508")); // the last line that holds anything
    press(&f, "2 g g");
    CHECK(sel_is(&f, "13-14"));
    press(&f, "4 g |");
    CHECK(sel_is(&f, "16-17"));
    press(&f, "g g");

    // The same by typed command, as a jump.
    command(&f, "12");
    CHECK(sel_is(&f, "143-144"));
    command(&f, "goto 5");
    CHECK(sel_is(&f, "52-53"));
    command(&f, "99999");
    CHECK(sel_is(&f, "520-520"));
    command(&f, "0");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "C-o");
    CHECK(sel_is(&f, "520-520"));
    command(&f, "goto x");
    CHECK(f.ed.message_is_error && sel_is(&f, "520-520"));
    press(&f, "g g");

    // Pages and half pages move the view and the cursor together. (With
    // no lines kept between the cursor and the edges; with some, below.)
    f.ed.scrolloff = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0);
    press(&f, "C-f");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 6 && sel_is(&f, "78-79"));
    press(&f, "C-d");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 9 && sel_is(&f, "117-118"));
    press(&f, "C-u");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 6 && sel_is(&f, "78-79"));
    press(&f, "C-b");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0 && sel_is(&f, "0-1"));
    press(&f, "C-b"); // already at the top
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0 && sel_is(&f, "0-1"));
    press(&f, "pagedown pageup");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0 && sel_is(&f, "0-1"));
    press(&f, "2 C-f");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 12 && sel_is(&f, "156-157"));

    // The top, middle and bottom of what is on screen.
    press(&f, "g t");
    CHECK(sel_is(&f, "156-157"));
    press(&f, "g c");
    CHECK(sel_is(&f, "195-196"));
    press(&f, "g b");
    CHECK(sel_is(&f, "221-222"));

    // Placing the cursor's line on screen without moving the cursor.
    press(&f, "2 0 G");
    CHECK(sel_is(&f, "247-248"));
    press(&f, "z t");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 19 && sel_is(&f, "247-248"));
    press(&f, "z z");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 16);
    press(&f, "z b");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 14);
    // Scrolling the view a line at a time; the cursor moves only when it
    // would otherwise be left off screen.
    press(&f, "z j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 15 && sel_is(&f, "247-248"));
    press(&f, "z k z k z k");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 12 && sel_is(&f, "221-222"));

    // Lines kept between the cursor and the top and bottom rows: the view
    // scrolls before the cursor reaches them, except at the text's ends.
    f.ed.scrolloff = 2;
    press(&f, "g g");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0);
    press(&f, "3 j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0);
    press(&f, "j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 1 && sel_is(&f, "52-53"));
    press(&f, "1 0 j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 11);
    press(&f, "3 k");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 9);
    press(&f, "k");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 8);
    // The top and bottom of the screen are then where the cursor may go.
    press(&f, "g t");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 8 && sel_is(&f, "130-131"));
    press(&f, "g b");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 8 && sel_is(&f, "143-144"));
    // Scrolling the view takes the cursor along once it is that near an edge.
    press(&f, "z j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 9 && sel_is(&f, "143-144"));
    press(&f, "z k z k");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 7 && sel_is(&f, "130-131"));
    // More than half the screen is as much as leaves the cursor a line.
    f.ed.scrolloff = 100;
    press(&f, "j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 8 && sel_is(&f, "143-144"));
    fixture_end(&f);
}

#define WORDS5 "abcd abcd abcd abcd abcd "
#define WORDS40 WORDS5 WORDS5 WORDS5 WORDS5 WORDS5 WORDS5 WORDS5 WORDS5

// Under soft wrap, j and k still go by lines of the text, g j and g k by
// rows of the screen, and paging, z and the window's top and bottom count
// rows.
static void test_soft_wrap_moves(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    // At 25 columns of text the second line takes rows 1 to 10, starting at
    // 5, 30, 50, 70, ... 190 (five words, then four after the "↪ "); "tail"
    // is row 11. Six rows are shown.
    if (!start_with(&f, "head\n" WORDS40 "\ntail")) return;
    command(&f, "set soft-wrap true");
    f.ed.scrolloff = 0;
    press(&f, "j j");
    CHECK(sel_is(&f, "206-207"));
    press(&f, "g g l l g j");
    CHECK(sel_is(&f, "7-8"));
    press(&f, "g j");
    CHECK(sel_is(&f, "30-31")); // the prefix's columns count
    press(&f, "g k g k");
    CHECK(sel_is(&f, "2-3"));
    press(&f, "3 g j");
    CHECK(sel_is(&f, "50-51"));

    press(&f, "g g C-f");
    CHECK(draw(&f, &g, &cursor) && sel_is(&f, "110-111"));
    CHECK(f.ed.view->top_line == 1 && f.ed.view->top_offset == 105);
    press(&f, "C-u");
    CHECK(draw(&f, &g, &cursor) && sel_is(&f, "50-51") && f.ed.view->top_offset == 45);
    press(&f, "C-b");
    CHECK(draw(&f, &g, &cursor) && sel_is(&f, "0-1") && f.ed.view->top_line == 0);

    press(&f, "4 g j z t");
    CHECK(draw(&f, &g, &cursor) && sel_is(&f, "70-71"));
    CHECK(f.ed.view->top_line == 1 && f.ed.view->top_offset == 65);
    press(&f, "z b");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0 && f.ed.view->top_offset == 0);
    press(&f, "z z");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 1 && f.ed.view->top_offset == 0);
    press(&f, "z t z j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_offset == 85 && sel_is(&f, "90-91"));
    press(&f, "g b");
    CHECK(sel_is(&f, "190-191"));
    press(&f, "g t");
    CHECK(sel_is(&f, "90-91"));
    fixture_end(&f);
}

static void test_brackets(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "a(b[c]d)e <x> {\n}\n")) return;
    press(&f, "l m m");
    CHECK(sel_is(&f, "7-8"));
    press(&f, "m m");
    CHECK(sel_is(&f, "1-2"));
    press(&f, "l l m m"); // the inner pair
    CHECK(sel_is(&f, "5-6"));
    press(&f, "g g m m"); // not on a bracket: nothing happens
    CHECK(sel_is(&f, "0-1"));
    press(&f, "1 5 g | m m"); // across lines
    CHECK(sel_is(&f, "16-17"));
    press(&f, "g g l v m m"); // extends in select mode
    CHECK(sel_is(&f, "1-8"));
    fixture_end(&f);

    // Not on a bracket: to the closing one of the pair around the cursor.
    if (!start_with(&f, "f(a, b)\n")) return;
    press(&f, "l l m m");
    CHECK(sel_is(&f, "6-7"));
    fixture_end(&f);

    // With no tree, a bracket in a string counts like any other.
    if (!start_with(&f, "f(\")\", 1)\n")) return;
    press(&f, "l m m");
    CHECK(sel_is(&f, "3-4"));
    fixture_end(&f);

    // A bracket with no partner.
    if (!start_with(&f, "(((\n")) return;
    press(&f, "m m");
    CHECK(sel_is(&f, "0-1"));
    fixture_end(&f);
}

// `i` and `a` keep the selection through the stay in insert mode: it is back
// on leaving, with what `a` typed taken into it, unless the cursor was moved.
static void test_insert_keeps_selection(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "hello")) return;
    press(&f, "a");
    type(&f, "X");
    press(&f, "esc");
    CHECK(text_is(&f, "hXello") && sel_is(&f, "0-2"));
    press(&f, "a");
    type(&f, "Y");
    press(&f, "esc a esc");
    CHECK(text_is(&f, "hXYello") && sel_is(&f, "0-3"));
    press(&f, "i");
    type(&f, "-");
    press(&f, "esc");
    CHECK(text_is(&f, "-hXYello") && sel_is(&f, "4-1"));
    press(&f, "i left esc");
    CHECK(sel_is(&f, "0-1"));
    fixture_end(&f);

    // Each of several selections, through what the others typed.
    if (!start_with(&f, "ab\ncd\n")) return;
    press(&f, "C a");
    type(&f, "!");
    press(&f, "esc a");
    type(&f, "?");
    press(&f, "esc d");
    CHECK(text_is(&f, "b\nd\n"));
    fixture_end(&f);
}

static void test_insert_mode_keys(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "foo bar baz\nsecond\n")) return;

    press(&f, "A C-w");
    CHECK(text_is(&f, "foo bar \nsecond\n") && sel_is(&f, "8-8"));
    press(&f, "A-backspace");
    CHECK(text_is(&f, "foo \nsecond\n"));
    press(&f, "C-h");
    CHECK(text_is(&f, "foo\nsecond\n") && sel_is(&f, "3-3"));
    press(&f, "C-d"); // the line break
    CHECK(text_is(&f, "foosecond\n"));
    press(&f, "C-j");
    CHECK(text_is(&f, "foo\nsecond\n") && sel_is(&f, "4-4"));
    press(&f, "A-d");
    CHECK(text_is(&f, "foo\n\n"));
    type(&f, "one two three");
    press(&f, "left left left left left C-k");
    CHECK(text_is(&f, "foo\none two \n"));
    press(&f, "C-u");
    CHECK(text_is(&f, "foo\n\n") && sel_is(&f, "4-4"));
    press(&f, "C-u"); // at the start of a line: the line break before it
    CHECK(text_is(&f, "foo\n") && sel_is(&f, "3-3"));
    press(&f, "C-k"); // at the end of a line: the line break after it
    CHECK(text_is(&f, "foo"));
    press(&f, "esc");
    // All of that was one stay in insert mode: one undo step.
    press(&f, "u");
    CHECK(text_is(&f, "foo bar baz\nsecond\n"));

    // "C-s" ends the undo step without leaving insert mode.
    press(&f, "A");
    type(&f, " one");
    press(&f, "C-s");
    type(&f, " two");
    press(&f, "esc u");
    CHECK(text_is(&f, "foo bar baz one\nsecond\n"));
    press(&f, "u");
    CHECK(text_is(&f, "foo bar baz\nsecond\n"));

    // Moving about in insert mode.
    press(&f, "g g i end");
    CHECK(sel_is(&f, "11-11"));
    press(&f, "home");
    CHECK(sel_is(&f, "0-0"));
    press(&f, "down right up");
    CHECK(sel_is(&f, "1-1"));
    press(&f, "esc");
    fixture_end(&f);

    // Word deletion stops at a line break: it takes just that one.
    if (!start_with(&f, "foo\n\n\nbar\n")) return;
    press(&f, "j j j i C-w");
    CHECK(text_is(&f, "foo\n\nbar\n") && sel_is(&f, "5-5"));
    press(&f, "esc g g A A-d");
    CHECK(text_is(&f, "foo\nbar\n"));
    fixture_end(&f);
}

// A new line starts with the indentation of the line it was opened from,
// and one level more after an opening bracket.
static void test_new_line_indentation(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "    foo\n")) return;
    press(&f, "A enter");
    type(&f, "x");
    CHECK(text_is(&f, "    foo\n    x\n") && sel_is(&f, "13-13"));
    press(&f, "esc u g g o");
    type(&f, "x");
    CHECK(text_is(&f, "    foo\n    x\n"));
    press(&f, "esc u g g O");
    type(&f, "x");
    CHECK(text_is(&f, "    x\n    foo\n"));
    // Inside the indentation, only what is before the cursor is carried.
    press(&f, "esc u g g l l i enter esc");
    CHECK(text_is(&f, "  \n    foo\n"));
    fixture_end(&f);

    // Each cursor takes its own line's indentation.
    if (!start_with(&f, "a\n\tb\n")) return;
    press(&f, "% A-s o");
    type(&f, "x");
    CHECK(text_is(&f, "a\nx\n\tb\n\tx\n"));
    fixture_end(&f);

    // After an opening bracket, the last thing on the line or before the
    // cursor, one level more; not for "O", nor after a closed pair.
    if (!start_with(&f, "\tif (a) { \n\tf(a)\n")) return;
    press(&f, "o");
    type(&f, "x");
    CHECK(text_is(&f, "\tif (a) { \n\t\tx\n\tf(a)\n"));
    press(&f, "esc u g g O");
    type(&f, "x");
    CHECK(text_is(&f, "\tx\n\tif (a) { \n\tf(a)\n"));
    press(&f, "esc u g g 5 l i enter");
    type(&f, "x");
    CHECK(text_is(&f, "\tif (\n\t\txa) { \n\tf(a)\n"));
    press(&f, "esc u g g j A enter");
    type(&f, "x");
    CHECK(text_is(&f, "\tif (a) { \n\tf(a)\n\tx\n"));
    fixture_end(&f);

    // A count opens that many lines, with a cursor on each.
    if (!start_with(&f, "  a\nb\n")) return;
    press(&f, "3 o");
    type(&f, "x");
    CHECK(text_is(&f, "  a\n  x\n  x\n  x\nb\n"));
    press(&f, "esc u g g 2 O");
    type(&f, "y");
    CHECK(text_is(&f, "  y\n  y\n  a\nb\n"));
    fixture_end(&f);
}

// The `indent` setting: a tab, or that many spaces.
static void test_indent_unit(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "a(\n")) return;
    CHECK(load_config(&f, "[editor]\nindent = 4\n") && f.ed.config.total == 0);
    press(&f, "i tab esc");
    CHECK(text_is(&f, "    a(\n"));
    press(&f, ">");
    CHECK(text_is(&f, "        a(\n"));
    press(&f, "A enter");
    CHECK(text_is(&f, "        a(\n            \n"));
    // Backspace in indentation made of spaces goes back to the previous stop.
    press(&f, "backspace");
    CHECK(text_is(&f, "        a(\n        \n"));
    press(&f, "left left backspace");
    CHECK(text_is(&f, "        a(\n      \n") && sel_is(&f, "15-15"));
    // Anything else before the cursor, and it deletes one character.
    type(&f, "b");
    press(&f, "backspace");
    CHECK(text_is(&f, "        a(\n      \n"));
    press(&f, "esc g g <");
    CHECK(text_is(&f, "    a(\n      \n"));
    // In insert mode, S-tab takes a level off each cursor's line.
    press(&f, "% A-s A S-tab");
    CHECK(text_is(&f, "a(\n  \n") && sel_is(&f, "2-2* 5-5"));
    press(&f, "esc");
    fixture_end(&f);

    // A file that shows its own unit uses it in place of the setting.
    if (!fixture_start(&f)) return;
    CHECK(test_write_file(&f.check, S(INDENT_FILE), S("a {\n  b\n}\n")));
    CHECK(load_config(&f, "[editor]\nindent = 4\n"));
    command(&f, "open " INDENT_FILE);
    press(&f, "j A enter tab");
    CHECK(text_is(&f, "a {\n  b\n    \n}\n"));
    press(&f, "esc g g >");
    CHECK(text_is(&f, "  a {\n  b\n    \n}\n"));
    test_remove_file(&f.check, S(INDENT_FILE));
    fixture_end(&f);
}

// Brackets and quotes are typed in pairs, at every cursor.
static void test_auto_pairs(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "")) return;
    press(&f, "i");
    type(&f, "(");
    CHECK(text_is(&f, "()") && sel_is(&f, "1-1"));
    press(&f, "backspace");
    CHECK(text_is(&f, "") && sel_is(&f, "0-0"));
    type(&f, "f(x) \"a\" don't (y");
    CHECK(text_is(&f, "f(x) \"a\" don't (y)") && sel_is(&f, "17-17"));
    press(&f, "esc");
    fixture_end(&f);

    if (!start_with(&f, "a\nb\n")) return;
    press(&f, "% A-s A");
    type(&f, "[");
    CHECK(text_is(&f, "a[]\nb[]\n") && sel_is(&f, "2-2* 6-6"));
    type(&f, "]");
    CHECK(text_is(&f, "a[]\nb[]\n") && sel_is(&f, "3-3* 7-7"));
    press(&f, "left backspace");
    CHECK(text_is(&f, "a\nb\n") && sel_is(&f, "1-1* 3-3"));
    press(&f, "esc");
    fixture_end(&f);

    if (!start_with(&f, "")) return;
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    document_set_language(f.ed.doc, languages_by_name(&f.ed.languages, S("rust")));
    press(&f, "i");
    type(&f, "f(<'a");
    CHECK(text_is(&f, "f(<'a)"));
    press(&f, "esc");
    fixture_end(&f);

    if (!start_with(&f, "")) return;
    CHECK(load_config(&f, "[editor]\nauto-pairs = false\n") && f.ed.config.total == 0);
    press(&f, "i");
    type(&f, "(");
    CHECK(text_is(&f, "("));
    type(&f, ")");
    press(&f, "left backspace");
    CHECK(text_is(&f, ")"));
    press(&f, "esc");
    fixture_end(&f);
}

static void test_history_keys(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "a")) return;
    // Two branches: "ab" then, after undoing, "ac".
    press(&f, "A b esc u A c esc");
    CHECK(text_is(&f, "ac"));
    // Undo and redo stay on the current branch; earlier and later walk
    // through everything in the order it was done.
    press(&f, "A-u");
    CHECK(text_is(&f, "ab"));
    press(&f, "A-u");
    CHECK(text_is(&f, "a"));
    press(&f, "2 A-U");
    CHECK(text_is(&f, "ac"));
    press(&f, "A-U");
    CHECK(message_text(&f, "newest"));
    press(&f, "9 A-u");
    CHECK(text_is(&f, ""));
    press(&f, "A-u");
    CHECK(message_text(&f, "oldest"));
    press(&f, "3 U"); // redo follows the branch last visited
    CHECK(text_is(&f, "ac"));
    press(&f, "2 u");
    CHECK(text_is(&f, ""));
    command(&f, "later");
    CHECK(text_is(&f, "a"));
    command(&f, "later 2");
    CHECK(text_is(&f, "ac"));
    command(&f, "earlier 2");
    CHECK(text_is(&f, "a"));
    command(&f, "earlier");
    CHECK(text_is(&f, ""));
    command(&f, "earlier 0");
    CHECK(f.ed.message_is_error);
    // A revision by its number, on whichever branch it is; redo then goes
    // the way that was come.
    command(&f, "revision 2");
    CHECK(text_is(&f, "ab"));
    command(&f, "revision 0");
    CHECK(text_is(&f, ""));
    press(&f, "2 U");
    CHECK(text_is(&f, "ab"));
    command(&f, "revision 3");
    CHECK(text_is(&f, "ac"));
    command(&f, "revision 4");
    CHECK(text_is(&f, "ac") && message_text(&f, "no such revision"));
    command(&f, "revision");
    CHECK(f.ed.message_is_error);
    fixture_end(&f);
}

// The sub-word keys select a part of a name: the same selections the word
// keys make, by camelCase and snake_case parts.
static void test_subword_keys(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "fooBar_baz\n")) return;
    press(&f, "] w");
    CHECK(sel_is(&f, "0-3"));
    press(&f, "] w");
    CHECK(sel_is(&f, "3-7"));
    press(&f, "] W");
    CHECK(sel_is(&f, "7-10"));
    press(&f, "[ w");
    CHECK(sel_is(&f, "10-7"));
    fixture_end(&f);
}

// A word of one character (a bracket, a lone letter) does not hold a
// repeated word step: once it is what is selected, the next step goes on.
static void test_one_character_words(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "foo(bar) a\n(\nend\n")) return;
    press(&f, "w");
    CHECK(sel_is(&f, "0-3"));
    press(&f, "w");
    CHECK(sel_is(&f, "3-4"));
    press(&f, "w");
    CHECK(sel_is(&f, "4-7"));
    press(&f, "w");
    CHECK(sel_is(&f, "7-9"));
    press(&f, "w");
    CHECK(sel_is(&f, "9-10"));
    // Alone on its line, and then over the line break after it.
    press(&f, "w");
    CHECK(sel_is(&f, "11-12"));
    press(&f, "w");
    CHECK(sel_is(&f, "13-16"));
    // And back the same way.
    press(&f, "b b b b");
    CHECK(sel_is(&f, "9-7"));
    press(&f, "b b b");
    CHECK(sel_is(&f, "3-0"));
    // Long words do not stop at the brackets.
    press(&f, "g g W");
    CHECK(sel_is(&f, "0-9"));
    press(&f, "W W");
    CHECK(sel_is(&f, "11-12"));
    fixture_end(&f);

    // The same for any punctuation, wherever it stands.
    if (!start_with(&f, "a-b - c -\n-d\n")) return;
    press(&f, "w w w");
    CHECK(sel_is(&f, "4-6"));
    press(&f, "w w");
    CHECK(sel_is(&f, "8-9"));
    press(&f, "w");
    CHECK(sel_is(&f, "10-11"));
    press(&f, "w");
    CHECK(sel_is(&f, "11-12"));
    fixture_end(&f);
}

// Whatever the text, repeating a word step gets to the other end of it:
// no press leaves the selection where it was before the last thing that
// is not a line break (forwards) or the first (backwards).
static void test_word_steps_arrive(void) {
    static const char *const KEYS[] = {"w", "W", "e", "E", "b", "B"};
    static const char ALPHABET[] = "ab  \t\n\n-(.\xC3\xA9";
    static Fixture f; // too big for the stack
    uint64_t seed = 7;
    char text[48];
    usize k;
    int round, stuck = 0;
    for (round = 0; round < 300; round++) {
        isize len = 1 + (isize)(test_rand(&seed) % (sizeof text - 2)), first = 0, last, i;
        for (i = 0; i < len; i++) {
            // The two bytes of the accented letter are kept together.
            usize pick = test_rand(&seed) % (sizeof ALPHABET - 2);
            text[i] = ALPHABET[pick];
            if (pick == sizeof ALPHABET - 3 && i + 1 < len) text[++i] = ALPHABET[pick + 1];
            if (pick == sizeof ALPHABET - 3 && i + 1 >= len) text[i] = 'a';
        }
        text[len] = 0;
        last = len;
        while (last > 0 && text[last - 1] == '\n') last--;
        while (first < len && text[first] == '\n') first++;
        for (k = 0; k < ARRAY_COUNT(KEYS); k++) {
            bool forward = k < 4;
            int presses;
            if (!start_with(&f, text)) return;
            if (!forward) press(&f, "g e g l");
            for (presses = 0; presses < 100; presses++) {
                Range before = selection_primary(&f.ed.doc->selection), after;
                press(&f, KEYS[k]);
                after = selection_primary(&f.ed.doc->selection);
                if (!range_eq(before, after)) continue;
                if (forward ? range_to(after) < last : range_from(after) > first) {
                    stuck++;
                    if (stuck <= 5) {
                        fprintf(stderr, "  %s stuck at %d-%d in:\n", KEYS[k], (int)after.anchor,
                                (int)after.head);
                        for (i = 0; i < len; i++) fprintf(stderr, "%02x ", (unsigned char)text[i]);
                        fprintf(stderr, "\n");
                    }
                }
                break;
            }
            fixture_end(&f);
        }
    }
    CHECK(stuck == 0);
}

// Comments, with the tokens of the buffer's language.
static void test_comments(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "line\n  a\n\n    b\n")) return;
    press(&f, "x C-c");
    CHECK(f.ed.message_is_error && message_text(&f, "no language"));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    document_set_language(f.ed.doc, languages_by_name(&f.ed.languages, S("c")));
    press(&f, "C-c");
    CHECK(text_is(&f, "// line\n  a\n\n    b\n"));
    press(&f, "C-c");
    CHECK(text_is(&f, "line\n  a\n\n    b\n"));
    // A mixed block: every line that is not blank is commented, at the
    // smallest indentation.
    press(&f, "C-c % space c c");
    CHECK(text_is(&f, "// // line\n//   a\n\n//     b\n"));
    press(&f, "space c l");
    CHECK(text_is(&f, "// line\n  a\n\n    b\n"));
    // A block comment wraps what is selected, without the line break.
    press(&f, "g g x space c b");
    CHECK(text_is(&f, "/* // line */\n  a\n\n    b\n"));
    press(&f, "space c b");
    CHECK(text_is(&f, "// line\n  a\n\n    b\n"));
    // With no line comment, C-c makes a block one; with no token at all, it
    // says so and changes nothing.
    document_set_language(f.ed.doc, languages_by_name(&f.ed.languages, S("css")));
    press(&f, "g g x C-c");
    CHECK(text_is(&f, "/* // line */\n  a\n\n    b\n"));
    document_set_language(f.ed.doc, languages_by_name(&f.ed.languages, S("json")));
    press(&f, "space c b");
    CHECK(f.ed.message_is_error && message_text(&f, "json has no block comment token"));
    CHECK(text_is(&f, "/* // line */\n  a\n\n    b\n"));
    fixture_end(&f);
}

// Keys that belong to features not built yet say so, rather than doing
// nothing or, worse, something else.
static void test_keys_to_come(void) {
    static const char *const KEYS[] = {"space G"};
    static Fixture f; // too big for the stack
    usize i;
    if (!start_with(&f, "text\n")) return;
    for (i = 0; i < ARRAY_COUNT(KEYS); i++) {
        char want[64];
        press(&f, KEYS[i]);
        snprintf(want, sizeof want, "%s is not implemented yet", KEYS[i]);
        CHECK(f.ed.message_is_error && message_text(&f, want));
        CHECK(f.ed.mode == MODE_NORMAL && f.ed.key_state == 0 && f.ed.pending_count == 0);
    }
    CHECK(text_is(&f, "text\n") && sel_is(&f, "0-1"));
    // The old stand-ins are gone: these keys have their Helix meanings.
    press(&f, "C-s");
    CHECK(message_text(&f, "saved to the jump list") && !f.ed.quit && text_is(&f, "text\n"));
    press(&f, "C-q");
    CHECK(!f.ed.quit && f.ed.message[0] == 0); // not bound at all
    // Suspending is for the application to do; the editor only asks.
    CHECK(!f.ed.suspend);
    press(&f, "C-z");
    CHECK(f.ed.suspend && !f.ed.quit && text_is(&f, "text\n"));
    fixture_end(&f);
}

// Selects every match of `pattern` in the whole text.
static void select_all_matching(Fixture *f, const char *pattern) {
    press(f, "% A-/");
    type(f, pattern);
    press(f, "enter");
}

// What is in the selections, rather than where they are.
static void test_selection_contents(void) {
    static Fixture f; // too big for the stack

    // Rotating the texts round the selections, which stay on them.
    if (!start_with(&f, "a bb ccc\n")) return;
    select_all_matching(&f, "\\w+");
    press(&f, "A-)");
    CHECK(text_is(&f, "ccc a bb\n") && sel_is(&f, "0-3* 4-5 6-8"));
    press(&f, "A-( A-(");
    CHECK(text_is(&f, "bb ccc a\n"));
    fixture_end(&f);

    // Merging the selections that touch.
    if (!start_with(&f, "ab cd\n")) return;
    select_all_matching(&f, "\\w");
    press(&f, "A-_");
    CHECK(sel_is(&f, "0-2* 3-5"));
    fixture_end(&f);

    // Aligning: each selection is padded to the widest start, column by column.
    if (!start_with(&f, "a=1\nbbb=2\n")) return;
    select_all_matching(&f, "=");
    press(&f, "&");
    CHECK(text_is(&f, "a  =1\nbbb=2\n") && sel_is(&f, "3-4* 9-10"));
    fixture_end(&f);
    if (!start_with(&f, "a,b,c\nddd,e,ffff\n")) return;
    select_all_matching(&f, ",");
    press(&f, "&");
    CHECK(text_is(&f, "a  ,b,c\nddd,e,ffff\n"));
    press(&f, "% &"); // a selection over two lines cannot be aligned
    CHECK(f.ed.message_is_error && message_text(&f, "within one line"));
    fixture_end(&f);

    // Joining and selecting the spaces put in.
    if (!start_with(&f, "a\n  b\nc\n")) return;
    press(&f, "x x A-J");
    CHECK(text_is(&f, "a b\nc\n") && sel_is(&f, "1-2"));
    fixture_end(&f);
}

static void test_paragraphs_and_blank_lines(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "a\nb\n\nc\n")) return;

    // To the next paragraph and back, selecting what is crossed.
    press(&f, "] p");
    CHECK(sel_is(&f, "0-5"));
    press(&f, "] p");
    CHECK(sel_is(&f, "5-7"));
    press(&f, "[ p");
    CHECK(sel_is(&f, "7-5"));
    press(&f, "[ p");
    CHECK(sel_is(&f, "5-0"));

    // Empty lines below and above, the selection staying on its text.
    press(&f, "g g j ] space");
    CHECK(text_is(&f, "a\nb\n\n\nc\n") && sel_is(&f, "2-3"));
    press(&f, "2 [ space");
    CHECK(text_is(&f, "a\n\n\nb\n\n\nc\n") && sel_is(&f, "4-5"));
    fixture_end(&f);
}

static void test_numbers(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "x = 9, y = 0x0f\n")) return;
    press(&f, "4 l C-a");
    CHECK(text_is(&f, "x = 10, y = 0x0f\n") && sel_is(&f, "4-6"));
    press(&f, "1 1 C-x");
    CHECK(text_is(&f, "x = -1, y = 0x0f\n"));
    press(&f, "g l C-a");
    CHECK(text_is(&f, "x = -1, y = 0x10\n") && sel_is(&f, "12-16"));
    press(&f, "g g C-a"); // no number under the cursor
    CHECK(text_is(&f, "x = -1, y = 0x10\n") && sel_is(&f, "0-1"));
    fixture_end(&f);

    // A date or time is not read as the numbers in it: the field under the
    // cursor changes, with a carry.
    if (!start_with(&f, "due 2026-12-31 at 23:59\n")) return;
    press(&f, "1 2 l C-a");
    CHECK(text_is(&f, "due 2027-01-01 at 23:59\n") && sel_is(&f, "4-14"));
    press(&f, "2 C-a");
    CHECK(text_is(&f, "due 2027-01-03 at 23:59\n") && sel_is(&f, "4-14"));
    press(&f, "g l C-a");
    CHECK(text_is(&f, "due 2027-01-03 at 00:00\n") && sel_is(&f, "18-23"));
    fixture_end(&f);
}

static void test_last_modification(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    press(&f, "g .");
    CHECK(!f.ed.message_is_error && message_text(&f, "No changes"));
    fixture_end(&f);

    if (!start_with(&f, "one\ntwo\n")) return;
    press(&f, "j i");
    type(&f, "XY");
    press(&f, "esc g g g .");
    CHECK(sel_is(&f, "5-6"));
    press(&f, "C-o"); // recorded as a jump
    CHECK(sel_is(&f, "0-1"));
    fixture_end(&f);
}

// The view mode keys: what Helix has under "z" that is also found elsewhere,
// and centring the cursor's column.
static void test_view_keys(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    int i;
    if (!fixture_start(&f)) return;
    press(&f, "i");
    for (i = 0; i < 20; i++) type(&f, "line\n");
    type(&f, "0123456789012345678901234567890123456789012345678901234567890");
    press(&f, "esc g g");
    f.ed.scrolloff = 0;
    press(&f, "z space");
    CHECK(sel_is(&f, "15-16"));
    press(&f, "z backspace");
    CHECK(sel_is(&f, "0-1"));

    // The text is 25 columns wide beside the gutter: column 40 goes to 12 of them.
    press(&f, "G 4 1 g |");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->left_column == 16);
    press(&f, "z m");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->left_column == 28);
    press(&f, "g h z m"); // the start of the line cannot be passed
    CHECK(draw(&f, &g, &cursor) && f.ed.view->left_column == 0);
    fixture_end(&f);
}

// `Z` keeps the view keys up: each runs without the `z` before it, the
// which-key box stays, and a key that is not one of them leaves the mode
// and then does what it does anywhere else.
static void test_sticky_view_mode(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    int i;
    if (!fixture_start(&f)) return;
    press(&f, "i");
    for (i = 0; i < 20; i++) type(&f, "line\n");
    press(&f, "esc g g");
    f.ed.scrolloff = 0;
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0);

    press(&f, "Z");
    CHECK(f.ed.key_state != 0 && f.ed.which_key.shown && f.ed.mode == MODE_NORMAL);
    press(&f, "j j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 2);
    CHECK(f.ed.key_state != 0 && f.ed.which_key.shown && f.ed.sticky_state == f.ed.key_state);
    press(&f, "k");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 1 && f.ed.key_state != 0);
    press(&f, "esc");
    CHECK(f.ed.key_state == 0 && f.ed.sticky_state == 0 && !f.ed.which_key.shown);
    press(&f, "j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 1); // plain j moves the cursor, not the view

    press(&f, "g g");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0);
    press(&f, "Z j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 1 && sel_is(&f, "5-6"));
    press(&f, "l");
    CHECK(f.ed.key_state == 0 && f.ed.sticky_state == 0 && sel_is(&f, "6-7"));
    press(&f, "2 j");
    CHECK(sel_is(&f, "16-17"));
    fixture_end(&f);
}

// Escape steps back towards a bare cursor, one stage per press.
static void test_escape(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "one two three\nfour\n")) return;

    // In normal mode it drops the selection, leaving the cursor where it was.
    press(&f, "w w");
    CHECK(sel_is(&f, "4-8"));
    press(&f, "esc");
    CHECK(sel_is(&f, "7-8") && f.ed.mode == MODE_NORMAL);
    press(&f, "esc"); // nothing left to drop
    CHECK(sel_is(&f, "7-8"));
    // A backwards selection collapses to its cursor too, at the front.
    press(&f, "b esc");
    CHECK(sel_is(&f, "4-5"));
    press(&f, "% esc");
    CHECK(sel_is(&f, "18-19"));

    // From select mode it leaves the mode and drops the selection at once
    // (`v` leaves it keeping the selection).
    press(&f, "g g v l l esc");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "2-3"));
    // A count in select mode is dropped first, and the mode stays.
    press(&f, "v h 5 esc");
    CHECK(f.ed.mode == MODE_SELECT && f.ed.count == 0 && sel_is(&f, "3-1"));
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "1-2"));

    // Every selection is dropped; the cursors themselves stay.
    press(&f, "g g w C");
    CHECK(sel_is(&f, "0-4 14-18*"));
    press(&f, "esc");
    CHECK(sel_is(&f, "3-4 17-18*"));

    // It still cancels a count, a register and a half-typed key sequence,
    // and none of those drops anything.
    press(&f, "g g w 5 esc");
    CHECK(f.ed.count == 0 && sel_is(&f, "0-4"));
    press(&f, "\" a esc");
    CHECK(f.ed.register_name == 0 && sel_is(&f, "0-4"));
    press(&f, "g g w g");
    CHECK(f.ed.key_state != 0);
    press(&f, "esc");
    CHECK(f.ed.key_state == 0 && f.ed.pending_count == 0 && sel_is(&f, "0-4"));
    // A key bound to nothing uses up the count and the register typed
    // before it, as a command would.
    press(&f, "\" a 5 f12");
    CHECK(f.ed.count == 0 && f.ed.register_name == 0);

    // Dropping a selection is not an edit: nothing to undo, nothing unsaved
    // that was not already.
    press(&f, "esc u u");
    CHECK(text_is(&f, ""));
    fixture_end(&f);
}

static void test_sort_and_reflow(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "pear\napple\nfig\nbanana\n")) return;

    // One selection: its lines, in place, as one undo step.
    press(&f, "3 x");
    command(&f, "sort");
    CHECK(text_is(&f, "apple\nfig\npear\nbanana\n") && sel_is(&f, "0-15"));
    press(&f, "u");
    CHECK(text_is(&f, "pear\napple\nfig\nbanana\n"));
    command(&f, "rsort");
    CHECK(text_is(&f, "pear\nfig\napple\nbanana\n"));
    press(&f, "u");

    // Several selections: their texts are reordered among them, byte-wise.
    press(&f, "% A-/");
    type(&f, "\\w+");
    press(&f, "enter");
    command(&f, "sort");
    CHECK(text_is(&f, "apple\nbanana\nfig\npear\n"));
    CHECK(sel_is(&f, "0-5* 6-12 13-16 17-21"));
    press(&f, "u");
    CHECK(text_is(&f, "pear\napple\nfig\nbanana\n"));

    // A cursor on one line has nothing to sort.
    press(&f, "g g");
    command(&f, "sort");
    CHECK(message_text(&f, "Nothing to sort") && text_is(&f, "pear\napple\nfig\nbanana\n"));
    fixture_end(&f);

    if (!start_with(&f, "aa bb cc dd ee\nff\n\n  gg hh ii\n")) return;
    press(&f, "%");
    command(&f, "reflow 8");
    CHECK(text_is(&f, "aa bb cc\ndd ee ff\n\n  gg hh\n  ii\n"));
    press(&f, "u %");
    command(&f, "reflow");
    CHECK(text_is(&f, "aa bb cc dd ee ff\n\n  gg hh ii\n"));
    command(&f, "reflow 0");
    CHECK(f.ed.message_is_error && message_text(&f, "reflow needs a width"));
    fixture_end(&f);
}

// `g w` draws a two-letter label over the first two cells of each word on
// screen, nearest the cursor first, and the next two keys choose one.
static void test_goto_word(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "alpha beta gamma\nxx yy\n")) return;
    press(&f, "g w");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 aapha abta acmma"));
    CHECK(row_is(&g, 1, "   1 ad ae"));
    CHECK(style_eq(grid_cell(&g, 5, 0)->style, f.ed.theme.jump_label));
    CHECK(style_eq(grid_cell(&g, 6, 0)->style, f.ed.theme.jump_label));
    CHECK(text_is(&f, "alpha beta gamma\nxx yy\n") && sel_is(&f, "0-1"));
    press(&f, "a c");
    CHECK(sel_is(&f, "11-16") && f.ed.mode == MODE_NORMAL);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 alpha beta gamma"));
    press(&f, "C-o");
    CHECK(sel_is(&f, "0-1"));
    fixture_end(&f);

    // After the first key only the labels that begin with it are shown.
    if (!start_with(&f, "one two three four five\n")) return;
    command(&f, "set jump-label-alphabet ab");
    press(&f, "g w");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 aae abo baree bbur five"));
    press(&f, "b");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 one two baree bbur five"));
    press(&f, "b");
    CHECK(sel_is(&f, "14-18"));
    fixture_end(&f);

    // In select mode the selection reaches to the word, from either side.
    if (!start_with(&f, "alpha beta gamma\nxx yy\n")) return;
    press(&f, "v g w a c");
    CHECK(sel_is(&f, "0-16") && f.ed.mode == MODE_SELECT);
    press(&f, "esc");
    cursor_at(&f, 11);
    press(&f, "v g w a d");
    CHECK(sel_is(&f, "12-0"));
    fixture_end(&f);

    // A key that is no label, or escape, cancels and changes nothing.
    if (!start_with(&f, "alpha beta gamma\n")) return;
    press(&f, "g w z");
    CHECK(sel_is(&f, "0-1") && f.ed.next_key == NULL);
    press(&f, "l");
    CHECK(sel_is(&f, "1-2"));
    press(&f, "g w a z");
    CHECK(sel_is(&f, "1-2") && f.ed.next_key == NULL);
    press(&f, "g w a esc");
    CHECK(sel_is(&f, "1-2") && f.ed.next_key == NULL);
    press(&f, "g w esc");
    CHECK(sel_is(&f, "1-2") && f.ed.next_key == NULL);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 alpha beta gamma"));
    fixture_end(&f);

    // Rows of a wrapped line, and a continuation's prefix.
    if (!start_with(&f, "kkkk llll mmmm nnnn oooo pppp qqqq\n")) return;
    command(&f, "set soft-wrap true");
    press(&f, "g w");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 aakk abll acmm adnn aeoo"));
    CHECK(row_is(&g, 1, "     \xE2\x86\xAA afpp agqq"));
    press(&f, "a g");
    CHECK(sel_is(&f, "30-34"));
    fixture_end(&f);

    // A tab is blank cells; a wide character is two cells; sideways
    // scrolling leaves labels only over the words in view.
    if (!start_with(&f, "\tword other\n\xE6\xBC\xA2\xE5\xAD\x97 xy zw\n")) return;
    press(&f, "g w");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1     aard abher"));
    CHECK(row_is(&g, 1, "   1 ac\xE5\xAD\x97 ad ae"));
    press(&f, "esc");
    fixture_end(&f);

    if (!start_with(&f, "kkkk llll mmmm nnnn oooo pppp qqqq rrrr\n")) return;
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor));
    press(&f, "g w");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1< aenn adoo acpp abqq aarr"));
    press(&f, "a d");
    CHECK(sel_is(&f, "20-24"));
    fixture_end(&f);

    // A word that starts in the last column of the text has no label, so no
    // keys choose it, with soft wrap or without.
    if (!start_with(&f, "kkkkkkkkkkkkkkkkkkkkkkkk..xyz\n")) return;
    press(&f, "g w a b");
    CHECK(sel_is(&f, "0-1") && f.ed.next_key == NULL);
    command(&f, "set soft-wrap true");
    press(&f, "g w a b");
    CHECK(sel_is(&f, "26-29"));
    fixture_end(&f);

    // Nothing to label: no word on screen is two cells wide.
    if (!start_with(&f, "a b c\n  \n")) return;
    press(&f, "g w");
    CHECK(message_text(&f, "No word on screen") && f.ed.next_key == NULL);
    press(&f, "l");
    CHECK(sel_is(&f, "1-2"));
    fixture_end(&f);
}

// `s` (`flash`) dims the viewport to a monochrome backdrop, highlights live
// matches of what is typed, places one-key labels after matches (skipping
// characters that could continue any match), and jumps the cursor on press.
static void test_flash(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    Style backdrop;

    // Pressing `s` immediately strips search matches, diagnostics and styled
    // decorations to the backdrop; typing highlights matches and labels in
    // distinct styles while reserving continuation characters.
    if (!start_with(&f, "one foa two fob three foc\n")) return;
    editor_resize(&f.ed, 40, 8);
    backdrop = (Style){f.ed.theme.jump_backdrop.fg, f.ed.theme.text.bg, 0, COLOR_DEFAULT};
    CHECK(!style_eq(f.ed.theme.search_match, f.ed.theme.jump_label));
    {
        Diagnostic diag = {.from = 0,
                           .to = 3,
                           .severity = DIAGNOSTIC_ERROR,
                           .message = S("err"),
                           .source = S("test")};
        Decoration kw = {.ns = 1,
                         .from = 8,
                         .to = 11,
                         .kind = DECORATION_STYLE,
                         .style = theme_scope_for(&f.ed.theme, S("keyword"))};
        CHECK(diagnostics_set(&f.ed.doc->diagnostics, 1, &diag, 1, f.ed.doc->text.len) == CX_OK);
        CHECK(decoration_add(&f.ed.doc->decorations, &kw, f.ed.doc->text.len) == CX_OK);
    }
    press(&f, "/");
    type(&f, "one");
    press(&f, "enter g l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(grid_cell(&g, 5, 0)->style.bg == f.ed.theme.search_match.bg &&
          (grid_cell(&g, 5, 0)->style.attrs & ATTR_UNDERCURL));
    CHECK(style_eq(grid_cell(&g, 0, 0)->style, f.ed.theme.diagnostic[DIAGNOSTIC_ERROR]));
    CHECK(grid_cell(&g, 13, 0)->style.fg != backdrop.fg);

    // Entering flash strips all colour right away and echoes `flash:`.
    command(&f, "set jump-label-alphabet abcd");
    press(&f, "g g s");
    CHECK(command_awaits_flash(&f.ed));
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_eq(grid_cell(&g, 0, 0)->style, f.ed.theme.line_number));
    CHECK(style_eq(grid_cell(&g, 6, 0)->style, backdrop));
    CHECK(style_eq(grid_cell(&g, 13, 0)->style, backdrop));
    CHECK(row_has(&g, f.ed.height - 1, "flash:"));

    // Typing "fo" matches foa/fob/foc: 'a', 'b', 'c' are blocked as
    // continuation bytes, so only 'd' is available and labels the nearest.
    type(&f, "fo");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "\xE2\x97\x8F  1 one fod two fob three foc"));
    CHECK(row_has(&g, f.ed.height - 1, "flash: fo"));
    CHECK(style_eq(grid_cell(&g, 6, 0)->style, backdrop));
    CHECK(style_eq(grid_cell(&g, 9, 0)->style,
                   style_over(f.ed.theme.text, f.ed.theme.search_match)));
    CHECK(style_eq(grid_cell(&g, 10, 0)->style,
                   style_over(f.ed.theme.text, f.ed.theme.search_match)));
    CHECK(style_eq(grid_cell(&g, 11, 0)->style, f.ed.theme.jump_label));

    // Pressing blocked 'b' extends the query to "fob" instead of jumping;
    // 'a' is now free and labels "fob".
    type(&f, "b");
    CHECK(command_awaits_flash(&f.ed));
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "\xE2\x97\x8F  1 one foa two fobathree foc"));
    CHECK(style_eq(grid_cell(&g, 17, 0)->style,
                   style_over(f.ed.theme.text, f.ed.theme.search_match)));
    CHECK(style_eq(grid_cell(&g, 20, 0)->style, f.ed.theme.jump_label));

    // Pressing label 'a' jumps to the start of "fob" (1-char cursor), ends
    // flash mode, restores colours, and records the jump.
    type(&f, "a");
    CHECK(!command_awaits_flash(&f.ed) && sel_is(&f, "12-13") && f.ed.mode == MODE_NORMAL);
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "\xE2\x97\x8F  1 one foa two fob three foc"));
    CHECK(grid_cell(&g, 5, 0)->style.bg == f.ed.theme.search_match.bg);
    CHECK(style_eq(grid_cell(&g, 0, 0)->style, f.ed.theme.diagnostic[DIAGNOSTIC_ERROR]));
    press(&f, "C-o");
    CHECK(sel_is(&f, "0-1"));
    fixture_end(&f);

    // Typo shows "(no match)" in error style; Backspace recovers, Backspace
    // on empty cancels, Esc cancels, Enter jumps to nearest (skipping cursor).
    if (!start_with(&f, "foo bar foo\n")) return;
    editor_resize(&f.ed, 40, 8);
    press(&f, "s");
    type(&f, "foz");
    CHECK(command_awaits_flash(&f.ed));
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, f.ed.height - 1, "flash: foz (no match)"));
    CHECK(style_eq(grid_cell(&g, 0, f.ed.height - 1)->style, f.ed.theme.message_error));
    press(&f, "backspace enter");
    CHECK(!command_awaits_flash(&f.ed) && sel_is(&f, "8-9"));
    press(&f, "s backspace");
    CHECK(!command_awaits_flash(&f.ed) && sel_is(&f, "8-9"));
    press(&f, "s");
    type(&f, "fo");
    press(&f, "esc");
    CHECK(!command_awaits_flash(&f.ed) && sel_is(&f, "8-9"));
    fixture_end(&f);

    // Smart-case: lowercase matches mixed case and blocks lowercase of an
    // uppercase continuation byte; exact case does not.
    if (!start_with(&f, "one Bar two barS\n")) return;
    editor_resize(&f.ed, 40, 8);
    command(&f, "set jump-label-alphabet asxy");
    press(&f, "s");
    type(&f, "bar");
    // "Bar" gets 'a', "barS" blocks 's' so gets 'x'.
    type(&f, "x");
    CHECK(sel_is(&f, "12-13"));
    command(&f, "set search-smart-case false");
    press(&f, "g g s");
    type(&f, "bar");
    // Only "barS" matches; uppercase 'S' does not block 's', 'a' labels it.
    type(&f, "a");
    CHECK(sel_is(&f, "12-13"));
    fixture_end(&f);

    // Select mode extends to match start, CRLF/EOF matches place their label
    // at line_end, and soft-wrap draws labels on wrapped rows.
    if (!start_with(&f, "one foo\r\ntwo foo")) return;
    editor_resize(&f.ed, 40, 8);
    press(&f, "v s");
    type(&f, "foo");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 one fooa"));
    CHECK(row_is(&g, 1, "   1 two foob"));
    type(&f, "b");
    CHECK(sel_is(&f, "0-14") && f.ed.mode == MODE_SELECT);
    fixture_end(&f);

    if (!start_with(&f, "aaaa bbbb cccc dddd eeee ffff fooo\n")) return;
    command(&f, "set soft-wrap true");
    press(&f, "s");
    type(&f, "fo");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "foao"));
    type(&f, "a");
    CHECK(sel_is(&f, "30-31"));
    fixture_end(&f);

    // Pressing Enter on a blank flash prompt fills the query from the '/'
    // register (plain text, without '\b') and shows jump labels; a second
    // Enter jumps to the nearest match.
    if (!start_with(&f, "foo bar foo\n")) return;
    editor_resize(&f.ed, 40, 8);
    press(&f, "e * s enter");
    CHECK(command_awaits_flash(&f.ed));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, f.ed.height - 1, "flash: foo"));
    press(&f, "enter");
    CHECK(!command_awaits_flash(&f.ed) && sel_is(&f, "8-9"));
    fixture_end(&f);
}

// A command registered at run time: adds what the context's count says to
// the number `user` points at.
static Status add_count(const CommandContext *cc, void *user) {
    isize *sum = user;
    *sum += cc->count > 0 ? cc->count : 1;
    return CX_OK;
}

// Commands registered while the editor runs are bound, run, completed and
// described as the built-in ones are; a binding of the configuration may
// name one before it is there; one may take a built-in command's place.
static void test_registered_commands(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    isize sum = 0, other = 0;
    isize yank = command_find(S("yank"));
    const char *config =
        "[keys.normal]\n"
        "w = \"todo_list\"\n"
        "\"C-k\" = { a = [\"todo_list\", \"move_right\"], "
        "b = { \"+run\" = \"todo_list\", \"+desc\" = \"Mine\" } }\n"
        "\"C-l\" = [\"todo_list\", \"never_there\"]\n";

    if (!start_with(&f, "ab cd\n")) return;
    editor_resize(&f.ed, 100, 30);

    // Named by the configuration before it is registered: a problem, as any
    // unknown name is, and the keys are left as they were.
    CHECK(load_config(&f, config));
    CHECK(f.ed.config.total == 5 && f.ed.config.len == 5 && f.ed.config.items[0].line == 2 &&
          str_eq(f.ed.config.items[0].text, S("there is no command called 'todo_list'")));
    CHECK(command_lookup(&f.ed, S("todo_list")) == -1);
    press(&f, "w");
    CHECK(sel_is(&f, "0-3"));
    command(&f, "bind normal Z -> todo_list");
    CHECK(f.ed.message_is_error && message_text(&f, "no command called 'todo_list'"));

    // Registered: the bindings that named nothing else unknown are made,
    // their problems withdrawn, and the keys run it with the count, alone or
    // as a step, under the description the file gave.
    CHECK(command_register(&f.ed, &f.perm, S("todo_list"), S("List TODO comments"), add_count,
                           &sum) == CX_OK);
    CHECK(f.ed.config.total == 2 && f.ed.config.items[0].line == 4 &&
          command_lookup(&f.ed, S("todo_list")) >= command_count());
    press(&f, "g g 3 w");
    CHECK(sum == 3 && f.ed.count == 0 && sel_is(&f, "0-1"));
    press(&f, "C-k a");
    CHECK(sum == 4 && sel_is(&f, "1-2"));
    press(&f, "C-k");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, editor_view_height(&f.ed) - 2, "b  Mine") &&
          row_has(&g, editor_view_height(&f.ed) - 3, "a  todo_list, move_right"));
    press(&f, "esc C-l");
    CHECK(sum == 4);
    // A second of the same name is refused.
    CHECK(command_register(&f.ed, &f.perm, S("todo_list"), S("Another"), add_count, &other) ==
          CX_ERR_EXISTS);

    // :bind takes it, completing its name, and which-key shows its doc
    // string in the last row of the box.
    press(&f, ":");
    type(&f, "bind normal C-o t -> todo_l");
    press(&f, "tab enter");
    CHECK(f.ed.message[0] == 0);
    press(&f, "C-o");
    CHECK(draw(&f, &g, &cursor) &&
          row_has(&g, editor_view_height(&f.ed) - 2, "t  List TODO comments"));
    press(&f, "t");
    CHECK(sum == 5);

    // The configuration read again finds it there.
    CHECK(load_config(&f, config));
    CHECK(f.ed.config.total == 1);
    press(&f, "w");
    CHECK(sum == 6);

    // Removed: its keys say that it is gone; a file read then reports the
    // name again, and its bindings wait again.
    CHECK(command_unregister(&f.ed, S("todo_list")) == CX_OK);
    CHECK(command_unregister(&f.ed, S("todo_list")) == CX_ERR_NOT_FOUND);
    press(&f, "w");
    CHECK(sum == 6 && message_text(&f, "no command called 'todo_list'"));
    CHECK(load_config(&f, config));
    CHECK(f.ed.config.total == 5);
    press(&f, "g g w");
    CHECK(sum == 6 && sel_is(&f, "0-3"));
    CHECK(command_register(&f.ed, &f.perm, S("todo_list"), S("List them"), add_count, &sum) ==
          CX_OK);
    press(&f, "w");
    CHECK(sum == 7 && f.ed.config.total == 2);

    // A built-in command's name takes its place: its keys run the new one,
    // which says it is a replacement, until it is removed.
    CHECK(!command_info(&f.ed, yank).replaced);
    CHECK(command_register(&f.ed, &f.perm, S("yank"), S("Count yanks"), add_count, &other) ==
          CX_OK);
    CHECK(command_lookup(&f.ed, S("yank")) == yank && command_info(&f.ed, yank).replaced &&
          strcmp(command_info(&f.ed, yank).doc, "Count yanks") == 0);
    CHECK(command_register(&f.ed, &f.perm, S("yank"), S("Again"), add_count, &other) ==
          CX_ERR_EXISTS);
    press(&f, "y");
    CHECK(other == 1 && f.ed.message[0] == 0);
    CHECK(command_unregister(&f.ed, S("yank")) == CX_OK && !command_info(&f.ed, yank).replaced);
    press(&f, "y");
    CHECK(other == 1 && message_text(&f, "Yanked"));
    fixture_end(&f);
}

// Vim-style command aliases: :bd, :bd!, :vsp, :e!, and :e! <file>.
static void test_vim_aliases(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    CHECK(test_write_file(&f.check, S(VIM_FILE_A), S("from disk\n")));
    CHECK(test_write_file(&f.check, S(VIM_FILE_B), S("other file\n")));

    command(&f, "open " VIM_FILE_A);
    CHECK(text_is(&f, "from disk\n") && f.ed.buffer_count == 1);

    // :vsp splits vertically.
    command(&f, "vsp");
    CHECK(f.ed.layout.window_count == 2);
    command(&f, "q");
    CHECK(f.ed.layout.window_count == 1);

    // :e! with no argument reloads from disk, discarding unsaved edits.
    press(&f, "i");
    type(&f, "DIRTY");
    press(&f, "esc");
    CHECK(text_is(&f, "DIRTYfrom disk\n") && document_is_modified(f.ed.doc));
    command(&f, "e!");
    CHECK(text_is(&f, "from disk\n") && !document_is_modified(f.ed.doc));

    // :e! <file> opens the named file.
    command(&f, "e! " VIM_FILE_B);
    CHECK(text_is(&f, "other file\n") && f.ed.buffer_count == 2);

    // :bd closes a clean buffer.
    command(&f, "bd");
    CHECK(f.ed.buffer_count == 1 && text_is(&f, "from disk\n"));

    // :bd on a modified buffer asks first; :bd! closes it discarding edits.
    command(&f, "open " VIM_FILE_B);
    CHECK(f.ed.buffer_count == 2);
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(document_is_modified(f.ed.doc));
    command(&f, "bd");
    CHECK(f.ed.dialog.box.shown && f.ed.buffer_count == 2);
    press(&f, "esc");
    command(&f, "bd!");
    CHECK(f.ed.buffer_count == 1 && text_is(&f, "from disk\n"));

    test_remove_file(&f.check, S(VIM_FILE_A));
    test_remove_file(&f.check, S(VIM_FILE_B));
    fixture_end(&f);
}

void test_editor_commands(void) {
    test_registered_commands();
    test_vim_aliases();
    test_sort_and_reflow();
    test_escape();
    test_yank_and_paste();
    test_find_character();
    test_case_and_lines();
    test_selection_shapes();
    test_goto_and_scrolling();
    test_soft_wrap_moves();
    test_brackets();
    test_insert_keeps_selection();
    test_insert_mode_keys();
    test_new_line_indentation();
    test_indent_unit();
    test_comments();
    test_subword_keys();
    test_auto_pairs();
    test_history_keys();
    test_one_character_words();
    test_word_steps_arrive();
    test_keys_to_come();
    test_selection_contents();
    test_paragraphs_and_blank_lines();
    test_numbers();
    test_last_modification();
    test_view_keys();
    test_sticky_view_mode();
    test_goto_word();
    test_flash();
}
