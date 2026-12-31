// Tests of editor/disk_watch: a buffer's file changed or removed by another
// program is noticed by a check, not by a save.
#include "editor/disk_watch.h"

#include "core/path.h"
#include "platform/os.h"

#include "editor_fixture.h"

#define WATCHED "celix_dw.txt"

static void forget_message(Fixture *f) {
    f->ed.message[0] = 0;
}

static void test_unmodified_is_reloaded(void) {
    static Fixture f;
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\ntwo\n")));
    command(&f, "o " WATCHED);
    f.ed.disk_watch_on = true;
    forget_message(&f);

    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0);
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\ntwo\nthree\n")));
    CHECK(disk_watch_check_all(&f.ed));
    CHECK(!f.ed.message_is_error && message_text(&f, "Reloaded '" WATCHED "': changed on disk"));
    CHECK(text_is(&f, "one\ntwo\nthree\n") && !document_is_modified(f.ed.doc));
    CHECK(document_disk_state(f.ed.doc) == DOCUMENT_DISK_SAME);

    forget_message(&f);
    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0);
    press(&f, "u");
    CHECK(text_is(&f, "one\ntwo\n"));

    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

static void test_modified_is_left_alone(void) {
    static Fixture f;
    Grid g;
    ViewCursor cursor;
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\n")));
    command(&f, "o " WATCHED);
    f.ed.disk_watch_on = true;
    press(&f, "i X esc");
    forget_message(&f);

    CHECK(test_write_file(&f.check, S(WATCHED), S("one\nmore\n")));
    CHECK(disk_watch_check_all(&f.ed));
    CHECK(asking(&f, "'" WATCHED "' changed on disk."));
    press(&f, "esc");
    CHECK(text_is(&f, "Xone\n") && document_is_modified(f.ed.doc));
    CHECK(document_disk_state(f.ed.doc) == DOCUMENT_DISK_CHANGED);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, ".txt [+] [!]"));

    forget_message(&f);
    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0);
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\nmore\nstill\n")));
    CHECK(disk_watch_check_all(&f.ed) && asking(&f, "changed on disk"));

    press(&f, "y");
    CHECK(text_is(&f, "one\nmore\nstill\n") && document_disk_state(f.ed.doc) == DOCUMENT_DISK_SAME);

    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

static void test_auto_reload_off(void) {
    static Fixture f;
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\n")));
    command(&f, "o " WATCHED);
    f.ed.disk_watch_on = true;
    command(&f, "set auto-reload false");
    CHECK(!f.ed.auto_reload);
    forget_message(&f);

    CHECK(test_write_file(&f.check, S(WATCHED), S("one\nmore\n")));
    CHECK(disk_watch_check_all(&f.ed) && asking(&f, "changed on disk"));
    press(&f, "n");
    CHECK(text_is(&f, "one\n") && document_disk_state(f.ed.doc) == DOCUMENT_DISK_CHANGED);

    press(&f, "i");
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\nmore\nstill\n")));
    CHECK(disk_watch_check_all(&f.ed) && !f.ed.dialog.box.shown);
    CHECK(message_text(&f, "changed on disk; :reload! to take it"));

    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

static void test_deleted_file(void) {
    static Fixture f;
    Grid g;
    ViewCursor cursor;
    Str full;
    StrBuf open;
    if (!fixture_start(&f)) return;
    strbuf_init(&open, &f.check);
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\n")));
    command(&f, "o " WATCHED);
    f.ed.disk_watch_on = true;
    forget_message(&f);

    // Not until the file system's clock has moved on: the file saved below
    // has the size of this one, and with its time too it would be taken for
    // the one that went.
    CHECK(test_write_file_after(&f.check, S(WATCHED ".later"), S(""), S(WATCHED)));
    test_remove_file(&f.check, S(WATCHED ".later"));
    CHECK(file_remove(&f.check, S(WATCHED)) == CX_OK);
    CHECK(disk_watch_check_all(&f.ed));
    CHECK(message_text(&f, "'" WATCHED "' is gone from disk") && text_is(&f, "one\n"));
    CHECK(document_disk_state(f.ed.doc) == DOCUMENT_DISK_GONE);
    CHECK(draw(&f, &g, &cursor) && row_has(&g, 6, ".txt [gone]"));

    forget_message(&f);
    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0);

    command(&f, "w");
    CHECK(!f.ed.message_is_error && test_file_is(&f.check, S(WATCHED), S("one\n")));
    CHECK(document_disk_state(f.ed.doc) == DOCUMENT_DISK_SAME);
    forget_message(&f);
    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0);

    // A file opened by its whole name is named as the status line names
    // it, so that the message's point is not pushed off the row.
    CHECK(os_full_path(&f.check, S(WATCHED), &full) == CX_OK);
    command(&f, "bc");
    CHECK(strbuf_append(&open, S("o ")) == CX_OK && strbuf_append(&open, full) == CX_OK &&
          strbuf_append_byte(&open, 0) == CX_OK);
    command(&f, (const char *)open.ptr);
    CHECK(file_remove(&f.check, S(WATCHED)) == CX_OK);
    CHECK(disk_watch_check_all(&f.ed));
    CHECK(str_starts_with(str_from_cstr(f.ed.message), S("'" WATCHED "' is gone from disk")));

    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

