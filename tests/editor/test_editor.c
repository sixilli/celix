// The editor driven end to end: typing, movement, editing, the screen, the
// command line, and files.
#include "editor/editor.h"

#include "core/str.h"
#include "platform/file.h"

#include "editor_fixture.h"

#define EDITOR_FILE "celix_test_editor.tmp"

// ---------------------------------------------------------------------------

static void test_typing_and_undo(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;

    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "") && sel_is(&f, "0-0"));
    CHECK(!document_is_modified(f.ed.doc));

    press(&f, "i");
    CHECK(f.ed.mode == MODE_INSERT);
    type(&f, "hello world");
    CHECK(text_is(&f, "hello world") && sel_is(&f, "11-11"));
    CHECK(document_is_modified(f.ed.doc));
    press(&f, "backspace backspace");
    CHECK(text_is(&f, "hello wor") && sel_is(&f, "9-9"));
    type(&f, "ld");
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && text_is(&f, "hello world") && sel_is(&f, "11-11"));

    // Everything typed in one stay in insert mode is one undo step.
    press(&f, "u");
    CHECK(text_is(&f, "") && sel_is(&f, "0-0"));
    press(&f, "u");
    CHECK(text_is(&f, "") && strstr(f.ed.message, "oldest") != NULL);
    press(&f, "U");
    CHECK(text_is(&f, "hello world") && sel_is(&f, "11-11"));
    press(&f, "U");
    CHECK(strstr(f.ed.message, "newest") != NULL);

    // Keys that are bound to nothing do nothing, in any mode.
    press(&f, "z Z C-y f9 g z");
    CHECK(text_is(&f, "hello world") && f.ed.mode == MODE_NORMAL && f.ed.key_state == 0);
    press(&f, "i C-y A-x f9");
    CHECK(text_is(&f, "hello world"));
    press(&f, "esc");

    // Non-ASCII typing and deleting by whole characters.
    press(&f, "g g i");
    CHECK(sel_is(&f, "0-0"));
    editor_handle_key(&f.ed, key_new(0xE9, 0));    // e acute
    editor_handle_key(&f.ed, key_new(0x1F600, 0)); // an emoji
    CHECK(text_is(&f, "\xC3\xA9\xF0\x9F\x98\x80hello world") && sel_is(&f, "6-6"));
    press(&f, "backspace");
    CHECK(text_is(&f, "\xC3\xA9hello world") && sel_is(&f, "2-2"));
    press(&f, "left del del");
    CHECK(text_is(&f, "ello world") && sel_is(&f, "0-0"));
    press(&f, "esc");

    // A command that fails part of the way through still makes an undo
    // step of what it did, rather than sharing one with the next command.
    CHECK(load_config(&f, "[keys.normal]\nZ = [\"delete_selection\", \":open\"]\n"));
    press(&f, "g g Z");
    CHECK(text_is(&f, "llo world") && message_text(&f, "open needs a file name"));
    press(&f, "d u");
    CHECK(text_is(&f, "llo world"));

    fixture_end(&f);
}

