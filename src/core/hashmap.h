// HashMap: open addressing in an arena, from string keys or integer keys to
// an isize (an index into the caller's own array, a count, an id). The one
// implementation of "look this up by key". There is no removal: a map lives
// as long as its arena, as the other containers do.
//
//   HashMap m;
//   hashmap_init(&m, HASHMAP_STR);
//   TRY(hashmap_put(arena, &m, hashkey_str(S("name")), 3));
//   isize at;
//   if (hashmap_get(&m, hashkey_str(S("name")), &at)) use(at);
//
// String keys are not copied: their bytes must outlive the map. The map
// grows by allocating a larger table from the arena it is given; the old
// table stays in the arena until it is reset.
#ifndef CELIX_CORE_HASHMAP_H
#define CELIX_CORE_HASHMAP_H

#include "base/base.h"
#include "mem/arena.h"

typedef enum HashMapKind { HASHMAP_STR, HASHMAP_INT } HashMapKind;

// A key to look up or store: made by hashkey_str or hashkey_int, and used
// only with a map of the same kind.
typedef struct HashKey {
    const u8 *ptr;
    u64 word; // the length of a string key, or an integer key
} HashKey;

typedef struct HashSlot {
    u64 hash; // 0 marks a slot with nothing in it
    HashKey key;
    isize value;
} HashSlot;

typedef struct HashMap {
    HashMapKind kind;
    HashSlot *slots; // `cap` slots, a power of two; NULL while empty
    isize cap;
    isize len;
} HashMap;

static inline HashKey hashkey_str(Str s) {
    return (HashKey){s.ptr, (u64)s.len};
}

static inline HashKey hashkey_int(u64 n) {
    return (HashKey){NULL, n};
}

// An empty map of `kind`. Nothing is allocated until the first put.
void hashmap_init(HashMap *m, HashMapKind kind);

// Sets the value of `key` to `value`, adding the key if it is not there.
// CX_ERR_OOM, with the map as it was, if the table cannot grow.
MUST_CHECK Status hashmap_put(Arena *a, HashMap *m, HashKey key, isize value);

// True, with the value in `*out`, if `key` is in the map; else false and
// `*out` is 0.
bool hashmap_get(const HashMap *m, HashKey key, isize *out);

#endif
