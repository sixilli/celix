#include "core/column_index.h"

#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "test.h"

static const TextColumns TAB4 = {4, false};

// What random lines are made of: ASCII, a space, a tab, a wide character, one
// of ambiguous width, a letter with a combining mark, a stray combining mark,
// a control character, a woman technologist (two emoji joined by a ZWJ), a
// lone carriage return.
static const char *const PIECES[] = {
    "a",          "a",           "x = 1;", " ",    "\t",   "\xE4\xB8\xAD",
    "\xC2\xB1",   "e\xCC\x81",   "\xCC\x81", "\x01", "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB",
    "\r",
};

// The column of every byte of the line starting at `start`, as text_column_at
// gives it, into `out[p - start]`: walked a cluster at a time, with nothing
// taken as read.
static void reference(Rope r, isize start, TextColumns cols, i32 *out) {
    isize end = text_line_end(r, start), pos = start, column = 0, p;
    while (pos < end) {
        isize next = text_next_grapheme(r, pos);
        for (p = pos; p < next; p++) out[p - start] = (i32)column;
        column += text_cluster_columns(r, pos, next, column, cols);
        pos = next;
    }
    out[end - start] = (i32)column;
}

// "ab\n", a random line of at least `len` bytes ending in "a", and "\nend".
static bool random_text(Arena *a, RopePool *pool, u64 *seed, isize len, Rope *out) {
    StrBuf b;
    strbuf_init(&b, a);
    if (strbuf_append(&b, S("ab\n")) != CX_OK) return false;
    while (b.len < len) {
        const char *piece = PIECES[test_rand(seed) % ARRAY_COUNT(PIECES)];
        if (strbuf_append(&b, str_from_cstr(piece)) != CX_OK) return false;
    }
    return strbuf_append(&b, S("a\nend")) == CX_OK && rope_from_str(pool, strbuf_str(&b), out) == CX_OK;
}

// Asks `ci` the column of `n` random positions of the line starting at
// `start`, and text_column_at and text_at_column a few: the number of answers
// that differ from the reference.
static isize wrong_answers(ColumnIndex *ci, Rope r, isize start, TextColumns cols, i32 *ref,
                           u64 *seed, int n) {
    isize end = text_line_end(r, start), wrong = 0, p;
    int i;
    reference(r, start, cols, ref);
    for (i = 0; i < n; i++) {
        isize at = start + (isize)(test_rand(seed) % (u64)(end - start + 1));
        wrong += column_index_column(ci, r, at, cols) != ref[at - start];
        if (i % 16 == 0) {
            isize column = (isize)(test_rand(seed) % (u64)(ref[end - start] + 2)), want = start;
            wrong += text_column_at(r, at, cols) != ref[at - start];
            // The last cluster start (the line's end among them) not past `column`.
            for (p = start + 1; p <= end; p++) {
                if (ref[p - start] <= column && ref[p - start] != ref[p - 1 - start]) want = p;
            }
            wrong += text_at_column(r, start, column, cols) != want;
        }
    }
    return wrong;
}

void test_column_index(void) {
    static ColumnIndex ci;
    Arena scratch, nodes;
    RopePool pool;
    Rope r = {0}, edited = {0};
    u64 seed = 11;
    i32 *ref;
    int i;

    CHECK(arena_init(&scratch, MB(64)) == CX_OK);
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    ref = ARENA_ARRAY(&scratch, i32, MB(3));

    // A line long enough for the points to fill and thin out.
    CHECK(random_text(&scratch, &pool, &seed, COLUMN_INDEX_POINTS * COLUMN_INDEX_STEP + KB(100),
                      &r));
    CHECK(wrong_answers(&ci, r, 3, TAB4, ref, &seed, 300) == 0);
    CHECK(ci.step > COLUMN_INDEX_STEP);
    // Other columns, and they are not mixed up with the first.
    CHECK(wrong_answers(&ci, r, 3, (TextColumns){8, true}, ref, &seed, 100) == 0);
    rope_release(&r);

    // A shorter line edited over and over, the index told each time.
    CHECK(random_text(&scratch, &pool, &seed, 5 * COLUMN_INDEX_STEP, &r));
    CHECK(wrong_answers(&ci, r, 3, TAB4, ref, &seed, 50) == 0);
    for (i = 0; i < 100; i++) {
        isize at = 3 + (isize)(test_rand(&seed) % (u64)(text_line_end(r, 3) - 3));
        const char *piece = PIECES[test_rand(&seed) % ARRAY_COUNT(PIECES)];
        // Now and then right at a point, or just before it.
        if (i % 4 == 0 && ci.count > 1) at = ci.pos[ci.count - 1] - (i % 8 == 0 ? 0 : 1);
        while (utf8_is_continuation(rope_byte_at(r, at))) at--;
        if (rope_insert(r, at, str_from_cstr(piece), &edited) != CX_OK) break;
        rope_release(&r);
        r = edited;
        column_index_forget(&ci, at);
        CHECK(wrong_answers(&ci, r, 3, TAB4, ref, &seed, 20) == 0);
    }
    // A change before the line's start: the line has moved.
    CHECK(rope_insert(r, 0, S("\t\t"), &edited) == CX_OK);
    rope_release(&r);
    r = edited;
    column_index_forget(&ci, 0);
    CHECK(wrong_answers(&ci, r, 5, TAB4, ref, &seed, 20) == 0);
    rope_release(&r);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&scratch);
}