static void test_movement(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;

    press(&f, "i");
    type(&f, "hello world\nsecond line\n");
    press(&f, "esc");
    CHECK(sel_is(&f, "24-24")); // at the very end, where there is no character

    // Characters, with and without a count.
    press(&f, "g g");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "l");
    CHECK(sel_is(&f, "1-2"));
    press(&f, "3 l");
    CHECK(sel_is(&f, "4-5"));
    press(&f, "h");
    CHECK(sel_is(&f, "3-4"));
    press(&f, "9 9 h");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "right right left");
    CHECK(sel_is(&f, "1-2"));

    // Lines, keeping the column, and remembering it across a shorter line.
    press(&f, "g g 3 l j");
    CHECK(sel_is(&f, "15-16"));
    press(&f, "k");
    CHECK(sel_is(&f, "3-4"));
    press(&f, "g l");
    CHECK(sel_is(&f, "10-11")); // the last character, not the line break
    press(&f, "j j k k");       // down to the empty last line and back
    CHECK(sel_is(&f, "10-11"));
    press(&f, "g h");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "g e");
    CHECK(sel_is(&f, "24-24"));
    press(&f, "2 g g");
    CHECK(sel_is(&f, "12-13")); // line 2
    press(&f, "home end");
    CHECK(sel_is(&f, "22-23"));

    // Words: each press selects the next word; repeating walks onward.
    press(&f, "g g w");
    CHECK(sel_is(&f, "0-6"));
    press(&f, "w");
    CHECK(sel_is(&f, "6-11")); // up to the end of the line, not through it
    press(&f, "w");
    CHECK(sel_is(&f, "12-19")); // and on from the start of the next
    press(&f, "b b");
    CHECK(sel_is(&f, "11-6")); // back over the line break the same way
    press(&f, "g g e");
    CHECK(sel_is(&f, "0-5"));
    press(&f, "e");
    CHECK(sel_is(&f, "5-11"));
    press(&f, "g g g l b");
    CHECK(sel_is(&f, "11-6")); // "world", backwards
    press(&f, "b");
    CHECK(sel_is(&f, "6-0"));
    press(&f, "g g 2 w");
    CHECK(sel_is(&f, "6-11")); // a count repeats the step

    // Select mode extends instead of moving.
    press(&f, "g g v l l");
    CHECK(f.ed.mode == MODE_SELECT && sel_is(&f, "0-3"));
    press(&f, "w");
    CHECK(sel_is(&f, "0-6"));
    press(&f, "esc g g 3 l v l l");
    CHECK(sel_is(&f, "3-6"));
    press(&f, "h h h h"); // back across the anchor: the selection turns round
    CHECK(sel_is(&f, "4-1"));
    press(&f, "l l");
    CHECK(sel_is(&f, "3-4"));
    press(&f, "j");
    CHECK(sel_is(&f, "3-16"));
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && sel_is(&f, "3-16"));

    // Reshaping the selection.
    press(&f, "A-;");
    CHECK(sel_is(&f, "16-3"));
    press(&f, ";");
    CHECK(sel_is(&f, "3-4"));
    press(&f, "x");
    CHECK(sel_is(&f, "0-12"));
    press(&f, "x");
    CHECK(sel_is(&f, "0-24"));
    press(&f, "g g %");
    CHECK(sel_is(&f, "0-24"));

    CHECK(text_is(&f, "hello world\nsecond line\n")); // none of that edited anything
    fixture_end(&f);
}

