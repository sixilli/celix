// How a line of text becomes cells, and what is laid over it: characters
// with no width of their own, bytes that are not UTF-8, wide characters and
// tabs at the edges of the view, lines that run off either side; the cursor
// line, the rulers, visible whitespace, indent guides, the bracket that
// pairs with the cursor's, the matches of the last search.
#include "editor/view.h"

#include "core/str.h"

#include "editor_fixture.h"

#define VIEW_FILE "celix_test_view.tmp"

// The text starts after a gutter of a diagnostic's mark, three digits and
// a space.
#define TEXT_X 5

static bool cell_is(const Grid *g, i32 x, i32 y, const char *want) {
    Str have = grid_cell_text(g, grid_cell_const(g, x, y));
    bool ok = str_eq(have, str_from_cstr(want));
    if (!ok) {
        fprintf(stderr, "  cell %d,%d is \"%.*s\"\n", x, y, (int)have.len, (const char *)have.ptr);
    }
    return ok;
}

// A control character takes a column of its own, drawn as a stand-in, so
// that the cursor can sit on it; a byte order mark likewise.
static void test_view_no_width(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    i32 cx = -1, cy = -1;

    if (!start_with(&f, "a\x01" "b")) return;
    press(&f, "l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 1 && cy == 0);
    CHECK(cell_is(&g, TEXT_X + 1, 0, "\xE2\x90\x81")); // SYMBOL FOR START OF HEADING
    press(&f, "l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 2);
    CHECK(grid_cell(&g, TEXT_X + 1, 0)->style.fg == f.ed.theme.control.fg);
    fixture_end(&f);

    if (!start_with(&f, "\xEF\xBB\xBF" "ab")) return;
    CHECK(draw(&f, &g, &cursor));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X && cy == 0);
    fixture_end(&f);
}

// Bytes that are not UTF-8 reach the screen as U+FFFD, never as they are.
static void test_view_invalid_utf8(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "a\xFF" "b")) return;
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 0, "a\xEF\xBF\xBD" "b"));
    fixture_end(&f);
}

// Opening a file with a NUL near its start says that it is binary.
static void test_view_binary_file(void) {
    static Fixture f; // too big for the stack
    Err err = {0};

    if (!fixture_start(&f)) return;
    CHECK(test_write_file(&f.check, S(VIEW_FILE), (Str){(const u8 *)"ab\0cd", 5}));
    CHECK(editor_open(&f.ed, S(VIEW_FILE), &err) == CX_OK);
    CHECK(message_text(&f, "Binary file"));
    test_remove_file(&f.check, S(VIEW_FILE));
    fixture_end(&f);
}

// A wide character at the right edge is scrolled wholly into view.
static void test_view_wide_at_edge(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    i32 cx = -1, cy = -1;

    if (!start_with(&f, "aaaaaaaaaaaaaaaaaaaaaaaa\xE6\x97\xA5")) return;
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 28 && cell_is(&g, 28, 0, "\xE6\x97\xA5"));
    fixture_end(&f);
}

// A line that runs off the right of the view ends in a mark, unless a
// cursor is in that column; one that runs off the left has a mark in the
// gutter's last column.
static void test_view_edge_marks(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    i32 cx = -1, cy = -1;

    if (!start_with(&f, "0123456789012345678901234567890123456789\nshort")) return;
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 012345678901234567890123>"));
    CHECK(style_eq(grid_cell(&g, 29, 0)->style, f.ed.theme.overflow));
    CHECK(row_is(&g, 1, "   2 short"));
    press(&f, "2 4 l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 0123456789012345678901234"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 29);
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1<5678901234567890123456789"));
    CHECK(style_eq(grid_cell(&g, 4, 0)->style, f.ed.theme.overflow));
    CHECK(row_is(&g, 1, "   2<"));
    fixture_end(&f);
}

// The cursor on a tab is one cell; the rest of the tab is what the
// selection makes of it.
static void test_view_cursor_on_tab(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "\tx")) return;
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_eq(grid_cell(&g, TEXT_X, 0)->style, f.ed.theme.cursor));
    CHECK(style_eq(grid_cell(&g, TEXT_X + 1, 0)->style, f.ed.theme.selection));
    fixture_end(&f);
}

