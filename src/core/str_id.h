// StrId: a table that gives each distinct string a small number, so that
// strings compare as integers and are kept once. Ids count up from 0 in the
// order the strings were first added.
#ifndef CELIX_CORE_STR_ID_H
#define CELIX_CORE_STR_ID_H

#include "base/base.h"
#include "core/array.h"
#include "core/hashmap.h"
#include "mem/arena.h"

typedef u32 StrId;

// The table copies each string into `a`, which must outlive the table and is
// the one the table grows in; releasing it is the teardown.
typedef struct StrIdTable {
    Arena *arena;
    HashMap by_text;
    ARRAY_OF(Str) strings; // indexed by id
} StrIdTable;

void str_id_init(StrIdTable *t, Arena *a);

// The id of `s`, adding a copy of it to the table if it is new. CX_ERR_OOM,
// with the table as it was, if memory runs out; CX_ERR_OVERFLOW past 2^32
// strings. On failure `*out` is 0.
MUST_CHECK Status str_id_intern(StrIdTable *t, Str s, StrId *out);

// True, with the id in `*out`, if `s` is in the table.
bool str_id_find(const StrIdTable *t, Str s, StrId *out);

// The string with id `id`, which the table gave out. The view lasts as long
// as the arena.
Str str_id_str(const StrIdTable *t, StrId id);

#endif
