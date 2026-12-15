// The mouse: which character lies under a cell, the wheel, clicks, drags,
// the buffer line, and the setting that turns it all off.
#include "core/input.h"
#include "editor/view.h"

#include "editor_fixture.h"

#define FILE_A "celix_test_mouse_a.tmp"
#define FILE_B "celix_test_mouse_b.tmp"

// The text starts after a gutter of a diagnostic's mark, three digits and
// a space.
#define TEXT_X 5

static void mouse(Fixture *f, MouseButton button, MouseAction action, i32 column, i32 row) {
    InputEvent e = {0};
    e.kind = INPUT_MOUSE;
    e.button = button;
    e.action = action;
    e.column = column;
    e.row = row;
    editor_handle_mouse(&f->ed, &e);
}

static bool byte_at(Fixture *f, i32 width, i32 column, i32 row, isize want) {
    isize have =
        view_byte_at(f->ed.view, f->ed.doc, width, editor_columns(&f->ed), column, row, false);
    if (have != want) {
        fprintf(stderr, "  cell %d,%d is byte %d, wanted %d\n", (int)column, (int)row, (int)have,
                (int)want);
    }
    return have == want;
}

// Every column of a tab or a wide character is that character, a character
// with no width is the column it is drawn in, the gutter is the first text
// column, and below or past the text is the nearest end of it.
static void test_mouse_view_byte_at(void) {
    static Fixture f; // too big for the stack
    i32 c;

    if (!start_with(&f, "a\t\xE6\x97\xA5" "b")) return;
    // a, a tab over columns 1 to 3, a wide character over 4 and 5, b.
    CHECK(byte_at(&f, 30, TEXT_X, 0, 0));
    for (c = 1; c <= 3; c++) CHECK(byte_at(&f, 30, TEXT_X + c, 0, 1));
    for (c = 4; c <= 5; c++) CHECK(byte_at(&f, 30, TEXT_X + c, 0, 2));
    CHECK(byte_at(&f, 30, TEXT_X + 6, 0, 5));
    CHECK(byte_at(&f, 30, TEXT_X + 7, 0, 6));
    CHECK(byte_at(&f, 30, 0, 0, 0));
    fixture_end(&f);

    if (!start_with(&f, "a\x01" "b\ncd")) return;
    CHECK(byte_at(&f, 30, TEXT_X + 1, 0, 1));
    CHECK(byte_at(&f, 30, TEXT_X + 2, 0, 2));
    CHECK(byte_at(&f, 30, TEXT_X + 1, 1, 5));
    CHECK(byte_at(&f, 30, TEXT_X + 1, 5, 5));
    f.ed.view->left_column = 1;
    CHECK(byte_at(&f, 30, TEXT_X, 0, 1));
    CHECK(byte_at(&f, 30, 0, 0, 1));
    fixture_end(&f);

    // Too narrow for a gutter: the text starts in the first column.
    if (!start_with(&f, "abc")) return;
    CHECK(byte_at(&f, 8, 1, 0, 1));
    fixture_end(&f);
}

// A click puts one cursor under the pointer, a drag stretches the selection
// to it, and releasing the button ends the drag.
static void test_mouse_click_and_drag(void) {
    static Fixture f; // too big for the stack

    if (!start_with(&f, "hello\nworld\n\nend")) return;
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X + 2, 1);
    CHECK(sel_is(&f, "8-9"));
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X + 20, 0);
    CHECK(sel_is(&f, "4-5"));
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X, 2);
    CHECK(sel_is(&f, "12-13"));

    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X + 1, 0);
    mouse(&f, MOUSE_LEFT, MOUSE_DRAG, TEXT_X + 3, 1);
    CHECK(sel_is(&f, "1-10"));
    mouse(&f, MOUSE_LEFT, MOUSE_DRAG, TEXT_X, 0);
    CHECK(sel_is(&f, "2-0"));
    mouse(&f, MOUSE_LEFT, MOUSE_RELEASE, TEXT_X, 0);
    mouse(&f, MOUSE_LEFT, MOUSE_DRAG, TEXT_X + 3, 1);
    CHECK(sel_is(&f, "2-0"));
    mouse(&f, MOUSE_RIGHT, MOUSE_PRESS, TEXT_X + 3, 1);
    mouse(&f, MOUSE_NONE, MOUSE_MOVE, TEXT_X + 3, 1);
    CHECK(sel_is(&f, "2-0"));
    fixture_end(&f);

    // In insert mode a click puts the bar between characters, and stays
    // in the mode.
    if (!start_with(&f, "hello\nworld")) return;
    press(&f, "i");
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X + 2, 1);
    CHECK(sel_is(&f, "8-8") && f.ed.mode == MODE_INSERT);
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X + 20, 1);
    CHECK(sel_is(&f, "11-11"));
    fixture_end(&f);
}

