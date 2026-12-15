// POSIX, for the permission bits that celix has no call of its own to set:
// the tests compile as strict C11, which hides them.
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "editor/document.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "core/str.h"
#include "core/strbuf.h"
#include "platform/file.h"
#include "platform/job.h"
#include "platform/os.h"

#include "test.h"

#define DOC_FILE "celix_test_document.tmp"
#define DOC_LINK "celix_test_document_link.tmp"
// A directory of its own, so that a test can see everything saving leaves.
#define DOC_DIR "celix_test_document_dir"
#define DOC_NAME "x"

static bool text_is(Arena *scratch, const Document *d, Str want) {
    return test_rope_is(scratch, d->text, want);
}

// Replaces [from, to) with `text`, as one transaction with no selection of
// its own.
static Status edit(Document *d, Arena *scratch, isize from, isize to, Str text) {
    ArenaMark mark = arena_mark(scratch);
    Transaction t = {0};
    TextEdit e = {from, to, text};
    Status st = changeset_from_edits(scratch, d->text.len, &e, 1, &t.changes);
    if (st == CX_OK) st = document_apply(d, &t);
    arena_rewind(mark);
    return st;
}

static void test_document_editing(Arena *scratch, RopePool *pool) {
    Document d;
    bool moved = false;
    Selection sel;
    Range r;

    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(d.text.len == 0 && d.path.len == 0);
    CHECK(d.selection.len == 1 && range_eq(d.selection.items[0], range_point(0)));
    CHECK(!document_is_modified(&d));
    CHECK(document_history_move(&d, scratch, 1, HISTORY_UNDO, 1, &moved) == CX_OK && !moved);
    CHECK(document_history_move(&d, scratch, 1, HISTORY_REDO, 1, &moved) == CX_OK && !moved);

    // Typing: several edits, one undo step. The cursor follows the text.
    CHECK(edit(&d, scratch, 0, 0, S("h")) == CX_OK);
    CHECK(edit(&d, scratch, 1, 1, S("e")) == CX_OK);
    CHECK(edit(&d, scratch, 2, 2, S("y")) == CX_OK);
    CHECK(text_is(scratch, &d, S("hey")));
    CHECK(range_eq(d.selection.items[0], range_point(3)));
    CHECK(document_is_modified(&d)); // even before the step is recorded
    CHECK(d.history.len == 1);
    CHECK(document_commit(&d, 10) == CX_OK);
    CHECK(d.history.len == 2);
    CHECK(document_commit(&d, 11) == CX_OK); // nothing more to record
    CHECK(d.history.len == 2);

    // A second step.
    CHECK(edit(&d, scratch, 3, 3, S(" there")) == CX_OK);
    CHECK(document_commit(&d, 20) == CX_OK);
    CHECK(text_is(scratch, &d, S("hey there")));

    // Undo takes back a whole step and restores the cursor; redo replays it.
    CHECK(document_history_move(&d, scratch, 30, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("hey")));
    CHECK(range_eq(d.selection.items[0], range_point(3)));
    CHECK(document_history_move(&d, scratch, 30, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("")));
    CHECK(range_eq(d.selection.items[0], range_point(0)));
    CHECK(!document_is_modified(&d)); // back where it started
    CHECK(document_history_move(&d, scratch, 30, HISTORY_UNDO, 1, &moved) == CX_OK && !moved);
    CHECK(document_history_move(&d, scratch, 30, HISTORY_REDO, 1, &moved) == CX_OK && moved);
    CHECK(document_history_move(&d, scratch, 30, HISTORY_REDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("hey there")));
    CHECK(range_eq(d.selection.items[0], range_point(9)));
    CHECK(document_history_move(&d, scratch, 30, HISTORY_REDO, 1, &moved) == CX_OK && !moved);

    // Undo with edits not yet committed: they are recorded first, then
    // undone, so nothing typed is ever silently dropped from the history.
    CHECK(edit(&d, scratch, 0, 3, S("HEY")) == CX_OK);
    CHECK(document_history_move(&d, scratch, 40, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("hey there")));
    CHECK(document_history_move(&d, scratch, 40, HISTORY_REDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("HEY there")));

    // Moving the cursors without editing.
    r = range_new(4, 9);
    CHECK(selection_from_ranges(scratch, &r, 1, 0, &sel) == CX_OK);
    CHECK(document_set_selection(&d, &sel) == CX_OK);
    CHECK(range_eq(d.selection.items[0], range_new(4, 9)));
    CHECK(d.selection.items != sel.items); // the document keeps its own copy
    r = range_new(4, 10); // past the end
    CHECK(selection_from_ranges(scratch, &r, 1, 0, &sel) == CX_OK);
    CHECK(document_set_selection(&d, &sel) == CX_ERR_INVALID_ARG);
    CHECK(range_eq(d.selection.items[0], range_new(4, 9)));
    // A selection survives many replacements of itself.
    {
        int i, ok = 1;
        for (i = 0; i < 1000 && ok; i++) {
            if (document_set_selection(&d, &d.selection) != CX_OK) ok = 0;
        }
        CHECK(ok && range_eq(d.selection.items[0], range_new(4, 9)));
    }

    // A rejected edit changes nothing.
    {
        Transaction bad = {0};
        CHECK(changeset_from_edits(scratch, 3, NULL, 0, &bad.changes) == CX_OK); // wrong length
        CHECK(document_apply(&d, &bad) == CX_ERR_INVALID_ARG);
        CHECK(text_is(scratch, &d, S("HEY there")));
        CHECK(range_eq(d.selection.items[0], range_new(4, 9)));
    }

    // How much of the text is as it was: up to the earliest change since,
    // undo included; nothing, once more changes than are kept have passed.
    {
        u64 since = d.changes;
        int i;
        CHECK(document_unchanged_before(&d, since) == 9);
        CHECK(edit(&d, scratch, 6, 6, S("!")) == CX_OK && edit(&d, scratch, 9, 9, S("?")) == CX_OK);
        CHECK(document_unchanged_before(&d, since) == 6);
        CHECK(document_history_move(&d, scratch, 50, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
        CHECK(document_unchanged_before(&d, since + 2) == 6);
        since = d.changes;
        for (i = 0; i < DOCUMENT_CHANGES_KEPT; i++) CHECK(edit(&d, scratch, 9, 9, S("x")) == CX_OK);
        CHECK(document_unchanged_before(&d, since) == 9);
        CHECK(edit(&d, scratch, 9, 9, S("x")) == CX_OK);
        CHECK(document_unchanged_before(&d, since) == 0);
    }

    document_destroy(&d);
    CHECK(d.text.root == NULL && d.history.items == NULL);
    document_destroy(&d); // twice is harmless
}

static void test_document_files(Arena *scratch, RopePool *pool) {
    Document d;
    Err err = {0};
    bool moved;
    test_remove_file(scratch, S(DOC_FILE));

    // Saving with no file name is refused.
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(d.line_ending == TEXT_LINE_ENDING_NATIVE);
    CHECK(document_save(&d, scratch, 1, false, &err) == CX_ERR_INVALID_ARG);

    // Opening a file that does not exist yet: an empty document that knows
    // its name, and saving creates the file.
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_ERR_NOT_FOUND);
    CHECK(str_eq(d.path, S(DOC_FILE)) && d.text.len == 0);
    CHECK(edit(&d, scratch, 0, 0, S("line one\nline two\n")) == CX_OK);
    CHECK(document_is_modified(&d));
    CHECK(document_save(&d, scratch, 5, false, &err) == CX_OK);
    CHECK(!document_is_modified(&d));
    CHECK(test_file_is(scratch, S(DOC_FILE), S("line one\nline two\n")));
    document_destroy(&d);

    // Loading it back.
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
    CHECK(text_is(scratch, &d, S("line one\nline two\n")));
    CHECK(!document_is_modified(&d));
    CHECK(d.text.newlines == 2 && d.line_ending == TEXT_LINE_ENDING_LF);
    // Loading is not undoable.
    CHECK(document_history_move(&d, scratch, 1, HISTORY_UNDO, 1, &moved) == CX_OK && !moved);

    // "Modified" tracks the saved state through undo and redo.
    CHECK(edit(&d, scratch, 0, 4, S("LINE")) == CX_OK);
    CHECK(document_commit(&d, 10) == CX_OK);
    CHECK(document_is_modified(&d));
    CHECK(document_history_move(&d, scratch, 11, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(!document_is_modified(&d));
    CHECK(document_history_move(&d, scratch, 12, HISTORY_REDO, 1, &moved) == CX_OK && moved);
    CHECK(document_is_modified(&d));
    CHECK(document_save(&d, scratch, 13, false, &err) == CX_OK);
    CHECK(!document_is_modified(&d));
    CHECK(test_file_is(scratch, S(DOC_FILE), S("LINE one\nline two\n")));
    CHECK(document_history_move(&d, scratch, 14, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(document_is_modified(&d)); // now it is the undone state that differs from the file
    document_destroy(&d);

    // A larger file, read in several pieces, round-trips exactly.
    {
        ArenaMark mark = arena_mark(scratch);
        enum { BIG = 300000 };
        u8 *big = arena_push(scratch, BIG, 1);
        u64 seed = 7;
        isize i;
        Transaction t = {0};
        TextEdit e;
        CHECK(big != NULL);
        for (i = 0; big && i < BIG; i++) big[i] = (u8)(test_rand(&seed) % 13 == 0 ? '\n' : 'a' + i % 26);
        CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
        CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
        e = (TextEdit){0, d.text.len, (Str){big, BIG}};
        CHECK(changeset_from_edits(scratch, d.text.len, &e, 1, &t.changes) == CX_OK);
        CHECK(document_apply(&d, &t) == CX_OK);
        CHECK(document_save(&d, scratch, 1, false, &err) == CX_OK);
        document_destroy(&d);
        CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
        CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
        CHECK(d.text.len == BIG && rope_validate(d.text));
        CHECK(big && text_is(scratch, &d, (Str){big, BIG}));
        document_destroy(&d);
        arena_rewind(mark);
    }

    // The first line break gives the document its line ending.
    CHECK(test_write_file(scratch, S(DOC_FILE), S("a\r\nb\n")));
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
    CHECK(d.line_ending == TEXT_LINE_ENDING_CRLF);
    document_destroy(&d);

    CHECK(file_remove(scratch, S(DOC_FILE)) == CX_OK);
}

// Reading the file again: the text is replaced as one undo step, the cursor
// stays put where it can, and the file is the document's own again.
static void test_document_reload(Arena *scratch, RopePool *pool) {
    ArenaMark mark = arena_mark(scratch);
    Document d;
    Err err = {0};
    FileStat disk;
    Selection at;
    Rope replayed;
    bool moved = false;

    CHECK(test_write_file(scratch, S(DOC_FILE), S("one\ntwo\nthree\n")));
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_reload(&d, scratch, 1, &err) == CX_ERR_INVALID_ARG);
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
    CHECK(document_track_changes(&d) == CX_OK);
    CHECK(selection_point(scratch, 6, &at) == CX_OK && document_set_selection(&d, &at) == CX_OK);

    // Unsaved edits and a file changed elsewhere: the file wins, and undo
    // brings the edits back.
    CHECK(edit(&d, scratch, 0, 0, S("X")) == CX_OK);
    CHECK(test_write_file(scratch, S(DOC_FILE), S("uno\ndos\ntres\ncuatro\n")));
    CHECK(document_reload(&d, scratch, 2, &err) == CX_OK);
    CHECK(text_is(scratch, &d, S("uno\ndos\ntres\ncuatro\n")));
    CHECK(!document_is_modified(&d) && d.selection.len == 1);
    CHECK(range_eq(d.selection.items[0], range_point(6))); // line 1, column 2
    CHECK(file_stat(scratch, S(DOC_FILE), &disk) == CX_OK && d.disk_known && d.disk_exists);
    CHECK(d.disk.size == disk.size && d.disk.mtime_ns == disk.mtime_ns);
    CHECK(d.has_untold && !d.untold_lost);
    CHECK(changeset_apply(&d.untold, d.untold_base, &replayed) == CX_OK);
    CHECK(test_rope_is(scratch, replayed, S("uno\ndos\ntres\ncuatro\n")));
    rope_release(&replayed);
    CHECK(document_history_move(&d, scratch, 3, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("Xone\ntwo\nthree\n")) && document_is_modified(&d));
    CHECK(document_history_move(&d, scratch, 4, HISTORY_REDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("uno\ndos\ntres\ncuatro\n")) && !document_is_modified(&d));

    // The file is the document's own again: saving is not refused.
    CHECK(edit(&d, scratch, 0, 0, S("!")) == CX_OK);
    CHECK(document_save(&d, scratch, 5, false, &err) == CX_OK);

    // Reading what is already there is not a step of its own.
    {
        isize steps = d.history.len;
        CHECK(document_reload(&d, scratch, 6, &err) == CX_OK && d.history.len == steps);
        CHECK(!document_is_modified(&d));
    }

    // A shorter file: the nearest line and column that exist. Emptied: the
    // start. Not a character's middle: the column is a byte count.
    CHECK(selection_point(scratch, 14, &at) == CX_OK && document_set_selection(&d, &at) == CX_OK);
    CHECK(test_write_file(scratch, S(DOC_FILE), S("\xC3\xA9\xC3\xA9\nx\n")));
    CHECK(document_reload(&d, scratch, 7, &err) == CX_OK);
    CHECK(range_eq(d.selection.items[0], range_point(7))); // the empty last line
    CHECK(selection_point(scratch, 3, &at) == CX_OK && document_set_selection(&d, &at) == CX_OK);
    CHECK(test_write_file(scratch, S(DOC_FILE), S("\xC3\xA9\xC3\xA9\xC3\xA9\n")));
    CHECK(document_reload(&d, scratch, 8, &err) == CX_OK);
    CHECK(range_eq(d.selection.items[0], range_point(2))); // not into the middle of a letter
    CHECK(test_write_file(scratch, S(DOC_FILE), S("")));
    CHECK(document_reload(&d, scratch, 9, &err) == CX_OK);
    CHECK(d.text.len == 0 && range_eq(d.selection.items[0], range_point(0)));

    // A file that has gone: an error that names it, and nothing changed.
    CHECK(edit(&d, scratch, 0, 0, S("kept")) == CX_OK);
    CHECK(file_remove(scratch, S(DOC_FILE)) == CX_OK);
    CHECK(document_reload(&d, scratch, 10, &err) == CX_ERR_NOT_FOUND);
    CHECK(strstr(err.msg, DOC_FILE) != NULL && text_is(scratch, &d, S("kept")));
    CHECK(document_is_modified(&d));

    document_destroy(&d);
    arena_rewind(mark);
}

typedef struct Rewriter {
    Arena arena; // the worker's own
    u8 *text;    // read by the worker only
    isize capacity;
} Rewriter;

// Writes the file again and again, each time at another length, until told
// to stop.
static void rewrite_work(Job *job, void *user) {
    Rewriter *w = user;
    isize n = 0;
    while (!job_is_cancelled(job)) {
        ArenaMark mark = arena_mark(&w->arena);
        n = (n + 1) % 64;
        if (!test_write_file(&w->arena, S(DOC_FILE), (Str){w->text, w->capacity / 64 * (n + 1)})) {
            n = 0;
        }
        arena_rewind(mark);
    }
}

// A file that changes while it is read is not taken: CX_ERR_BUSY.
static void test_document_reload_busy(Arena *scratch, RopePool *pool) {
    static u8 block[MB(1)];
    Rewriter w = {.text = block, .capacity = sizeof block};
    Arena loop_arena;
    Loop *loop = NULL;
    Job *job = NULL;
    Document d;
    Err err = {0};
    Status st = CX_OK;
    int attempt;

    memset(block, 'x', sizeof block);
    CHECK(test_write_file(scratch, S(DOC_FILE), S("one\n")));
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
    CHECK(arena_init(&w.arena, MB(1)) == CX_OK);
    CHECK(arena_init(&loop_arena, MB(4)) == CX_OK);
    CHECK(loop_create(&loop_arena, &loop, &err) == CX_OK);
    if (loop && job_start(loop, rewrite_work, NULL, &w, &job, &err) == CX_OK) {
        for (attempt = 0; attempt < 5000 && st != CX_ERR_BUSY; attempt++) {
            st = document_reload(&d, scratch, attempt, &err);
        }
        job_cancel(job);
        CHECK(loop_run(loop) == CX_OK);
        CHECK(st == CX_ERR_BUSY && strstr(err.msg, "being written") != NULL);
    } else {
        CHECK(false);
    }
    if (loop) loop_destroy(loop);
    arena_destroy(&loop_arena);
    arena_destroy(&w.arena);
    document_destroy(&d);
    test_remove_file(scratch, S(DOC_FILE));
}

// Saving leaves alone what is not the document's: other files beside it,
// the file's permissions, and a file someone else has changed since.
static void test_document_safe_save(Arena *scratch, RopePool *pool) {
    ArenaMark mark = arena_mark(scratch);
    Document d;
    Err err = {0};
    DirList list;
    StrBuf taken;
    Str content;

    // The name this process tries first for its temporary file.
    strbuf_init(&taken, scratch);
    CHECK(strbuf_appendf(&taken, DOC_DIR "/" DOC_NAME ".celix-%u-0.tmp",
                         (u32)os_process_id()) == CX_OK);

    test_remove_file(scratch, S(DOC_DIR "/" DOC_NAME));
    test_remove_file(scratch, S(DOC_DIR "/" DOC_NAME ".celix-tmp"));
    test_remove_file(scratch, strbuf_str(&taken));
    if (dir_exists(scratch, S(DOC_DIR))) CHECK(dir_remove(scratch, S(DOC_DIR)) == CX_OK);
    CHECK(dir_create(scratch, S(DOC_DIR)) == CX_OK);

    // Files with the names of temporary files, the one an older celix used
    // and the one this save tries first, are someone's files: they survive,
    // and nothing else is left beside them.
    CHECK(test_write_file(scratch, S(DOC_DIR "/" DOC_NAME ".celix-tmp"), S("precious")));
    CHECK(test_write_file(scratch, strbuf_str(&taken), S("taken")));
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_DIR "/" DOC_NAME), 0, &err) == CX_ERR_NOT_FOUND);
    CHECK(edit(&d, scratch, 0, 0, S("saved")) == CX_OK);
    CHECK(document_save(&d, scratch, 1, false, &err) == CX_OK);
    CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME), S("saved")));
    CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME ".celix-tmp"), S("precious")));
    CHECK(test_file_is(scratch, strbuf_str(&taken), S("taken")));
    CHECK(dir_read(scratch, S(DOC_DIR), &list, &err) == CX_OK && list.len == 3);
    CHECK(file_remove(scratch, S(DOC_DIR "/" DOC_NAME ".celix-tmp")) == CX_OK);
    CHECK(file_remove(scratch, strbuf_str(&taken)) == CX_OK);
    document_destroy(&d);

