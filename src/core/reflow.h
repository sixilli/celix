// Reflow: filling text to a width, as a paragraph of prose is wrapped.
#ifndef CELIX_CORE_REFLOW_H
#define CELIX_CORE_REFLOW_H

#include "base/base.h"
#include "mem/arena.h"

// `text` with each paragraph filled to at most `width` display columns,
// built in `a`. Lines made only of spaces and tabs separate paragraphs and
// are kept as they are (without a trailing carriage return). A paragraph
// keeps the indentation of its first line on every line; its words are
// joined by single spaces, and a word wider than the room stands alone on
// a line. A tab in the indentation counts to the next multiple of
// `tab_width`. Lines read from `text` end in "\n" or "\r\n"; those written
// end in `eol`. Whether `text` ends in a line break is kept.
// Requires width >= 1 and tab_width >= 1.
MUST_CHECK Status reflow_text(Arena *a, Str text, isize width, i32 tab_width, Str eol, Str *out);

#endif
