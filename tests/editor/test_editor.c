// The editor driven end to end: typing, movement, editing, the screen, the
// command line, and files.
#include "editor/editor.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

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
    press(&f, "j j");           // not onto the empty line after the final line break
    CHECK(sel_is(&f, "22-23"));
    command(&f, "set soft-wrap true"); // nor by rows
    press(&f, "j");
    CHECK(sel_is(&f, "22-23"));
    command(&f, "set soft-wrap false");
    press(&f, "k");
    CHECK(sel_is(&f, "10-11"));
    press(&f, "g h");
    CHECK(sel_is(&f, "0-1"));
    press(&f, "g e");
    CHECK(sel_is(&f, "12-13")); // the last line that holds anything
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
    press(&f, "v"); // leaves select mode, keeping the selection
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
    // step. Outside insert mode it goes before the selection.
    press(&f, "i");
    type(&f, "xy");
    press(&f, "esc g h");
    editor_paste_piece(&f.ed, S("A\xC3"), false);
    editor_paste_piece(&f.ed, S("\xA9" "B"), false);
    editor_paste_piece(&f.ed, S("CD"), false);
    CHECK(text_is(&f, "xy"));
    editor_paste_piece(&f.ed, (Str){0}, true);
    CHECK(text_is(&f, "A\xC3\xA9" "BCDxy") && sel_is(&f, "0-6"));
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
    CHECK(text_is(&f, "qxy"));

    fixture_end(&f);
}

static void test_multiple_cursors(void) {
    static Fixture f; // too big for the stack
    Range ranges[3] = {range_new(0, 1), range_new(4, 5), range_new(8, 9)};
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

    // Each cursor keeps its own column across a shorter line.
    if (!start_with(&f, "abcdef\nx\nabcdef\nx\nabcdef\n")) return;
    ranges[0] = range_new(5, 6);
    ranges[1] = range_new(14, 15);
    CHECK(editor_select(&f.ed, ranges, 2, 0) == CX_OK);
    press(&f, "j j");
    CHECK(sel_is(&f, "14-15* 23-24"));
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
    CHECK(row_is(&g, 6, " NOR  [scratch]         1:1/1"));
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
    CHECK(row_is(&g, 6, " INS  [scratch] [+]    2:10/2"));
    // In insert mode the terminal's cursor marks the place; no cell is styled.
    CHECK(cursor.visible && cursor.x == 14 && cursor.y == 1);
    CHECK(style_eq(grid_cell(&g, 14, 1)->style, f.ed.theme.text));
    CHECK(style_eq(grid_cell(&g, 3, 1)->style, f.ed.theme.line_number_current));
    CHECK(style_eq(grid_cell(&g, 3, 0)->style, f.ed.theme.line_number));

    // Selections and the cursor character are styled; a pending key sequence
    // and a count show in the status line.
    press(&f, "esc g g w");
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_eq(grid_cell(&g, 5, 0)->style,
                   style_over(f.ed.theme.text, f.ed.theme.selection))); // "o"
    CHECK(style_eq(grid_cell(&g, 7, 0)->style,
                   style_over(f.ed.theme.text, f.ed.theme.selection))); // "e"
    CHECK(style_eq(grid_cell(&g, 8, 0)->style, f.ed.theme.cursor));     // the tab, cursor on it
    CHECK(style_eq(grid_cell(&g, 9, 0)->style, f.ed.theme.text));       // "t"
    CHECK(!cursor.visible && find_cursor(&f, &g, &cx, &cy) && cx == 8 && cy == 0);
    press(&f, "4 g");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 6, " NOR  \xE2\x80\xA6" "cratch] [+] 4 g  1:4/2"));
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
    CHECK(row_is(&g, 0, "   5 line"));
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
    CHECK(row_is(&g, 0, "   1<cdefghijklmnopqrstuvwxyz"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 29);
    press(&f, "g h");
    CHECK(draw(&f, &g, &cursor));
    CHECK(f.ed.view->left_column == 0 && row_is(&g, 0, "   1 0123456789abcdefghijklmn>"));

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
    CHECK(row_is(&g, 6, " CMD  [scratch]         1:1/1"));
    CHECK(cursor.visible && cursor.x == 8 && cursor.y == 7);
    CHECK(text_is(&f, ""));
    // Keys that are commands in normal mode are text here, counts included.
    type(&f, "3dj");
    CHECK(f.ed.prompt.len == 10 && text_is(&f, ""));

    // Editing the line.
    press(&f, "backspace backspace backspace backspace");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":hello"));
    press(&f, "C-u");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":"));
    type(&f, "\xC3\xA9\xE6\x97\xA5");
    CHECK(draw(&f, &g, &cursor) && cursor.x == 4); // one narrow, one wide
    press(&f, "backspace");
    CHECK(f.ed.prompt.len == 2);
    press(&f, "backspace");
    CHECK(f.ed.prompt.len == 0 && f.ed.mode == MODE_PROMPT);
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
    CHECK(f.ed.prompt.len == EDITOR_PROMPT_MAX);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 7, "Line full"));
    press(&f, "esc");

    fixture_end(&f);
}

