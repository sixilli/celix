#include "editor/health.h"

#include "core/str.h"

#include "editor_fixture.h"
#include "test.h"

static void test_health_background(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }
    CHECK(!f.ed.health_probed && !f.ed.clipboard.probed);
    CHECK(editor_probe_health_soon(&f.ed) == CX_OK);
    CHECK(f.ed.health_job != NULL);
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(f.ed.health_probed && f.ed.clipboard.probed && f.ed.health_job == NULL);
    fixture_end(&f);
}

static void test_health_cancel_on_destroy(void) {
    static Fixture f; // too big for the stack
    if (!fixture_start(&f)) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }
    CHECK(editor_probe_health_soon(&f.ed) == CX_OK);
    fixture_end(&f);
}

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
    CHECK(h.clipboard_tools.probed);
    strbuf_init(&out, &perm);
    CHECK(health_append(&h, &out) == CX_OK);
    CHECK(str_starts_with(strbuf_str(&out), S("celix health\n")));
    CHECK(str_find(strbuf_str(&out), S("clipboard")) >= 0);
    arena_destroy(&perm);
    arena_destroy(&scratch);

    test_health_background();
    test_health_cancel_on_destroy();
}
