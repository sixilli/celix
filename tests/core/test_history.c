#include "core/history.h"

#include "test.h"

// A document as the editor will hold it, reduced to what history needs.
typedef struct HistoryDoc {
    Arena *scratch;
    RopePool *pool;
    History history;
    Rope text;
} HistoryDoc;

static bool doc_is(HistoryDoc *d, Str expected) {
    return test_rope_is(d->scratch, d->text, expected);
}

// Applies one replacement and commits it.
static Status doc_edit(HistoryDoc *d, isize from, isize to, Str text, i64 time_ms) {
    ArenaMark mark = arena_mark(d->scratch);
    TextEdit edit = {from, to, text};
    ChangeSet cs;
    Selection before, after;
    Rope next = rope_empty(d->pool);
    Status st = changeset_from_edits(d->scratch, d->text.len, &edit, 1, &cs);
    if (st == CX_OK) st = selection_point(d->scratch, from, &before);
    if (st == CX_OK) st = selection_point(d->scratch, from + text.len, &after);
    if (st == CX_OK) st = changeset_apply(&cs, d->text, &next);
    if (st == CX_OK) {
        st = history_commit(&d->history, &cs, d->text, &before, &after, time_ms);
        if (st == CX_OK) {
            rope_release(&d->text);
            d->text = next;
        } else {
            rope_release(&next);
        }
    }
    arena_rewind(mark);
    return st;
}

// Moves the document to `target`, fetching the spilled revisions on the way
// from `store` (each revision as it was, by index; NULL if none is spilled,
// when a move that wants one fails with CX_ERR_NOT_FOUND).
// Returns the head of the restored selection through `out_cursor` (-1 if
// none was recorded).
static Status doc_jump_from(HistoryDoc *d, const Revision *store, isize target,
                            isize *out_cursor) {
    ArenaMark mark = arena_mark(d->scratch);
    HistoryFetch fetch;
    ChangeSet cs;
    const Selection *sel = NULL;
    Rope next = rope_empty(d->pool);
    isize i;
    Status st = history_fetch_wanted(&d->history, target, d->scratch, &fetch);
    if (st == CX_OK && fetch.count > 0 && !store) st = CX_ERR_NOT_FOUND;
    for (i = 0; st == CX_OK && i < fetch.count; i++) {
        fetch.revisions[i] = store[fetch.indexes[i]];
    }
    if (st == CX_OK) st = history_changes_to(&d->history, target, &fetch, d->scratch, &cs, &sel);
    if (out_cursor) *out_cursor = -1;
    if (st == CX_OK) st = changeset_apply(&cs, d->text, &next);
    if (st == CX_OK) {
        history_move_to(&d->history, target);
        rope_release(&d->text);
        d->text = next;
        if (out_cursor && sel) *out_cursor = selection_primary(sel).head;
    }
    arena_rewind(mark);
    return st;
}

static Status doc_jump(HistoryDoc *d, isize target, isize *out_cursor) {
    return doc_jump_from(d, NULL, target, out_cursor);
}