static void test_own_save_and_first_frame(void) {
    static Fixture f;
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\n")));
    command(&f, "o " WATCHED);

    CHECK(test_write_file(&f.check, S(WATCHED), S("one\nmore\n")));
    forget_message(&f);
    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0 && text_is(&f, "one\n"));

    f.ed.disk_watch_on = true;
    press(&f, "i X esc");
    command(&f, "w!");
    forget_message(&f);
    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0);
    CHECK(document_disk_state(f.ed.doc) == DOCUMENT_DISK_SAME);

    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

static void test_shown_and_poll(void) {
    static Fixture f;
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\n")));
    command(&f, "o " WATCHED);
    command(&f, "new");
    f.ed.disk_watch_on = true;

    CHECK(test_write_file(&f.check, S(WATCHED), S("one\nmore\n")));
    CHECK(disk_watch_poll(&f.ed) && !f.ed.focus_events_seen);
    command(&f, "bp");
    CHECK(text_is(&f, "one\nmore\n"));
    command(&f, "bn");

    editor_focus_gained(&f.ed);
    CHECK(f.ed.focus_events_seen);
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\n")));
    CHECK(!disk_watch_poll(&f.ed));
    forget_message(&f);
    command(&f, "bp");
    CHECK(message_text(&f, "Reloaded") && text_is(&f, "one\n"));

    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

// A file that cannot be looked at is reported once, and again only after a
// check that could.
static void test_stat_failure_reported_once(void) {
    static Fixture f;
    static u8 too_long[40000];
    Str bad = {too_long, sizeof too_long};
    if (!fixture_start(&f)) return;
    memset(too_long, 'a', sizeof too_long);
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("one\n")));
    command(&f, "o " WATCHED);
    f.ed.disk_watch_on = true;
    forget_message(&f);

    CHECK(document_set_path(f.ed.doc, bad) == CX_OK);
    f.ed.doc->disk_known = true;
    CHECK(disk_watch_check_all(&f.ed) && f.ed.message_is_error && message_text(&f, "Cannot look at"));
    forget_message(&f);
    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0);
    CHECK(!disk_watch_check_all(&f.ed) && f.ed.message[0] == 0);

    CHECK(document_set_path(f.ed.doc, S(WATCHED)) == CX_OK);
    f.ed.doc->disk_known = true;
    CHECK(!disk_watch_check_all(&f.ed));
    CHECK(document_set_path(f.ed.doc, bad) == CX_OK);
    f.ed.doc->disk_known = true;
    CHECK(disk_watch_check_all(&f.ed) && message_text(&f, "Cannot look at"));

    CHECK(document_set_path(f.ed.doc, S(WATCHED)) == CX_OK);
    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

// The file a watch test opens, and the one it renames over it, in a
// directory of their own (test_watch_dir); set by start_watching.
static Str g_watched;
static Str g_watched_temp;
// The longest a change may take to be noticed before the test fails.
#define WAKE_WAIT_MS 5000
// How long a test waits to be sure that nothing more happens.
#define QUIET_WAIT_MS 300

static void stop_on_wake(void *user) {
    Fixture *f = user;
    f->wakes++;
    loop_stop(f->loop);
}

// Runs the loop until the editor asks for a frame or `ms` have passed.
// Whether it asked.
static bool run_until_wake(Fixture *f, u64 ms) {
    TestTimeout timeout;
    int before = f->wakes;
    if (!test_timeout_start(&timeout, f->loop, ms)) return false;
    while (f->wakes == before && !timeout.expired) loop_turn(f->loop);
    test_timeout_cancel(&timeout);
    return f->wakes > before;
}

