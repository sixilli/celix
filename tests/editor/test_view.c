// How a line of text becomes cells, and what is laid over it: characters
// with no width of their own, bytes that are not UTF-8, wide characters and
// tabs at the edges of the view, lines that run off either side; the cursor
// line, the rulers, visible whitespace, indent guides, the bracket that
// pairs with the cursor's, the matches of the last search.
#include "editor/view.h"

#include "core/str.h"
#include "core/wrap.h"

#include "editor_fixture.h"

#define VIEW_FILE "celix_test_view.tmp"

// The text starts after a gutter of a diagnostic's mark, three digits and
// a space.
#define TEXT_X 5

static const TextColumns TAB4 = {4, false};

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

// With ambiguous-width wide, an ambiguous character ("°") takes two cells,
// and the cursor's cell and the column a move down keeps count it so; a
// configuration loaded after that does not set it puts it back to narrow.
static void test_view_ambiguous_width(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    i32 cx = -1, cy = -1;

    if (!start_with(&f, "\xC2\xB0" "b\nxyz\n")) return;
    CHECK(load_config(&f, "[editor]\nambiguous-width = \"wide\"\n") && f.ed.config.total == 0);
    press(&f, "l");
    CHECK(draw(&f, &g, &cursor) && find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 2);
    CHECK(grid_cell_const(&g, TEXT_X + 1, 0)->width == 0);
    press(&f, "j");
    CHECK(sel_is(&f, "6-7"));
    CHECK(load_config(&f, "") && !f.ed.ambiguous_wide);
    fixture_end(&f);
}

// A jump label is not drawn over a character cut by the left edge.
static void test_view_label_fits(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "x\xE6\xBC\xA2\xE5\xAD\x97 yy zz\n")) return;
    CHECK(view_label_fits(f.ed.view, f.ed.doc, 1, 2, 30, 8, TAB4, false));
    f.ed.view->left_column = 2;
    CHECK(!view_label_fits(f.ed.view, f.ed.doc, 1, 2, 30, 8, TAB4, false));
    CHECK(view_label_fits(f.ed.view, f.ed.doc, 4, 2, 30, 8, TAB4, false));
    CHECK(view_label_fits(f.ed.view, f.ed.doc, 4, 1, 30, 8, TAB4, false));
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
    CHECK(row_is(&g, 1, "   1 short"));
    press(&f, "2 4 l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 0123456789012345678901234"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 29);
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1<5678901234567890123456789"));
    CHECK(style_eq(grid_cell(&g, 4, 0)->style, f.ed.theme.overflow));
    CHECK(row_is(&g, 1, "   1<"));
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
    CHECK(style_eq(grid_cell(&g, TEXT_X + 1, 0)->style,
                   style_over(f.ed.theme.text, f.ed.theme.selection)));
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

// The cursor's column on every row, past the end of the text too: the column
// it is drawn in, after the inlay hints before it and, under soft wrap, in
// its row, after a continuation's prefix.
static void test_view_cursorcolumn(void) {
    static Fixture f; // too big for the stack
    static const InlayHint HINT[] = {{1, S_INIT(": T"), INLAY_HINT_TYPE, false, false}};
    const Theme *t = &f.ed.theme;
    Grid g;
    ViewCursor cursor;
    Style column;
    i32 cx = -1, cy = -1;

    if (!start_with(&f, "abc\nx\n")) return;
    column = style_over(t->text, t->cursorcolumn);
    press(&f, "l l");
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X + 2, 1, t->text));
    command(&f, "set cursorcolumn true");
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X + 2, 1, column));
    CHECK(style_at(&g, TEXT_X + 2, 2, column) && style_at(&g, TEXT_X + 1, 1, t->text));
    CHECK(inlay_hints_set(&f.ed.doc->inlay_hints, f.ed.scratch, HINT, 1, f.ed.doc->text,
                          false) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && style_at(&g, TEXT_X + 5, 1, column));
    CHECK(style_at(&g, TEXT_X + 2, 1, t->text));
    fixture_end(&f);

    if (!start_with(&f, "aaaaaaaaaa bbbbbbbbbb cccc dd\nx")) return;
    command(&f, "set soft-wrap true");
    command(&f, "set cursorcolumn true");
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor) && find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 8 && cy == 1);
    CHECK(style_at(&g, TEXT_X + 8, 0, column) && style_at(&g, TEXT_X + 8, 2, column));
    CHECK(style_at(&g, TEXT_X + 6, 2, t->text));
    fixture_end(&f);
}