#ifndef _WIN32
    // The file keeps its permissions: an executable stays executable, a
    // private file stays private. Some file systems (a Windows drive seen
    // from WSL, say) keep no permission bits, and there it cannot be seen.
    {
        static const mode_t MODES[] = {0755, 0600};
        usize i;
        for (i = 0; i < sizeof MODES / sizeof MODES[0]; i++) {
            struct stat sb;
            CHECK(chmod(DOC_DIR "/" DOC_NAME, MODES[i]) == 0);
            if (stat(DOC_DIR "/" DOC_NAME, &sb) != 0 || (sb.st_mode & 07777) != MODES[i]) {
                fprintf(stderr, "  (this file system keeps no permission bits: keeping them "
                                "on save not tested)\n");
                break;
            }
            CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
            CHECK(document_load(&d, scratch, S(DOC_DIR "/" DOC_NAME), 0, &err) == CX_OK);
            CHECK(edit(&d, scratch, 0, 0, S("x")) == CX_OK);
            CHECK(document_save(&d, scratch, 1, false, &err) == CX_OK);
            CHECK(stat(DOC_DIR "/" DOC_NAME, &sb) == 0 && (sb.st_mode & 07777) == MODES[i]);
            document_destroy(&d);
        }
    }
#endif

    // Another program rewrites the file after it was read: saving would
    // destroy that, so it is refused, and the file is left as it is, until
    // the save is forced. After that the file is the document's again.
    CHECK(test_write_file(scratch, S(DOC_DIR "/" DOC_NAME), S("one")));
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_DIR "/" DOC_NAME), 0, &err) == CX_OK);
    CHECK(edit(&d, scratch, 3, 3, S(" two")) == CX_OK);
    CHECK(test_write_file(scratch, S(DOC_DIR "/" DOC_NAME), S("changed elsewhere")));
    CHECK(document_save(&d, scratch, 1, false, &err) == CX_ERR_CHANGED);
    CHECK(strstr(err.msg, DOC_DIR "/" DOC_NAME) != NULL);
    CHECK(test_read_file(scratch, S(DOC_DIR "/" DOC_NAME), &content) &&
          str_eq(content, S("changed elsewhere")));
    CHECK(document_is_modified(&d));
    CHECK(document_save(&d, scratch, 2, true, &err) == CX_OK);
    CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME), S("one two")));
    CHECK(edit(&d, scratch, 7, 7, S(" three")) == CX_OK);
    CHECK(document_save(&d, scratch, 3, false, &err) == CX_OK);
    CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME), S("one two three")));
    document_destroy(&d);

    // A file that was not there when the document was opened, and has been
    // made since, is someone else's too.
    CHECK(file_remove(scratch, S(DOC_DIR "/" DOC_NAME)) == CX_OK);
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_DIR "/" DOC_NAME), 0, &err) == CX_ERR_NOT_FOUND);
    CHECK(edit(&d, scratch, 0, 0, S("mine")) == CX_OK);
    CHECK(test_write_file(scratch, S(DOC_DIR "/" DOC_NAME), S("theirs")));
    CHECK(document_save(&d, scratch, 1, false, &err) == CX_ERR_CHANGED);
    CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME), S("theirs")));
    document_destroy(&d);

    // A file that may not be written is not, until the save is forced; it
    // is still read-only afterwards. Where the user or the file system
    // cannot refuse, this cannot be seen.
    {
        FileStat stat;
        CHECK(test_write_file(scratch, S(DOC_DIR "/" DOC_NAME), S("locked")));
        CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
        CHECK(document_load(&d, scratch, S(DOC_DIR "/" DOC_NAME), 0, &err) == CX_OK);
        CHECK(edit(&d, scratch, 0, 0, S("un")) == CX_OK);
        if (test_set_writable(scratch, S(DOC_DIR "/" DOC_NAME), false) &&
            file_stat(scratch, S(DOC_DIR "/" DOC_NAME), &stat) == CX_OK && !stat.writable) {
            CHECK(document_save(&d, scratch, 1, false, &err) == CX_ERR_READ_ONLY);
            CHECK(strstr(err.msg, DOC_DIR "/" DOC_NAME) != NULL);
            CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME), S("locked")));
            CHECK(document_is_modified(&d));
            CHECK(document_save(&d, scratch, 2, true, &err) == CX_OK && !d.saved_in_place);
            CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME), S("unlocked")));
            CHECK(file_stat(scratch, S(DOC_DIR "/" DOC_NAME), &stat) == CX_OK && !stat.writable);
        } else {
            fprintf(stderr, "  (cannot make a file read-only here: refusing to write one "
                            "not tested)\n");
        }
        CHECK(test_set_writable(scratch, S(DOC_DIR "/" DOC_NAME), true));
        document_destroy(&d);
    }

    // Where a new file cannot be put in the old one's place, the old one is
    // written in place when it may be: a directory that takes no new files
    // (POSIX), a file another program holds open in a way that stops it
    // being replaced (Windows). Nothing else is left in the directory.
    {
        FileStat stat;
        Status st;
        bool blocked;
        void *held = NULL;
        CHECK(test_write_file(scratch, S(DOC_DIR "/" DOC_NAME), S("old")));
        CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
        CHECK(document_load(&d, scratch, S(DOC_DIR "/" DOC_NAME), 0, &err) == CX_OK);
        CHECK(edit(&d, scratch, 3, 3, S(" new")) == CX_OK);
#ifdef _WIN32
        held = test_hold_file(scratch, S(DOC_DIR "/" DOC_NAME));
        blocked = held != NULL;
#else
        blocked = test_set_writable(scratch, S(DOC_DIR), false);
#endif
        st = document_save(&d, scratch, 1, false, &err);
        test_release_file(held);
#ifndef _WIN32
        CHECK(test_set_writable(scratch, S(DOC_DIR), true));
#endif
        CHECK(st == CX_OK);
        if (blocked && d.saved_in_place) {
            CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME), S("old new")));
            CHECK(!document_is_modified(&d));
            CHECK(file_stat(scratch, S(DOC_DIR "/" DOC_NAME), &stat) == CX_OK);
            CHECK(d.disk.size == stat.size && d.disk.mtime_ns == stat.mtime_ns);
            CHECK(dir_read(scratch, S(DOC_DIR), &list, &err) == CX_OK && list.len == 1);
        } else {
            fprintf(stderr, "  (this user or file system lets a new file in, or the "
                            "file cannot be held: writing in place not tested)\n");
        }
        document_destroy(&d);
    }