// Opens g_watched holding `text`, then attaches the loop, as the first
// frame does, which starts the watch on its directory.
static bool start_watching(Fixture *f, const char *text) {
    Str dir;
    Err err = {0};
    bool ok;
    if (!fixture_start(f)) return false;
    ok = test_watch_dir(&f->perm, "celix_dw_dir", &dir) &&
         path_join(&f->perm, dir, S("watched.txt"), &g_watched) == CX_OK &&
         path_join(&f->perm, dir, S("watched.txt.tmp"), &g_watched_temp) == CX_OK;
    CHECK(ok);
    if (!ok) return false;
    test_remove_file(&f->check, g_watched_temp);
    CHECK(test_write_file(&f->check, g_watched, str_from_cstr(text)));
    CHECK(editor_open(&f->ed, g_watched, &err) == CX_OK);
    if (!fixture_attach_loop(f, stop_on_wake, f)) return false;
    CHECK(f->ed.buffer->disk_dir && f->ed.buffer->disk_dir->watch);
    test_watch_settle(f->loop);
    return true;
}

static void stop_watching(Fixture *f) {
    test_remove_file(&f->check, g_watched_temp);
    test_remove_file(&f->check, g_watched);
    fixture_end(f);
}

// Saves as most editors do: a new file renamed over the old one, and later
// by the file system's clock than the one it replaces: a file of the same
// size and the same time is the same file to the editor.
static void save_by_rename(Fixture *f, const char *text) {
    Err err = {0};
    CHECK(test_write_file_after(&f->check, g_watched_temp, str_from_cstr(text), g_watched));
    CHECK(file_replace(&f->check, g_watched_temp, g_watched, &err) == CX_OK);
}

// The watch hears saves by rename, the second as well as the first; focus
// coming back looks at a watched file too, without waiting; a burst of
// writes is one reload.
static void test_watch_hears_changes(void) {
    static Fixture f;
    if (!start_watching(&f, "one\n")) return;

    save_by_rename(&f, "two\n");
    CHECK(run_until_wake(&f, WAKE_WAIT_MS) && message_text(&f, "Reloaded "));
    CHECK(text_is(&f, "two\n"));
    forget_message(&f);
    save_by_rename(&f, "three\n");
    editor_focus_gained(&f.ed);
    CHECK(text_is(&f, "three\n"));

    CHECK(test_write_file(&f.check, g_watched, S("four\n")));
    CHECK(test_write_file(&f.check, g_watched, S("four\nfive\n")));
    save_by_rename(&f, "four\nfive\nsix\n");
    CHECK(run_until_wake(&f, WAKE_WAIT_MS) && text_is(&f, "four\nfive\nsix\n"));
    CHECK(!run_until_wake(&f, QUIET_WAIT_MS));
    press(&f, "u");
    CHECK(text_is(&f, "three\n"));

    stop_watching(&f);
}

// A buffer closed with a change on its way: the watch goes with it, and
// nothing arrives for it.
static void test_closed_buffer_stops_watch(void) {
    static Fixture f;
    if (!start_watching(&f, "one\n")) return;
    save_by_rename(&f, "two\n");
    command(&f, "bc");
    CHECK(!run_until_wake(&f, QUIET_WAIT_MS) && file_watch_live_count(f.loop) == 0);
    stop_watching(&f);
}

// Overwrites `path` in place without waiting for the file system clock to tick.
static bool overwrite_in_place(Arena *a, Str path, Str content) {
    File file = {0};
    Status st = file_open(a, path, FILE_CREATE, &file, NULL);
    if (st == CX_OK) st = file_write(&file, content);
    file_close(&file);
    return st == CX_OK;
}