static bool style_at(const Grid *g, i32 x, i32 y, Style want) {
    bool ok = style_eq(grid_cell_const(g, x, y)->style, want);
    if (!ok) fprintf(stderr, "  cell %d,%d has another style\n", (int)x, (int)y);
    return ok;
}

static void test_view_cursorline_and_rulers(void) {
    static Fixture f; // too big for the stack
    const Theme *t = &f.ed.theme;
    Grid g;
    ViewCursor cursor;
    if (!start_with(&f, "one\ntwo\n")) return;

    // Off unless asked for.
    CHECK(draw(&f, &g, &cursor) && style_at(&g, 20, 0, t->text));
    command(&f, "set cursorline true");
    CHECK(draw(&f, &g, &cursor));
    // The whole of the cursor's line, past the end of its text too.
    CHECK(style_at(&g, TEXT_X + 1, 0, style_over(t->text, t->cursorline)));
    CHECK(style_at(&g, 20, 0, style_over(t->text, t->cursorline)));
    CHECK(style_at(&g, 20, 1, t->text) && style_at(&g, 3, 0, t->line_number_current));

    // Rulers count text columns from 1, on every line of the text.
    CHECK(load_config(&f, "[editor]\nrulers = [2, 10]\n") && f.ed.config.total == 0);
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_at(&g, TEXT_X + 1, 1, style_over(t->text, t->ruler)));
    CHECK(style_at(&g, TEXT_X + 9, 1, style_over(t->text, t->ruler)));
    CHECK(style_at(&g, TEXT_X + 2, 1, t->text));
    CHECK(style_at(&g, TEXT_X + 9, 3, t->text)); // a row past the end of the text
    // A ruler on the cursor line is laid over the cursor line.
    CHECK(load_config(&f, "[editor]\nrulers = [10]\ncursorline = true\n"));
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_at(&g, TEXT_X + 9, 0, style_over(style_over(t->text, t->cursorline), t->ruler)));
    fixture_end(&f);

    // A ruler inside a tab, past its first column.
    if (!start_with(&f, "x\n\ty")) return;
    CHECK(load_config(&f, "[editor]\nrulers = [3]\n"));
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X + 2, 1, style_over(t->text, t->ruler)));
    fixture_end(&f);
}

// Spaces, tabs and line breaks drawn as marks: all of them, or only those
// a line ends with.
static void test_view_whitespace(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    if (!start_with(&f, "a b  \n\tc\nd")) return;

    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 a b"));
    command(&f, "set whitespace all");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 a\xC2\xB7" "b\xC2\xB7\xC2\xB7\xE2\x8F\x8E"));
    CHECK(row_is(&g, 1, "   2 \xE2\x86\x92   c\xE2\x8F\x8E"));
    CHECK(row_is(&g, 2, "   3 d")); // the last line has no line break
    CHECK(grid_cell(&g, TEXT_X + 1, 0)->style.fg == f.ed.theme.whitespace.fg);
    command(&f, "set whitespace trailing");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 a b\xC2\xB7\xC2\xB7") && row_is(&g, 1, "   2     c"));
    fixture_end(&f);
}

// A guide at each indent stop of a line's leading blanks, by the indent unit
// in force. A blank line takes the guides of the shallower of its neighbours.
static void test_view_indent_guides(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    if (!start_with(&f, "if\n    a\n        b\n\n    c\n\nd")) return;

    CHECK(draw(&f, &g, &cursor) && row_is(&g, 1, "   2     a"));
    command(&f, "set indent-guides true");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 1, "   2 \xE2\x94\x82   a"));
    CHECK(row_is(&g, 2, "   3 \xE2\x94\x82   \xE2\x94\x82   b"));
    CHECK(row_is(&g, 3, "   4 \xE2\x94\x82"));
    CHECK(row_is(&g, 5, "   6")); // the block has ended
    CHECK(grid_cell(&g, TEXT_X, 1)->style.fg == f.ed.theme.indent_guide.fg);
    command(&f, "set indent 2");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 1, "   2 \xE2\x94\x82 \xE2\x94\x82 a"));
    fixture_end(&f);
}

