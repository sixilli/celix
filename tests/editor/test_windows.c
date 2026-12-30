// Windows: splitting, each window's own selection, drawing them side by side
// and one above the other, moving between them, closing them, and the mouse
// and scrolling commands with more than one.
#include "core/input.h"

#include "editor_fixture.h"

#define FILE_A "celix_test_windows_a.tmp"
#define FILE_B "celix_test_windows_b.tmp"

// The text starts after a gutter of a diagnostic's mark, three digits and a
// space.
#define TEXT_X 5

// How many times `part` is in row `y` of a drawn frame.
static int row_count(const Grid *g, i32 y, const char *part) {
    char row[512];
    const char *at = row;
    int count = 0;
    if (!row_text(g, y, row)) return -1;
    while ((at = strstr(at, part)) != NULL) {
        count++;
        at += strlen(part);
    }
    return count;
}

static void mouse(Fixture *f, MouseButton button, i32 column, i32 row) {
    InputEvent e = {0};
    e.kind = INPUT_MOUSE;
    e.button = button;
    e.action = MOUSE_PRESS;
    e.column = column;
    e.row = row;
    editor_handle_mouse(&f->ed, &e);
}

// Side by side: both halves show the text with a separator between, each has
// its status line, an edit in one shows in the other, and each keeps its own
// selection, carried along by the other's edits.
static void test_windows_vsplit(void) {
    static Fixture f; // too big for the stack
    Window *left, *right;
    Grid g;
    ViewCursor cursor;
    i32 x, y;

    if (!start_with(&f, "hello\nworld\n")) return;
    editor_resize(&f.ed, 80, 24);
    left = f.ed.window;
    press(&f, "C-w v");
    right = f.ed.window;
    CHECK(right != left && f.ed.layout.window_count == 2 && right->buffer == left->buffer);
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_count(&g, 0, "hello") == 2 && row_count(&g, 1, "world") == 2);
    CHECK(row_has(&g, 5, "\xE2\x94\x82") && grid_cell_const(&g, 40, 5)->width == 1);
    CHECK(row_count(&g, 22, "[scratch]") == 2 && row_count(&g, 22, "NOR") == 1);
    command(&f, "set ambiguous-width wide");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 5, "|") && !row_has(&g, 5, "\xE2\x94\x82"));
    command(&f, "set ambiguous-width narrow");
    CHECK(draw(&f, &g, &cursor));
    CHECK(find_cursor(&f, &g, &x, &y) && x == 41 + TEXT_X && y == 0);

    press(&f, "j i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && row_count(&g, 1, "Xworld") == 2);

    press(&f, "g g j");
    CHECK(sel_is(&f, "6-7"));
    press(&f, "C-w h");
    CHECK(f.ed.window == left && sel_is(&f, "0-1"));
    press(&f, "i");
    type(&f, "AB");
    press(&f, "esc C-w l");
    CHECK(f.ed.window == right && sel_is(&f, "8-9") && text_is(&f, "ABhello\nXworld\n"));
    fixture_end(&f);
}

// One above the other, through the space w keys: each window ends in its
// status line, and the scrolling commands go by the window's own rows.
static void test_windows_hsplit(void) {
    static Fixture f; // too big for the stack
    StrBuf lines;
    Grid g;
    ViewCursor cursor;
    int i;

    if (!fixture_start(&f)) return;
    strbuf_init(&lines, &f.check);
    for (i = 1; i <= 40; i++) CHECK(strbuf_appendf(&lines, "%d\n", i) == CX_OK);
    press(&f, "i");
    CHECK(command_insert_text(&f.ed, strbuf_str(&lines)) == CX_OK);
    press(&f, "esc g g");
    editor_resize(&f.ed, 80, 24);
    press(&f, "space w s");
    CHECK(f.ed.layout.window_count == 2);
    CHECK(draw(&f, &g, &cursor));
    // 23 rows: 12 above, then 11 below, each with its status line last.
    CHECK(row_has(&g, 11, "[scratch]") && row_has(&g, 22, "NOR"));
    {
        char shown[512];
        CHECK(row_text(&g, 11, shown) && strstr(shown, "NOR") == NULL);
    }
    CHECK(row_has(&g, 0, "1") && row_has(&g, 12, "1"));
    CHECK(editor_window_area(&f.ed, f.ed.window).height == 10);
    press(&f, "C-d");
    CHECK(sel_is(&f, "10-11")); // line 6: half of 10 rows down
    fixture_end(&f);
}

