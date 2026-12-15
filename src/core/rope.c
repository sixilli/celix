#include "core/rope.h"

#include "base/atomic.h"
#include "core/utf8.h"

// ---------------------------------------------------------------------------
// Nodes
//
// A node is a leaf (height 0, holding text) or an internal node (holding
// children that all have height - 1). Nodes are never modified once another
// node or rope refers to them, but by rope_replace_in_place, which changes
// only nodes held once (see rope.h). Every function below that returns a node
// returns an owned reference; node parameters are borrowed unless stated.
// ---------------------------------------------------------------------------

#define ROPE_HEADER_SIZE 24
#define ROPE_LEAF_CAP (ROPE_NODE_SIZE - ROPE_HEADER_SIZE)
#define ROPE_LEAF_MIN (ROPE_LEAF_CAP / 2)
#define ROPE_MAX_CHILDREN 40
#define ROPE_MIN_CHILDREN (ROPE_MAX_CHILDREN / 2)

struct RopeNode {
    AtomicI32 refs;
    u16 height;
    u16 count;      // leaf: bytes of text; internal: number of children
    usize bytes;    // in the whole subtree
    usize newlines; // in the whole subtree
    union {
        u8 text[ROPE_LEAF_CAP];
        struct {
            RopeNode *child[ROPE_MAX_CHILDREN];
            // Copies of each child's totals, so that descending the tree
            // reads one node per level instead of one per child.
            usize bytes[ROPE_MAX_CHILDREN];
            usize newlines[ROPE_MAX_CHILDREN];
        } in;
    } u;
};

_Static_assert(sizeof(RopeNode) <= ROPE_NODE_SIZE, "RopeNode must fit in a pool block");
_Static_assert(offsetof(RopeNode, u) == ROPE_HEADER_SIZE, "ROPE_HEADER_SIZE is out of date");
_Static_assert(ROPE_LEAF_CAP <= UINT16_MAX, "leaf length must fit in `count`");

static usize count_newlines(const u8 *p, usize n) {
    const u8 *end = p + n;
    usize count = 0;
    while (p < end) {
        p = memchr(p, '\n', (usize)(end - p));
        if (!p) break;
        count++;
        p++;
    }
    return count;
}

static RopeNode *node_alloc(RopePool *p, u16 height) {
    RopeNode *n = sync_pool_alloc(&p->nodes);
    if (!n) return NULL;
    atomic_i32_store(&n->refs, 1);
    n->height = height;
    n->count = 0;
    n->bytes = 0;
    n->newlines = 0;
    return n;
}

static RopeNode *node_retain(RopeNode *n) {
    if (n) (void)atomic_i32_inc(&n->refs);
    return n;
}

static void node_release(RopePool *p, RopeNode *n) {
    u16 i;
    if (!n) return;
    if (atomic_i32_dec(&n->refs) != 0) return;
    // Recursion depth is the height of the tree.
    if (n->height > 0) {
        for (i = 0; i < n->count; i++) node_release(p, n->u.in.child[i]);
    }
    sync_pool_free(&p->nodes, n);
}

// A leaf holding `a` followed by `b`. Requires 0 < an + bn <= ROPE_LEAF_CAP.
static RopeNode *leaf_new(RopePool *p, const u8 *a, usize an, const u8 *b, usize bn) {
    RopeNode *n;
    ASSERT(an + bn > 0 && an + bn <= ROPE_LEAF_CAP);
    n = node_alloc(p, 0);
    if (!n) return NULL;
    if (an > 0) memcpy(n->u.text, a, an);
    if (bn > 0) memcpy(n->u.text + an, b, bn);
    n->count = (u16)(an + bn);
    n->bytes = an + bn;
    n->newlines = count_newlines(n->u.text, an + bn);
    return n;
}

// Appends a child to an internal node that nothing else refers to yet.
// Takes over the caller's reference to `child`.
static void internal_push(RopeNode *n, RopeNode *child) {
    ASSERT(n->count < ROPE_MAX_CHILDREN && child->height + 1 == n->height);
    n->u.in.child[n->count] = child;
    n->u.in.bytes[n->count] = child->bytes;
    n->u.in.newlines[n->count] = child->newlines;
    n->count++;
    n->bytes += child->bytes;
    n->newlines += child->newlines;
}

// An internal node over `kids`, which it retains.
// Requires 1 <= count <= ROPE_MAX_CHILDREN.
static RopeNode *internal_new(RopePool *p, u16 height, RopeNode *const *kids, usize count) {
    RopeNode *n;
    usize i;
    ASSERT(count >= 1 && count <= ROPE_MAX_CHILDREN);
    n = node_alloc(p, height);
    if (!n) return NULL;
    for (i = 0; i < count; i++) internal_push(n, node_retain(kids[i]));
    return n;
}