// The gutter is the columns the `gutters` setting lists, in its order; a
// click and soft wrap go by what it leaves the text.
static void test_view_gutters(void) {
    static Fixture f; // too big for the stack
    Diagnostic d = {.from = 0, .to = 1, .severity = DIAGNOSTIC_ERROR};
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "abc\n")) return;
    CHECK(diagnostics_set(&f.ed.doc->diagnostics, 0, &d, 1, 4) == CX_OK);
    CHECK(load_config(&f, "[editor]\ngutters = [\"line-numbers\", \"diagnostics\", \"spacer\"]\n"));
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "  1\xE2\x97\x8F abc"));
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, TEXT_X + 1, 0, false) == 1);
    CHECK(load_config(&f, "[editor]\ngutters = []\n") && f.ed.config.total == 0);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "abc"));
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, 1, 0, false) == 1);
    CHECK(view_wrap_width(f.ed.view, f.ed.doc, 30) == 30);
    fixture_end(&f);
}

// The line-number column. "relative": the primary cursor's line has its own
// number, in the current line's style, and every other line its distance
// from it, in lines, not rows; in insert mode and in the windows not being
// edited, every line has its own number. "both": each line both, in two
// columns, everywhere.
static void test_view_line_numbers(void) {
    static Fixture f; // too big for the stack
    const Theme *t = &f.ed.theme;
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "a\nb\nc\nd\ne\n")) return;
    press(&f, "j j");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   2 a") && row_is(&g, 2, "   3 c"));
    CHECK(row_is(&g, 3, "   1 d") && row_is(&g, 4, "   2 e"));
    CHECK(style_at(&g, 3, 2, t->line_number_current) && style_at(&g, 3, 3, t->line_number));
    command(&f, "set line-number absolute");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 a") && row_is(&g, 2, "   3 c"));
    CHECK(row_is(&g, 3, "   4 d") && row_is(&g, 4, "   5 e"));
    CHECK(style_at(&g, 3, 2, t->line_number_current) && style_at(&g, 3, 3, t->line_number));
    command(&f, "set line-number relative");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   2 a") && row_is(&g, 2, "   3 c"));
    // Moved by a line, the numbers follow; the new primary is what counts.
    press(&f, "C");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 2, "   1 c") && row_is(&g, 3, "   4 d"));
    press(&f, ", k");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 2, "   3 c") && row_is(&g, 3, "   1 d"));
    press(&f, "i");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 a") && row_is(&g, 3, "   4 d"));
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   2 a"));
    command(&f, "vsplit");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "   2 a") && row_has(&g, 0, "   1 a"));
    command(&f, "quit");
    command(&f, "set line-number both");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1   2 a") && row_is(&g, 2, "   3   0 c"));
    CHECK(style_at(&g, 7, 2, t->line_number_current) && style_at(&g, 7, 1, t->line_number));
    press(&f, "i");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 4, "   5   2 e"));
    fixture_end(&f);

    // A line's continuation rows have no number and count for nothing.
    if (!start_with(&f, "a\naaaa bbbb cccc dddd eeee ffff gggg\nc\n")) return;
    command(&f, "set soft-wrap true");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 1, "   1 aaaa bbbb cccc dddd eeee"));
    CHECK(row_is(&g, 2, "     \xE2\x86\xAA ffff gggg") && row_is(&g, 3, "   2 c"));
    fixture_end(&f);
}

// Draws `f` (with cursorline on, relative line numbers, and top_line == 0) and
// checks that `row` is the highlighted current line: its gutter digit is its
// 1-based line number in line_number_current, adjacent rows show distance 1 in
// line_number, and cursorline highlights `row` rather than its neighbours.
static void check_current_row(Fixture *f, i32 row) {
    const Theme *t = &f->ed.theme;
    Style cl = style_over(t->text, t->cursorline);
    char want[16];
    Grid g;
    ViewCursor cursor;

    snprintf(want, sizeof want, "%d", (int)(row + 1));
    CHECK(draw(f, &g, &cursor));
    CHECK(f->ed.view->top_line == 0);
    CHECK(cell_is(&g, 3, row, want) && style_at(&g, 3, row, t->line_number_current));
    CHECK(style_at(&g, 20, row, cl));
    if (row > 0) {
        CHECK(cell_is(&g, 3, row - 1, "1") && style_at(&g, 3, row - 1, t->line_number));
        CHECK(style_at(&g, 20, row - 1, t->text));
    }
    CHECK(cell_is(&g, 3, row + 1, "1") && style_at(&g, 3, row + 1, t->line_number));
    CHECK(style_at(&g, 20, row + 1, t->text));
}

