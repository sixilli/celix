#include "editor/semantic_tokens.h"

#include "core/str.h"

#include "test.h"

static bool spans_are(const SemanticTokens *t, const SemanticSpan *want, isize count) {
    isize i;
    bool same = t->count == count;
    for (i = 0; same && i < count; i++) {
        same = t->items[i].from == want[i].from && t->items[i].to == want[i].to &&
               t->items[i].scope == want[i].scope;
    }
    if (!same) {
        for (i = 0; i < t->count; i++) {
            fprintf(stderr, "  [%d, %d) %d\n", (int)t->items[i].from, (int)t->items[i].to,
                    t->items[i].scope);
        }
    }
    return same;
}

void test_semantic_tokens(void) {
    SemanticTokens t = {0};
    Arena scratch;
    ChangeSet cs = {0};
    u8 scopes[12];
    u64 stamp;

    CHECK(arena_init(&scratch, MB(1)) == CX_OK);

    {
        // Overlaps are cut and tokens of no style left out.
        static const SemanticSpan SPANS[] = {{0, 3, 1}, {2, 5, 2}, {3, 4, 3}, {6, 8, 0},
                                             {8, 10, 4}};
        static const SemanticSpan WANT[] = {{0, 3, 1}, {3, 5, 2}, {8, 10, 4}};
        CHECK(semantic_tokens_set(&t, SPANS, 5) == CX_OK);
        CHECK(spans_are(&t, WANT, 3));
    }

    {
        // Painted over what is there, inside [from, to) only.
        static const u8 WANT[] = {1, 2, 2, 9, 9, 9, 4, 4, 9, 9};
        memset(scopes, 9, sizeof scopes);
        semantic_tokens_paint(&t, scopes, 2, 12);
        CHECK(memcmp(scopes, WANT, sizeof WANT) == 0);
    }

    {
        // In a text of 12 bytes, "xy" is put at 4 (inside [3, 5)) and byte 11
        // is deleted.
        static const SemanticSpan WANT[] = {{0, 3, 1}, {10, 12, 4}};
        CHECK(changeset_retain(&scratch, &cs, 4) == CX_OK);
        CHECK(changeset_insert(&scratch, &cs, S("xy")) == CX_OK);
        CHECK(changeset_retain(&scratch, &cs, 7) == CX_OK);
        CHECK(changeset_delete(&scratch, &cs, 1) == CX_OK);
        semantic_tokens_edit(&t, &cs);
        CHECK(spans_are(&t, WANT, 2));
    }

    {
        // Text put at either end of a token touches it; text next to that
        // does not.
        static const SemanticSpan SPANS[] = {{2, 4, 1}, {6, 8, 2}};
        static const SemanticSpan WANT[] = {{7, 9, 2}};
        ChangeSet at_end = {0};
        CHECK(semantic_tokens_set(&t, SPANS, 2) == CX_OK);
        CHECK(changeset_retain(&scratch, &at_end, 4) == CX_OK);
        CHECK(changeset_insert(&scratch, &at_end, S("z")) == CX_OK);
        CHECK(changeset_retain(&scratch, &at_end, 6) == CX_OK);
        semantic_tokens_edit(&t, &at_end);
        CHECK(spans_are(&t, WANT, 1));
    }

    {
        // The answer is kept, with its name if not too long, and each keeping
        // is told apart.
        static const u32 ANSWER[] = {1, 2, 3, 4, 5};
        u8 long_id[SEMANTIC_TOKENS_ID_MAX + 1];
        stamp = t.answer_stamp;
        CHECK(semantic_tokens_keep(&t, S("r1"), ANSWER, 5) == CX_OK);
        CHECK(t.answer_count == 5 && t.answer[4] == 5 && t.answer_stamp != stamp);
        CHECK(str_eq((Str){t.answer_id, t.answer_id_len}, S("r1")));
        memset(long_id, 'a', sizeof long_id);
        CHECK(semantic_tokens_keep(&t, (Str){long_id, (isize)sizeof long_id}, ANSWER, 5) ==
              CX_OK);
        CHECK(t.answer_id_len == 0);
        stamp = t.answer_stamp;
        semantic_tokens_forget(&t);
        CHECK(t.count == 0 && t.answer_count == 0 && t.answer_stamp != stamp);
    }

    semantic_tokens_destroy(&t);
    arena_destroy(&scratch);
}
