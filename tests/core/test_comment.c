#include "core/comment.h"

#include "core/str.h"

#include "test.h"

// The text `before` becomes once the edits from toggling are applied:
// line comments on lines `first` to `last` with `token`, or, if `token` is
// empty, a block comment on [first, last) with "/*" and "*/".
static bool toggles_to(Arena *scratch, RopePool *pool, const char *before, isize first,
                       isize last, Str token, const char *after) {
    ArenaMark mark = arena_mark(scratch);
    TextEdits edits = {0};
    ChangeSet cs;
    Rope r, changed = {0};
    Str flat = {0};
    bool ok = rope_from_str(pool, str_from_cstr(before), &r) == CX_OK;
    if (ok && token.len > 0) {
        ok = comment_toggle_lines(scratch, r, first, last, token, &edits) == CX_OK;
    } else if (ok) {
        ok = comment_toggle_block(scratch, r, first, last, S("/*"), S("*/"), &edits) == CX_OK;
    }
    ok = ok && changeset_from_edits(scratch, r.len, edits.items, edits.len, &cs) == CX_OK &&
         changeset_apply(&cs, r, &changed) == CX_OK;
    if (ok) {
        ok = rope_to_str(scratch, changed, &flat) == CX_OK && str_eq(flat, str_from_cstr(after));
        if (!ok) {
            fprintf(stderr, "  \"%s\" became \"%.*s\"\n", before, (int)flat.len,
                    (const char *)flat.ptr);
        }
        rope_release(&changed);
    }
    rope_release(&r);
    arena_rewind(mark);
    return ok;
}

static void test_comment_lines(Arena *scratch, RopePool *pool) {
    Str slashes = S("//");
    // Commenting puts the token and a space at the smallest indentation;
    // blank lines are left alone.
    CHECK(toggles_to(scratch, pool, "line\n", 0, 0, slashes, "// line\n"));
    CHECK(toggles_to(scratch, pool, "    a\n\n  b\n   \n", 0, 3, slashes,
                     "  //   a\n\n  // b\n   \n"));
    // All commented: taken off, with one space after each token if there is one.
    CHECK(toggles_to(scratch, pool, "  // a\n\n  //b\n  //  c", 0, 3, slashes, "  a\n\n  b\n   c"));
    // A mix: every line is commented, the commented ones again.
    CHECK(toggles_to(scratch, pool, "// a\nb\r\n", 0, 1, slashes, "// // a\n// b\r\n"));
    // Only the lines asked for; nothing at all for blank ones.
    CHECK(toggles_to(scratch, pool, "a\nb\nc\n", 1, 1, S("#"), "a\n# b\nc\n"));
    CHECK(toggles_to(scratch, pool, "\n  \n", 0, 1, slashes, "\n  \n"));
    // A token alone on its line is commented, and comes off whole.
    CHECK(toggles_to(scratch, pool, "\t//\n", 0, 0, slashes, "\t\n"));
}

static void test_comment_block(Arena *scratch, RopePool *pool) {
    // Wrapped inside the blanks and line breaks at either end.
    CHECK(toggles_to(scratch, pool, "int x;\n", 0, 7, (Str){0}, "/* int x; */\n"));
    CHECK(toggles_to(scratch, pool, "a  b c\n", 1, 6, (Str){0}, "a  /* b c */\n"));
    // Unwrapped, with a space inside each token if there is one.
    CHECK(toggles_to(scratch, pool, "  /* int x; */\n", 0, 15, (Str){0}, "  int x;\n"));
    CHECK(toggles_to(scratch, pool, "/*x*/", 0, 5, (Str){0}, "x"));
    CHECK(toggles_to(scratch, pool, "/* */", 0, 5, (Str){0}, ""));
    // The tokens may not share bytes: "/*/" is not a comment.
    CHECK(toggles_to(scratch, pool, "/*/", 0, 3, (Str){0}, "/* /*/ */"));
    CHECK(toggles_to(scratch, pool, " \n ", 0, 3, (Str){0}, " \n "));
}

void test_comment(void) {
    Arena scratch, nodes;
    RopePool pool;

    CHECK(arena_init(&scratch, MB(4)) == CX_OK);
    CHECK(arena_init(&nodes, MB(4)) == CX_OK);
    rope_pool_init(&pool, &nodes);

    test_comment_lines(&scratch, &pool);
    test_comment_block(&scratch, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&scratch);
}
