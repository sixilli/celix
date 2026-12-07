// Threads, atomics and the thread-safe pool, exercised together.
#include "base/atomic.h"
#include "mem/pool.h"
#include "port/thread.h"

#include "test.h"

enum {
    WORKERS = 4,
    ROUNDS = 20000,
    HELD = 16, // blocks each worker holds at once
};

typedef struct SyncPoolWorker {
    Thread thread;
    SyncPool *pool;
    AtomicI32 *counter;
    u64 id;
    bool corrupt; // a block did not hold what this worker wrote to it
    bool failed;  // an allocation failed
} SyncPoolWorker;

// Each worker keeps a ring of blocks stamped with its own id. If the pool
// ever handed one block to two threads, a stamp would be overwritten.
static void sync_pool_worker(void *arg) {
    SyncPoolWorker *w = arg;
    u64 *held[HELD] = {0};
    int i;
    for (i = 0; i < ROUNDS; i++) {
        int slot = i % HELD;
        if (held[slot]) {
            if (*held[slot] != w->id) w->corrupt = true;
            sync_pool_free(w->pool, held[slot]);
        }
        held[slot] = sync_pool_alloc(w->pool);
        if (!held[slot]) {
            w->failed = true;
            return;
        }
        *held[slot] = w->id;
        (void)atomic_i32_inc(w->counter);
    }
    for (i = 0; i < HELD; i++) {
        if (held[i]) {
            if (*held[i] != w->id) w->corrupt = true;
            sync_pool_free(w->pool, held[i]);
        }
    }
}

void test_sync_pool(void) {
    Arena a;
    SyncPool pool;
    AtomicI32 counter;
    SyncPoolWorker workers[WORKERS];
    Mutex m;
    int i, started = 0;

    // Atomics, single-threaded semantics.
    atomic_i32_store(&counter, 5);
    CHECK(atomic_i32_load(&counter) == 5);
    CHECK(atomic_i32_inc(&counter) == 6);
    CHECK(atomic_i32_dec(&counter) == 5);
    atomic_i32_store(&counter, 0);

    // A mutex can be taken and released repeatedly.
    mutex_init(&m);
    mutex_lock(&m);
    mutex_unlock(&m);
    mutex_lock(&m);
    mutex_unlock(&m);
    mutex_destroy(&m);

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    sync_pool_init(&pool, &a, sizeof(u64), _Alignof(u64));

    for (i = 0; i < WORKERS; i++) {
        workers[i] = (SyncPoolWorker){.pool = &pool, .counter = &counter, .id = (u64)i + 1};
        if (thread_start(&workers[i].thread, sync_pool_worker, &workers[i]) != CX_OK) break;
        started++;
    }
    CHECK(started == WORKERS);
    for (i = 0; i < started; i++) thread_join(&workers[i].thread);

    for (i = 0; i < started; i++) {
        CHECK(!workers[i].corrupt);
        CHECK(!workers[i].failed);
    }
    // No increment was lost, and every block came back.
    CHECK(atomic_i32_load(&counter) == WORKERS * ROUNDS);
    CHECK(pool.pool.live == 0);
    // Blocks were recycled rather than taken fresh each time.
    CHECK(pool.pool.total <= (isize)WORKERS * HELD);

    sync_pool_destroy(&pool);
    arena_destroy(&a);
}
