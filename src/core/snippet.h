// Snippets, in the syntax of the Language Server Protocol (as TextMate and
// VS Code write them): the text one puts in, and the places of its tab stops
// in that text, for the cursor to be moved through.
#ifndef CELIX_CORE_SNIPPET_H
#define CELIX_CORE_SNIPPET_H

#include "base/base.h"
#include "mem/arena.h"

// One place of a tab stop: [from, to) in the snippet's text is its
// placeholder's text, empty for a bare $1.
typedef struct SnippetStop {
    i64 number; // 0 for the last stop: $0, or the end of the text if there is none
    isize from;
    isize to;
} SnippetStop;

typedef struct Snippet {
    Str text;
    // In the order they are visited: by number from 1 up, the places of one
    // number in the order they are in the text, then those of 0. A number
    // written more than once (a mirror) has a place for each; a bare one
    // after a placeholder of its number has that placeholder's text.
    SnippetStop *stops;
    isize count; // at least 1, since there is always a last stop
} Snippet;

// Parses `snippet` into `out`, in `a`: its tab stops taken out ($1, ${1})
// and their places kept, its placeholders and the defaults of its variables
// put in as their text (${1:name} is name, nested ones too), the first of
// each choice (${1|one,two|} is one), variables with no default by their
// names, and its escapes undone (\$, \}, \\). What is not one of these (a
// lone $, or one never closed) is text as it stands. CX_ERR_OOM only.
MUST_CHECK Status snippet_parse(Arena *a, Str snippet, Snippet *out);

#endif
