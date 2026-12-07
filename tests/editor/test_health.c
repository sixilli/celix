#include "editor/health.h"

#include "test.h"

void test_health(void) {
    Arena perm, scratch;
    Health h;
    usize scratch_before;

    CHECK(arena_init(&perm, MB(1)) == CX_OK);
    CHECK(arena_init(&scratch, MB(4)) == CX_OK);
    scratch_before = scratch.used;

    CHECK(health_probe(&h, &perm, &scratch) == CX_OK);
    CHECK(scratch.used == scratch_before);
    arena_destroy(&perm);
    arena_destroy(&scratch);
}
