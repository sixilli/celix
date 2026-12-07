#include "editor/health.h"

#include "test.h"

void test_health(void) {
    Arena perm, scratch;
    Health h;
    usize scratch_before;
    u32 t;

    CHECK(arena_init(&perm, MB(1)) == CX_OK);
    CHECK(arena_init(&scratch, MB(4)) == CX_OK);
    scratch_before = scratch.used;

    CHECK(health_probe(&h, &perm, &scratch) == CX_OK);
    CHECK(h.probed);
    CHECK(scratch.used == scratch_before);
    for (t = 0; t < HEALTH_TOOL_COUNT; t++) {
        CHECK(health_tool_name((HealthTool)t) != NULL);
        CHECK(health_tool_purpose((HealthTool)t) != NULL);
        CHECK(health_has(&h, (HealthTool)t) == (h.path[t].len > 0));
    }

    arena_destroy(&perm);
    arena_destroy(&scratch);
}
