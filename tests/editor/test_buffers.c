// Several documents open at once.
#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define FILE_A "celix_test_buffer_a.txt"
#define FILE_B "celix_test_buffer_b.txt"
#define FILE_NEW "celix_test_buffer_new.txt"

static void remove_files(Fixture *f) {
    test_remove_file(&f->check, S(FILE_A));
    test_remove_file(&f->check, S(FILE_B));
    test_remove_file(&f->check, S(FILE_NEW));
}

static bool on_disk(Fixture *f, const char *path, const char *want) {
    return test_file_is(&f->check, str_from_cstr(path), str_from_cstr(want));
}

static bool showing(Fixture *f, const char *path, isize count) {
    Str want = {(const u8 *)path, (isize)strlen(path)};
    bool ok = str_eq(f->ed.doc->path, want) && f->ed.buffer_count == count &&
              f->ed.doc == &f->ed.buffer->doc && f->ed.window->buffer == f->ed.buffer &&
              f->ed.view == &f->ed.window->view;
    if (!ok) {
        fprintf(stderr, "  showing \"%.*s\", %d buffers\n", (int)f->ed.doc->path.len,
                (const char *)f->ed.doc->path.ptr, (int)f->ed.buffer_count);
    }
    return ok;
}

static void test_open_and_switch(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!fixture_start(&f)) return;
    remove_files(&f);
    editor_resize(&f.ed, 80, 8); // room for the whole status line
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\nline two\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));

    // One buffer to begin with: a scratch one, with nothing to go back to.
    CHECK(showing(&f, "", 1) && f.ed.window->last_buffer == NULL);
    press(&f, "g a");
    CHECK(f.ed.message_is_error && message_text(&f, "No other buffer"));
    press(&f, "g n g p");
    CHECK(showing(&f, "", 1)); // round to itself

    // The first file takes the untouched scratch buffer's place; the
    // second is added beside it.
    command(&f, "open " FILE_A);
    CHECK(showing(&f, FILE_A, 1) && text_is(&f, "alpha\nline two\n") && f.ed.message[0] == 0);
    command(&f, "o " FILE_B);
    CHECK(showing(&f, FILE_B, 2) && text_is(&f, "beta\n"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, FILE_B "  2/2"));

    // A file that is already open is shown, not opened again, however its
    // name is written.
    command(&f, "e " FILE_A);
    CHECK(showing(&f, FILE_A, 2));
    command(&f, "o ./" FILE_B);
    CHECK(showing(&f, FILE_B, 2));

    // Each buffer keeps its own cursor and its own history.
    press(&f, "g a");
    CHECK(showing(&f, FILE_A, 2));
    press(&f, "j l l");
    CHECK(sel_is(&f, "8-9"));
    press(&f, "i X esc");
    CHECK(text_is(&f, "alpha\nliXne two\n") && sel_is(&f, "10-9"));
    press(&f, "g n");
    CHECK(showing(&f, FILE_B, 2) && sel_is(&f, "0-1"));
    press(&f, "u"); // nothing to undo here
    CHECK(text_is(&f, "beta\n"));
    press(&f, "g n"); // round the end of the list
    CHECK(showing(&f, FILE_A, 2) && sel_is(&f, "10-9") && text_is(&f, "alpha\nliXne two\n"));
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, FILE_A " [+]  1/2"));
    press(&f, "u");
    CHECK(text_is(&f, "alpha\nline two\n"));
    press(&f, "g p");
    CHECK(showing(&f, FILE_B, 2));
    command(&f, "bn");
    CHECK(showing(&f, FILE_A, 2));
    command(&f, "buffer-previous");
    CHECK(showing(&f, FILE_B, 2));
    press(&f, "2 g n"); // a count: two along is back here
    CHECK(showing(&f, FILE_B, 2));

    // "%" is the file of the buffer being edited.
    press(&f, "\" % P");
    CHECK(text_is(&f, FILE_B "beta\n"));
    press(&f, "u");

    // A new buffer, and a file that does not exist yet.
    command(&f, "new");
    CHECK(showing(&f, "", 3) && text_is(&f, ""));
    command(&f, "o " FILE_NEW);
    // The untouched scratch buffer made way for it.
    CHECK(showing(&f, FILE_NEW, 3) && message_text(&f, "New file"));
    press(&f, "g a");
    CHECK(showing(&f, FILE_B, 3)); // and is not what "g a" goes back to
    command(&f, "open");
    CHECK(f.ed.message_is_error && message_text(&f, "needs a file name"));
    CHECK(showing(&f, FILE_B, 3));

    remove_files(&f);
    fixture_end(&f);
}