static void test_editing(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;

    press(&f, "i");
    type(&f, "foo bar baz");
    press(&f, "esc g g");

    // Delete what is selected; undo brings back the text and the selection.
    press(&f, "w d");
    CHECK(text_is(&f, "bar baz") && sel_is(&f, "0-1"));
    press(&f, "u");
    CHECK(text_is(&f, "foo bar baz") && sel_is(&f, "0-4"));

    // Change: delete and type, as one undo step.
    press(&f, "c");
    CHECK(f.ed.mode == MODE_INSERT && text_is(&f, "bar baz") && sel_is(&f, "0-0"));
    type(&f, "qux ");
    press(&f, "esc");
    CHECK(text_is(&f, "qux bar baz") && sel_is(&f, "4-5"));
    press(&f, "u");
    CHECK(text_is(&f, "foo bar baz"));
    press(&f, "U");
    CHECK(text_is(&f, "qux bar baz"));

    // Insert before, append after, and at the ends of the line.
    press(&f, "g g w i");
    CHECK(sel_is(&f, "0-0"));
    type(&f, "<");
    press(&f, "esc g g l w a"); // from "q": select "ux ", append after it
    type(&f, ">");
    press(&f, "esc");
    CHECK(text_is(&f, "<qux >bar baz"));
    press(&f, "I");
    type(&f, "[");
    press(&f, "esc A");
    type(&f, "]");
    press(&f, "esc");
    CHECK(text_is(&f, "[<qux >bar baz]"));

    // Open a line below and above.
    press(&f, "o");
    type(&f, "below");
    press(&f, "esc O");
    type(&f, "above");
    press(&f, "esc");
    CHECK(text_is(&f, "[<qux >bar baz]\nabove\nbelow"));
    press(&f, "g g O");
    type(&f, "top");
    press(&f, "esc");
    CHECK(text_is(&f, "top\n[<qux >bar baz]\nabove\nbelow"));

    // Deleting whole lines.
    press(&f, "g g x d");
    CHECK(text_is(&f, "[<qux >bar baz]\nabove\nbelow"));
    press(&f, "x x d");
    CHECK(text_is(&f, "below"));
    press(&f, "% d");
    CHECK(text_is(&f, "") && sel_is(&f, "0-0"));
    press(&f, "d d"); // nothing left to delete
    CHECK(text_is(&f, ""));

    // Paste arrives as text, whatever it contains.
    press(&f, "i");
    editor_handle_paste(&f.ed, S("pasted\ttext\n\x1B[A"));
    CHECK(text_is(&f, "pasted\ttext\n\x1B[A") && f.ed.mode == MODE_INSERT);
    press(&f, "esc");

    fixture_end(&f);
}

static void test_paste(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!fixture_start(&f)) return;

    // Terminals send a line break in a paste as a carriage return.
    press(&f, "i");
    editor_handle_paste(&f.ed, S("a\rb\r\nc"));
    CHECK(text_is(&f, "a\nb\nc"));
    press(&f, "esc % d");

    // A paste comes in pieces, cut wherever the reads were, here through
    // the middle of an "é". It is still one edit, in order, and one undo
    // step.
    press(&f, "i");
    type(&f, "xy");
    press(&f, "esc g h");
    editor_paste_piece(&f.ed, S("A\xC3"), false);
    editor_paste_piece(&f.ed, S("\xA9" "B"), false);
    editor_paste_piece(&f.ed, S("CD"), false);
    CHECK(text_is(&f, "xy"));
    editor_paste_piece(&f.ed, (Str){0}, true);
    CHECK(text_is(&f, "xA\xC3\xA9" "BCDy"));
    press(&f, "u");
    CHECK(text_is(&f, "xy"));

    // On the command line it stops at the first line break of the whole
    // paste, not of each piece.
    press(&f, ":");
    editor_paste_piece(&f.ed, S("w so"), false);
    editor_paste_piece(&f.ed, S("me\nrm"), false);
    editor_paste_piece(&f.ed, S(" -rf"), true);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":w some"));
    press(&f, "esc");

    // A paste longer than the editor takes in is refused whole, and says so.
    {
        Arena big = {0};
        u8 *bytes;
        CHECK(arena_init(&big, EDITOR_PASTE_MAX + KB(64)) == CX_OK);
        bytes = arena_push(&big, EDITOR_PASTE_MAX, 1);
        CHECK(bytes != NULL);
        if (bytes) {
            memset(bytes, 'z', EDITOR_PASTE_MAX);
            editor_paste_piece(&f.ed, S("a"), false);
            editor_paste_piece(&f.ed, (Str){bytes, (isize)EDITOR_PASTE_MAX}, true);
            CHECK(text_is(&f, "xy") && message_text(&f, "Paste not inserted"));
        }
        arena_destroy(&big);
    }
    // And the next is taken in as usual.
    editor_paste_piece(&f.ed, S("q"), true);
    CHECK(text_is(&f, "xqy"));

    fixture_end(&f);
}

