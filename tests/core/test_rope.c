#include "core/rope.h"

#include "core/utf8.h"
#include "port/thread.h"

#include "test.h"

// True if the rope's text equals `expected`, read three ways: copied out
// whole, chunk by chunk, and byte by byte at a few positions.
static bool rope_equals(Arena *scratch, Rope r, Str expected) {
    ArenaMark mark = arena_mark(scratch);
    RopeIter it;
    Str flat, chunk;
    isize chunk_start, seen = 0, i;
    bool ok = r.len == expected.len;

    if (ok) ok = rope_to_str(scratch, r, &flat) == CX_OK && str_eq(flat, expected);
    if (ok) {
        rope_iter_init(&it, r, 0);
        while (rope_iter_next(&it, &chunk, &chunk_start)) {
            if (chunk_start != seen || chunk.len <= 0 || seen + chunk.len > expected.len ||
                memcmp(chunk.ptr, expected.ptr + seen, (usize)chunk.len) != 0) {
                ok = false;
                break;
            }
            seen += chunk.len;
        }
        if (seen != expected.len) ok = false;
    }
    for (i = 0; ok && i < expected.len; i += 1 + expected.len / 7) {
        if (rope_byte_at(r, i) != expected.ptr[i]) ok = false;
    }
    arena_rewind(mark);
    return ok;
}

// Line queries agree with a straightforward scan of the text.
static bool lines_agree(Rope r, Str text) {
    isize i, line = 0, checked = 0;
    isize step = 1 + text.len / 997;
    if (rope_line_count(r) != r.newlines + 1) return false;
    if (rope_line_to_byte(r, 0) != 0) return false;
    if (rope_byte_to_line(r, 0) != 0) return false;
    for (i = 0; i < text.len; i++) {
        if (i % step == 0) {
            if (rope_byte_to_line(r, i) != line) return false;
            checked++;
        }
        if (text.ptr[i] == '\n') {
            line++;
            if (rope_line_to_byte(r, line) != i + 1) return false;
        }
    }
    if (line != r.newlines) return false;
    if (rope_byte_to_line(r, text.len) != line) return false;
    if (rope_line_to_byte(r, line + 1) != text.len) return false; // past the end
    return checked > 0 || text.len == 0;
}

// Text with lines of varying length, `len` bytes long.
static Str make_text(Arena *a, isize len, u64 seed) {
    u8 *p = arena_push(a, (usize)len + 1, 1);
    isize i;
    if (!p) return (Str){0};
    for (i = 0; i < len; i++) {
        u64 x = test_rand(&seed);
        p[i] = x % 23 == 0 ? (u8)'\n' : (u8)('a' + x % 26);
    }
    return (Str){p, len};
}

static void test_rope_build(Arena *scratch, RopePool *pool) {
    static const isize SIZES[] = {0, 1, 2, 999, 1000, 1001, 2000, 2001, 39999,
                                  40000, 40001, 123457, 1600000, 1700001};
    usize i;
    for (i = 0; i < ARRAY_COUNT(SIZES); i++) {
        ArenaMark mark = arena_mark(scratch);
        Str text = make_text(scratch, SIZES[i], (u64)i + 1);
        Rope r;
        CHECK(rope_from_str(pool, text, &r) == CX_OK);
        CHECK(rope_validate(r));
        CHECK(rope_equals(scratch, r, text));
        CHECK(lines_agree(r, text));
        rope_release(&r);
        CHECK(rope_pool_live_nodes(pool) == 0);
        arena_rewind(mark);
    }
}

