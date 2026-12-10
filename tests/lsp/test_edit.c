#include "lsp/edit.h"

#include "core/str.h"
#include "test.h"

typedef struct Fixture {
    Arena nodes;
    Arena work;
    RopePool pool;
} Fixture;

// Resolves `edits` against `before` and applies them: true if that gives
// `after`.
static bool gives(Fixture *f, const char *before, LspEncoding encoding, TextLineEnding ending,
                  const LspEdit *edits, isize count, const char *after) {
    Rope text, result = {0};
    TextEdit *resolved;
    ChangeSet cs;
    Str got = {0};
    bool same;
    arena_reset(&f->work);
    if (rope_from_str(&f->pool, str_from_cstr(before), &text) != CX_OK) return false;
    same = lsp_edit_resolve(&f->work, text, encoding, ending, edits, count, &resolved) == CX_OK &&
           changeset_from_edits(&f->work, text.len, resolved, count, &cs) == CX_OK &&
           changeset_apply(&cs, text, &result) == CX_OK;
    if (same) {
        same = rope_to_str(&f->work, result, &got) == CX_OK && str_eq(got, str_from_cstr(after));
        rope_release(&result);
    }
    if (!same) fprintf(stderr, "  got \"%.*s\"\n", (int)got.len, (const char *)got.ptr);
    rope_release(&text);
    return same;
}

static LspEdit edit(isize line, isize from, isize end_line, isize to, const char *text) {
    LspEdit e = {{{line, from}, {end_line, to}}, {(const u8 *)text, (isize)strlen(text)}};
    return e;
}

void test_edit(void) {
    Fixture f;
    CHECK(arena_init(&f.nodes, MB(4)) == CX_OK && arena_init(&f.work, MB(4)) == CX_OK);
    rope_pool_init(&f.pool, &f.nodes);

    // In any order. Inserts at one place keep the server's order, and go
    // before a replacement that starts there.
    {
        LspEdit edits[] = {
            edit(1, 0, 1, 5, "3"), edit(0, 0, 0, 3, "1"), edit(0, 4, 0, 4, "a"),
            edit(0, 4, 0, 4, "b"), edit(0, 0, 0, 0, "<"),
        };
        CHECK(gives(&f, "one two\nthree\n", LSP_ENCODING_UTF8, TEXT_LINE_ENDING_LF, edits,
                    ARRAY_COUNT(edits), "<1 abtwo\n3\n"));
    }
    // A character outside the basic plane counts two in UTF-16.
    {
        LspEdit edits[] = {edit(0, 2, 0, 3, "y")};
        CHECK(gives(&f, "\xF0\x9F\x98\x80x = 1;\n", LSP_ENCODING_UTF16, TEXT_LINE_ENDING_LF, edits,
                    1, "\xF0\x9F\x98\x80y = 1;\n"));
    }
    // An edit past a line's end stops at the end, before the line break.
    {
        LspEdit edits[] = {edit(0, 1, 0, 99, "Z")};
        CHECK(gives(&f, "ab\r\ncd\r\n", LSP_ENCODING_UTF16, TEXT_LINE_ENDING_CRLF, edits, 1,
                    "aZ\r\ncd\r\n"));
    }
    // Text with line feeds goes into a CRLF document with its line breaks.
    {
        LspEdit edits[] = {edit(1, 0, 1, 0, "x\ny\n")};
        CHECK(gives(&f, "a\r\nb\r\n", LSP_ENCODING_UTF8, TEXT_LINE_ENDING_CRLF, edits, 1,
                    "a\r\nx\r\ny\r\nb\r\n"));
    }
    // Edits that overlap, or a range backwards, are refused.
    {
        LspEdit overlap[] = {edit(0, 2, 0, 4, "x"), edit(0, 0, 0, 3, "y")};
        LspEdit backwards[] = {edit(0, 3, 0, 1, "x")};
        Rope text;
        TextEdit stale, *out = &stale;
        CHECK(rope_from_str(&f.pool, S("abcdef\n"), &text) == CX_OK);
        CHECK(lsp_edit_resolve(&f.work, text, LSP_ENCODING_UTF8, TEXT_LINE_ENDING_LF, overlap, 2,
                               &out) == CX_ERR_INVALID_ARG &&
              out == NULL);
        CHECK(lsp_edit_resolve(&f.work, text, LSP_ENCODING_UTF8, TEXT_LINE_ENDING_LF, backwards, 1,
                               &out) == CX_ERR_INVALID_ARG);
        rope_release(&text);
    }

    CHECK(rope_pool_live_nodes(&f.pool) == 0);
    rope_pool_destroy(&f.pool);
    arena_destroy(&f.work);
    arena_destroy(&f.nodes);
}