// A same-length in-place overwrite within the same file-system clock tick is
// caught by both document_save (CX_ERR_CHANGED) and disk_watch_check_buffer
// (auto-reload, deduplication on repeat poll, and re-detection on a second
// distinct same-length overwrite).
static void test_subtick_same_length_overwrite(void) {
    static Fixture f;
    FileStat now = {0};
    Err err = {0};
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("hello\n")));
    command(&f, "o " WATCHED);
    f.ed.disk_watch_on = true;
    CHECK(f.ed.doc->disk_hash_known && f.ed.doc->disk_id_known);
    forget_message(&f);

    CHECK(overwrite_in_place(&f.check, S(WATCHED), S("world\n")));
    CHECK(file_stat(&f.check, S(WATCHED), &now) == CX_OK);
    // Align mtime so the test always exercises the same-size same-mtime path.
    f.ed.doc->disk.mtime_ns = now.mtime_ns;
    CHECK(document_save(f.ed.doc, &f.check, f.ed.now_ms, false, &err) == CX_ERR_CHANGED);
    CHECK(disk_watch_check_buffer(&f.ed, f.ed.buffer));
    CHECK(text_is(&f, "world\n") && document_disk_state(f.ed.doc) == DOCUMENT_DISK_SAME);
    forget_message(&f);
    CHECK(!disk_watch_check_buffer(&f.ed, f.ed.buffer));

    // Modified buffer: alert once, deduplicate repeat poll, re-alert on a
    // second distinct same-length overwrite.
    press(&f, "i X esc");
    forget_message(&f);
    CHECK(overwrite_in_place(&f.check, S(WATCHED), S("third\n")));
    CHECK(file_stat(&f.check, S(WATCHED), &now) == CX_OK);
    f.ed.doc->disk.mtime_ns = now.mtime_ns;
    CHECK(disk_watch_check_buffer(&f.ed, f.ed.buffer) && asking(&f, "changed on disk"));
    press(&f, "esc");
    forget_message(&f);
    CHECK(!disk_watch_check_buffer(&f.ed, f.ed.buffer) && f.ed.message[0] == 0 &&
          !f.ed.dialog.box.shown);

    CHECK(overwrite_in_place(&f.check, S(WATCHED), S("forth\n")));
    CHECK(file_stat(&f.check, S(WATCHED), &now) == CX_OK);
    f.ed.doc->disk.mtime_ns = now.mtime_ns;
    f.ed.doc->disk_alert_seen.mtime_ns = now.mtime_ns;
    CHECK(disk_watch_check_buffer(&f.ed, f.ed.buffer) && asking(&f, "changed on disk"));
    press(&f, "esc");

    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

// An atomic replace (file_write_replacing) of the same length within the same
// clock tick is caught by both document_save and disk_watch_check_buffer, and
// deduplicated on repeat polls.
static void test_subtick_same_length_replace(void) {
    static Fixture f;
    FileStat now = {0};
    Err err = {0};
    if (!fixture_start(&f)) return;
    test_remove_file(&f.check, S(WATCHED));
    CHECK(test_write_file(&f.check, S(WATCHED), S("hello\n")));
    command(&f, "o " WATCHED);
    f.ed.disk_watch_on = true;
    forget_message(&f);

    CHECK(file_write_replacing(&f.check, S(WATCHED), S("world\n"), &err) == CX_OK);
    CHECK(file_stat(&f.check, S(WATCHED), &now) == CX_OK);
    f.ed.doc->disk.mtime_ns = now.mtime_ns;
    CHECK(document_save(f.ed.doc, &f.check, f.ed.now_ms, false, &err) == CX_ERR_CHANGED);
    CHECK(disk_watch_check_buffer(&f.ed, f.ed.buffer));
    CHECK(text_is(&f, "world\n") && document_disk_state(f.ed.doc) == DOCUMENT_DISK_SAME);
    forget_message(&f);
    CHECK(!disk_watch_check_buffer(&f.ed, f.ed.buffer));

    press(&f, "i X esc");
    forget_message(&f);
    CHECK(file_write_replacing(&f.check, S(WATCHED), S("again\n"), &err) == CX_OK);
    CHECK(file_stat(&f.check, S(WATCHED), &now) == CX_OK);
    f.ed.doc->disk.mtime_ns = now.mtime_ns;
    CHECK(disk_watch_check_buffer(&f.ed, f.ed.buffer) && asking(&f, "changed on disk"));
    press(&f, "esc");
    forget_message(&f);
    CHECK(!disk_watch_check_buffer(&f.ed, f.ed.buffer) && f.ed.message[0] == 0 &&
          !f.ed.dialog.box.shown);

    test_remove_file(&f.check, S(WATCHED));
    fixture_end(&f);
}

void test_disk_watch(void) {
    test_subtick_same_length_overwrite();
    test_subtick_same_length_replace();
    test_watch_hears_changes();
    test_closed_buffer_stops_watch();
    test_stat_failure_reported_once();
    test_unmodified_is_reloaded();
    test_modified_is_left_alone();
    test_auto_reload_off();
    test_deleted_file();
    test_own_save_and_first_frame();
    test_shown_and_poll();
}