// C-w w goes round; h j k l and the arrows go across an edge, or stay.
static void test_windows_focus(void) {
    static Fixture f; // too big for the stack
    Window *a, *b, *c;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 24);
    a = f.ed.window;
    press(&f, "C-w v");
    b = f.ed.window;
    press(&f, "C-w s");
    c = f.ed.window;
    // a | (b / c)
    press(&f, "C-w w");
    CHECK(f.ed.window == a);
    press(&f, "C-w w");
    CHECK(f.ed.window == b);
    press(&f, "C-w j");
    CHECK(f.ed.window == c);
    press(&f, "C-w left");
    CHECK(f.ed.window == a);
    press(&f, "C-w h");
    CHECK(f.ed.window == a && f.ed.message[0] == 0);
    press(&f, "C-w l");
    CHECK(f.ed.window == b);
    press(&f, "C-w C-j C-w k");
    CHECK(f.ed.window == b);
    fixture_end(&f);
}

// C-w q and :q close a window, its room going to its neighbour, before :q
// quits; C-w o leaves one. Buffers stay open whatever their state, so no
// window's closing asks about unsaved changes, and :qa still does.
static void test_windows_close(void) {
    static Fixture f; // too big for the stack
    Window *a;
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 24);
    a = f.ed.window;
    press(&f, "C-w v C-w v");
    CHECK(f.ed.layout.window_count == 3);
    press(&f, "C-w q");
    CHECK(f.ed.layout.window_count == 2 && f.ed.window != a);
    press(&f, "C-w o");
    CHECK(f.ed.layout.window_count == 1 && f.ed.windows[f.ed.window->node] == f.ed.window);
    press(&f, "C-w q");
    CHECK(f.ed.layout.window_count == 1 && message_text(&f, "only window"));
    CHECK(draw(&f, &g, &cursor) && row_count(&g, 0, "text") == 1);

    press(&f, "C-w s");
    command(&f, "q");
    CHECK(f.ed.layout.window_count == 1 && !f.ed.quit);
    press(&f, "C-w s");
    command(&f, "qa");
    CHECK(!f.ed.quit && asking(&f, "Unsaved changes"));
    press(&f, "esc");
    command(&f, "q");
    CHECK(f.ed.layout.window_count == 1 && !f.ed.quit);
    command(&f, "q");
    CHECK(!f.ed.quit && asking(&f, "Unsaved changes"));
    press(&f, "esc");
    command(&f, "q!");
    CHECK(f.ed.quit);
    fixture_end(&f);
}

// A buffer closed while two windows show it gives way in the one being
// edited, and the other window closes. Opening a file from a scratch buffer
// that another window shows keeps the scratch buffer.
static void test_windows_close_buffer(void) {
    static Fixture f; // too big for the stack
    Buffer *scratch;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 80, 24);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    scratch = f.ed.buffer;
    press(&f, "C-w v");
    command(&f, "o " FILE_A);
    CHECK(f.ed.buffer_count == 2 && f.ed.buffer != scratch);
    press(&f, "C-w h");
    CHECK(f.ed.buffer == scratch);
    command(&f, "o " FILE_A);
    CHECK(f.ed.buffer_count == 2 && f.ed.buffer != scratch);
    command(&f, "bc");
    CHECK(f.ed.buffer_count == 1 && f.ed.buffer == scratch && f.ed.layout.window_count == 1);

    // Closing a buffer in a split when every remaining buffer is already shown
    // in another split closes this split too instead of mirroring the other.
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));
    command(&f, "o " FILE_A);
    CHECK(f.ed.buffer_count == 1);
    press(&f, "C-w v");
    command(&f, "o " FILE_B);
    CHECK(f.ed.layout.window_count == 2 && f.ed.buffer_count == 2);
    command(&f, "bc");
    CHECK(f.ed.layout.window_count == 1 && f.ed.buffer_count == 1 &&
          str_eq(f.ed.doc->path, S(FILE_A)));

    // When an unshown buffer exists, closing a split's buffer shows that
    // unshown buffer first; closing it too then collapses the split.
    command(&f, "n");
    scratch = f.ed.buffer;
    command(&f, "o " FILE_A);
    press(&f, "C-w v");
    command(&f, "o " FILE_B);
    CHECK(f.ed.layout.window_count == 2 && f.ed.buffer_count == 3);
    command(&f, "bc");
    CHECK(f.ed.layout.window_count == 2 && f.ed.buffer_count == 2 && f.ed.buffer == scratch);
    command(&f, "bc");
    CHECK(f.ed.layout.window_count == 1 && f.ed.buffer_count == 1 &&
          str_eq(f.ed.doc->path, S(FILE_A)));

    test_remove_file(&f.check, S(FILE_A));
    test_remove_file(&f.check, S(FILE_B));
    fixture_end(&f);
}

