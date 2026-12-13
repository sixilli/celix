// Undo logs: a file's history kept on disk between sessions, trusted only
// while the file is as the log last saw it, losing only a damaged tail, and
// taking the revisions a full history spills.
#include "editor/undo_log.h"

#include "core/path.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define UNDO_DIR "celix_undo_test"
#define UNDO_FILE UNDO_DIR "/notes.txt"
#define UNDO_LOGS UNDO_DIR "/logs"

// Starts an editor that keeps its logs under the build directory, as it
// does once the first frame is out (with `first_frame`). With `fresh`, the
// file is "one\n" and there are no logs. False if it could not start.
static bool session(Fixture *f, bool first_frame, bool fresh) {
    if (!fixture_start(f)) return false;
    CHECK(os_full_path(&f->perm, S(UNDO_LOGS), &f->ed.undo_dir) == CX_OK);
    f->ed.disk_watch_on = first_frame;
    if (fresh) {
        CHECK(test_remove_all(&f->check, S(UNDO_DIR)));
        CHECK(dir_create_all(&f->check, S(UNDO_DIR)) == CX_OK);
        CHECK(test_write_file(&f->check, S(UNDO_FILE), S("one\n")));
    }
    return true;
}

// The path of the one log in the logs directory, put-aside ones apart, in
// `f->check`; empty if there is none.
static Str log_file(Fixture *f) {
    DirList list = {0};
    Str path = {0};
    isize i;
    if (dir_read(&f->check, S(UNDO_LOGS), &list, NULL) != CX_OK) return path;
    for (i = 0; i < list.len; i++) {
        if (str_ends_with(list.items[i].name, S(UNDO_LOG_ASIDE))) continue;
        CHECK(path.len == 0);
        CHECK(path_join(&f->check, S(UNDO_LOGS), list.items[i].name, &path) == CX_OK);
    }
    return path;
}

// A session that opens the file "one\n", makes two steps and saves, then
// makes a third and leaves without saving it.
static void first_session(void) {
    static Fixture f;
    if (!session(&f, true, true)) return;
    command(&f, "o " UNDO_FILE);
    press(&f, "A");
    type(&f, " two");
    press(&f, "esc A");
    type(&f, " three");
    press(&f, "esc");
    // Nothing is written on the way of a key; the save writes the log.
    CHECK(log_file(&f).len == 0);
    command(&f, "w");
    CHECK(log_file(&f).len > 0);
    press(&f, "A");
    type(&f, " four");
    press(&f, "esc");
    CHECK(text_is(&f, "one two three four\n"));
    fixture_end(&f);
}

static void test_undo_log_restore(void) {
    static Fixture f;
    first_session();
    if (!session(&f, true, false)) return;

    // The file's history is back, at the revision the file holds, saved;
    // the step never saved is there to redo.
    command(&f, "o " UNDO_FILE);
    CHECK(text_is(&f, "one two three\n"));
    CHECK(f.ed.doc->history.len == 4 && !document_is_modified(f.ed.doc));
    press(&f, "u");
    CHECK(text_is(&f, "one two\n"));
    press(&f, "u");
    CHECK(text_is(&f, "one\n"));
    command(&f, "later 3");
    CHECK(text_is(&f, "one two three four\n"));
    command(&f, "earlier 2");
    CHECK(text_is(&f, "one two\n"));

    // A new step after those goes on the end of the same log.
    press(&f, "A");
    type(&f, "!");
    press(&f, "esc");
    CHECK(undo_log_flush_all(&f.ed) == false);
    CHECK(f.ed.doc->undo_log.offsets.len == 5);
    fixture_end(&f);
}

// Opened before the first frame, a file's log is read only after it.
static void test_undo_log_after_first_frame(void) {
    static Fixture f;
    first_session();
    if (!session(&f, false, false)) return;
    command(&f, "o " UNDO_FILE);
    CHECK(f.ed.doc->history.len == 1 && f.ed.doc->undo_log.wanted);
    if (fixture_attach_loop(&f, NULL, NULL)) {
        CHECK(f.ed.doc->history.len == 4 && !f.ed.doc->undo_log.wanted);
    }
    fixture_end(&f);
}

