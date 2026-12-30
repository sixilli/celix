// Oil: editable directory buffers.
#include "editor/oil.h"

#include "core/path.h"
#include "core/text.h"
#include "editor/cursor.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define ROOT "celix_test_oil"

static const char *const TREE[] = {
    ROOT "/",
    ROOT "/.gitignore=*.log\n",
    ROOT "/a.txt=hello\n",
    ROOT "/b.txt=world\n",
    ROOT "/empty/",
    ROOT "/src/",
    ROOT "/src/main.c=int main(void) { return 0; }\n",
    ROOT "/src/sub/",
    ROOT "/src/sub/deep.c=deep\n",
};

static bool start_in_tree(Fixture *f, Str *home) {
    Err err = {0};
    if (!fixture_start(f)) return false;
    editor_resize(&f->ed, 60, 12);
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

static bool cursor_line_is(Fixture *f, const char *want) {
    Rope text = f->ed.doc->text;
    isize pos = cursor_pos(text, selection_primary(&f->ed.doc->selection));
    isize ls = text_line_start(text, pos);
    isize le = text_line_end(text, pos);
    Str line = {0};
    bool ok;
    arena_reset(&f->check);
    ok = rope_copy_str(&f->check, text, ls, le, &line) == CX_OK &&
         str_eq(line, str_from_cstr(want));
    if (!ok) fprintf(stderr, "  cursor line is \"%.*s\"\n", (int)line.len, (const char *)line.ptr);
    return ok;
}

// Navigation: `-` from scratch, `-` from file (lands on file), `-` inside oil
// (lands on child dir), `-` at root, `enter` on dir, `enter` on file (closes
// unmodified oil buffer and `C-o` returns to original file), `C-v` vsplit,
// `u` right after open.
static void test_oil_navigation(void) {
    static Fixture f;
    Str home, root_dir, before_dir = {0};
    Err err = {0};
    isize bufs;

    if (!start_in_tree(&f, &home)) return;

    // `-` from untouched scratch opens cwd and replaces the scratch buffer.
    press(&f, "-");
    CHECK(oil_is_buffer(f.ed.buffer) && f.ed.buffer_count == 1);
    CHECK(!document_is_modified(f.ed.doc));
    CHECK(text_is(&f, "empty/\nsrc/\na.txt\nb.txt\n"));

    // `u` right after opening has nothing to undo.
    press(&f, "u");
    CHECK(message_text(&f, "Already at the oldest change"));
    CHECK(text_is(&f, "empty/\nsrc/\na.txt\nb.txt\n"));

    // `enter` on a directory enters it in place without growing buffer count.
    press(&f, "g g j enter");
    CHECK(oil_is_buffer(f.ed.buffer) && f.ed.buffer_count == 1);
    CHECK(text_is(&f, "sub/\nmain.c\n"));

    // `-` inside oil goes to parent and lands cursor on the child directory.
    press(&f, "-");
    CHECK(oil_is_buffer(f.ed.buffer) && f.ed.buffer_count == 1);
    CHECK(cursor_line_is(&f, "src/"));

    // Open a file, then press `-`: reuses the existing oil buffer and lands on `b.txt`.
    CHECK(editor_open(&f.ed, S("b.txt"), &err) == CX_OK);
    CHECK(!oil_is_buffer(f.ed.buffer) && text_is(&f, "world\n"));
    bufs = f.ed.buffer_count;
    press(&f, "-");
    CHECK(oil_is_buffer(f.ed.buffer) && cursor_line_is(&f, "b.txt"));
    CHECK(f.ed.buffer_count == bufs);

    // Move up to `a.txt` and press `enter`: opens `a.txt`, closes the unmodified
    // oil buffer, and `C-o` returns directly to `b.txt`.
    press(&f, "k enter");
    CHECK(!oil_is_buffer(f.ed.buffer) && text_is(&f, "hello\n"));
    CHECK(f.ed.buffer_count == bufs); // b.txt + a.txt (oil buffer closed)
    press(&f, "C-o");
    CHECK(!oil_is_buffer(f.ed.buffer) && text_is(&f, "world\n"));

    // With no oil buffer open, `-` opens a fresh one, and `enter` closes it again.
    press(&f, "-");
    CHECK(oil_is_buffer(f.ed.buffer) && cursor_line_is(&f, "b.txt"));
    CHECK(f.ed.buffer_count == bufs + 1);
    press(&f, "k enter");
    CHECK(!oil_is_buffer(f.ed.buffer) && text_is(&f, "hello\n"));
    CHECK(f.ed.buffer_count == bufs);
    press(&f, "C-o");
    CHECK(!oil_is_buffer(f.ed.buffer) && text_is(&f, "world\n"));

    // `C-s` opens the selected file in a vertical split; `C-h` in a horizontal split.
    press(&f, "- k C-s");
    CHECK(f.ed.layout.window_count == 2 && !oil_is_buffer(f.ed.buffer) && text_is(&f, "hello\n"));
    press(&f, "C-w o");
    CHECK(f.ed.layout.window_count == 1);
    press(&f, "- j C-h");
    CHECK(f.ed.layout.window_count == 2 && !oil_is_buffer(f.ed.buffer) && text_is(&f, "world\n"));
    press(&f, "C-w o");
    CHECK(f.ed.layout.window_count == 1);

    // `:oil src` opens subdirectory directly.
    command(&f, "oil src");
    CHECK(oil_is_buffer(f.ed.buffer) && text_is(&f, "sub/\nmain.c\n"));

    // `-` at filesystem root stays at root without error.
    root_dir = f.ed.cwd;
    for (;;) {
        Str parent = path_dir(root_dir);
        if (parent.len == 0 || str_eq(parent, root_dir)) break;
        if (CX_BACKSLASH_IS_SEP && root_dir.len == 3 && root_dir.ptr[1] == ':' &&
            path_is_sep(root_dir.ptr[2])) {
            break;
        }
        if (CX_BACKSLASH_IS_SEP && parent.len == 2 && parent.ptr[1] == ':') {
            static const u8 SEP[1] = {CX_DIR_SEP};
            CHECK(str_concat(&f.check, parent, (Str){SEP, 1}, &root_dir) == CX_OK);
            break;
        }
        root_dir = parent;
    }
    CHECK(oil_open_dir(&f.ed, root_dir, (Str){0}, &err) == CX_OK);
    CHECK(str_copy(&f.check, f.ed.buffer->oil.dir, &before_dir) == CX_OK);
    press(&f, "-");
    CHECK(oil_is_buffer(f.ed.buffer) && str_eq(f.ed.buffer->oil.dir, before_dir));

    end_in_tree(&f, home);
}

// `A-h` toggles dotfiles while keeping cursor on the current entry, and refuses
// while the oil buffer has unsaved edits.
static void test_oil_hidden(void) {
    static Fixture f;
    Str home;

    if (!start_in_tree(&f, &home)) return;
    press(&f, "- g g j j");
    CHECK(cursor_line_is(&f, "a.txt"));

    press(&f, "A-h");
    CHECK(message_text(&f, "Hidden files shown"));
    CHECK(text_is(&f, "empty/\nsrc/\n.gitignore\na.txt\nb.txt\n"));
    CHECK(cursor_line_is(&f, "a.txt"));

    press(&f, "A-h");
    CHECK(message_text(&f, "Hidden files left out"));
    CHECK(text_is(&f, "empty/\nsrc/\na.txt\nb.txt\n"));
    CHECK(cursor_line_is(&f, "a.txt"));

    // Modified oil buffer refuses toggle.
    press(&f, "o");
    type(&f, "temp.txt");
    press(&f, "esc A-h");
    CHECK(message_text(&f, "Save or reload changes"));

    end_in_tree(&f, home);
}

// `:w` asks for confirmation (`n` cancels, `y` applies); `:w!` creates files,
// nested files, and directories directly; reordering lines reports "No changes".
static void test_oil_create_and_confirm(void) {
    static Fixture f;
    Str home;

    if (!start_in_tree(&f, &home)) return;
    press(&f, "-");
    CHECK(text_is(&f, "empty/\nsrc/\na.txt\nb.txt\n"));

    // Add a new file line, confirm dialog: `n` cancels, `y` creates.
    press(&f, "G o");
    type(&f, "created.txt");
    press(&f, "esc");
    command(&f, "w");
    CHECK(asking(&f, "Create file created.txt?"));
    press(&f, "n");
    CHECK(!f.ed.dialog.box.shown && !file_exists(&f.check, S("created.txt")));
    command(&f, "w");
    CHECK(asking(&f, "Create file created.txt?"));
    press(&f, "y");
    CHECK(file_exists(&f.check, S("created.txt")) && !document_is_modified(f.ed.doc));

    // `:w!` creates file, nested file, and directory in one save.
    press(&f, "G o");
    type(&f, "plain.txt\nnested/sub/leaf.txt\nnewdir/");
    press(&f, "esc");
    command(&f, "w!");
    CHECK(file_exists(&f.check, S("plain.txt")));
    CHECK(file_exists(&f.check, S("nested/sub/leaf.txt")));
    CHECK(dir_exists(&f.check, S("newdir")));
    CHECK(!document_is_modified(f.ed.doc));

    // Reordering lines without changing names produces "No changes".
    press(&f, "g g x d x p");
    CHECK(document_is_modified(f.ed.doc));
    command(&f, "w");
    CHECK(!f.ed.dialog.box.shown && message_text(&f, "No changes"));
    CHECK(!document_is_modified(f.ed.doc));

    end_in_tree(&f, home);
}

// Renaming files and directories updates open buffers; swapping two files
// exchanges their contents and open buffer paths without data loss.
static void test_oil_rename_and_swap(void) {
    static Fixture f;
    Str home;
    Err err = {0};
    Buffer *b;

    if (!start_in_tree(&f, &home)) return;
    CHECK(editor_open(&f.ed, S("a.txt"), &err) == CX_OK);
    CHECK(editor_open(&f.ed, S("src/main.c"), &err) == CX_OK);
    CHECK(editor_open(&f.ed, S("b.txt"), &err) == CX_OK);

    // Open oil in root: empty/, src/, a.txt, b.txt.
    press(&f, "-");
    CHECK(text_is(&f, "empty/\nsrc/\na.txt\nb.txt\n"));

    // Rename `src/` -> `lib/` and `a.txt` -> `renamed.txt`.
    press(&f, "g g j g h v g l c");
    type(&f, "lib/");
    press(&f, "esc j g h v g l c");
    type(&f, "renamed.txt");
    press(&f, "esc");
    command(&f, "w!");
    CHECK(dir_exists(&f.check, S("lib")) && !dir_exists(&f.check, S("src")));
    CHECK(file_exists(&f.check, S("renamed.txt")) && !file_exists(&f.check, S("a.txt")));

    b = editor_buffer_for_path(&f.ed, S("renamed.txt"));
    CHECK(b != NULL && test_rope_is(&f.check, b->doc.text, S("hello\n")));
    b = editor_buffer_for_path(&f.ed, S("lib/main.c"));
    CHECK(b != NULL && str_eq(path_base(path_dir(b->doc.path)), S("lib")));

    // Swap `b.txt` ("world\n") <-> `renamed.txt` ("hello\n").
    // Current oil listing: empty/, lib/, b.txt, renamed.txt.
    CHECK(text_is(&f, "empty/\nlib/\nb.txt\nrenamed.txt\n"));
    press(&f, "g g j j g h v g l c");
    type(&f, "renamed.txt");
    press(&f, "esc j g h v g l c");
    type(&f, "b.txt");
    press(&f, "esc");
    command(&f, "w!");
    CHECK(test_file_is(&f.check, S("b.txt"), S("hello\n")));
    CHECK(test_file_is(&f.check, S("renamed.txt"), S("world\n")));
    b = editor_buffer_for_path(&f.ed, S("b.txt"));
    CHECK(b != NULL && test_rope_is(&f.check, b->doc.text, S("hello\n")));
    b = editor_buffer_for_path(&f.ed, S("renamed.txt"));
    CHECK(b != NULL && test_rope_is(&f.check, b->doc.text, S("world\n")));

    end_in_tree(&f, home);
}

// Deleting a file and a non-empty directory (with entry count in the dialog).
static void test_oil_delete(void) {
    static Fixture f;
    Str home;

    if (!start_in_tree(&f, &home)) return;
    press(&f, "-");
    CHECK(text_is(&f, "empty/\nsrc/\na.txt\nb.txt\n"));

    // Delete non-empty `src/` (contains main.c, sub, sub/deep.c = 3 entries).
    press(&f, "g g j x d");
    command(&f, "w");
    CHECK(asking(&f, "Delete directory src/ (3 entries)?"));
    press(&f, "y");
    CHECK(!dir_exists(&f.check, S("src")) && !document_is_modified(f.ed.doc));

    // Delete `a.txt` with `:w!`.
    press(&f, "g g j x d");
    command(&f, "w!");
    CHECK(!file_exists(&f.check, S("a.txt")) && file_exists(&f.check, S("b.txt")));

    end_in_tree(&f, home);
}

// Rejects duplicate targets, `..` traversal, turning a file into a directory,
// and creating over an existing (hidden) entry on disk.
static void test_oil_rejects_invalid(void) {
    static Fixture f;
    Str home;

    if (!start_in_tree(&f, &home)) return;
    press(&f, "-");
    CHECK(text_is(&f, "empty/\nsrc/\na.txt\nb.txt\n"));

    // Duplicate entry.
    press(&f, "G o");
    type(&f, "a.txt");
    press(&f, "esc");
    command(&f, "w!");
    CHECK(message_text(&f, "Duplicate"));
    press(&f, "u");

    // `..` path traversal.
    press(&f, "G o");
    type(&f, "../escape.txt");
    press(&f, "esc");
    command(&f, "w!");
    CHECK(message_text(&f, "'..'"));
    CHECK(!file_exists(&f.check, S("../escape.txt")));
    press(&f, "u");

    // Existing target on disk (hidden `.gitignore`).
    press(&f, "G o");
    type(&f, ".gitignore");
    press(&f, "esc");
    command(&f, "w!");
    CHECK(message_text(&f, "already exists"));
    CHECK(test_file_is(&f.check, S(".gitignore"), S("*.log\n")));
    press(&f, "u");

    // Turning an existing file into a directory.
    press(&f, "g g j j g l a");
    type(&f, "/");
    press(&f, "esc");
    command(&f, "w!");
    CHECK(message_text(&f, "Cannot turn file"));

    end_in_tree(&f, home);
}

static bool frame_has(const Fixture *f, const Grid *g, const char *part) {
    i32 y;
    for (y = 0; y < f->ed.height; y++) {
        char row[512];
        if (row_text(g, y, row) && strstr(row, part)) return true;
    }
    return false;
}

// Bottom keybind hints, `?` help popup, and oil-aware which-key.
static void test_oil_help_and_hints(void) {
    static Fixture f;
    Str home;
    Grid g;
    ViewCursor cursor = {0, 0, false};

    if (!start_in_tree(&f, &home)) return;
    editor_resize(&f.ed, 80, 16);
    press(&f, "-");

    // Bottom row shows styled oil keybinds (including splits on an 80-col screen).
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, f.ed.height - 1, "oil  enter open  - up"));
    CHECK(row_has(&g, f.ed.height - 1, "C-s vsplit  C-h hsplit"));
    CHECK(row_has(&g, f.ed.height - 1, "A-h hidden  :w apply  ? help"));

    // Narrow 60-col screen drops splits first so `? help` stays visible.
    editor_resize(&f.ed, 60, 12);
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, f.ed.height - 1, "oil  enter open  - up  A-h hidden  :w apply  ? help"));

    // Explicit command message takes precedence over the bottom hint.
    press(&f, "A-h");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, f.ed.height - 1, "Hidden files shown"));
    press(&f, "A-h");

    // Modified oil buffer shows apply/discard hints.
    press(&f, "G o");
    type(&f, "temp.txt");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, f.ed.height - 1, "oil  esc done  :w apply"));
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, f.ed.height - 1, "oil [+]  :w apply  :w! force  :rl! discard  - up  ? help"));
    press(&f, "u");

    // `?` opens the oil which-key help box, `?` again closes it, and a motion
    // dismisses it while moving immediately.
    editor_resize(&f.ed, 80, 18);
    press(&f, "g g ?");
    CHECK(f.ed.which_key.oil_listed);
    CHECK(draw(&f, &g, &cursor));
    CHECK(frame_has(&f, &g, "oil") && frame_has(&f, &g, "Open entry under cursor") &&
          frame_has(&f, &g, "Open parent directory") &&
          frame_has(&f, &g, "Confirm and apply changes") &&
          frame_has(&f, &g, "Reload directory"));
    press(&f, "?");
    CHECK(!f.ed.which_key.oil_listed);
    CHECK(draw(&f, &g, &cursor) && !frame_has(&f, &g, "Open entry under cursor"));
    press(&f, "? j");
    CHECK(!f.ed.which_key.oil_listed && cursor_line_is(&f, "src/"));

    // Normal-mode prefixes show `(oil)` context in which-key.
    press(&f, "space");
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "space: Space (oil)"));
    press(&f, "esc");

    // Multi-key prefix in `[keys.oil]` triggers oil which-key hints and runs.
    CHECK(load_config(&f, "[keys.oil]\n\"C-x\" = { h = \"oil_toggle_hidden\" }\n"));
    press(&f, "C-x");
    CHECK(f.ed.oil_key_state != 0 && f.ed.which_key.shown);
    CHECK(draw(&f, &g, &cursor) && frame_has(&f, &g, "C-x: Oil") &&
          frame_has(&f, &g, "h  Toggle hidden entries in oil"));
    press(&f, "h");
    CHECK(f.ed.oil_key_state == 0 && message_text(&f, "Hidden files shown"));

    end_in_tree(&f, home);
}

void test_oil(void) {
    test_oil_navigation();
    test_oil_hidden();
    test_oil_create_and_confirm();
    test_oil_rename_and_swap();
    test_oil_delete();
    test_oil_rejects_invalid();
    test_oil_help_and_hints();
}
