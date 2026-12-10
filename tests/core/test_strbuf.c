#include "core/strbuf.h"

#include "test.h"

static const u8 BIG[MB(1)] = {0};

void test_strbuf(void) {
    Arena a;
    StrBuf b;
    Str name = S("celix");
    int i, ok = 1;

    CHECK(arena_init(&a, MB(4)) == CX_OK);
    strbuf_init(&b, &a);
    CHECK(strbuf_str(&b).len == 0);

    CHECK(strbuf_append(&b, S("hello")) == CX_OK);
    CHECK(strbuf_append_byte(&b, ' ') == CX_OK);
    CHECK(strbuf_append(&b, S("")) == CX_OK);
    CHECK(strbuf_append(&b, S("world")) == CX_OK);
    CHECK(str_eq(strbuf_str(&b), S("hello world")));

    CHECK(strbuf_appendf(&b, " %d-%s-%.*s", 42, "x", (int)name.len, (const char *)name.ptr) ==
          CX_OK);
    CHECK(str_eq(strbuf_str(&b), S("hello world 42-x-celix")));
    strbuf_truncate(&b, 5);
    CHECK(strbuf_append(&b, S("!")) == CX_OK && str_eq(strbuf_str(&b), S("hello!")));

    // Formatting text longer than any internal buffer.
    strbuf_clear(&b);
    CHECK(b.len == 0);
    CHECK(strbuf_appendf(&b, "%0500d", 7) == CX_OK);
    CHECK(b.len == 500 && b.ptr[0] == '0' && b.ptr[499] == '7');
    CHECK(strbuf_appendf(&b, "%s", "") == CX_OK);
    CHECK(b.len == 500);

    // Many small appends.
    strbuf_clear(&b);
    for (i = 0; i < 10000; i++) {
        if (strbuf_append_byte(&b, (u8)('a' + i % 26)) != CX_OK) ok = 0;
    }
    CHECK(ok && b.len == 10000);
    CHECK(b.ptr[0] == 'a' && b.ptr[25] == 'z' && b.ptr[26] == 'a');

    // Failure leaves the contents intact.
    arena_destroy(&a);
    CHECK(arena_init(&a, KB(64)) == CX_OK);
    strbuf_init(&b, &a);
    CHECK(strbuf_append(&b, S("keep")) == CX_OK);
    CHECK(strbuf_append(&b, (Str){BIG, sizeof BIG}) == CX_ERR_OOM);
    CHECK(str_eq(strbuf_str(&b), S("keep")));

    arena_destroy(&a);
}