static void test_multiple_cursors(void) {
    static Fixture f; // too big for the stack
    Range ranges[3] = {{0, 1}, {4, 5}, {8, 9}};
    if (!fixture_start(&f)) return;

    press(&f, "i");
    type(&f, "aaa\nbbb\nccc\n");
    press(&f, "esc");
    CHECK(editor_select(&f.ed, ranges, 3, 1) == CX_OK);
    CHECK(sel_is(&f, "0-1 4-5* 8-9"));

    // Every command applies to every cursor.
    press(&f, "l");
    CHECK(sel_is(&f, "1-2 5-6* 9-10"));
    press(&f, "i");
    type(&f, "X");
    CHECK(text_is(&f, "aXaa\nbXbb\ncXcc\n") && sel_is(&f, "2-2 7-7* 12-12"));
    press(&f, "backspace");
    CHECK(text_is(&f, "aaa\nbbb\nccc\n") && sel_is(&f, "1-1 5-5* 9-9"));
    type(&f, "--");
    press(&f, "esc");
    CHECK(text_is(&f, "a--aa\nb--bb\nc--cc\n"));
    press(&f, "u");
    CHECK(text_is(&f, "aaa\nbbb\nccc\n")); // one step, though it touched three places

    // Cursors that run into each other merge.
    press(&f, "g h");
    CHECK(sel_is(&f, "0-1 4-5* 8-9"));
    press(&f, "g g");
    CHECK(sel_is(&f, "0-1"));

    CHECK(editor_select(&f.ed, ranges, 3, 2) == CX_OK);
    press(&f, "x d");
    CHECK(text_is(&f, ""));
    press(&f, "u");
    CHECK(sel_is(&f, "0-4 4-8 8-12*"));
    press(&f, ",");
    CHECK(sel_is(&f, "8-12"));

    fixture_end(&f);
}

