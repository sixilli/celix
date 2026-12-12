#include "core/hashmap.h"

enum { HASHMAP_FIRST_CAP = 16 };

// FNV-1a over the bytes of a string key, or the integer itself, then mixed so
// that the low bits, which pick the slot, depend on all of it. Never 0.
static u64 hash_key(HashMapKind kind, HashKey key) {
    u64 h = 0xCBF29CE484222325ULL;
    if (kind == HASHMAP_STR) {
        u64 i;
        for (i = 0; i < key.word; i++) h = (h ^ key.ptr[i]) * 0x100000001B3ULL;
        h ^= key.word;
    } else {
        h = key.word;
    }
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return (h ^ (h >> 31)) | (1ULL << 63);
}

// The slot holding `key`, or the empty slot where it belongs. The table is
// never full, so the probe ends.
static HashSlot *find_slot(HashSlot *slots, isize cap, HashMapKind kind, u64 hash, HashKey key) {
    usize mask = (usize)cap - 1, i = (usize)hash & mask;
    for (;; i = (i + 1) & mask) {
        HashSlot *s = &slots[i];
        if (s->hash == 0) return s;
        if (s->hash != hash || s->key.word != key.word) continue;
        if (kind == HASHMAP_INT || key.word == 0 ||
            memcmp(s->key.ptr, key.ptr, (usize)key.word) == 0) {
            return s;
        }
    }
}

void hashmap_init(HashMap *m, HashMapKind kind) {
    *m = (HashMap){.kind = kind};
}

Status hashmap_put(Arena *a, HashMap *m, HashKey key, isize value) {
    u64 hash = hash_key(m->kind, key);
    HashSlot *s = NULL;
    if (m->cap > 0) {
        s = find_slot(m->slots, m->cap, m->kind, hash, key);
        if (s->hash != 0) {
            s->value = value;
            return CX_OK;
        }
    }
    if (m->cap == 0 || (m->len + 1) * 4 > m->cap * 3) {
        isize cap = m->cap == 0 ? HASHMAP_FIRST_CAP : m->cap * 2, i;
        HashSlot *slots = ARENA_ARRAY(a, HashSlot, cap);
        if (!slots) return CX_ERR_OOM;
        memset(slots, 0, (usize)cap * sizeof *slots);
        for (i = 0; i < m->cap; i++) {
            if (m->slots[i].hash != 0) {
                *find_slot(slots, cap, m->kind, m->slots[i].hash, m->slots[i].key) = m->slots[i];
            }
        }
        m->slots = slots;
        m->cap = cap;
        s = find_slot(slots, cap, m->kind, hash, key);
    }
    *s = (HashSlot){hash, key, value};
    m->len++;
    return CX_OK;
}

bool hashmap_get(const HashMap *m, HashKey key, isize *out) {
    HashSlot *s;
    *out = 0;
    if (m->cap == 0) return false;
    s = find_slot(m->slots, m->cap, m->kind, hash_key(m->kind, key), key);
    if (s->hash == 0) return false;
    *out = s->value;
    return true;
}
