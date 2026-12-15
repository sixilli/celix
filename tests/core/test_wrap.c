#include "core/wrap.h"

#include "test.h"

#define CJK "\xE6\x97\xA5" // wide, 3 bytes

static const TextColumns TAB4 = {4, false};

// Where single rows break: between words when that is near the edge, at the
// cluster otherwise; a blank that does not fit starts the next row; the end
// of the line takes a column; a row always takes one cluster.
static void test_wrap_rows(RopePool *pool) {
    Rope r;
    isize next = -1;

    CHECK(rope_from_str(pool, S("aaa bbb ccc"), &r) == CX_OK);
    CHECK(!wrap_row(r, 0, 11, 20, TAB4, NULL, &next) && next == 11);
    CHECK(wrap_row(r, 0, 11, 9, TAB4, NULL, &next) && next == 8);
    CHECK(wrap_row(r, 0, 11, 7, TAB4, NULL, &next) && next == 7); // the blank begins the next row
    CHECK(wrap_row(r, 0, 11, 6, TAB4, NULL, &next) && next == 4); // "bb" cut back to the word
    CHECK(!wrap_row(r, 8, 11, 4, TAB4, NULL, &next) && next == 11);
    rope_release(&r);

    // A word longer than the reach is cut at the cluster.
    CHECK(rope_from_str(pool, S("a bcdefghijklmnop"), &r) == CX_OK);
    CHECK(wrap_row(r, 0, 17, 10, TAB4, NULL, &next) && next == 10);
    rope_release(&r);

    // Text that fills the row exactly leaves the end of the line to a row of
    // its own, or takes the last word along.
    CHECK(rope_from_str(pool, S("abcd\nab cd"), &r) == CX_OK);
    CHECK(wrap_row(r, 0, 4, 4, TAB4, NULL, &next) && next == 4);
    CHECK(!wrap_row(r, 4, 4, 4, TAB4, NULL, &next) && next == 4);
    CHECK(wrap_row(r, 5, 10, 5, TAB4, NULL, &next) && next == 8);
    rope_release(&r);

    // Too wide for its row, but a row takes it all the same.
    CHECK(rope_from_str(pool, S(CJK CJK), &r) == CX_OK);
    CHECK(wrap_row(r, 0, 6, 1, TAB4, NULL, &next) && next == 3);
    rope_release(&r);

    // The prefix: indentation and the mark, never more than half the width.
    CHECK(rope_from_str(pool, S("x\n  y\n\tz\n        w"), &r) == CX_OK);
    CHECK(wrap_prefix(r, 0, 20, TAB4) == 2);
    CHECK(wrap_prefix(r, 2, 20, TAB4) == 4);
    CHECK(wrap_prefix(r, 6, 20, TAB4) == 6);
    CHECK(wrap_prefix(r, 9, 20, TAB4) == 10 && wrap_prefix(r, 9, 12, TAB4) == 6);
    CHECK(wrap_prefix(r, 0, 3, TAB4) == 1 && wrap_prefix(r, 0, 1, TAB4) == 0);
    rope_release(&r);
}