static void test_screen(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    i32 cx = -1, cy = -1;
    int i;
    if (!fixture_start(&f)) return;

    // An empty document.
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1"));
    CHECK(row_is(&g, 1, "~"));
    CHECK(row_is(&g, 6, " NOR  [scratch]           1:1"));
    CHECK(row_is(&g, 7, ""));
    // Outside insert mode the cursor is a styled cell, here at the end of
    // the text, and the terminal's own cursor is not shown.
    CHECK(!cursor.visible);
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 5 && cy == 0);

    press(&f, "i");
    type(&f, "one\ttab\n\xE6\x97\xA5\xE6\x9C\xAC wide");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 one tab"));
    CHECK(row_is(&g, 1, "   2 \xE6\x97\xA5\xE6\x9C\xAC wide"));
    CHECK(row_is(&g, 6, " INS  [scratch] [+]      2:10"));
    // In insert mode the terminal's cursor marks the place; no cell is styled.
    CHECK(cursor.visible && cursor.x == 14 && cursor.y == 1);
    CHECK(style_eq(grid_cell(&g, 14, 1)->style, f.ed.theme.text));
    CHECK(style_eq(grid_cell(&g, 3, 1)->style, f.ed.theme.line_number_current));
    CHECK(style_eq(grid_cell(&g, 3, 0)->style, f.ed.theme.line_number));

    // Selections and the cursor character are styled; a pending key sequence
    // and a count show in the status line.
    press(&f, "esc g g w");
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_eq(grid_cell(&g, 5, 0)->style, f.ed.theme.selection));  // "o"
    CHECK(style_eq(grid_cell(&g, 7, 0)->style, f.ed.theme.selection));  // "e"
    CHECK(style_eq(grid_cell(&g, 8, 0)->style, f.ed.theme.cursor));     // the tab, cursor on it
    CHECK(style_eq(grid_cell(&g, 9, 0)->style, f.ed.theme.text));       // "t"
    CHECK(!cursor.visible && find_cursor(&f, &g, &cx, &cy) && cx == 8 && cy == 0);
    press(&f, "4 g");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 6, " NOR  [scratch] [+]  4 g  1:4"));
    press(&f, "esc");

    // A cursor on a wide character covers both of its cells.
    press(&f, "g e");
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_eq(grid_cell(&g, 5, 1)->style, f.ed.theme.cursor));
    CHECK(grid_cell(&g, 5, 1)->width == 2 && grid_cell(&g, 6, 1)->width == 0);
    CHECK(style_eq(grid_cell(&g, 7, 1)->style, f.ed.theme.text));

    // A message, and its disappearance on the next key.
    press(&f, "u u u u");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 7, "Already at the oldest change"));
    press(&f, "l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 7, ""));

    // Scrolling: the view follows the cursor, moving no more than it must.
    press(&f, "i");
    for (i = 0; i < 30; i++) type(&f, "line\n");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor));
    CHECK(f.ed.view->top_line == 25);                 // 31 lines, 6 rows of text
    CHECK(row_is(&g, 0, "  26 line"));
    CHECK(row_is(&g, 5, "  31"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cy == 5);
    press(&f, "k k");
    CHECK(draw(&f, &g, &cursor));
    CHECK(f.ed.view->top_line == 25 && find_cursor(&f, &g, &cx, &cy) && cy == 3); // still on screen: no scroll
    press(&f, "g g");
    CHECK(draw(&f, &g, &cursor));
    CHECK(f.ed.view->top_line == 0 && find_cursor(&f, &g, &cx, &cy) && cy == 0);
    press(&f, "7 j");
    CHECK(draw(&f, &g, &cursor));
    // Scrolled before the bottom row is reached: two lines are kept below.
    CHECK(f.ed.view->top_line == 4 && find_cursor(&f, &g, &cx, &cy) && cy == 3);

    // A line longer than the screen scrolls sideways to keep the cursor in.
    press(&f, "g g O");
    type(&f, "0123456789abcdefghijklmnopqrstuvwxyz");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor));
    CHECK(f.ed.view->left_column == 12); // the cursor is on the line break, one past the "z"
    CHECK(row_is(&g, 0, "   1 cdefghijklmnopqrstuvwxyz"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 29);
    press(&f, "g h");
    CHECK(draw(&f, &g, &cursor));
    CHECK(f.ed.view->left_column == 0 && row_is(&g, 0, "   1 0123456789abcdefghijklmno"));

    // A screen too small for the status lines still draws.
    editor_resize(&f.ed, 6, 2);
    CHECK(draw(&f, &g, &cursor));
    editor_resize(&f.ed, 1, 1);
    CHECK(draw(&f, &g, &cursor));
    // A grid of the wrong size is refused rather than overrun.
    editor_resize(&f.ed, 30, 8);
    CHECK(editor_render(&f.ed, &g, &cursor) == CX_ERR_INVALID_ARG);

    fixture_end(&f);
}