// A file changed since its log saw it puts the log aside, and says so.
static void test_undo_log_aside(void) {
    static Fixture f;
    Str log;
    first_session();
    if (!session(&f, true, false)) return;
    log = log_file(&f);
    CHECK(test_write_file(&f.check, S(UNDO_FILE), S("changed elsewhere\n")));
    command(&f, "o " UNDO_FILE);
    CHECK(text_is(&f, "changed elsewhere\n"));
    CHECK(f.ed.doc->history.len == 1);
    CHECK(message_text(&f, "put aside"));
    {
        Str aside;
        CHECK(str_concat(&f.check, log, S(UNDO_LOG_ASIDE), &aside) == CX_OK);
        CHECK(file_exists(&f.check, aside) && !file_exists(&f.check, log));
    }
    fixture_end(&f);
}

// A log cut short loses its last record and keeps the rest.
static void test_undo_log_cut(void) {
    static Fixture f;
    Str log, bytes;
    first_session();
    if (!session(&f, true, false)) return;
    log = log_file(&f);
    CHECK(test_read_file(&f.check, log, &bytes));
    CHECK(test_write_file(&f.check, log, (Str){bytes.ptr, bytes.len - 3}));
    command(&f, "o " UNDO_FILE);
    CHECK(text_is(&f, "one two three\n"));
    CHECK(f.ed.doc->history.len == 3 && history_redo_target(&f.ed.doc->history) == -1);
    press(&f, "u u");
    CHECK(text_is(&f, "one\n"));
    // The damaged tail is gone from the file, so what follows is read again.
    CHECK(test_read_file(&f.check, log, &bytes) && bytes.len == f.ed.doc->undo_log.size);
    fixture_end(&f);
}

// With the setting off, no log is made.
static void test_undo_log_off(void) {
    static Fixture f;
    if (!session(&f, true, true)) return;
    command(&f, "set undo-file false");
    command(&f, "o " UNDO_FILE);
    press(&f, "A");
    type(&f, " two");
    press(&f, "esc");
    command(&f, "w");
    CHECK(f.ed.doc->undo_log.path.len == 0 && !dir_exists(&f.check, S(UNDO_LOGS)));
    fixture_end(&f);
}

// A full history spills the revisions its log holds, rather than dropping
// them, and reads them back as undo reaches them.
static void test_undo_log_spill(void) {
    enum { STEPS = 24, PIECE = 100 * 1000 };
    static Fixture f;
    static u8 piece[PIECE];
    Document *d;
    isize i, spilled = 0;

    if (!session(&f, true, true)) return;
    CHECK(test_write_file(&f.check, S(UNDO_FILE), S("start\n")));
    command(&f, "set history-size 1");
    command(&f, "o " UNDO_FILE);
    d = f.ed.doc;
    for (i = 0; i < STEPS; i++) {
        Transaction t = {0};
        memset(piece, 'a' + (int)(i % 26), sizeof piece);
        CHECK(changeset_retain(&f.check, &t.changes, d->text.len) == CX_OK);
        CHECK(changeset_insert(&f.check, &t.changes, (Str){piece, PIECE}) == CX_OK);
        CHECK(selection_point(&f.check, d->text.len, &t.selection) == CX_OK);
        CHECK(document_apply(d, &t) == CX_OK && document_commit(d, f.ed.now_ms) == CX_OK);
        CHECK(undo_log_flush_all(&f.ed) == false);
        arena_reset(&f.check);
    }
    for (i = 0; i < d->history.len; i++) {
        if (d->history.items[i].spilled) spilled++;
    }
    CHECK(d->history_drops == 0 && d->history.len == STEPS + 1 && spilled > 0);
    CHECK(d->text.len == 6 + STEPS * PIECE);

    command(&f, "earlier 1000");
    CHECK(text_is(&f, "start\n"));
    command(&f, "later 3");
    CHECK(d->text.len == 6 + 3 * PIECE && rope_byte_at(d->text, 6 + 2 * PIECE) == 'c');
    command(&f, "later 1000");
    CHECK(d->text.len == 6 + STEPS * PIECE);
    fixture_end(&f);
}

void test_undo_log(void) {
    Arena a;
    test_undo_log_restore();
    test_undo_log_after_first_frame();
    test_undo_log_aside();
    test_undo_log_cut();
    test_undo_log_off();
    test_undo_log_spill();
    if (arena_init(&a, MB(1)) == CX_OK) {
        CHECK(test_remove_all(&a, S(UNDO_DIR)));
        arena_destroy(&a);
    }
}