// Rows across lines: finding the row of a position, stepping, counting,
// the position under a screen column, and moving by rows.
static void test_wrap_steps(RopePool *pool) {
    // At width 10 the rows start at 0 and 10 ("aaaa bbbb ", "↪ cccc"), 15
    // ("xy"), 18 and 28 ("    dddddd", the indentation too deep to keep
    // whole: a prefix of 5, then "dddd").
    Rope r;
    isize row, goal;

    CHECK(rope_from_str(pool, S("aaaa bbbb cccc\nxy\n    dddddddddd"), &r) == CX_OK);
    CHECK(wrap_row_start(r, 5, -1, 10, TAB4, NULL) == 0 &&
          wrap_row_start(r, 12, -1, 10, TAB4, NULL) == 10);
    CHECK(wrap_row_start(r, 14, -1, 10, TAB4, NULL) == 10 &&
          wrap_row_start(r, 32, -1, 10, TAB4, NULL) == 28);

    row = 0;
    CHECK(wrap_step(r, &row, 4, 10, TAB4, NULL) == 4 && row == 28);
    CHECK(wrap_step(r, &row, 1, 10, TAB4, NULL) == 0 && row == 28);
    CHECK(wrap_step(r, &row, -3, 10, TAB4, NULL) == -3 && row == 10);
    row = 28;
    CHECK(wrap_step(r, &row, -9, 10, TAB4, NULL) == -4 && row == 0);

    CHECK(wrap_count(r, 0, 30, 100, 10, TAB4, NULL) == 4 &&
          wrap_count(r, 0, 30, 2, 10, TAB4, NULL) == 2);
    CHECK(wrap_count(r, 10, 14, 100, 10, TAB4, NULL) == 0);

    CHECK(wrap_at_column(r, 10, 1, 10, TAB4, NULL) == 10); // in the prefix
    CHECK(wrap_at_column(r, 10, 3, 10, TAB4, NULL) == 11);
    CHECK(wrap_at_column(r, 10, 9, 10, TAB4, NULL) == 14); // past the text of the line's last row
    CHECK(wrap_at_column(r, 0, 12, 10, TAB4, NULL) == 9);  // past a row that goes on

    goal = -1;
    CHECK(wrap_move(r, 2, 1, -1, 10, TAB4, NULL, &goal) == 10 && goal == 2);
    CHECK(wrap_move(r, 10, 1, -1, 10, TAB4, NULL, &goal) == 17);
    CHECK(wrap_move(r, 17, -2, -1, 10, TAB4, NULL, &goal) == 2);
    goal = -1;
    CHECK(wrap_move(r, 30, -1, -1, 10, TAB4, NULL, &goal) == 25 && goal == 7);
    goal = -1;
    CHECK(wrap_move(r, 30, 1, -1, 10, TAB4, NULL, &goal) == 30); // no row below
    rope_release(&r);
}

// Virtual text takes columns, goes to the next row with the character after
// it, reads as that character at any of its columns, and moves what follows
// it on, tab stops included.
static void test_wrap_virtual(RopePool *pool) {
    static const VirtualText ITEMS[] = {{3, 3, 0, S_INIT("x: ")}, {5, 2, 0, S_INIT("ab")}};
    VirtualTexts virt = {ITEMS, 1}, tab = {ITEMS + 1, 1};
    Rope r;
    isize next = -1, goal = -1;

    // "aa |x: bb" and the next line "abcdefgh".
    CHECK(rope_from_str(pool, S("aa bb\nabcdefgh"), &r) == CX_OK);
    CHECK(!wrap_row(r, 0, 5, 9, TAB4, &virt, &next) && next == 5);
    CHECK(wrap_row(r, 0, 5, 8, TAB4, &virt, &next) && next == 5);
    CHECK(wrap_row(r, 0, 5, 6, TAB4, &virt, &next) && next == 3); // the piece goes with "b"
    CHECK(wrap_row(r, 3, 5, 2, TAB4, &virt, &next) && next == 4); // too wide, a row takes it
    CHECK(wrap_at_column(r, 0, 3, 20, TAB4, &virt) == 3 &&
          wrap_at_column(r, 0, 5, 20, TAB4, &virt) == 3);
    CHECK(wrap_at_column(r, 0, 6, 20, TAB4, &virt) == 3 &&
          wrap_at_column(r, 0, 7, 20, TAB4, &virt) == 4);
    CHECK(wrap_move(r, 3, 1, -1, 20, TAB4, &virt, &goal) == 12 && goal == 6);
    goal = -1;
    CHECK(wrap_move(r, 12, -1, -1, 20, TAB4, &virt, &goal) == 3);
    rope_release(&r);

    // "a\tb" with two columns before the tab: it reaches column 4.
    CHECK(rope_from_str(pool, S("xyz\na\tb"), &r) == CX_OK);
    CHECK(wrap_at_column(r, 4, 3, 20, TAB4, &tab) == 5 &&
          wrap_at_column(r, 4, 4, 20, TAB4, &tab) == 6);
    rope_release(&r);
}

