// The file explorer: the working directory as a tree in the side panel.
#include "editor/explorer.h"

#include "core/path.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define ROOT "celix_test_explorer"

static const char *const TREE[] = {
    ROOT "/",
    ROOT "/.git/",
    ROOT "/.gitignore=*.log\n",
    ROOT "/a.txt=a\n",
    ROOT "/b.log=x",
    ROOT "/src/",
    ROOT "/src/main.c=int main;\n",
    ROOT "/src/deep/",
    ROOT "/src/deep/x.c=x\n",
    ROOT "/empty/",
};

// Starts an editor 60 columns wide whose working directory is the tree, made
// afresh below the build directory; `*home` is where to go back to.
static bool start_in_tree(Fixture *f, Str *home) {
    Err err = {0};
    if (!fixture_start(f)) return false;
    editor_resize(&f->ed, 60, 10);
    CHECK(os_cwd(f->ed.perm, home) == CX_OK);
    CHECK(test_remove_all(&f->check, S(ROOT)));
    CHECK(test_make_tree(&f->check, TREE, ARRAY_COUNT(TREE)));
    CHECK(os_chdir(&f->check, S(ROOT), &err) == CX_OK && editor_refresh_cwd(&f->ed) == CX_OK);
    return true;
}

static void end_in_tree(Fixture *f, Str home) {
    Err err = {0};
    CHECK(os_chdir(&f->check, home, &err) == CX_OK);
    CHECK(test_remove_all(&f->check, S(ROOT)));
    fixture_end(f);
}

// True if the entry chosen in the explorer is called `name`.
static bool chosen_is(Fixture *f, const char *name) {
    const Explorer *x = &f->ed.explorer;
    Str have = x->nodes.len > 0 ? x->nodes.items[x->selected].name : (Str){0};
    bool ok = str_eq(have, str_from_cstr(name));
    if (!ok) fprintf(stderr, "  chosen is \"%.*s\"\n", (int)have.len, (const char *)have.ptr);
    return ok;
}

// True if some row of a frame drawn now contains `part`.
static bool screen_has(Fixture *f, const char *part) {
    Grid g;
    ViewCursor cursor;
    char row[512];
    i32 y;
    if (!draw(f, &g, &cursor)) return false;
    for (y = 0; y < g.height; y++) {
        if (row_text(&g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

// True if the command line holds `command`, a space, and `path` with the
// system's separators in place of '/'.
static bool prompt_is(Fixture *f, const char *command, const char *path) {
    char want[256];
    Str have = line_edit_text(&f->ed.prompt);
    isize i, n = snprintf(want, sizeof want, "%s %s", command, path);
    bool ok;
    for (i = (isize)strlen(command); i < n; i++) {
        if (want[i] == '/') want[i] = CX_DIR_SEP;
    }
    ok = f->ed.mode == MODE_PROMPT && str_eq(have, (Str){(const u8 *)want, n});
    if (!ok) fprintf(stderr, "  command line is \"%.*s\"\n", (int)have.len, (const char *)have.ptr);
    return ok;
}

// Nothing is read until the explorer is shown; then the root is listed,
// directories first, without hidden or ignored entries, in a panel left of
// the windows, and each directory is read when it is first opened.
static void test_explorer_tree(void) {
    Fixture f;
    Str home;
    Grid g;
    ViewCursor cursor;
    isize read;
    if (!start_in_tree(&f, &home)) return;
    CHECK(f.ed.explorer.nodes.len == 0 && f.ed.explorer.listing.base == NULL);
    press(&f, "space e e");
    CHECK(f.ed.panel.shown && explorer_focused(&f.ed));
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 0, ROOT));
    CHECK(row_has(&g, 1, "empty") && row_has(&g, 2, "src") && row_has(&g, 3, "a.txt"));
    CHECK(style_eq(grid_cell_const(&g, 2, 1)->style, f.ed.theme.picker_selected));
    CHECK(str_eq(grid_cell_text(&g, grid_cell_const(&g, PANEL_WIDTH_DEFAULT - 1, 1)),
                 grid_line(&g, GRID_LINE_VERTICAL)));
    CHECK(!screen_has(&f, "b.log") && !screen_has(&f, ".gitignore"));

    read = f.ed.explorer.nodes.len;
    press(&f, "j l");
    CHECK(f.ed.explorer.nodes.len == read + 2);
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 3, "deep") && row_has(&g, 4, "main.c") && row_has(&g, 5, "a.txt"));
    press(&f, "h");
    CHECK(!screen_has(&f, "main.c") && chosen_is(&f, "src"));
    press(&f, "l");
    CHECK(f.ed.explorer.nodes.len == read + 2 && screen_has(&f, "main.c"));

    // Hidden entries on request; what is ignored stays out.
    press(&f, "A-h");
    CHECK(screen_has(&f, ".gitignore") && !screen_has(&f, "b.log") && chosen_is(&f, "src"));
    end_in_tree(&f, home);
}

// A file opens in the window, which takes the focus back; so does any key
// the explorer does not bind, which then does what it always does.
static void test_explorer_focus(void) {
    Fixture f;
    Str home;
    if (!start_in_tree(&f, &home)) return;
    press(&f, "space e e j j");
    CHECK(chosen_is(&f, "a.txt"));
    press(&f, "enter");
    CHECK(!explorer_focused(&f.ed) && f.ed.panel.shown && text_is(&f, "a\n"));
    press(&f, "space e f");
    CHECK(explorer_focused(&f.ed));
    press(&f, ":");
    CHECK(f.ed.mode == MODE_PROMPT && !f.ed.panel.focused);
    press(&f, "esc space e f q");
    CHECK(!f.ed.panel.shown && editor_window_area(&f.ed, f.ed.window).x == 0);
    end_in_tree(&f, home);
}