// A cursor sitting on the line break of a whitespace-only or empty line (LF or
// CRLF) still belongs to that line: its gutter number, relative distances, and
// cursorline highlight that line rather than the line below it.
static void test_view_whitespace_line_number(void) {
    static Fixture f; // too big for the stack

    if (!start_with(&f, "long line here\n    \n\t\t\n\nnext line\n")) return;
    command(&f, "set cursorline true");
    press(&f, "g l j");
    check_current_row(&f, 1);
    press(&f, "j");
    check_current_row(&f, 2);
    press(&f, "j");
    check_current_row(&f, 3);

    press(&f, "g g j g s");
    check_current_row(&f, 1);
    press(&f, "j g s");
    check_current_row(&f, 2);
    press(&f, "j g s");
    check_current_row(&f, 3);

    press(&f, "g g j g l");
    check_current_row(&f, 1);
    press(&f, "j g l");
    check_current_row(&f, 2);
    press(&f, "j g l");
    check_current_row(&f, 3);

    press(&f, "g g j x");
    check_current_row(&f, 1);
    press(&f, "g g 2 j x");
    check_current_row(&f, 2);
    press(&f, "x");
    check_current_row(&f, 3);
    press(&f, "g g 3 j X");
    check_current_row(&f, 3);

    press(&f, "g g j o esc");
    check_current_row(&f, 2);
    press(&f, ";");
    check_current_row(&f, 2);
    fixture_end(&f);

    if (!start_with(&f, "long line here\r\n   \r\nnext line\r\n")) return;
    command(&f, "set cursorline true");
    press(&f, "g l j");
    check_current_row(&f, 1);
    press(&f, "g g j g s");
    check_current_row(&f, 1);
    press(&f, "g g j g l");
    check_current_row(&f, 1);
    press(&f, "g g j x");
    check_current_row(&f, 1);
    press(&f, "g g j o esc");
    check_current_row(&f, 2);
    press(&f, ";");
    check_current_row(&f, 2);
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
    CHECK(row_is(&g, 1, "   1 \xE2\x86\x92   c\xE2\x8F\x8E"));
    CHECK(row_is(&g, 2, "   2 d")); // the last line has no line break
    CHECK(grid_cell(&g, TEXT_X + 1, 0)->style.fg == f.ed.theme.whitespace.fg);
    command(&f, "set whitespace trailing");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, "   1 a b\xC2\xB7\xC2\xB7") && row_is(&g, 1, "   1     c"));
    fixture_end(&f);
}

// A guide at each indent stop of a line's leading blanks, by the indent unit
// in force. A blank line takes the guides of the shallower of its neighbours.
static void test_view_indent_guides(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    if (!start_with(&f, "if\n    a\n        b\n\n    c\n\nd")) return;

    CHECK(draw(&f, &g, &cursor) && row_is(&g, 1, "   1     a"));
    command(&f, "set indent-guides true");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 1, "   1 \xE2\x94\x82   a"));
    CHECK(row_is(&g, 2, "   2 \xE2\x94\x82   \xE2\x94\x82   b"));
    CHECK(row_is(&g, 3, "   3 \xE2\x94\x82"));
    CHECK(row_is(&g, 5, "   5")); // the block has ended
    CHECK(grid_cell(&g, TEXT_X, 1)->style.fg == f.ed.theme.indent_guide.fg);
    command(&f, "set indent 2");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 1, "   1 \xE2\x94\x82 \xE2\x94\x82 a"));
    // Where ambiguous characters are wide the guides are ASCII, one cell.
    command(&f, "set ambiguous-width wide");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 1, "   1 | | a"));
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
    CHECK(sel_is(&f, "5-7"));
    CHECK(draw(&f, &g, &cursor));
    CHECK(style_at(&g, TEXT_X, 0, style_over(t->text, t->search_match)));
    CHECK(style_at(&g, TEXT_X + 1, 0, style_over(t->text, t->search_match)));
    CHECK(style_at(&g, TEXT_X + 2, 0, t->text));
    CHECK(style_at(&g, TEXT_X, 1, style_over(t->text, t->search_match)));
    // The match that is selected looks selected (keeping the text's foreground).
    CHECK(style_at(&g, TEXT_X + 5, 0, style_over(t->text, t->selection)));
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
    CHECK(row_is(&g, 2, "   1 short"));
    CHECK(row_is(&g, 3, "   2   " X10 X10 "xxx"));
    CHECK(row_is(&g, 4, "       \xE2\x86\xAA xxxxxxx"));
    CHECK(grid_cell(&g, TEXT_X, 1)->style.fg == t->overflow.fg);
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 10 && cy == 1);
    CHECK(style_at(&g, 25, 1, style_over(t->text, t->cursorline)));
    CHECK(style_at(&g, TEXT_X + 9, 4, style_over(t->text, t->ruler)));
    // A cell is read as what is drawn there.
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, TEXT_X + 2, 1, true) == 25);
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, TEXT_X, 1, true) == 25);
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, 29, 0, true) == 24);
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, 29, 1, true) == 34);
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
    CHECK(row_is(&g, 5, "   1 end"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 16 && cy == 4);
    press(&f, "g g");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_offset == 0);
    CHECK(row_is(&g, 0, "   1 abcd abcd abcd abcd abcd"));
    fixture_end(&f);
}

