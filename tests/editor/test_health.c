#include "editor/health.h"

#include "core/str.h"

#include "test.h"

void test_health(void) {
    Arena perm, scratch;
    Health h;
    StrBuf out;
    usize scratch_before;

    CHECK(arena_init(&perm, MB(1)) == CX_OK);
    CHECK(arena_init(&scratch, MB(4)) == CX_OK);
    scratch_before = scratch.used;

    CHECK(health_probe(&h, &perm, &scratch) == CX_OK);
    CHECK(scratch.used == scratch_before);
    strbuf_init(&out, &perm);
    CHECK(health_append(&h, &out) == CX_OK);
    CHECK(str_starts_with(strbuf_str(&out), S("celix health\n")));
    CHECK(str_find(strbuf_str(&out), S("clipboard")) >= 0);
    arena_destroy(&perm);
    arena_destroy(&scratch);
}
