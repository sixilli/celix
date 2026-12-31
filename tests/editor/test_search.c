// Searching, and reshaping the selection by pattern.
#include "editor/search.h"

#include "editor_fixture.h"

//                    0         1
//                    0123456789012345678 9
#define SAMPLE "foo bar foo\nBar foo\n" // "foo" at 0, 8 and 16; "bar" at 4, "Bar" at 12

static void test_search_next_and_prev(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, SAMPLE)) return;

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
    if (!fixture_start(&f)) return;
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
    CHECK(sel_is(&f, "200-206") && f.ed.prompt.len == 6);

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

// A literal pattern typed a key at a time finds what it would find typed at
// once, though each key's search starts where the shorter pattern's match
// began: forward, round the end, after nothing was found, and after the
// text changed under the line.
static void test_search_typed_on(void) {
    static Fixture f; // too big for the stack
    //                     0         1
    //                     0123456789012345678 9
    if (!start_with(&f, "foo fob foa\nfob foo\n")) return;
    press(&f, "/");
    type(&f, "f");
    CHECK(sel_is(&f, "4-5"));
    type(&f, "oa");
    CHECK(sel_is(&f, "8-11"));
    press(&f, "backspace");
    type(&f, "o");
    CHECK(sel_is(&f, "16-19"));
    press(&f, "esc");

    // From inside the last "foo" every match is round the end.
    cursor_at(&f, 17);
    press(&f, "/");
    type(&f, "fo");
    CHECK(sel_is(&f, "0-2"));
    type(&f, "b");
    CHECK(sel_is(&f, "4-7"));
    type(&f, "x");
    CHECK(sel_is(&f, "17-18"));
    type(&f, "y");
    CHECK(sel_is(&f, "17-18"));
    press(&f, "esc");

    // Text that comes in between keys is searched.
    cursor_at(&f, 0);
    press(&f, "/");
    type(&f, "fob");
    CHECK(sel_is(&f, "4-7"));
    {
        Transaction t = {{0}, {0}};
        TextEdit e = {2, 2, S("fobz")};
        CHECK(changeset_from_edits(f.ed.scratch, f.ed.doc->text.len, &e, 1, &t.changes) == CX_OK);
        CHECK(document_apply(f.ed.doc, &t) == CX_OK);
    }
    type(&f, "z");
    CHECK(sel_is(&f, "2-6"));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "2-6"));
    fixture_end(&f);
}

static void test_search_extend(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, SAMPLE)) return;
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
    if (!start_with(&f, "foo food foo\na.c abc a.c\n")) return;

    // "*": the selection, as a whole word where it is one.
    press(&f, "e *");
    CHECK(sel_is(&f, "0-3") && str_eq(search_last_pattern(&f.ed), S("\\bfoo\\b")) &&
          message_text(&f, "Searching for 'foo'") && !f.ed.message_is_error);
    press(&f, "n");
    CHECK(sel_is(&f, "9-12")); // not the "foo" of "food"
    // "A-*": the selection, wherever it appears.
    press(&f, "g g e A-* n");
    CHECK(sel_is(&f, "4-7"));
    // Half a word is not made whole.
    press(&f, "g g v l v *");
    CHECK(sel_is(&f, "0-2") && str_eq(search_last_pattern(&f.ed), S("\\bfo")) &&
          message_text(&f, "Searching for 'fo'"));
    press(&f, "n");
    CHECK(sel_is(&f, "4-6"));

    // What is selected is searched for as text, not as a pattern.
    press(&f, "g g j v l l v *");
    CHECK(sel_is(&f, "13-16") && str_eq(search_last_pattern(&f.ed), S("\\ba\\.c\\b")) &&
          message_text(&f, "Searching for 'a.c'"));
    press(&f, "n");
    CHECK(sel_is(&f, "21-24")); // "abc" is passed over

    // Several selections: any of them.
    press(&f, "g g e C"); // "foo", and "a.c" below it
    CHECK(sel_is(&f, "0-3 13-16*"));
    press(&f, "A-*");
    CHECK(str_eq(search_last_pattern(&f.ed), S("foo|a\\.c")) &&
          message_text(&f, "Searching for 'foo|a.c'"));
    press(&f, ", n");
    CHECK(sel_is(&f, "21-24"));
    press(&f, "n n");
    CHECK(sel_is(&f, "4-7"));

    // Plain-text formatting strips word boundaries and unescapes regex specials.
    {
        Str plain = {0};
        CHECK(search_plain_pattern(&f.check, S("\\bfoo\\b"), ' ', &plain) == CX_OK &&
              str_eq(plain, S("foo")));
        CHECK(search_plain_pattern(&f.check, S("\\ba\\.c\\b"), ' ', &plain) == CX_OK &&
              str_eq(plain, S("a.c")));
        CHECK(search_plain_pattern(&f.check, S("\\\\b\\b"), ' ', &plain) == CX_OK &&
              str_eq(plain, S("\\b")));
        CHECK(search_plain_pattern(&f.check, S("\\bfoo\\b|\\ba\\.c\\b"), ' ', &plain) == CX_OK &&
              str_eq(plain, S("foo a.c")));
        CHECK(search_plain_pattern(&f.check, S("\\bfoo\\b|\\ba\\.c\\b"), 0, &plain) == CX_OK &&
              str_eq(plain, S("foo")));
    }
    fixture_end(&f);
}