static void test_close_and_quit(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));
    command(&f, "o " FILE_A);
    command(&f, "o " FILE_B);
    press(&f, "g a i 1 esc g a");
    CHECK(showing(&f, FILE_B, 2) && editor_modified_count(&f.ed) == 1);

    // Quitting looks at every buffer, not just the one on screen, and asks.
    command(&f, "q");
    CHECK(!f.ed.quit && asking(&f, "Unsaved changes in 1 buffer (" FILE_A ")"));
    press(&f, "esc");
    command(&f, "qa");
    CHECK(!f.ed.quit && asking(&f, "Unsaved"));
    press(&f, "esc");

    // Closing: refused with unsaved changes, unless forced. The buffer
    // shown before takes over.
    command(&f, "bc");
    CHECK(showing(&f, FILE_A, 1) && text_is(&f, "1alpha\n"));
    command(&f, "bc");
    CHECK(showing(&f, FILE_A, 1) && asking(&f, "Unsaved changes"));
    press(&f, "n");
    CHECK(showing(&f, FILE_A, 1));
    command(&f, "o " FILE_B);
    press(&f, "g a");
    command(&f, "bc!");
    CHECK(showing(&f, FILE_B, 1) && f.ed.window->last_buffer == NULL);
    // Closing the only buffer leaves a scratch one.
    command(&f, "buffer-close");
    CHECK(showing(&f, "", 1) && text_is(&f, ""));
    command(&f, "bc");
    CHECK(showing(&f, "", 1));
    // With no neighbour remembered, the next in the list takes over.
    command(&f, "o " FILE_A);
    command(&f, "o " FILE_B);
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[0]) == CX_OK);
    f.ed.window->last_buffer = NULL;
    command(&f, "bc");
    CHECK(showing(&f, FILE_B, 1));

    // Writing everything.
    command(&f, "o " FILE_A);
    press(&f, "i 2 esc g a i 3 esc");
    CHECK(editor_modified_count(&f.ed) == 2);
    command(&f, "wa");
    CHECK(message_text(&f, "Wrote 2 buffers") && !f.ed.message_is_error);
    CHECK(editor_modified_count(&f.ed) == 0);
    CHECK(on_disk(&f, FILE_A, "2alpha\n") && on_disk(&f, FILE_B, "3beta\n"));
    command(&f, "wa");
    CHECK(message_text(&f, "Wrote 0 buffers"));

    // A buffer with no file cannot be written by "wa": the rest are, and
    // it says so. Nor does "wqa" then quit.
    press(&f, "i 4 esc");
    command(&f, "new");
    press(&f, "i x esc");
    command(&f, "wqa");
    CHECK(!f.ed.quit && f.ed.message_is_error);
    CHECK(message_text(&f, "Wrote 1 buffer; 1 with no file name was not saved"));
    CHECK(on_disk(&f, FILE_B, "34beta\n") && editor_modified_count(&f.ed) == 1);
    command(&f, "q");
    CHECK(!f.ed.quit && asking(&f, "([scratch])"));
    press(&f, "esc");
    command(&f, "w " FILE_NEW);
    CHECK(showing(&f, FILE_NEW, 3) && on_disk(&f, FILE_NEW, "x"));
    command(&f, "wqa");
    CHECK(f.ed.quit);
    f.ed.quit = false;
    press(&f, "i y esc");
    command(&f, "qa!");
    CHECK(f.ed.quit);

    // Closing the others: refused while any has unsaved changes, naming
    // them but not the buffer shown.
    f.ed.quit = false;
    command(&f, "w");
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[0]) == CX_OK);
    press(&f, "i z esc");
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[2]) == CX_OK);
    command(&f, "bco");
    CHECK(f.ed.buffer_count == 3 && asking(&f, "Unsaved changes in 1 buffer (" FILE_B ")."));
    press(&f, "y");
    CHECK(showing(&f, FILE_NEW, 1));
    command(&f, "o " FILE_A);
    command(&f, "buffer-close-others");
    CHECK(showing(&f, FILE_A, 1));

    // "~" is the home directory.
    {
        Str home, want;
        CHECK(os_home_dir(f.ed.scratch, &home) == CX_OK);
        CHECK(path_join(f.ed.scratch, home, S("celix_test_home.txt"), &want) == CX_OK);
        command(&f, "o ~/celix_test_home.txt");
        CHECK(str_eq(f.ed.doc->path, want) && f.ed.buffer_count == 2);
    }

    remove_files(&f);
    fixture_end(&f);
}