static void test_history_linear(Arena *scratch, Arena *hist, RopePool *pool) {
    HistoryDoc d = {scratch, pool, {0}, rope_empty(pool)};
    isize cursor;

    CHECK(rope_from_str(pool, S("one"), &d.text) == CX_OK);
    CHECK(history_init(&d.history, hist, d.text.len, 1000) == CX_OK);
    CHECK(history_undo_target(&d.history) == -1);
    CHECK(history_redo_target(&d.history) == -1);
    CHECK(history_earlier_target(&d.history, 1) == -1);
    CHECK(history_later_target(&d.history, 1) == -1);

    CHECK(doc_edit(&d, 3, 3, S(" two"), 2000) == CX_OK);
    CHECK(doc_edit(&d, 7, 7, S(" three"), 3000) == CX_OK);
    CHECK(doc_edit(&d, 0, 3, S("ONE"), 4000) == CX_OK);
    CHECK(doc_is(&d, S("ONE two three")));
    CHECK(d.history.len == 4 && d.history.current == 3);

    // Undo restores the text and puts the cursor back where the change was.
    CHECK(doc_jump(&d, history_undo_target(&d.history), &cursor) == CX_OK);
    CHECK(doc_is(&d, S("one two three")) && cursor == 0);
    CHECK(doc_jump(&d, history_undo_target(&d.history), &cursor) == CX_OK);
    CHECK(doc_is(&d, S("one two")) && cursor == 7);
    CHECK(doc_jump(&d, history_undo_target(&d.history), &cursor) == CX_OK);
    CHECK(doc_is(&d, S("one")) && cursor == 3);
    CHECK(history_undo_target(&d.history) == -1);

    // Redo replays them, leaving the cursor after each change.
    CHECK(doc_jump(&d, history_redo_target(&d.history), &cursor) == CX_OK);
    CHECK(doc_is(&d, S("one two")) && cursor == 7);
    CHECK(doc_jump(&d, history_redo_target(&d.history), &cursor) == CX_OK);
    CHECK(doc_jump(&d, history_redo_target(&d.history), &cursor) == CX_OK);
    CHECK(doc_is(&d, S("ONE two three")) && cursor == 3);
    CHECK(history_redo_target(&d.history) == -1);

    // Several steps in one jump, and a jump to where we already are.
    CHECK(doc_jump(&d, 0, &cursor) == CX_OK);
    CHECK(doc_is(&d, S("one")) && cursor == 3);
    CHECK(doc_jump(&d, 0, &cursor) == CX_OK);
    CHECK(doc_is(&d, S("one")) && cursor == -1);
    CHECK(doc_jump(&d, 3, &cursor) == CX_OK);
    CHECK(doc_is(&d, S("ONE two three")));

    // By count and by time.
    CHECK(history_earlier_target(&d.history, 2) == 1);
    CHECK(history_earlier_target(&d.history, 99) == 0);
    CHECK(history_later_target(&d.history, 1) == -1);
    CHECK(history_revision_at(&d.history, 0) == 0);
    CHECK(history_revision_at(&d.history, 1000) == 0);
    CHECK(history_revision_at(&d.history, 2999) == 1);
    CHECK(history_revision_at(&d.history, 3000) == 2);
    CHECK(history_revision_at(&d.history, 999999) == 3);

    // A change that changes nothing is not recorded.
    CHECK(doc_edit(&d, 2, 2, S(""), 5000) == CX_OK);
    CHECK(d.history.len == 4);

    // Misuse is reported and leaves the history alone.
    CHECK(doc_jump(&d, 4, NULL) == CX_ERR_INVALID_ARG);
    CHECK(doc_jump(&d, -1, NULL) == CX_ERR_INVALID_ARG);
    {
        ChangeSet wrong;
        CHECK(changeset_from_edits(scratch, 2, NULL, 0, &wrong) == CX_OK);
        CHECK(history_commit(&d.history, &wrong, d.text, NULL, NULL, 6000) == CX_ERR_INVALID_ARG);
    }
    CHECK(d.history.len == 4 && d.history.current == 3);

    rope_release(&d.text);
}

static void test_history_branches(Arena *scratch, Arena *hist, RopePool *pool) {
    HistoryDoc d = {scratch, pool, {0}, rope_empty(pool)};

    CHECK(rope_from_str(pool, S(""), &d.text) == CX_OK);
    CHECK(history_init(&d.history, hist, 0, 0) == CX_OK);

    //   0 --- 1 "a" --+-- 2 "ab" --- 3 "abc"
    //                 |
    //                 +-- 4 "aX" --- 5 "aXY"
    CHECK(doc_edit(&d, 0, 0, S("a"), 10) == CX_OK);
    CHECK(doc_edit(&d, 1, 1, S("b"), 20) == CX_OK);
    CHECK(doc_edit(&d, 2, 2, S("c"), 30) == CX_OK);
    CHECK(doc_jump(&d, 1, NULL) == CX_OK);
    CHECK(doc_edit(&d, 1, 1, S("X"), 40) == CX_OK);
    CHECK(doc_edit(&d, 2, 2, S("Y"), 50) == CX_OK);
    CHECK(doc_is(&d, S("aXY")));
    CHECK(d.history.len == 6 && d.history.current == 5);
    CHECK(d.history.items[4].parent == 1);

    // Undo back to the fork; redo follows the branch most recently used.
    CHECK(doc_jump(&d, history_undo_target(&d.history), NULL) == CX_OK);
    CHECK(doc_jump(&d, history_undo_target(&d.history), NULL) == CX_OK);
    CHECK(doc_is(&d, S("a")));
    CHECK(history_redo_target(&d.history) == 4);

    // The older branch was not lost: jump straight across to it.
    CHECK(doc_jump(&d, 3, NULL) == CX_OK);
    CHECK(doc_is(&d, S("abc")));
    CHECK(doc_jump(&d, 5, NULL) == CX_OK);
    CHECK(doc_is(&d, S("aXY")));

    // After visiting the old branch, redo from the fork goes that way.
    CHECK(doc_jump(&d, 3, NULL) == CX_OK);
    CHECK(doc_jump(&d, 1, NULL) == CX_OK);
    CHECK(history_redo_target(&d.history) == 2);

    // "Earlier" walks back in the order changes were made, across branches.
    CHECK(doc_jump(&d, 5, NULL) == CX_OK);
    CHECK(doc_jump(&d, history_earlier_target(&d.history, 1), NULL) == CX_OK);
    CHECK(doc_is(&d, S("aX")));
    CHECK(doc_jump(&d, history_earlier_target(&d.history, 1), NULL) == CX_OK);
    CHECK(doc_is(&d, S("abc")));
    CHECK(doc_jump(&d, history_later_target(&d.history, 2), NULL) == CX_OK);
    CHECK(doc_is(&d, S("aXY")));
    CHECK(doc_jump(&d, history_revision_at(&d.history, 25), NULL) == CX_OK);
    CHECK(doc_is(&d, S("ab")));

    rope_release(&d.text);
}

