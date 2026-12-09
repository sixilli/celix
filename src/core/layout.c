#include "core/layout.h"

i32 layout_init(Layout *l) {
    i32 i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) l->nodes[i] = (LayoutNode){LAYOUT_FREE, -1, -1, -1};
    l->nodes[0].kind = LAYOUT_WINDOW;
    l->root = 0;
    l->window_count = 1;
    return 0;
}

// A free node made `kind`, with no links. The caller has made sure there is
// one (see LAYOUT_NODES_MAX).
static i32 node_new(Layout *l, LayoutKind kind) {
    i32 i = 0;
    while (i < LAYOUT_NODES_MAX - 1 && l->nodes[i].kind != LAYOUT_FREE) i++;
    ASSERT(l->nodes[i].kind == LAYOUT_FREE);
    l->nodes[i] = (LayoutNode){kind, -1, -1, -1};
    return i;
}

// The child of `node`'s parent just before it, or -1 if it is the first.
static i32 previous_sibling(const Layout *l, i32 node) {
    i32 at = l->nodes[l->nodes[node].parent].first, before = -1;
    while (at != node) {
        before = at;
        at = l->nodes[at].next;
    }
    return before;
}

// Puts `with`, which is in no tree, in the place of `node`, which then is in
// none: in its parent's list of children, or as the root.
static void replace_node(Layout *l, i32 node, i32 with) {
    i32 parent = l->nodes[node].parent;
    l->nodes[with].parent = parent;
    l->nodes[with].next = l->nodes[node].next;
    if (parent < 0) {
        l->root = with;
    } else {
        i32 before = previous_sibling(l, node);
        if (before < 0) {
            l->nodes[parent].first = with;
        } else {
            l->nodes[before].next = with;
        }
    }
    l->nodes[node].parent = -1;
    l->nodes[node].next = -1;
}

Status layout_split(Layout *l, i32 window, bool side_by_side, i32 *out_window) {
    LayoutKind kind = side_by_side ? LAYOUT_ROW : LAYOUT_COLUMN;
    i32 parent = l->nodes[window].parent, added;

    ASSERT(l->nodes[window].kind == LAYOUT_WINDOW);
    *out_window = -1;
    if (l->window_count >= LAYOUT_WINDOWS_MAX) return CX_ERR_OVERFLOW;
    if (parent < 0 || l->nodes[parent].kind != kind) {
        parent = node_new(l, kind);
        replace_node(l, window, parent);
        l->nodes[parent].first = window;
        l->nodes[window].parent = parent;
    }
    added = node_new(l, LAYOUT_WINDOW);
    l->nodes[added].parent = parent;
    l->nodes[added].next = l->nodes[window].next;
    l->nodes[window].next = added;
    l->window_count++;
    *out_window = added;
    return CX_OK;
}

// The first or the last window below `node`, or `node` if it is one.
static i32 edge_window(const Layout *l, i32 node, bool last) {
    while (l->nodes[node].kind != LAYOUT_WINDOW) {
        node = l->nodes[node].first;
        while (last && l->nodes[node].next >= 0) node = l->nodes[node].next;
    }
    return node;
}

i32 layout_heir(const Layout *l, i32 window) {
    i32 before;
    ASSERT(l->nodes[window].kind == LAYOUT_WINDOW && l->nodes[window].parent >= 0);
    before = previous_sibling(l, window);
    return before >= 0 ? edge_window(l, before, true)
                       : edge_window(l, l->nodes[window].next, false);
}

void layout_close(Layout *l, i32 window) {
    i32 parent = l->nodes[window].parent, before, only;

    ASSERT(l->nodes[window].kind == LAYOUT_WINDOW && l->window_count > 1 && parent >= 0);
    before = previous_sibling(l, window);
    if (before < 0) {
        l->nodes[parent].first = l->nodes[window].next;
    } else {
        l->nodes[before].next = l->nodes[window].next;
    }
    l->nodes[window] = (LayoutNode){LAYOUT_FREE, -1, -1, -1};
    l->window_count--;

    only = l->nodes[parent].first;
    if (l->nodes[only].next >= 0) return;
    // One child left: it takes its parent's place. A row in the place of a
    // row (or a column of a column) hands its children to the one above.
    replace_node(l, parent, only);
    l->nodes[parent] = (LayoutNode){LAYOUT_FREE, -1, -1, -1};
    parent = l->nodes[only].parent;
    if (parent >= 0 && l->nodes[only].kind == l->nodes[parent].kind) {
        i32 child = l->nodes[only].first, last = -1;
        before = previous_sibling(l, only);
        for (; child >= 0; child = l->nodes[child].next) {
            l->nodes[child].parent = parent;
            last = child;
        }
        l->nodes[last].next = l->nodes[only].next;
        if (before < 0) {
            l->nodes[parent].first = l->nodes[only].first;
        } else {
            l->nodes[before].next = l->nodes[only].first;
        }
        l->nodes[only] = (LayoutNode){LAYOUT_FREE, -1, -1, -1};
    }
}