// The builder gives the same result however the input is cut into pieces.
static void test_rope_builder_pieces(Arena *scratch, RopePool *pool) {
    static const isize PIECES[] = {1, 7, 999, 1000, 1001, 4096, 70000};
    Str text = make_text(scratch, 150000, 99);
    usize i;
    for (i = 0; i < ARRAY_COUNT(PIECES); i++) {
        RopeBuilder b;
        Rope r;
        isize at = 0;
        Status st = CX_OK;
        rope_builder_init(&b, pool);
        while (at < text.len && st == CX_OK) {
            isize n = text.len - at < PIECES[i] ? text.len - at : PIECES[i];
            st = rope_builder_append(&b, (Str){text.ptr + at, n});
            at += n;
        }
        CHECK(st == CX_OK);
        CHECK(rope_builder_finish(&b, &r) == CX_OK);
        CHECK(rope_validate(r));
        CHECK(rope_equals(scratch, r, text));
        rope_release(&r);
        CHECK(rope_pool_live_nodes(pool) == 0);
    }
}

// Random inserts and deletes, checked against a plain byte buffer.
static void test_rope_random_edits(Arena *scratch, RopePool *pool) {
    enum { OPS = 6000, MODEL_CAP = 1 << 20 };
    u8 *model = arena_push(scratch, MODEL_CAP, 1);
    isize model_len = 0;
    u64 seed = 12345;
    Rope r = rope_empty(pool);
    u8 ins[3000];
    int op, bad = 0;

    CHECK(model != NULL);
    if (!model) return;

    for (op = 0; op < OPS && !bad; op++) {
        Rope next;
        u64 x = test_rand(&seed);
        bool insert = model_len < 200 || x % 100 < 62;
        if (insert) {
            // Mostly small inserts, as typing produces; sometimes a paste.
            isize n = x % 50 == 0 ? (isize)(test_rand(&seed) % sizeof ins) + 1
                                  : (isize)(test_rand(&seed) % 12) + 1;
            isize at = (isize)(test_rand(&seed) % (u64)(model_len + 1));
            isize i;
            if (model_len + n > MODEL_CAP) continue;
            for (i = 0; i < n; i++) {
                u64 c = test_rand(&seed);
                ins[i] = c % 17 == 0 ? (u8)'\n' : (u8)('A' + c % 26);
            }
            memmove(model + at + n, model + at, (usize)(model_len - at));
            memcpy(model + at, ins, (usize)n);
            model_len += n;
            if (rope_insert(r, at, (Str){ins, n}, &next) != CX_OK) bad = 1;
        } else {
            isize start = (isize)(test_rand(&seed) % (u64)model_len);
            isize max = model_len - start;
            isize n = x % 40 == 0 ? (isize)(test_rand(&seed) % 5000) : (isize)(test_rand(&seed) % 10);
            if (n > max) n = max;
            memmove(model + start, model + start + n, (usize)(model_len - start - n));
            model_len -= n;
            if (rope_delete(r, start, start + n, &next) != CX_OK) bad = 1;
        }
        if (bad) break;
        rope_release(&r);
        r = next;
        if (r.len != model_len) bad = 1;
        if (op % 200 == 0 || op == OPS - 1) {
            Str expected = {model, model_len};
            if (!rope_validate(r) || !rope_equals(scratch, r, expected) ||
                !lines_agree(r, expected)) {
                bad = 1;
            }
        }
    }
    CHECK(!bad);
    CHECK(model_len > 1000); // the test really did build something up
    rope_release(&r);
    CHECK(rope_pool_live_nodes(pool) == 0);
}

// Old versions are unaffected by edits, and survive until released.
static void test_rope_persistence(Arena *scratch, RopePool *pool) {
    Str text = make_text(scratch, 50000, 7);
    Rope v1, v2, v3, snapshot;

    CHECK(rope_from_str(pool, text, &v1) == CX_OK);
    snapshot = rope_retain(v1);

    CHECK(rope_insert(v1, 25000, S("<<inserted>>"), &v2) == CX_OK);
    CHECK(rope_delete(v2, 100, 40000, &v3) == CX_OK);

    CHECK(rope_equals(scratch, v1, text));
    CHECK(v2.len == text.len + 12);
    CHECK(v3.len == v2.len - 39900);
    CHECK(rope_validate(v1) && rope_validate(v2) && rope_validate(v3));

    // Dropping the original leaves the snapshot and later versions intact.
    rope_release(&v1);
    CHECK(v1.root == NULL && v1.len == 0);
    CHECK(rope_equals(scratch, snapshot, text));
    CHECK(rope_validate(v2) && rope_validate(v3));
    CHECK(rope_byte_at(v2, 25000) == '<');

    rope_release(&v3);
    rope_release(&v2);
    CHECK(rope_equals(scratch, snapshot, text));
    rope_release(&snapshot);
    CHECK(rope_pool_live_nodes(pool) == 0);
}