// A diagnostic at the end of a line, or of the text, covers no character:
// it is shown on a cell of its own there.
static void test_view_diagnostic_at_line_end(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    Diagnostic items[2] = {
        {.from = 2, .to = 2, .severity = DIAGNOSTIC_ERROR, .message = S_INIT("missing ;")},
        {.from = 5, .to = 5, .severity = DIAGNOSTIC_WARNING, .message = S_INIT("no line break")}};

    if (!start_with(&f, "ab\ncd")) return;
    CHECK(diagnostics_set(&f.ed.doc->diagnostics, 0, items, 2, 5) == CX_OK);
    CHECK(draw(&f, &g, &cursor));
    CHECK(grid_cell(&g, TEXT_X + 2, 0)->style.attrs & ATTR_UNDERLINES);
    CHECK(grid_cell(&g, TEXT_X + 2, 1)->style.attrs & ATTR_UNDERLINES);
    CHECK(!(grid_cell(&g, TEXT_X + 1, 0)->style.attrs & ATTR_UNDERLINES));
    CHECK(!(grid_cell(&g, TEXT_X + 3, 0)->style.attrs & ATTR_UNDERLINES));
    fixture_end(&f);
}

// A diagnostic that began above the view and reaches into it is drawn
// there, among others that do not.
static void test_view_diagnostic_from_above(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    StrBuf text;
    Diagnostic items[3] = {
        {.from = 0, .to = 80, .severity = DIAGNOSTIC_WARNING, .message = S_INIT("long")},
        {.from = 3, .to = 4, .severity = DIAGNOSTIC_ERROR, .message = S_INIT("short")},
        {.from = 6, .to = 7, .severity = DIAGNOSTIC_ERROR, .message = S_INIT("short")}};
    int i;

    if (!fixture_start(&f)) return;
    strbuf_init(&text, &f.perm);
    for (i = 0; i < 30; i++) CHECK(strbuf_append(&text, S("ab\n")) == CX_OK);
    CHECK(command_insert_text(&f.ed, strbuf_str(&text)) == CX_OK);
    CHECK(diagnostics_set(&f.ed.doc->diagnostics, 0, items, 3, 90) == CX_OK);
    press(&f, "g g 2 0 j");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line > 10);
    CHECK(grid_cell(&g, TEXT_X, 0)->style.attrs & ATTR_UNDERLINES);
    fixture_end(&f);
}

// One line of 1 MB: "0123456789" over and over.
#define LONG_LEN 1048580

// Starts an editor holding the line of LONG_LEN bytes, with the cursor on
// its last character.
static bool start_long_line(Fixture *f) {
    StrBuf text;
    isize i;
    bool ok = true;
    if (!fixture_start(f)) return false;
    strbuf_init(&text, &f->perm);
    for (i = 0; i < LONG_LEN / 10 && ok; i++) ok = strbuf_append(&text, S("0123456789")) == CX_OK;
    press(f, "i");
    CHECK(ok && command_insert_text(&f->ed, strbuf_str(&text)) == CX_OK);
    press(f, "esc g l");
    return ok;
}

