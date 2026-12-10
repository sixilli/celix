#include "core/changeset.h"

#include "test.h"

// --- Helpers ---------------------------------------------------------------

// Applies `cs` to the text `before` and checks the result is `after`.
static bool applies(Arena *scratch, RopePool *pool, const ChangeSet *cs, Str before, Str after) {
    Rope in, out;
    bool ok;
    if (rope_from_str(pool, before, &in) != CX_OK) return false;
    ok = changeset_apply(cs, in, &out) == CX_OK && test_rope_is(scratch, out, after) &&
         cs->len_before == before.len && cs->len_after == after.len;
    rope_release(&in);
    rope_release(&out);
    return ok;
}

// A random valid change set for a document of `doc_len` bytes.
static Status random_changeset(Arena *a, u64 *seed, isize doc_len, ChangeSet *out) {
    TextEdit edits[64];
    static const char ALPHABET[] = "abcdefghijklmnopqrstuvwxyz\n\n  ";
    isize count = 0, pos = 0;
    isize max_edits = (isize)(test_rand(seed) % 12) + 1;

    while (count < max_edits && count < (isize)ARRAY_COUNT(edits)) {
        isize gap = (isize)(test_rand(seed) % 40);
        isize del = (isize)(test_rand(seed) % 4 == 0 ? test_rand(seed) % 30 : 0);
        isize ins = (isize)(test_rand(seed) % 3 == 0 ? 0 : test_rand(seed) % 20);
        u8 *text;
        isize i;
        if (pos + gap > doc_len) break;
        if (pos + gap + del > doc_len) del = doc_len - pos - gap;
        if (del == 0 && ins == 0) ins = 1;
        text = arena_push(a, (usize)ins + 1, 1);
        if (!text) return CX_ERR_OOM;
        for (i = 0; i < ins; i++) text[i] = (u8)ALPHABET[test_rand(seed) % (sizeof ALPHABET - 1)];
        edits[count].from = pos + gap;
        edits[count].to = pos + gap + del;
        edits[count].text = (Str){text, ins};
        count++;
        // Leave at least one byte between edits so they stay distinct.
        pos = pos + gap + del + 1;
    }
    return changeset_from_edits(a, doc_len, edits, count, out);
}

// Every byte that `cs` retains has the same value at its mapped position.
static bool retained_bytes_map(const ChangeSet *cs, Str before, Str after) {
    isize old_pos = 0, op, k;
    for (op = 0; op < cs->len; op++) {
        ChangeOp o = cs->items[op];
        if (o.kind == CHANGE_RETAIN) {
            for (k = 0; k < o.len; k += 1 + o.len / 5) {
                isize m = changeset_map_pos(cs, old_pos + k, ASSOC_AFTER);
                if (m < 0 || m >= after.len || after.ptr[m] != before.ptr[old_pos + k]) return false;
                if (changeset_map_pos(cs, old_pos + k, ASSOC_BEFORE) > m) return false;
            }
        }
        if (o.kind != CHANGE_INSERT) old_pos += o.len;
    }
    return true;
}

// At any one position, inserted text is stored ahead of deleted text.
static bool is_canonical(const ChangeSet *cs) {
    isize i;
    for (i = 1; i < cs->len; i++) {
        if (cs->items[i].kind == CHANGE_INSERT && cs->items[i - 1].kind == CHANGE_DELETE) return false;
        if (cs->items[i].kind != CHANGE_INSERT && cs->items[i].kind == cs->items[i - 1].kind) return false;
    }
    return true;
}

// --- Tests -----------------------------------------------------------------