// A click edits the window under it, and places the cursor there; the wheel
// scrolls the window under the pointer and leaves the one being edited.
static void test_windows_mouse(void) {
    static Fixture f; // too big for the stack
    Window *left, *right;
    StrBuf lines;
    int i;

    if (!fixture_start(&f)) return;
    strbuf_init(&lines, &f.check);
    for (i = 1; i <= 40; i++) CHECK(strbuf_appendf(&lines, "line %d\n", i) == CX_OK);
    press(&f, "i");
    CHECK(command_insert_text(&f.ed, strbuf_str(&lines)) == CX_OK);
    press(&f, "esc g g");
    editor_resize(&f.ed, 80, 24);
    left = f.ed.window;
    press(&f, "C-w v");
    right = f.ed.window;

    mouse(&f, MOUSE_WHEEL_DOWN, 2, 5);
    CHECK(f.ed.window == right && left->view.top_line == 3 && right->view.top_line == 0);
    mouse(&f, MOUSE_LEFT, 40, 5); // the separator
    CHECK(f.ed.window == right);
    mouse(&f, MOUSE_LEFT, TEXT_X + 2, 1);
    CHECK(f.ed.window == left && sel_is(&f, "30-31")); // line 5, its third character
    mouse(&f, MOUSE_LEFT, 60, 22); // the right window's status line
    CHECK(f.ed.window == right && sel_is(&f, "0-1"));
    fixture_end(&f);
}

// A screen with no room for the windows shows the one being edited alone;
// a split that would leave no room is refused.
static void test_windows_small(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 4);
    press(&f, "C-w s");
    CHECK(f.ed.layout.window_count == 1 && message_text(&f, "No room"));
    editor_resize(&f.ed, 80, 24);
    press(&f, "C-w s");
    editor_resize(&f.ed, 80, 4);
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 0, "text") && row_has(&g, 2, "NOR"));
    {
        char shown[512];
        CHECK(row_text(&g, 1, shown) && strstr(shown, "[scratch]") == NULL);
    }
    CHECK(editor_window_area(&f.ed, f.ed.window).height == 2);
    fixture_end(&f);
}

// C-w H J K L change places with the window across that edge and stay in the
// one that moved; with none there, nothing happens.
static void test_windows_swap(void) {
    static Fixture f; // too big for the stack
    Window *a, *b, *c;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 24);
    a = f.ed.window;
    press(&f, "C-w v");
    b = f.ed.window;
    press(&f, "C-w s");
    c = f.ed.window;
    // a | (b / c) becomes c | (b / a).
    press(&f, "C-w H");
    CHECK(f.ed.window == c && editor_window_area(&f.ed, c).x == 0);
    CHECK(editor_window_area(&f.ed, a).x == 41 && editor_window_area(&f.ed, a).y == 12);
    press(&f, "C-w H");
    CHECK(f.ed.window == c && editor_window_area(&f.ed, c).x == 0);
    // Then c | (a / b).
    press(&f, "C-w w");
    CHECK(f.ed.window == b);
    press(&f, "space w J");
    CHECK(f.ed.window == b && editor_window_area(&f.ed, b).y == 12 &&
          editor_window_area(&f.ed, a).y == 0);
    fixture_end(&f);
}

// C-w > < + - make the window wider, narrower, taller and shorter, by four
// or by the count, from its neighbours; C-w = evens them out again. The
// window alone on the screen does not change.
static void test_windows_resize(void) {
    static Fixture f; // too big for the stack
    Window *a, *b, *c;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 24);
    a = f.ed.window;
    press(&f, "C-w > C-w +");
    CHECK(editor_window_area(&f.ed, a).width == 80 && editor_window_area(&f.ed, a).x == 0);
    press(&f, "C-w v");
    b = f.ed.window;
    CHECK(editor_window_area(&f.ed, b).x == 41);
    press(&f, "C-w >");
    CHECK(editor_window_area(&f.ed, b).x == 37 && editor_window_area(&f.ed, a).width == 36);
    press(&f, "space w <");
    CHECK(editor_window_area(&f.ed, b).x == 41);
    press(&f, "1 0 C-w <");
    CHECK(editor_window_area(&f.ed, b).x == 51);
    press(&f, "C-w s");
    c = f.ed.window;
    CHECK(editor_window_area(&f.ed, c).y == 12 && editor_window_area(&f.ed, c).x == 51);
    press(&f, "C-w +");
    CHECK(editor_window_area(&f.ed, c).y == 8);
    press(&f, "2 C-w -");
    CHECK(editor_window_area(&f.ed, c).y == 10);
    press(&f, "C-w >");
    CHECK(editor_window_area(&f.ed, c).x == 47 && editor_window_area(&f.ed, b).x == 47);
    press(&f, "C-w =");
    CHECK(editor_window_area(&f.ed, c).y == 12 && editor_window_area(&f.ed, c).x == 41);
    fixture_end(&f);
}

