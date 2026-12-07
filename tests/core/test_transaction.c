#include "core/transaction.h"

#include "test.h"

static bool rope_is(Arena *scratch, Rope r, Str expected) {
    ArenaMark mark = arena_mark(scratch);
    Str flat;
    bool ok = rope_to_str(scratch, r, &flat) == CX_OK && str_eq(flat, expected);
    arena_rewind(mark);
    return ok;
}

void test_transaction(void) {
    Arena a, nodes;
    RopePool pool;
    Rope text, out;
    Selection sel, out_sel;
    Transaction t = {0};
    TextEdit edit;
    Range ranges[2];

    CHECK(arena_init(&a, MB(8)) == CX_OK);
    CHECK(arena_init(&nodes, MB(8)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    CHECK(rope_from_str(&pool, S("hello world"), &text) == CX_OK);
    ranges[0] = range_point(5);
    ranges[1] = range_new(6, 11);
    CHECK(selection_from_ranges(&a, ranges, 2, 0, &sel) == CX_OK);

    // No selection in the transaction: the old one is carried through.
    edit = (TextEdit){5, 5, S(",")};
    CHECK(changeset_from_edits(&a, text.len, &edit, 1, &t.changes) == CX_OK);
    CHECK(transaction_apply(&a, &t, text, &sel, &out, &out_sel) == CX_OK);
    CHECK(rope_is(&a, out, S("hello, world")));
    CHECK(out_sel.len == 2 && out_sel.primary == 0);
    CHECK(range_eq(out_sel.items[0], range_point(6)));
    CHECK(range_eq(out_sel.items[1], range_new(7, 12)));
    CHECK(rope_is(&a, text, S("hello world"))); // the input is untouched
    rope_release(&out);

    // An explicit selection replaces it.
    CHECK(selection_point(&a, 0, &t.selection) == CX_OK);
    CHECK(transaction_apply(&a, &t, text, &sel, &out, &out_sel) == CX_OK);
    CHECK(out_sel.len == 1 && range_eq(out_sel.items[0], range_point(0)));
    CHECK(out_sel.items != t.selection.items); // a copy, not an alias
    rope_release(&out);

    // An explicit selection that does not fit the new text is rejected, and
    // nothing is produced.
    CHECK(selection_point(&a, 13, &t.selection) == CX_OK);
    CHECK(transaction_apply(&a, &t, text, &sel, &out, &out_sel) == CX_ERR_INVALID_ARG);
    CHECK(out.root == NULL && out_sel.len == 0);

    // Changes built for a different text are rejected.
    t.selection = (Selection){0};
    CHECK(changeset_from_edits(&a, 5, NULL, 0, &t.changes) == CX_OK);
    CHECK(transaction_apply(&a, &t, text, &sel, &out, &out_sel) == CX_ERR_INVALID_ARG);
    CHECK(out.root == NULL && out_sel.len == 0);

    rope_release(&text);
    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&a);
}
