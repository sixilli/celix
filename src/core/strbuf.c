#include "core/strbuf.h"

#include <stdarg.h>
#include <stdio.h>

#include "core/array.h"

void strbuf_init(StrBuf *b, Arena *a) {
    memset(b, 0, sizeof *b);
    b->arena = a;
}

void strbuf_clear(StrBuf *b) {
    b->len = 0;
}

void strbuf_truncate(StrBuf *b, isize len) {
    ASSERT(len >= 0 && len <= b->len);
    b->len = len;
}

static Status strbuf_reserve(StrBuf *b, isize extra) {
    if (extra > PTRDIFF_MAX - b->len) return CX_ERR_OVERFLOW;
    return array_reserve_raw(b->arena, &b->ptr, b->len, &b->cap, b->len + extra, 1);
}

Status strbuf_append(StrBuf *b, Str s) {
    if (s.len == 0) return CX_OK;
    TRY(strbuf_reserve(b, s.len));
    memcpy(b->ptr + b->len, s.ptr, (usize)s.len);
    b->len += s.len;
    return CX_OK;
}

Status strbuf_append_byte(StrBuf *b, u8 byte) {
    TRY(strbuf_reserve(b, 1));
    b->ptr[b->len++] = byte;
    return CX_OK;
}

Status strbuf_appendf(StrBuf *b, const char *fmt, ...) {
    va_list ap, ap_measure;
    Status st;
    int need;

    va_start(ap, fmt);
    va_copy(ap_measure, ap);
    need = vsnprintf(NULL, 0, fmt, ap_measure);
    va_end(ap_measure);

    if (need < 0) {
        st = CX_ERR_INVALID_ARG; // the format string itself is malformed
    } else {
        // vsnprintf writes a terminator, so reserve one byte more than the
        // text; the terminator is not counted in `len`.
        st = strbuf_reserve(b, (isize)need + 1);
        if (st == CX_OK) {
            vsnprintf((char *)b->ptr + b->len, (usize)need + 1, fmt, ap);
            b->len += need;
        }
    }
    va_end(ap);
    return st;
}