void layout_swap(Layout *l, i32 a, i32 b) {
    // Through a node out of the tree, of which there is always one spare (see
    // LAYOUT_NODES_MAX), so that it makes no difference whether the two are
    // next to each other.
    i32 spare = node_new(l, LAYOUT_WINDOW);
    ASSERT(a != b && l->nodes[a].kind == LAYOUT_WINDOW && l->nodes[b].kind == LAYOUT_WINDOW);
    replace_node(l, a, spare);
    replace_node(l, b, a);
    replace_node(l, spare, b);
    l->nodes[spare] = (LayoutNode){LAYOUT_FREE, -1, -1, -1};
}

i32 layout_next(const Layout *l, i32 window) {
    i32 node = window;
    while (l->nodes[node].parent >= 0) {
        if (l->nodes[node].next >= 0) return edge_window(l, l->nodes[node].next, false);
        node = l->nodes[node].parent;
    }
    return edge_window(l, l->root, false);
}

static bool place(const Layout *l, i32 node, LayoutRect r, i32 min_height, LayoutRect *rects) {
    bool row = l->nodes[node].kind == LAYOUT_ROW, fits = true;
    i32 count = 0, along, at, i, child;

    rects[node] = r;
    if (l->nodes[node].kind == LAYOUT_WINDOW) return r.width >= 1 && r.height >= min_height;
    for (child = l->nodes[node].first; child >= 0; child = l->nodes[child].next) count++;
    // A row gives a column to each separator.
    along = row ? r.width - (count - 1) : r.height;
    if (along < 0) along = 0;
    at = row ? r.x : r.y;
    for (i = 0, child = l->nodes[node].first; child >= 0; i++, child = l->nodes[child].next) {
        i32 size = along / count + (i < along % count ? 1 : 0);
        LayoutRect part = row ? (LayoutRect){at, r.y, size, r.height}
                              : (LayoutRect){r.x, at, r.width, size};
        if (!place(l, child, part, min_height, rects)) fits = false;
        at += size + (row ? 1 : 0);
    }
    return fits;
}

bool layout_place(const Layout *l, LayoutRect area, i32 min_height,
                  LayoutRect rects[LAYOUT_NODES_MAX]) {
    return place(l, l->root, area, min_height, rects);
}

i32 layout_neighbour(const Layout *l, const LayoutRect rects[LAYOUT_NODES_MAX], i32 window,
                     LayoutDirection direction) {
    LayoutRect r = rects[window];
    bool across = direction == LAYOUT_LEFT || direction == LAYOUT_RIGHT;
    i32 start = across ? r.y : r.x, end = across ? r.y + r.height : r.x + r.width;
    i32 best = -1, best_distance = 0, i;

    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        LayoutRect c;
        i32 from, to, distance;
        bool touches = false;
        if (i == window || l->nodes[i].kind != LAYOUT_WINDOW) continue;
        c = rects[i];
        from = across ? c.y : c.x;
        to = across ? c.y + c.height : c.x + c.width;
        switch (direction) {
        case LAYOUT_LEFT: touches = c.x + c.width + 1 == r.x; break;
        case LAYOUT_RIGHT: touches = r.x + r.width + 1 == c.x; break;
        case LAYOUT_UP: touches = c.y + c.height == r.y; break;
        case LAYOUT_DOWN: touches = r.y + r.height == c.y; break;
        }
        if (!touches || from >= end || to <= start) continue;
        // Overlapping, it either holds `start` or begins after it.
        distance = from <= start ? 0 : from - start;
        if (best < 0 || distance < best_distance) {
            best = i;
            best_distance = distance;
        }
    }
    return best;
}

i32 layout_window_at(const Layout *l, const LayoutRect rects[LAYOUT_NODES_MAX], i32 x, i32 y) {
    i32 i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        LayoutRect c;
        if (l->nodes[i].kind != LAYOUT_WINDOW) continue;
        c = rects[i];
        if (x >= c.x && x < c.x + c.width && y >= c.y && y < c.y + c.height) return i;
    }
    return -1;
}
