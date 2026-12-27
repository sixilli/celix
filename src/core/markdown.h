// Markdown: text written in Markdown, as language servers send it, made
// fit to be shown as plain text.
#ifndef CELIX_CORE_MARKDOWN_H
#define CELIX_CORE_MARKDOWN_H

#include "base/base.h"
#include "core/strbuf.h"
#include "mem/arena.h"

// Appends `text` to `out` as the contents of a table cell: each "|" is
// written "\|", so that it does not end the cell.
MUST_CHECK Status markdown_append_cell(StrBuf *out, Str text);

// `text` without the lines that open and close a fenced code block: a run
// of three or more backticks or tildes after at most three spaces, and
// whatever follows on that line (the code's language). Every other line is
// kept as it is, emphasis, headings and all. Lines end in "\n" or "\r\n".
// `text` itself if it has no such line, otherwise a copy built in `a`.
MUST_CHECK Status markdown_to_text(Arena *a, Str text, Str *out);

// Kinds of styled regions produced by markdown_parse.
typedef enum MarkdownKind {
    MARKDOWN_CODE_BLOCK,
    MARKDOWN_CODE_INLINE,
    MARKDOWN_HEADING,
    MARKDOWN_BOLD,
    MARKDOWN_ITALIC,
    MARKDOWN_LINK,
    MARKDOWN_QUOTE,
    MARKDOWN_RULE
} MarkdownKind;

// A byte range [from, to) in MarkdownDoc.text styled as `kind`.
typedef struct MarkdownSpan {
    isize from;
    isize to;
    MarkdownKind kind;
} MarkdownSpan;

// Markdown rendered to plain UTF-8 text (with "\n" line breaks) and the spans
// that describe its styling.
typedef struct MarkdownDoc {
    Str text;
    MarkdownSpan *spans;
    isize span_count;
} MarkdownDoc;

// Parses `md` into plain text and styling spans allocated in `a`. Line breaks
// ("\r\n", "\r", "\n") are normalized to "\n" so every span offset matches
// `out->text` byte for byte. On failure `*out` is zeroed.
MUST_CHECK Status markdown_parse(Arena *a, Str md, MarkdownDoc *out);

#endif
