#include "core/markdown.h"

#include "core/str.h"

#include "test.h"

static bool shown_as(Arena *a, const char *text, const char *want) {
    Str out;
    bool ok = markdown_to_text(a, str_from_cstr(text), &out) == CX_OK &&
              str_eq(out, str_from_cstr(want));
    if (!ok) fprintf(stderr, "  shown as \"%.*s\"\n", (int)out.len, (const char *)out.ptr);
    return ok;
}

void test_markdown(void) {
    Arena a;
    Str text = S("**bold** and `code`\n# heading\n"), out;
    if (arena_init(&a, MB(1)) != CX_OK) {
        CHECK(false);
        return;
    }
    // Nothing to drop: the text itself, everything else left alone.
    CHECK(markdown_to_text(&a, text, &out) == CX_OK && out.ptr == text.ptr && out.len == text.len);
    // The fences go, with their language; what they hold stays, and so does
    // a last fence with no line break after it.
    CHECK(shown_as(&a, "```c\nint x;\n```\ntext", "int x;\ntext"));
    CHECK(shown_as(&a, "a\r\n   ~~~~\r\nb\r\n~~~", "a\r\nb\r\n"));
    // Not fences: two backticks, four spaces before them, a backtick inline.
    CHECK(shown_as(&a, "``x``\n    ```\nsay ```\n", "``x``\n    ```\nsay ```\n"));
    {
        StrBuf cell;
        strbuf_init(&cell, &a);
        CHECK(markdown_append_cell(&cell, S("a | b || c")) == CX_OK &&
              str_eq(strbuf_str(&cell), S("a \\| b \\|\\| c")));
    }
    arena_destroy(&a);
}
