#include "core/comment.h"

#include "core/array.h"
#include "core/str.h"
#include "core/text.h"

// True if `token` is in `text` at `at` and ends at or before `limit`.
static bool token_at(Rope text, isize at, isize limit, Str token) {
    isize i;
    if (limit - at < token.len) return false;
    for (i = 0; i < token.len; i++) {
        if (rope_byte_at(text, at + i) != token.ptr[i]) return false;
    }
    return true;
}

static bool is_space(u8 c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

Status comment_toggle_lines(Arena *a, Rope text, isize first, isize last, Str token,
                            TextEdits *out) {
    isize line, indent = -1;
    bool commented = true;
    Str insert = {0};
    for (line = first; line <= last; line++) {
        isize start = rope_line_to_byte(text, line);
        isize body = text_indent_end(text, start), end = text_line_end(text, start);
        if (body == end) continue;
        if (indent < 0 || body - start < indent) indent = body - start;
        commented = commented && token_at(text, body, end, token);
    }
    if (indent < 0) return CX_OK;
    if (!commented) TRY(str_concat(a, token, S(" "), &insert));
    for (line = first; line <= last; line++) {
        isize start = rope_line_to_byte(text, line);
        isize body = text_indent_end(text, start), end = text_line_end(text, start);
        TextEdit e = {start + indent, start + indent, insert};
        if (body == end) continue;
        if (commented) {
            isize cut = body + token.len;
            if (cut < end && rope_byte_at(text, cut) == ' ') cut++;
            e = (TextEdit){body, cut, {0}};
        }
        TRY(ARRAY_PUSH(a, out, &e));
    }
    return CX_OK;
}

Status comment_toggle_block(Arena *a, Rope text, isize from, isize to, Str start, Str end,
                            TextEdits *out) {
    isize lo = from, hi = to;
    TextEdit open, close;
    while (lo < hi && is_space(rope_byte_at(text, lo))) lo++;
    while (hi > lo && is_space(rope_byte_at(text, hi - 1))) hi--;
    if (lo == hi) return CX_OK;
    if (hi - lo >= start.len + end.len && token_at(text, lo, hi, start) &&
        token_at(text, hi - end.len, hi, end)) {
        isize open_to = lo + start.len, close_from = hi - end.len;
        if (open_to < close_from && rope_byte_at(text, open_to) == ' ') open_to++;
        if (close_from > open_to && rope_byte_at(text, close_from - 1) == ' ') close_from--;
        open = (TextEdit){lo, open_to, {0}};
        close = (TextEdit){close_from, hi, {0}};
    } else {
        open = (TextEdit){lo, lo, {0}};
        close = (TextEdit){hi, hi, {0}};
        TRY(str_concat(a, start, S(" "), &open.text));
        TRY(str_concat(a, S(" "), end, &close.text));
    }
    TRY(ARRAY_PUSH(a, out, &open));
    return ARRAY_PUSH(a, out, &close);
}
