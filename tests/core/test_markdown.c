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

static bool parsed_as(Arena *a, const char *md, const char *want, MarkdownDoc *out) {
    bool ok = markdown_parse(a, str_from_cstr(md), out) == CX_OK &&
              str_eq(out->text, str_from_cstr(want));
    if (!ok) {
        fprintf(stderr, "  parsed as \"%.*s\"\n", (int)out->text.len, (const char *)out->text.ptr);
    }
    return ok;
}

static bool span_is(const MarkdownDoc *doc, isize idx, const char *want, MarkdownKind kind) {
    MarkdownSpan sp;
    Str slice;
    bool ok;
    if (idx < 0 || idx >= doc->span_count) {
        fprintf(stderr, "  span %d out of range (%d)\n", (int)idx, (int)doc->span_count);
        return false;
    }
    sp = doc->spans[idx];
    if (sp.from < 0 || sp.to < sp.from || sp.to > doc->text.len) {
        fprintf(stderr, "  span %d invalid [%d, %d)\n", (int)idx, (int)sp.from, (int)sp.to);
        return false;
    }
    slice = (Str){doc->text.ptr + sp.from, sp.to - sp.from};
    ok = sp.kind == kind && str_eq(slice, str_from_cstr(want));
    if (!ok) {
        fprintf(stderr, "  span %d is kind=%d \"%.*s\"\n", (int)idx, (int)sp.kind, (int)slice.len,
                (const char *)slice.ptr);
    }
    return ok;
}

static void test_markdown_parse(Arena *a) {
    MarkdownDoc doc;

    // Empty input.
    CHECK(parsed_as(a, "", "", &doc) && doc.span_count == 0);

    // Fenced code blocks: delimiters stripped, inner lines kept verbatim.
    CHECK(parsed_as(a, "```c\nint x = *a*;\n```\nnext", "int x = *a*;\nnext", &doc));
    CHECK(doc.span_count == 1 && span_is(&doc, 0, "int x = *a*;", MARKDOWN_CODE_BLOCK));

    CHECK(parsed_as(a, "  ~~~\nline1\nline2\n  ~~~\n", "line1\nline2\n", &doc));
    CHECK(doc.span_count == 1 && span_is(&doc, 0, "line1\nline2", MARKDOWN_CODE_BLOCK));

    // Unclosed fence at EOF still produces a code block span.
    CHECK(parsed_as(a, "```\nunclosed", "unclosed", &doc));
    CHECK(doc.span_count == 1 && span_is(&doc, 0, "unclosed", MARKDOWN_CODE_BLOCK));

    // Headings: strip prefix and optional closing hashes, parse inline content.
    CHECK(parsed_as(a, "# Title\n## C#\n### Foo ###\n# Hi `x`", "Title\nC#\nFoo\nHi x", &doc));
    CHECK(doc.span_count == 5);
    CHECK(span_is(&doc, 0, "Title", MARKDOWN_HEADING));
    CHECK(span_is(&doc, 1, "C#", MARKDOWN_HEADING));
    CHECK(span_is(&doc, 2, "Foo", MARKDOWN_HEADING));
    CHECK(span_is(&doc, 3, "Hi x", MARKDOWN_HEADING));
    CHECK(span_is(&doc, 4, "x", MARKDOWN_CODE_INLINE));

    // Horizontal rules.
    CHECK(parsed_as(a, "---\n***\n___\n- - -",
                    "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\n"
                    "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\n"
                    "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\n"
                    "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80",
                    &doc));
    CHECK(doc.span_count == 4);
    CHECK(span_is(&doc, 0, "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80", MARKDOWN_RULE));
    CHECK(span_is(&doc, 3, "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80", MARKDOWN_RULE));

    // Blockquotes with nested inline formatting.
    CHECK(parsed_as(a, "> quoted *word*\n>plain", "\xE2\x94\x82 quoted word\n\xE2\x94\x82 plain",
                    &doc));
    CHECK(doc.span_count == 3);
    CHECK(span_is(&doc, 0, "\xE2\x94\x82 quoted word", MARKDOWN_QUOTE));
    CHECK(span_is(&doc, 1, "word", MARKDOWN_ITALIC));
    CHECK(span_is(&doc, 2, "\xE2\x94\x82 plain", MARKDOWN_QUOTE));

    // Bold, italic and combined emphasis.
    CHECK(parsed_as(a, "**bold** __also__ *ital* _too_ ***both***",
                    "bold also ital too both", &doc));
    CHECK(doc.span_count == 6);
    CHECK(span_is(&doc, 0, "bold", MARKDOWN_BOLD));
    CHECK(span_is(&doc, 1, "also", MARKDOWN_BOLD));
    CHECK(span_is(&doc, 2, "ital", MARKDOWN_ITALIC));
    CHECK(span_is(&doc, 3, "too", MARKDOWN_ITALIC));
    CHECK(span_is(&doc, 4, "both", MARKDOWN_BOLD));
    CHECK(span_is(&doc, 5, "both", MARKDOWN_ITALIC));

    // snake_case identifiers and pointer declarations are never mangled.
    CHECK(parsed_as(a, "snake_case_identifier foo__bar__ int *p, char *q 2 * 3 * 4",
                    "snake_case_identifier foo__bar__ int *p, char *q 2 * 3 * 4", &doc));
    CHECK(doc.span_count == 0);

    // Inline code spans (single/double backticks, CommonMark space stripping).
    CHECK(parsed_as(a, "a `code` ``x `y` z`` ` padded ` `  `",
                    "a code x `y` z padded   ", &doc));
    CHECK(doc.span_count == 4);
    CHECK(span_is(&doc, 0, "code", MARKDOWN_CODE_INLINE));
    CHECK(span_is(&doc, 1, "x `y` z", MARKDOWN_CODE_INLINE));
    CHECK(span_is(&doc, 2, "padded", MARKDOWN_CODE_INLINE));
    CHECK(span_is(&doc, 3, "  ", MARKDOWN_CODE_INLINE));

    // Links (including balanced parens in URL; non-links left literal).
    CHECK(parsed_as(a, "See [docs](https://example.com/a_(b)) and a[0] (1) and [](u).",
                    "See docs and a[0] (1) and [](u).", &doc));
    CHECK(doc.span_count == 1 && span_is(&doc, 0, "docs", MARKDOWN_LINK));

    // Backslash escapes.
    CHECK(parsed_as(a, "\\*a\\* \\`b\\` \\_c\\_ \\\\ \\[d\\](e) \\#f",
                    "*a* `b` _c_ \\ [d](e) #f", &doc));
    CHECK(doc.span_count == 0);

    // CRLF and bare CR normalization keeps span offsets exact.
    CHECK(parsed_as(a, "# Head\r\n\r\n**bold**\r\n> q\r\n",
                    "Head\n\nbold\n\xE2\x94\x82 q\n", &doc));
    CHECK(doc.span_count == 3);
    CHECK(span_is(&doc, 0, "Head", MARKDOWN_HEADING));
    CHECK(span_is(&doc, 1, "bold", MARKDOWN_BOLD));
    CHECK(span_is(&doc, 2, "\xE2\x94\x82 q", MARKDOWN_QUOTE));

    CHECK(parsed_as(a, "a\r*b*", "a\nb", &doc));
    CHECK(doc.span_count == 1 && doc.spans[0].from == 2 && doc.spans[0].to == 3 &&
          span_is(&doc, 0, "b", MARKDOWN_ITALIC));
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
    test_markdown_parse(&a);
    arena_destroy(&a);
}
