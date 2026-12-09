#include "core/wrap.h"

#include "test.h"

#define CJK "\xE6\x97\xA5" // wide, 3 bytes

// Where single rows break: between words when that is near the edge, at the
// cluster otherwise; a blank that does not fit starts the next row; the end
// of the line takes a column; a row always takes one cluster.
static void test_wrap_rows(RopePool *pool) {
    Rope r;
    isize next = -1;

    CHECK(rope_from_str(pool, S("aaa bbb ccc"), &r) == CX_OK);
    CHECK(!wrap_row(r, 0, 11, 20, 4, &next) && next == 11);
    CHECK(wrap_row(r, 0, 11, 9, 4, &next) && next == 8);
    CHECK(wrap_row(r, 0, 11, 7, 4, &next) && next == 7);   // the blank begins the next row
    CHECK(wrap_row(r, 0, 11, 6, 4, &next) && next == 4);   // "bb" cut back to the word
    CHECK(!wrap_row(r, 8, 11, 4, 4, &next) && next == 11);
    rope_release(&r);

    // A word longer than the reach is cut at the cluster.
    CHECK(rope_from_str(pool, S("a bcdefghijklmnop"), &r) == CX_OK);
    CHECK(wrap_row(r, 0, 17, 10, 4, &next) && next == 10);
    rope_release(&r);

    // Text that fills the row exactly leaves the end of the line to a row of
    // its own, or takes the last word along.
    CHECK(rope_from_str(pool, S("abcd\nab cd"), &r) == CX_OK);
    CHECK(wrap_row(r, 0, 4, 4, 4, &next) && next == 4);
    CHECK(!wrap_row(r, 4, 4, 4, 4, &next) && next == 4);
    CHECK(wrap_row(r, 5, 10, 5, 4, &next) && next == 8);
    rope_release(&r);

    // Too wide for its row, but a row takes it all the same.
    CHECK(rope_from_str(pool, S(CJK CJK), &r) == CX_OK);
    CHECK(wrap_row(r, 0, 6, 1, 4, &next) && next == 3);
    rope_release(&r);

    // The prefix: indentation and the mark, never more than half the width.
    CHECK(rope_from_str(pool, S("x\n  y\n\tz\n        w"), &r) == CX_OK);
    CHECK(wrap_prefix(r, 0, 20, 4) == 2);
    CHECK(wrap_prefix(r, 2, 20, 4) == 4);
    CHECK(wrap_prefix(r, 6, 20, 4) == 6);
    CHECK(wrap_prefix(r, 9, 20, 4) == 10 && wrap_prefix(r, 9, 12, 4) == 6);
    CHECK(wrap_prefix(r, 0, 3, 4) == 1 && wrap_prefix(r, 0, 1, 4) == 0);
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
    CHECK(wrap_row_start(r, 5, 10, 4) == 0 && wrap_row_start(r, 12, 10, 4) == 10);
    CHECK(wrap_row_start(r, 14, 10, 4) == 10 && wrap_row_start(r, 32, 10, 4) == 28);

    row = 0;
    CHECK(wrap_step(r, &row, 4, 10, 4) == 4 && row == 28);
    CHECK(wrap_step(r, &row, 1, 10, 4) == 0 && row == 28);
    CHECK(wrap_step(r, &row, -3, 10, 4) == -3 && row == 10);
    row = 28;
    CHECK(wrap_step(r, &row, -9, 10, 4) == -4 && row == 0);

    CHECK(wrap_count(r, 0, 30, 100, 10, 4) == 4 && wrap_count(r, 0, 30, 2, 10, 4) == 2);
    CHECK(wrap_count(r, 10, 14, 100, 10, 4) == 0);

    CHECK(wrap_at_column(r, 10, 1, 10, 4) == 10);  // in the prefix
    CHECK(wrap_at_column(r, 10, 3, 10, 4) == 11);
    CHECK(wrap_at_column(r, 10, 9, 10, 4) == 14);  // past the text of the line's last row
    CHECK(wrap_at_column(r, 0, 12, 10, 4) == 9);   // past a row that goes on

    goal = -1;
    CHECK(wrap_move(r, 2, 1, 10, 4, &goal) == 10 && goal == 2);
    CHECK(wrap_move(r, 10, 1, 10, 4, &goal) == 17);
    CHECK(wrap_move(r, 17, -2, 10, 4, &goal) == 2);
    goal = -1;
    CHECK(wrap_move(r, 30, -1, 10, 4, &goal) == 25 && goal == 7);
    goal = -1;
    CHECK(wrap_move(r, 30, 1, 10, 4, &goal) == 30); // no row below
    rope_release(&r);
}

void test_wrap(void) {
    Arena nodes;
    RopePool pool;
    CHECK(arena_init(&nodes, MB(16)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    test_wrap_rows(&pool);
    test_wrap_steps(&pool);
    arena_destroy(&nodes);
}
