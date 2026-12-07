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
    bool ended; // that line is complete: the next byte starts a new one
} LastLine;

// Takes in more of the stream. Line breaks end a line and other control
// bytes are dropped; a line longer than the buffer keeps its first
// LAST_LINE_CAP - 1 bytes. The line a stream ends with is kept, the empty
// one after a final line break is not.
void last_line_feed(LastLine *l, Str bytes);
// The line so far as a NUL-terminated string, empty if there is none. Valid
// until the next feed.
const char *last_line_text(LastLine *l);

#endif
