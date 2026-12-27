#include "editor/preview.h"

#include "editor_fixture.h"

#define TREE "celix_preview_tree"

static const char *const ENTRIES[] = {
    TREE "/",
    TREE "/dir/",
    TREE "/lines.txt=l1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\nl10\nl11\nl12\nl13\nl14\nl15\n",
    TREE "/short.txt=just one line\n",
};

// A picker of paths, each item's number the line it leads to (from 0; -1
// for none).
static Status place_of_path(Editor *ed, const PickerItem *item, PickerPlace *out) {
    (void)ed;
    *out = (PickerPlace){0, item->text, (isize)item->data, 0};
    return CX_OK;
}

static Status accept_nothing(Editor *ed, const PickerItem *item) {
    (void)ed;
    (void)item;
    return CX_OK;
}

static void open_paths(Fixture *f) {
    CHECK(picker_begin(&f->ed.picker, "Paths", accept_nothing) == CX_OK);
    f->ed.picker.place = place_of_path;
    CHECK(picker_add(&f->ed.picker, S(TREE "/lines.txt"), 11) == CX_OK);
    CHECK(picker_add(&f->ed.picker, S(TREE "/short.txt"), -1) == CX_OK);
    CHECK(picker_add(&f->ed.picker, S(TREE "/dir"), 0) == CX_OK);
    CHECK(picker_add(&f->ed.picker, S(TREE "/binary.bin"), 0) == CX_OK);
    CHECK(picker_add(&f->ed.picker, S(TREE "/big.txt"), 0) == CX_OK);
    CHECK(picker_add(&f->ed.picker, S(TREE "/missing.txt"), 0) == CX_OK);
    CHECK(editor_open_picker(&f->ed, NULL) == CX_OK);
}

// The row of the frame whose text holds `part`, or -1.
static i32 row_with(const Grid *g, const char *part) {
    char row[512];
    i32 y;
    for (y = 0; y < g->height; y++) {
        if (row_text(g, y, row) && strstr(row, part)) return y;
    }
    return -1;
}

// Without an event loop the file is read there and then: shown beside the
// list, its line in view and marked; what is not text is a note.
static void test_preview_files(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    StrBuf big;
    i32 y, x;
    isize i;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 100, 16);
    CHECK(test_make_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    strbuf_init(&big, &f.check);
    for (i = 0; i <= (isize)(PREVIEW_MAX_BYTES / 8); i++) {
        CHECK(strbuf_append(&big, S("1234567\n")) == CX_OK);
    }
    CHECK(test_write_file(&f.check, S(TREE "/big.txt"), strbuf_str(&big)));
    CHECK(test_write_file(&f.check, S(TREE "/binary.bin"), (Str){(const u8 *)"a\0b", 3}));

    open_paths(&f);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "lines.txt"));
    // Line 12 is in the middle of the view, drawn as the cursor's line is.
    y = row_with(&g, "12 l12");
    CHECK(y > 3 && row_with(&g, "11 l11") == y - 1 && row_with(&g, " 1 l1") < 0);
    for (x = 50; x < g.width && y > 0; x++) {
        const Cell *c = grid_cell_const(&g, x, y);
        if (str_eq(grid_cell_text(&g, c), S("l"))) {
            CHECK(style_eq(c->style, style_over(f.ed.theme.text, f.ed.theme.cursorline)));
            break;
        }
    }
    CHECK(x < g.width);

    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "1 just one line"));
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "A directory"));
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "A binary file"));
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "Too large"));
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "missing.txt") > 0 && row_has(&g, 2, "missing"));

    // Read once: a change on disk is not seen while the picker is open.
    CHECK(test_write_file(&f.check, S(TREE "/short.txt"), S("changed\n")));
    press(&f, "home down");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "just one line"));
    // Off, by the key or the setting: the list has the whole width.
    press(&f, "C-t");
    CHECK(!f.ed.preview.enabled);
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "just one") < 0);
    press(&f, "C-t esc");
    command(&f, "set picker-preview false");
    CHECK(!f.ed.preview.enabled);
    command(&f, "set picker-preview true");
    // Closed and opened again, it reads afresh.
    open_paths(&f);
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "changed"));
    press(&f, "esc");

    // Too narrow a screen has no preview.
    editor_resize(&f.ed, 70, 16);
    open_paths(&f);
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "l12") < 0);
    press(&f, "esc");

    test_remove_file(&f.check, S(TREE "/big.txt"));
    test_remove_file(&f.check, S(TREE "/binary.bin"));
    CHECK(test_remove_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    fixture_end(&f);
}