#define NO_DIR "celix_test_no_such_dir"
#define NO_DIR_FILE NO_DIR "/file.txt"

// Writing refuses to lose or leave behind anything: quitting with other
// buffers unsaved, a failing buffer in "wa", a failed "w name", and a name
// that is already a file.
static void test_write_guards(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));

    command(&f, "o " FILE_A);
    press(&f, "i 1 esc");
    command(&f, "o " FILE_B);
    press(&f, "i 2 esc");
    command(&f, "wq");
    CHECK(!f.ed.quit && asking(&f, FILE_A));
    press(&f, "esc");
    CHECK(on_disk(&f, FILE_B, "2beta\n") && on_disk(&f, FILE_A, "alpha\n"));
    command(&f, "bn");
    command(&f, "x");
    CHECK(f.ed.quit);
    f.ed.quit = false;
    CHECK(on_disk(&f, FILE_A, "1alpha\n"));

    // "wa" goes on past a buffer that cannot be written.
    command(&f, "o " NO_DIR_FILE);
    press(&f, "i q esc");
    command(&f, "o " FILE_A);
    press(&f, "i 3 esc");
    command(&f, "wa");
    CHECK(f.ed.message_is_error && message_text(&f, "Wrote 1 buffer; 1 failed"));
    CHECK(on_disk(&f, FILE_A, "13alpha\n"));
    command(&f, "wqa");
    CHECK(!f.ed.quit);
    command(&f, "bc!");
    command(&f, "bc!");
    command(&f, "bc!");

    // A file whose directory is not there is asked about, and a "w name"
    // not gone through with leaves a nameless buffer nameless; "!", or
    // answering yes, makes the directory.
    command(&f, "new");
    press(&f, "i x esc");
    command(&f, "w " NO_DIR_FILE);
    CHECK(asking(&f, "does not exist"));
    press(&f, "n");
    CHECK(f.ed.doc->path.len == 0 && document_is_modified(f.ed.doc));
    CHECK(!dir_exists(f.ed.scratch, S(NO_DIR)));
    command(&f, "w " NO_DIR_FILE);
    press(&f, "y");
    CHECK(!document_is_modified(f.ed.doc) && on_disk(&f, NO_DIR_FILE, "x"));
    CHECK(test_remove_all(&f.check, S(NO_DIR)));
    press(&f, "i z esc");
    command(&f, "w!");
    CHECK(!f.ed.message_is_error && on_disk(&f, NO_DIR_FILE, "xz"));
    CHECK(test_remove_all(&f.check, S(NO_DIR)));
    command(&f, "bc");
    command(&f, "new");
    press(&f, "i x esc");

    // A name that is a file already, or another buffer's, is not taken.
    command(&f, "w " FILE_B);
    CHECK(asking(&f, "exists"));
    press(&f, "n");
    CHECK(f.ed.doc->path.len == 0 && on_disk(&f, FILE_B, "2beta\n"));
    command(&f, "o " FILE_NEW);
    command(&f, "new");
    press(&f, "i y esc");
    command(&f, "w " FILE_NEW);
    CHECK(f.ed.message_is_error && message_text(&f, "another buffer") && f.ed.doc->path.len == 0);
    CHECK(!file_exists(f.ed.scratch, S(FILE_NEW)));
    command(&f, "o " FILE_B);
    command(&f, "w " FILE_B);
    CHECK(!f.ed.message_is_error);

    // Nor is a file that another program has written since; answering yes,
    // or "!", overrides both refusals.
    CHECK(test_write_file(&f.check, S(FILE_B), S("written elsewhere\n")));
    press(&f, "i 4 esc");
    command(&f, "w");
    CHECK(asking(&f, "changed on disk"));
    CHECK(on_disk(&f, FILE_B, "written elsewhere\n") && document_is_modified(f.ed.doc));
    press(&f, "y");
    CHECK(!f.ed.message_is_error && on_disk(&f, FILE_B, "42beta\n"));
    command(&f, "w! " FILE_A);
    CHECK(!f.ed.message_is_error && on_disk(&f, FILE_A, "42beta\n"));

    // ":wq" refused asks too; its answer writes over the file, then quits as :q does.
    CHECK(test_write_file(&f.check, S(FILE_A), S("again elsewhere\n")));
    press(&f, "i 5 esc");
    command(&f, "wq");
    CHECK(!f.ed.quit && asking(&f, "changed on disk"));
    press(&f, "n");
    CHECK(!f.ed.quit && on_disk(&f, FILE_A, "again elsewhere\n"));
    command(&f, "wq");
    press(&f, "y");
    CHECK(!document_is_modified(f.ed.doc) && !on_disk(&f, FILE_A, "again elsewhere\n"));
    CHECK(!f.ed.quit && asking(&f, "Unsaved changes")); // another buffer has some
    press(&f, "esc");

    remove_files(&f);
    fixture_end(&f);
}