// The command line has a cursor, moved and edited by character and by
// word, and shows the part of a long line around it.
static void test_command_line_cursor(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!fixture_start(&f)) return;

    // Typing, pasting and backspace act at the cursor, which is drawn there.
    press(&f, ":");
    type(&f, "w x");
    press(&f, "left left");
    type(&f, "a");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("wa x")));
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":wa x") && cursor.x == 3 && cursor.y == 7);
    press(&f, "home C-f del");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("w x")) && f.ed.prompt.cursor == 1);
    press(&f, "end C-b C-b backspace backspace");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S(" x")) && f.ed.mode == MODE_PROMPT);
    press(&f, "right C-d");
    editor_handle_paste(&f.ed, S("y\nz"));
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S(" y")));

    // Deleting a word back, and to the end.
    press(&f, "C-e");
    type(&f, " foo/bar");
    press(&f, "C-w");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S(" y foo/")));
    press(&f, "A-backspace A-backspace");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S(" y ")));
    press(&f, "C-a C-k");
    CHECK(f.ed.prompt.len == 0 && f.ed.mode == MODE_PROMPT);

    // Wider than the row: the tail with the cursor at the end, the start
    // with it at the start.
    type(&f, "abcdefghijklmnopqrstuvwxyz0123456789ABCD");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":mnopqrstuvwxyz0123456789ABCD"));
    CHECK(cursor.x == 29);
    press(&f, "home");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, ":abcdefghijklmnopqrstuvwxyz012"));
    CHECK(cursor.x == 1);
    press(&f, "esc");

    fixture_end(&f);
}

static bool prompt_is(Fixture *f, const char *want) {
    bool ok = str_eq(line_edit_text(&f->ed.prompt), str_from_cstr(want));
    if (!ok) {
        fprintf(stderr, "  command line is \"%.*s\"\n", (int)f->ed.prompt.len,
                (const char *)f->ed.prompt.buf);
    }
    return ok;
}

// What was entered on the command line is recalled with up and down, from
// one history for typed commands and one for patterns; the last command
// line run is register ":". C-r inserts a register into the line.
static void test_command_line_history(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "one two one\n")) return;

    command(&f, "w");
    press(&f, ": up");
    CHECK(prompt_is(&f, "w"));
    press(&f, "esc");

    // Older and newer, a repeat kept once, and the line being typed kept.
    command(&f, "goto 1");
    command(&f, "goto 1");
    command(&f, "frob");
    press(&f, ":");
    type(&f, "dra");
    press(&f, "up");
    CHECK(prompt_is(&f, "frob"));
    press(&f, "C-p up up");
    CHECK(prompt_is(&f, "w"));
    press(&f, "down C-n");
    CHECK(prompt_is(&f, "frob"));
    press(&f, "down down");
    CHECK(prompt_is(&f, "dra") && f.ed.prompt.cursor == 3);
    press(&f, "esc");

    // Patterns have their own history, and a recalled one is previewed.
    press(&f, "/");
    type(&f, "two");
    press(&f, "enter g g ? up");
    CHECK(prompt_is(&f, "two") && sel_is(&f, "4-7"));
    press(&f, "up esc");
    CHECK(sel_is(&f, "0-1"));

    // Register ":" is read like the other read-only ones.
    press(&f, "i C-r : esc");
    CHECK(text_is(&f, "frobone two one\n"));
    press(&f, "\" : y");
    CHECK(message_text(&f, "cannot be written to"));

    // C-r inserts the first value at the cursor, as far as a line break,
    // and a pattern so inserted is previewed.
    press(&f, "u x y :");
    type(&f, "ab");
    press(&f, "left C-r \"");
    CHECK(prompt_is(&f, "aone two oneb"));
    press(&f, "esc / t w o enter y g g / C-r \"");
    CHECK(prompt_is(&f, "two") && sel_is(&f, "4-7"));
    press(&f, "esc");

    fixture_end(&f);
}

#define COMPLETE_DIR "celix_complete.tmp"