static void test_select_and_split(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, SAMPLE)) return;

    // Select every match inside the selection.
    press(&f, "% A-/");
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
    press(&f, "g g x A-/");
    type(&f, "foo|bar");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-3* 4-7 8-11"));
    // The pattern sees each range on its own: "^" is the start of a range.
    press(&f, "A-/");
    type(&f, "^.");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-1* 4-5 8-9"));

    // Cancelling, and matching nothing, both leave the selection alone.
    press(&f, "% A-/");
    type(&f, "foo");
    press(&f, "esc");
    CHECK(sel_is(&f, "0-20") && f.ed.mode == MODE_NORMAL);
    press(&f, "A-/");
    type(&f, "zzz");
    CHECK(sel_is(&f, "0-20"));
    press(&f, "enter");
    CHECK(sel_is(&f, "0-20") && message_text(&f, "No match for 'zzz'"));
    press(&f, "A-/");
    type(&f, "[");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-20") && message_text(&f, "Invalid pattern"));
    fixture_end(&f);

    // Split at every match: what lies between is selected.
    if (!start_with(&f, "a, b,c\n,x")) return;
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

    // Accepting an empty select/split/keep/remove prompt uses the '/' register.
    if (!start_with(&f, "foo bar\nbaz foo\nqux\n")) return;
    press(&f, "e * % A-/ enter");
    CHECK(sel_is(&f, "0-3* 12-15"));
    press(&f, "% S enter");
    CHECK(sel_is(&f, "3-12* 15-20"));
    press(&f, "% S");
    type(&f, "\\n");
    press(&f, "enter A-k enter");
    CHECK(sel_is(&f, "0-7* 8-15"));
    press(&f, "% S");
    type(&f, "\\n");
    press(&f, "enter A-K enter");
    CHECK(sel_is(&f, "16-19"));
    fixture_end(&f);
}

static void test_keep_and_remove(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "one\ntwo\nthree\n")) return;
    press(&f, "% S");
    type(&f, "\\n");
    press(&f, "enter");
    CHECK(sel_is(&f, "0-3* 4-7 8-13"));

    press(&f, "A-k");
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
    press(&f, "A-k");
    type(&f, "zzz");
    press(&f, "enter");
    CHECK(sel_is(&f, "4-7"));
    fixture_end(&f);
}