// One node of `height` over `kids` if they fit, otherwise two nodes of
// `height` under a new parent. Requires 2 <= count <= 2 * ROPE_MAX_CHILDREN.
static Status internal_from_kids(RopePool *p, u16 height, RopeNode *const *kids, usize count,
                                 RopeNode **out) {
    RopeNode *halves[2] = {NULL, NULL};
    usize half = count / 2;

    *out = NULL;
    ASSERT(count >= 2 && count <= (isize)2 * ROPE_MAX_CHILDREN);
    if (count <= ROPE_MAX_CHILDREN) {
        *out = internal_new(p, height, kids, count);
        return *out ? CX_OK : CX_ERR_OOM;
    }
    halves[0] = internal_new(p, height, kids, half);
    halves[1] = internal_new(p, height, kids + half, count - half);
    if (halves[0] && halves[1]) *out = internal_new(p, (u16)(height + 1), halves, 2);
    node_release(p, halves[0]);
    node_release(p, halves[1]);
    return *out ? CX_OK : CX_ERR_OOM;
}

// ---------------------------------------------------------------------------
// Concatenation
// ---------------------------------------------------------------------------

// Where to cut `buf` near `want` without splitting a code point: backs off
// over at most three continuation bytes. If that finds no boundary the text
// is not valid UTF-8 there, and any cut is as good as another.
static usize codepoint_cut(const u8 *buf, usize want) {
    usize cut = want;
    int steps;
    for (steps = 0; steps < UTF8_MAX_BYTES - 1 && cut > 0; steps++) {
        if (!utf8_is_continuation(buf[cut])) return cut;
        cut--;
    }
    return utf8_is_continuation(buf[cut]) ? want : cut;
}

static Status leaves_concat(RopePool *p, RopeNode *a, RopeNode *b, RopeNode **out) {
    usize total = (usize)a->count + b->count;
    RopeNode *pair[2] = {NULL, NULL};
    u8 buf[2 * ROPE_LEAF_CAP];
    usize cut;

    *out = NULL;
    if (total <= ROPE_LEAF_CAP) {
        *out = leaf_new(p, a->u.text, a->count, b->u.text, b->count);
        return *out ? CX_OK : CX_ERR_OOM;
    }
    if (a->count >= ROPE_LEAF_MIN && b->count >= ROPE_LEAF_MIN) {
        pair[0] = a;
        pair[1] = b;
        *out = internal_new(p, 1, pair, 2);
        return *out ? CX_OK : CX_ERR_OOM;
    }
    // One side is small: share the text evenly between two new leaves. One
    // side is under half a leaf, so the total is under one and a half, and
    // both halves fit even after the cut moves back a few bytes.
    memcpy(buf, a->u.text, a->count);
    memcpy(buf + a->count, b->u.text, b->count);
    cut = codepoint_cut(buf, total / 2);
    pair[0] = leaf_new(p, buf, cut, NULL, 0);
    pair[1] = leaf_new(p, buf + cut, total - cut, NULL, 0);
    if (pair[0] && pair[1]) *out = internal_new(p, 1, pair, 2);
    node_release(p, pair[0]);
    node_release(p, pair[1]);
    return *out ? CX_OK : CX_ERR_OOM;
}

// The text of `a` followed by the text of `b`. Either may be NULL (empty).
static Status node_concat(RopePool *p, RopeNode *a, RopeNode *b, RopeNode **out) {
    RopeNode *kids[2 * ROPE_MAX_CHILDREN];
    RopeNode *joined = NULL;
    usize count = 0;
    Status st;

    *out = NULL;
    if (!a || !b) {
        *out = node_retain(a ? a : b);
        return CX_OK;
    }

    if (a->height == b->height) {
        if (a->height == 0) return leaves_concat(p, a, b, out);
        if (a->count >= ROPE_MIN_CHILDREN && b->count >= ROPE_MIN_CHILDREN) {
            kids[0] = a;
            kids[1] = b;
            *out = internal_new(p, (u16)(a->height + 1), kids, 2);
            return *out ? CX_OK : CX_ERR_OOM;
        }
        memcpy(kids, a->u.in.child, a->count * sizeof kids[0]);
        memcpy(kids + a->count, b->u.in.child, b->count * sizeof kids[0]);
        return internal_from_kids(p, a->height, kids, (usize)a->count + b->count, out);
    }

    if (a->height > b->height) {
        // Join `b` onto the last child of `a`. The result is either a node
        // of that child's height, which takes its place, or one level
        // taller, in which case its children take the child's place.
        TRY(node_concat(p, a->u.in.child[a->count - 1], b, &joined));
        count = (usize)a->count - 1;
        memcpy(kids, a->u.in.child, count * sizeof kids[0]);
        if (joined->height + 1 == a->height) {
            kids[count++] = joined;
        } else {
            ASSERT(joined->height == a->height);
            memcpy(kids + count, joined->u.in.child, joined->count * sizeof kids[0]);
            count += joined->count;
        }
        st = internal_from_kids(p, a->height, kids, count, out);
    } else {
        // The mirror image: join `a` onto the first child of `b`.
        TRY(node_concat(p, a, b->u.in.child[0], &joined));
        if (joined->height + 1 == b->height) {
            kids[count++] = joined;
        } else {
            ASSERT(joined->height == b->height);
            memcpy(kids, joined->u.in.child, joined->count * sizeof kids[0]);
            count = joined->count;
        }
        memcpy(kids + count, b->u.in.child + 1, ((usize)b->count - 1) * sizeof kids[0]);
        count += (usize)b->count - 1;
        st = internal_from_kids(p, b->height, kids, count, out);
    }
    node_release(p, joined); // the new node holds its own references
    return st;
}

