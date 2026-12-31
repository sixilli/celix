#include "mem/pool.h"

#include "mem/asan_internal.h"

void pool_init(Pool *p, Arena *a, usize block_size, usize align) {
    ASSERT(align != 0 && (align & (align - 1)) == 0 && align <= KB(4));
    memset(p, 0, sizeof *p);
    if (align < _Alignof(void *)) align = _Alignof(void *);
    if (block_size < sizeof(void *)) block_size = sizeof(void *);
    p->arena = a;
    p->align = align;
    p->block_size = (block_size + (align - 1)) & ~(align - 1);
}

void *pool_alloc(Pool *p) {
    void *block = p->free_list;
    if (block) {
        MEM_ASAN_UNPOISON(block, p->block_size);
        // A free block stores the next free block in its first bytes.
        memcpy(&p->free_list, block, sizeof p->free_list);
    } else {
        block = arena_push(p->arena, p->block_size, p->align);
        if (!block) return NULL;
        p->total++;
    }
    p->live++;
    return block;
}

void *pool_alloc_zero(Pool *p) {
    void *block = pool_alloc(p);
    if (block) memset(block, 0, p->block_size);
    return block;
}

void pool_free(Pool *p, void *block) {
    ASSERT(block != NULL && p->live > 0);
    memcpy(block, &p->free_list, sizeof p->free_list);
    MEM_ASAN_POISON(block, p->block_size);
    p->free_list = block;
    p->live--;
}

void sync_pool_init(SyncPool *p, Arena *a, usize block_size, usize align) {
    pool_init(&p->pool, a, block_size, align);
    mutex_init(&p->lock);
}

void sync_pool_destroy(SyncPool *p) {
    mutex_destroy(&p->lock);
}

void *sync_pool_alloc(SyncPool *p) {
    void *block;
    mutex_lock(&p->lock);
    block = pool_alloc(&p->pool);
    mutex_unlock(&p->lock);
    return block;
}

void sync_pool_free(SyncPool *p, void *block) {
    mutex_lock(&p->lock);
    pool_free(&p->pool, block);
    mutex_unlock(&p->lock);
}
