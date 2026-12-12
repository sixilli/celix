#include "core/layout.h"

#include "test.h"

static bool rect_is(LayoutRect r, i32 x, i32 y, i32 width, i32 height) {
    bool ok = r.x == x && r.y == y && r.width == width && r.height == height;
    if (!ok) {
        fprintf(stderr, "  rect is %d,%d %dx%d\n", (int)r.x, (int)r.y, (int)r.width,
                (int)r.height);
    }
    return ok;
}

// Splitting side by side and below, the shares, and the separator column.
static void test_layout_split(void) {
    static Layout l;
    static LayoutRect rects[LAYOUT_NODES_MAX];
    LayoutRect area = {0, 1, 80, 23};
    i32 a = layout_init(&l), b, c, d;

    CHECK(layout_place(&l, area, 2, rects) && rect_is(rects[a], 0, 1, 80, 23));
    CHECK(layout_split(&l, a, true, &b) == CX_OK);
    CHECK(layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[a], 0, 1, 40, 23) && rect_is(rects[b], 41, 1, 39, 23));
    // A split in the row's direction joins the row, just after the window.
    CHECK(layout_split(&l, a, true, &c) == CX_OK);
    CHECK(l.nodes[c].parent == l.nodes[a].parent && l.nodes[a].next == c && l.nodes[c].next == b);
    CHECK(layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[a], 0, 1, 26, 23) && rect_is(rects[c], 27, 1, 26, 23) &&
          rect_is(rects[b], 54, 1, 26, 23));
    // Across it, a column takes the window's place.
    CHECK(layout_split(&l, c, false, &d) == CX_OK);
    CHECK(l.nodes[l.nodes[d].parent].kind == LAYOUT_COLUMN &&
          l.nodes[c].parent == l.nodes[d].parent);
    CHECK(layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[c], 27, 1, 26, 12) && rect_is(rects[d], 27, 13, 26, 11));
    CHECK(layout_next(&l, a) == c && layout_next(&l, c) == d && layout_next(&l, d) == b &&
          layout_next(&l, b) == a);

    // Too small for every window to have its rows.
    CHECK(!layout_place(&l, (LayoutRect){0, 0, 80, 3}, 2, rects));
    CHECK(!layout_place(&l, (LayoutRect){0, 0, 4, 23}, 2, rects));
}

// The heir of a closing window is the one before it, else after; a row or
// column left with one child gives way to it.
static void test_layout_close(void) {
    static Layout l;
    static LayoutRect rects[LAYOUT_NODES_MAX];
    LayoutRect area = {0, 0, 80, 24};
    i32 a = layout_init(&l), b = 0, c = 0, d, i, last = 0;

    CHECK(layout_split(&l, a, true, &b) == CX_OK && layout_split(&l, b, false, &c) == CX_OK);
    CHECK(layout_split(&l, c, true, &d) == CX_OK);
    // a | (b / (c | d)): closing b leaves c | d in the row's place, which
    // joins the outer row.
    CHECK(layout_heir(&l, b) == c);
    layout_close(&l, b);
    CHECK(l.nodes[l.root].kind == LAYOUT_ROW && l.nodes[c].parent == l.root &&
          l.nodes[d].parent == l.root && l.window_count == 3);
    CHECK(layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[a], 0, 0, 26, 24) && rect_is(rects[c], 27, 0, 26, 24) &&
          rect_is(rects[d], 54, 0, 26, 24));
    CHECK(layout_heir(&l, a) == c);
    layout_close(&l, a);
    CHECK(layout_heir(&l, d) == c);
    layout_close(&l, d);
    CHECK(l.root == c && l.window_count == 1 && l.nodes[c].parent == -1);
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (i != c) CHECK(l.nodes[i].kind == LAYOUT_FREE);
    }

    // As many windows as there may be, and no more.
    for (i = 1; i < LAYOUT_WINDOWS_MAX; i++) CHECK(layout_split(&l, c, i % 2 == 0, &last) == CX_OK);
    CHECK(layout_split(&l, c, true, &last) == CX_ERR_OVERFLOW && last == -1);
    CHECK(l.window_count == LAYOUT_WINDOWS_MAX);
}

// The window across each edge, and under a cell.
static void test_layout_neighbours(void) {
    static Layout l;
    static LayoutRect rects[LAYOUT_NODES_MAX];
    i32 a = layout_init(&l), b = 0, c = 0;

    // a | (b / c)
    CHECK(layout_split(&l, a, true, &b) == CX_OK && layout_split(&l, b, false, &c) == CX_OK);
    CHECK(layout_place(&l, (LayoutRect){0, 0, 81, 24}, 2, rects));
    CHECK(layout_neighbour(&l, rects, a, LAYOUT_RIGHT) == b);
    CHECK(layout_neighbour(&l, rects, c, LAYOUT_LEFT) == a);
    CHECK(layout_neighbour(&l, rects, b, LAYOUT_DOWN) == c);
    CHECK(layout_neighbour(&l, rects, c, LAYOUT_UP) == b);
    CHECK(layout_neighbour(&l, rects, a, LAYOUT_LEFT) == -1);
    CHECK(layout_neighbour(&l, rects, a, LAYOUT_UP) == -1);
    CHECK(layout_window_at(&l, rects, 39, 20) == a);
    CHECK(layout_window_at(&l, rects, 40, 20) == -1); // the separator
    CHECK(layout_window_at(&l, rects, 41, 20) == c);
    CHECK(layout_window_at(&l, rects, 80, 0) == b);
    CHECK(layout_window_at(&l, rects, 81, 0) == -1);
}

