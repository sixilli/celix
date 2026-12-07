// Atomic 32-bit counter. A compiler abstraction, not an OS one: MSVC's C11
// <stdatomic.h> is still experimental, so this uses compiler intrinsics.
//
// All operations are sequentially consistent. That is slightly more than a
// reference count needs, and never wrong.
//
// Shared mutable state is rare here by design (see "Threads" in AGENTS.md).
// The intended use is reference counts on immutable data.
#ifndef CELIX_BASE_ATOMIC_H
#define CELIX_BASE_ATOMIC_H

#include "base/base.h"

#if defined(_MSC_VER) && !defined(__clang__)

#include <intrin.h>

typedef struct AtomicI32 {
    volatile long value; // `long` is 32 bits on every MSVC target
} AtomicI32;

static inline i32 atomic_i32_load(AtomicI32 *a) {
    return (i32)_InterlockedOr(&a->value, 0);
}

static inline void atomic_i32_store(AtomicI32 *a, i32 value) {
    (void)_InterlockedExchange(&a->value, (long)value);
}

// Sets the value and returns what it was before.
static inline i32 atomic_i32_exchange(AtomicI32 *a, i32 value) {
    return (i32)_InterlockedExchange(&a->value, (long)value);
}

// Both return the new value.
static inline i32 atomic_i32_inc(AtomicI32 *a) {
    return (i32)_InterlockedIncrement(&a->value);
}

static inline i32 atomic_i32_dec(AtomicI32 *a) {
    return (i32)_InterlockedDecrement(&a->value);
}

#else // GCC and Clang

typedef struct AtomicI32 {
    i32 value;
} AtomicI32;

static inline i32 atomic_i32_load(AtomicI32 *a) {
    return __atomic_load_n(&a->value, __ATOMIC_SEQ_CST);
}

static inline void atomic_i32_store(AtomicI32 *a, i32 value) {
    __atomic_store_n(&a->value, value, __ATOMIC_SEQ_CST);
}

// Sets the value and returns what it was before.
static inline i32 atomic_i32_exchange(AtomicI32 *a, i32 value) {
    return __atomic_exchange_n(&a->value, value, __ATOMIC_SEQ_CST);
}

// Both return the new value.
static inline i32 atomic_i32_inc(AtomicI32 *a) {
    return __atomic_add_fetch(&a->value, 1, __ATOMIC_SEQ_CST);
}

static inline i32 atomic_i32_dec(AtomicI32 *a) {
    return __atomic_sub_fetch(&a->value, 1, __ATOMIC_SEQ_CST);
}

#endif

#endif