// ---------------------------------------------------------------------------
// Splitting
// ---------------------------------------------------------------------------

// Children [lo, hi) of `n` as a tree: nothing, the single child itself, or a
// new node over them.
static Status node_range(RopePool *p, const RopeNode *n, usize lo, usize hi, RopeNode **out) {
    *out = NULL;
    if (hi == lo) return CX_OK;
    if (hi - lo == 1) {
        *out = node_retain(n->u.in.child[lo]);
        return CX_OK;
    }
    *out = internal_new(p, n->height, n->u.in.child + lo, hi - lo);
    return *out ? CX_OK : CX_ERR_OOM;
}

// Splits the text of `n` at byte `at` into two trees. Either may come back
// NULL (empty). Requires at <= n->bytes; `n` may be NULL if at == 0.
static Status node_split(RopePool *p, RopeNode *n, usize at, RopeNode **out_left,
                         RopeNode **out_right) {
    RopeNode *child_left = NULL, *child_right = NULL, *before = NULL, *after = NULL;
    usize offset = 0, i;
    Status st;

    *out_left = NULL;
    *out_right = NULL;
    if (!n) return CX_OK;
    ASSERT(at <= n->bytes);
    if (at == 0) {
        *out_right = node_retain(n);
        return CX_OK;
    }
    if (at == n->bytes) {
        *out_left = node_retain(n);
        return CX_OK;
    }

    if (n->height == 0) {
        *out_left = leaf_new(p, n->u.text, at, NULL, 0);
        *out_right = leaf_new(p, n->u.text + at, n->count - at, NULL, 0);
        if (*out_left && *out_right) return CX_OK;
        node_release(p, *out_left);
        node_release(p, *out_right);
        *out_left = NULL;
        *out_right = NULL;
        return CX_ERR_OOM;
    }

    // The child containing the split point; a point on a child boundary
    // belongs to the child that ends there.
    for (i = 0; at > offset + n->u.in.bytes[i]; i++) offset += n->u.in.bytes[i];

    st = node_split(p, n->u.in.child[i], at - offset, &child_left, &child_right);
    if (st == CX_OK) st = node_range(p, n, 0, i, &before);
    if (st == CX_OK) st = node_range(p, n, i + 1, n->count, &after);
    if (st == CX_OK) st = node_concat(p, before, child_left, out_left);
    if (st == CX_OK) st = node_concat(p, child_right, after, out_right);
    if (st != CX_OK) {
        node_release(p, *out_left);
        *out_left = NULL;
    }
    node_release(p, child_left);
    node_release(p, child_right);
    node_release(p, before);
    node_release(p, after);
    return st;
}

// ---------------------------------------------------------------------------
// Public: lifetime
// ---------------------------------------------------------------------------

void rope_pool_init(RopePool *p, Arena *a) {
    sync_pool_init(&p->nodes, a, ROPE_NODE_SIZE, _Alignof(RopeNode));
}

void rope_pool_destroy(RopePool *p) {
    sync_pool_destroy(&p->nodes);
}

isize rope_pool_live_nodes(RopePool *p) {
    isize live;
    mutex_lock(&p->nodes.lock);
    live = p->nodes.pool.live;
    mutex_unlock(&p->nodes.lock);
    return live;
}

// Wraps an owned root (or NULL) as a rope.
static Rope rope_from_root(RopePool *p, RopeNode *root) {
    Rope r = {p, root, 0, 0};
    if (root) {
        r.len = (isize)root->bytes;
        r.newlines = (isize)root->newlines;
    }
    return r;
}

