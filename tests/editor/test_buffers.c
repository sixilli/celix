// Several documents open at once.
#include "platform/file.h"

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
    Str got;
    arena_reset(&f->check);
    return test_read_file(&f->check, (Str){(const u8 *)path, (isize)strlen(path)}, &got) &&
           str_eq(got, (Str){(const u8 *)want, (isize)strlen(want)});
}

static bool showing(Fixture *f, const char *path, isize count) {
    Str want = {(const u8 *)path, (isize)strlen(path)};
    bool ok = str_eq(f->ed.doc->path, want) && f->ed.buffer_count == count &&
              f->ed.doc == &f->ed.buffer->doc && f->ed.view == &f->ed.buffer->view;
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
    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    remove_files(&f);
    editor_resize(&f.ed, 80, 8); // room for the whole status line
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\nline two\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));

    // One buffer to begin with: a scratch one, with nothing to go back to.
    CHECK(showing(&f, "", 1) && f.ed.last_buffer == NULL);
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
    CHECK(text_is(&f, "alpha\nliXne two\n") && sel_is(&f, "9-10"));
    press(&f, "g n");
    CHECK(showing(&f, FILE_B, 2) && sel_is(&f, "0-1"));
    press(&f, "u"); // nothing to undo here
    CHECK(text_is(&f, "beta\n"));
    press(&f, "g n"); // round the end of the list
    CHECK(showing(&f, FILE_A, 2) && sel_is(&f, "9-10") && text_is(&f, "alpha\nliXne two\n"));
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
    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
    remove_files(&f);
    CHECK(test_write_file(&f.check, S(FILE_A), S("alpha\n")));
    CHECK(test_write_file(&f.check, S(FILE_B), S("beta\n")));
    command(&f, "o " FILE_A);
    command(&f, "o " FILE_B);
    press(&f, "g a i 1 esc g a");
    CHECK(showing(&f, FILE_B, 2) && editor_modified_count(&f.ed) == 1);

    // Quitting looks at every buffer, not just the one on screen.
    command(&f, "q");
    CHECK(!f.ed.quit && f.ed.message_is_error);
    CHECK(message_text(&f, "Unsaved changes in 1 buffer (" FILE_A ")"));
    command(&f, "qa");
    CHECK(!f.ed.quit);

    // Closing: refused with unsaved changes, unless forced. The buffer
    // shown before takes over.
    command(&f, "bc");
    CHECK(showing(&f, FILE_A, 1) && text_is(&f, "1alpha\n"));
    command(&f, "bc");
    CHECK(showing(&f, FILE_A, 1) && message_text(&f, "Unsaved changes"));
    command(&f, "o " FILE_B);
    press(&f, "g a");
    command(&f, "bc!");
    CHECK(showing(&f, FILE_B, 1) && f.ed.last_buffer == NULL);
    // Closing the only buffer leaves a scratch one.
    command(&f, "buffer-close");
    CHECK(showing(&f, "", 1) && text_is(&f, ""));
    command(&f, "bc");
    CHECK(showing(&f, "", 1));
    // With no neighbour remembered, the next in the list takes over.
    command(&f, "o " FILE_A);
    command(&f, "o " FILE_B);
    CHECK(editor_show_buffer(&f.ed, f.ed.buffers[0]) == CX_OK);
    f.ed.last_buffer = NULL;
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
    CHECK(!f.ed.quit && message_text(&f, "([scratch])"));
    command(&f, "w " FILE_NEW);
    CHECK(showing(&f, FILE_NEW, 3) && on_disk(&f, FILE_NEW, "x"));
    command(&f, "wqa");
    CHECK(f.ed.quit);
    f.ed.quit = false;
    press(&f, "i y esc");
    command(&f, "qa!");
    CHECK(f.ed.quit);

    remove_files(&f);
    fixture_end(&f);
}

// Leaving a buffer in the middle of typing (only a binding of the user's
// can do it) ends the undo step there, and the typing carries on in the
// other buffer.
static void test_switch_while_inserting(void) {
    static Fixture f; // too big for the stack
    fixture_start(&f);
    CHECK(f.ready);
    if (!f.ready) return;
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

void test_buffers(void) {
    test_open_and_switch();
    test_close_and_quit();
    test_switch_while_inserting();
}