// Slices of random ranges hold their bytes and share the nodes inside them;
// joining two slices back together gives the text they came from.
static void test_rope_slice_concat(Arena *scratch, RopePool *pool) {
    Str text = make_text(scratch, 1600000, 31);
    Rope r, left = {0}, right = {0}, whole = {0}, middle;
    u64 seed = 4242;
    isize live;
    int i, bad = 0;

    CHECK(rope_from_str(pool, text, &r) == CX_OK);
    for (i = 0; i < 300 && !bad; i++) {
        isize from = (isize)(test_rand(&seed) % (u64)(text.len + 1));
        isize to = from + (isize)(test_rand(&seed) % (u64)((i % 3) ? 5000 : text.len - from + 1));
        if (to > text.len) to = text.len;
        if (rope_slice(r, 0, from, &left) != CX_OK) bad = 1;
        if (!bad && rope_slice(r, from, to, &right) != CX_OK) bad = 2;
        if (!bad && rope_concat(left, right, &whole) != CX_OK) bad = 3;
        if (!bad && (!rope_validate(left) || !rope_validate(right) || !rope_validate(whole))) {
            bad = 4;
        }
        if (!bad && (!rope_equals(scratch, right, (Str){text.ptr + from, to - from}) ||
                     !rope_equals(scratch, whole, (Str){text.ptr, to}))) {
            bad = 5;
        }
        if (!bad && i % 50 == 0 && !lines_agree(whole, (Str){text.ptr, to})) bad = 6;
        rope_release(&left);
        rope_release(&right);
        rope_release(&whole);
    }
    CHECK(!bad);

    // Over 1600 leaves lie inside; only the ends and the seams are new.
    live = rope_pool_live_nodes(pool);
    CHECK(rope_slice(r, 1000, text.len - 1000, &middle) == CX_OK);
    CHECK(rope_pool_live_nodes(pool) - live < 40);
    rope_release(&middle);

    CHECK(rope_slice(r, 5, 4, &middle) == CX_ERR_INVALID_ARG && middle.root == NULL);
    CHECK(rope_slice(r, 0, text.len + 1, &middle) == CX_ERR_INVALID_ARG);
    rope_release(&r);
    CHECK(rope_pool_live_nodes(pool) == 0);
}

