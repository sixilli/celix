// Fuzz target: UTF-8 (core/utf8). Decoding visits every byte once, forward
// and backward alike; what decodes as valid encodes back to the same bytes.
#include "fuzz/fuzz.h"

#include "core/utf8.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    Str s = FUZZ_STR(data, size);
    isize at = 0;
    isize count = 0;
    bool all_valid = true;
    isize starts[64] = {0};

    while (at < s.len) {
        Utf8Decoded d = utf8_decode(s, at);
        FUZZ_REQUIRE(d.len >= 1 && d.len <= UTF8_MAX_BYTES && at + d.len <= s.len);
        FUZZ_REQUIRE(d.codepoint <= UTF8_MAX_CODEPOINT);
        if (d.valid) {
            u8 enc[UTF8_MAX_BYTES];
            isize n = 0;
            FUZZ_REQUIRE(utf8_encode(d.codepoint, enc, &n) == CX_OK);
            FUZZ_REQUIRE(n == d.len && memcmp(enc, s.ptr + at, (usize)n) == 0);
        } else {
            FUZZ_REQUIRE(d.codepoint == UTF8_REPLACEMENT);
            all_valid = false;
        }
        if (count < 64) starts[count] = at;
        count++;
        at += d.len;
    }
    FUZZ_REQUIRE(utf8_count(s) == count);
    FUZZ_REQUIRE(utf8_is_valid(s) == all_valid);
    for (isize i = count <= 64 ? count - 1 : -1; i >= 0; i--) {
        isize end = i + 1 < count ? starts[i + 1] : s.len;
        FUZZ_REQUIRE(utf8_prev(s, end) == starts[i]);
    }
    return 0;
}
