// Fuzz target: encodings (core/encoding). The first byte picks the encoding
// and the rest is read as that encoding's bytes and, separately, as text to
// write in it. Whatever decodes writes back to the bytes it came from.
#include "fuzz/fuzz.h"

#include "core/encoding.h"
#include "mem/arena.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    Arena a;
    Encoding e = ENCODING_UTF8;
    Encoding named = ENCODING_UTF8;
    Str bytes;
    Str text = {0};
    Str out = {0};
    isize bad = 0;
    isize bom = 0;
    Status s;

    if (size == 0) return 0;
    e = (Encoding)(data[0] % ENCODING_COUNT);
    bytes = FUZZ_STR(data + 1, size - 1);
    if (arena_init(&a, MB(8)) != CX_OK) return 0;

    (void)encoding_sniff(bytes, &bom);
    FUZZ_REQUIRE(bom >= 0 && bom <= bytes.len);
    (void)encoding_detect(bytes, &bom);
    FUZZ_REQUIRE(bom >= 0 && bom <= bytes.len);
    (void)encoding_from_name(bytes, &named);
    s = encoding_decode(&a, e, bytes, &text, &bad);
    FUZZ_REQUIRE(s == CX_OK || s == CX_ERR_ENCODING);
    if (s == CX_OK && e != ENCODING_UTF8) {
        FUZZ_REQUIRE(encoding_encode(&a, e, text, &out, &bad) == CX_OK);
        FUZZ_REQUIRE(str_eq(out, bytes));
    } else if (s != CX_OK) {
        FUZZ_REQUIRE(bad >= 0 && bad <= bytes.len);
    }
    s = encoding_encode(&a, e, bytes, &out, &bad);
    FUZZ_REQUIRE(s == CX_OK || s == CX_ERR_ENCODING);
    FUZZ_REQUIRE(bad >= 0 && bad <= bytes.len);
    arena_destroy(&a);
    return 0;
}
