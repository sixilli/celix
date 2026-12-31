// Undo logs: a file's history kept on disk between sessions, trusted only
// while the file is as the log last saw it, losing only a damaged tail,
// taking the revisions a full history spills, written by one session at a
// time, and offering what a session that died left unsaved.
#include "editor/undo_log.h"

#include "core/history_log.h"
#include "core/path.h"
#include "editor/explorer.h"
#include "editor/recovery.h"
#include "platform/file.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define UNDO_DIR "celix_undo_test"
#define UNDO_FILE UNDO_DIR "/notes.txt"
#define UNDO_OTHER UNDO_DIR "/other.txt"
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

// The path of the one log in the logs directory, put-aside ones and lock
// files apart, in `f->perm` (survives `text_is` resets of `f->check`); empty
// if there is none.
static Str log_file(Fixture *f) {
    ArenaMark mark = arena_mark(&f->check);
    DirList list = {0};
    Str path = {0};
    isize i;
    if (dir_read(&f->check, S(UNDO_LOGS), &list, NULL) != CX_OK) {
        arena_rewind(mark);
        return path;
    }
    for (i = 0; i < list.len; i++) {
        if (str_ends_with(list.items[i].name, S(UNDO_LOG_ASIDE)) ||
            str_ends_with(list.items[i].name, S(UNDO_LOG_LOCK))) {
            continue;
        }
        CHECK(path.len == 0);
        CHECK(path_join(&f->perm, S(UNDO_LOGS), list.items[i].name, &path) == CX_OK);
    }
    arena_rewind(mark);
    return path;
}

// A session that opens the file "one\n", makes two steps and saves, then
// makes a third and leaves without saving it: by the user's word, or, with
// `dies`, as a session told to end from outside does.
static void first_session(bool dies) {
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
    if (dies) undo_log_end(&f.ed, false);
    fixture_end(&f);
}

static void test_undo_log_restore(void) {
    static Fixture f;
    first_session(false);
    if (!session(&f, true, false)) return;

    // The file's history is back, at the revision the file holds, saved,
    // with the cursor where that revision's change left it; the step never
    // saved is there to redo, and is not asked about: its session closed
    // the log.
    command(&f, "o " UNDO_FILE);
    CHECK(text_is(&f, "one two three\n"));
    CHECK(f.ed.doc->history.len == 4 && !document_is_modified(f.ed.doc));
    CHECK(sel_is(&f, "13-14"));
    CHECK(!undo_log_flush_all(&f.ed) && !f.ed.dialog.box.shown);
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
    first_session(false);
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
    first_session(false);
    if (!session(&f, true, false)) return;
    CHECK(str_copy(&f.perm, log_file(&f), &log) == CX_OK && log.len > 0);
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
    first_session(false);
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

// What a session that did not close its log left unsaved is asked about
// when the file is next opened; replaying it leaves the buffer modified,
// with the history to undo through.
static void test_undo_log_replay(void) {
    static Fixture f;
    first_session(true);
    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_FILE);
    CHECK(text_is(&f, "one two three\n") && !document_is_modified(f.ed.doc));
    CHECK(asking(&f, "1 edit from a session that ended without saving"));
    press(&f, "y");
    CHECK(!f.ed.dialog.box.shown && text_is(&f, "one two three four\n"));
    CHECK(document_is_modified(f.ed.doc) && sel_is(&f, "18-19"));
    press(&f, "u u");
    CHECK(text_is(&f, "one two\n"));
    // Asked once: the session that asked holds the log now, and closes it.
    fixture_end(&f);
    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_FILE);
    CHECK(f.ed.doc->history.len == 4 && !f.ed.dialog.box.shown);
    fixture_end(&f);
}