Rope rope_empty(RopePool *p) {
    return rope_from_root(p, NULL);
}

Rope rope_retain(Rope r) {
    (void)node_retain(r.root);
    return r;
}

void rope_release(Rope *r) {
    node_release(r->pool, r->root);
    *r = rope_empty(r->pool);
}

// ---------------------------------------------------------------------------
// Public: building
// ---------------------------------------------------------------------------

void rope_builder_init(RopeBuilder *b, RopePool *p) {
    memset(b->level, 0, sizeof b->level);
    b->pool = p;
    b->pending_len = 0;
    b->status = CX_OK;
    b->source = NULL;
    b->path_len = 0;
}

// Adds a finished node of height `h` to the tree under construction. Takes
// over the caller's reference. level[h] is the node of height h + 1 being
// filled; when it is full it is itself added one level up. Higher levels
// hold earlier text, so nothing may be pending below `h`.
static Status builder_push(RopeBuilder *b, RopeNode *node, usize h) {
    for (;;) {
        RopeNode *parent = b->level[h];
        if (!parent) {
            parent = node_alloc(b->pool, (u16)(h + 1));
            if (!parent) {
                node_release(b->pool, node);
                return CX_ERR_OOM;
            }
            b->level[h] = parent;
        }
        internal_push(parent, node);
        if (parent->count < ROPE_MAX_CHILDREN) return CX_OK;
        b->level[h] = NULL;
        node = parent;
        h++;
        ASSERT(h < ROPE_MAX_HEIGHT);
    }
}

// Turns the first `len` pending bytes into a leaf and keeps the rest.
static Status builder_flush(RopeBuilder *b, usize len) {
    RopeNode *leaf = leaf_new(b->pool, b->pending, len, NULL, 0);
    usize rest = (usize)b->pending_len - len;
    if (!leaf) return CX_ERR_OOM;
    memmove(b->pending, b->pending + len, rest);
    b->pending_len = (isize)rest;
    return builder_push(b, leaf, 0);
}

Status rope_builder_append(RopeBuilder *b, Str bytes) {
    isize done = 0;
    while (b->status == CX_OK && done < bytes.len) {
        isize room = (isize)ROPE_LEAF_CAP - b->pending_len;
        isize take = bytes.len - done < room ? bytes.len - done : room;
        if (take == 0) {
            // The pending leaf is full and there is more to come. The next
            // byte tells us whether the leaf would end inside a code point;
            // if so, leave the partial code point for the next leaf.
            usize cut = ROPE_LEAF_CAP;
            if (utf8_is_continuation(bytes.ptr[done])) {
                cut = codepoint_cut(b->pending, ROPE_LEAF_CAP - 1);
                if (utf8_is_continuation(b->pending[cut])) cut = ROPE_LEAF_CAP;
            }
            b->status = builder_flush(b, cut);
            continue;
        }
        memcpy(b->pending + b->pending_len, bytes.ptr + done, (usize)take);
        b->pending_len += take;
        done += take;
    }
    return b->status;
}

// Joins the pending bytes and the partly filled nodes below height `top`
// into one tree, owned by the caller (NULL if there were none), and empties
// them. Higher levels hold earlier text, so the fold goes from the bottom
// up, each level in front of what has been joined so far; joining puts a
// short piece together with its neighbour, so no tiny leaf is left at a
// seam. After a failure, here or earlier, it only frees them.
static Status builder_fold(RopeBuilder *b, usize top, RopeNode **out) {
    RopePool *p = b->pool;
    RopeNode *root = NULL;
    Status st = b->status;
    usize h;

    *out = NULL;
    if (st == CX_OK && b->pending_len > 0) {
        root = leaf_new(p, b->pending, (usize)b->pending_len, NULL, 0);
        if (!root) st = CX_ERR_OOM;
    }
    b->pending_len = 0;
    for (h = 0; h < top; h++) {
        RopeNode *level = b->level[h];
        RopeNode *part, *joined = NULL;
        if (!level) continue;
        b->level[h] = NULL;
        if (st != CX_OK) {
            node_release(p, level);
            continue;
        }
        // A node with one child is not a valid tree; use the child.
        part = level->count == 1 ? node_retain(level->u.in.child[0]) : node_retain(level);
        node_release(p, level);
        st = node_concat(p, part, root, &joined);
        node_release(p, part);
        node_release(p, root);
        root = joined;
    }
    if (st != CX_OK) {
        node_release(p, root);
        return st;
    }
    *out = root;
    return CX_OK;
}