// Reveal opens the directories down to the file being edited and chooses it.
static void test_explorer_reveal(void) {
    Fixture f;
    Str home;
    Err err = {0};
    if (!start_in_tree(&f, &home)) return;
    CHECK(editor_open(&f.ed, S("src/deep/x.c"), &err) == CX_OK);
    press(&f, "space e r");
    CHECK(explorer_focused(&f.ed) && chosen_is(&f, "x.c") && screen_has(&f, "deep"));
    end_in_tree(&f, home);
}

// A new file or directory is asked about, made, and chosen in the tree read
// again; a name that is taken is refused without asking.
static void test_explorer_new(void) {
    Fixture f;
    Str home;
    if (!start_in_tree(&f, &home)) return;
    press(&f, "space e e j a");
    CHECK(prompt_is(&f, "explorer-new", "src/"));
    type(&f, "new.c");
    press(&f, "enter");
    CHECK(asking(&f, "Create the file"));
    press(&f, "y");
    CHECK(file_exists(&f.check, S("src/new.c")) && chosen_is(&f, "new.c") && message_text(&f, "Created"));
    CHECK(screen_has(&f, "main.c")); // src opened to show it

    command(&f, "explorer-new! made/sub/");
    CHECK(dir_exists(&f.check, S("made/sub")) && chosen_is(&f, "sub"));
    command(&f, "explorer-new a.txt");
    CHECK(message_text(&f, "already exists") && !f.ed.dialog.box.shown);
    end_in_tree(&f, home);
}

// Renaming asks first; a buffer of the file, or of a file in the directory,
// follows it to its new name.
static void test_explorer_rename(void) {
    Fixture f;
    Str home;
    Err err = {0};
    Buffer *b;
    if (!start_in_tree(&f, &home)) return;
    CHECK(editor_open(&f.ed, S("src/main.c"), &err) == CX_OK);
    CHECK(editor_open(&f.ed, S("a.txt"), &err) == CX_OK);
    press(&f, "space e e j j r");
    CHECK(prompt_is(&f, "explorer-rename", "a.txt"));
    press(&f, "C-u");
    type(&f, "explorer-rename c.txt");
    press(&f, "enter");
    CHECK(asking(&f, "Rename"));
    press(&f, "y");
    CHECK(file_exists(&f.check, S("c.txt")) && !file_exists(&f.check, S("a.txt")));
    b = editor_buffer_for_path(&f.ed, S("c.txt"));
    CHECK(b && str_eq(path_base(b->doc.path), S("c.txt")) && chosen_is(&f, "c.txt"));

    press(&f, "k");
    CHECK(chosen_is(&f, "src"));
    command(&f, "explorer-rename! lib");
    CHECK(dir_exists(&f.check, S("lib")) && !dir_exists(&f.check, S("src")));
    b = editor_buffer_for_path(&f.ed, S("lib/main.c"));
    CHECK(b && str_eq(path_base(path_dir(b->doc.path)), S("lib")));

    command(&f, "explorer-rename c.txt");
    CHECK(message_text(&f, "already exists") && !f.ed.dialog.box.shown);
    end_in_tree(&f, home);
}

// Deleting asks first; a buffer of the file stays open; a directory that is
// not empty is refused without asking.
static void test_explorer_delete(void) {
    Fixture f;
    Str home;
    Err err = {0};
    isize buffers;
    if (!start_in_tree(&f, &home)) return;
    CHECK(editor_open(&f.ed, S("a.txt"), &err) == CX_OK);
    buffers = f.ed.buffer_count;
    press(&f, "space e e j j d");
    CHECK(asking(&f, "Delete the file"));
    press(&f, "y");
    CHECK(!file_exists(&f.check, S("a.txt")) && f.ed.buffer_count == buffers &&
          message_text(&f, "Deleted") && chosen_is(&f, "empty"));
    press(&f, "g g j d");
    CHECK(chosen_is(&f, "src") && message_text(&f, "not empty") && !f.ed.dialog.box.shown);
    press(&f, "k d");
    CHECK(asking(&f, "Delete the directory"));
    press(&f, "y");
    CHECK(!dir_exists(&f.check, S("empty")) && chosen_is(&f, "src"));
    end_in_tree(&f, home);
}

// A directory with more entries than the listing has room for is not
// listed, and says so.
static void test_explorer_huge(void) {
    Fixture f;
    Str home;
    char name[64];
    int i;
    if (!start_in_tree(&f, &home)) return;
    press(&f, "space e e");
    arena_destroy(&f.ed.explorer.listing);
    CHECK(arena_init(&f.ed.explorer.listing, KB(64)) == CX_OK);
    CHECK(dir_create(&f.check, S("many")) == CX_OK);
    for (i = 0; i < 2100; i++) {
        snprintf(name, sizeof name, "many/f%04d", i);
        CHECK(test_write_file(&f.check, str_from_cstr(name), S("")));
    }
    press(&f, "R j");
    CHECK(chosen_is(&f, "many"));
    press(&f, "l");
    CHECK(message_text(&f, "more entries than the explorer lists") &&
          !f.ed.explorer.nodes.items[f.ed.explorer.selected].open);
    end_in_tree(&f, home);
}

void test_explorer(void) {
    test_explorer_tree();
    test_explorer_focus();
    test_explorer_reveal();
    test_explorer_new();
    test_explorer_rename();
    test_explorer_delete();
    test_explorer_huge();
}
