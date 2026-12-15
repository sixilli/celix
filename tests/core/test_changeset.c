#include "core/changeset.h"

#include "core/num.h"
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
    {
        // One walk maps a rising series as each would be mapped alone.
        static const isize SERIES[] = {0, 2, 3, 3, 4, 7, 7, 9, 10};
        static const Assoc SIDES[] = {ASSOC_BEFORE, ASSOC_AFTER,  ASSOC_BEFORE,
                                      ASSOC_AFTER,  ASSOC_BEFORE, ASSOC_BEFORE,
                                      ASSOC_AFTER,  ASSOC_BEFORE, ASSOC_AFTER};
        ChangeMapper mapper = {&cs, 0, 0, 0};
        usize k;
        for (k = 0; k < ARRAY_COUNT(SERIES); k++) {
            CHECK(changeset_mapper_map(&mapper, SERIES[k], SIDES[k]) ==
                  changeset_map_pos(&cs, SERIES[k], SIDES[k]));
        }
    }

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
        if (!bad && changeset_compose(a, a, &c1, &c2, &both) != CX_OK) bad = 9;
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
// one small change set that does the same as replaying them. Text that short
// is copied with the steps, not kept in the arena for text.
static void test_changeset_compose_typing(Arena *a, Arena *text, RopePool *pool) {
    Rope start, current, composed_result;
    ChangeSet total;
    isize cursor = 11; // between the braces
    Str expected;
    int i, ok = 1;

    arena_reset(text);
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
        if (ok && changeset_compose(a, text, &total, &step, &merged) != CX_OK) ok = 0;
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
    CHECK(total.len == 3 && text->used == 0);

    rope_release(&start);
    rope_release(&current);
    rope_release(&composed_result);
}

// A very large insert is kept in the arena for text once, and keys typed at
// its end and then in its middle are composed onto it without copying it:
// the result's inserts share its text, and nothing more goes in that arena.
static void test_changeset_compose_large(Arena *a, Arena *text, RopePool *pool) {
    enum { BIG = MB(4) };
    ChangeSet none, key, paste, end_typed, middle_typed;
    TextEdit edit;
    Rope empty = rope_empty(pool), out;
    u8 *big = arena_push(a, BIG, 1);
    usize used;
    isize i;

    CHECK(big != NULL);
    if (!big) return;
    for (i = 0; i < BIG; i++) big[i] = (u8)('a' + i % 26);
    arena_reset(text);
    edit = (TextEdit){0, 0, {big, BIG}};
    CHECK(changeset_identity(a, 0, &none) == CX_OK);
    CHECK(changeset_from_edits(a, 0, &edit, 1, &key) == CX_OK);
    CHECK(changeset_compose(a, text, &none, &key, &paste) == CX_OK);
    used = text->used;
    CHECK(paste.len == 1 && used == BIG && arena_holds(text, paste.items[0].text));

    edit = (TextEdit){BIG, BIG, S("!")};
    CHECK(changeset_from_edits(a, BIG, &edit, 1, &key) == CX_OK);
    CHECK(changeset_compose(a, text, &paste, &key, &end_typed) == CX_OK);
    CHECK(end_typed.len == 2 && end_typed.items[0].text == paste.items[0].text);

    edit = (TextEdit){BIG / 2, BIG / 2, S("?")};
    CHECK(changeset_from_edits(a, BIG + 1, &edit, 1, &key) == CX_OK);
    CHECK(changeset_compose(a, text, &end_typed, &key, &middle_typed) == CX_OK);
    CHECK(middle_typed.len == 4 && text->used == used);
    CHECK(middle_typed.items[0].text == paste.items[0].text);
    CHECK(middle_typed.items[2].text == paste.items[0].text + BIG / 2);
    CHECK(changeset_apply(&middle_typed, empty, &out) == CX_OK);
    CHECK(out.len == BIG + 2 && rope_byte_at(out, BIG / 2) == '?' &&
          rope_byte_at(out, BIG / 2 + 1) == (u8)('a' + (BIG / 2) % 26) &&
          rope_byte_at(out, BIG + 1) == '!');
    rope_release(&out);
}

