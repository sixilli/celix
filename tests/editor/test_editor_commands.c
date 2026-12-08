// The commands behind the default keymap, one group at a time.
#include "editor/editor.h"

#include "editor_fixture.h"

// Starts a fixture holding `text`, in normal mode with the cursor on the
// first character.
// ---------------------------------------------------------------------------

static void test_yank_and_paste(void) {
    static Fixture f; // too big for the stack
    Range two[2] = {{0, 2}, {3, 5}};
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
    press(&f, "g g l v j j esc");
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
    // 41 lines (the last empty), 13 bytes each; the screen shows 6.

    // Lines by number.
    press(&f, "5 G");
    CHECK(sel_is(&f, "52-53"));
    press(&f, "G");
    CHECK(sel_is(&f, "520-520")); // the last line, which is empty
    press(&f, "2 g g");
    CHECK(sel_is(&f, "13-14"));
    press(&f, "4 g |");
    CHECK(sel_is(&f, "16-17"));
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

    // A bracket with no partner.
    if (!start_with(&f, "(((\n")) return;
    press(&f, "m m");
    CHECK(sel_is(&f, "0-1"));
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

// Keys that belong to features not built yet say so, rather than doing
// nothing or, worse, something else.
static void test_keys_to_come(void) {
    static const char *const KEYS[] = {"space '", "A-J", "&", "space j", "g m", "space k", "C-w", "] p",
                                       "C-x", "A-(", "$", "|", "C-a"};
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

    // From select mode the first press only leaves the mode; the second
    // drops the selection.
    press(&f, "g g v l l esc");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "0-3"));
    press(&f, "esc");
    CHECK(sel_is(&f, "2-3"));

    // Every selection is dropped; the cursors themselves stay.
    press(&f, "g g w C");
    CHECK(sel_is(&f, "0-4 14-18*"));
    press(&f, "esc");
    CHECK(sel_is(&f, "3-4 17-18*"));

    // It still cancels a count and a half-typed key sequence, and neither
    // of those drops anything.
    press(&f, "g g w 5 esc");
    CHECK(f.ed.count == 0);
    press(&f, "g g w g");
    CHECK(f.ed.key_state != 0);
    press(&f, "esc");
    CHECK(f.ed.key_state == 0 && f.ed.pending_count == 0 && sel_is(&f, "0-4"));

    // Dropping a selection is not an edit: nothing to undo, nothing unsaved
    // that was not already.
    press(&f, "esc u u");
    CHECK(text_is(&f, ""));
    fixture_end(&f);
}

void test_editor_commands(void) {
    test_escape();
    test_yank_and_paste();
    test_find_character();
    test_case_and_lines();
    test_selection_shapes();
    test_goto_and_scrolling();
    test_brackets();
    test_insert_mode_keys();
    test_history_keys();
    test_one_character_words();
    test_word_steps_arrive();
    test_keys_to_come();
}
