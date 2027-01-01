// The last line of a stream of text that arrives in pieces, such as what a
// child process prints: kept in a fixed buffer, to say why it failed.
#ifndef CELIX_CORE_LAST_LINE_H
#define CELIX_CORE_LAST_LINE_H

#include "base/base.h"

#define LAST_LINE_CAP 240

// All zeroes is an empty LastLine, and so is a fresh `(LastLine){0}` to start
// over.
typedef struct LastLine {
    u8 text[LAST_LINE_CAP];
    isize len;
    u8 error[LAST_LINE_CAP];
    isize error_len;
    bool ended; // that line is complete: the next byte starts a new one
} LastLine;

// Takes in more of the stream. Line breaks end a line and other control
// bytes are dropped; a line longer than the buffer keeps its first
// LAST_LINE_CAP - 1 bytes. The line a stream ends with is kept, the empty
// one after a final line break is not. The first line that looks like a
// compiler or tool error is kept separately for `last_line_diagnostic`.
void last_line_feed(LastLine *l, Str bytes);
// The line so far as a NUL-terminated string, empty if there is none. Valid
// until the next feed.
const char *last_line_text(LastLine *l);
// The first error line seen, or `last_line_text` if none looked like an
// error. Useful for tools such as MSVC that print trailing status lines
// ("Generating Code...") after the actual error.
const char *last_line_diagnostic(LastLine *l);

#endif