// A random tree of edits and jumps. The text of every revision is kept, and
// after each move the document must equal the text stored for where it is.
static void test_history_random(Arena *scratch, Arena *hist, RopePool *pool) {
    enum { OPS = 600, MAX_REVISIONS = 512 };
    static Rope saved[MAX_REVISIONS];
    HistoryDoc d = {scratch, pool, {0}, rope_empty(pool)};
    u64 seed = 4242;
    int op, bad = 0;
    isize i;

    CHECK(rope_from_str(pool, S("The quick brown fox jumps over the lazy dog.\n"), &d.text) ==
          CX_OK);
    CHECK(history_init(&d.history, hist, d.text.len, 0) == CX_OK);
    if (!d.history.items) { // nothing below can run without a history
        rope_release(&d.text);
        return;
    }
    saved[0] = rope_retain(d.text);

    for (op = 0; op < OPS && !bad; op++) {
        u64 x = test_rand(&seed);
        if (x % 3 != 0 && d.history.len < MAX_REVISIONS) {
            // Edit: replace a short stretch with a few letters.
            isize from = (isize)(test_rand(&seed) % (u64)(d.text.len + 1));
            isize del = (isize)(test_rand(&seed) % 4);
            u8 ins[5];
            isize ins_len = (isize)(test_rand(&seed) % 5) + (del == 0 ? 1 : 0), k;
            if (ins_len > 5) ins_len = 5;
            if (from + del > d.text.len) del = d.text.len - from;
            for (k = 0; k < ins_len; k++) ins[k] = (u8)('a' + test_rand(&seed) % 26);
            if (del == 0 && ins_len == 0) continue;
            if (doc_edit(&d, from, from + del, (Str){ins, ins_len}, op) != CX_OK) bad = 1;
            if (!bad && d.history.current != d.history.len - 1) bad = 2;
            if (!bad) saved[d.history.current] = rope_retain(d.text);
        } else {
            isize target = (isize)(test_rand(&seed) % (u64)d.history.len);
            if (doc_jump(&d, target, NULL) != CX_OK) bad = 3;
            if (!bad && d.history.current != target) bad = 4;
        }
        if (!bad) {
            ArenaMark mark = arena_mark(scratch);
            Str want;
            if (rope_to_str(scratch, saved[d.history.current], &want) != CX_OK || !doc_is(&d, want)) {
                bad = 5;
            }
            if (d.text.len != d.history.items[d.history.current].doc_len) bad = 6;
            arena_rewind(mark);
        }
    }
    if (bad) fprintf(stderr, "history random test: failure %d at op %d\n", bad, op);
    CHECK(!bad);
    CHECK(d.history.len > 100); // a real tree was built

    for (i = 0; i < d.history.len; i++) rope_release(&saved[i]);
    rope_release(&d.text);
}

// True if the document's text is that saved for its current revision.
static bool doc_at_saved(HistoryDoc *d, const Rope *saved) {
    ArenaMark mark = arena_mark(d->scratch);
    Str want;
    bool ok = rope_to_str(d->scratch, saved[d->history.current], &want) == CX_OK && doc_is(d, want);
    arena_rewind(mark);
    return ok;
}