// The other answer puts the log aside and starts the history again. A file
// never saved by the session that died is asked about as well, and a
// recovery file beside it is named in the same question, not in a second
// notice.
static void test_undo_log_left_aside(void) {
    static Fixture f;
    Str log, aside;
    if (!session(&f, true, true)) return;
    command(&f, "o " UNDO_FILE);
    press(&f, "A");
    type(&f, " two");
    press(&f, "esc o");
    type(&f, "three");
    press(&f, "esc");
    undo_log_end(&f.ed, false);
    fixture_end(&f);

    if (!session(&f, true, false)) return;
    CHECK(test_write_file(&f.check, S(UNDO_FILE RECOVERY_SUFFIX), S("one two\nthree\n")));
    CHECK(str_copy(&f.perm, log_file(&f), &log) == CX_OK && log.len > 0);
    command(&f, "o " UNDO_FILE);
    CHECK(text_is(&f, "one\n"));
    CHECK(asking(&f, "2 edits from a session that ended without saving"));
    CHECK(asking(&f, "notes.txt" RECOVERY_SUFFIX));
    CHECK(strstr(f.ed.message, "Unsaved changes") == NULL);
    press(&f, "tab enter");
    CHECK(!f.ed.dialog.box.shown && message_text(&f, "started again"));
    CHECK(text_is(&f, "one\n") && f.ed.doc->history.len == 1 && !document_is_modified(f.ed.doc));
    CHECK(str_concat(&f.check, log, S(UNDO_LOG_ASIDE), &aside) == CX_OK);
    CHECK(file_exists(&f.check, aside) && !file_exists(&f.check, log));
    fixture_end(&f);
}

// A second session on a file does not touch the first one's log: it says
// so, and keeps its history in memory.
static void test_undo_log_one_writer(void) {
    static Fixture first, second;
    Str bytes;
    isize size;
    if (!session(&first, true, true)) return;
    command(&first, "o " UNDO_FILE);
    press(&first, "A");
    type(&first, " two");
    press(&first, "esc");
    CHECK(undo_log_flush_all(&first.ed) == false);
    size = (isize)first.ed.doc->undo_log.size;
    CHECK(size > 0);

    if (session(&second, true, false)) {
        command(&second, "o " UNDO_FILE);
        CHECK(message_text(&second, "open in another session"));
        CHECK(second.ed.doc->undo_log.path.len == 0);
        press(&second, "A");
        type(&second, " elsewhere");
        press(&second, "esc");
        CHECK(undo_log_flush_all(&second.ed) == false);
        command(&second, "w");
        CHECK(undo_log_flush_all(&second.ed) == false);
        press(&second, "u");
        CHECK(text_is(&second, "one\n"));
        fixture_end(&second);
    }
    CHECK(test_read_file(&first.check, log_file(&first), &bytes) && bytes.len == size);
    fixture_end(&first);
}

// Saved under another name, a document takes its history along into the log
// of that name, revisions read from the old log included; a new file gets
// its log at its first save.
static void test_undo_log_other_name(void) {
    static Fixture f;
    first_session(false);
    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_FILE);
    press(&f, "A");
    type(&f, "!");
    press(&f, "esc");
    command(&f, "w " UNDO_OTHER);
    CHECK(str_ends_with(f.ed.doc->undo_log.file, S("other.txt")));
    CHECK(undo_log_flush_all(&f.ed) == false);
    fixture_end(&f);

    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_OTHER);
    CHECK(text_is(&f, "one two three!\n") && f.ed.doc->history.len == 5);
    CHECK(!document_is_modified(f.ed.doc));
    press(&f, "u u");
    CHECK(text_is(&f, "one two\n"));
    // The old name's log is as it was left for the old file.
    command(&f, "o " UNDO_FILE);
    CHECK(text_is(&f, "one two three\n") && f.ed.doc->history.len == 4);

    command(&f, "o " UNDO_DIR "/new.txt");
    press(&f, "i");
    type(&f, "made");
    press(&f, "esc");
    CHECK(f.ed.doc->undo_log.path.len == 0);
    command(&f, "w");
    CHECK(f.ed.doc->undo_log.started);
    fixture_end(&f);

    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_DIR "/new.txt");
    CHECK(f.ed.doc->history.len == 2);
    press(&f, "u");
    CHECK(text_is(&f, ""));
    fixture_end(&f);
}