static void test_changeset_basics(Arena *a, RopePool *pool) {
    ChangeSet cs = {0}, bad = {0};
    TextEdit edits[3];
    TextEdit wrong[2];

    // Built step by step: "hello world" -> "hello, brave world!"
    CHECK(changeset_retain(a, &cs, 5) == CX_OK);
    CHECK(changeset_insert(a, &cs, S(",")) == CX_OK);
    CHECK(changeset_retain(a, &cs, 1) == CX_OK);
    CHECK(changeset_insert(a, &cs, S("brave ")) == CX_OK);
    CHECK(changeset_retain(a, &cs, 5) == CX_OK);
    CHECK(changeset_insert(a, &cs, S("!")) == CX_OK);
    CHECK(applies(a, pool, &cs, S("hello world"), S("hello, brave world!")));
    CHECK(!changeset_is_identity(&cs));

    // Adjacent steps of one kind merge, and empty steps vanish.
    cs = (ChangeSet){0};
    CHECK(changeset_retain(a, &cs, 2) == CX_OK);
    CHECK(changeset_retain(a, &cs, 3) == CX_OK);
    CHECK(changeset_retain(a, &cs, 0) == CX_OK);
    CHECK(changeset_insert(a, &cs, S("")) == CX_OK);
    CHECK(changeset_delete(a, &cs, 0) == CX_OK);
    CHECK(cs.len == 1 && cs.items[0].len == 5);
    CHECK(changeset_is_identity(&cs));
    CHECK(applies(a, pool, &cs, S("hello"), S("hello")));

    // From a list of replacements: replace, delete, insert at the end.
    edits[0] = (TextEdit){0, 5, S("goodbye")};
    edits[1] = (TextEdit){5, 6, S("")};
    edits[2] = (TextEdit){11, 11, S("?")};
    CHECK(changeset_from_edits(a, 11, edits, 3, &cs) == CX_OK);
    CHECK(applies(a, pool, &cs, S("hello world"), S("goodbyeworld?")));
    {
        isize from, to;
        // The last place changed, in the new text: the "?" put at the end.
        CHECK(changeset_last_change(&cs, &from, &to) && from == 12 && to == 13);
        CHECK(changeset_first_change(&cs) == 0);
        // Where text was only taken away, an empty stretch.
        CHECK(changeset_from_edits(a, 11, &edits[1], 1, &cs) == CX_OK);
        CHECK(changeset_last_change(&cs, &from, &to) && from == 5 && to == 5);
        CHECK(changeset_first_change(&cs) == 5);
        CHECK(changeset_identity(a, 11, &cs) == CX_OK);
        CHECK(!changeset_last_change(&cs, &from, &to) && from == 0 && to == 0);
        CHECK(changeset_first_change(&cs) == 11);
    }

    // No edits at all is the identity; so is an empty document.
    CHECK(changeset_from_edits(a, 11, NULL, 0, &cs) == CX_OK);
    CHECK(changeset_is_identity(&cs) && cs.len_before == 11);
    CHECK(changeset_from_edits(a, 0, NULL, 0, &cs) == CX_OK);
    CHECK(applies(a, pool, &cs, S(""), S("")));
    edits[0] = (TextEdit){0, 0, S("first")};
    CHECK(changeset_from_edits(a, 0, edits, 1, &cs) == CX_OK);
    CHECK(applies(a, pool, &cs, S(""), S("first")));

    // Malformed lists are rejected.
    wrong[0] = (TextEdit){5, 8, S("x")};
    wrong[1] = (TextEdit){7, 9, S("y")}; // overlaps the first
    CHECK(changeset_from_edits(a, 11, wrong, 2, &bad) == CX_ERR_INVALID_ARG);
    CHECK(bad.len == 0);
    wrong[0] = (TextEdit){5, 4, S("x")}; // backwards
    CHECK(changeset_from_edits(a, 11, wrong, 1, &bad) == CX_ERR_INVALID_ARG);
    wrong[0] = (TextEdit){5, 12, S("x")}; // past the end
    CHECK(changeset_from_edits(a, 11, wrong, 1, &bad) == CX_ERR_INVALID_ARG);

    // Applying to text of the wrong length is rejected.
    {
        Rope in, out;
        CHECK(rope_from_str(pool, S("short"), &in) == CX_OK);
        CHECK(changeset_from_edits(a, 11, NULL, 0, &cs) == CX_OK);
        CHECK(changeset_apply(&cs, in, &out) == CX_ERR_INVALID_ARG && out.root == NULL);
        rope_release(&in);
    }
}

