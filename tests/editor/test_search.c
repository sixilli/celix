// Searching, and reshaping the selection by pattern.
#include "editor/search.h"

#include "editor_fixture.h"

//                    0         1
//                    0123456789012345678 9
#define SAMPLE "foo bar foo\nBar foo\n" // "foo" at 0, 8 and 16; "bar" at 4, "Bar" at 12

static void test_search_next_and_prev(void) {
    static Fixture f; // too big for the stack
    CHECK(start_with(&f, SAMPLE));
    if (!f.ready) return;

    // Before anything has been searched for.
    press(&f, "n");
    CHECK(f.ed.message_is_error && message_text(&f, "Nothing has been searched for"));

    // Forward from the cursor: the match under it is not the next one.
    press(&f, "/");
    CHECK(f.ed.mode == MODE_PROMPT && f.ed.prompt_kind == PROMPT_SEARCH);
    type(&f, "foo");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "8-11") && f.ed.message[0] == 0);
    press(&f, "n");
    CHECK(sel_is(&f, "16-19"));
    // Round the end.
    press(&f, "n");
    CHECK(sel_is(&f, "0-3") && message_text(&f, "Wrapped") && !f.ed.message_is_error);
    // And backward round the start.
    press(&f, "N");
    CHECK(sel_is(&f, "16-19") && message_text(&f, "Wrapped"));
    press(&f, "N");
    CHECK(sel_is(&f, "8-11") && f.ed.message[0] == 0);
    // A count.
    press(&f, "2 n");
    CHECK(sel_is(&f, "0-3"));
    press(&f, "3 N");
    CHECK(sel_is(&f, "0-3")); // three matches: all the way round

    // Accepting an empty line searches for the same thing again.
    press(&f, "/ enter");
    CHECK(sel_is(&f, "8-11"));

    // Backward.
    press(&f, "?");
    CHECK(f.ed.prompt_kind == PROMPT_SEARCH_BACKWARD);
    type(&f, "b.r");
    press(&f, "enter");
    CHECK(sel_is(&f, "4-7"));
    press(&f, "n"); // "n" is always forward, whichever way the search was typed
    CHECK(sel_is(&f, "12-15"));

    // Case: ignored until the pattern has a capital in it.
    press(&f, "g g /");
    type(&f, "Bar");
    press(&f, "enter n");
    CHECK(sel_is(&f, "12-15"));

    // Nothing to find: said so, nothing moves, and the pattern is still
    // what "n" looks for.
    press(&f, "/");
    type(&f, "zzz");
    press(&f, "enter");
    CHECK(sel_is(&f, "12-15") && f.ed.message_is_error && message_text(&f, "No match for 'zzz'"));
    press(&f, "n");
    CHECK(sel_is(&f, "12-15") && message_text(&f, "No match for 'zzz'"));

    // A pattern that is not one.
    press(&f, "/");
    type(&f, "fo(");
    press(&f, "enter");
    CHECK(sel_is(&f, "12-15") && f.ed.message_is_error && message_text(&f, "Invalid pattern"));
    CHECK(f.ed.mode == MODE_NORMAL);
    CHECK(text_is(&f, SAMPLE));
    fixture_end(&f);
}

static void test_search_preview(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    int i;
    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    press(&f, "i");
    for (i = 0; i < 40; i++) type(&f, "line\n");
    type(&f, "needle\n");
    press(&f, "esc g g");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line == 0);

    // The match shows while the pattern is typed, a key at a time.
    press(&f, "/");
    CHECK(sel_is(&f, "0-1"));
    type(&f, "nee");
    CHECK(f.ed.mode == MODE_PROMPT && sel_is(&f, "200-203"));
    type(&f, "dle");
    CHECK(sel_is(&f, "200-206"));
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line > 0); // and is scrolled to
    CHECK(row_is(&g, 7, "search:needle"));
    CHECK(cursor.visible && cursor.y == 7 && cursor.x == 13);
    // Deleting goes back to what the shorter pattern finds...
    press(&f, "backspace");
    CHECK(sel_is(&f, "200-205"));
    // ...a pattern that is broken for the moment shows the starting point...
    type(&f, "(");
    CHECK(sel_is(&f, "0-1") && f.ed.message[0] == 0);
    press(&f, "backspace");
    CHECK(sel_is(&f, "200-205"));
    // ...and so does one that matches nothing.
    type(&f, "x");
    CHECK(sel_is(&f, "0-1") && f.ed.message[0] == 0);
    press(&f, "C-u");
    CHECK(sel_is(&f, "0-1"));
    // Pasting into the line counts as typing.
    editor_handle_paste(&f.ed, S("needle\nignored"));
    CHECK(sel_is(&f, "200-206") && f.ed.prompt_len == 6);

    // Leaving the line puts everything back, the view included.
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "0-1") && f.ed.view->top_line == 0);
    // Nothing was searched for, as far as "n" is concerned.
    press(&f, "n");
    CHECK(message_text(&f, "Nothing has been searched for"));

    // Backing out of an empty line leaves it too.
    press(&f, "/ backspace");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "0-1"));
    fixture_end(&f);
}

