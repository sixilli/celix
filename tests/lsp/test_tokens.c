#include "lsp/tokens.h"

#include "core/str.h"
#include "test.h"

static bool token_is(const LspToken *t, isize from, isize to, u32 type, u32 modifiers) {
    if (t->from != from || t->to != to || t->type != type || t->modifiers != modifiers) {
        fprintf(stderr, "  token [%d, %d) %u/%u\n", (int)t->from, (int)t->to, t->type,
                t->modifiers);
        return false;
    }
    return true;
}

void test_tokens(void) {
    static const char TEXT[] = "int a;\n"         // line 0: bytes 0..6
                               "\xC3\xA9 b c\n"   // line 1: e-acute (1 unit), b at 10, c at 12
                               "\xF0\x9F\x98\x80" // line 2: an emoji (2 units), then x
                               "x\n";
    Arena nodes, a;
    RopePool pool;
    Rope r;
    LspToken *tokens;
    u32 *made;
    isize n;

    CHECK(arena_init(&nodes, MB(4)) == CX_OK);
    CHECK(arena_init(&a, MB(4)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    CHECK(rope_from_str(&pool, str_from_cstr(TEXT), &r) == CX_OK);

    {
        // Places count from the token before on its line, and from the line's
        // start on another; UTF-16 units become bytes; a token that runs past
        // its line ends there; one of no length and those past the last line
        // are left out.
        static const u32 DATA[] = {
            0, 0, 3, 1, 0,  // "int"
            0, 4, 1, 0, 2,  // "a"
            1, 2, 1, 0, 0,  // "b", after the e-acute
            0, 2, 9, 2, 1,  // "c", cut at its line's end
            0, 1, 0, 0, 0,  // no length
            1, 2, 1, 3, 0,  // "x", after the emoji
            5, 0, 1, 0, 0}; // past the last line
        CHECK(lsp_tokens_decode(&a, r, LSP_ENCODING_UTF16, DATA, (isize)ARRAY_COUNT(DATA), 4,
                                &tokens, &n) == CX_OK);
        CHECK(n == 5);
        if (n == 5) {
            CHECK(token_is(&tokens[0], 0, 3, 1, 0));
            CHECK(token_is(&tokens[1], 4, 5, 0, 2));
            CHECK(token_is(&tokens[2], 10, 11, 0, 0));
            CHECK(token_is(&tokens[3], 12, 13, 2, 1));
            CHECK(token_is(&tokens[4], 18, 19, 3, 0));
        }
        // In UTF-8 the e-acute is two.
        CHECK(lsp_tokens_decode(&a, r, LSP_ENCODING_UTF8, DATA + 10, 5, 4, &tokens, &n) == CX_OK);
        CHECK(n == 1 && token_is(&tokens[0], 9, 10, 0, 0));
    }

    {
        // What a server can get wrong is a status, and leaves nothing.
        static const u32 BAD_TYPE[] = {0, 0, 3, 4, 0};
        static const u32 HUGE[] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0, 0,
                                   0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0, 0};
        CHECK(lsp_tokens_decode(&a, r, LSP_ENCODING_UTF16, BAD_TYPE, 4, 4, &tokens, &n) ==
              CX_ERR_INVALID_ARG);
        CHECK(tokens == NULL && n == 0);
        CHECK(lsp_tokens_decode(&a, r, LSP_ENCODING_UTF16, BAD_TYPE, 5, 4, &tokens, &n) ==
              CX_ERR_INVALID_ARG);
        CHECK(lsp_tokens_decode(&a, r, LSP_ENCODING_UTF16, HUGE, 10, 4, &tokens, &n) == CX_OK);
        CHECK(n == 0);
    }

    {
        // Edits are made to the numbers as they were, in any order.
        static const u32 DATA[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        static const u32 NEW[] = {20, 21};
        static const u32 FRONT[] = {0};
        LspTokenEdit edits[] = {{5, 2, NEW, 2}, {0, 0, FRONT, 1}, {10, 0, NULL, 0}};
        LspTokenEdit overlap[] = {{2, 3, NULL, 0}, {4, 1, NULL, 0}};
        LspTokenEdit past[] = {{8, 3, NULL, 0}};
        static const u32 WANT[] = {0, 1, 2, 3, 4, 5, 20, 21, 8, 9, 10};
        CHECK(lsp_tokens_apply_edits(&a, DATA, 10, edits, 3, &made, &n) == CX_OK);
        CHECK(n == 11 && made && memcmp(made, WANT, sizeof WANT) == 0);
        CHECK(lsp_tokens_apply_edits(&a, DATA, 10, overlap, 2, &made, &n) == CX_ERR_INVALID_ARG);
        CHECK(made == NULL && n == 0);
        CHECK(lsp_tokens_apply_edits(&a, DATA, 10, past, 1, &made, &n) == CX_ERR_INVALID_ARG);
    }

    arena_destroy(&a);
    arena_destroy(&nodes);
}