// Tab completes a typed command's name, and the file name of the commands
// that take one, cycling through the candidates; the doc string of the
// command named is shown while the line is typed.
static void test_command_line_completion(void) {
    static Fixture f; // too big for the stack
    Str alps = S(COMPLETE_DIR "/alps");
    Arena *a;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!fixture_start(&f)) return;
    a = &f.check;

    // Names in order, round and back to the word as typed, either way.
    press(&f, ":");
    type(&f, "wri");
    press(&f, "tab");
    CHECK(prompt_is(&f, "write") && message_text(&f, "1 of"));
    press(&f, "tab");
    CHECK(prompt_is(&f, "write!"));
    press(&f, "S-tab S-tab");
    CHECK(prompt_is(&f, "wri"));
    press(&f, "esc : b c o ! tab");
    CHECK(prompt_is(&f, "bco!") && f.ed.message[0] == 0);
    press(&f, "esc");

    // The mode of :bind, and the command after "->".
    press(&f, ":");
    type(&f, "bind snip");
    press(&f, "tab");
    CHECK(prompt_is(&f, "bind snippet"));
    type(&f, " Q -> wonl");
    press(&f, "tab");
    CHECK(prompt_is(&f, "bind snippet Q -> wonly"));
    press(&f, "esc");

    // File names, for the commands that take one. What a failed run left
    // behind goes first.
    test_remove_file(a, S(COMPLETE_DIR "/alpha.txt"));
    test_remove_file(a, S(COMPLETE_DIR "/.hidden"));
    if (dir_exists(a, alps)) CHECK(dir_remove(a, alps) == CX_OK);
    if (dir_exists(a, S(COMPLETE_DIR))) CHECK(dir_remove(a, S(COMPLETE_DIR)) == CX_OK);
    CHECK(dir_create(a, S(COMPLETE_DIR)) == CX_OK);
    CHECK(dir_create(a, alps) == CX_OK);
    CHECK(test_write_file(a, S(COMPLETE_DIR "/alpha.txt"), S("a")));
    CHECK(test_write_file(a, S(COMPLETE_DIR "/.hidden"), S("h")));
    press(&f, ":");
    type(&f, "o celix_complete.t");
    press(&f, "tab");
    CHECK(prompt_is(&f, "o " COMPLETE_DIR "/"));
    press(&f, "tab tab");
    CHECK(prompt_is(&f, "o " COMPLETE_DIR "/"));
    type(&f, "al");
    press(&f, "tab tab");
    CHECK(prompt_is(&f, "o " COMPLETE_DIR "/alps/"));
    press(&f, "tab");
    CHECK(prompt_is(&f, "o " COMPLETE_DIR "/al"));
    press(&f, "C-w");
    type(&f, ".");
    press(&f, "tab");
    CHECK(prompt_is(&f, "o " COMPLETE_DIR "/.hidden"));
    press(&f, "C-u");
    type(&f, "q " COMPLETE_DIR "/");
    press(&f, "tab");
    CHECK(prompt_is(&f, "q " COMPLETE_DIR "/") && message_text(&f, "Nothing to complete"));
    press(&f, "esc");
    test_remove_file(a, S(COMPLETE_DIR "/alpha.txt"));
    test_remove_file(a, S(COMPLETE_DIR "/.hidden"));
    CHECK(dir_remove(a, alps) == CX_OK);
    CHECK(dir_remove(a, S(COMPLETE_DIR)) == CX_OK);

    // While typing the first word, matching commands are listed with the
    // exact match first; once a space follows, only that command's doc shows.
    press(&f, ":");
    type(&f, "w");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, ":w") && row_has(&g, 1, "write (w)"));
    type(&f, " a/b");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 3, "write") && row_has(&g, 4, "Save, to a file"));
    press(&f, "C-u");
    type(&f, "wx");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 4, "~"));
    press(&f, "esc");

    fixture_end(&f);
}