static void test_search_extend(void) {
    static Fixture f; // too big for the stack
    CHECK(start_with(&f, SAMPLE));
    if (!f.ready) return;
    // In select mode each match joins the selection and becomes primary.
    press(&f, "v /");
    type(&f, "foo");
    CHECK(sel_is(&f, "0-1 8-11*")); // previewed that way too
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_SELECT && sel_is(&f, "0-1 8-11*"));
    press(&f, "n");
    CHECK(sel_is(&f, "0-1 8-11 16-19*"));
    press(&f, "n"); // round to the first, which swallows the cursor that was there
    CHECK(sel_is(&f, "0-3* 8-11 16-19"));
    press(&f, "esc esc");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "2-3* 10-11 18-19"));
    fixture_end(&f);
}

static void test_search_selection(void) {
    static Fixture f; // too big for the stack
    CHECK(start_with(&f, "foo food foo\na.c abc a.c\n"));
    if (!f.ready) return;

    // "*": the selection, as a whole word where it is one.
    press(&f, "e *");
    CHECK(sel_is(&f, "0-3") && message_text(&f, "\\bfoo\\b") && !f.ed.message_is_error);
    press(&f, "n");
    CHECK(sel_is(&f, "9-12")); // not the "foo" of "food"
    // "A-*": the selection, wherever it appears.
    press(&f, "g g e A-* n");
    CHECK(sel_is(&f, "4-7"));
    // Half a word is not made whole.
    press(&f, "g g v l esc *");
    CHECK(sel_is(&f, "0-2") && message_text(&f, "'\\bfo'"));
    press(&f, "n");
    CHECK(sel_is(&f, "4-6"));

    // What is selected is searched for as text, not as a pattern.
    press(&f, "g g j v l l esc *");
    CHECK(sel_is(&f, "13-16") && message_text(&f, "a\\.c"));
    press(&f, "n");
    CHECK(sel_is(&f, "21-24")); // "abc" is passed over

    // Several selections: any of them.
    press(&f, "g g e C"); // "foo", and "a.c" below it
    CHECK(sel_is(&f, "0-3 13-16*"));
    press(&f, "A-*");
    CHECK(message_text(&f, "foo|a\\.c"));
    press(&f, ", n");
    CHECK(sel_is(&f, "21-24"));
    press(&f, "n n");
    CHECK(sel_is(&f, "4-7"));
    fixture_end(&f);
}