// changeset_from_edits as it once was, a step at a time through the public
// builders: the reference the one that sizes everything first is held to.
static Status from_edits_by_steps(Arena *a, isize doc_len, const TextEdit *edits, isize count,
                                  ChangeSet *out) {
    isize pos = 0, i;
    *out = (ChangeSet){0};
    for (i = 0; i < count; i++) {
        TRY(changeset_retain(a, out, edits[i].from - pos));
        TRY(changeset_insert(a, out, edits[i].text));
        TRY(changeset_delete(a, out, edits[i].to - edits[i].from));
        pos = edits[i].to;
    }
    return changeset_retain(a, out, doc_len - pos);
}

// changeset_compose as it once was, a step at a time through the public
// builders and copying all text: the reference the one that takes its room
// first and shares text is held to.
static Status compose_by_steps(Arena *a, const ChangeSet *first, const ChangeSet *second,
                               ChangeSet *out) {
    isize ia = 0, ib = 0, ua = 0, ub = 0;
    *out = (ChangeSet){0};
    for (;;) {
        const ChangeOp *opa = ia < first->len ? &first->items[ia] : NULL;
        const ChangeOp *opb = ib < second->len ? &second->items[ib] : NULL;
        isize n;
        if (opa && opa->kind == CHANGE_DELETE) {
            TRY(changeset_delete(a, out, opa->len));
            ia++;
            continue;
        }
        if (opb && opb->kind == CHANGE_INSERT) {
            TRY(changeset_insert(a, out, (Str){opb->text, opb->len}));
            ib++;
            continue;
        }
        if (!opa || !opb) return opa || opb ? CX_ERR_INVALID_ARG : CX_OK;
        n = num_min(opa->len - ua, opb->len - ub);
        if (opa->kind == CHANGE_RETAIN && opb->kind == CHANGE_RETAIN) {
            TRY(changeset_retain(a, out, n));
        } else if (opa->kind == CHANGE_RETAIN) {
            TRY(changeset_delete(a, out, n));
        } else if (opb->kind == CHANGE_RETAIN) {
            TRY(changeset_insert(a, out, (Str){opa->text + ua, n}));
        }
        ua += n;
        ub += n;
        if (ua == opa->len) {
            ia++;
            ua = 0;
        }
        if (ub == opb->len) {
            ib++;
            ub = 0;
        }
    }
}

// True if the two have the same steps, inserts that stand side by side
// counting as one whatever pieces their text is in: where a piece lies in
// memory decides whether it joins the one before it, and nothing else.
static bool same_steps(const ChangeSet *x, const ChangeSet *y) {
    isize i = 0, k = 0, ui = 0, uk = 0;
    if (x->len_before != y->len_before || x->len_after != y->len_after) return false;
    while (i < x->len && k < y->len) {
        ChangeOp a = x->items[i], b = y->items[k];
        isize n = num_min(a.len - ui, b.len - uk);
        if (a.kind != b.kind) return false;
        if (a.kind != CHANGE_INSERT && a.len != b.len) return false;
        if (a.kind == CHANGE_INSERT && memcmp(a.text + ui, b.text + uk, (usize)n) != 0) return false;
        ui += n;
        uk += n;
        if (ui == a.len) {
            i++;
            ui = 0;
        }
        if (uk == b.len) {
            k++;
            uk = 0;
        }
    }
    return i == x->len && k == y->len;
}

