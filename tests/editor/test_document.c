#include "editor/document.h"

#include "platform/file.h"

#include "test.h"

#define DOC_FILE "celix_test_document.tmp"

static bool text_is(Arena *scratch, const Document *d, Str want) {
    ArenaMark mark = arena_mark(scratch);
    Str flat;
    bool ok = rope_to_str(scratch, d->text, &flat) == CX_OK && str_eq(flat, want);
    arena_rewind(mark);
    return ok;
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

static bool file_is(Arena *scratch, Str path, Str want) {
    ArenaMark mark = arena_mark(scratch);
    Str content;
    bool ok = test_read_file(scratch, path, &content) && str_eq(content, want);
    arena_rewind(mark);
    return ok;
}

static void test_document_editing(Arena *scratch, RopePool *pool) {
    Document d;
    bool moved = false;
    Selection sel;
    Range r;

    CHECK(document_init(&d, pool, 0) == CX_OK);
    CHECK(d.text.len == 0 && d.path.len == 0);
    CHECK(d.selection.len == 1 && range_eq(d.selection.items[0], range_point(0)));
    CHECK(!document_is_modified(&d));
    CHECK(document_undo(&d, scratch, 1, &moved) == CX_OK && !moved);
    CHECK(document_redo(&d, scratch, 1, &moved) == CX_OK && !moved);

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
    CHECK(document_undo(&d, scratch, 30, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("hey")));
    CHECK(range_eq(d.selection.items[0], range_point(3)));
    CHECK(document_undo(&d, scratch, 30, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("")));
    CHECK(range_eq(d.selection.items[0], range_point(0)));
    CHECK(!document_is_modified(&d)); // back where it started
    CHECK(document_undo(&d, scratch, 30, &moved) == CX_OK && !moved);
    CHECK(document_redo(&d, scratch, 30, &moved) == CX_OK && moved);
    CHECK(document_redo(&d, scratch, 30, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("hey there")));
    CHECK(range_eq(d.selection.items[0], range_point(9)));
    CHECK(document_redo(&d, scratch, 30, &moved) == CX_OK && !moved);

    // Undo with edits not yet committed: they are recorded first, then
    // undone, so nothing typed is ever silently dropped from the history.
    CHECK(edit(&d, scratch, 0, 3, S("HEY")) == CX_OK);
    CHECK(document_undo(&d, scratch, 40, &moved) == CX_OK && moved);
    CHECK(text_is(scratch, &d, S("hey there")));
    CHECK(document_redo(&d, scratch, 40, &moved) == CX_OK && moved);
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
    CHECK(document_init(&d, pool, 0) == CX_OK);
    CHECK(document_save(&d, scratch, 1, &err) == CX_ERR_INVALID_ARG);

    // Opening a file that does not exist yet: an empty document that knows
    // its name, and saving creates the file.
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_ERR_NOT_FOUND);
    CHECK(str_eq(d.path, S(DOC_FILE)) && d.text.len == 0);
    CHECK(edit(&d, scratch, 0, 0, S("line one\nline two\n")) == CX_OK);
    CHECK(document_is_modified(&d));
    CHECK(document_save(&d, scratch, 5, &err) == CX_OK);
    CHECK(!document_is_modified(&d));
    CHECK(file_is(scratch, S(DOC_FILE), S("line one\nline two\n")));
    CHECK(!file_exists(scratch, S(DOC_FILE ".celix-tmp"))); // no stray temporary
    document_destroy(&d);

    // Loading it back.
    CHECK(document_init(&d, pool, 0) == CX_OK);
    CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
    CHECK(text_is(scratch, &d, S("line one\nline two\n")));
    CHECK(!document_is_modified(&d));
    CHECK(d.text.newlines == 2);
    CHECK(document_undo(&d, scratch, 1, &moved) == CX_OK && !moved); // loading is not undoable

    // "Modified" tracks the saved state through undo and redo.
    CHECK(edit(&d, scratch, 0, 4, S("LINE")) == CX_OK);
    CHECK(document_commit(&d, 10) == CX_OK);
    CHECK(document_is_modified(&d));
    CHECK(document_undo(&d, scratch, 11, &moved) == CX_OK && moved);
    CHECK(!document_is_modified(&d));
    CHECK(document_redo(&d, scratch, 12, &moved) == CX_OK && moved);
    CHECK(document_is_modified(&d));
    CHECK(document_save(&d, scratch, 13, &err) == CX_OK);
    CHECK(!document_is_modified(&d));
    CHECK(file_is(scratch, S(DOC_FILE), S("LINE one\nline two\n")));
    CHECK(document_undo(&d, scratch, 14, &moved) == CX_OK && moved);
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
        CHECK(document_init(&d, pool, 0) == CX_OK);
        CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
        e = (TextEdit){0, d.text.len, (Str){big, BIG}};
        CHECK(changeset_from_edits(scratch, d.text.len, &e, 1, &t.changes) == CX_OK);
        CHECK(document_apply(&d, &t) == CX_OK);
        CHECK(document_save(&d, scratch, 1, &err) == CX_OK);
        document_destroy(&d);
        CHECK(document_init(&d, pool, 0) == CX_OK);
        CHECK(document_load(&d, scratch, S(DOC_FILE), 0, &err) == CX_OK);
        CHECK(d.text.len == BIG && rope_validate(d.text));
        CHECK(big && text_is(scratch, &d, (Str){big, BIG}));
        document_destroy(&d);
        arena_rewind(mark);
    }

    CHECK(file_remove(scratch, S(DOC_FILE)) == CX_OK);
}

void test_document(void) {
    Arena scratch, nodes;
    RopePool pool;

    CHECK(arena_init(&scratch, MB(64)) == CX_OK);
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    test_document_editing(&scratch, &pool);
    test_document_files(&scratch, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&scratch);
}