// A file given another name takes its log along at once, what the log held
// and what is done afterwards; the old name's log goes with the old name.
static void test_undo_log_moved(void) {
    static Fixture f;
    Str old_log;
    first_session(false);
    if (!session(&f, true, false)) return;
    CHECK(str_copy(&f.perm, log_file(&f), &old_log) == CX_OK && old_log.len > 0);
    command(&f, "o " UNDO_FILE);
    command(&f, "move " UNDO_OTHER);
    CHECK(str_ends_with(f.ed.doc->undo_log.file, S("other.txt")));
    CHECK(!file_exists(&f.check, old_log));
    press(&f, "A");
    type(&f, "!");
    press(&f, "esc");
    fixture_end(&f);

    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_OTHER);
    CHECK(text_is(&f, "one two three\n") && f.ed.doc->history.len == 5);
    CHECK(!document_is_modified(f.ed.doc));
    press(&f, "u");
    CHECK(text_is(&f, "one two\n"));
    fixture_end(&f);
}

// With a loop, a flush leaves putting the log on the disk to a job: what was
// written is in the file at once, one flush is in flight at a time, and what
// is written meanwhile is flushed when it comes back. A log put aside, and a
// buffer closed, while a flush is in flight wait for it, and its result
// touches nothing afterwards.
static void test_undo_log_background(void) {
    static Fixture f;
    Arena loop_arena = {0};
    Loop *loop = NULL;
    Document *d;
    UndoLog *l;
    Str log, aside, bytes;
    int round;

    if (!session(&f, true, true)) return;
    if (arena_init(&loop_arena, MB(4)) != CX_OK ||
        loop_create(&loop_arena, &loop, NULL) != CX_OK) {
        CHECK(false);
        fixture_end(&f);
        return;
    }
    command(&f, "o " UNDO_FILE);
    press(&f, "A");
    type(&f, " two");
    press(&f, "esc");
    command(&f, "w");
    d = f.ed.doc;
    l = &d->undo_log;
    CHECK(str_copy(&f.perm, log_file(&f), &log) == CX_OK && log.len > 0);
    CHECK(str_concat(&f.perm, log, S(UNDO_LOG_ASIDE), &aside) == CX_OK);
    CHECK(l->started && !l->sync);

    for (round = 0; round < 2; round++) {
        press(&f, "A");
        type(&f, " more");
        press(&f, "esc");
        CHECK(undo_log_flush(l, f.ed.scratch, &d->history, d->history_drops, f.ed.now_ms, loop) ==
              CX_OK);
        CHECK(l->sync && l->unsynced.open == (round == 1));
        CHECK(test_read_file(&f.check, log, &bytes) && bytes.len == l->size);
    }
    CHECK(job_live_count(loop) == 1);
    CHECK(loop_run(loop) == CX_OK);
    CHECK(!l->sync && !l->unsynced.open && l->problems == 0 && job_live_count(loop) == 0);

    press(&f, "A");
    type(&f, " aside");
    press(&f, "esc");
    CHECK(undo_log_flush(l, f.ed.scratch, &d->history, d->history_drops, f.ed.now_ms, loop) ==
          CX_OK);
    CHECK(l->sync != NULL);
    command(&f, "undo-log-aside");
    CHECK(message_text(&f, "started again") && !l->sync && l->problems == 0);
    CHECK(file_exists(&f.check, aside) && !file_exists(&f.check, log));

    press(&f, "A");
    type(&f, " closed");
    press(&f, "esc");
    command(&f, "w");
    press(&f, "A");
    type(&f, "!");
    press(&f, "esc");
    CHECK(undo_log_flush(l, f.ed.scratch, &d->history, d->history_drops, f.ed.now_ms, loop) ==
          CX_OK);
    CHECK(l->sync != NULL && job_live_count(loop) == 2);
    fixture_end(&f);
    CHECK(loop_run(loop) == CX_OK && job_live_count(loop) == 0);
    loop_destroy(loop);
    arena_destroy(&loop_arena);

    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_FILE);
    CHECK(f.ed.doc->history.len == 3 && history_redo_target(&f.ed.doc->history) == 2);
    fixture_end(&f);
}