// A file in a new window: named to :vsplit or :hsplit, or under the cursor
// with C-w F and C-w f. One that cannot be opened takes its window with it.
static void test_windows_split_file(void) {
    static Fixture f; // too big for the stack
    Window *first;
    Buffer *scratch;

    if (!start_with(&f, FILE_A "\n")) return;
    editor_resize(&f.ed, 80, 24);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    scratch = f.ed.buffer;
    first = f.ed.window;
    press(&f, "C-w F");
    CHECK(f.ed.layout.window_count == 2 && first->buffer == scratch && text_is(&f, "alpha\n"));
    CHECK(editor_window_area(&f.ed, f.ed.window).x == 41);
    press(&f, "C-w h C-w f");
    CHECK(f.ed.layout.window_count == 3 && text_is(&f, "alpha\n"));
    CHECK(editor_window_area(&f.ed, f.ed.window).y == 12);

    command(&f, "hs .");
    CHECK(f.ed.layout.window_count == 3 && message_text(&f, "is a directory"));
    press(&f, "C-w k");
    CHECK(f.ed.window == first);
    command(&f, "vs " FILE_A);
    CHECK(f.ed.layout.window_count == 4 && text_is(&f, "alpha\n") && first->buffer == scratch);
    CHECK(editor_buffer_for_path(&f.ed, S(FILE_A)) == f.ed.buffer);
    test_remove_file(&f.check, S(FILE_A));
    fixture_end(&f);
}

// In a picker, C-v and C-s open the choice in a new window, whatever the
// picker; one whose choices go nowhere refuses and stays open.
static void test_windows_picker(void) {
    static Fixture f; // too big for the stack
    Window *first;
    i32 windows;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 80, 24);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    command(&f, "o " FILE_A);
    command(&f, "n");
    first = f.ed.window;
    press(&f, "space b b C-v");
    CHECK(f.ed.layout.window_count == 2 && f.ed.window != first && text_is(&f, "alpha\n"));
    CHECK(first->buffer->doc.path.len == 0 && editor_window_area(&f.ed, f.ed.window).x == 41);
    press(&f, "space s j C-s");
    CHECK(f.ed.layout.window_count == 3 && editor_window_area(&f.ed, f.ed.window).y == 12);
    CHECK(f.ed.buffer == first->buffer);
    press(&f, "space ? C-s");
    CHECK(f.ed.mode == MODE_PICKER && f.ed.layout.window_count == 3 &&
          message_text(&f, "does not open in a window"));
    press(&f, "esc");
    // A choice that leads nowhere any more (its buffer closed behind the
    // picker's back) leaves no new window behind.
    press(&f, "space b b");
    CHECK(f.ed.mode == MODE_PICKER && picker_selected(&f.ed.picker) != NULL);
    CHECK(editor_close_buffer(&f.ed, editor_buffer_by_id(
                                         &f.ed, (i32)picker_selected(&f.ed.picker)->data)) == CX_OK);
    windows = f.ed.layout.window_count;
    press(&f, "C-v");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.layout.window_count == windows);
    test_remove_file(&f.check, S(FILE_A));
    fixture_end(&f);
}

// Each window remembers the buffer it showed before, which g a goes back to.
static void test_windows_last_buffer(void) {
    static Fixture f; // too big for the stack
    Buffer *a, *b;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 80, 24);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));
    command(&f, "o " FILE_A);
    a = f.ed.buffer;
    command(&f, "o " FILE_B);
    b = f.ed.buffer;
    press(&f, "C-w v");
    command(&f, "n");
    press(&f, "C-w h g a");
    CHECK(f.ed.buffer == a);
    press(&f, "C-w l g a");
    CHECK(f.ed.buffer == b);
    test_remove_file(&f.check, S(FILE_A));
    test_remove_file(&f.check, S(FILE_B));
    fixture_end(&f);
}

void test_windows(void) {
    test_windows_vsplit();
    test_windows_hsplit();
    test_windows_focus();
    test_windows_close();
    test_windows_close_buffer();
    test_windows_mouse();
    test_windows_small();
    test_windows_swap();
    test_windows_resize();
    test_windows_split_file();
    test_windows_picker();
    test_windows_last_buffer();
}
