// Pool: fixed-size blocks with a free list, on top of an arena. For objects
// of one size whose lifetimes do not nest (tree nodes, handles).
//
// Pool is not thread-safe; SyncPool is the same thing behind a mutex, for
// the rare memory that several threads allocate and free (rope nodes).
// Memory is returned to the pool, never to the arena.
#ifndef CELIX_MEM_POOL_H
#define CELIX_MEM_POOL_H

#include "base/base.h"
#include "mem/arena.h"
#include "port/thread.h"

typedef struct Pool {
    Arena *arena;
    void *free_list;
    usize block_size;
    usize align;
    isize live;  // blocks currently handed out
    isize total; // blocks ever taken from the arena
} Pool;

// `block_size` is rounded up so that a block can hold a free-list link.
// `align` must be a power of two.
void pool_init(Pool *p, Arena *a, usize block_size, usize align);

// Allocation primitive: returns NULL on failure. The block is NOT zeroed.
void *pool_alloc(Pool *p);
void *pool_alloc_zero(Pool *p);

// `block` must have come from this pool and not have been freed since.
void pool_free(Pool *p, void *block);

// A Pool that any thread may use. The arena behind it must not be used for
// anything else while the pool is live, since arenas are single-threaded.
typedef struct SyncPool {
    Pool pool;
    Mutex lock;
} SyncPool;

void sync_pool_init(SyncPool *p, Arena *a, usize block_size, usize align);
void sync_pool_destroy(SyncPool *p);
void *sync_pool_alloc(SyncPool *p); // NULL on failure; not zeroed
void sync_pool_free(SyncPool *p, void *block);

#endif
