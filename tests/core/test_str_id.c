#include "core/str_id.h"

#include "test.h"

void test_str_id(void) {
    Arena a;
    StrIdTable t;
    StrId x, y, z, found;
    u8 buf[4] = {'a', 'b', 'c', 'd'};

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    str_id_init(&t, &a);

    CHECK(!str_id_find(&t, S("one"), &found) && found == 0);
    CHECK(str_id_intern(&t, S("one"), &x) == CX_OK && x == 0);
    CHECK(str_id_intern(&t, S("two"), &y) == CX_OK && y == 1);
    CHECK(str_id_intern(&t, S(""), &z) == CX_OK && z == 2);
    CHECK(str_id_intern(&t, S("one"), &z) == CX_OK && z == x);
    CHECK(str_id_find(&t, S("two"), &found) && found == y);
    CHECK(str_eq(str_id_str(&t, x), S("one")) && str_id_str(&t, 2).len == 0);

    // The table keeps its own copy of what it was given.
    CHECK(str_id_intern(&t, (Str){buf, 4}, &z) == CX_OK);
    buf[0] = 'x';
    CHECK(str_eq(str_id_str(&t, z), S("abcd")));
    CHECK(str_id_find(&t, S("abcd"), &found) && found == z);

    arena_destroy(&a);
}
