// Rope: the text of a document.
//
// A balanced tree whose leaves hold up to about a kilobyte of text each.
// Inserting or deleting anywhere costs time proportional to the height of
// the tree, not the size of the document.
//
// Ropes are immutable values. An edit returns a new rope that shares almost
// all of its nodes with the old one; the old one stays valid and unchanged
// until released. That is what makes snapshots free: retain a rope, hand it
// to another thread, and it can read a consistent version of the text while
// editing continues. Retaining and releasing are safe from any thread.
//
// Positions are byte offsets. Text is expected to be UTF-8 but any bytes are
// accepted. Leaves never begin in the middle of a code point provided edits
// are made at code-point boundaries, so a chunk can be decoded on its own.
//
// This is the documented exception to "allocate from an arena" (see README,
// Memory): nodes are reference-counted and come from a thread-safe pool.
#ifndef CELIX_CORE_ROPE_H
#define CELIX_CORE_ROPE_H

#include "base/base.h"
#include "mem/arena.h"
#include "mem/pool.h"

#define ROPE_NODE_SIZE 1024
// Far more than a real tree needs: height 8 already holds terabytes.
#define ROPE_MAX_HEIGHT 48

typedef struct RopeNode RopeNode;

// Where rope nodes live. One per process is enough; every rope made from a
// pool must be released before the pool's arena is destroyed.
typedef struct RopePool {
    SyncPool nodes;
} RopePool;

// The arena must be dedicated to this pool.
void rope_pool_init(RopePool *p, Arena *a);
void rope_pool_destroy(RopePool *p);
// Nodes currently in use, for leak checks.
isize rope_pool_live_nodes(RopePool *p);

// A rope is a small value: copy it freely, but each copy that is kept must
// be balanced by a retain, and released when done.
typedef struct Rope {
    RopePool *pool;
    RopeNode *root; // NULL for the empty rope
    isize len;      // bytes
    isize newlines; // number of '\n' bytes
} Rope;

Rope rope_empty(RopePool *p);
MUST_CHECK Status rope_from_str(RopePool *p, Str text, Rope *out);

// Takes another reference (a snapshot) and returns the same rope.
Rope rope_retain(Rope r);
// Drops a reference and clears `*r`.
void rope_release(Rope *r);

// Edits. `r` is unchanged; `*out` is a new rope the caller owns. On failure
// `*out` is the empty rope and nothing is leaked.
// CX_ERR_INVALID_ARG if a position is out of range.
MUST_CHECK Status rope_insert(Rope r, isize at, Str text, Rope *out);
MUST_CHECK Status rope_delete(Rope r, isize start, isize end, Rope *out);

// --- Reading ---------------------------------------------------------------

static inline isize rope_line_count(Rope r) {
    return r.newlines + 1;
}

// Requires 0 <= at < r.len.
u8 rope_byte_at(Rope r, isize at);

// The line containing byte `at` (0-based). Requires 0 <= at <= r.len.
isize rope_byte_to_line(Rope r, isize at);
// The byte where line `line` (0-based) starts. Lines past the end give r.len.
isize rope_line_to_byte(Rope r, isize line);

// The whole chunk (leaf) that contains byte `at`, and where it starts.
// Requires 0 <= at < r.len.
Str rope_chunk_at(Rope r, isize at, isize *out_chunk_start);

// Copies bytes [start, end) to `out`, which must have room for them.
// Requires 0 <= start <= end <= r.len.
void rope_copy(Rope r, isize start, isize end, u8 *out);
// The bytes [from, to) as one string in `a`; empty if to <= from. Requires
// 0 <= from and to <= r.len.
MUST_CHECK Status rope_slice(Arena *a, Rope r, isize from, isize to, Str *out);
// The whole text as one string in `a`. For tests and small documents.
MUST_CHECK Status rope_to_str(Arena *a, Rope r, Str *out);

// Walks the text in chunks, forwards from a byte position:
//
//   RopeIter it;
//   Str chunk;
//   isize chunk_start;
//   rope_iter_init(&it, rope, 0);
//   while (rope_iter_next(&it, &chunk, &chunk_start)) { ... }
//
// The rope must stay retained while the iterator is in use.
typedef struct RopeIter {
    const RopeNode *path[ROPE_MAX_HEIGHT];
    i32 index[ROPE_MAX_HEIGHT];
    i32 depth;
    const RopeNode *leaf;
    isize leaf_start; // byte offset of the leaf in the rope
    isize skip;       // bytes of the first leaf that precede the start position
} RopeIter;

// Requires 0 <= at <= r.len.
void rope_iter_init(RopeIter *it, Rope r, isize at);
// False when the text is exhausted. `*out_start` is the chunk's byte offset.
bool rope_iter_next(RopeIter *it, Str *out_chunk, isize *out_start);

// --- Building --------------------------------------------------------------

// Builds a rope from pieces in order, in linear time: for loading a file
// without holding all of it in memory at once.
//
//   RopeBuilder b;
//   rope_builder_init(&b, pool);
//   while (more) st = rope_builder_append(&b, piece);   // stop on failure
//   st = rope_builder_finish(&b, &rope);                // always call this
typedef struct RopeBuilder {
    RopePool *pool;
    RopeNode *level[ROPE_MAX_HEIGHT]; // partly filled nodes, one per height
    isize pending_len;
    u8 pending[ROPE_NODE_SIZE]; // bytes not yet made into a leaf
} RopeBuilder;

void rope_builder_init(RopeBuilder *b, RopePool *p);
MUST_CHECK Status rope_builder_append(RopeBuilder *b, Str bytes);
// Produces the rope and resets the builder. If this or an earlier append
// failed, everything built so far is freed and `*out` is the empty rope.
MUST_CHECK Status rope_builder_finish(RopeBuilder *b, Rope *out);

// --- Debugging -------------------------------------------------------------

// Checks every structural invariant. For tests.
bool rope_validate(Rope r);

#endif
