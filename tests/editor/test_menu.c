// The menu: a list at the cursor in insert mode, narrowed by what is typed of
// the word it is for, with keys of its own, put away when the cursor leaves
// the word.
#include "editor/menu.h"

#include "core/str.h"

#include "editor_fixture.h"

static i64 accepted;
static int selections;

static Status on_accept(Editor *ed, const MenuItem *item) {
    (void)ed;
    accepted = item->data;
    return CX_OK;
}

static Status on_select(Editor *ed, const MenuItem *item) {
    (void)ed;
    (void)item;
    selections++;
    return CX_OK;
}

// Fills the menu with three names and shows it for the word that starts at
// `from`.
static void open_menu(Fixture *f, isize from) {
    CHECK(menu_begin(&f->ed.menu, on_accept, on_select) == CX_OK);
    CHECK(menu_add(&f->ed.menu, S("print"), S(""), 10) == CX_OK);
    CHECK(menu_add(&f->ed.menu, S("printf"), S(""), 11) == CX_OK);
    CHECK(menu_add(&f->ed.menu, S("puts (stdio)"), S("puts"), 12) == CX_OK);
    CHECK(menu_show(&f->ed, from) == CX_OK);
}

void test_menu(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!start_with(&f, "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\n")) return;
    editor_resize(&f.ed, 40, 12);

    // Below the cursor, every item matching what has been typed, best first
    // (the least left over), the first selected and the opener told of it.
    press(&f, "o");
    type(&f, "p");
    selections = 0;
    open_menu(&f, 4);
    CHECK(f.ed.menu.shown && f.ed.menu.match_count == 3 && selections == 1);
    CHECK(draw(&f, &g, &cursor) && cursor.y == 1);
    CHECK(row_has(&g, 2, "puts (stdio)") && row_has(&g, 3, " print") &&row_has(&g, 4, "printf"));
    CHECK(style_eq(grid_cell_const(&g, f.ed.menu.x + 1, 2)->style, f.ed.theme.menu_selected));
    CHECK(style_eq(grid_cell_const(&g, f.ed.menu.x + 1, 3)->style, f.ed.theme.menu));

    // Narrowed as the word is typed on; moved through with its keys.
    type(&f, "r");
    CHECK(f.ed.menu.shown && f.ed.menu.match_count == 2 && selections == 2);
    press(&f, "C-n");
    CHECK(menu_selected_item(&f.ed.menu)->data == 11 && selections == 3);
    press(&f, "C-n");
    CHECK(menu_selected_item(&f.ed.menu)->data == 10);
    press(&f, "up");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "print") && !row_has(&g, 4, "puts"));
    CHECK(style_eq(grid_cell_const(&g, f.ed.menu.x + 1, 3)->style, f.ed.theme.menu_selected));
    // Accepting puts it away and tells the opener, in insert mode still.
    accepted = -1;
    press(&f, "enter");
    CHECK(accepted == 11 && !f.ed.menu.shown && f.ed.mode == MODE_INSERT);
    CHECK(text_is(&f, "one\npr\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\n"));

    // Put away by what leaves the word: a character not of it, the cursor
    // going back past its start, nothing matching, the menu's own key to
    // close, and leaving insert mode.
    open_menu(&f, 4);
    type(&f, " ");
    CHECK(!f.ed.menu.shown && f.ed.mode == MODE_INSERT);
    press(&f, "backspace");
    open_menu(&f, 4);
    press(&f, "left left left");
    CHECK(!f.ed.menu.shown);
    press(&f, "right right right");
    open_menu(&f, 4);
    type(&f, "z");
    CHECK(!f.ed.menu.shown);
    press(&f, "backspace");
    open_menu(&f, 4);
    CHECK(f.ed.menu.shown);
    press(&f, "C-c");
    CHECK(!f.ed.menu.shown && f.ed.mode == MODE_INSERT);
    open_menu(&f, 4);
    press(&f, "esc");
    CHECK(!f.ed.menu.shown && f.ed.mode == MODE_NORMAL);
    // Not shown for a cursor outside the word it is for.
    press(&f, "i");
    open_menu(&f, 8);
    CHECK(!f.ed.menu.shown);
    press(&f, "esc");

    // Above the cursor where there is more room there, under the word's start.
    press(&f, "8 j A");
    type(&f, " p");
    open_menu(&f, rope_line_to_byte(f.ed.doc->text, 9) + 5);
    CHECK(draw(&f, &g, &cursor) && cursor.y > 5);
    CHECK(f.ed.menu.height == 3 && f.ed.menu.y == cursor.y - 3);
    CHECK(row_has(&g, cursor.y - 3, "puts") && row_has(&g, cursor.y - 1, "printf"));
    CHECK(f.ed.menu.x + 1 == cursor.x - 1);

    // Its keys are bound like any others'.
    CHECK(load_config(&f, "[keys.menu]\nC-j = \"menu_next\"\n"));
    press(&f, "C-j");
    CHECK(f.ed.menu.shown && menu_selected_item(&f.ed.menu)->data == 10);
    press(&f, "esc");

    fixture_end(&f);
}