// Adds `n`, which the builder shares. Pushed as it is when nothing is
// pending below its height; otherwise what is pending is joined to its
// front, and the result goes in whole or, if it came out taller, child by
// child.
static Status builder_push_shared(RopeBuilder *b, RopeNode *n) {
    RopeNode *before = NULL, *joined = NULL;
    usize h = n->height, i;
    bool clear = b->pending_len == 0;
    Status st;

    for (i = 0; i < h && clear; i++) clear = b->level[i] == NULL;
    if (clear) return builder_push(b, node_retain(n), h);
    TRY(builder_fold(b, h, &before));
    st = node_concat(b->pool, before, n, &joined);
    node_release(b->pool, before);
    if (st != CX_OK) return st;
    if (joined->height == h) return builder_push(b, joined, h);
    for (i = 0; i < joined->count && st == CX_OK; i++) {
        st = builder_push_shared(b, joined->u.in.child[i]);
    }
    node_release(b->pool, joined);
    return st;
}

// Adds the bytes [from, to) of `n`, which is at `depth` on a descent into
// `b->source` and begins at byte `base` of it; `from` and `to` are relative
// to `n`. Whole nodes are shared. Requires from < to <= n->bytes. Records
// the descent in `b->path`, from `depth` down; where the last one went
// through `n` and on into a child that begins at or before `from`, the
// children before that one are skipped.
//
// Part of a leaf that does not fit after what is pending is where an edit
// joined pieces: the leaf cut there is made three quarters full or a little
// more, not full, so that typing at that place can go on in place.
static Status builder_append_node(RopeBuilder *b, RopeNode *n, usize base, i32 depth, usize from,
                                  usize to) {
    usize offset = 0, i = 0;
    if (depth + 1 < b->path_len && b->path[depth] == n && b->path_start[depth] == base &&
        base + from >= b->path_start[depth + 1]) {
        i = b->path_index[depth];
        offset = b->path_start[depth + 1] - base;
    }
    ASSERT(depth < ROPE_MAX_HEIGHT);
    b->path[depth] = n;
    b->path_start[depth] = base;
    b->path_len = depth + 1;
    if (from == 0 && to == n->bytes) return builder_push_shared(b, n);
    if (n->height == 0) {
        usize part = to - from, total = (usize)b->pending_len + part, cut;
        u8 buf[2 * ROPE_LEAF_CAP];
        RopeNode *leaf;
        ASSERT(to <= ROPE_LEAF_CAP);
        if (b->pending_len == 0 || total <= ROPE_LEAF_CAP) {
            return rope_builder_append(b, (Str){n->u.text + from, (isize)part});
        }
        memcpy(buf, b->pending, (usize)b->pending_len);
        memcpy(buf + b->pending_len, n->u.text + from, part);
        b->pending_len = 0;
        cut = codepoint_cut(buf, total - ROPE_LEAF_CAP > ROPE_LEAF_CAP * 3 / 4
                                     ? total - ROPE_LEAF_CAP
                                     : ROPE_LEAF_CAP * 3 / 4);
        leaf = leaf_new(b->pool, buf, cut, NULL, 0);
        if (!leaf) return CX_ERR_OOM;
        TRY(builder_push(b, leaf, 0));
        return rope_builder_append(b, (Str){buf + cut, (isize)(total - cut)});
    }
    for (; i < n->count && offset < to; i++) {
        usize end = offset + n->u.in.bytes[i];
        if (end > from) {
            b->path_index[depth] = (u16)i;
            TRY(builder_append_node(b, n->u.in.child[i], base + offset, depth + 1,
                                    (from > offset ? from : offset) - offset,
                                    (to < end ? to : end) - offset));
        }
        offset = end;
    }
    return CX_OK;
}

// A stretch that is part of the leaf the last descent ended in, and fits
// with what is pending, is copied there and then, as builder_append_node
// would copy it: many short stretches of one leaf, which a change at very
// many cursors makes, cost no descent each.
Status rope_builder_append_rope(RopeBuilder *b, Rope r, isize from, isize to) {
    i32 d;
    ASSERT(r.pool == b->pool && 0 <= from && from <= to && to <= r.len);
    if (b->status != CX_OK || from == to) return b->status;
    ASSERT(r.root);
    if (b->source != r.root) {
        node_release(b->pool, b->source);
        b->source = node_retain(r.root);
        b->path_len = 0;
    }
    // The lowest node of the last descent that holds the whole stretch; the
    // root holds every stretch.
    for (d = b->path_len - 1; d > 0; d--) {
        if (b->path_start[d] <= (usize)from && (usize)to <= b->path_start[d] + b->path[d]->bytes) {
            break;
        }
    }
    if (d > 0 && b->path[d]->height == 0 && to - from < (isize)b->path[d]->bytes &&
        b->pending_len + (to - from) <= (isize)ROPE_LEAF_CAP) {
        memcpy(b->pending + b->pending_len, b->path[d]->u.text + ((usize)from - b->path_start[d]),
               (usize)(to - from));
        b->pending_len += to - from;
    } else if (d <= 0) {
        b->status = builder_append_node(b, r.root, 0, 0, (usize)from, (usize)to);
    } else {
        b->status = builder_append_node(b, b->path[d], b->path_start[d], d,
                                        (usize)from - b->path_start[d],
                                        (usize)to - b->path_start[d]);
    }
    return b->status;
}

