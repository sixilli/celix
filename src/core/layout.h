// Layout: how a rectangle of the screen is shared among windows. A tree
// whose leaves are windows and whose other nodes put their children side by
// side (a row, with a separator column between each two) or one above the
// other (a column), each child taking a share of the room by its weight
// against its siblings'; and the rectangles that come of it.
//
// Nodes are numbered, and a window keeps its number for as long as it is in
// the tree, so callers can keep what belongs to a window by that number.
#ifndef CELIX_CORE_LAYOUT_H
#define CELIX_CORE_LAYOUT_H

#include "base/base.h"

#define LAYOUT_WINDOWS_MAX 64
// Every node that is not a window has two children or more, so the tree
// never needs more than this.
enum { LAYOUT_NODES_MAX = 2 * LAYOUT_WINDOWS_MAX };

typedef enum LayoutKind {
    LAYOUT_FREE,   // not in the tree
    LAYOUT_WINDOW, // a leaf
    LAYOUT_ROW,    // children side by side, left to right
    LAYOUT_COLUMN  // children one above the other, top to bottom
} LayoutKind;

// The weight of a node that has not been resized: siblings that all have it
// share their room equally.
#define LAYOUT_WEIGHT_EVEN 1

typedef struct LayoutNode {
    LayoutKind kind;
    i32 parent; // -1 for the root
    i32 first;  // the first child of a row or a column; -1 for a window
    i32 next;   // the next child of the same parent; -1 for the last
    // Its share of its parent's room against its siblings' (1 or more), which
    // stays with its place in the tree; 0 for a free node.
    i32 weight;
} LayoutNode;

// A child never has the kind of its parent: a split in the direction of the
// row or column a window is in adds to that row or column.
typedef struct Layout {
    LayoutNode nodes[LAYOUT_NODES_MAX];
    i32 root;
    i32 window_count;
} Layout;

typedef struct LayoutRect {
    i32 x;
    i32 y;
    i32 width;
    i32 height;
} LayoutRect;

typedef enum LayoutDirection { LAYOUT_LEFT, LAYOUT_DOWN, LAYOUT_UP, LAYOUT_RIGHT } LayoutDirection;

// One window, which has everything. Returns its node.
i32 layout_init(Layout *l);

// Puts a new window beside `window`: to its right if `side_by_side`, else
// below it. Joining a row or column, it has the weight of `window`; a new
// row or column takes the place, and weight, of `window`, whose room the two
// then share equally. CX_ERR_OVERFLOW if there are LAYOUT_WINDOWS_MAX
// windows already; then `*out_window` is -1 and nothing changes.
MUST_CHECK Status layout_split(Layout *l, i32 window, bool side_by_side, i32 *out_window);

// The window to go to when `window`, not the only one, closes: the one
// nearest it in the order of layout_next, before it if there is one in the
// same row or column, else after it.
i32 layout_heir(const Layout *l, i32 window);

// Takes `window`, not the only one, out of the tree; a row or column left
// with one child gives its place to that child.
void layout_close(Layout *l, i32 window);

// Puts windows `a` and `b`, two different ones, each in the other's place in
// the tree. Each keeps its number.
void layout_swap(Layout *l, i32 a, i32 b);

// The window after `window`, left to right and top to bottom through the
// tree, going round from the last to the first.
i32 layout_next(const Layout *l, i32 window);

// Fills `rects`, by node, with the place of each node in the tree when the
// whole has `area`. Each child of a row or column has the room in proportion
// to its weight, rounded down, and what rounding leaves over goes a cell each
// to the first children. Free nodes are left as they were. True if every
// window has at least a column and `min_height` rows.
bool layout_place(const Layout *l, LayoutRect area, i32 min_height,
                  LayoutRect rects[LAYOUT_NODES_MAX]);

// Makes `window` `by` columns wider (`across`) or rows taller, or narrower or
// shorter for a negative `by`, as `rects` (from layout_place with
// `min_height`) has the screen: the change is to the nearest node from
// `window` up whose parent is a row (`across`) or a column. Room is taken
// from its siblings after it first, nearest first, then from those before,
// none going below a column and `min_height` rows for each window in it; room
// given up goes to the sibling after it, or before it for the last. The
// weights of those siblings become their sizes in cells. Goes as far as there
// is room; false if nothing changed (no such row or column, or no room).
bool layout_resize(Layout *l, const LayoutRect rects[LAYOUT_NODES_MAX], i32 window, bool across,
                   i32 by, i32 min_height);

// Gives every node LAYOUT_WEIGHT_EVEN: siblings share their room equally.
void layout_even(Layout *l);

// The window that `rects` (from layout_place) put next to `window` across
// its edge on the `direction` side, separator and all; of several, the one
// beside its first row or column, else the nearest to that. -1 for none.
i32 layout_neighbour(const Layout *l, const LayoutRect rects[LAYOUT_NODES_MAX], i32 window,
                     LayoutDirection direction);

// The window whose rectangle holds the cell (x, y), or -1.
i32 layout_window_at(const Layout *l, const LayoutRect rects[LAYOUT_NODES_MAX], i32 x, i32 y);

#endif