static void test_select_and_split(void) {
    static Fixture f; // too big for the stack
    CHECK(start_with(&f, SAMPLE));
    if (!f.ready) return;

    // Select every match inside the selection.
    press(&f, "% s");
    CHECK(f.ed.prompt_kind == PROMPT_SELECT && sel_is(&f, "0-20"));
    type(&f, "fo");
    CHECK(sel_is(&f, "0-2* 8-10 16-18")); // shown while typing
    type(&f, "o");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "0-3* 8-11 16-19"));
    // The selection is then edited like any other.
    press(&f, "c");
    type(&f, "x");
    press(&f, "esc");
    CHECK(text_is(&f, "x bar x\nBar x\n"));
    press(&f, "u");
    CHECK(text_is(&f, SAMPLE));

    // Only inside the selection: the first line here.
    press(&f, "g g x s");
    type(&f, "foo|bar");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-3* 4-7 8-11"));
    // The pattern sees each range on its own: "^" is the start of a range.
    press(&f, "s");
    type(&f, "^.");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-1* 4-5 8-9"));

    // Cancelling, and matching nothing, both leave the selection alone.
    press(&f, "% s");
    type(&f, "foo");
    press(&f, "esc");
    CHECK(sel_is(&f, "0-20") && f.ed.mode == MODE_NORMAL);
    press(&f, "s");
    type(&f, "zzz");
    CHECK(sel_is(&f, "0-20"));
    press(&f, "enter");
    CHECK(sel_is(&f, "0-20") && message_text(&f, "No match for 'zzz'"));
    press(&f, "s");
    type(&f, "[");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-20") && message_text(&f, "Invalid pattern"));
    fixture_end(&f);

    // Split at every match: what lies between is selected.
    CHECK(start_with(&f, "a, b,c\n,x"));
    if (!f.ready) return;
    press(&f, "x S");
    CHECK(f.ed.prompt_kind == PROMPT_SPLIT);
    type(&f, ",\\s*");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-1* 3-4 5-7"));
    // A separator at the very start or end leaves no empty piece behind.
    press(&f, "% S");
    type(&f, ",|x");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-1* 2-4 5-7"));
    fixture_end(&f);
}

static void test_keep_and_remove(void) {
    static Fixture f; // too big for the stack
    CHECK(start_with(&f, "one\ntwo\nthree\n"));
    if (!f.ready) return;
    press(&f, "% S");
    type(&f, "\\n");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-3* 4-7 8-13"));

    press(&f, "K");
    CHECK(f.ed.prompt_kind == PROMPT_KEEP);
    type(&f, "t");
    CHECK(sel_is(&f, "4-7* 8-13")); // shown while typing
    press(&f, "enter");
    CHECK(sel_is(&f, "4-7* 8-13"));

    press(&f, "A-K");
    CHECK(f.ed.prompt_kind == PROMPT_REMOVE);
    type(&f, "ee");
    press(&f, "enter");
    CHECK(sel_is(&f, "4-7"));

    // There is always a selection: a pattern that would leave none does
    // nothing.
    press(&f, "A-K");
    type(&f, "two");
    press(&f, "enter");
    CHECK(sel_is(&f, "4-7") && message_text(&f, "No match"));
    press(&f, "K");
    type(&f, "zzz");
    press(&f, "enter");
    CHECK(sel_is(&f, "4-7"));
    fixture_end(&f);
}

static void test_search_limits(void) {
    static Fixture f; // too big for the stack
    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    // An empty document.
    press(&f, "/");
    type(&f, "a");
    press(&f, "enter");
    CHECK(message_text(&f, "No match") && sel_is(&f, "0-0"));
    press(&f, "% s");
    type(&f, ".");
    press(&f, "enter S");
    type(&f, ".");
    press(&f, "enter *");
    CHECK(sel_is(&f, "0-0") && text_is(&f, ""));

    // A pattern that never finishes is given up on; the editor carries on.
    press(&f, "i");
    type(&f, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab");
    press(&f, "esc g h /");
    type(&f, "(a+)+$");
    CHECK(f.ed.mode == MODE_PROMPT && sel_is(&f, "0-1")); // quietly, while typing
    press(&f, "enter");
    CHECK(f.ed.message_is_error && message_text(&f, "Gave up") && sel_is(&f, "0-1"));
    press(&f, "l");
    CHECK(sel_is(&f, "1-2"));

    // A search opened from a command line that is already open (a user's
    // binding could do it) abandons the first.
    CHECK(editor_load_config_text(&f.ed, S("t"), S("[keys.prompt]\nC-f = \"search\"\n"),
                                  &(Err){0}) == CX_OK);
    press(&f, ":");
    type(&f, "q");
    press(&f, "C-f");
    CHECK(f.ed.mode == MODE_PROMPT && f.ed.prompt_kind == PROMPT_SEARCH && f.ed.prompt_len == 0);
    type(&f, "b");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "48-49") && !f.ed.quit);
    fixture_end(&f);
}

void test_search(void) {
    test_search_next_and_prev();
    test_search_preview();
    test_search_extend();
    test_search_selection();
    test_select_and_split();
    test_keep_and_remove();
    test_search_limits();
}