// The end of a line of 1 MB, scrolled to sideways, is drawn from where it is
// shown, with the cursor's column, as the view goes on from what it worked
// out last frame: through typing at the end, moving back, and an edit
// before what is shown.
static void test_view_long_line(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    i32 cx = -1, cy = -1;

    if (!start_long_line(&f)) return;
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1<5678901234567890123456789"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 29 && row_has(&g, 6, "1:1048580/1"));
    press(&f, "A");
    type(&f, "xyz");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1<901234567890123456789xyz"));
    CHECK(row_has(&g, 6, "1:1048584/1")); // the cursor is past the "z"
    press(&f, "2 0 h");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1<901234567890123456789xyz"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 9 && row_has(&g, 6, "1:1048564/1"));
    press(&f, "3 0 h");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1<345678901234567890123456>"));
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == 5 && row_has(&g, 6, "1:1048534/1"));
    // A wide character at the start: every column after it moves by one less
    // than its bytes.
    press(&f, "g h i");
    type(&f, "\xE6\x97\xA5");
    press(&f, "esc g l");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1<8901234567890123456789xyz"));
    CHECK(row_has(&g, 6, "1:1048585/1"));
    press(&f, "g h");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 \xE6\x97\xA5" "0123456789012345678901>"));
    fixture_end(&f);
}

// With soft wrap, the end of a line of 1 MB is drawn in its last rows, and
// stays right as text is typed there.
static void test_view_long_line_wrapped(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!start_long_line(&f)) return;
    command(&f, "set soft-wrap true");
    // The first row holds 25 characters, each continuation 23, but that a
    // row starts at every multiple of WRAP_ANCHOR_BYTES: the last of those
    // is four characters before the line's end, and the row before it is
    // cut short there.
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 5, "     \xE2\x86\xAA 6789"));
    CHECK(row_is(&g, 4, "     \xE2\x86\xAA 0123456789012345"));
    CHECK(row_is(&g, 3, "     \xE2\x86\xAA 78901234567890123456789"));
    CHECK(row_has(&g, 6, "1:1048580/1"));
    press(&f, "A");
    type(&f, "xyz");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 5, "     \xE2\x86\xAA 6789xyz"));
    CHECK(row_has(&g, 6, "1:1048584/1"));
    fixture_end(&f);
}

// What a frame worked out of a wrapped line is offered to whoever walks its
// rows, while the text before it is as it was, and not after an edit there.
static void test_view_row_hint(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    isize pos, hint;
    i32 wrap_at;

    if (!start_long_line(&f)) return;
    command(&f, "set soft-wrap true");
    pos = f.ed.doc->text.len - 1;
    wrap_at = view_wrap_width(f.ed.view, f.ed.doc, editor_window_area(&f.ed, f.ed.window).width);
    CHECK(view_row_hint(f.ed.view, f.ed.doc, pos, wrap_at, TAB4) < 0);
    CHECK(draw(&f, &g, &cursor));
    hint = view_row_hint(f.ed.view, f.ed.doc, pos, wrap_at, TAB4);
    CHECK(hint > 1000 && hint <= pos);
    CHECK(wrap_row_start(f.ed.doc->text, pos, hint, wrap_at, TAB4, NULL) ==
          wrap_row_start(f.ed.doc->text, pos, -1, wrap_at, TAB4, NULL));
    CHECK(view_row_hint(f.ed.view, f.ed.doc, pos, wrap_at + 1, TAB4) < 0);
    CHECK(view_row_hint(f.ed.view, f.ed.doc, 0, wrap_at, TAB4) < 0);

    press(&f, "g h i");
    type(&f, "xyz");
    press(&f, "esc g l");
    pos = f.ed.doc->text.len - 1;
    CHECK(view_row_hint(f.ed.view, f.ed.doc, pos, wrap_at, TAB4) < 0);
    CHECK(draw(&f, &g, &cursor));
    CHECK(view_row_hint(f.ed.view, f.ed.doc, pos, wrap_at, TAB4) > 1000);
    fixture_end(&f);
}