static void test_view_matching_bracket(void) {
    static Fixture f; // too big for the stack
    const Theme *t = &f.ed.theme;
    Grid g;
    ViewCursor cursor;
    Style shown;
    //                    012345678
    if (!start_with(&f, "f(a, (b))")) return;

    shown = style_over(t->text, t->cursor_match);
    cursor_at(&f, 1);
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X + 8, 0, shown));
    cursor_at(&f, 7);
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X + 5, 0, shown));
    CHECK(style_at(&g, TEXT_X + 1, 0, t->text));
    // Off a bracket, nothing is shown.
    cursor_at(&f, 2);
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X + 8, 0, t->text));
    fixture_end(&f);
}

static void test_view_search_matches(void) {
    static Fixture f; // too big for the stack
    const Theme *t = &f.ed.theme;
    Grid g;
    ViewCursor cursor;
    //                    0123456 89
    if (!start_with(&f, "ab x ab\nab\n")) return;

    press(&f, "/");
    type(&f, "ab");
    press(&f, "enter");
    CHECK(sel_is(&f, "5-7") && draw(&f, &g, &cursor));
    CHECK(style_at(&g, TEXT_X, 0, style_over(t->text, t->search_match)));
    CHECK(style_at(&g, TEXT_X + 1, 0, style_over(t->text, t->search_match)));
    CHECK(style_at(&g, TEXT_X + 2, 0, t->text));
    CHECK(style_at(&g, TEXT_X, 1, style_over(t->text, t->search_match)));
    // The match that is selected looks selected.
    CHECK(style_at(&g, TEXT_X + 5, 0, t->selection));
    // A new pattern, by whatever way it is given, is compiled afresh.
    cursor_at(&f, 3);
    press(&f, "*");
    cursor_at(&f, 9);
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X, 0, t->text));
    CHECK(style_at(&g, TEXT_X + 3, 0, style_over(t->text, t->search_match)));
    // A pattern that matches nothing at all of a place still ends.
    press(&f, "/");
    type(&f, "x*");
    press(&f, "enter");
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X, 0, t->text));
    fixture_end(&f);
}

// How many of the three places "ab x ab\nab\n" has "ab" at begin in the
// style of a search match. One of them is usually selected instead.
static int matches_shown(Fixture *f) {
    const Style match = style_over(f->ed.theme.text, f->ed.theme.search_match);
    const i32 xs[3] = {TEXT_X, TEXT_X + 5, TEXT_X}, ys[3] = {0, 0, 1};
    Grid g;
    ViewCursor cursor;
    int i, shown = 0;
    CHECK(draw(f, &g, &cursor));
    for (i = 0; i < 3; i++) shown += style_eq(grid_cell_const(&g, xs[i], ys[i])->style, match);
    return shown;
}

// The matches can be hidden: by :nohlsearch (alias :noh), by esc in normal
// mode, and by the search-highlight setting; a search command shows them again.
static void test_view_search_dismissed(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "ab x ab\nab\n")) return;

    press(&f, "/");
    type(&f, "ab");
    press(&f, "enter");
    CHECK(matches_shown(&f) == 2);
    command(&f, "nohlsearch");
    CHECK(!f.ed.message_is_error && matches_shown(&f) == 0);
    press(&f, "n");
    CHECK(matches_shown(&f) == 2);
    command(&f, "noh");
    CHECK(matches_shown(&f) == 0);
    press(&f, "N");
    CHECK(matches_shown(&f) == 2);
    press(&f, "esc");
    CHECK(matches_shown(&f) == 0);
    cursor_at(&f, 0);
    press(&f, "*");
    CHECK(matches_shown(&f) == 2);
    press(&f, "esc");
    CHECK(matches_shown(&f) == 0);
    press(&f, "/");
    type(&f, "ab");
    press(&f, "enter");
    CHECK(matches_shown(&f) == 2);

    command(&f, "set search-highlight false");
    press(&f, "n");
    CHECK(matches_shown(&f) == 0);
    command(&f, "set search-highlight true");
    CHECK(matches_shown(&f) == 2);
    fixture_end(&f);
}

