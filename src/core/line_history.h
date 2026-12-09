// LineHistory: the lines entered at a prompt, kept so that they can be
// recalled. The owner supplies a fixed buffer for the text; when it or the
// count of entries is full, the oldest entries make room for the new.
#ifndef CELIX_CORE_LINE_HISTORY_H
#define CELIX_CORE_LINE_HISTORY_H

#include "base/base.h"

// The most entries kept, however short they are.
#define LINE_HISTORY_MAX 100

typedef struct LineHistory {
    u8 *buf; // the entries' text, oldest first, back to back
    isize cap;
    isize count;
    isize ends[LINE_HISTORY_MAX]; // entry i is buf[ends[i - 1] (0 for the first), ends[i])
} LineHistory;

// An empty history over `buf`, which holds `cap` bytes and must outlive `h`.
void line_history_init(LineHistory *h, u8 *buf, isize cap);

// Keeps `line` as the newest entry, dropping the oldest as needed to make
// room. An empty line, and one the same as the newest entry, is not kept.
// `line` is at most `h->cap` bytes.
void line_history_add(LineHistory *h, Str line);

// Entry `i`, counting from the oldest (0 <= i < count). Valid until the
// next line_history_add.
Str line_history_get(const LineHistory *h, isize i);

#endif