// `:s` as in Vim: on the lines of the selections, or of the range, the first
// match of each line or with "g" every one; one undo step; what it did said.
static void test_substitute_command(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "foo boo\nfoo\nzoo\n")) return;

    command(&f, "s/o/0/");
    CHECK(text_is(&f, "f0o boo\nfoo\nzoo\n") && message_text(&f, "1 substitution on 1 line"));
    CHECK(!f.ed.message_is_error);
    command(&f, "%s/o/0/g");
    CHECK(text_is(&f, "f00 b00\nf00\nz00\n") && message_text(&f, "7 substitutions on 3 lines"));
    press(&f, "u");
    CHECK(text_is(&f, "f0o boo\nfoo\nzoo\n"));
    press(&f, "u");
    // The lines of every selection, whatever part of them is selected.
    press(&f, "g g l v j v");
    command(&f, "'<,'>s/o/[&]/g");
    CHECK(text_is(&f, "f[o][o] b[o][o]\nf[o][o]\nzoo\n"));
    press(&f, "u");
    command(&f, "2,3s/(\\w)(o+)/\\2\\1\\n/");
    CHECK(text_is(&f, "foo boo\noof\n\nooz\n\n"));
    press(&f, "u");
    // An empty match: at each line's start, but not on the empty line
    // after the last line break; and not again just where a match ended.
    command(&f, "%s/^/# /");
    CHECK(text_is(&f, "# foo boo\n# foo\n# zoo\n") && message_text(&f, "3 substitutions"));
    press(&f, "u");
    command(&f, "3s/o*/-/g");
    CHECK(text_is(&f, "foo boo\nfoo\n-z-\n"));
    press(&f, "u");
    // The last search, when the pattern is empty; letter case by the flags.
    press(&f, "/");
    type(&f, "b");
    press(&f, "enter");
    command(&f, "s//B/");
    CHECK(text_is(&f, "foo Boo\nfoo\nzoo\n"));
    command(&f, "s/B/x/I");
    command(&f, "s/F/y/i");
    CHECK(text_is(&f, "yoo xoo\nfoo\nzoo\n"));

    // What fails changes nothing and says why.
    command(&f, "s/(/x/");
    CHECK(f.ed.message_is_error && message_text(&f, "Invalid pattern"));
    command(&f, "s/qqq/x/");
    CHECK(f.ed.message_is_error && message_text(&f, "No match for 'qqq'"));
    command(&f, "9s/o/x/");
    CHECK(f.ed.message_is_error && message_text(&f, "line 9 is past the last line, 3"));
    CHECK(text_is(&f, "yoo xoo\nfoo\nzoo\n"));
    fixture_end(&f);

    // A line break is the document's own.
    if (!start_with(&f, "a b\r\n")) return;
    command(&f, "s/ /\\n/");
    CHECK(text_is(&f, "a\r\nb\r\n"));
    fixture_end(&f);
}

static void test_search_limits(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    // An empty document.
    press(&f, "/");
    type(&f, "a");
    press(&f, "enter");
    CHECK(message_text(&f, "No match") && sel_is(&f, "0-0"));
    press(&f, "% A-/");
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
    CHECK(f.ed.mode == MODE_PROMPT && f.ed.prompt_kind == PROMPT_SEARCH && f.ed.prompt.len == 0);
    type(&f, "b");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "48-49") && !f.ed.quit);
    fixture_end(&f);
}