Status rope_builder_finish(RopeBuilder *b, Rope *out) {
    RopeNode *root;
    Status st = builder_fold(b, ROPE_MAX_HEIGHT, &root);
    node_release(b->pool, b->source);
    b->source = NULL;
    b->path_len = 0;
    b->status = CX_OK;
    *out = rope_from_root(b->pool, root);
    return st;
}

Status rope_from_str(RopePool *p, Str text, Rope *out) {
    RopeBuilder b;
    Status appended;
    rope_builder_init(&b, p);
    // A failure is kept in the builder, and finish reports it.
    appended = rope_builder_append(&b, text);
    (void)appended;
    return rope_builder_finish(&b, out);
}

// ---------------------------------------------------------------------------
// Public: editing
// ---------------------------------------------------------------------------

Status rope_insert(Rope r, isize at, Str text, Rope *out) {
    RopePool *p = r.pool;
    RopeNode *left = NULL, *right = NULL, *with_text = NULL, *root = NULL;
    Rope inserted;
    Status st;

    *out = rope_empty(p);
    if (at < 0 || at > r.len) return CX_ERR_INVALID_ARG;
    if (text.len == 0) {
        *out = rope_retain(r);
        return CX_OK;
    }
    TRY(rope_from_str(p, text, &inserted));
    st = node_split(p, r.root, (usize)at, &left, &right);
    if (st == CX_OK) st = node_concat(p, left, inserted.root, &with_text);
    if (st == CX_OK) st = node_concat(p, with_text, right, &root);
    node_release(p, left);
    node_release(p, right);
    node_release(p, with_text);
    rope_release(&inserted);
    if (st == CX_OK) *out = rope_from_root(p, root);
    return st;
}

Status rope_delete(Rope r, isize start, isize end, Rope *out) {
    RopePool *p = r.pool;
    RopeNode *left = NULL, *rest = NULL, *removed = NULL, *right = NULL, *root = NULL;
    Status st;

    *out = rope_empty(p);
    if (start < 0 || end < start || end > r.len) return CX_ERR_INVALID_ARG;
    if (start == end) {
        *out = rope_retain(r);
        return CX_OK;
    }
    st = node_split(p, r.root, (usize)start, &left, &rest);
    if (st == CX_OK) st = node_split(p, rest, (usize)(end - start), &removed, &right);
    if (st == CX_OK) st = node_concat(p, left, right, &root);
    node_release(p, left);
    node_release(p, rest);
    node_release(p, removed);
    node_release(p, right);
    if (st == CX_OK) *out = rope_from_root(p, root);
    return st;
}

Status rope_slice(Rope r, isize from, isize to, Rope *out) {
    RopeBuilder b;
    Status appended;
    *out = rope_empty(r.pool);
    if (from < 0 || to < from || to > r.len) return CX_ERR_INVALID_ARG;
    rope_builder_init(&b, r.pool);
    // A failure is kept in the builder, and finish reports it.
    appended = rope_builder_append_rope(&b, r, from, to);
    (void)appended;
    return rope_builder_finish(&b, out);
}

Status rope_concat(Rope a, Rope b, Rope *out) {
    RopeNode *root = NULL;
    ASSERT(a.pool == b.pool);
    *out = rope_empty(a.pool);
    TRY(node_concat(a.pool, a.root, b.root, &root));
    *out = rope_from_root(a.pool, root);
    return CX_OK;
}

// The leaf holding [from, ...) if every node from the root down to it is
// held once, else NULL. `path` and `index` get the internal nodes passed
// and the child taken in each, `*out_depth` their number, `*out_at` where
// `from` falls in the leaf. A position on a boundary goes to the leaf that
// starts there; the end of the text, to the last leaf.
static RopeNode *unshared_leaf(Rope r, isize from, RopeNode **path, u16 *index, i32 *out_depth,
                               usize *out_at) {
    RopeNode *n = r.root;
    usize at = (usize)from;
    i32 depth = 0;
    *out_depth = 0;
    *out_at = 0;
    if (!n) return NULL;
    while (atomic_i32_load(&n->refs) == 1) {
        u16 i = 0;
        if (n->height == 0) {
            *out_depth = depth;
            *out_at = at;
            return n;
        }
        while (i + 1 < n->count && at >= n->u.in.bytes[i]) at -= n->u.in.bytes[i++];
        path[depth] = n;
        index[depth] = i;
        depth++;
        n = n->u.in.child[i];
    }
    return NULL;
}