#ifndef _WIN32
    // Not when writing in place would fail too: a file and a directory that
    // both refuse. The message names the file, not a temporary one.
    {
        FileStat stat;
        CHECK(test_write_file(scratch, S(DOC_DIR "/" DOC_NAME), S("old")));
        CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
        CHECK(document_load(&d, scratch, S(DOC_DIR "/" DOC_NAME), 0, &err) == CX_OK);
        CHECK(edit(&d, scratch, 3, 3, S(" new")) == CX_OK);
        bool refused = test_set_writable(scratch, S(DOC_DIR "/" DOC_NAME), false) &&
                       test_set_writable(scratch, S(DOC_DIR), false) &&
                       file_stat(scratch, S(DOC_DIR "/" DOC_NAME), &stat) == CX_OK &&
                       !stat.writable && !test_write_file(scratch, S(DOC_DIR "/probe"), S("x"));
        test_remove_file(scratch, S(DOC_DIR "/probe"));
        if (refused) {
            CHECK(document_save(&d, scratch, 1, true, &err) != CX_OK);
            CHECK(strstr(err.msg, DOC_DIR "/" DOC_NAME) != NULL && strstr(err.msg, "celix-") == NULL);
            CHECK(!d.saved_in_place && document_is_modified(&d));
            CHECK(test_file_is(scratch, S(DOC_DIR "/" DOC_NAME), S("old")));
            CHECK(dir_read(scratch, S(DOC_DIR), &list, &err) == CX_OK && list.len == 1);
        }
        CHECK(test_set_writable(scratch, S(DOC_DIR), true));
        CHECK(test_set_writable(scratch, S(DOC_DIR "/" DOC_NAME), true));
        document_destroy(&d);
    }
