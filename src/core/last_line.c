#include "core/last_line.h"

#include "core/str.h"

static bool is_error_line(Str line) {
    return str_find_ascii_case(line, S("error:")) >= 0 ||
           str_find_ascii_case(line, S("fatal:")) >= 0 ||
           str_find_ascii_case(line, S(": error ")) >= 0 ||
           str_find_ascii_case(line, S("fatal error")) >= 0;
}

static void note_completed_line(LastLine *l) {
    if (l->error_len > 0 || l->len == 0) return;
    if (is_error_line((Str){l->text, l->len})) {
        memcpy(l->error, l->text, (usize)l->len);
        l->error_len = l->len;
    }
}

void last_line_feed(LastLine *l, Str bytes) {
    isize i;
    for (i = 0; i < bytes.len; i++) {
        u8 c = bytes.ptr[i];
        if (c == '\n') {
            note_completed_line(l);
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

const char *last_line_diagnostic(LastLine *l) {
    if (l->error_len > 0) {
        l->error[l->error_len] = 0;
        return (const char *)l->error;
    }
    return last_line_text(l);
}