// Random edits, many of them touching the one before, empty, or at an end of
// the text, built and composed both ways: the results have the same steps,
// with `text` the arena of the steps and apart from it.
static void test_changeset_against_steps(Arena *a, Arena *text) {
    enum { ROUNDS = 3000, EDITS = 24 };
    static const char LETTERS[] = "abcdefghijklmnopqrstuvwxyz";
    u64 seed = 15;
    int round, bad = 0;

    for (round = 0; round < ROUNDS && !bad; round++) {
        ArenaMark mark = arena_mark(a);
        ChangeSet made[2] = {{0}}, by_steps[2] = {{0}}, both = {0}, both_by_steps = {0};
        isize doc_len = (isize)(test_rand(&seed) % 120), which;
        arena_reset(text);
        for (which = 0; which < 2 && !bad; which++) {
            TextEdit edits[EDITS];
            isize count = (isize)(test_rand(&seed) % (EDITS + 1)), pos = 0, i;
            for (i = 0; i < count; i++) {
                isize gap = (isize)(test_rand(&seed) % 3 == 0 ? test_rand(&seed) % 12 : 0);
                isize del = (isize)(test_rand(&seed) % 2 == 0 ? test_rand(&seed) % 6 : 0);
                isize ins = (isize)(test_rand(&seed) % 2 == 0 ? test_rand(&seed) % 5 : 0);
                edits[i].from = num_min(pos + gap, doc_len);
                edits[i].to = num_min(edits[i].from + del, doc_len);
                edits[i].text = (Str){(const u8 *)LETTERS + test_rand(&seed) % 20, ins};
                pos = edits[i].to;
            }
            if (changeset_from_edits(a, doc_len, edits, count, &made[which]) != CX_OK) bad = 1;
            if (!bad &&
                from_edits_by_steps(a, doc_len, edits, count, &by_steps[which]) != CX_OK) {
                bad = 2;
            }
            if (!bad && !same_steps(&made[which], &by_steps[which])) bad = 3;
            if (!bad && !is_canonical(&made[which])) bad = 4;
            doc_len = made[which].len_after;
        }
        if (!bad &&
            changeset_compose(a, (round % 2) ? text : a, &made[0], &made[1], &both) != CX_OK) {
            bad = 5;
        }
        if (!bad && compose_by_steps(a, &by_steps[0], &by_steps[1], &both_by_steps) != CX_OK) {
            bad = 6;
        }
        if (!bad && !same_steps(&both, &both_by_steps)) bad = 7;
        arena_rewind(mark);
    }
    if (bad) fprintf(stderr, "changeset against steps: %d failed in round %d\n", bad, round);
    CHECK(!bad);
}

// Applies `cs` one rope edit per step, as changeset_apply once did: the
// reference the one-pass apply is held to.
static Status apply_by_steps(const ChangeSet *cs, Rope text, Rope *out) {
    Rope current = rope_retain(text), next;
    Status st = CX_OK;
    isize pos = 0, i;
    for (i = 0; i < cs->len && st == CX_OK; i++) {
        ChangeOp op = cs->items[i];
        if (op.kind == CHANGE_RETAIN) {
            pos += op.len;
            continue;
        }
        st = op.kind == CHANGE_DELETE ? rope_delete(current, pos, pos + op.len, &next)
                                      : rope_insert(current, pos, (Str){op.text, op.len}, &next);
        if (op.kind == CHANGE_INSERT) pos += op.len;
        if (st == CX_OK) {
            rope_release(&current);
            current = next;
        }
    }
    if (st != CX_OK) rope_release(&current);
    *out = current;
    return st;
}