// ":update" saves only what has changed; ":reload" takes the file's text
// back, as one undo step, and a file that may not be written is not.
static void test_update_reload_read_only(void) {
    static Fixture f; // too big for the stack
    FileStat stat;
    if (!fixture_start(&f)) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("one\ntwo\nthree\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));

    command(&f, "o " FILE_A);
    command(&f, "u");
    CHECK(!f.ed.message_is_error && message_text(&f, "No unsaved changes"));
    press(&f, "i X esc");
    command(&f, "update");
    CHECK(!f.ed.message_is_error && message_text(&f, "Wrote"));
    CHECK(on_disk(&f, FILE_A, "Xone\ntwo\nthree\n") && !document_is_modified(f.ed.doc));
    CHECK(test_write_file(&f.check, S(FILE_A), S("elsewhere\n")));
    press(&f, "i Y esc");
    command(&f, "u");
    CHECK(asking(&f, "changed on disk"));
    press(&f, "n");
    CHECK(on_disk(&f, FILE_A, "elsewhere\n"));

    // Unsaved changes are not thrown away without being asked, and can be
    // got back after.
    command(&f, "reload");
    CHECK(asking(&f, "unsaved changes") && text_is(&f, "XYone\ntwo\nthree\n"));
    press(&f, "enter");
    CHECK(!f.ed.message_is_error && message_text(&f, "Reloaded") && text_is(&f, "elsewhere\n"));
    CHECK(!document_is_modified(f.ed.doc));
    press(&f, "u");
    CHECK(text_is(&f, "XYone\ntwo\nthree\n") && document_is_modified(f.ed.doc));
    press(&f, "U");
    CHECK(text_is(&f, "elsewhere\n") && !document_is_modified(f.ed.doc));

    // The cursor stays at its line and column; the file is the buffer's
    // own again, so saving it is not refused as changed on disk.
    CHECK(test_write_file(&f.check, S(FILE_A), S("one\ntwo\nthree\n")));
    command(&f, "rl");
    cursor_at(&f, 6);
    CHECK(test_write_file(&f.check, S(FILE_A), S("uno\ndos\ntres\ncuatro\n")));
    command(&f, "rl");
    CHECK(!f.ed.message_is_error && text_is(&f, "uno\ndos\ntres\ncuatro\n") && sel_is(&f, "6-7"));
    press(&f, "i 1 esc");
    command(&f, "w");
    CHECK(!f.ed.message_is_error && on_disk(&f, FILE_A, "uno\ndo1s\ntres\ncuatro\n"));

    // A buffer with no file, or whose file has gone, has nothing to reload.
    CHECK(file_remove(&f.check, S(FILE_A)) == CX_OK);
    command(&f, "rl");
    CHECK(f.ed.message_is_error && message_text(&f, FILE_A));
    CHECK(text_is(&f, "uno\ndo1s\ntres\ncuatro\n"));
    command(&f, "new");
    command(&f, "rl");
    CHECK(f.ed.message_is_error && message_text(&f, "no file"));

    // A file that may not be written is refused unless forced; where the
    // user or the file system cannot refuse, this cannot be seen.
    command(&f, "o " FILE_B);
    press(&f, "i 1 esc");
    if (test_set_writable(&f.check, S(FILE_B), false) &&
        file_stat(&f.check, S(FILE_B), &stat) == CX_OK && !stat.writable) {
        command(&f, "w");
        CHECK(asking(&f, "is read-only"));
        press(&f, "n");
        CHECK(on_disk(&f, FILE_B, "beta\n") && document_is_modified(f.ed.doc));
        command(&f, "u");
        CHECK(asking(&f, "is read-only"));
        press(&f, "n");
        command(&f, "wa");
        CHECK(f.ed.message_is_error && message_text(&f, "1 failed"));
        CHECK(message_text(&f, "read-only"));
        command(&f, "w!");
        CHECK(!f.ed.message_is_error && on_disk(&f, FILE_B, "1beta\n"));
    } else {
        fprintf(stderr, "  (cannot make a file read-only here: refusing to write one not tested)\n");
    }
    CHECK(test_set_writable(&f.check, S(FILE_B), true));

    remove_files(&f);
    fixture_end(&f);
}

// Leaving a buffer in the middle of typing (only a binding of the user's
// can do it) ends the undo step there, and the typing carries on in the
// other buffer.
static void test_switch_while_inserting(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    CHECK(editor_load_config_text(&f.ed, S("t"), S("[keys.insert]\nC-n = \"goto_next_buffer\"\n"),
                                  &(Err){0}) == CX_OK);
    press(&f, "i a b");
    CHECK(editor_new_buffer(&f.ed) == CX_OK);
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[0]) == CX_OK);
    press(&f, "c C-n");
    CHECK(f.ed.mode == MODE_INSERT && f.ed.buffer == f.ed.buffers[1]);
    press(&f, "z C-n");
    CHECK(f.ed.buffer == f.ed.buffers[0] && text_is(&f, "abc"));
    press(&f, "d esc u");
    CHECK(text_is(&f, "abc")); // only what was typed since coming back
    press(&f, "u");
    CHECK(text_is(&f, "ab")); // what was typed before leaving was a step of its own
    press(&f, "u");
    CHECK(text_is(&f, ""));
    press(&f, "g n");
    CHECK(text_is(&f, "z"));
    fixture_end(&f);
}

