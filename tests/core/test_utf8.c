#include "core/utf8.h"

#include "test.h"

// Decodes the whole of `s` and checks the code point, length and validity of
// the first sequence.
static bool first_is(Str s, u32 codepoint, i32 len, bool valid) {
    Utf8Decoded d = utf8_decode(s, 0);
    return d.codepoint == codepoint && d.len == len && d.valid == valid;
}

void test_utf8(void) {
    u8 buf[UTF8_MAX_BYTES];
    isize len = 0;
    u32 cp;
    int ok = 1;
    Str mixed = S("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80z"); // a é € 😀 z
    Utf8Decoded d;

    // Well-formed sequences of every length, including the boundaries.
    CHECK(first_is(S("A"), 0x41, 1, true));
    CHECK(first_is(S("\x7F"), 0x7F, 1, true));
    CHECK(first_is(S("\xC2\x80"), 0x80, 2, true));
    CHECK(first_is(S("\xDF\xBF"), 0x7FF, 2, true));
    CHECK(first_is(S("\xE0\xA0\x80"), 0x800, 3, true));
    CHECK(first_is(S("\xED\x9F\xBF"), 0xD7FF, 3, true));
    CHECK(first_is(S("\xEE\x80\x80"), 0xE000, 3, true));
    CHECK(first_is(S("\xEF\xBF\xBF"), 0xFFFF, 3, true));
    CHECK(first_is(S("\xF0\x90\x80\x80"), 0x10000, 4, true));
    CHECK(first_is(S("\xF4\x8F\xBF\xBF"), 0x10FFFF, 4, true));

    // Ill-formed input: replacement character, maximal valid prefix consumed.
    CHECK(first_is(S("\x80"), UTF8_REPLACEMENT, 1, false));             // lone continuation
    CHECK(first_is(S("\xC0\x80"), UTF8_REPLACEMENT, 1, false));         // overlong NUL
    CHECK(first_is(S("\xC1\xBF"), UTF8_REPLACEMENT, 1, false));         // overlong
    CHECK(first_is(S("\xE0\x80\x80"), UTF8_REPLACEMENT, 1, false));     // overlong
    CHECK(first_is(S("\xED\xA0\x80"), UTF8_REPLACEMENT, 1, false));     // surrogate
    CHECK(first_is(S("\xF0\x80\x80\x80"), UTF8_REPLACEMENT, 1, false)); // overlong
    CHECK(first_is(S("\xF4\x90\x80\x80"), UTF8_REPLACEMENT, 1, false)); // > U+10FFFF
    CHECK(first_is(S("\xF5\x80\x80\x80"), UTF8_REPLACEMENT, 1, false));
    CHECK(first_is(S("\xFF"), UTF8_REPLACEMENT, 1, false));
    CHECK(first_is(S("\xE2\x82"), UTF8_REPLACEMENT, 2, false));         // truncated at end
    CHECK(first_is(S("\xE2\x82" "A"), UTF8_REPLACEMENT, 2, false));     // truncated by ASCII
    CHECK(first_is(S("\xF0\x9F\x98"), UTF8_REPLACEMENT, 3, false));
    CHECK(first_is(S("\xC3"), UTF8_REPLACEMENT, 1, false));

    // Decoding resumes correctly after an error.
    d = utf8_decode(S("\xE2\x82" "A"), 2);
    CHECK(d.valid && d.codepoint == 'A' && d.len == 1);

    // Decoding from the middle of a string.
    d = utf8_decode(mixed, 3);
    CHECK(d.valid && d.codepoint == 0x20AC && d.len == 3);

    // Encoding, including rejection of what UTF-8 cannot represent.
    CHECK(utf8_encode(0x41, buf, &len) == CX_OK && len == 1 && buf[0] == 0x41);
    CHECK(utf8_encode(0xE9, buf, &len) == CX_OK && len == 2 && buf[0] == 0xC3 && buf[1] == 0xA9);
    CHECK(utf8_encode(0x20AC, buf, &len) == CX_OK && len == 3 && buf[0] == 0xE2);
    CHECK(utf8_encode(0x1F600, buf, &len) == CX_OK && len == 4 && buf[0] == 0xF0);
    CHECK(utf8_encode(0xD800, buf, &len) == CX_ERR_INVALID_ARG && len == 0);
    CHECK(utf8_encode(0xDFFF, buf, &len) == CX_ERR_INVALID_ARG && len == 0);
    CHECK(utf8_encode(0x110000, buf, &len) == CX_ERR_INVALID_ARG && len == 0);

    // Every encodable code point round-trips.
    for (cp = 0; cp <= UTF8_MAX_CODEPOINT; cp++) {
        Str encoded;
        if (cp >= 0xD800 && cp <= 0xDFFF) continue;
        if (utf8_encode(cp, buf, &len) != CX_OK) {
            ok = 0;
            break;
        }
        encoded = (Str){buf, len};
        d = utf8_decode(encoded, 0);
        if (!d.valid || d.codepoint != cp || d.len != len) {
            ok = 0;
            break;
        }
    }
    CHECK(ok);

    CHECK(utf8_is_valid(S("")));
    CHECK(utf8_is_valid(S("plain ascii")));
    CHECK(utf8_is_valid(mixed));
    CHECK(!utf8_is_valid(S("ok\xFFok")));
    CHECK(!utf8_is_valid(S("truncated\xE2\x82")));

    CHECK(utf8_count(S("")) == 0);
    CHECK(utf8_count(mixed) == 5);
    CHECK(utf8_count(S("a\xFF\xE2\x82" "b")) == 4); // a, bad, bad(2 bytes), b

    CHECK(utf8_is_continuation(0x80) && utf8_is_continuation(0xBF));
    CHECK(!utf8_is_continuation(0x7F) && !utf8_is_continuation(0xC2));

    CHECK(utf8_starts_with_bom(S("\xEF\xBB\xBFtext")) && utf8_starts_with_bom(S("\xEF\xBB\xBF")));
    CHECK(!utf8_starts_with_bom(S("\xEF\xBB")) && !utf8_starts_with_bom(S("\xFF\xFE")) &&
          !utf8_starts_with_bom(S("x\xEF\xBB\xBF")));
}