static void test_changeset_map(Arena *a) {
    ChangeSet cs;
    TextEdit edits[3];
    Selection sel, mapped;
    Range ranges[4];

    // "0123456789" with "XX" inserted at 3 and [6,8) deleted.
    edits[0] = (TextEdit){3, 3, S("XX")};
    edits[1] = (TextEdit){6, 8, S("")};
    CHECK(changeset_from_edits(a, 10, edits, 2, &cs) == CX_OK);

    CHECK(changeset_map_pos(&cs, 0, ASSOC_BEFORE) == 0);
    CHECK(changeset_map_pos(&cs, 2, ASSOC_AFTER) == 2);
    CHECK(changeset_map_pos(&cs, 3, ASSOC_BEFORE) == 3); // stays in front
    CHECK(changeset_map_pos(&cs, 3, ASSOC_AFTER) == 5);  // moves behind
    CHECK(changeset_map_pos(&cs, 4, ASSOC_BEFORE) == 6);
    CHECK(changeset_map_pos(&cs, 6, ASSOC_BEFORE) == 8);
    CHECK(changeset_map_pos(&cs, 7, ASSOC_BEFORE) == 8); // inside the deletion
    CHECK(changeset_map_pos(&cs, 7, ASSOC_AFTER) == 8);
    CHECK(changeset_map_pos(&cs, 8, ASSOC_AFTER) == 8);
    CHECK(changeset_map_pos(&cs, 9, ASSOC_BEFORE) == 9);
    CHECK(changeset_map_pos(&cs, 10, ASSOC_AFTER) == 10);

    // A replacement: [2,5) becomes "abcdef".
    edits[0] = (TextEdit){2, 5, S("abcdef")};
    CHECK(changeset_from_edits(a, 10, edits, 1, &cs) == CX_OK);
    CHECK(changeset_map_pos(&cs, 2, ASSOC_BEFORE) == 2);
    CHECK(changeset_map_pos(&cs, 2, ASSOC_AFTER) == 8);
    CHECK(changeset_map_pos(&cs, 4, ASSOC_BEFORE) == 8);
    CHECK(changeset_map_pos(&cs, 5, ASSOC_BEFORE) == 8);
    CHECK(changeset_map_pos(&cs, 6, ASSOC_BEFORE) == 9);

    // Insertion at the very end.
    edits[0] = (TextEdit){10, 10, S("!")};
    CHECK(changeset_from_edits(a, 10, edits, 1, &cs) == CX_OK);
    CHECK(changeset_map_pos(&cs, 10, ASSOC_BEFORE) == 10);
    CHECK(changeset_map_pos(&cs, 10, ASSOC_AFTER) == 11);

    // "Delete then insert" is stored, and maps, exactly like "insert then
    // delete".
    {
        ChangeSet di = {0};
        CHECK(changeset_retain(a, &di, 2) == CX_OK);
        CHECK(changeset_delete(a, &di, 3) == CX_OK);
        CHECK(changeset_insert(a, &di, S("abc")) == CX_OK);
        CHECK(changeset_insert(a, &di, S("def")) == CX_OK);
        CHECK(changeset_delete(a, &di, 0) == CX_OK);
        CHECK(changeset_retain(a, &di, 5) == CX_OK);
        CHECK(di.len == 4 && di.items[1].kind == CHANGE_INSERT && di.items[1].len == 6);
        CHECK(di.items[2].kind == CHANGE_DELETE && di.items[2].len == 3);
        CHECK(di.len_before == 10 && di.len_after == 13);
        CHECK(changeset_map_pos(&di, 2, ASSOC_BEFORE) == 2);
        CHECK(changeset_map_pos(&di, 2, ASSOC_AFTER) == 8);
        CHECK(changeset_map_pos(&di, 4, ASSOC_BEFORE) == 8);
        CHECK(changeset_map_pos(&di, 5, ASSOC_BEFORE) == 8);
    }

    // Selections. Typing "ab" at each of two cursors moves each behind it.
    ranges[0] = range_point(2);
    ranges[1] = range_point(7);
    CHECK(selection_from_ranges(a, ranges, 2, 1, &sel) == CX_OK);
    edits[0] = (TextEdit){2, 2, S("ab")};
    edits[1] = (TextEdit){7, 7, S("ab")};
    CHECK(changeset_from_edits(a, 10, edits, 2, &cs) == CX_OK);
    CHECK(changeset_map_selection(a, &cs, &sel, &mapped) == CX_OK);
    CHECK(mapped.len == 2 && mapped.primary == 1);
    CHECK(range_eq(mapped.items[0], range_point(4)));
    CHECK(range_eq(mapped.items[1], range_point(11)));

    // A range does not grow when text is inserted at its ends, shifts when
    // text is inserted before it, and keeps its direction.
    ranges[0] = range_new(8, 4); // backwards
    CHECK(selection_from_ranges(a, ranges, 1, 0, &sel) == CX_OK);
    edits[0] = (TextEdit){1, 1, S("__")};
    edits[1] = (TextEdit){4, 4, S("<")};
    edits[2] = (TextEdit){8, 8, S(">")};
    CHECK(changeset_from_edits(a, 10, edits, 3, &cs) == CX_OK);
    CHECK(changeset_map_selection(a, &cs, &sel, &mapped) == CX_OK);
    CHECK(mapped.len == 1 && range_eq(mapped.items[0], range_new(11, 7)));

    // Deleting text that contains whole ranges collapses and merges them.
    ranges[0] = range_new(1, 2);
    ranges[1] = range_new(4, 5);
    ranges[2] = range_new(6, 7);
    ranges[3] = range_new(9, 10);
    CHECK(selection_from_ranges(a, ranges, 4, 2, &sel) == CX_OK);
    edits[0] = (TextEdit){3, 8, S("")};
    CHECK(changeset_from_edits(a, 10, edits, 1, &cs) == CX_OK);
    CHECK(changeset_map_selection(a, &cs, &sel, &mapped) == CX_OK);
    CHECK(mapped.len == 3);
    CHECK(range_eq(mapped.items[0], range_new(1, 2)));
    CHECK(range_eq(mapped.items[1], range_point(3)));
    CHECK(range_eq(mapped.items[2], range_new(4, 5)));
    CHECK(mapped.primary == 1);
    CHECK(selection_is_valid(&mapped, cs.len_after));

    // A selection beyond the text the change set describes is rejected.
    ranges[0] = range_new(5, 11);
    CHECK(selection_from_ranges(a, ranges, 1, 0, &sel) == CX_OK);
    CHECK(changeset_map_selection(a, &cs, &sel, &mapped) == CX_ERR_INVALID_ARG);
}