// Stretches of ropes appended in order, as a change set's are (the builder
// resuming its last descent), give the text the same bytes appended as
// strings give. The stretches go forward through a rope made of one text
// twice (every node shared within it), small and large, sometimes with
// typed text between, sometimes from another rope.
static void test_rope_builder_stretches(Arena *scratch, RopePool *pool) {
    Str text = make_text(scratch, 400000, 17), other_text = make_text(scratch, 30000, 18);
    Rope half, doubled, other;
    u64 seed = 777;
    int round, bad = 0;

    CHECK(rope_from_str(pool, text, &half) == CX_OK);
    CHECK(rope_concat(half, half, &doubled) == CX_OK);
    CHECK(rope_from_str(pool, other_text, &other) == CX_OK);
    for (round = 0; round < 40 && !bad; round++) {
        ArenaMark mark = arena_mark(scratch);
        RopeBuilder fast, slow;
        Rope got = {0}, want = {0};
        isize at = (isize)(test_rand(&seed) % 3000);
        rope_builder_init(&fast, pool);
        rope_builder_init(&slow, pool);
        while (at < doubled.len && !bad) {
            u64 x = test_rand(&seed);
            isize len = round % 4 == 0 ? (isize)(x % 9000) : (isize)(x % 40);
            isize to = at + len < doubled.len ? at + len : doubled.len;
            Str piece;
            if (rope_copy_str(scratch, doubled, at, to, &piece) != CX_OK ||
                rope_builder_append_rope(&fast, doubled, at, to) != CX_OK ||
                rope_builder_append(&slow, piece) != CX_OK) {
                bad = 1;
            }
            if (!bad && x % 7 == 0 && rope_builder_append(&fast, S("y")) != CX_OK) bad = 2;
            if (!bad && x % 7 == 0 && rope_builder_append(&slow, S("y")) != CX_OK) bad = 3;
            if (!bad && x % 97 == 0) {
                isize from = (isize)(x % (u64)(other.len - 100));
                if (rope_builder_append_rope(&fast, other, from, from + 100) != CX_OK ||
                    rope_builder_append(&slow, (Str){other_text.ptr + from, 100}) != CX_OK) {
                    bad = 4;
                }
            }
            at = to + (isize)(test_rand(&seed) % 5);
        }
        if (rope_builder_finish(&fast, &got) != CX_OK) bad = 5;
        if (rope_builder_finish(&slow, &want) != CX_OK) bad = 5;
        if (!bad && (!rope_validate(got) || got.len != want.len)) bad = 6;
        if (!bad) {
            Str expected;
            if (rope_to_str(scratch, want, &expected) != CX_OK) bad = 7;
            if (!bad && !rope_equals(scratch, got, expected)) bad = 7;
        }
        rope_release(&got);
        rope_release(&want);
        arena_rewind(mark);
    }
    CHECK(!bad);
    rope_release(&half);
    rope_release(&doubled);
    rope_release(&other);
    CHECK(rope_pool_live_nodes(pool) == 0);
}

// A leaf is changed in place only when nothing but the rope reaches it, and
// a version someone holds never changes.
static void test_rope_in_place(Arena *scratch, RopePool *pool) {
    Str text = make_text(scratch, 50000, 3);
    Str put = S("a\nb");
    u8 *model = arena_push(scratch, 60000, 1);
    Rope r, snapshot, next;
    isize live;

    CHECK(model != NULL);
    if (!model) return;
    memcpy(model, text.ptr, (usize)text.len);
    CHECK(rope_from_str(pool, text, &r) == CX_OK);

    snapshot = rope_retain(r);
    CHECK(!rope_can_replace_in_place(r, 100, 105, 3));
    rope_release(&snapshot);
    CHECK(rope_can_replace_in_place(r, 100, 105, 3));
    CHECK(!rope_can_replace_in_place(r, 100, 105, 2000)); // more than a leaf holds
    CHECK(!rope_can_replace_in_place(r, 100, 5000, 0));   // more than one leaf

    live = rope_pool_live_nodes(pool);
    rope_replace_in_place(&r, 100, 105, put);
    memmove(model + 103, model + 105, (usize)(text.len - 105));
    memcpy(model + 100, put.ptr, (usize)put.len);
    CHECK(rope_pool_live_nodes(pool) == live);
    CHECK(rope_validate(r) && rope_equals(scratch, r, (Str){model, text.len - 2}));
    CHECK(lines_agree(r, (Str){model, text.len - 2}));

    // After a copying edit the new leaf is the rope's own, and the rest is
    // still shared with the version kept.
    snapshot = rope_retain(r);
    CHECK(rope_insert(r, 20000, S("xy"), &next) == CX_OK);
    CHECK(rope_can_replace_in_place(next, 20001, 20001, 1));
    CHECK(!rope_can_replace_in_place(next, 40000, 40000, 1));
    rope_replace_in_place(&next, 20001, 20001, S("z"));
    CHECK(rope_validate(next) && rope_byte_at(next, 20001) == 'z' && next.len == r.len + 3);
    CHECK(rope_equals(scratch, snapshot, (Str){model, text.len - 2}));

    rope_release(&next);
    rope_release(&snapshot);

    // Text that is a view of the leaf being changed is read before it moves.
    {
        RopeIter it;
        Str chunk = {0};
        isize chunk_start = 0;
        u8 was[2];
        rope_iter_init(&it, r, 100);
        CHECK(rope_iter_next(&it, &chunk, &chunk_start) && chunk.len >= 4);
        CHECK(rope_can_replace_in_place(r, 100, 100, 2));
        memcpy(was, chunk.ptr + 2, 2);
        rope_replace_in_place(&r, 100, 100, (Str){chunk.ptr + 2, 2});
        CHECK(rope_validate(r) && rope_byte_at(r, 100) == was[0] && rope_byte_at(r, 101) == was[1] &&
              rope_byte_at(r, 104) == was[0] && rope_byte_at(r, 105) == was[1]);
    }
    rope_release(&r);
    CHECK(rope_pool_live_nodes(pool) == 0);
}