// A row start the caller already knows is gone on from, not looked for from
// the line's start, and the answers are the same with any known row start
// of the line at or before the position.
static void test_wrap_known(RopePool *pool) {
    Rope r;
    static const isize COUNTS[] = {-2, -1, 1, 2};
    isize rows[16], count = 0, row = 0, pos, k, j;

    CHECK(rope_from_str(pool, S("aaaa bbbb cccc dddd eeee ffff gggg hhhh\nxy"), &r) == CX_OK);
    do {
        rows[count++] = row;
    } while (count < 16 && wrap_step(r, &row, 1, 10, TAB4, NULL) == 1 && row < 40);
    CHECK(count > 4);
    for (pos = 0; pos <= 39; pos++) {
        isize plain_row = wrap_row_start(r, pos, -1, 10, TAB4, NULL);
        for (k = 0; k < count && rows[k] <= pos; k++) {
            CHECK(wrap_row_start(r, pos, rows[k], 10, TAB4, NULL) == plain_row);
            for (j = 0; j < 4; j++) {
                isize goal = -1, plain = wrap_move(r, pos, COUNTS[j], -1, 10, TAB4, NULL, &goal);
                goal = -1;
                CHECK(wrap_move(r, pos, COUNTS[j], rows[k], 10, TAB4, NULL, &goal) == plain);
            }
        }
    }
    // The known row start is believed: a row is found from it, not from
    // the line's start.
    CHECK(wrap_row_start(r, 5, 3, 10, TAB4, NULL) == 3);
    rope_release(&r);
}

// The row starts a WrapRows keeps give the answers of the functions that keep
// nothing, asked in any order, across lines, and after the text changed from
// where forgetting says; and finding a row up the line walks a few rows, not
// the rows before it.
static void test_wrap_rows_index(RopePool *pool) {
    enum { LEN = 3000, WIDTH = 7 };
    static u8 text[LEN + 1];
    static const char WORDS[] = "ab cd efgh i jklmno pq ";
    WrapRows w = {0};
    Rope r, edited;
    isize i, row, plain, k, walked;

    for (i = 0; i < LEN; i++) text[i] = (u8)WORDS[i % (isize)(sizeof WORDS - 1)];
    text[LEN / 2] = '\n';
    CHECK(rope_from_str(pool, (Str){text, LEN}, &r) == CX_OK);
    for (i = LEN - 1; i > LEN / 2 + 1; i -= 7) {
        CHECK(wrap_rows_start(&w, r, i, WIDTH, TAB4, NULL) ==
              wrap_row_start(r, i, -1, WIDTH, TAB4, NULL));
    }
    CHECK(w.stride > 1 && w.grid_count <= WRAP_ROWS_GRID);
    for (i = LEN / 2 + 2; i < LEN; i += 13) {
        CHECK(wrap_rows_start(&w, r, i, WIDTH, TAB4, NULL) ==
              wrap_row_start(r, i, -1, WIDTH, TAB4, NULL));
    }
    for (i = 0; i < LEN / 2; i += 29) {
        CHECK(wrap_rows_start(&w, r, i, WIDTH, TAB4, NULL) ==
              wrap_row_start(r, i, -1, WIDTH, TAB4, NULL));
    }
    for (i = 0; i < LEN; i += 211) {
        for (k = -40; k <= 3; k += 7) {
            isize a = wrap_row_start(r, i, -1, WIDTH, TAB4, NULL), b = a;
            CHECK(wrap_rows_step(&w, r, &a, k, WIDTH, TAB4, NULL) ==
                      wrap_step(r, &b, k, WIDTH, TAB4, NULL) &&
                  a == b);
        }
    }

    row = wrap_row_start(r, LEN - 1, -1, WIDTH, TAB4, NULL);
    plain = row;
    CHECK(wrap_rows_start(&w, r, row, WIDTH, TAB4, NULL) == row);
    walked = w.walked;
    for (i = 0; i < 20; i++) {
        CHECK(wrap_rows_step(&w, r, &row, -1, WIDTH, TAB4, NULL) == -1);
        CHECK(wrap_step(r, &plain, -1, WIDTH, TAB4, NULL) == -1 && row == plain);
    }
    CHECK(w.walked - walked < 200);

    text[LEN / 2 + 1000] = 'x';
    text[LEN / 2 + 1001] = ' ';
    CHECK(rope_from_str(pool, (Str){text, LEN}, &edited) == CX_OK);
    wrap_rows_forget(&w, edited, LEN / 2 + 1000);
    for (i = LEN / 2 + 1; i < LEN; i += 17) {
        CHECK(wrap_rows_start(&w, edited, i, WIDTH, TAB4, NULL) ==
              wrap_row_start(edited, i, -1, WIDTH, TAB4, NULL));
    }
    rope_release(&edited);
    rope_release(&r);
}