// One file under two spellings is read once.
static void test_preview_spellings(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;
    isize i, used = 0;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 100, 16);
    CHECK(test_make_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    CHECK(picker_begin(&f.ed.picker, "Paths", accept_nothing) == CX_OK);
    f.ed.picker.place = place_of_path;
    CHECK(picker_add(&f.ed.picker, S(TREE "/lines.txt"), 11) == CX_OK);
    CHECK(picker_add(&f.ed.picker, S(TREE "/dir/../lines.txt"), 11) == CX_OK);
    CHECK(editor_open_picker(&f.ed, NULL) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "12 l12") > 0);
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "12 l12") > 0);
    for (i = 0; i < PREVIEW_KEPT; i++) used += f.ed.preview.files[i].path.len > 0;
    CHECK(used == 1);
    press(&f, "esc");
    CHECK(test_remove_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    fixture_end(&f);
}

// A file that is not UTF-8 is shown as its text, decoded as opening it
// would.
static void test_preview_encodings(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 100, 16);
    CHECK(test_make_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    CHECK(test_write_file(&f.check, S(TREE "/utf16.txt"), S("\xFF\xFE" "c\0" "a\0" "f\0\xE9\0\n\0")));
    CHECK(test_write_file(&f.check, S(TREE "/latin.txt"), S("caf\xE9\n")));
    CHECK(picker_begin(&f.ed.picker, "Paths", accept_nothing) == CX_OK);
    f.ed.picker.place = place_of_path;
    CHECK(picker_add(&f.ed.picker, S(TREE "/utf16.txt"), 0) == CX_OK);
    CHECK(picker_add(&f.ed.picker, S(TREE "/latin.txt"), 0) == CX_OK);
    CHECK(editor_open_picker(&f.ed, NULL) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "1 caf\xC3\xA9") > 0);
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "1 caf\xC3\xA9") > 0);
    press(&f, "esc");
    test_remove_file(&f.check, S(TREE "/utf16.txt"));
    test_remove_file(&f.check, S(TREE "/latin.txt"));
    CHECK(test_remove_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    fixture_end(&f);
}

// An open buffer is shown from its document, unsaved changes and all, in
// the pickers of buffers and of files.
static void test_preview_buffers(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "first\nsecond\n")) return;
    editor_resize(&f.ed, 100, 16);
    CHECK(test_make_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    command(&f, "o " TREE "/short.txt");
    press(&f, "i");
    type(&f, "unsaved ");
    press(&f, "esc");
    command(&f, "n");
    press(&f, "space b b");
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "1 unsaved just one line") > 0);
    press(&f, "esc");
    CHECK(file_picker_open(&f.ed, S(TREE), false) == CX_OK);
    type(&f, "short");
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "1 unsaved just one line") > 0);
    press(&f, "esc");
    command(&f, "bc!");
    command(&f, "bc!");
    CHECK(test_remove_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    fixture_end(&f);
}

// With an event loop the file is read on a worker: "Reading" until it
// comes. A read whose item is left, or whose picker closes, is let go of,
// and an editor that ends meanwhile waits for it.
static void test_preview_background(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor;

    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) return;
    editor_resize(&f.ed, 100, 16);
    CHECK(test_make_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));

    open_paths(&f);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "Reading") && preview_running(&f.ed) == 1);
    CHECK(loop_run(f.loop) == CX_OK && f.wakes == 1 && preview_running(&f.ed) == 0);
    CHECK(draw(&f, &g, &cursor) && row_with(&g, "12 l12") > 0);

    // Moved on before the read is done: the first is cancelled, the last shown.
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && preview_running(&f.ed) == 1);
    press(&f, "down");
    CHECK(draw(&f, &g, &cursor) && preview_running(&f.ed) >= 1);
    CHECK(loop_run(f.loop) == CX_OK && preview_running(&f.ed) == 0);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "A directory"));
    press(&f, "up");
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 2, "Reading"));

    // Closed meanwhile: nothing is kept.
    press(&f, "esc");
    CHECK(loop_run(f.loop) == CX_OK && preview_running(&f.ed) == 0);
    CHECK(f.ed.preview.files[0].path.len == 0 && f.ed.preview.files[1].path.len == 0);

    // The editor ends with a read going.
    open_paths(&f);
    CHECK(draw(&f, &g, &cursor) && preview_running(&f.ed) == 1);
    CHECK(test_remove_tree(&f.check, ENTRIES, ARRAY_COUNT(ENTRIES)));
    fixture_end(&f);
}

void test_preview(void) {
    test_preview_files();
    test_preview_spellings();
    test_preview_encodings();
    test_preview_buffers();
    test_preview_background();
}