// A command line about the text of one buffer (a pattern, a shell line) is
// closed when another buffer is shown, and what it previewed is put back; one
// that is about no buffer in particular stays, as the typed command it is.
static void test_prompt_with_buffer_change(void) {
    static Fixture f; // too big for the stack
    if (!start_with(&f, "abc\n")) return;
    CHECK(editor_load_config_text(&f.ed, S("t"), S("[keys.prompt]\nC-n = \"goto_next_buffer\"\n"),
                                  &(Err){0}) == CX_OK);
    CHECK(editor_new_buffer(&f.ed) == CX_OK);
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[0]) == CX_OK);
    press(&f, "|");
    CHECK(f.ed.mode == MODE_PROMPT && f.ed.prompt_kind == PROMPT_SHELL_PIPE);
    press(&f, "x C-n");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer == f.ed.buffers[1] && f.ed.prompt.len == 0);
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[0]) == CX_OK);
    press(&f, "/ b");
    CHECK(f.ed.mode == MODE_PROMPT && sel_is(&f, "1-2"));
    press(&f, "C-n");
    CHECK(f.ed.mode == MODE_NORMAL && f.ed.buffer == f.ed.buffers[1]);
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[0]) == CX_OK);
    CHECK(sel_is(&f, "0-1"));
    press(&f, ":");
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[1]) == CX_OK);
    CHECK(f.ed.mode == MODE_PROMPT && f.ed.prompt_kind == PROMPT_COMMAND);
    fixture_end(&f);
}

