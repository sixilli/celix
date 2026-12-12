#include "core/str_id.h"

#include "core/str.h"

void str_id_init(StrIdTable *t, Arena *a) {
    *t = (StrIdTable){.arena = a};
    hashmap_init(&t->by_text, HASHMAP_STR);
}

Status str_id_intern(StrIdTable *t, Str s, StrId *out) {
    isize found;
    Str copy;
    Status st;
    *out = 0;
    if (hashmap_get(&t->by_text, hashkey_str(s), &found)) {
        *out = (StrId)found;
        return CX_OK;
    }
    if (t->strings.len > (isize)UINT32_MAX) return CX_ERR_OVERFLOW;
    TRY(str_copy(t->arena, s, &copy));
    TRY(ARRAY_PUSH(t->arena, &t->strings, &copy));
    st = hashmap_put(t->arena, &t->by_text, hashkey_str(copy), t->strings.len - 1);
    if (st != CX_OK) {
        t->strings.len--;
        return st;
    }
    *out = (StrId)(t->strings.len - 1);
    return CX_OK;
}

bool str_id_find(const StrIdTable *t, Str s, StrId *out) {
    isize found;
    bool has = hashmap_get(&t->by_text, hashkey_str(s), &found);
    *out = has ? (StrId)found : 0;
    return has;
}

Str str_id_str(const StrIdTable *t, StrId id) {
    ASSERT((isize)id < t->strings.len);
    return t->strings.items[id];
}
