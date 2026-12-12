#include "editor/inlay_hints.h"

#include "core/str.h"

#include "test.h"

// A server's hints become virtual text in order of place, those at one place
// in the order given: places past the end or inside a character are pulled
// back, labels lose what cannot be drawn, long ones are cut, and no more
// than INLAY_HINTS_MAX are kept.
static void test_inlay_hints_set(RopePool *pool, Arena *scratch) {
    static InlayHint many[INLAY_HINTS_MAX + 5];
    char long_label[61];
    InlayHints h = {0};
    InlayHint hints[5];
    Rope r;
    u64 generation;
    isize i;

    memset(long_label, 'a', 60);
    long_label[60] = 0;
    hints[0] = (InlayHint){99, S("end"), INLAY_HINT_OTHER, false, false};
    hints[1] = (InlayHint){1, S("x\ty"), INLAY_HINT_TYPE, true, false};
    hints[2] = (InlayHint){0, S("\xCC\x81"), INLAY_HINT_OTHER, false, false}; // nothing drawable
    hints[3] = (InlayHint){1, S("then"), INLAY_HINT_PARAMETER, false, true};
    hints[4] = (InlayHint){0, str_from_cstr(long_label), INLAY_HINT_OTHER, false, false};
    CHECK(rope_from_str(pool, S("ab\ncd"), &r) == CX_OK);
    CHECK(inlay_hints_set(&h, scratch, hints, 5, r, false) == CX_OK && h.count == 4);
    CHECK(h.items[0].pos == 0 && h.items[0].columns == INLAY_HINT_COLUMNS_MAX);
    CHECK(str_ends_with(h.items[0].text, S("a\xE2\x80\xA6")));
    CHECK(h.items[1].pos == 1 && str_eq(h.items[1].text, S(" x y")) && h.items[1].columns == 4);
    CHECK(h.items[1].kind == INLAY_HINT_TYPE);
    CHECK(h.items[2].pos == 1 && str_eq(h.items[2].text, S("then ")) && h.items[2].columns == 5);
    CHECK(h.items[3].pos == 5 && str_eq(h.items[3].text, S("end")));
    rope_release(&r);

    CHECK(rope_from_str(pool,
                        S("\xE6\x97\xA5"
                          "b"),
                        &r) == CX_OK);
    CHECK(inlay_hints_set(&h, scratch, hints + 1, 1, r, false) == CX_OK && h.items[0].pos == 0);
    for (i = 0; i < INLAY_HINTS_MAX + 5; i++) many[i] = (InlayHint){i % 4, S("h"), 0, false, false};
    CHECK(inlay_hints_set(&h, scratch, many, INLAY_HINTS_MAX + 5, r, false) == CX_OK);
    CHECK(h.count == INLAY_HINTS_MAX && h.items[h.count - 1].pos == 3);

    // Views keep what they worked out of the hints by the generation.
    generation = h.generation;
    inlay_hints_clear(&h);
    CHECK(h.count == 0 && h.generation > generation);
    generation = h.generation;
    inlay_hints_clear(&h);
    CHECK(h.generation == generation);
    rope_release(&r);
    inlay_hints_destroy(&h);
}

// An edit drops the hints of the lines it touches and moves the rest.
static void test_inlay_hints_edit(RopePool *pool, Arena *scratch) {
    static const isize PLACES[] = {1, 4, 7, 8};
    InlayHints h = {0};
    InlayHint hints[4];
    ChangeSet cs = {0};
    Rope r;
    isize i;

    CHECK(rope_from_str(pool, S("ab\ncd\nef"), &r) == CX_OK);
    for (i = 0; i < 4; i++) hints[i] = (InlayHint){PLACES[i], S("h"), 0, false, false};

    // Typing on the second line.
    CHECK(inlay_hints_set(&h, scratch, hints, 4, r, false) == CX_OK);
    CHECK(changeset_retain(scratch, &cs, 4) == CX_OK &&
          changeset_insert(scratch, &cs, S("X")) == CX_OK &&
          changeset_retain(scratch, &cs, 4) == CX_OK);
    CHECK(inlay_hints_edit(&h, r, &cs) == 4);
    CHECK(h.count == 3 && h.items[0].pos == 1 && h.items[1].pos == 8 && h.items[2].pos == 9);

    // Joining the first two lines.
    cs = (ChangeSet){0};
    CHECK(inlay_hints_set(&h, scratch, hints, 4, r, false) == CX_OK);
    CHECK(changeset_retain(scratch, &cs, 1) == CX_OK &&
          changeset_delete(scratch, &cs, 3) == CX_OK && changeset_retain(scratch, &cs, 4) == CX_OK);
    CHECK(inlay_hints_edit(&h, r, &cs) == 1);
    CHECK(h.count == 2 && h.items[0].pos == 4 && h.items[1].pos == 5);
    rope_release(&r);
    inlay_hints_destroy(&h);
}

void test_inlay_hints(void) {
    Arena nodes, scratch;
    RopePool pool;
    CHECK(arena_init(&nodes, MB(1)) == CX_OK && arena_init(&scratch, MB(4)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    test_inlay_hints_set(&pool, &scratch);
    test_inlay_hints_edit(&pool, &scratch);
    arena_destroy(&scratch);
    arena_destroy(&nodes);
}