static bool hint_area_has(const Fixture *f, const Grid *g, const char *part) {
    i32 y, end = editor_view_top(&f->ed) + editor_view_height(&f->ed);
    for (y = editor_view_top(&f->ed); y < end; y++) {
        char row[512];
        if (row_text(g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

static i32 hint_area_row(const Fixture *f, const Grid *g, const char *part) {
    i32 y, end = editor_view_top(&f->ed) + editor_view_height(&f->ed);
    for (y = editor_view_top(&f->ed); y < end; y++) {
        char row[512];
        if (row_text(g, y, row) && strstr(row, part)) return y;
    }
    return -1;
}

static Status stub_registered_command(const CommandContext *cc, void *user) {
    (void)cc;
    (void)user;
    return CX_OK;
}

// The hint box while typing a ":" command: all commands when empty, every
// command whose name or alias contains the typed text (case-insensitively,
// exact and prefix matches first), narrowing to the chosen command's doc
// once arguments follow.
static void test_command_line_hints(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!start_with(&f, "hello\n")) return;
    editor_resize(&f.ed, 100, 30);

    // Empty ":": lists available commands in a bounded box.
    press(&f, ":");
    CHECK(draw(&f, &g, &cursor));
    CHECK(hint_area_has(&f, &g, ": commands") && hint_area_has(&f, &g, "... and "));

    // ":le" shows every command whose name or alias contains "le".
    type(&f, "le");
    CHECK(draw(&f, &g, &cursor));
    CHECK(hint_area_has(&f, &g, ":le"));
    CHECK(hint_area_has(&f, &g, "clear-register") && hint_area_has(&f, &g, "Clear a register"));
    CHECK(hint_area_has(&f, &g, "config-problems") && hint_area_has(&f, &g, "explorer-delete"));
    CHECK(hint_area_has(&f, &g, "explorer-delete!") && hint_area_has(&f, &g, "indent-style"));
    CHECK(hint_area_has(&f, &g, "toggle") && hint_area_has(&f, &g, "Toggle a boolean setting"));
    CHECK(hint_area_has(&f, &g, "buffer-close (bdelete)") &&
          hint_area_has(&f, &g, "buffer-close! (bdelete!)"));
    CHECK(!hint_area_has(&f, &g, "write (w)") && !hint_area_has(&f, &g, "quit (q)"));
    // Name matches come before alias-only matches.
    CHECK(hint_area_row(&f, &g, "toggle") >= 0 &&
          hint_area_row(&f, &g, "buffer-close (bdelete)") >= 0 &&
          hint_area_row(&f, &g, "toggle") < hint_area_row(&f, &g, "buffer-close (bdelete)"));

    // ASCII case-insensitive matching.
    press(&f, "C-u");
    type(&f, "LE");
    CHECK(draw(&f, &g, &cursor) && hint_area_has(&f, &g, ":LE") &&
          hint_area_has(&f, &g, "clear-register") &&
          hint_area_has(&f, &g, "buffer-close (bdelete)"));

    // Exact match ranks ahead of prefix matches, which rank ahead of substring matches.
    press(&f, "C-u");
    type(&f, "open");
    CHECK(draw(&f, &g, &cursor));
    CHECK(hint_area_row(&f, &g, "open (o)") >= 0 && hint_area_row(&f, &g, "open! (o!)") >= 0 &&
          hint_area_row(&f, &g, "config-open") >= 0);
    CHECK(hint_area_row(&f, &g, "open (o)") < hint_area_row(&f, &g, "open! (o!)") &&
          hint_area_row(&f, &g, "open! (o!)") < hint_area_row(&f, &g, "config-open"));

    // Typing a space and argument narrows the box to that command's own doc;
    // moving the cursor back onto the command name shows hints again.
    type(&f, " file.txt");
    CHECK(draw(&f, &g, &cursor) && hint_area_has(&f, &g, "Open the named file") &&
          !hint_area_has(&f, &g, "config-open"));
    press(&f, "home right");
    CHECK(draw(&f, &g, &cursor) && hint_area_has(&f, &g, ":open") &&
          hint_area_has(&f, &g, "config-open"));

    // Registered commands appear in the hints, and one replacing a built-in
    // takes its name without duplicating it.
    CHECK(command_register(&f.ed, &f.perm, S("sample-toggle"), S("Custom sample toggle"),
                           stub_registered_command, NULL) == CX_OK);
    CHECK(command_register(&f.ed, &f.perm, S("toggle"), S("Custom toggle"),
                           stub_registered_command, NULL) == CX_OK);
    press(&f, "C-u");
    type(&f, "le");
    CHECK(draw(&f, &g, &cursor) && hint_area_has(&f, &g, "sample-toggle") &&
          hint_area_has(&f, &g, "Custom sample toggle") &&
          hint_area_has(&f, &g, "Custom toggle") && hint_area_has(&f, &g, "toggle-option"));

    // Waiting for a register (C-r) leaves room for the register hints.
    press(&f, "esc % y :");
    type(&f, "le");
    press(&f, "C-r");
    CHECK(draw(&f, &g, &cursor) && hint_area_has(&f, &g, "register") &&
          !hint_area_has(&f, &g, ":le"));
    press(&f, "esc esc");

    // Non-command prompts do not show command hints.
    press(&f, "/");
    type(&f, "le");
    CHECK(draw(&f, &g, &cursor) && !hint_area_has(&f, &g, "clear-register"));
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
    command(&f, "line-ending lf"); // a new file's is CRLF on Windows
    press(&f, "i");
    type(&f, "saved text\n");
    press(&f, "esc");
    command(&f, "w");
    CHECK(!f.ed.message_is_error && strstr(f.ed.message, "Wrote 11 bytes") != NULL);
    CHECK(!document_is_modified(f.ed.doc));
    CHECK(test_file_is(&f.check, S(EDITOR_FILE), S("saved text\n")));

    // :q asks while there are unsaved changes; :q! does not.
    press(&f, "g e i down");
    type(&f, "more");
    press(&f, "esc");
    command(&f, "q");
    CHECK(!f.ed.quit && asking(&f, "Unsaved"));
    press(&f, "esc");
    command(&f, "quit");
    CHECK(!f.ed.quit);
    press(&f, "esc");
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
    // A directory that is not there is asked about, and here cannot be
    // made: a file has its name.
    command(&f, "wq " EDITOR_FILE "2/file.txt");
    CHECK(!f.ed.quit && asking(&f, "does not exist"));
    press(&f, "esc");
    // ... and for :wq!, which forces the write, not the leaving.
    command(&f, "wq! " EDITOR_FILE "2/other.txt");
    CHECK(!f.ed.quit && f.ed.message_is_error && message_text(&f, "cannot make the directory"));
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
        if (b->modes == 0 || b->modes >= (1U << KEYMAP_COUNT)) ok = 0;
    }
    CHECK(ok);
}

// The log keeps its lines until it is flushed, then appends them to its
// file, making the directories it goes in; :log-open shows that file. A
// file that cannot be had is said once, and the log is off.
static void test_log_file(void) {
    static Fixture f; // too big for the stack
    Str text = {0};
    isize said;
    if (!fixture_start(&f)) return;
    CHECK(test_remove_all(&f.check, S("celix_test_log")));
    f.ed.log_path = S("celix_test_log/sub/celix.log");
    log_write(&f.ed.log, LOG_ERROR, "before the first frame");
    CHECK(!file_exists(&f.check, f.ed.log_path));
    editor_log_flush(&f.ed);
    CHECK(test_read_file(&f.check, f.ed.log_path, &text) &&
          str_ends_with(text, S(" ERROR before the first frame\n")));
    log_write(&f.ed.log, LOG_ERROR, "then this");
    command(&f, "log-open");
    CHECK(test_read_file(&f.check, f.ed.log_path, &text) && str_ends_with(text, S(" then this\n")));
    CHECK(str_ends_with(f.ed.doc->path, S("celix.log")) && f.ed.doc->text.len == text.len);
    fixture_end(&f);

    if (!fixture_start(&f)) return;
    CHECK(test_write_file(&f.check, S("celix_test_log/file"), S("")));
    f.ed.log_path = S("celix_test_log/file/celix.log");
    log_write(&f.ed.log, LOG_ERROR, "lost");
    editor_log_flush(&f.ed);
    CHECK(message_text(&f, "The log is off: cannot make 'celix_test_log/file'"));
    said = f.ed.messages_said;
    log_write(&f.ed.log, LOG_ERROR, "lost too");
    editor_log_flush(&f.ed);
    CHECK(f.ed.messages_said == said && f.ed.log.len == 0);
    CHECK(test_remove_all(&f.check, S("celix_test_log")));
    fixture_end(&f);
}

static void test_message_line(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char long_text[400];
    if (!fixture_start(&f)) return;

    // Control characters are spaces, so that words do not join.
    editor_message(&f.ed, true, "a\nb\tc\x01" "d");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, "a b c d"));

    // A message that cannot be kept whole ends in an ellipsis, and so does
    // one that cannot be shown whole.
    memset(long_text, 'x', sizeof long_text - 1);
    long_text[sizeof long_text - 1] = 0;
    press(&f, "l");
    editor_message(&f.ed, false, "%s", long_text);
    CHECK(strlen(f.ed.message) == EDITOR_MESSAGE_MAX - 1 &&
          strcmp(f.ed.message + strlen(f.ed.message) - 3, "\xE2\x80\xA6") == 0);
    CHECK(draw(&f, &g, &cursor) &&
          row_is(&g, 7, "xxxxx\xE2\x80\xA6xxxxxxxxxxx\xE2\x80\xA6 (:messages)"));

    // Each level has its style, and a lower one does not replace a higher
    // one still on the screen (a configuration error, then "New file").
    press(&f, "l");
    editor_message_at(&f.ed, MESSAGE_WARNING, "careful");
    CHECK(draw(&f, &g, &cursor) && style_eq(grid_cell(&g, 0, 7)->style, f.ed.theme.message_warning));
    editor_message(&f.ed, true, "broken");
    editor_message(&f.ed, false, "New file: x");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 7, "broken") &&
          style_eq(grid_cell(&g, 0, 7)->style, f.ed.theme.message_error));

    // All of them are kept, and listed by :messages, newest first.
    command(&f, "messages");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.picker.count == 5 && f.ed.messages_said == 5);
    CHECK(strcmp(f.ed.messages[4].text, "New file: x") == 0 &&
          f.ed.messages[2].level == MESSAGE_WARNING);
    press(&f, "esc");

    // A note on a full command line leaves the cursor in the clear.
    press(&f, ":");
    {
        int i;
        for (i = 0; i < EDITOR_PROMPT_MAX + 5; i++) editor_handle_key(&f.ed, key_new('a', 0));
    }
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 7, "Line full"));
    CHECK(cursor.x < 30 - 30 / 2);
    fixture_end(&f);
}

