#include "core/layout.h"

i32 layout_init(Layout *l) {
    i32 i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) l->nodes[i] = (LayoutNode){LAYOUT_FREE, -1, -1, -1, 0};
    l->nodes[0].kind = LAYOUT_WINDOW;
    l->nodes[0].weight = LAYOUT_WEIGHT_EVEN;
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
    l->nodes[i] = (LayoutNode){kind, -1, -1, -1, LAYOUT_WEIGHT_EVEN};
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
// none: in its parent's list of children, or as the root. The place's weight
// goes with it.
static void replace_node(Layout *l, i32 node, i32 with) {
    i32 parent = l->nodes[node].parent;
    l->nodes[with].parent = parent;
    l->nodes[with].next = l->nodes[node].next;
    l->nodes[with].weight = l->nodes[node].weight;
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
        l->nodes[window].weight = LAYOUT_WEIGHT_EVEN;
    }
    added = node_new(l, LAYOUT_WINDOW);
    l->nodes[added].weight = l->nodes[window].weight;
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
    l->nodes[window] = (LayoutNode){LAYOUT_FREE, -1, -1, -1, 0};
    l->window_count--;

    only = l->nodes[parent].first;
    ASSERT(only >= 0);
    if (l->nodes[only].next >= 0) return;
    // One child left: it takes its parent's place. A row in the place of a
    // row (or a column of a column) hands its children to the one above,
    // their weights scaled to share what was its own.
    replace_node(l, parent, only);
    l->nodes[parent] = (LayoutNode){LAYOUT_FREE, -1, -1, -1, 0};
    parent = l->nodes[only].parent;
    if (parent >= 0 && l->nodes[only].kind == l->nodes[parent].kind) {
        i32 child = l->nodes[only].first, last = -1;
        i64 total = 0;
        before = previous_sibling(l, only);
        for (; child >= 0; child = l->nodes[child].next) total += l->nodes[child].weight;
        ASSERT(total > 0);
        for (child = l->nodes[only].first; child >= 0; child = l->nodes[child].next) {
            i64 scaled = (i64)l->nodes[child].weight * l->nodes[only].weight / total;
            l->nodes[child].weight = scaled > 0 ? (i32)scaled : 1;
            l->nodes[child].parent = parent;
            last = child;
        }
        ASSERT(last >= 0);
        l->nodes[last].next = l->nodes[only].next;
        if (before < 0) {
            l->nodes[parent].first = l->nodes[only].first;
        } else {
            l->nodes[before].next = l->nodes[only].first;
        }
        l->nodes[only] = (LayoutNode){LAYOUT_FREE, -1, -1, -1, 0};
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
    l->nodes[spare] = (LayoutNode){LAYOUT_FREE, -1, -1, -1, 0};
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
    i32 count = 0, along, at, i, child, left;
    i64 total = 0;

    rects[node] = r;
    if (l->nodes[node].kind == LAYOUT_WINDOW) return r.width >= 1 && r.height >= min_height;
    for (child = l->nodes[node].first; child >= 0; child = l->nodes[child].next) {
        count++;
        total += l->nodes[child].weight;
    }
    // A row gives a column to each separator.
    along = row ? r.width - (count - 1) : r.height;
    if (along < 0) along = 0;
    left = along;
    for (child = l->nodes[node].first; child >= 0; child = l->nodes[child].next) {
        left -= (i32)((i64)along * l->nodes[child].weight / total);
    }
    at = row ? r.x : r.y;
    for (i = 0, child = l->nodes[node].first; child >= 0; i++, child = l->nodes[child].next) {
        i32 size = (i32)((i64)along * l->nodes[child].weight / total) + (i < left ? 1 : 0);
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

// The fewest cells across (`across`) or down that `node` can have, with a
// column and `min_height` rows for each window in it and a column for each
// separator.
static i32 min_size(const Layout *l, i32 node, bool across, i32 min_height) {
    LayoutKind kind = l->nodes[node].kind;
    bool adds = (kind == LAYOUT_ROW) == across;
    i32 size = 0, count = 0, child;
    if (kind == LAYOUT_WINDOW) return across ? 1 : min_height;
    for (child = l->nodes[node].first; child >= 0; child = l->nodes[child].next) {
        i32 least = min_size(l, child, across, min_height);
        size = adds ? size + least : (least > size ? least : size);
        count++;
    }
    return kind == LAYOUT_ROW && across ? size + count - 1 : size;
}

bool layout_resize(Layout *l, const LayoutRect rects[LAYOUT_NODES_MAX], i32 window, bool across,
                   i32 by, i32 min_height) {
    LayoutKind kind = across ? LAYOUT_ROW : LAYOUT_COLUMN;
    i32 node = window, parent = l->nodes[window].parent;
    i32 children[LAYOUT_NODES_MAX], size[LAYOUT_NODES_MAX] = {0}, least[LAYOUT_NODES_MAX] = {0};
    i32 order[LAYOUT_NODES_MAX];
    i32 count = 0, at = 0, moved = 0, i, child;

    ASSERT(l->nodes[window].kind == LAYOUT_WINDOW);
    while (parent >= 0 && l->nodes[parent].kind != kind) {
        node = parent;
        parent = l->nodes[node].parent;
    }
    if (parent < 0 || by == 0) return false;
    for (child = l->nodes[parent].first; child >= 0; child = l->nodes[child].next) {
        if (child == node) at = count;
        children[count] = child;
        size[count] = across ? rects[child].width : rects[child].height;
        least[count] = min_size(l, child, across, min_height);
        count++;
    }
    if (by > 0) {
        // The siblings after it, nearest first, then those before it.
        i32 n = 0;
        for (i = at + 1; i < count; i++) order[n++] = i;
        for (i = at - 1; i >= 0; i--) order[n++] = i;
        for (i = 0; i < n && moved < by; i++) {
            i32 spare = size[order[i]] - least[order[i]];
            i32 take = spare < by - moved ? spare : by - moved;
            if (take <= 0) continue;
            size[order[i]] -= take;
            moved += take;
        }
        size[at] += moved;
    } else {
        i32 spare = size[at] - least[at];
        moved = spare < -by ? spare : -by;
        if (moved <= 0) return false;
        ASSERT(count >= 2);
        size[at] -= moved;
        size[at + 1 < count ? at + 1 : at - 1] += moved;
    }
    if (moved <= 0) return false;
    for (i = 0; i < count; i++) l->nodes[children[i]].weight = size[i] > 0 ? size[i] : 1;
    return true;
}

void layout_even(Layout *l) {
    i32 i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (l->nodes[i].kind != LAYOUT_FREE) l->nodes[i].weight = LAYOUT_WEIGHT_EVEN;
    }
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