// A step of the wheel scrolls three lines, as the scroll commands do.
static void test_mouse_wheel(void) {
    static Fixture f; // too big for the stack
    const char *lines = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\n14\n15\n16\n17\n18\n19\n20";

    if (!start_with(&f, lines)) return;
    mouse(&f, MOUSE_WHEEL_DOWN, MOUSE_PRESS, TEXT_X, 2);
    CHECK(f.ed.view->top_line == 3);
    mouse(&f, MOUSE_WHEEL_DOWN, MOUSE_PRESS, TEXT_X, 2);
    CHECK(f.ed.view->top_line == 6);
    mouse(&f, MOUSE_WHEEL_UP, MOUSE_PRESS, TEXT_X, 2);
    CHECK(f.ed.view->top_line == 3);
    // The register and the count typed for the command to come are not the
    // wheel's: they are still there after it.
    press(&f, "\" a 2");
    mouse(&f, MOUSE_WHEEL_DOWN, MOUSE_PRESS, TEXT_X, 2);
    mouse(&f, MOUSE_WHEEL_UP, MOUSE_PRESS, TEXT_X, 2);
    CHECK(f.ed.view->top_line == 3 && f.ed.register_name == 'a' && f.ed.count == 2);
    fixture_end(&f);
}

// Nothing is done while a picker or the command line has the keys, nor with
// the setting off.
static void test_mouse_ignored(void) {
    static Fixture f; // too big for the stack

    if (!start_with(&f, "hello\nworld")) return;
    press(&f, ":");
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X + 2, 1);
    CHECK(f.ed.mode == MODE_PROMPT && sel_is(&f, "0-1"));
    press(&f, "esc");
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X, f.ed.height - 2);
    CHECK(sel_is(&f, "0-1"));

    CHECK(load_config(&f, "[editor]\nmouse = false\n") && f.ed.config.total == 0);
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, TEXT_X + 2, 1);
    CHECK(sel_is(&f, "0-1"));
    CHECK(load_config(&f, "") && f.ed.mouse);
    fixture_end(&f);
}

// A click on a name in the buffer line shows that buffer.
static void test_mouse_bufferline(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 80, 8);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));
    command(&f, "o " FILE_A);
    command(&f, "o " FILE_B);
    CHECK(draw(&f, &g, &cursor) && f.ed.buffer == f.ed.buffers[1]);

    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, 3, 0);
    CHECK(f.ed.buffer == f.ed.buffers[0]);
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, 3 + (i32)strlen(" " FILE_A "  "), 0);
    CHECK(f.ed.buffer == f.ed.buffers[1]);
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, 79, 0);
    CHECK(f.ed.buffer == f.ed.buffers[1]);
    mouse(&f, MOUSE_LEFT, MOUSE_PRESS, 3, 0);
    mouse(&f, MOUSE_LEFT, MOUSE_DRAG, 3 + (i32)strlen(" " FILE_A "  "), 0);
    CHECK(f.ed.buffer == f.ed.buffers[0]);

    test_remove_file(&f.check, S(FILE_A));
    test_remove_file(&f.check, S(FILE_B));
    fixture_end(&f);
}

void test_mouse(void) {
    test_mouse_view_byte_at();
    test_mouse_click_and_drag();
    test_mouse_wheel();
    test_mouse_ignored();
    test_mouse_bufferline();
}
