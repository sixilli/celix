#include "core/last_line.h"

void last_line_feed(LastLine *l, Str bytes) {
    isize i;
    for (i = 0; i < bytes.len; i++) {
        u8 c = bytes.ptr[i];
        if (c == '\n') {
            l->ended = true;
            continue;
        }
        if (c < ' ') continue;
        if (l->ended) {
            l->len = 0;
            l->ended = false;
        }
        if (l->len < (isize)sizeof l->text - 1) l->text[l->len++] = c;
    }
}

const char *last_line_text(LastLine *l) {
    l->text[l->len] = 0;
    return (const char *)l->text;
}
