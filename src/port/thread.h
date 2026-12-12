// Thread port: mutexes and threads, for the few low-level pieces that are
// shared between threads. Declared here, implemented in platform/.
//
// Feature code does not start threads; it submits jobs (see the job system).
#ifndef CELIX_PORT_THREAD_H
#define CELIX_PORT_THREAD_H

#include "base/base.h"

// Storage for the platform's mutex. Not copyable once initialised.
typedef struct Mutex {
    u64 storage[8];
} Mutex;

void mutex_init(Mutex *m);
void mutex_destroy(Mutex *m);
void mutex_lock(Mutex *m);
void mutex_unlock(Mutex *m);

typedef void (*ThreadFn)(void *arg);

// Must stay at the same address, and alive, from thread_start to thread_join.
typedef struct Thread {
    u64 handle;
    ThreadFn fn;
    void *arg;
} Thread;

MUST_CHECK Status thread_start(Thread *t, ThreadFn fn, void *arg);
// Waits for the thread to finish. Every started thread must be joined.
void thread_join(Thread *t);

// Which thread is running: for code that may be reached from any thread (a
// failed assertion) and must act only on the one that owns what it touches.
typedef struct ThreadId {
    u64 value;
} ThreadId;

ThreadId thread_self(void);
// True if the calling thread is `id`.
bool thread_is_self(ThreadId id);

#endif