// Properties that must hold for any change sets, checked on random ones:
//   apply(invert(c), apply(c, t)) == t
//   apply(compose(c1, c2), t) == apply(c2, apply(c1, t))
//   mapped positions never go backwards, and a retained byte keeps its value
static void test_changeset_properties(Arena *a, RopePool *pool) {
    enum { ROUNDS = 400 };
    u64 seed = 2024;
    int round, bad = 0;
    Rope text;
    u8 *initial = arena_push(a, 3000, 1);
    isize i;

    CHECK(initial != NULL);
    if (!initial) return;
    for (i = 0; i < 3000; i++) initial[i] = (u8)('0' + test_rand(&seed) % 10);
    CHECK(rope_from_str(pool, (Str){initial, 3000}, &text) == CX_OK);

    for (round = 0; round < ROUNDS && !bad; round++) {
        ArenaMark mark = arena_mark(a);
        ChangeSet c1 = {0}, c2 = {0}, inverse = {0}, both = {0};
        Rope t1 = rope_empty(pool), t2 = rope_empty(pool), back = rope_empty(pool),
             direct = rope_empty(pool);
        Str s_text = {0}, s_t1 = {0}, s_t2 = {0};
        isize pos, prev_before = 0, prev_after = 0;

        if (random_changeset(a, &seed, text.len, &c1) != CX_OK) bad = 1;
        if (!bad && changeset_apply(&c1, text, &t1) != CX_OK) bad = 2;
        if (!bad && (t1.len != c1.len_after || !rope_validate(t1))) bad = 3;

        // Invert.
        if (!bad && changeset_invert(a, &c1, text, &inverse) != CX_OK) bad = 4;
        if (!bad && changeset_apply(&inverse, t1, &back) != CX_OK) bad = 5;
        if (!bad && (rope_to_str(a, text, &s_text) != CX_OK || !test_rope_is(a, back, s_text))) {
            bad = 6;
        }

        // Compose.
        if (!bad && random_changeset(a, &seed, t1.len, &c2) != CX_OK) bad = 7;
        if (!bad && changeset_apply(&c2, t1, &t2) != CX_OK) bad = 8;
        if (!bad && changeset_compose(a, &c1, &c2, &both) != CX_OK) bad = 9;
        if (!bad && (both.len_before != text.len || both.len_after != t2.len)) bad = 10;
        if (!bad && (!is_canonical(&both) || !is_canonical(&inverse))) bad = 19;
        if (!bad && changeset_apply(&both, text, &direct) != CX_OK) bad = 11;
        if (!bad && (rope_to_str(a, t2, &s_t2) != CX_OK || !test_rope_is(a, direct, s_t2))) {
            bad = 12;
        }

        // Map.
        if (!bad && rope_to_str(a, t1, &s_t1) != CX_OK) bad = 13;
        for (pos = 0; !bad && pos <= text.len; pos++) {
            isize before = changeset_map_pos(&c1, pos, ASSOC_BEFORE);
            isize after = changeset_map_pos(&c1, pos, ASSOC_AFTER);
            if (before > after || before < prev_before || after < prev_after) bad = 14;
            if (before < 0 || after > t1.len) bad = 15;
            prev_before = before;
            prev_after = after;
        }
        // Bytes a change set retains are found, unchanged, where its map
        // says: for the single edit and for the composed one.
        if (!bad && !retained_bytes_map(&c1, s_text, s_t1)) bad = 16;
        if (!bad && !retained_bytes_map(&both, s_text, s_t2)) bad = 17;
        // The composed map is also monotonic and in bounds.
        prev_after = 0;
        for (pos = 0; !bad && pos <= text.len; pos++) {
            isize after = changeset_map_pos(&both, pos, ASSOC_AFTER);
            if (after < prev_after || after > t2.len) bad = 18;
            prev_after = after;
        }

        rope_release(&back);
        rope_release(&direct);
        rope_release(&t2);
        // Carry on from the edited text so documents of many shapes are seen.
        if (!bad && t1.len > 500 && t1.len < 20000) {
            rope_release(&text);
            text = t1;
        } else {
            rope_release(&t1);
        }
        arena_rewind(mark);
    }
    if (bad) fprintf(stderr, "changeset property %d failed in round %d\n", bad, round);
    CHECK(!bad);
    rope_release(&text);
}