static void test_rope_edges(Arena *scratch, RopePool *pool) {
    Rope empty = rope_empty(pool), a, b, c;
    RopeIter it;
    Str chunk;
    isize start;

    CHECK(rope_validate(empty));
    CHECK(empty.len == 0 && rope_line_count(empty) == 1);
    CHECK(rope_byte_to_line(empty, 0) == 0);
    CHECK(rope_line_to_byte(empty, 0) == 0 && rope_line_to_byte(empty, 5) == 0);
    rope_iter_init(&it, empty, 0);
    CHECK(!rope_iter_next(&it, &chunk, &start));

    // Inserting into, and deleting down to, nothing.
    CHECK(rope_insert(empty, 0, S("hello\nworld"), &a) == CX_OK);
    CHECK(rope_equals(scratch, a, S("hello\nworld")));
    CHECK(rope_line_count(a) == 2);
    CHECK(rope_line_to_byte(a, 1) == 6 && rope_byte_to_line(a, 6) == 1);
    CHECK(rope_byte_to_line(a, 5) == 0);
    CHECK(rope_copy_str(scratch, a, 3, 8, &chunk) == CX_OK && str_eq(chunk, S("lo\nwo")));
    CHECK(rope_copy_str(scratch, a, 4, 4, &chunk) == CX_OK && chunk.len == 0);
    CHECK(rope_delete(a, 0, a.len, &b) == CX_OK);
    CHECK(b.len == 0 && b.root == NULL && rope_validate(b));

    // No-op edits return the same text.
    CHECK(rope_insert(a, 3, S(""), &c) == CX_OK);
    CHECK(rope_equals(scratch, c, S("hello\nworld")));
    rope_release(&c);
    CHECK(rope_delete(a, 4, 4, &c) == CX_OK);
    CHECK(rope_equals(scratch, c, S("hello\nworld")));
    rope_release(&c);

    // Ends and middle.
    CHECK(rope_insert(a, 0, S(">"), &c) == CX_OK);
    CHECK(rope_equals(scratch, c, S(">hello\nworld")));
    rope_release(&c);
    CHECK(rope_insert(a, a.len, S("!"), &c) == CX_OK);
    CHECK(rope_equals(scratch, c, S("hello\nworld!")));
    rope_release(&c);
    CHECK(rope_delete(a, 5, 6, &c) == CX_OK);
    CHECK(rope_equals(scratch, c, S("helloworld")) && c.newlines == 0);
    rope_release(&c);

    // Out-of-range positions are reported, not asserted.
    CHECK(rope_insert(a, -1, S("x"), &c) == CX_ERR_INVALID_ARG && c.root == NULL);
    CHECK(rope_insert(a, a.len + 1, S("x"), &c) == CX_ERR_INVALID_ARG);
    CHECK(rope_delete(a, 3, 2, &c) == CX_ERR_INVALID_ARG);
    CHECK(rope_delete(a, 0, a.len + 1, &c) == CX_ERR_INVALID_ARG);

    // Iterating from the middle and from the end.
    rope_iter_init(&it, a, 6);
    CHECK(rope_iter_next(&it, &chunk, &start) && start == 6 && str_eq(chunk, S("world")));
    CHECK(!rope_iter_next(&it, &chunk, &start));
    rope_iter_init(&it, a, a.len);
    CHECK(!rope_iter_next(&it, &chunk, &start));

    rope_release(&a);
    rope_release(&b);
    CHECK(rope_pool_live_nodes(pool) == 0);
}