static void test_command_line(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!fixture_start(&f)) return;

    // Typing on the command line: shown at the bottom with a bar cursor,
    // and none of it reaches the text.
    press(&f, ":");
    CHECK(f.ed.mode == MODE_PROMPT);
    type(&f, "hello w");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 7, ":hello w"));
    CHECK(row_is(&g, 6, " CMD  [scratch]           1:1"));
    CHECK(cursor.visible && cursor.x == 8 && cursor.y == 7);
    CHECK(text_is(&f, ""));
    // Keys that are commands in normal mode are text here, counts included.
    type(&f, "3dj");
    CHECK(f.ed.prompt_len == 10 && text_is(&f, ""));

    // Editing the line.
    press(&f, "backspace backspace backspace backspace");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":hello"));
    press(&f, "C-u");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":"));
    type(&f, "\xC3\xA9\xE6\x97\xA5");
    CHECK(draw(&f, &g, &cursor) && cursor.x == 4); // one narrow, one wide
    press(&f, "backspace");
    CHECK(f.ed.prompt_len == 2);
    press(&f, "backspace");
    CHECK(f.ed.prompt_len == 0 && f.ed.mode == MODE_PROMPT);
    // Backspace on an empty line leaves the command line.
    press(&f, "backspace");
    CHECK(f.ed.mode == MODE_NORMAL);

    // Escape cancels without running anything.
    press(&f, ":");
    type(&f, "q");
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_NORMAL && !f.ed.quit);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ""));

    // An empty line does nothing; an unknown command says so.
    command(&f, "");
    CHECK(f.ed.message[0] == 0 && f.ed.mode == MODE_NORMAL);
    command(&f, "frobnicate now");
    CHECK(f.ed.message_is_error && strstr(f.ed.message, "no such command: 'frobnicate'") != NULL);

    // A paste on the command line is typed text, up to the first line break.
    press(&f, ":");
    editor_handle_paste(&f.ed, S("w some file\nrm -rf"));
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":w some file"));
    press(&f, "esc");

    // The command line returns to the mode it was entered from.
    press(&f, "v :");
    press(&f, "esc");
    CHECK(f.ed.mode == MODE_SELECT);
    press(&f, "esc");

    // A line longer than the command line can hold is cut off, not overrun,
    // and the user is told.
    press(&f, ":");
    {
        int i;
        for (i = 0; i < EDITOR_PROMPT_MAX + 50; i++) editor_handle_key(&f.ed, key_new('a', 0));
    }
    CHECK(f.ed.prompt_len == EDITOR_PROMPT_MAX);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 7, "Line full"));
    press(&f, "esc");

    fixture_end(&f);
}

static void test_files_and_quit(void) {
    static Fixture f; // too big for the stack
    Err err = {0};
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(EDITOR_FILE));
    test_remove_file(&f.check, S(EDITOR_FILE "2"));

    // Saving with no file name fails with a message, and the editor carries on.
    press(&f, "i x esc");
    command(&f, "w");
    CHECK(f.ed.message_is_error && strstr(f.ed.message, "no file name") != NULL);
    press(&f, "u");

    // A new file.
    CHECK(editor_open(&f.ed, S(EDITOR_FILE), &err) == CX_OK);
    CHECK(strstr(f.ed.message, "New file") != NULL && text_is(&f, ""));
    press(&f, "i");
    type(&f, "saved text\n");
    press(&f, "esc");
    command(&f, "w");
    CHECK(!f.ed.message_is_error && strstr(f.ed.message, "Wrote 11 bytes") != NULL);
    CHECK(!document_is_modified(f.ed.doc));
    CHECK(test_file_is(&f.check, S(EDITOR_FILE), S("saved text\n")));

    // :q refuses while there are unsaved changes; :q! does not.
    press(&f, "g e i");
    type(&f, "more");
    press(&f, "esc");
    command(&f, "q");
    CHECK(!f.ed.quit && f.ed.message_is_error && strstr(f.ed.message, "Unsaved") != NULL);
    command(&f, "quit");
    CHECK(!f.ed.quit);
    command(&f, "q!");
    CHECK(f.ed.quit);

    // With nothing unsaved :q quits at once; :wq and :x save first.
    f.ed.quit = false;
    command(&f, "wq");
    CHECK(f.ed.quit && !document_is_modified(f.ed.doc));
    f.ed.quit = false;
    command(&f, "q");
    CHECK(f.ed.quit);
    f.ed.quit = false;
    press(&f, "g g i # esc");
    command(&f, "x");
    CHECK(f.ed.quit);
    CHECK(test_file_is(&f.check, S(EDITOR_FILE), S("#saved text\nmore")));

    // :w with a name saves there and makes it the document's file.
    f.ed.quit = false;
    command(&f, "write " EDITOR_FILE "2");
    CHECK(str_eq(f.ed.doc->path, S(EDITOR_FILE "2")) && !document_is_modified(f.ed.doc));
    CHECK(test_file_is(&f.check, S(EDITOR_FILE "2"), S("#saved text\nmore")));
    // A save that fails leaves the editor running, even for :wq.
    command(&f, "wq no_such_directory_celix/file.txt");
    CHECK(!f.ed.quit && f.ed.message_is_error);
    // ... unless leaving regardless was asked for.
    command(&f, "wq! no_such_directory_celix/other.txt");
    CHECK(f.ed.quit);
    fixture_end(&f);

    // Opening the file that was written.
    if (!fixture_start(&f)) return;
    CHECK(editor_go_to_file(&f.ed, S(EDITOR_FILE)) == CX_OK);
    CHECK(text_is(&f, "#saved text\nmore") && !document_is_modified(f.ed.doc));
    CHECK(sel_is(&f, "0-0"));
    press(&f, "l");
    CHECK(sel_is(&f, "1-2"));
    CHECK(file_remove(&f.check, S(EDITOR_FILE)) == CX_OK);
    CHECK(file_remove(&f.check, S(EDITOR_FILE "2")) == CX_OK);
    fixture_end(&f);
}