// A line longer than WRAP_ANCHOR_BYTES, and no other, has a row start forced
// at each multiple of that from its start, moved back to the start of the
// cluster there. The rows are the same found forward from the line's start,
// from the forced row start before a position, up from a later row, and by a
// WrapRows; and a row far into the line is found without the rows before
// the forced row start before it.
static void test_wrap_anchors(RopePool *pool) {
    enum { LEN = 3 * WRAP_ANCHOR_BYTES + 5000, WIDTH = 10, MOST = 20000 };
    static const isize ANCHORS[] = {WRAP_ANCHOR_BYTES - 1, (isize)2 * WRAP_ANCHOR_BYTES,
                                    (isize)3 * WRAP_ANCHOR_BYTES};
    static const isize STEPS[] = {-6, -1, 1, 5};
    static const Str WORDS = S_INIT("ab cd efgh i jklmno pq ");
    static u8 text[LEN];
    static isize rows[MOST];
    WrapRows w = {0};
    Rope r;
    isize count = 0, anchors = 0, next = 0, i, j, k;
    bool more = true;

    // Without indentation a first row of WIDTH holds ten of the "x", and
    // each row after it eight: one starts at 10 + 8 * 4094, six bytes
    // before WRAP_ANCHOR_BYTES.
    for (i = 0; i < LEN; i++) text[i] = 'x';
    CHECK(rope_from_str(pool, (Str){text, WRAP_ANCHOR_BYTES}, &r) == CX_OK);
    CHECK(!wrap_row(r, WRAP_ANCHOR_BYTES - 6, r.len, WIDTH - 2, TAB4, NULL, &next) &&
          next == r.len);
    rope_release(&r);
    CHECK(rope_from_str(pool, (Str){text, WRAP_ANCHOR_BYTES + 1}, &r) == CX_OK);
    CHECK(wrap_row(r, WRAP_ANCHOR_BYTES - 6, r.len, WIDTH - 2, TAB4, NULL, &next) &&
          next == WRAP_ANCHOR_BYTES);
    rope_release(&r);

    // A wide character lies across the first multiple; words follow.
    for (i = 0; i < 3; i++) text[WRAP_ANCHOR_BYTES - 1 + i] = (u8)CJK[i];
    for (i = WRAP_ANCHOR_BYTES + 2; i < LEN; i++) text[i] = WORDS.ptr[i % WORDS.len];
    CHECK(rope_from_str(pool, (Str){text, LEN}, &r) == CX_OK);
    next = 0;
    while (more && count < MOST) {
        rows[count] = next;
        more = wrap_row(r, next, LEN, count == 0 ? WIDTH : WIDTH - 2, TAB4, NULL, &next);
        count++;
    }
    CHECK(!more && count > 10000);
    for (i = 2; i + 6 < count; i++) {
        bool near = false;
        for (j = 0; j < (isize)ARRAY_COUNT(ANCHORS); j++) {
            if (rows[i] == ANCHORS[j]) anchors++;
            near = near || rows[i] == ANCHORS[j] || rows[i - 2] == ANCHORS[j];
        }
        if (!near && i % 211 != 0) continue;
        CHECK(wrap_row_start(r, rows[i + 1] - 1, -1, WIDTH, TAB4, NULL) == rows[i]);
        CHECK(wrap_rows_start(&w, r, rows[i + 1] - 1, WIDTH, TAB4, NULL) == rows[i]);
        for (k = 0; k < (isize)ARRAY_COUNT(STEPS); k++) {
            isize a = rows[i], b = rows[i];
            if (i + STEPS[k] < 0) continue;
            CHECK(wrap_step(r, &a, STEPS[k], WIDTH, TAB4, NULL) == STEPS[k] &&
                  a == rows[i + STEPS[k]]);
            CHECK(wrap_rows_step(&w, r, &b, STEPS[k], WIDTH, TAB4, NULL) == STEPS[k] && b == a);
        }
    }
    CHECK(anchors == (isize)ARRAY_COUNT(ANCHORS));
    for (i = count - 2; i > 0; i -= 977) {
        CHECK(wrap_rows_start(&w, r, rows[i], WIDTH, TAB4, NULL) == rows[i]);
    }

    w = (WrapRows){0};
    CHECK(wrap_rows_start(&w, r, LEN, WIDTH, TAB4, NULL) == rows[count - 1]);
    CHECK(w.walked < 2000);
    rope_release(&r);
}

void test_wrap(void) {
    Arena nodes;
    RopePool pool;
    CHECK(arena_init(&nodes, MB(16)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    test_wrap_rows(&pool);
    test_wrap_steps(&pool);
    test_wrap_virtual(&pool);
    test_wrap_known(&pool);
    test_wrap_rows_index(&pool);
    test_wrap_anchors(&pool);
    arena_destroy(&nodes);
}