// Spilling: the oldest revisions leave the history, which keeps where they
// stand in the tree, and every move gives the right text with them fetched
// back. So does a history made again from that alone (history_add_spilled).
static void test_history_spill(Arena *scratch, Arena *hist, RopePool *pool) {
    enum { EDITS = 150, JUMPS = 300 };
    static Rope saved[EDITS + 1];
    static isize parents[EDITS + 1];
    static i64 times[EDITS + 1];
    HistoryDoc d = {scratch, pool, {0}, rope_empty(pool)};
    Arena store_arena, temp, again;
    Revision *store;
    u64 seed = 77;
    isize i, len, spilled = 0;
    bool same = true;
    bool bad = false;

    CHECK(arena_init(&store_arena, MB(16)) == CX_OK);
    CHECK(rope_from_str(pool, S("abc"), &d.text) == CX_OK);
    CHECK(history_init(&d.history, hist, d.text.len, 0) == CX_OK);
    saved[0] = rope_retain(d.text);
    for (i = 1; i <= EDITS && !bad; i++) {
        u8 letter = (u8)('a' + test_rand(&seed) % 26);
        isize at;
        if (i % 7 == 0) {
            bad = doc_jump(&d, (isize)(test_rand(&seed) % (u64)d.history.len), NULL) != CX_OK;
        }
        at = (isize)(test_rand(&seed) % (u64)(d.text.len + 1));
        if (!bad) bad = doc_edit(&d, at, at, (Str){&letter, 1}, i * 10) != CX_OK;
        if (!bad) saved[d.history.current] = rope_retain(d.text);
    }
    CHECK(!bad);
    len = d.history.len;
    store = ARENA_ARRAY(&store_arena, Revision, len);
    CHECK(store != NULL && len == EDITS + 1);
    for (i = 0; store && i < len; i++) {
        const Revision *r = &d.history.items[i];
        store[i] = (Revision){0};
        parents[i] = r->parent;
        times[i] = r->time_ms;
        CHECK(changeset_copy(&store_arena, &r->forward, &store[i].forward) == CX_OK);
        CHECK(changeset_copy(&store_arena, &r->inverse, &store[i].inverse) == CX_OK);
        if (r->before.len > 0) CHECK(selection_copy(&store_arena, &r->before, &store[i].before) == CX_OK);
        if (r->after.len > 0) CHECK(selection_copy(&store_arena, &r->after, &store[i].after) == CX_OK);
    }

    // Only what the caller stores can go, never the root.
    CHECK(arena_init(&temp, MB(64)) == CX_OK);
    CHECK(history_spill(&d.history, &temp, 1, &spilled) == CX_OK && spilled == 0);
    CHECK(history_spill(&d.history, &temp, len - 10, &spilled) == CX_OK && spilled > 0 &&
          spilled < len - 10);
    arena_destroy(&temp);
    CHECK(d.history.len == len && !d.history.items[0].spilled && d.history.items[1].spilled &&
          !d.history.items[len - 1].spilled);
    for (i = 0; i < len; i++) {
        if (d.history.items[i].parent != parents[i] || d.history.items[i].time_ms != times[i]) {
            same = false;
        }
    }
    CHECK(same);
    for (i = 0; i < JUMPS && !bad; i++) {
        isize target = (isize)(test_rand(&seed) % (u64)len);
        bad = doc_jump_from(&d, store, target, NULL) != CX_OK || !doc_at_saved(&d, saved);
    }
    CHECK(!bad);

    // From where each revision stands alone, every one spilled.
    CHECK(arena_init(&again, MB(16)) == CX_OK);
    {
        History h;
        isize current = d.history.current;
        CHECK(history_init(&h, &again, d.history.items[0].doc_len, times[0]) == CX_OK);
        for (i = 1; i < len; i++) {
            CHECK(history_add_spilled(&h, parents[i], d.history.items[i].doc_len, times[i]) ==
                  CX_OK);
        }
        history_move_to(&h, current);
        d.history = h;
    }
    for (i = 0; i < JUMPS && !bad; i++) {
        isize target = (isize)(test_rand(&seed) % (u64)len);
        bad = doc_jump_from(&d, store, target, NULL) != CX_OK || !doc_at_saved(&d, saved);
    }
    CHECK(!bad);

    for (i = 0; i < len; i++) rope_release(&saved[i]);
    rope_release(&d.text);
    arena_destroy(&again);
    arena_destroy(&store_arena);
}

void test_history(void) {
    Arena scratch, hist, nodes;
    RopePool pool;

    CHECK(arena_init(&scratch, MB(64)) == CX_OK);
    CHECK(arena_init(&hist, MB(64)) == CX_OK);
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    test_history_linear(&scratch, &hist, &pool);
    arena_reset(&hist);
    test_history_branches(&scratch, &hist, &pool);
    arena_reset(&hist);
    test_history_random(&scratch, &hist, &pool);
    arena_reset(&hist);
    test_history_spill(&scratch, &hist, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&hist);
    arena_destroy(&scratch);
}