// The first frame at the end of one line of 1 MB, and scrolling and moving
// up in it after that, look at the rows shown or moved and those back to the
// forced row start before them (some 1,400 rows apart here), not at the
// rows before that: the rows looked at are counted, and the line has some
// 45,000.
static void test_view_long_line_up(void) {
    static Fixture f; // too big for the stack
    static const char *const UP[] = {"C-y", "C-u", "pageup", "k", "C-y"};
    Grid g;
    ViewCursor cursor;
    isize first, i, k;
    i32 wrap_at;

    if (!start_long_line(&f)) return;
    command(&f, "set soft-wrap true");
    CHECK(draw(&f, &g, &cursor));
    first = f.ed.view->rows.walked;
    CHECK(first < 2000);
    wrap_at = view_wrap_width(f.ed.view, f.ed.doc, editor_window_area(&f.ed, f.ed.window).width);
    for (k = 0; k < (isize)ARRAY_COUNT(UP); k++) {
        for (i = 0; i < 12; i++) {
            Rope text = f.ed.doc->text;
            isize top;
            i32 x, y;
            press(&f, UP[k]);
            CHECK(draw(&f, &g, &cursor) && find_cursor(&f, &g, &x, &y));
            top = rope_line_to_byte(text, f.ed.view->top_line) + f.ed.view->top_offset;
            CHECK(wrap_row_start(text, top, -1, wrap_at, TAB4, NULL) == top);
        }
    }
    CHECK(f.ed.view->rows.walked - first < 2000);
    fixture_end(&f);
}

// Inlay hints are drawn among the text in their style, never selected; the
// cursor steps over them from character to character, a click on one is a
// click on the character after it, and soft wrap moves one to the next row
// with that character.
static void test_view_inlay_hints(void) {
    static Fixture f; // too big for the stack
    static const InlayHint HINTS[] = {{1, S_INIT(": T"), INLAY_HINT_TYPE, false, false},
                                      {3, S_INIT("p:"), INLAY_HINT_PARAMETER, false, true},
                                      {5, S_INIT("= 1"), INLAY_HINT_OTHER, true, false}};
    static const InlayHint WRAPPED[] = {{22, S_INIT("zz:"), INLAY_HINT_OTHER, false, true}};
    Grid g;
    ViewCursor cursor;
    i32 cx = -1, cy = -1, wrap_at, prefix;

    if (!start_with(&f, "ab cd\nxy")) return;
    CHECK(inlay_hints_set(&f.ed.doc->inlay_hints, f.ed.scratch, HINTS, 3, f.ed.doc->text,
                          false) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "a: Tb p: cd = 1"));
    CHECK(grid_cell(&g, TEXT_X + 1, 0)->style.fg == f.ed.theme.inlay_hint.fg);
    CHECK(grid_cell(&g, TEXT_X + 1, 0)->style.attrs & ATTR_ITALIC);
    CHECK(find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X);
    press(&f, "l");
    CHECK(draw(&f, &g, &cursor) && find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 4);
    press(&f, "l l");
    CHECK(draw(&f, &g, &cursor) && find_cursor(&f, &g, &cx, &cy) && cx == TEXT_X + 9);
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, TEXT_X + 2, 0, false) == 1);
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, TEXT_X + 7, 0, false) == 3);
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, TEXT_X + 10, 0, false) == 4);
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, TEXT_X + 12, 0, false) == 5);
    press(&f, "x");
    CHECK(draw(&f, &g, &cursor));
    CHECK(grid_cell(&g, TEXT_X, 0)->style.bg == f.ed.theme.selection.bg);
    CHECK(grid_cell(&g, TEXT_X + 1, 0)->style.bg != f.ed.theme.selection.bg);
    fixture_end(&f);

    if (!start_with(&f, "aaaaaaaaaa bbbbbbbbbb cc")) return;
    command(&f, "set soft-wrap true");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "bbbbbbbbbb cc"));
    CHECK(inlay_hints_set(&f.ed.doc->inlay_hints, f.ed.scratch, WRAPPED, 1, f.ed.doc->text,
                          false) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && !row_has(&g, 0, "zz") && row_has(&g, 1, "zz: cc"));
    wrap_at = view_wrap_width(f.ed.view, f.ed.doc, 30);
    prefix = wrap_prefix(f.ed.doc->text, 0, wrap_at, TAB4);
    CHECK(view_byte_at(f.ed.view, f.ed.doc, 30, TAB4, TEXT_X + prefix + 1, 1, true) == 22);
    press(&f, "g l");
    CHECK(draw(&f, &g, &cursor) && find_cursor(&f, &g, &cx, &cy) && cy == 1);
    CHECK(cx == TEXT_X + prefix + 5);
    fixture_end(&f);
}