#endif

    CHECK(file_remove(scratch, S(DOC_DIR "/" DOC_NAME)) == CX_OK);
    CHECK(dir_remove(scratch, S(DOC_DIR)) == CX_OK);
    arena_rewind(mark);
}

// The history has a fixed size. Once it is full the older steps go, and
// editing, undo and saving carry on. A small history stands in for a full
// gigabyte.
static void test_document_full_history(Arena *scratch, RopePool *pool) {
    enum { BIG = 100 * 1024 };
    ArenaMark mark = arena_mark(scratch);
    Document d;
    Err err = {0};
    bool moved = false, ok = true;
    isize i, steps;
    i64 now = 1;
    Str content;
    u8 *big;

    test_remove_file(scratch, S(DOC_FILE));
    CHECK(document_init(&d, pool, KB(64), 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_ERR_NOT_FOUND);
    CHECK(edit(&d, scratch, 0, 0, S("x")) == CX_OK);
    CHECK(document_save(&d, scratch, now, false, &err) == CX_OK);

    // One character a step, until the history has had to make room.
    for (steps = 0; ok && steps < 100000 && d.history_drops == 0; steps++) {
        ok = edit(&d, scratch, d.text.len, d.text.len, S("a")) == CX_OK &&
             document_commit(&d, ++now) == CX_OK;
    }
    CHECK(ok && d.history_drops == 1);
    for (i = 0; ok && i < 3; i++) {
        ok = edit(&d, scratch, d.text.len, d.text.len, S("b")) == CX_OK &&
             document_commit(&d, ++now) == CX_OK;
    }
    CHECK(ok && d.text.len == 1 + steps + 3);

    // Undo reaches back to the text before the step that made room, and no
    // further. That text was never saved, though the first revision now
    // holds it: the document is still modified there.
    for (i = 0; ok && i < 4; i++) {
        ok = document_history_move(&d, scratch, ++now, HISTORY_UNDO, 1, &moved) == CX_OK && moved;
    }
    CHECK(ok && d.text.len == steps);
    CHECK(document_history_move(&d, scratch, ++now, HISTORY_UNDO, 1, &moved) == CX_OK && !moved);
    CHECK(document_is_modified(&d));
    CHECK(document_history_move(&d, scratch, ++now, HISTORY_LATER, 4, &moved) == CX_OK && moved);
    CHECK(d.text.len == 1 + steps + 3);
    CHECK(document_save(&d, scratch, ++now, false, &err) == CX_OK && !document_is_modified(&d));
    CHECK(test_read_file(scratch, S(DOC_FILE), &content) && content.len == 1 + steps + 3);

    // One step too big for the whole history: it is made, and nothing
    // before it can be undone.
    big = arena_push(scratch, BIG, 1);
    CHECK(big != NULL);
    if (big) memset(big, 'z', BIG);
    CHECK(big && edit(&d, scratch, 0, 0, (Str){big, BIG}) == CX_OK);
    CHECK(document_commit(&d, ++now) == CX_OK && d.history_drops == 2);
    CHECK(d.text.len == BIG + 1 + steps + 3 && document_is_modified(&d));
    CHECK(document_history_move(&d, scratch, ++now, HISTORY_UNDO, 1, &moved) == CX_OK && !moved);
    CHECK(document_save(&d, scratch, ++now, false, &err) == CX_OK && !document_is_modified(&d));

    document_destroy(&d);
    CHECK(file_remove(scratch, S(DOC_FILE)) == CX_OK);
    arena_rewind(mark);
}

// Selections parked in the document, as windows not being edited keep
// theirs, follow every change to the text, undo and redo included, while
// the document's own selection is the one undo puts back.
static void test_document_parked_selections(Arena *scratch, RopePool *pool) {
    ArenaMark mark = arena_mark(scratch);
    Document d;
    DocumentSelection first = {0}, second = {0};
    Selection sel;
    Range r = range_new(6, 11);
    bool moved = false;

    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(edit(&d, scratch, 0, 0, S("hello world")) == CX_OK && document_commit(&d, 1) == CX_OK);
    CHECK(selection_from_ranges(scratch, &r, 1, 0, &sel) == CX_OK);
    CHECK(document_set_selection(&d, &sel) == CX_OK);
    CHECK(document_park_selection(&d, &first) == CX_OK);
    CHECK(selection_point(scratch, 11, &sel) == CX_OK && document_set_selection(&d, &sel) == CX_OK);
    CHECK(document_park_selection(&d, &second) == CX_OK);
    if (!first.selection.items || !second.selection.items) goto done;

    CHECK(selection_point(scratch, 0, &sel) == CX_OK && document_set_selection(&d, &sel) == CX_OK);
    CHECK(edit(&d, scratch, 0, 0, S("XX")) == CX_OK && document_commit(&d, 2) == CX_OK);
    CHECK(range_eq(first.selection.items[0], range_new(8, 13)));
    CHECK(range_eq(second.selection.items[0], range_point(13)));
    CHECK(document_history_move(&d, scratch, 3, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(range_eq(d.selection.items[0], range_point(0)));
    CHECK(range_eq(first.selection.items[0], range_new(6, 11)));
    CHECK(document_history_move(&d, scratch, 4, HISTORY_REDO, 1, &moved) == CX_OK && moved);
    CHECK(range_eq(first.selection.items[0], range_new(8, 13)));

    // Taken back, a parked selection is the document's own, and no longer
    // carried; the others still are.
    CHECK(document_unpark_selection(&d, &first) == CX_OK);
    CHECK(range_eq(d.selection.items[0], range_new(8, 13)) && d.parked == &second);
    CHECK(edit(&d, scratch, 0, 2, S("")) == CX_OK);
    CHECK(range_eq(first.selection.items[0], range_new(8, 13)));
    CHECK(range_eq(second.selection.items[0], range_point(11)));
    CHECK(document_unpark_selection(&d, &second) == CX_OK && d.parked == NULL);

done:
    document_selection_destroy(&first);
    document_selection_destroy(&second);
    document_destroy(&d);
    arena_rewind(mark);
}

static void test_document_uri(Arena *scratch, RopePool *pool) {
    Document d;
    Str first, again, other;
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_set_path(&d, S("a b.c")) == CX_OK);
    CHECK(document_uri(&d, scratch, &first) == CX_OK);
    CHECK(str_starts_with(first, S("file://")));
    CHECK(str_eq((Str){first.ptr + first.len - 7, 7}, S("a%20b.c")));
    CHECK(document_uri(&d, scratch, &again) == CX_OK && again.ptr == first.ptr);
    CHECK(document_set_path(&d, S("other.c")) == CX_OK);
    CHECK(document_uri(&d, scratch, &other) == CX_OK);
    CHECK(str_eq((Str){other.ptr + other.len - 7, 7}, S("other.c")));
    document_destroy(&d);
}

// Saving a file reached through a symbolic link writes the file it leads
// to, and the link stays a link; a second save does not take the first for
// another program's. Not tested where this user may not make links.
static void test_document_save_through_link(Arena *scratch, RopePool *pool) {
    ArenaMark mark = arena_mark(scratch);
    Document d;
    Err err = {0};
    Str to;
    Status made;
    test_remove_file(scratch, S(DOC_LINK));
    CHECK(test_write_file(scratch, S(DOC_FILE), S("old\n")));
    made = file_symlink(scratch, S(DOC_FILE), S(DOC_LINK));
    if (made == CX_ERR_ACCESS) {
        fprintf(stderr, "  (this user may not make symbolic links: saving through one is not "
                        "tested)\n");
    } else {
        CHECK(made == CX_OK);
        CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
        CHECK(document_load(&d, scratch, S(DOC_LINK), 0, &err) == CX_OK);
        CHECK(edit(&d, scratch, 0, 3, S("new")) == CX_OK);
        CHECK(document_save(&d, scratch, 1, false, &err) == CX_OK);
        CHECK(test_file_is(scratch, S(DOC_FILE), S("new\n")));
        CHECK(file_follow_links(scratch, S(DOC_LINK), &to) == CX_OK && !str_eq(to, S(DOC_LINK)));
        CHECK(edit(&d, scratch, 0, 0, S("x")) == CX_OK);
        CHECK(document_save(&d, scratch, 2, false, &err) == CX_OK);
        CHECK(test_file_is(scratch, S(DOC_FILE), S("xnew\n")));
        document_destroy(&d);
        CHECK(file_remove(scratch, S(DOC_LINK)) == CX_OK);
    }
    CHECK(file_remove(scratch, S(DOC_FILE)) == CX_OK);
    arena_rewind(mark);
}

// Typing within an undo step changes the text's own leaf and allocates
// nothing, but never a version someone else holds: neither a snapshot taken
// between keys nor the text the step started from, which undo goes back to.
static void test_document_typing_in_place(Arena *scratch, RopePool *pool) {
    Document d;
    Rope snapshot;
    const RopeNode *root;
    Str start, typed;
    isize live;
    bool moved = false;
    u8 *buf = arena_push(scratch, 5000, 1);
    isize i;

    CHECK(buf != NULL);
    if (!buf) return;
    for (i = 0; i < 5000; i++) buf[i] = (u8)(i % 50 == 49 ? '\n' : 'a' + i % 26);
    start = (Str){buf, 5000};
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(edit(&d, scratch, 0, 0, start) == CX_OK);
    CHECK(document_commit(&d, 1) == CX_OK);

    CHECK(edit(&d, scratch, 100, 100, S("x")) == CX_OK);
    root = d.text.root;
    live = rope_pool_live_nodes(pool);
    CHECK(edit(&d, scratch, 101, 101, S("yz")) == CX_OK);
    CHECK(edit(&d, scratch, 102, 103, S("")) == CX_OK);
    CHECK(d.text.root == root && rope_pool_live_nodes(pool) == live);

    snapshot = rope_retain(d.text);
    CHECK(rope_to_str(scratch, snapshot, &typed) == CX_OK);
    CHECK(edit(&d, scratch, 102, 102, S("!")) == CX_OK && d.text.root != snapshot.root);
    CHECK(edit(&d, scratch, 4000, 4000, S("?")) == CX_OK); // a leaf the step's start holds
    CHECK(test_rope_is(scratch, snapshot, typed));
    CHECK(typed.len == 5002 && d.text.len == 5004 && rope_validate(d.text));
    rope_release(&snapshot);

    CHECK(document_history_move(&d, scratch, 2, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, start));
    document_destroy(&d);
}

// Keys typed in the undo step a large paste began, at its end and in its
// middle, copy nothing of the paste, neither into what the step keeps nor
// into what a language server is still to be told; undo and redo, and the
// changes kept for the server, come out right.
static void test_document_typing_after_paste(Arena *scratch, RopePool *pool) {
    enum { BIG = MB(1) };
    Document d;
    Rope told = rope_empty(pool);
    Str typed;
    bool moved = false;
    usize step_used, untold_used;
    u8 *buf = arena_push(scratch, BIG, 1);

    CHECK(buf != NULL);
    if (!buf) return;
    memset(buf, 'p', BIG);
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_track_changes(&d) == CX_OK);
    CHECK(edit(&d, scratch, 0, 0, (Str){buf, BIG}) == CX_OK);
    step_used = d.pending_step_arena.used;
    untold_used = d.untold_text_arena.used;
    CHECK(edit(&d, scratch, BIG, BIG, S("e")) == CX_OK);
    CHECK(edit(&d, scratch, BIG / 2, BIG / 2, S("m")) == CX_OK);
    CHECK(edit(&d, scratch, BIG / 2 + 1, BIG / 2 + 1, S("n")) == CX_OK);
    CHECK(step_used >= BIG && d.pending_step_arena.used == step_used);
    CHECK(untold_used >= BIG && d.untold_text_arena.used == untold_used);
    CHECK(d.pending_arena[d.pending_slot].used < KB(4));
    CHECK(d.untold_arena[d.untold_slot].used < KB(4));
    CHECK(rope_to_str(scratch, d.text, &typed) == CX_OK);
    CHECK(typed.len == BIG + 3 && typed.ptr[BIG / 2] == 'm' && typed.ptr[BIG / 2 + 1] == 'n' &&
          typed.ptr[BIG + 2] == 'e');
    CHECK(changeset_apply(&d.untold, d.untold_base, &told) == CX_OK);
    CHECK(test_rope_is(scratch, told, typed));
    rope_release(&told);

    CHECK(document_history_move(&d, scratch, 1, HISTORY_UNDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("")));
    CHECK(document_history_move(&d, scratch, 2, HISTORY_REDO, 1, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, typed));
    document_destroy(&d);
}

// Decorations go where a change puts them, stay in the text through a
// reload, and are gone when another text is loaded.
static void test_document_decorations(Arena *scratch, RopePool *pool) {
    ArenaMark mark = arena_mark(scratch);
    Document d;
    Err err = {0};
    Decoration sign = {.from = 4, .to = 7, .kind = DECORATION_SIGN, .text = S("s")};
    DecorationList found;

    CHECK(test_write_file(scratch, S(DOC_FILE), S("one\ntwo\n")));
    CHECK(document_init(&d, pool, DOCUMENT_HISTORY_SIZE, 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
    CHECK(decoration_add(&d.decorations, &sign, d.text.len) == CX_OK);
    CHECK(edit(&d, scratch, 0, 0, S("X")) == CX_OK);
    CHECK(decoration_collect(&d.decorations, scratch, DECORATION_SIGN, 0, d.text.len, &found) ==
          CX_OK);
    CHECK(found.count == 1 && found.items[0].from == 5 && found.items[0].to == 8);

    CHECK(test_write_file(scratch, S(DOC_FILE), S("uno\n")));
    CHECK(document_reload(&d, scratch, 1, &err) == CX_OK);
    CHECK(decoration_collect(&d.decorations, scratch, DECORATION_SIGN, 0, d.text.len, &found) ==
          CX_OK);
    CHECK(found.count == 1 && found.items[0].to <= d.text.len);

    CHECK(document_load(&d, scratch, S(DOC_FILE), 2, &err) == CX_OK);
    CHECK(decoration_collect(&d.decorations, scratch, DECORATION_SIGN, 0, d.text.len, &found) ==
          CX_OK);
    CHECK(found.count == 0 && d.decorations.signs == 0);
    document_destroy(&d);
    test_remove_file(scratch, S(DOC_FILE));
    arena_rewind(mark);
}

void test_document(void) {
    Arena scratch, nodes;
    RopePool pool;

    CHECK(arena_init(&scratch, MB(64)) == CX_OK);
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    test_document_editing(&scratch, &pool);
    test_document_typing_in_place(&scratch, &pool);
    test_document_typing_after_paste(&scratch, &pool);
    test_document_parked_selections(&scratch, &pool);
    test_document_files(&scratch, &pool);
    test_document_reload(&scratch, &pool);
    test_document_reload_busy(&scratch, &pool);
    test_document_safe_save(&scratch, &pool);
    test_document_save_through_link(&scratch, &pool);
    test_document_full_history(&scratch, &pool);
    test_document_uri(&scratch, &pool);
    test_document_decorations(&scratch, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&scratch);
}