// The window shows a buffer it comes back to scrolled as it left it.
static void test_view_kept_per_buffer(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    isize top;
    int i;
    if (!fixture_start(&f)) return;
    editor_resize(&f.ed, 80, 8);
    press(&f, "i");
    for (i = 0; i < 30; i++) type(&f, "line\n");
    press(&f, "esc");
    CHECK(draw(&f, &g, &cursor) && f.ed.view->top_line > 0);
    top = f.ed.view->top_line;
    command(&f, "new");
    CHECK(f.ed.view->top_line == 0);
    press(&f, "g a");
    CHECK(f.ed.view->top_line == top);
    fixture_end(&f);
}

// The row of buffers' names at the top: when it is shown, what it says, and
// that the text and its cursor move down a row under it.
static void test_bufferline(void) {
    static Fixture f; // too big for the stack
    Grid g;
    ViewCursor cursor = {0, 0, false};
    i32 x = (i32)strlen(" " FILE_A "  ") + 1;
    if (!fixture_start(&f)) return;
    remove_files(&f);
    editor_resize(&f.ed, 80, 8);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));

    // One buffer: none, and the text starts at the top.
    command(&f, "o " FILE_A);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 alpha") && editor_view_height(&f.ed) == 6);
    // Two: both names, the current one in its own style, and the text a row lower.
    command(&f, "o " FILE_B);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, " " FILE_A "  " FILE_B));
    CHECK(row_is(&g, 1, "   1 beta") && editor_view_height(&f.ed) == 5);
    CHECK(style_eq(grid_cell_const(&g, x, 0)->style, f.ed.theme.bufferline_active));
    CHECK(style_eq(grid_cell_const(&g, 1, 0)->style, f.ed.theme.bufferline));
    press(&f, "i");
    CHECK(draw(&f, &g, &cursor) && cursor.visible && cursor.y == 1);
    press(&f, "esc");
    // Unsaved changes are marked until written.
    press(&f, "g a i 1 esc");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, " " FILE_A "[+]  " FILE_B));
    command(&f, "w");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, " " FILE_A "  " FILE_B));
    // Back to one buffer, back to text at the top.
    command(&f, "bc");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 beta"));

    // Shown always, never, and by default again once the setting goes.
    CHECK(load_config(&f, "[editor]\nbufferline = \"always\"\n") && f.ed.config.total == 0);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, " " FILE_B) && row_is(&g, 1, "   1 beta"));
    CHECK(load_config(&f, "[editor]\nbufferline = \"never\"\n") && f.ed.config.total == 0);
    command(&f, "o " FILE_A);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "   1 1alpha"));
    CHECK(load_config(&f, "") && f.ed.bufferline == EDITOR_BUFFERLINE_MULTIPLE);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, " " FILE_B "  " FILE_A));
    command(&f, "bc");
    command(&f, "bc");

    // More than fit: the current name is always whole, with "<" and ">"
    // where names are cut off. None of these files is written.
    editor_resize(&f.ed, 20, 8);
    command(&f, "o b1.txt");
    command(&f, "o b2.txt");
    command(&f, "o b3.txt");
    command(&f, "o b4.txt");
    command(&f, "o b5.txt");
    command(&f, "o b6.txt");
    CHECK(f.ed.buffer_count == 6);
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "<xt  b5.txt  b6.txt"));
    press(&f, "g n");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, " b1.txt  b2.txt  b3>"));
    press(&f, "g n g n");
    CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "<t  b2.txt  b3.txt >"));
    while (f.ed.doc->path.len > 0) command(&f, "bc!");

    // Files of the same name are told apart by as much of their
    // directories as it takes.
    editor_resize(&f.ed, 80, 8);
    command(&f, "o celix_bl/one/a.c");
    command(&f, "o celix_bl/two/a.c");
    command(&f, "o celix_bl_b.c");
    command(&f, "o celix_bl/x/one/a.c");
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, " celix_bl/one/a.c  two/a.c  celix_bl_b.c  x/one/a.c"));

    remove_files(&f);
    fixture_end(&f);
}