// `search-smart-case` and `search-wrap-around`, which `/ ? n N *` and the
// selection prompts that search share.
static void test_search_settings(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, SAMPLE)) return;

    // On by default: "bar" finds "Bar" too, and goes round the end.
    press(&f, "g g /");
    type(&f, "bar");
    press(&f, "enter n");
    CHECK(sel_is(&f, "12-15"));
    press(&f, "n");
    CHECK(sel_is(&f, "4-7") && message_text(&f, "Wrapped"));

    // Without smart case, case always counts, in the highlight too.
    command(&f, "set search-smart-case false");
    press(&f, "n");
    CHECK(sel_is(&f, "4-7") && message_text(&f, "Wrapped")); // the only "bar"
    press(&f, "g g A-/");
    type(&f, "BAR");
    press(&f, "enter");
    CHECK(f.ed.message_is_error && message_text(&f, "No match"));
    press(&f, "% A-/");
    type(&f, "bar");
    press(&f, "enter");
    CHECK(f.ed.doc->selection.len == 1 && sel_is(&f, "4-7"));
    command(&f, "toggle search-smart-case");
    CHECK(f.ed.search_smart_case);
    press(&f, "% A-/");
    type(&f, "bar");
    press(&f, "enter");
    CHECK(f.ed.doc->selection.len == 2);

    // Without wrap-around, the last match is the end of the search.
    command(&f, "set search-wrap-around false");
    press(&f, "g g /");
    type(&f, "foo");
    press(&f, "enter n");
    CHECK(sel_is(&f, "16-19"));
    press(&f, "n");
    CHECK(sel_is(&f, "16-19") && f.ed.message_is_error && message_text(&f, "No more matches"));
    press(&f, "N N");
    CHECK(sel_is(&f, "0-3") && f.ed.message[0] == 0);
    press(&f, "N");
    CHECK(sel_is(&f, "0-3") && message_text(&f, "No more matches"));
    press(&f, "? enter");
    CHECK(sel_is(&f, "0-3") && message_text(&f, "No more matches"));
    press(&f, "/ enter");
    CHECK(sel_is(&f, "8-11") && f.ed.message[0] == 0);
    fixture_end(&f);
}

// Turns the loop until every search a worker was making has come back.
static void searches_land(Fixture *f) {
    while (f->ed.search_background.running > 0) loop_turn(f->loop);
}

// Over a text of more than a megabyte, with a loop, a search typed is made
// on a worker: the key returns with what was shown, the match shows when the
// answer lands, and enter, escape, a change of the text and the editor's end
// each cope with a search that is still running.
static void test_search_background(void) {
    enum { LINES = 250000, FIRST = 4 + LINES * 5 };
    static Fixture f; // too big for the stack
    static char text[FIRST + 32];
    static const char HEAD[4] = {'n', 'e', 'e', '\n'};
    static const char LINE[5] = {'l', 'i', 'n', 'e', '\n'};
    isize i;
    memcpy(text, HEAD, sizeof HEAD);
    for (i = 0; i < LINES; i++) memcpy(text + 4 + i * 5, LINE, sizeof LINE);
    memcpy(text + FIRST, "needle one\nneedle two\n", 23);
    if (!start_with(&f, text) || !fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }

    // The key does not wait for the search; its match shows when it lands.
    press(&f, "/");
    type(&f, "needle");
    CHECK(f.ed.search_background.job && sel_is(&f, "0-1"));
    f.wakes = 0;
    searches_land(&f);
    CHECK(f.ed.mode == MODE_PROMPT && sel_is(&f, "1250004-1250010") && f.wakes > 0);
    // What is shown stays until the next answer: here, that there is none.
    type(&f, "x");
    CHECK(sel_is(&f, "1250004-1250010"));
    searches_land(&f);
    CHECK(sel_is(&f, "0-1") && f.ed.message[0] == 0);

    // Enter does not wait either: the match is there when the key returns,
    // and the worker's answer, when it comes, changes nothing.
    press(&f, "backspace");
    CHECK(f.ed.search_background.job && sel_is(&f, "0-1"));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && !f.ed.search_background.job &&
          sel_is(&f, "1250004-1250010"));
    searches_land(&f);
    CHECK(sel_is(&f, "1250004-1250010"));
    press(&f, "n");
    CHECK(sel_is(&f, "1250015-1250021"));

    // Backward from the second "needle", and a pattern; enter after the
    // answer has landed goes to it.
    press(&f, "?");
    type(&f, "ne+dle\\s");
    searches_land(&f);
    CHECK(f.ed.search_background.landed && sel_is(&f, "1250004-1250011"));
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "1250004-1250011"));

    // Leaving the line drops the search that was running.
    press(&f, "g g /");
    type(&f, "needle");
    press(&f, "esc");
    CHECK(!f.ed.search_background.job && sel_is(&f, "0-1"));
    searches_land(&f);
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "0-1"));

    // Text that comes in while a search runs is searched: the answer for
    // the text as it was is not shown.
    press(&f, "/");
    type(&f, "needle");
    {
        Transaction t = {{0}, {0}};
        TextEdit e = {4, 4, S("needle ")};
        CHECK(changeset_from_edits(f.ed.scratch, f.ed.doc->text.len, &e, 1, &t.changes) == CX_OK);
        CHECK(document_apply(f.ed.doc, &t) == CX_OK);
    }
    searches_land(&f);
    CHECK(f.ed.mode == MODE_PROMPT && sel_is(&f, "4-10"));

    // The editor ends with a search running.
    type(&f, " t");
    CHECK(f.ed.search_background.job != NULL);
    fixture_end(&f);
}