// Composing a long run of single-character edits, as typing produces, gives
// one small change set that does the same as replaying them.
static void test_changeset_compose_typing(Arena *a, RopePool *pool) {
    Rope start, current, composed_result;
    ChangeSet total;
    isize cursor = 11; // between the braces
    Str expected;
    int i, ok = 1;

    CHECK(rope_from_str(pool, S("fn main() {}\n"), &start) == CX_OK);
    current = rope_retain(start);
    CHECK(changeset_from_edits(a, start.len, NULL, 0, &total) == CX_OK);

    for (i = 0; i < 200 && ok; i++) {
        bool backspace = i % 10 == 9; // every tenth key deletes three back
        TextEdit edit = {cursor, cursor, S("x")};
        ChangeSet step = {0}, merged = {0};
        Rope next = rope_empty(pool);
        if (backspace) edit = (TextEdit){cursor - 3, cursor, S("")};
        if (changeset_from_edits(a, current.len, &edit, 1, &step) != CX_OK) ok = 0;
        if (ok && changeset_apply(&step, current, &next) != CX_OK) ok = 0;
        if (ok && changeset_compose(a, &total, &step, &merged) != CX_OK) ok = 0;
        if (ok) {
            rope_release(&current);
            current = next;
            total = merged;
            cursor += backspace ? -3 : 1;
        }
    }
    CHECK(ok);
    CHECK(current.len == start.len + 180 - 60);
    CHECK(changeset_apply(&total, start, &composed_result) == CX_OK);
    CHECK(rope_to_str(a, current, &expected) == CX_OK);
    CHECK(test_rope_is(a, composed_result, expected));
    // 200 keystrokes amount to "keep 11, insert 120, keep 2".
    CHECK(total.len == 3);

    rope_release(&start);
    rope_release(&current);
    rope_release(&composed_result);
}

void test_changeset(void) {
    Arena a, nodes;
    RopePool pool;

    CHECK(arena_init(&a, MB(64)) == CX_OK);
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    test_changeset_basics(&a, &pool);
    test_changeset_map(&a);
    test_changeset_properties(&a, &pool);
    test_changeset_compose_typing(&a, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&a);
}