// A message names a path below the working directory relative to it, and
// one below the home directory from "~", wherever the path came from. One
// still too wide for the row keeps its start and its end, and says where
// to read the rest; :messages shows it whole when it is chosen.
static void test_message_paths(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Str cwd, file = {0}, home_file = {0};
    char *file_text = NULL, *home_text = NULL, want[80];
    if (!fixture_start(&f)) return;

    CHECK(os_cwd(&f.check, &cwd) == CX_OK && path_join(&f.check, cwd, S("sub"), &file) == CX_OK);
    CHECK(path_join(&f.check, file, S("x.c"), &file) == CX_OK);
    CHECK(str_to_cstr(&f.check, file, &file_text) == CX_OK);
    f.ed.home = S("/celix-home");
    CHECK(path_join(&f.check, f.ed.home, S("notes.md"), &home_file) == CX_OK);
    CHECK(str_to_cstr(&f.check, home_file, &home_text) == CX_OK);
    editor_message(&f.ed, true, "cannot write '%s': denied, and '%s'", file_text, home_text);
    snprintf(want, sizeof want, "cannot write 'sub%cx.c': denied, and '~%cnotes.md'", CX_DIR_SEP,
             CX_DIR_SEP);
    CHECK(strcmp(f.ed.message, want) == 0);
    if (strcmp(f.ed.message, want) != 0) fprintf(stderr, "  %s\n", f.ed.message);

    // Cut: what failed, then the cause at the end, then the way to the rest.
    editor_resize(&f.ed, 80, 8);
    press(&f, "l");
    editor_message(&f.ed, true,
                   "Auto-save: cannot write 'a/very/long/path/that/goes/on/and/on/to/a/file.txt': "
                   "Permission denied");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 7,
                 "Auto-save: \xE2\x80\xA6"
                 "th/that/goes/on/and/on/to/a/file.txt': Permission denied (:messages)"));
    command(&f, "messages");
    press(&f, "enter");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.popup.shown);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "error: Auto-save") &&
          row_has(&g, 3, "Permission denied"));
    fixture_end(&f);
}