static void test_substitute_completion(void) {
    static Fixture f;
    if (!start_with(&f, "hello\n")) return;
    press(&f, ":");
    type(&f, "sub");
    press(&f, "tab");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("substitute")));
    press(&f, "enter");
    CHECK(message_text(&f, "s needs a pattern: s/pattern/replacement/flags"));
    fixture_end(&f);
}

static void test_search_center(void) {
    static Fixture f;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    int i;
    isize top_before;

    if (!fixture_start(&f)) return;
    // 10 rows of text (height 12: 10 text + 1 status + 1 message), scrolloff 0.
    editor_resize(&f.ed, 40, 12);
    command(&f, "set scrolloff 0");
    press(&f, "i");
    for (i = 0; i < 60; i++) type(&f, (i == 20 || i == 24) ? "hit\n" : "line\n");
    press(&f, "esc g g");
    CHECK(f.ed.search_center);

    // Search for "hit" from the top; pressing n/N centers the match vertically.
    press(&f, "/");
    type(&f, "hit");
    press(&f, "enter");
    CHECK(draw(&f, &g, &cursor));
    press(&f, "n"); // jumps to line 24 -> centered at top_line = 24 - 10/2 = 19
    CHECK(draw(&f, &g, &cursor));
    CHECK(rope_byte_to_line(f.ed.doc->text, selection_primary(&f.ed.doc->selection).head) == 24);
    CHECK(f.ed.view->top_line == 19);
    press(&f, "N"); // jumps back to line 20 -> centered at top_line = 20 - 10/2 = 15
    CHECK(draw(&f, &g, &cursor));
    CHECK(rope_byte_to_line(f.ed.doc->text, selection_primary(&f.ed.doc->selection).head) == 20);
    CHECK(f.ed.view->top_line == 15);

    // With search-center off, n/N leaves the viewport alone when the match is
    // already in view.
    command(&f, "set search-center false");
    CHECK(!f.ed.search_center);
    top_before = f.ed.view->top_line;
    press(&f, "n"); // line 24 is already inside rows [15, 25)
    CHECK(draw(&f, &g, &cursor));
    CHECK(rope_byte_to_line(f.ed.doc->text, selection_primary(&f.ed.doc->selection).head) == 24);
    CHECK(f.ed.view->top_line == top_before);
    press(&f, "N"); // line 20 is also inside rows [15, 25)
    CHECK(draw(&f, &g, &cursor));
    CHECK(rope_byte_to_line(f.ed.doc->text, selection_primary(&f.ed.doc->selection).head) == 20);
    CHECK(f.ed.view->top_line == top_before);
    fixture_end(&f);
}

void test_search(void) {
    test_search_background();
    test_search_settings();
    test_search_center();
    test_search_next_and_prev();
    test_search_preview();
    test_search_typed_on();
    test_search_extend();
    test_search_selection();
    test_select_and_split();
    test_keep_and_remove();
    test_substitute_command();
    test_substitute_completion();
    test_search_limits();
}