// Change sets of up to thousands of edits spread over a text of hundreds of
// kilobytes, short and long, applied in one pass and step by step, round
// after round on the text the last round made.
static void test_changeset_apply_one_pass(Arena *a, RopePool *pool) {
    enum { ROUNDS = 40, MAX_EDITS = 4000 };
    static const isize COUNTS[] = {1, 3, 40, 700, MAX_EDITS};
    TextEdit *edits = arena_push(a, MAX_EDITS * sizeof *edits, _Alignof(TextEdit));
    u8 *initial = arena_push(a, 300000, 1);
    u8 *fill = arena_push(a, 3010, 1);
    u64 seed = 77;
    Rope text;
    int bad = 0;
    usize round;
    isize i;

    CHECK(edits && initial && fill);
    if (!edits || !initial || !fill) return;
    for (i = 0; i < 300000; i++) initial[i] = (u8)(i % 41 == 40 ? '\n' : 'a' + i % 26);
    for (i = 0; i < 3010; i++) fill[i] = (u8)(i % 13 == 12 ? '\n' : 'A' + i % 26);
    CHECK(rope_from_str(pool, (Str){initial, 300000}, &text) == CX_OK);

    for (round = 0; round < ROUNDS && !bad; round++) {
        ArenaMark mark = arena_mark(a);
        isize wanted = COUNTS[round % ARRAY_COUNT(COUNTS)], count = 0, pos = 0;
        isize spread = text.len / wanted;
        ChangeSet cs;
        Rope one = rope_empty(pool), steps = rope_empty(pool);
        Str before = {0}, expected = {0};

        while (count < wanted && pos < text.len) {
            u64 x = test_rand(&seed);
            isize gap = (isize)(x % 8 == 0 ? test_rand(&seed) % (u64)(2 * spread + 1)
                                           : test_rand(&seed) % 50);
            isize del = (isize)(x % 5 == 0 ? test_rand(&seed) % (x % 7 == 0 ? 3000 : 20) : 0);
            isize ins = (isize)(x % 3 == 0 ? 0 : test_rand(&seed) % (x % 11 == 0 ? 3000 : 8));
            if (pos + gap > text.len) break;
            if (pos + gap + del > text.len) del = text.len - pos - gap;
            edits[count++] = (TextEdit){pos + gap, pos + gap + del, {fill + x % 7, ins}};
            pos += gap + del + 1;
        }
        if (changeset_from_edits(a, text.len, edits, count, &cs) != CX_OK) bad = 1;
        if (!bad && rope_to_str(a, text, &before) != CX_OK) bad = 2;
        if (!bad && changeset_apply(&cs, text, &one) != CX_OK) bad = 3;
        if (!bad && apply_by_steps(&cs, text, &steps) != CX_OK) bad = 4;
        if (!bad && (!rope_validate(one) || one.len != cs.len_after)) bad = 5;
        if (!bad && rope_to_str(a, steps, &expected) != CX_OK) bad = 6;
        if (!bad && !test_rope_is(a, one, expected)) bad = 7;
        if (!bad && !test_rope_is(a, text, before)) bad = 8; // the input is untouched
        rope_release(&steps);
        if (!bad && one.len > 1000) {
            rope_release(&text);
            text = one;
        } else {
            rope_release(&one);
        }
        arena_rewind(mark);
    }
    if (bad) fprintf(stderr, "one-pass apply check %d failed in round %d\n", bad, (int)round);
    CHECK(!bad);
    rope_release(&text);
}

// Each change touches its lines whole, from the start of the line where it
// begins to the end of the one where its deletion ends; a walk answers for
// several changes in one pass.
static void test_changeset_lines(Arena *a, RopePool *pool) {
    static const struct {
        isize pos;
        bool touched;
    } CASES[] = {{0, false}, {2, false}, {3, true}, {5, true}, {6, false},
                 {9, true}, {11, true}, {14, true}, {15, false}};
    ChangeSet cs = {0};
    ChangeLines walk;
    Rope r;
    usize i;
    // "ab\ncd\nef\ngh\nij\nkl": an insert on line 2, and a deletion from line 4
    // into line 5.
    CHECK(rope_from_str(pool, S("ab\ncd\nef\ngh\nij\nkl"), &r) == CX_OK);
    CHECK(changeset_retain(a, &cs, 4) == CX_OK && changeset_insert(a, &cs, S("X")) == CX_OK &&
          changeset_retain(a, &cs, 6) == CX_OK && changeset_delete(a, &cs, 3) == CX_OK &&
          changeset_retain(a, &cs, 4) == CX_OK);
    walk = changeset_lines(&cs, r);
    for (i = 0; i < ARRAY_COUNT(CASES); i++) {
        CHECK(changeset_lines_touch(&walk, CASES[i].pos) == CASES[i].touched);
    }
    rope_release(&r);
}

void test_changeset(void) {
    Arena a, text, nodes;
    RopePool pool;

    CHECK(arena_init(&a, MB(64)) == CX_OK);
    CHECK(arena_init(&text, MB(16)) == CX_OK);
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    test_changeset_basics(&a, &pool);
    test_changeset_map(&a);
    test_changeset_properties(&a, &pool);
    test_changeset_compose_typing(&a, &text, &pool);
    test_changeset_compose_large(&a, &text, &pool);
    test_changeset_against_steps(&a, &text);
    test_changeset_apply_one_pass(&a, &pool);
    test_changeset_lines(&a, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&text);
    arena_destroy(&a);
}
