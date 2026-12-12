#include "editor/code_lens.h"

#include "core/str.h"

#include "test.h"

// A server's lenses are kept in order of place, those at one place in the
// order given, each named by an id of its own, and no more than
// CODE_LENS_MAX; one resolved takes its command's title and text.
static void test_code_lens_set(Arena *scratch) {
    static CodeLens many[CODE_LENS_MAX + 3];
    CodeLenses l = {0};
    CodeLens lenses[3];
    CodeLens *found;
    u64 generation;
    isize i;

    lenses[0] = (CodeLens){7, 0, S("Run"), S("{\"a\":1}"), false, false};
    lenses[1] = (CodeLens){2, 0, {0}, S("{\"b\":2}"), false, false};
    lenses[2] = (CodeLens){7, 0, S("Debug"), S("{\"c\":3}"), false, false};
    CHECK(code_lens_set(&l, scratch, lenses, 3) == CX_OK && l.count == 3);
    CHECK(l.items[0].pos == 2 && l.items[0].title.len == 0);
    CHECK(str_eq(l.items[1].title, S("Run")) && str_eq(l.items[2].title, S("Debug")));
    CHECK(l.items[0].id != l.items[1].id && l.items[1].id != l.items[2].id);
    CHECK(l.items[1].title.ptr != lenses[0].title.ptr); // copied

    found = code_lens_find(&l, l.items[0].id);
    generation = l.generation;
    CHECK(found == &l.items[0]);
    found->resolving = true;
    CHECK(code_lens_resolved(&l, found, S("2 references"), S("{\"b\":3}")) == CX_OK);
    CHECK(str_eq(found->title, S("2 references")) && str_eq(found->json, S("{\"b\":3}")));
    CHECK(!found->resolving && l.generation > generation);

    // A new answer: the old ids name nothing.
    i = l.items[0].id;
    CHECK(code_lens_set(&l, scratch, lenses, 1) == CX_OK && !code_lens_find(&l, (u32)i));
    for (i = 0; i < CODE_LENS_MAX + 3; i++) many[i] = (CodeLens){i % 5, 0, S("x"), S("{}"), 0, 0};
    CHECK(code_lens_set(&l, scratch, many, CODE_LENS_MAX + 3) == CX_OK);
    CHECK(l.count == CODE_LENS_MAX && l.items[l.count - 1].pos == 4);
    code_lens_destroy(&l);
}

// An edit drops the lenses of the lines it touches and moves the rest.
static void test_code_lens_edit(RopePool *pool, Arena *scratch) {
    CodeLenses l = {0};
    CodeLens lenses[3];
    ChangeSet cs = {0};
    Rope r;
    u64 generation;

    CHECK(rope_from_str(pool, S("ab\ncd\nef"), &r) == CX_OK);
    lenses[0] = (CodeLens){0, 0, S("one"), S("{}"), false, false};
    lenses[1] = (CodeLens){3, 0, S("two"), S("{}"), false, false};
    lenses[2] = (CodeLens){6, 0, S("three"), S("{}"), false, false};
    CHECK(code_lens_set(&l, scratch, lenses, 3) == CX_OK);
    generation = l.generation;
    CHECK(changeset_retain(scratch, &cs, 4) == CX_OK &&
          changeset_insert(scratch, &cs, S("XY")) == CX_OK &&
          changeset_retain(scratch, &cs, 4) == CX_OK);
    code_lens_edit(&l, r, &cs);
    CHECK(l.count == 2 && l.items[0].pos == 0 && l.items[1].pos == 8);
    CHECK(str_eq(l.items[1].title, S("three")) && l.generation > generation);
    rope_release(&r);
    code_lens_destroy(&l);
}

void test_code_lens(void) {
    Arena nodes, scratch;
    RopePool pool;
    CHECK(arena_init(&nodes, MB(1)) == CX_OK && arena_init(&scratch, MB(4)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    test_code_lens_set(&scratch);
    test_code_lens_edit(&pool, &scratch);
    arena_destroy(&scratch);
    arena_destroy(&nodes);
}