// A session that dies with its history moved leaves word of where it stood:
// the replay goes there, by undo and redo, on the branch it was on, and not
// to the newest revision; the question counts those steps.
static void test_undo_log_stood(void) {
    static Fixture f;
    UndoLog *l;
    Str bytes;
    if (!session(&f, true, true)) return;
    command(&f, "o " UNDO_FILE);
    l = &f.ed.doc->undo_log;
    press(&f, "A");
    type(&f, " two");
    press(&f, "esc A");
    type(&f, " three");
    press(&f, "esc");
    command(&f, "w");
    CHECK(l->version == HISTORY_LOG_VERSION && l->stood == 2);
    press(&f, "u A");
    type(&f, " five");
    press(&f, "esc A");
    type(&f, " six");
    press(&f, "esc");
    CHECK(!undo_log_flush_all(&f.ed) && l->stood == 4);
    // Nothing is written for a history that stands where the log says.
    CHECK(test_read_file(&f.check, log_file(&f), &bytes) && bytes.len == l->size);
    CHECK(!undo_log_flush_all(&f.ed));
    CHECK(test_read_file(&f.check, log_file(&f), &bytes) && bytes.len == l->size);
    press(&f, "u");
    CHECK(text_is(&f, "one two five\n"));
    CHECK(!undo_log_flush_all(&f.ed) && l->stood == 3);
    CHECK(test_read_file(&f.check, log_file(&f), &bytes) && bytes.len == l->size);
    undo_log_end(&f.ed, false);
    fixture_end(&f);

    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_FILE);
    l = &f.ed.doc->undo_log;
    CHECK(text_is(&f, "one two three\n") && f.ed.doc->history.len == 5);
    CHECK(asking(&f, "2 edits from a session that ended without saving"));
    // Until the history is moved, the log keeps saying where that session
    // stood, so that the question is not lost with this session.
    CHECK(!undo_log_flush_all(&f.ed) && l->stood == 3);
    press(&f, "y");
    CHECK(text_is(&f, "one two five\n") && document_is_modified(f.ed.doc));
    press(&f, "U");
    CHECK(text_is(&f, "one two five six\n"));
    press(&f, "u u U");
    CHECK(text_is(&f, "one two five\n"));
    fixture_end(&f);
}