#define X10 "xxxxxxxxxx"
#define WORDS5 "abcd abcd abcd abcd abcd "
#define WORDS40 WORDS5 WORDS5 WORDS5 WORDS5 WORDS5 WORDS5 WORDS5 WORDS5

// With soft wrap a long line goes on in the rows below, broken between
// words where that is near the edge, each continuation indented as its line
// and marked, with no number in the gutter and no mark at the edge. The
// cursor line covers all its rows; rulers count the view's columns.
static void test_view_soft_wrap(void) {
    static Fixture f; // too big for the stack
    const Theme *t = &f.ed.theme;
    Grid g;
    ViewCursor cursor;
    i32 cx = -1, cy = -1;

    if (!start_with(&f, "aaaa bbbb cccc dddd eeee ffff gggg\nshort\n  " X10 X10 X10)) return;
    command(&f, "set soft-wrap true");
    command(&f, "set cursorline true");
    CHECK(load_config(&f, "[editor]\nrulers = [10]\n"));
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 aaaa bbbb cccc dddd eeee"));
    CHECK(row_is(&g, 1, "     \xE2\x86\xAA ffff gggg"));
    CHECK(row_is(&g, 2, "   2 short"));
    CHECK(row_is(&g, 3, "   3   " X10 X10 "xxx"));
    CHECK(row_is(&g, 4, "       \xE2\x86\xAA xxxxxxx"));
    CHECK(grid_cell(&g, TEXT_X, 1)->style.fg == t->overflow.fg);
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 10 && cy == 1);
    CHECK(style_at(&g, 25, 1, style_over(t->text, t->cursorline)));
    CHECK(style_at(&g, TEXT_X + 9, 4, style_over(t->text, t->ruler)));
    // A cell is read as what is drawn there.
    CHECK(view_byte_at(f.ed.view, f.ed.doc->text, 30, 4, TEXT_X + 2, 1, true) == 25);
    CHECK(view_byte_at(f.ed.view, f.ed.doc->text, 30, 4, TEXT_X, 1, true) == 25);
    CHECK(view_byte_at(f.ed.view, f.ed.doc->text, 30, 4, 29, 0, true) == 24);
    CHECK(view_byte_at(f.ed.view, f.ed.doc->text, 30, 4, 29, 1, true) == 34);
    fixture_end(&f);
}

// With soft wrap the view keeps the cursor on screen by rows, and can begin
// in the middle of a line.
static void test_view_soft_wrap_scroll(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    i32 cx = -1, cy = -1;

    // At 25 columns the first line takes ten rows: one of five words, then
    // nine of four after the prefix. Six rows of text are shown.
    if (!start_with(&f, WORDS40 "\nend")) return;
    command(&f, "set soft-wrap true");
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(f.ed.view->top_line == 0 && f.ed.view->top_offset == 105);
    CHECK(row_is(&g, 0, "     \xE2\x86\xAA abcd abcd abcd abcd"));
    CHECK(row_is(&g, 5, "   2 end"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 16 && cy == 4);
    press(&f, "g g");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_offset == 0);
    CHECK(row_is(&g, 0, "   1 abcd abcd abcd abcd abcd"));
    fixture_end(&f);
}

void test_view(void) {
    test_view_soft_wrap();
    test_view_soft_wrap_scroll();
    test_view_no_width();
    test_view_invalid_utf8();
    test_view_binary_file();
    test_view_wide_at_edge();
    test_view_edge_marks();
    test_view_cursor_on_tab();
    test_view_cursorline_and_rulers();
    test_view_whitespace();
    test_view_indent_guides();
    test_view_matching_bracket();
    test_view_search_matches();
    test_view_search_dismissed();
}