// A page of the documentation is found where it is installed: here, a page
// put in "docs" beside the test program, as on Windows.
static void test_doc_path(void) {
    Arena a;
    Str exe, dir, page, path;
    CHECK(arena_init(&a, MB(1)) == CX_OK);
    CHECK(os_exe_path(&a, &exe) == CX_OK);
    CHECK(path_join(&a, path_dir(exe), S("docs"), &dir) == CX_OK);
    CHECK(path_join(&a, dir, S("celix-doc-probe.md"), &page) == CX_OK);
    CHECK(dir_create_all(&a, dir) == CX_OK && test_write_file(&a, page, S("x\n")));
    CHECK(editor_doc_path(&a, S("celix-doc-probe.md"), &path) == CX_OK &&
          file_same(&a, path, page));
    CHECK(str_eq(path_base(path), S("celix-doc-probe.md")) && path_is_absolute(path));
    CHECK(file_remove(&a, page) == CX_OK && dir_remove(&a, dir) == CX_OK);
    CHECK(editor_doc_path(&a, S("celix-doc-probe.md"), &path) == CX_ERR_NOT_FOUND &&
          path.len == 0);
    arena_destroy(&a);
}

// Notifications: one row each against the top right, newest on top, kept
// with the messages but not on the message line, taking no keys, at most
// EDITOR_NOTIFICATIONS_MAX, and gone `notification-timeout` after the loop
// comes, not before.
static void test_notifications(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char row[512];
    int i;
    if (!start_with(&f, "one\ntwo\n")) return;

    editor_notify(&f.ed, MESSAGE_ERROR, "server: broke");
    CHECK(f.ed.notification_count == 1 && f.ed.message[0] == 0 && f.ed.messages_said == 1);
    CHECK(strcmp(f.ed.messages[0].text, "server: broke") == 0);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "one") && row_has(&g, 0, "server: broke"));
    CHECK(str_eq(grid_cell_text(&g, grid_cell_const(&g, 28, 0)), S("e")));
    CHECK(style_eq(grid_cell(&g, 29, 0)->style,
                   style_over(f.ed.theme.popup, f.ed.theme.message_error)));
    press(&f, "j");
    CHECK(sel_is(&f, "4-5") && f.ed.notification_count == 1);

    // Wider than three quarters of the screen: cut, with an ellipsis.
    editor_notify(&f.ed, MESSAGE_INFO, "a notification much too long to fit");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "\xE2\x80\xA6") && row_has(&g, 1, "broke"));
    for (i = 0; i < EDITOR_NOTIFICATIONS_MAX; i++) editor_notify(&f.ed, MESSAGE_INFO, "n%d", i);
    CHECK(f.ed.notification_count == EDITOR_NOTIFICATIONS_MAX);
    CHECK(strcmp(f.ed.notifications[0].message.text, "n3") == 0 &&
          strcmp(f.ed.notifications[3].message.text, "n0") == 0);
    CHECK(f.ed.notifications[0].until_ms == 0);

    command(&f, "set notification-timeout 1");
    command(&f, "set notification-timeout 0");
    CHECK(f.ed.message_is_error);
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    CHECK(f.ed.notifications[0].until_ms > 0);
    CHECK(loop_run(f.loop) == CX_OK && f.ed.notification_count == 0);
    CHECK(draw(&f, &g, &cursor) && row_text(&g, 0, row) && strstr(row, "n3") == NULL);
    fixture_end(&f);
}

