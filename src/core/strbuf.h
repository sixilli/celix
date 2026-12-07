// StrBuf: builds a string by appending, in an arena. Read the result with
// strbuf_str(); the view stays valid until the next append or the arena is
// reset.
#ifndef CELIX_CORE_STRBUF_H
#define CELIX_CORE_STRBUF_H

#include "base/base.h"
#include "mem/arena.h"

typedef struct StrBuf {
    Arena *arena;
    u8 *ptr;
    isize len;
    isize cap;
} StrBuf;

void strbuf_init(StrBuf *b, Arena *a);
// Forgets the contents and keeps the capacity.
void strbuf_clear(StrBuf *b);

// Ensures room for `extra` more bytes.
MUST_CHECK Status strbuf_reserve(StrBuf *b, isize extra);
MUST_CHECK Status strbuf_append(StrBuf *b, Str s);
MUST_CHECK Status strbuf_append_byte(StrBuf *b, u8 byte);
// printf-style. Use %.*s with (int)len for a Str.
MUST_CHECK Status strbuf_appendf(StrBuf *b, const char *fmt, ...) PRINTF_LIKE(2, 3);

static inline Str strbuf_str(const StrBuf *b) {
    Str s = {b->ptr, b->len};
    return s;
}

#endif