// With `inline-diagnostics`, a line that diagnostics start on ends in the first
// line of the message of the most severe of them, styled by its severity and
// no further than the least severity asked for. It sits after a hint at the
// line's end, goes with the text through an edit, is cut short with an
// ellipsis where the window ends, and under soft wrap takes no further row.
static void test_view_inline_diagnostics(void) {
    static Fixture f; // too big for the stack
    static const Diagnostic ITEMS[] = {
        {.from = 0, .to = 2, .severity = DIAGNOSTIC_INFO, .message = S_INIT("fine\nmore")},
        {.from = 3, .to = 4, .severity = DIAGNOSTIC_WARNING, .message = S_INIT("careful")},
        {.from = 6, .to = 7, .severity = DIAGNOSTIC_ERROR, .message = S_INIT("broken")},
        {.from = 9, .to = 10, .severity = DIAGNOSTIC_INFO, .message = S_INIT("one\ntwo")}};
    static const InlayHint HINT[] = {{5, S_INIT("h:"), INLAY_HINT_OTHER, true, false}};
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "ab cd\nxy\nlast")) return;
    CHECK(diagnostics_set(&f.ed.doc->diagnostics, 0, ITEMS, 4, 13) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && !row_has(&g, 0, "careful"));
    command(&f, "set inline-diagnostics warning");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "ab cd  careful") && row_has(&g, 1, "xy  broken"));
    CHECK(!row_has(&g, 2, "one"));
    CHECK(grid_cell(&g, TEXT_X + 7, 0)->style.fg == f.ed.theme.diagnostic[DIAGNOSTIC_WARNING].fg);
    command(&f, "set inline-diagnostics info");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "last  one") && !row_has(&g, 2, "two"));
    command(&f, "set inline-diagnostics off");
    CHECK(draw(&f, &g, &cursor) && !row_has(&g, 1, "broken"));

    command(&f, "set inline-diagnostics error");
    CHECK(inlay_hints_set(&f.ed.doc->inlay_hints, f.ed.scratch, HINT, 1, f.ed.doc->text,
                          false) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "ab cd h:") && !row_has(&g, 0, "careful"));
    command(&f, "set inline-diagnostics warning");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "ab cd h:  careful"));
    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "Xab cd  careful"));
    CHECK(row_has(&g, 1, "xy  broken"));
    fixture_end(&f);

    if (!start_with(&f, "ab cd\nxy")) return;
    CHECK(diagnostics_set(&f.ed.doc->diagnostics, 0, ITEMS, 2, 8) == CX_OK);
    command(&f, "set inline-diagnostics hint");
    editor_resize(&f.ed, 14, 10);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "ab cd  c\xE2\x80\xA6"));
    command(&f, "set soft-wrap true");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "ab cd  c\xE2\x80\xA6") && row_has(&g, 1, "xy"));
    fixture_end(&f);
}

// Decorations (core/decoration.h) on the grid: a style over a stretch, the
// one of the highest priority and then of the highest namespace over the
// others; text after a line's end; text over the cells of the text; a sign in
// a gutter column that is there only while there is a sign. They go with the
// text through an edit, its undo and its redo, and clearing a namespace takes
// away its own and no others.
static void test_view_decorations(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    Decorations *marks;
    Decoration d;
    Color keyword, string;
    i32 mine, other;

    if (!start_with(&f, "abc def\nxy\n")) return;
    marks = &f.ed.doc->decorations;
    mine = editor_decoration_namespace(&f.ed);
    other = editor_decoration_namespace(&f.ed);
    CHECK(mine != other);
    d = (Decoration){.from = 4, .to = 7, .ns = mine, .kind = DECORATION_STYLE};
    d.style = theme_scope_for(&f.ed.theme, S("keyword"));
    keyword = f.ed.theme.scopes[d.style].style.fg;
    CHECK(decoration_add(marks, &d, 11) == CX_OK);
    CHECK(draw(&f, &g, &cursor));
    CHECK(grid_cell(&g, TEXT_X + 4, 0)->style.fg == keyword);
    CHECK(grid_cell(&g, TEXT_X + 2, 0)->style.fg == f.ed.theme.text.fg);

    d = (Decoration){.from = 5, .to = 6, .ns = other, .kind = DECORATION_STYLE};
    d.style = theme_scope_for(&f.ed.theme, S("string"));
    string = f.ed.theme.scopes[d.style].style.fg;
    CHECK(decoration_add(marks, &d, 11) == CX_OK);
    d.from = 6;
    d.to = 7;
    d.priority = -1;
    CHECK(decoration_add(marks, &d, 11) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && keyword != string);
    CHECK(grid_cell(&g, TEXT_X + 4, 0)->style.fg == keyword);
    CHECK(grid_cell(&g, TEXT_X + 5, 0)->style.fg == string);
    CHECK(grid_cell(&g, TEXT_X + 6, 0)->style.fg == keyword);

    d = (Decoration){.ns = mine, .kind = DECORATION_EOL, .text = S("blame"), .style = d.style};
    CHECK(decoration_add(marks, &d, 11) == CX_OK);
    d = (Decoration){.from = 1, .to = 1, .ns = other, .kind = DECORATION_OVERLAY, .text = S("ZZ")};
    CHECK(decoration_add(marks, &d, 11) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "aZZ def  blame"));
    CHECK(grid_cell(&g, TEXT_X + 9, 0)->style.fg == string);

    d = (Decoration){.from = 8, .to = 10, .ns = other, .kind = DECORATION_SIGN, .text = S("S")};
    CHECK(decoration_add(marks, &d, 11) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && cell_is(&g, 1, 1, "S"));
    CHECK(row_has(&g, 1, "1 xy") && cell_is(&g, TEXT_X + 1, 0, "a"));

    press(&f, "i");
    type(&f, "X");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "XaZZ def  blame") && cell_is(&g, 1, 1, "S"));
    CHECK(grid_cell(&g, TEXT_X + 1 + 6, 0)->style.fg == string);
    press(&f, "u");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, " aZZ def  blame"));
    CHECK(grid_cell(&g, TEXT_X + 1 + 5, 0)->style.fg == string);
    press(&f, "U");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "XaZZ def  blame"));
    CHECK(grid_cell(&g, TEXT_X + 1 + 6, 0)->style.fg == string);

    decoration_clear(marks, other);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, " Xabc def  blame"));
    CHECK(cell_is(&g, TEXT_X, 0, "X") && grid_cell(&g, TEXT_X + 6, 0)->style.fg == keyword);
    fixture_end(&f);
}

