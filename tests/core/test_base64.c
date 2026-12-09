#include "core/base64.h"

#include "test.h"

static bool encodes_to(Arena *a, Str in, Str want) {
    StrBuf b;
    strbuf_init(&b, a);
    return base64_encode(in, &b) == CX_OK && str_eq(strbuf_str(&b), want);
}

void test_base64(void) {
    Arena a;
    const u8 binary[] = {0x00, 0xFF, 0xFE, 0xFB};

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    // The RFC 4648 vectors cover every padding length.
    CHECK(encodes_to(&a, S(""), S("")));
    CHECK(encodes_to(&a, S("f"), S("Zg==")));
    CHECK(encodes_to(&a, S("fo"), S("Zm8=")));
    CHECK(encodes_to(&a, S("foo"), S("Zm9v")));
    CHECK(encodes_to(&a, S("foobar"), S("Zm9vYmFy")));
    CHECK(encodes_to(&a, (Str){binary, 4}, S("AP/++w==")));
    arena_destroy(&a);
}