// Swapping two windows, apart in the tree and side by side in one column;
// the spare node used on the way is given back.
static void test_layout_swap(void) {
    static Layout l;
    static LayoutRect rects[LAYOUT_NODES_MAX];
    i32 a = layout_init(&l), b = 0, c = 0, i, used = 0;

    // a | (b / c) becomes c | (b / a), then c | (a / b).
    CHECK(layout_split(&l, a, true, &b) == CX_OK && layout_split(&l, b, false, &c) == CX_OK);
    layout_swap(&l, a, c);
    CHECK(layout_place(&l, (LayoutRect){0, 0, 81, 24}, 2, rects));
    CHECK(rect_is(rects[c], 0, 0, 40, 24) && rect_is(rects[b], 41, 0, 40, 12) &&
          rect_is(rects[a], 41, 12, 40, 12));
    layout_swap(&l, b, a);
    CHECK(layout_place(&l, (LayoutRect){0, 0, 81, 24}, 2, rects));
    CHECK(rect_is(rects[a], 41, 0, 40, 12) && rect_is(rects[b], 41, 12, 40, 12));
    CHECK(layout_next(&l, c) == a && layout_next(&l, a) == b && layout_next(&l, b) == c);
    for (i = 0; i < LAYOUT_NODES_MAX; i++) used += l.nodes[i].kind != LAYOUT_FREE;
    CHECK(used == 5 && l.window_count == 3);
}

// Growing and shrinking a window across and down: from the siblings after it
// first, never past a window's least, kept in proportion when the screen
// changes size, carried by a split and by a close, and evened out again.
static void test_layout_resize(void) {
    static Layout l;
    static LayoutRect rects[LAYOUT_NODES_MAX];
    LayoutRect area = {0, 0, 81, 24};
    i32 a = layout_init(&l), b = 0, c = 0, d = 0;

    // a | b | c
    CHECK(layout_split(&l, a, true, &b) == CX_OK && layout_split(&l, b, true, &c) == CX_OK);
    CHECK(layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[a], 0, 0, 27, 24) && rect_is(rects[b], 28, 0, 26, 24));
    CHECK(layout_resize(&l, rects, b, true, 10, 2) && layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[a], 0, 0, 27, 24) && rect_is(rects[b], 28, 0, 36, 24) &&
          rect_is(rects[c], 65, 0, 16, 24));
    // Past what c can give, a gives the rest; no further than a column each.
    CHECK(layout_resize(&l, rects, b, true, 100, 2) && layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[a], 0, 0, 1, 24) && rect_is(rects[b], 2, 0, 77, 24) &&
          rect_is(rects[c], 80, 0, 1, 24));
    CHECK(!layout_resize(&l, rects, b, true, 1, 2));
    // Shrinking gives the room to the one after, or before for the last.
    CHECK(layout_resize(&l, rects, b, true, -7, 2) && layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[b], 2, 0, 70, 24) && rect_is(rects[c], 73, 0, 8, 24));
    CHECK(layout_resize(&l, rects, c, true, -3, 2) && layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[b], 2, 0, 73, 24) && rect_is(rects[c], 76, 0, 5, 24));
    // No column to grow down in.
    CHECK(!layout_resize(&l, rects, b, false, 1, 2));
    // In proportion on a screen twice as wide.
    CHECK(layout_place(&l, (LayoutRect){0, 0, 160, 24}, 2, rects));
    CHECK(rects[a].width == 2 && rects[b].width == 146 && rects[c].width == 10);

    // Down, in a column inside the row: c / d. Across, the column grows.
    CHECK(layout_place(&l, area, 2, rects));
    CHECK(layout_split(&l, c, false, &d) == CX_OK && layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[c], 76, 0, 5, 12) && rect_is(rects[d], 76, 12, 5, 12));
    CHECK(layout_resize(&l, rects, d, false, 6, 2) && layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[c], 76, 0, 5, 6) && rect_is(rects[d], 76, 6, 5, 18));
    CHECK(layout_resize(&l, rects, d, true, 5, 2) && layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[d], 71, 6, 10, 18) && rects[b].width == 68);

    // Closing c leaves d the column's share; evened out, all are equal again.
    layout_close(&l, c);
    CHECK(layout_place(&l, area, 2, rects) && rect_is(rects[d], 71, 0, 10, 24));
    layout_even(&l);
    CHECK(layout_place(&l, area, 2, rects));
    CHECK(rect_is(rects[a], 0, 0, 27, 24) && rect_is(rects[d], 55, 0, 26, 24));
}

void test_layout(void) {
    test_layout_split();
    test_layout_close();
    test_layout_neighbours();
    test_layout_swap();
    test_layout_resize();
}