// A log of version 1 is read and replayed as it always was, to its newest
// revision, and appended to as it is; it becomes one of version 2 when it
// first has to say where the history stands.
static void test_undo_log_version_1(void) {
    static Fixture f;
    static u8 copy[4096];
    UndoLog *l;
    Str log, bytes;
    first_session(true);
    if (!session(&f, true, false)) return;
    CHECK(str_copy(&f.perm, log_file(&f), &log) == CX_OK && log.len > 0);
    CHECK(test_read_file(&f.check, log, &bytes) && bytes.len <= (isize)sizeof copy &&
          bytes.ptr[6] == HISTORY_LOG_VERSION);
    memcpy(copy, bytes.ptr, (usize)bytes.len);
    copy[6] = 1;
    CHECK(test_write_file(&f.check, log, (Str){copy, bytes.len}));

    command(&f, "o " UNDO_FILE);
    l = &f.ed.doc->undo_log;
    CHECK(text_is(&f, "one two three\n") && l->version == 1);
    CHECK(asking(&f, "1 edit from a session that ended without saving"));
    press(&f, "y");
    CHECK(text_is(&f, "one two three four\n"));
    press(&f, "A");
    type(&f, "!");
    press(&f, "esc");
    CHECK(!undo_log_flush_all(&f.ed) && l->offsets.len == 5);
    CHECK(test_read_file(&f.check, log, &bytes) && bytes.len == l->size && bytes.ptr[6] == 1);
    press(&f, "u");
    CHECK(!undo_log_flush_all(&f.ed) && l->version == HISTORY_LOG_VERSION && l->problems == 0);
    CHECK(test_read_file(&f.check, log, &bytes) && bytes.len == l->size &&
          bytes.ptr[6] == HISTORY_LOG_VERSION);
    undo_log_end(&f.ed, false);
    fixture_end(&f);

    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_FILE);
    CHECK(f.ed.doc->history.len == 5 && asking(&f, "1 edit from a session"));
    press(&f, "y");
    CHECK(text_is(&f, "one two three four\n"));
    fixture_end(&f);
}

// With a loop, a log's first write is a job's too: until it is back nothing
// is appended and nothing counts as stored, and what is committed meanwhile
// goes in afterwards. A flush that must be made in place waits for it.
static void test_undo_log_first_write(void) {
    static Fixture f;
    Arena loop_arena = {0};
    Loop *loop = NULL;
    Document *d;
    UndoLog *l;
    Str bytes;

    if (!session(&f, true, true)) return;
    if (arena_init(&loop_arena, MB(4)) != CX_OK ||
        loop_create(&loop_arena, &loop, NULL) != CX_OK) {
        CHECK(false);
        fixture_end(&f);
        return;
    }
    command(&f, "o " UNDO_FILE);
    d = f.ed.doc;
    l = &d->undo_log;
    press(&f, "A");
    type(&f, " two");
    press(&f, "esc");
    CHECK(undo_log_flush(l, f.ed.scratch, &d->history, d->history_drops, f.ed.now_ms, loop) ==
          CX_OK);
    CHECK(l->replacing && l->sync && l->offsets.len == 2);
    CHECK(undo_log_stored(l, d->history_drops) == 0);
    press(&f, "A");
    type(&f, " three");
    press(&f, "esc");
    CHECK(undo_log_flush(l, f.ed.scratch, &d->history, d->history_drops, f.ed.now_ms, loop) ==
          CX_OK);
    CHECK(l->replacing && l->offsets.len == 2 && !l->unsynced.open);
    CHECK(loop_run(loop) == CX_OK && job_live_count(loop) == 0);
    CHECK(!l->replacing && !l->sync && l->problems == 0);
    CHECK(undo_log_stored(l, d->history_drops) == 2);
    CHECK(test_read_file(&f.check, log_file(&f), &bytes) && bytes.len == l->size);
    CHECK(undo_log_flush(l, f.ed.scratch, &d->history, d->history_drops, f.ed.now_ms, loop) ==
          CX_OK);
    CHECK(!l->replacing && l->sync && l->offsets.len == 3);
    CHECK(loop_run(loop) == CX_OK);

    command(&f, "undo-log-aside");
    press(&f, "A");
    type(&f, " four");
    press(&f, "esc");
    CHECK(undo_log_flush(l, f.ed.scratch, &d->history, d->history_drops, f.ed.now_ms, loop) ==
          CX_OK);
    CHECK(l->replacing);
    command(&f, "w");
    CHECK(!l->replacing && !l->sync && l->problems == 0 && !l->seen_due);
    CHECK(test_read_file(&f.check, log_file(&f), &bytes) && bytes.len == l->size);
    fixture_end(&f);
    CHECK(loop_run(loop) == CX_OK && job_live_count(loop) == 0);
    loop_destroy(loop);
    arena_destroy(&loop_arena);

    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_FILE);
    CHECK(text_is(&f, "one two three four\n") && f.ed.doc->history.len == 2);
    fixture_end(&f);
}