// With ViewGutters.reserve_signs set, the sign column is kept reserved before
// any DECORATION_SIGN arrives so adding signs does not shift the text column
// or change soft-wrap width.
static void test_view_reserve_signs(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    Decoration d;
    i32 wrap_before, wrap_after, ns;

    if (!start_with(&f, "abc def\nxy\n")) return;
    f.ed.gutters.reserve_signs = true;
    wrap_before = view_wrap_width(f.ed.view, f.ed.doc, 30);
    CHECK(wrap_before == 30 - (TEXT_X + 1));
    CHECK(draw(&f, &g, &cursor) && cell_is(&g, TEXT_X + 1, 0, "a"));

    ns = editor_decoration_namespace(&f.ed);
    d = (Decoration){.from = 8, .to = 10, .ns = ns, .kind = DECORATION_SIGN, .text = S("S")};
    CHECK(decoration_add(&f.ed.doc->decorations, &d, 11) == CX_OK);
    wrap_after = view_wrap_width(f.ed.view, f.ed.doc, 30);
    CHECK(wrap_after == wrap_before);
    CHECK(draw(&f, &g, &cursor) && cell_is(&g, TEXT_X + 1, 0, "a") && cell_is(&g, 1, 1, "S"));

    decoration_clear(&f.ed.doc->decorations, ns);
    CHECK(view_wrap_width(f.ed.view, f.ed.doc, 30) == wrap_before);
    CHECK(draw(&f, &g, &cursor) && cell_is(&g, TEXT_X + 1, 0, "a"));
    fixture_end(&f);
}

void test_view(void) {
    test_view_reserve_signs();
    test_view_decorations();
    test_view_inline_diagnostics();
    test_view_inlay_hints();
    test_view_long_line_up();
    test_view_row_hint();
    test_view_diagnostic_at_line_end();
    test_view_diagnostic_from_above();
    test_view_long_line();
    test_view_long_line_wrapped();
    test_view_soft_wrap();
    test_view_soft_wrap_scroll();
    test_view_no_width();
    test_view_invalid_utf8();
    test_view_binary_file();
    test_view_wide_at_edge();
    test_view_label_fits();
    test_view_ambiguous_width();
    test_view_edge_marks();
    test_view_cursor_on_tab();
    test_view_cursorline_and_rulers();
    test_view_cursorcolumn();
    test_view_gutters();
    test_view_line_numbers();
    test_view_whitespace_line_number();
    test_view_whitespace();
    test_view_indent_guides();
    test_view_matching_bracket();
    test_view_search_matches();
    test_view_search_dismissed();
}
