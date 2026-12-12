// Fuzz target: the key notation parser (core/key). What parses formats back
// to something that parses to the same keys.
#include "fuzz/fuzz.h"

#include "core/key.h"
#include "mem/arena.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    Str text = FUZZ_STR(data, size);
    Arena a;
    Key key = {0};
    Key keys[64] = {{0}};
    Key again[64] = {{0}};
    isize count = 0;
    isize again_count = 0;
    Str bad = {0};
    StrBuf out;

    if (arena_init(&a, MB(1)) != CX_OK) return 0;
    strbuf_init(&out, &a);
    if (key_parse(text, &key) == CX_OK) {
        Key back = {0};
        FUZZ_REQUIRE(key_format(key, &out) == CX_OK);
        FUZZ_REQUIRE(key_parse(strbuf_str(&out), &back) == CX_OK);
        FUZZ_REQUIRE(key_eq(back, key_normalize(key)));
    }
    strbuf_clear(&out);
    if (key_parse_sequence(text, 0, keys, 64, &count, &bad) == CX_OK) {
        FUZZ_REQUIRE(count >= 0 && count <= 64);
        FUZZ_REQUIRE(key_format_sequence(keys, count, &out) == CX_OK);
        FUZZ_REQUIRE(
            key_parse_sequence(strbuf_str(&out), 0, again, 64, &again_count, &bad) == CX_OK);
        FUZZ_REQUIRE(again_count == count);
        for (isize i = 0; i < count; i++) {
            FUZZ_REQUIRE(key_eq(again[i], key_normalize(keys[i])));
        }
    }
    arena_destroy(&a);
    return 0;
}
