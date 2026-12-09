// Comment: what toggling a language's comment tokens does to some text,
// given as edits for the caller to apply. Which tokens a language has is
// the caller's to know.
#ifndef CELIX_CORE_COMMENT_H
#define CELIX_CORE_COMMENT_H

#include "base/base.h"
#include "core/changeset.h"
#include "core/rope.h"
#include "mem/arena.h"

// Toggles line comments on lines `first` to `last` of `text`, taken as one
// block. Lines holding only blanks are left alone. If every other line
// starts, after its indentation, with `token`, the token is taken off each,
// with one space after it if there is one. Otherwise each gets the token and
// a space, all at the smallest indentation among them, counted in bytes.
// The edits are appended to `out` in ascending order; their text is in `a`.
// Requires a non-empty `token` and first <= last <= text.newlines.
MUST_CHECK Status comment_toggle_lines(Arena *a, Rope text, isize first, isize last, Str token,
                                       TextEdits *out);

// Toggles a block comment on [from, to) of `text`, leaving out the blanks
// and line breaks at either end. If what is left starts with `start` and,
// after it, ends with `end`, they are taken off, each with one space on its
// inner side if there is one. Otherwise it is wrapped in `start` and a
// space, and a space and `end`. A range of nothing but blanks is left
// alone. The edits are appended to `out` in ascending order; their text is
// in `a`. Requires non-empty tokens and 0 <= from <= to <= text.len.
MUST_CHECK Status comment_toggle_block(Arena *a, Rope text, isize from, isize to, Str start,
                                       Str end, TextEdits *out);

#endif
