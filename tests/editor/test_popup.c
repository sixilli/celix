// The popup: a box of text at the cursor, wrapped, placed by the room there
// is, scrolled with keys of its own and put away by any other.
#include "editor/popup.h"

#include "core/str.h"
#include "editor/menu.h"

#include "editor_fixture.h"

#define TOP_LEFT "\xE2\x94\x8C"

// True if any row of the drawn frame contains `part`.
static bool frame_has(const Fixture *f, const Grid *g, const char *part) {
    i32 y;
    for (y = 0; y < f->ed.height; y++) {
        char row[512];
        if (row_text(g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

static void show(Fixture *f, const char *text) {
    CHECK(popup_show(&f->ed, str_from_cstr(text)) == CX_OK);
}

// Shows `label` as the signature of the call whose "(" has just been typed.
static void show_signature(Fixture *f, const char *label, isize from, isize to) {
    isize head = selection_primary(&f->ed.doc->selection).head;
    CHECK(popup_show_signature(&f->ed, str_from_cstr(label), from, to, head - 1) == CX_OK);
}

static Status accept_nothing(Editor *ed, const MenuItem *item) {
    (void)ed;
    (void)item;
    return CX_OK;
}

// Opens a menu of three items for the two characters just typed, and shows
// what is said of the first beside it.
static void open_menu(Fixture *f) {
    isize head = selection_primary(&f->ed.doc->selection).head;
    Menu *m = &f->ed.menu;
    CHECK(menu_begin(m, accept_nothing, NULL) == CX_OK &&
          menu_add(m, S("docs"), S(""), 0) == CX_OK && menu_add(m, S("dot"), S(""), 1) == CX_OK &&
          menu_add(m, S("double"), S(""), 2) == CX_OK);
    CHECK(menu_show(&f->ed, head - 2) == CX_OK && m->shown);
    show(f, "int docs");
}

void test_popup(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    i32 x = 0, y = 0;
    const Cell *corner;
    char lines[400] = "";
    int i;

    if (!start_with(&f, "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\n")) return;
    editor_resize(&f.ed, 40, 12);

    // Below the cursor, from its column, in the theme's styles.
    show(&f, "hello world");
    CHECK(draw(&f, &g, &cursor) && find_cursor(&f, &g, &x, &y) && y == 0);
    corner = grid_cell_const(&g, x, 1);
    CHECK(str_eq(grid_cell_text(&g, corner), S(TOP_LEFT)));
    CHECK(style_eq(corner->style, f.ed.theme.popup_border));
    CHECK(row_has(&g, 2, "hello world") && row_has(&g, 3, "\xE2\x94\x98"));
    CHECK(style_eq(grid_cell_const(&g, x + 2, 2)->style, f.ed.theme.popup));
    CHECK(str_eq(grid_cell_text(&g, grid_cell_const(&g, x + 2, 2)), S("h")));

    // Near the bottom, where there is more room above: above.
    popup_hide(&f.ed);
    press(&f, "8 j");
    show(&f, "hello world");
    CHECK(draw(&f, &g, &cursor) && find_cursor(&f, &g, &x, &y) && y >= 7);
    CHECK(row_has(&g, y - 2, "hello world") && row_has(&g, y - 3, TOP_LEFT));
    CHECK(row_has(&g, y, "nine"));

    // Any key not the popup's puts it away and does what it always does.
    press(&f, "k");
    CHECK(!f.ed.popup.shown && sel_is(&f, "34-35"));
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "hello world"));
    // Escape puts it away and does nothing else.
    show(&f, "hello world");
    press(&f, "esc");
    CHECK(!f.ed.popup.shown && sel_is(&f, "34-35") && f.ed.mode == MODE_NORMAL);

    // Wrapped to the screen, between words.
    press(&f, "g g");
    editor_resize(&f.ed, 20, 12);
    show(&f, "alpha beta gamma delta epsilon zeta eta theta");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "alpha beta gamma"));
    CHECK(row_is(&g, 3, "\xE2\x94\x82 delta epsilon    \xE2\x94\x82"));
    CHECK(row_has(&g, 4, "zeta eta theta") && row_has(&g, 5, "\xE2\x94\x98"));

    // No room for a frame and a row, above or below, or for a column: not
    // drawn, and still up.
    editor_resize(&f.ed, 30, 4);
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, TOP_LEFT) && f.ed.popup.shown);
    editor_resize(&f.ed, 3, 12);
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, TOP_LEFT) && f.ed.popup.shown);

    // More than fits: scrolled by half a box with its keys, no further
    // than the text goes, and how far it has got shown in the frame.
    editor_resize(&f.ed, 40, 12);
    for (i = 1; i <= 30; i++) {
        snprintf(lines + strlen(lines), sizeof lines - strlen(lines), "%sline %d", i > 1 ? "\n" : "",
                 i);
    }
    show(&f, lines);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "line 1") && row_has(&g, 9, "7/30"));
    press(&f, "C-d");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "line 4") && row_has(&g, 9, "10/30"));
    press(&f, "C-u");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "line 1"));
    for (i = 0; i < 12; i++) press(&f, "pagedown");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "line 24") && row_has(&g, 9, "30/30"));
    CHECK(f.ed.popup.shown && sel_is(&f, "0-1"));

    // Its keys are bound like any others'.
    CHECK(load_config(&f, "[keys.popup]\nC-n = \"popup_scroll_up\"\n"));
    press(&f, "C-n");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "line 21") && f.ed.popup.shown);
    popup_hide(&f.ed);

    // A signature: in insert mode only, above the cursor's line whatever the
    // room below, with the marked part in its own style, left up while
    // typing goes on in the call, and put away as the cursor leaves it.
    editor_resize(&f.ed, 40, 12);
    press(&f, "g g 5 j i");
    type(&f, "f(");
    show_signature(&f, "f(int a, int b)", 2, 7);
    CHECK(draw(&f, &g, &cursor) && cursor.visible);
    CHECK(row_has(&g, cursor.y - 2, "f(int a, int b)") && row_has(&g, cursor.y - 3, TOP_LEFT));
    CHECK(style_eq(grid_cell_const(&g, cursor.x + 2, cursor.y - 2)->style, f.ed.theme.popup));
    CHECK(style_eq(grid_cell_const(&g, cursor.x + 4, cursor.y - 2)->style, f.ed.theme.popup_active));
    type(&f, "x");
    CHECK(f.ed.signature.shown && draw(&f, &g, &cursor) &&
          row_has(&g, cursor.y - 2, "f(int a, int b)"));
    // On the first row there is no room above: not drawn, and still up.
    press(&f, "esc");
    CHECK(!f.ed.signature.shown && f.ed.mode == MODE_NORMAL);
    press(&f, "g g i");
    type(&f, "f(");
    show_signature(&f, "f(int a)", 2, 5);
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, TOP_LEFT) && f.ed.signature.shown);
    // Closing the call, or leaving it by moving, puts it away.
    type(&f, ")");
    CHECK(!f.ed.signature.shown);
    type(&f, "(");
    show_signature(&f, "f(int a)", 2, 5);
    press(&f, "left");
    CHECK(!f.ed.signature.shown);
    // A text popup is not drawn in insert mode without a menu, nor does a
    // signature show in normal mode.
    show(&f, "hello world");
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "hello world"));
    popup_hide(&f.ed);
    show_signature(&f, "f(int a)", 2, 5);
    press(&f, "esc");
    CHECK(!f.ed.signature.shown);

    // A call typed with the menu up: the menu at the cursor, what is said of
    // its item beside it, and the signature above the cursor's line, each in
    // its own place. With the menu above the line, the signature goes above
    // the menu.
    editor_resize(&f.ed, 60, 12);
    command(&f, "set scrolloff 0");
    press(&f, "g g 3 j o");
    type(&f, "f(");
    show_signature(&f, "f(int a, int b)", 2, 7);
    type(&f, "do");
    open_menu(&f);
    CHECK(draw(&f, &g, &cursor) && cursor.visible && f.ed.menu.y == cursor.y + 1);
    CHECK(row_has(&g, cursor.y - 2, "f(int a, int b)") && row_has(&g, f.ed.menu.y + 1, "│ int docs"));
    corner = grid_cell_const(&g, f.ed.menu.x + f.ed.menu.width, f.ed.menu.y);
    CHECK(str_eq(grid_cell_text(&g, corner), S(TOP_LEFT)));
    press(&f, "esc 5 j o");
    type(&f, "f(");
    show_signature(&f, "f(int a, int b)", 2, 7);
    type(&f, "do");
    open_menu(&f);
    CHECK(draw(&f, &g, &cursor) && f.ed.menu.y + f.ed.menu.height == cursor.y);
    CHECK(row_has(&g, f.ed.menu.y - 2, "f(int a, int b)") &&
          row_has(&g, f.ed.menu.y + 1, "│ int docs"));
    press(&f, "esc");

    // A move of the cursor that no key made, as an answer from a language
    // server does, puts it away when the frame is drawn.
    {
        Range moved = range_new(4, 5);
        show(&f, "hello world");
        CHECK(editor_select(&f.ed, &moved, 1, 0) == CX_OK && f.ed.popup.shown);
        CHECK(draw(&f, &g, &cursor) && !f.ed.popup.shown);
    }

    fixture_end(&f);
}