// The timer's flush with the editor's own loop: the first write and the
// flushes after it are jobs of that loop. A flush that fails there, its
// handle closed under it, freezes the log and is said once.
static void test_undo_log_editor_loop(void) {
    static Fixture f;
    UndoLog *l;
    File closed;
    Str bytes;

    if (!session(&f, true, true)) return;
    command(&f, "o " UNDO_FILE);
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }
    l = &f.ed.doc->undo_log;
    press(&f, "A");
    type(&f, " two");
    press(&f, "esc");
    CHECK(!undo_log_flush_all(&f.ed) && l->replacing && job_live_count(f.loop) == 1);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(!l->replacing && !l->sync && f.ed.undo_logs_written);
    CHECK(test_read_file(&f.check, log_file(&f), &bytes) && bytes.len == l->size);

    press(&f, "A");
    type(&f, " three");
    press(&f, "esc");
    CHECK(!undo_log_flush_all(&f.ed) && l->sync && !l->unsynced.open);
    press(&f, "A");
    type(&f, " four");
    press(&f, "esc");
    CHECK(!undo_log_flush_all(&f.ed) && l->sync && l->unsynced.open);
    closed = l->unsynced;
    file_close(&closed);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(!l->sync && !l->unsynced.open && l->frozen && l->problems == 1);
    CHECK(undo_log_flush_all(&f.ed) && message_text(&f, "Undo history no longer kept"));
    press(&f, "A");
    type(&f, " five");
    press(&f, "esc");
    CHECK(!undo_log_flush_all(&f.ed) && l->offsets.len == 4);
    fixture_end(&f);
}

// A file renamed in the explorer takes its log along as `:move` does.
static void test_undo_log_explorer_rename(void) {
    static Fixture f;
    Str home, old_log;
    Err err = {0};
    Buffer *b;
    int step;

    first_session(false);
    if (!session(&f, true, false)) return;
    CHECK(os_cwd(&f.perm, &home) == CX_OK);
    CHECK(os_full_path(&f.perm, log_file(&f), &old_log) == CX_OK && old_log.len > 0);
    CHECK(os_chdir(&f.check, S(UNDO_DIR), &err) == CX_OK && editor_refresh_cwd(&f.ed) == CX_OK);
    command(&f, "o notes.txt");
    CHECK(f.ed.doc->history.len == 4);
    press(&f, "space e e");
    for (step = 0; step < 4; step++) {
        const Explorer *x = &f.ed.explorer;
        if (x->nodes.len > 0 && str_eq(x->nodes.items[x->selected].name, S("notes.txt"))) break;
        press(&f, "j");
    }
    command(&f, "explorer-rename! other.txt");
    b = editor_buffer_for_path(&f.ed, S("other.txt"));
    CHECK(b && str_ends_with(b->doc.undo_log.file, S("other.txt")) && b->doc.undo_log.started);
    CHECK(!file_exists(&f.check, old_log));
    CHECK(os_chdir(&f.check, home, &err) == CX_OK);
    fixture_end(&f);

    if (!session(&f, true, false)) return;
    command(&f, "o " UNDO_OTHER);
    CHECK(text_is(&f, "one two three\n") && f.ed.doc->history.len == 4);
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
    test_undo_log_replay();
    test_undo_log_left_aside();
    test_undo_log_one_writer();
    test_undo_log_other_name();
    test_undo_log_moved();
    test_undo_log_background();
    test_undo_log_stood();
    test_undo_log_version_1();
    test_undo_log_first_write();
    test_undo_log_editor_loop();
    test_undo_log_explorer_rename();
    if (arena_init(&a, MB(1)) == CX_OK) {
        CHECK(test_remove_all(&a, S(UNDO_DIR)));
        arena_destroy(&a);
    }
}
