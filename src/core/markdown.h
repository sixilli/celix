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

#endif