static void test_status_line(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Str cwd, inside;
    char *cwd_text = NULL, row[512];
    if (!start_with(&f, "one\ntwo\n")) return;

    // A path too long for the row loses its start, not its file name or
    // the position.
    f.ed.doc->path = S("/no/such/place/for/a/very/long/path/to/file.c");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 6, "\xE2\x80\xA6" "th/to/file.c") && row_has(&g, 6, "1:1/3"));

    // A file below the current directory is shown relative to it.
    CHECK(os_cwd(&f.perm, &cwd) == CX_OK && str_to_cstr(&f.perm, cwd, &cwd_text) == CX_OK);
    CHECK(path_join(&f.perm, cwd, S("sub"), &inside) == CX_OK);
    CHECK(path_join(&f.perm, inside, S("x.c"), &inside) == CX_OK);
    f.ed.doc->path = inside;
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, "sub") && row_has(&g, 6, "x.c"));
    CHECK(row_text(&g, 6, row) && cwd_text && strstr(row, cwd_text) == NULL);
    fixture_end(&f);
}

// The status line's parts hold the segments the settings list: the centre
// part in the middle, the right part against the edge.
static void test_status_segments(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "one\ntwo\n")) return;

    CHECK(load_config(&f, "[editor]\nstatusline-left = [\"mode\"]\n"
                          "statusline-center = [\"position\"]\n"
                          "statusline-right = [\"file-name\"]\n") &&
          f.ed.config.total == 0);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 6, " NOR        1:1/3   [scratch]"));
    fixture_end(&f);
}

// A diagnostic under the cursor is said on the message line, cut with an
// ellipsis when it does not fit.
static void test_diagnostic_message_line(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Diagnostic d = {.from = 0,
                    .to = 3,
                    .severity = DIAGNOSTIC_ERROR,
                    .message = S_INIT("0123456789 0123456789 0123456789"),
                    .source = S_INIT("clang")};
    if (!start_with(&f, "abc\n")) return;

    CHECK(diagnostics_set(&f.ed.doc->diagnostics, 0, &d, 1, 4) == CX_OK);
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 7, "clang: 0123456789 0123456789 \xE2\x80\xA6"));
    CHECK(style_eq(grid_cell(&g, 0, 7)->style, f.ed.theme.diagnostic[DIAGNOSTIC_ERROR]));
    fixture_end(&f);
}

// The current directory is read when the editor starts and when :cd changes
// it; showing a path asks the system for nothing.
static void test_display_path_directory(void) {
    static Fixture f; // too big for the stack
    Str before, file, shown;
    if (!fixture_start(&f)) return;

    CHECK(os_cwd(&f.check, &before) == CX_OK);
    CHECK(path_join(&f.check, before, S("x.c"), &file) == CX_OK);
    CHECK(str_eq(editor_display_path(&f.ed, file), S("x.c")));
    CHECK(os_chdir(&f.check, S(".."), &(Err){0}) == CX_OK);
    CHECK(str_eq(editor_display_path(&f.ed, file), S("x.c")));
    CHECK(os_chdir(&f.check, before, &(Err){0}) == CX_OK);

    command(&f, "cd ..");
    shown = editor_display_path(&f.ed, file);
    CHECK(!str_eq(shown, S("x.c")) && shown.len > 3);
    CHECK(os_chdir(&f.check, before, &(Err){0}) == CX_OK);
    fixture_end(&f);
}

// A path outside the current directory but below the home directory is
// shown from "~", by the home directory kept when the editor started.
static void test_display_path_home(void) {
    static Fixture f; // too big for the stack
    Str home, file, inside, tilde_file;
    if (!fixture_start(&f)) return;

    CHECK(os_cwd(&f.check, &home) == CX_OK);
    CHECK(path_join(&f.check, home, S("x.c"), &file) == CX_OK);
    CHECK(path_join(&f.check, S("~"), S("x.c"), &tilde_file) == CX_OK);
    f.ed.cwd = (Str){0};
    f.ed.home = home;
    CHECK(str_eq(editor_display_path(&f.ed, file), tilde_file));
    CHECK(str_eq(editor_display_path(&f.ed, home), S("~")));
    f.ed.home = (Str){0};
    CHECK(path_join(&f.check, home, S("y.c"), &inside) == CX_OK);
    CHECK(str_eq(editor_display_path(&f.ed, inside), inside));
    fixture_end(&f);
}