// `g m` goes to the buffer, other than this one, that was changed last.
static void test_goto_last_modified(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));

    press(&f, "g m");
    CHECK(f.ed.message_is_error && message_text(&f, "No other buffer has been modified"));
    command(&f, "open " FILE_A);
    command(&f, "o " FILE_B);
    press(&f, "g m");
    CHECK(f.ed.message_is_error && message_text(&f, "No other buffer has been modified"));
    CHECK(showing(&f, FILE_B, 2));

    press(&f, "g n i X esc g n");
    CHECK(showing(&f, FILE_B, 2));
    press(&f, "g m");
    CHECK(showing(&f, FILE_A, 2) && text_is(&f, "Xalpha\n"));
    press(&f, "g m");
    CHECK(f.ed.message_is_error && showing(&f, FILE_A, 2));
    press(&f, "g n i Y esc g m");
    CHECK(showing(&f, FILE_A, 2) && text_is(&f, "Xalpha\n"));
    press(&f, "g m");
    CHECK(showing(&f, FILE_B, 2) && text_is(&f, "Ybeta\n"));

    remove_files(&f);
    fixture_end(&f);
}

// Closing a buffer by the name the buffer line gives it, or its path.
static void test_close_by_name(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));
    command(&f, "o " FILE_A);
    command(&f, "o " FILE_B);

    command(&f, "bc nothing");
    CHECK(f.ed.message_is_error && message_text(&f, "no buffer called 'nothing'"));
    CHECK(f.ed.buffer_count == 2);

    command(&f, "o " FILE_A);
    press(&f, "i x esc");
    command(&f, "o " FILE_B);
    command(&f, "bc " FILE_A);
    CHECK(asking(&f, "Unsaved changes in " FILE_A) && f.ed.buffer_count == 2);
    press(&f, "y");
    CHECK(f.ed.buffer_count == 1 && showing(&f, FILE_B, 1) && !f.ed.dialog.box.shown);

    command(&f, "o " FILE_A);
    command(&f, "bc " FILE_B);
    CHECK(f.ed.buffer_count == 1 && showing(&f, FILE_A, 1));
    remove_files(&f);
    fixture_end(&f);
}

// What cannot be opened says why, and one that cannot does not change what is shown.
static void test_open_problems(void) {
    static Fixture f; // too big for the stack
    Err err = {0};
    isize i;
    if (!fixture_start(&f)) return;
    remove_files(&f);

    CHECK(editor_open(&f.ed, S("."), &err) == CX_ERR_IS_DIR && strstr(err.msg, "is a directory"));
    CHECK(f.ed.buffer_count == 1 && f.ed.doc->path.len == 0);

    CHECK(editor_open(&f.ed, S("celix_no_such_dir/x.txt"), &err) == CX_OK);
    CHECK(f.ed.message_level == MESSAGE_WARNING &&
          message_text(&f, "celix_no_such_dir' does not exist"));
    CHECK(f.ed.buffer_count == 1 && f.ed.doc->path.len > 0);

    if (CX_BACKSLASH_IS_SEP) {
        CHECK(editor_open(&f.ed, S("bad<name"), &err) == CX_ERR_BAD_NAME);
        CHECK(f.ed.buffer_count == 1);
    }

    for (i = f.ed.buffer_count; i < EDITOR_BUFFERS_MAX; i++) CHECK(editor_new_buffer(&f.ed) == CX_OK);
    CHECK(editor_open(&f.ed, S(FILE_A), &err) == CX_ERR_OVERFLOW && strstr(err.msg, "1024"));
    fixture_end(&f);
}

// The cursor goes where it was asked to, and text with no file is unsaved text.
static void test_open_at_and_text(void) {
    static Fixture f; // too big for the stack
    Err err = {0};
    if (!fixture_start(&f)) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\nline two\nthird\n")));

    CHECK(editor_open_at(&f.ed, S(FILE_A), 2, 3, &err) == CX_OK);
    CHECK(sel_is(&f, "8-9"));
    CHECK(editor_open_at(&f.ed, S(FILE_A), 99, 0, &err) == CX_OK && sel_is(&f, "21-21"));

    CHECK(editor_open_text(&f.ed, S("x\ny\n"), &err) == CX_OK);
    CHECK(f.ed.doc->path.len == 0 && text_is(&f, "x\ny\n") &&document_is_modified(f.ed.doc));
    CHECK(sel_is(&f, "0-0") && f.ed.buffer_count == 2);
    remove_files(&f);
    fixture_end(&f);
}