// The nearest code-point boundary at or before `at` (clamped to the text).
static isize boundary_at_or_before(Rope r, isize at) {
    if (at > r.len) at = r.len;
    while (at > 0 && at < r.len && utf8_is_continuation(rope_byte_at(r, at))) at--;
    return at;
}

// Leaves never start inside a code point when edits are at boundaries.
static void test_rope_utf8_boundaries(Arena *scratch, RopePool *pool) {
    // 1-, 2-, 3- and 4-byte characters, so leaf boundaries land everywhere.
    Str unit = S("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"); // 10 bytes, 4 code points
    ArenaMark mark = arena_mark(scratch);
    Rope r = rope_empty(pool), next;
    RopeIter it;
    Str chunk;
    isize start;
    int i, ok = 1, split = 0;
    u64 seed = 777;
    u8 *big = arena_push(scratch, 300000, 1);

    CHECK(big != NULL);
    if (!big) return;

    // Bulk build.
    for (i = 0; i < 30000; i++) memcpy(big + (isize)i * 10, unit.ptr, 10);
    CHECK(rope_from_str(pool, (Str){big, 300000}, &r) == CX_OK);
    rope_iter_init(&it, r, 0);
    while (rope_iter_next(&it, &chunk, &start)) {
        if (utf8_is_continuation(chunk.ptr[0])) split = 1;
        if (!utf8_is_valid(chunk)) split = 1;
    }
    CHECK(!split);

    // Many edits at code-point boundaries scattered through the text.
    for (i = 0; i < 3000 && ok; i++) {
        isize at = boundary_at_or_before(r, (isize)(test_rand(&seed) % (u64)(r.len + 1)));
        if (i % 3 == 2) {
            isize end = boundary_at_or_before(r, at + (isize)(test_rand(&seed) % 40));
            if (rope_delete(r, at, end, &next) != CX_OK) ok = 0;
        } else {
            Str piece = (i % 2) ? unit : S("\xF0\x9F\x98\x80" "x\xC3\xA9");
            if (rope_insert(r, at, piece, &next) != CX_OK) ok = 0;
        }
        if (ok) {
            rope_release(&r);
            r = next;
        }
    }
    CHECK(ok);
    CHECK(rope_validate(r));
    rope_iter_init(&it, r, 0);
    while (rope_iter_next(&it, &chunk, &start)) {
        if (!utf8_is_valid(chunk)) split = 1;
    }
    CHECK(!split);

    rope_release(&r);
    CHECK(rope_pool_live_nodes(pool) == 0);
    arena_rewind(mark);
}

// Running out of memory fails cleanly and leaks nothing.
static void test_rope_oom(Arena *scratch) {
    Arena small;
    RopePool pool;
    Str text = make_text(scratch, 400000, 5);
    Rope r, r2;
    isize live;

    CHECK(arena_init(&small, KB(128)) == CX_OK); // room for about 128 nodes
    rope_pool_init(&pool, &small);

    CHECK(rope_from_str(&pool, text, &r) == CX_ERR_OOM);
    CHECK(r.root == NULL && r.len == 0);
    CHECK(rope_pool_live_nodes(&pool) == 0);

    // A rope that fits, then edits until the pool is exhausted. The freed
    // nodes from the failed build are reused here.
    CHECK(rope_from_str(&pool, (Str){text.ptr, 60000}, &r) == CX_OK);
    live = rope_pool_live_nodes(&pool);
    CHECK(rope_insert(r, 30000, (Str){text.ptr, 100000}, &r2) == CX_ERR_OOM);
    CHECK(r2.root == NULL);
    CHECK(rope_pool_live_nodes(&pool) == live);
    CHECK(rope_validate(r));
    CHECK(rope_equals(scratch, r, (Str){text.ptr, 60000}));

    rope_release(&r);
    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&small);
}