// A full undo history: editing goes on, and the user is told once that the
// older steps have gone. The buffer's document is replaced by one with a
// small history, standing in for one that has filled a gigabyte.
static void test_full_history(void) {
    static Fixture f; // too big for the stack
    isize steps;
    bool ok = true;
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(EDITOR_FILE));
    document_destroy(f.ed.doc);
    CHECK(document_init(f.ed.doc, &f.ed.ropes, KB(64), f.ed.now_ms) == CX_OK);
    CHECK(document_set_path(f.ed.doc, S(EDITOR_FILE)) == CX_OK);

    for (steps = 0; ok && steps < 100000 && f.ed.doc->history_drops == 0; steps++) {
        press(&f, "i a esc");
        ok = !f.ed.message_is_error;
    }
    CHECK(ok && f.ed.doc->history_drops == 1 && message_text(&f, "older undo steps"));
    press(&f, "i b esc");
    CHECK(f.ed.message[0] == 0 && f.ed.doc->text.len == steps + 1);
    press(&f, "u u");
    CHECK(f.ed.doc->text.len == steps - 1);
    press(&f, "u");
    CHECK(message_text(&f, "oldest") && document_is_modified(f.ed.doc));
    press(&f, "U U");
    command(&f, "w");
    CHECK(!f.ed.message_is_error && !document_is_modified(f.ed.doc));
    CHECK(file_remove(&f.check, S(EDITOR_FILE)) == CX_OK);
    fixture_end(&f);
}

// The default keymap names only commands that exist, and every command has
// documentation. (editor_init has already bound the table without error.)
static void test_command_table(void) {
    isize i, j;
    int ok = 1;
    for (i = 0; i < command_count(); i++) {
        const Command *c = command_at(i);
        if (!c->name || !c->fn || !c->doc || c->doc[0] == 0) {
            ok = 0;
            continue;
        }
        if (command_find(str_from_cstr(c->name)) != i) ok = 0; // unique
        for (j = 0; c->name[j]; j++) {
            if (!((c->name[j] >= 'a' && c->name[j] <= 'z') || c->name[j] == '_')) ok = 0;
        }
    }
    CHECK(ok);
    CHECK(command_find(S("no_such_command")) == -1);
    for (i = 0; i < default_binding_count(); i++) {
        const DefaultBinding *b = default_binding_at(i);
        if (command_find(str_from_cstr(b->command)) < 0) ok = 0;
        if (b->modes == 0 || b->modes >= (1U << MODE_COUNT)) ok = 0;
    }
    CHECK(ok);
}

void test_editor(void) {
    test_command_table();
    test_typing_and_undo();
    test_movement();
    test_editing();
    test_paste();
    test_multiple_cursors();
    test_screen();
    test_command_line();
    test_files_and_quit();
    test_full_history();
    test_editor_commands();
}