// :cd and :pwd; a buffer's relative name becomes a full path, so that it
// is still the same file.
static void test_change_directory(void) {
    static Fixture f; // too big for the stack
    Str before, wanted, now;
    char *shown = NULL;

    if (!fixture_start(&f)) return;
    CHECK(os_cwd(&f.check, &before) == CX_OK);
    command(&f, "o celix_cd_probe.txt");
    CHECK(path_join(&f.check, before, S("celix_cd_probe.txt"), &wanted) == CX_OK);

    command(&f, "cd celix-no-such-directory");
    CHECK(f.ed.message_is_error && message_text(&f, "cannot change directory"));
    CHECK(str_eq(f.ed.doc->path, S("celix_cd_probe.txt")));

    command(&f, "cd ..");
    CHECK(!f.ed.message_is_error && str_eq(f.ed.doc->path, wanted));
    CHECK(!document_is_modified(f.ed.doc));
    command(&f, "pwd");
    CHECK(os_cwd(&f.check, &now) == CX_OK && str_to_cstr(&f.check, now, &shown) == CX_OK);
    CHECK(shown && !str_eq(now, before) &&
          str_ends_with(str_from_cstr(f.ed.message), path_base(now)));
    CHECK(os_chdir(&f.check, before, &(Err){0}) == CX_OK);
    fixture_end(&f);
}

// The keys of the buffer group do what the typed commands do.
static void test_buffer_group_keys(void) {
    static Fixture f;
    if (!fixture_start(&f)) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));
    command(&f, "o " FILE_A);
    command(&f, "o " FILE_B);
    press(&f, "i 1 esc g a i 2 esc space b d");
    CHECK(showing(&f, FILE_A, 2) && asking(&f, "Unsaved changes"));
    press(&f, "esc space b o");
    CHECK(showing(&f, FILE_A, 2) && asking(&f, "Unsaved changes"));
    press(&f, "esc space b w g a space b w g a");
    CHECK(on_disk(&f, FILE_A, "2alpha\n") && on_disk(&f, FILE_B, "1beta\n"));
    press(&f, "space b o");
    CHECK(showing(&f, FILE_A, 1));
    press(&f, "space b d");
    CHECK(showing(&f, "", 1));

    press(&f, "space f c");
    CHECK(f.ed.doc->path.len > 0 && path_is_absolute(f.ed.doc->path));
    remove_files(&f);
    fixture_end(&f);
}

// ":move" renames the file on disk and points the buffer at the new name,
// unsaved changes and all; a name that is taken is refused.
static void test_move(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));

    command(&f, "move " FILE_NEW);
    CHECK(f.ed.message_is_error && message_text(&f, "no file"));
    command(&f, "o " FILE_A);
    press(&f, "i x esc");
    command(&f, "move " FILE_B);
    CHECK(f.ed.message_is_error && message_text(&f, "already exists"));
    CHECK(on_disk(&f, FILE_A, "alpha\n") && on_disk(&f, FILE_B, "beta\n"));
    command(&f, "move " FILE_NEW);
    CHECK(!f.ed.message_is_error && str_eq(f.ed.doc->path, S(FILE_NEW)));
    CHECK(!file_exists(f.ed.scratch, S(FILE_A)) && on_disk(&f, FILE_NEW, "alpha\n"));
    CHECK(document_is_modified(f.ed.doc));
    command(&f, "w");
    CHECK(!f.ed.message_is_error && on_disk(&f, FILE_NEW, "xalpha\n"));

    remove_files(&f);
    fixture_end(&f);
}

void test_buffers(void) {
    test_buffer_group_keys();
    test_change_directory();
    test_open_and_switch();
    test_goto_last_modified();
    test_close_and_quit();
    test_write_guards();
    test_update_reload_read_only();
    test_switch_while_inserting();
    test_prompt_with_buffer_change();
    test_view_kept_per_buffer();
    test_bufferline();
    test_close_by_name();
    test_open_problems();
    test_open_at_and_text();
    test_move();
}