// Snapshots read on other threads while the main thread keeps editing.
enum { ROPE_READERS = 4 };

typedef struct RopeReader {
    Thread thread;
    Rope snapshot;
    u64 expected_sum;
    isize expected_len;
    bool ok;
} RopeReader;

static u64 rope_checksum(Rope r, isize *out_len) {
    RopeIter it;
    Str chunk;
    isize start, i, len = 0;
    u64 sum = 0;
    rope_iter_init(&it, r, 0);
    while (rope_iter_next(&it, &chunk, &start)) {
        for (i = 0; i < chunk.len; i++) sum = sum * 31 + chunk.ptr[i];
        len += chunk.len;
    }
    *out_len = len;
    return sum;
}

static void rope_reader(void *arg) {
    RopeReader *reader = arg;
    int round;
    reader->ok = true;
    for (round = 0; round < 20; round++) {
        isize len;
        if (rope_checksum(reader->snapshot, &len) != reader->expected_sum ||
            len != reader->expected_len) {
            reader->ok = false;
        }
    }
    // The last reference to this version may well be dropped here, on a
    // thread other than the one that created it.
    rope_release(&reader->snapshot);
}

static void test_rope_threads(Arena *scratch, RopePool *pool) {
    Str text = make_text(scratch, 400000, 21);
    RopeReader readers[ROPE_READERS];
    Rope r, next;
    int i, started = 0, ok = 1, in_place = 0;

    CHECK(rope_from_str(pool, text, &r) == CX_OK);
    for (i = 0; i < ROPE_READERS; i++) {
        readers[i].snapshot = rope_retain(r);
        readers[i].expected_sum = rope_checksum(r, &readers[i].expected_len);
        if (thread_start(&readers[i].thread, rope_reader, &readers[i]) != CX_OK) {
            rope_release(&readers[i].snapshot);
            break;
        }
        started++;
        // Each reader gets a different version.
        if (rope_insert(r, (isize)i * 1000, S("edit between snapshots\n"), &next) != CX_OK) ok = 0;
        if (ok) {
            rope_release(&r);
            r = next;
        }
    }
    CHECK(started == ROPE_READERS);
    // Edits in place where nothing else reaches the leaf, which, as readers
    // let go, includes nodes they were reading.
    for (i = 0; i < 3000 && ok; i++) {
        isize at = (isize)i * 131 % r.len;
        isize end = at + (r.len - at > 5 ? 5 : 0);
        Status st;
        if (i % 4 == 3 && rope_can_replace_in_place(r, at, at, 3)) {
            rope_replace_in_place(&r, at, at, S("uvw"));
            in_place++;
            continue;
        }
        st = (i % 2) ? rope_delete(r, at, end, &next) : rope_insert(r, at, S("xyz"), &next);
        if (st != CX_OK) ok = 0;
        if (ok) {
            rope_release(&r);
            r = next;
        }
    }
    CHECK(ok);
    CHECK(in_place > 0);
    for (i = 0; i < started; i++) thread_join(&readers[i].thread);
    for (i = 0; i < started; i++) CHECK(readers[i].ok);
    CHECK(rope_validate(r));
    rope_release(&r);
    CHECK(rope_pool_live_nodes(pool) == 0);
}

void test_rope(void) {
    Arena scratch, nodes;
    RopePool pool;

    CHECK(arena_init(&scratch, MB(64)) == CX_OK);
    CHECK(arena_init(&nodes, MB(256)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    test_rope_edges(&scratch, &pool);
    test_rope_build(&scratch, &pool);
    test_rope_builder_pieces(&scratch, &pool);
    test_rope_builder_stretches(&scratch, &pool);
    test_rope_random_edits(&scratch, &pool);
    test_rope_persistence(&scratch, &pool);
    test_rope_slice_concat(&scratch, &pool);
    test_rope_in_place(&scratch, &pool);
    test_rope_utf8_boundaries(&scratch, &pool);
    test_rope_oom(&scratch);
    test_rope_threads(&scratch, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&scratch);
}