// Screens too small for everything: the gutter goes first, and the command
// line keeps a row.
static void test_tiny_screen(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "ab\n")) return;

    editor_resize(&f.ed, 4, 3);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "ab"));
    editor_resize(&f.ed, 9, 3);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 ab"));

    // With no room for a status line, the command line takes the last row.
    editor_resize(&f.ed, 10, 2);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "ab") && !cursor.visible);
    press(&f, ":");
    type(&f, "q");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 1, ":q"));
    CHECK(cursor.visible && cursor.y == 1 && cursor.x == 2);
    editor_resize(&f.ed, 10, 1);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, ":q") && cursor.visible && cursor.y == 0);
}

// The cursor's shape follows the mode and the setting, and is an underline
// while a command waits for a character; the theme can style each mode.
static void test_cursor_modes(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!start_with(&f, "abc\n")) return;

    CHECK(draw(&f, &g, &cursor) && !cursor.visible && editor_cursor_shape(&f.ed) == CURSOR_BLOCK);
    press(&f, "r");
    CHECK(draw(&f, &g, &cursor) && cursor.visible && editor_cursor_shape(&f.ed) == CURSOR_UNDERLINE);
    CHECK(cursor.x == 5 && cursor.y == 0);
    press(&f, "esc i");
    CHECK(draw(&f, &g, &cursor) && cursor.visible && editor_cursor_shape(&f.ed) == CURSOR_BAR);
    press(&f, "esc");

    CHECK(load_config(&f, "[editor]\ncursor-shape-normal = \"underline\"\n"
                          "cursor-shape-insert = \"block\"\ncursor-shape-select = \"bar\"\n") &&
          f.ed.config.total == 0);
    CHECK(draw(&f, &g, &cursor) && cursor.visible && cursor.x == 5 && cursor.y == 0);
    CHECK(editor_cursor_shape(&f.ed) == CURSOR_UNDERLINE);
    press(&f, "i");
    CHECK(editor_cursor_shape(&f.ed) == CURSOR_BLOCK);
    press(&f, "esc v");
    CHECK(draw(&f, &g, &cursor) && cursor.visible && editor_cursor_shape(&f.ed) == CURSOR_BAR);
    press(&f, "esc");
    CHECK(load_config(&f, "[editor]\ncursor-shape-normal = \"round\"\n") && f.ed.config.total == 1);
    CHECK(editor_cursor_shape(&f.ed) == CURSOR_BLOCK);

    CHECK(load_config(&f, "[theme]\n\"ui.statusline.insert\" = \"#f00\"\n"
                          "\"ui.cursor.select\" = { bg = \"#0f0\" }\n") && f.ed.config.total == 0);
    press(&f, "i");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, f.ed.height - 2, " INS "));
    CHECK(style_eq(grid_cell_const(&g, 1, f.ed.height - 2)->style, f.ed.theme.status_insert));
    CHECK(f.ed.theme.status_insert.bg != f.ed.theme.status_mode.bg || f.ed.theme.status_insert.fg != f.ed.theme.status_mode.fg);
    press(&f, "esc v");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, f.ed.height - 2, " SEL "));
    CHECK(style_eq(grid_cell_const(&g, 5, 0)->style, f.ed.theme.cursor_select));
}

// A picker is drawn over the text, and the box of hints over the picker.
static void test_hints_over_picker(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    char row[512];
    i32 y;
    bool found = false;
    if (!start_with(&f, "ab\n")) return;
    editor_resize(&f.ed, 100, 30);
    press(&f, "% y \" b d space b b");
    CHECK(f.ed.mode == MODE_PICKER);
    f.ed.which_key.registers_listed = true;
    CHECK(draw(&f, &g, &cursor));
    for (y = 0; y < f.ed.height; y++) {
        if (row_text(&g, y, row) && strstr(row, "registers")) found = true;
    }
    CHECK(found);
    fixture_end(&f);
}

void test_editor(void) {
    test_log_file();
    test_message_line();
    test_message_paths();
    test_doc_path();
    test_notifications();
    test_status_line();
    test_status_segments();
    test_display_path_directory();
    test_display_path_home();
    test_diagnostic_message_line();
    test_tiny_screen();
    test_cursor_modes();
    test_hints_over_picker();
    test_command_table();
    test_typing_and_undo();
    test_movement();
    test_editing();
    test_paste();
    test_multiple_cursors();
    test_screen();
    test_command_line();
    test_command_line_cursor();
    test_command_line_history();
    test_command_line_completion();
    test_command_line_hints();
    test_files_and_quit();
    test_full_history();
    test_editor_commands();
}