bool rope_can_replace_in_place(Rope r, isize from, isize to, isize len) {
    RopeNode *path[ROPE_MAX_HEIGHT];
    u16 index[ROPE_MAX_HEIGHT];
    i32 depth;
    usize at, removed = (usize)(to - from), after;
    RopeNode *leaf;
    ASSERT(0 <= from && from <= to && to <= r.len && len >= 0);
    leaf = unshared_leaf(r, from, path, index, &depth, &at);
    if (!leaf || at + removed > leaf->count) return false;
    after = leaf->count - removed + (usize)len;
    return after >= 1 && after <= ROPE_LEAF_CAP;
}

void rope_replace_in_place(Rope *r, isize from, isize to, Str text) {
    RopeNode *path[ROPE_MAX_HEIGHT];
    u16 index[ROPE_MAX_HEIGHT];
    i32 depth, d;
    usize at, removed = (usize)(to - from), added = (usize)text.len, lost, gained;
    RopeNode *leaf;
    u8 incoming[ROPE_LEAF_CAP];

    ASSERT(rope_can_replace_in_place(*r, from, to, text.len));
    leaf = unshared_leaf(*r, from, path, index, &depth, &at);
    ASSERT(leaf);
    lost = count_newlines(leaf->u.text + at, removed);
    gained = count_newlines(text.ptr, added);
    if (added > 0) memcpy(incoming, text.ptr, added);
    memmove(leaf->u.text + at + added, leaf->u.text + at + removed, leaf->count - at - removed);
    if (added > 0) memcpy(leaf->u.text + at, incoming, added);
    leaf->count = (u16)(leaf->count - removed + added);
    leaf->bytes = leaf->count;
    leaf->newlines = leaf->newlines - lost + gained;
    for (d = depth - 1; d >= 0; d--) {
        RopeNode *n = path[d];
        n->u.in.bytes[index[d]] = n->u.in.child[index[d]]->bytes;
        n->u.in.newlines[index[d]] = n->u.in.child[index[d]]->newlines;
        n->bytes = n->bytes - removed + added;
        n->newlines = n->newlines - lost + gained;
    }
    r->len = (isize)r->root->bytes;
    r->newlines = (isize)r->root->newlines;
}

// ---------------------------------------------------------------------------
// Public: reading
// ---------------------------------------------------------------------------

void rope_iter_init(RopeIter *it, Rope r, isize at) {
    const RopeNode *n = r.root;
    usize offset = 0, target = (usize)at;

    ASSERT(at >= 0 && at <= r.len);
    it->depth = 0;
    it->leaf = NULL;
    it->leaf_start = 0;
    it->skip = 0;
    if (!n || at == r.len) return; // nothing to iterate

    while (n->height > 0) {
        i32 i = 0;
        while (target >= offset + n->u.in.bytes[i]) {
            offset += n->u.in.bytes[i];
            i++;
        }
        ASSERT(it->depth < ROPE_MAX_HEIGHT);
        it->path[it->depth] = n;
        it->index[it->depth] = i;
        it->depth++;
        n = n->u.in.child[i];
    }
    it->leaf = n;
    it->leaf_start = (isize)offset;
    it->skip = (isize)(target - offset);
}

bool rope_iter_next(RopeIter *it, Str *out_chunk, isize *out_start) {
    const RopeNode *leaf = it->leaf;
    const RopeNode *n;

    if (!leaf) {
        *out_chunk = (Str){0};
        return false;
    }
    *out_chunk = (Str){leaf->u.text + it->skip, (isize)leaf->count - it->skip};
    *out_start = it->leaf_start + it->skip;

    // Advance to the next leaf: climb until there is a next sibling, then
    // descend to its leftmost leaf.
    it->leaf_start += leaf->count;
    it->skip = 0;
    it->leaf = NULL;
    while (it->depth > 0) {
        n = it->path[it->depth - 1];
        if (it->index[it->depth - 1] + 1 < (i32)n->count) {
            it->index[it->depth - 1]++;
            n = n->u.in.child[it->index[it->depth - 1]];
            while (n->height > 0) {
                it->path[it->depth] = n;
                it->index[it->depth] = 0;
                it->depth++;
                n = n->u.in.child[0];
            }
            it->leaf = n;
            break;
        }
        it->depth--;
    }
    return true;
}

Str rope_chunk_at(Rope r, isize at, isize *out_chunk_start) {
    RopeIter it;
    ASSERT(at >= 0 && at < r.len);
    rope_iter_init(&it, r, at);
    ASSERT(it.leaf);
    *out_chunk_start = it.leaf_start;
    return (Str){it.leaf->u.text, (isize)it.leaf->count};
}

u8 rope_byte_at(Rope r, isize at) {
    const RopeNode *n = r.root;
    usize target = (usize)at;
    ASSERT(at >= 0 && at < r.len);
    while (n->height > 0) {
        usize i = 0;
        while (target >= n->u.in.bytes[i]) {
            target -= n->u.in.bytes[i];
            i++;
        }
        n = n->u.in.child[i];
    }
    return n->u.text[target];
}

isize rope_byte_to_line(Rope r, isize at) {
    const RopeNode *n = r.root;
    usize target = (usize)at, line = 0;
    ASSERT(at >= 0 && at <= r.len);
    if (!n) return 0;
    while (n->height > 0) {
        usize i = 0;
        // The last child also takes a position at the very end of the text.
        while (i + 1 < n->count && target >= n->u.in.bytes[i]) {
            target -= n->u.in.bytes[i];
            line += n->u.in.newlines[i];
            i++;
        }
        n = n->u.in.child[i];
    }
    return (isize)(line + count_newlines(n->u.text, target));
}

isize rope_line_to_byte(Rope r, isize line) {
    const RopeNode *n = r.root;
    const u8 *p;
    usize wanted, offset = 0, i;
    if (line <= 0 || !n) return 0;
    if (line > r.newlines) return r.len;
    // Line k starts just after the k-th newline.
    wanted = (usize)line;
    while (n->height > 0) {
        i = 0;
        while (wanted > n->u.in.newlines[i]) {
            wanted -= n->u.in.newlines[i];
            offset += n->u.in.bytes[i];
            i++;
        }
        n = n->u.in.child[i];
    }
    // The leaf holds at least `wanted` newlines.
    p = n->u.text;
    for (;;) {
        p = memchr(p, '\n', (usize)(n->u.text + n->count - p));
        ASSERT(p);
        if (--wanted == 0) break;
        p++;
    }
    return (isize)(offset + (usize)(p - n->u.text) + 1);
}

void rope_copy(Rope r, isize start, isize end, u8 *out) {
    RopeIter it;
    Str chunk;
    isize chunk_start, remaining = end - start;
    ASSERT(start >= 0 && start <= end && end <= r.len);
    rope_iter_init(&it, r, start);
    while (remaining > 0 && rope_iter_next(&it, &chunk, &chunk_start)) {
        isize take = chunk.len < remaining ? chunk.len : remaining;
        memcpy(out, chunk.ptr, (usize)take);
        out += take;
        remaining -= take;
    }
}

Status rope_copy_str(Arena *a, Rope r, isize from, isize to, Str *out) {
    u8 *buf;
    *out = (Str){0};
    if (to <= from) return CX_OK;
    buf = arena_push(a, (usize)(to - from), 1);
    if (!buf) return CX_ERR_OOM;
    rope_copy(r, from, to, buf);
    *out = (Str){buf, to - from};
    return CX_OK;
}

Status rope_to_str(Arena *a, Rope r, Str *out) {
    return rope_copy_str(a, r, 0, r.len, out);
}

// ---------------------------------------------------------------------------
// Public: debugging
// ---------------------------------------------------------------------------

static bool node_validate(RopeNode *n) {
    usize bytes = 0, newlines = 0;
    u16 i;
    if (atomic_i32_load(&n->refs) < 1) return false;
    if (n->height == 0) {
        if (n->count < 1 || n->count > ROPE_LEAF_CAP) return false;
        return n->bytes == n->count && n->newlines == count_newlines(n->u.text, n->count);
    }
    if (n->count < 2 || n->count > ROPE_MAX_CHILDREN) return false;
    for (i = 0; i < n->count; i++) {
        RopeNode *child = n->u.in.child[i];
        if (child->height + 1 != n->height) return false;
        if (n->u.in.bytes[i] != child->bytes) return false;
        if (n->u.in.newlines[i] != child->newlines) return false;
        if (!node_validate(child)) return false;
        bytes += child->bytes;
        newlines += child->newlines;
    }
    return n->bytes == bytes && n->newlines == newlines;
}

bool rope_validate(Rope r) {
    if (!r.root) return r.len == 0 && r.newlines == 0;
    if (r.root->height >= ROPE_MAX_HEIGHT) return false;
    if ((usize)r.len != r.root->bytes || (usize)r.newlines != r.root->newlines) return false;
    return node_validate(r.root);
}
