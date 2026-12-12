#include "core/encoding.h"

#include "core/str.h"

#include "test.h"

// "é€😀\n" in each encoding.
#define TEXT_UTF8 "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\n"
#define TEXT_LE "\xE9\x00\xAC\x20\x3D\xD8\x00\xDE\n\x00"
#define TEXT_BE "\x00\xE9\x20\xAC\xD8\x3D\xDE\x00\x00\n"

static bool decodes(Arena *a, Encoding e, Str bytes, Str want) {
    Str out;
    isize bad;
    return encoding_decode(a, e, bytes, &out, &bad) == CX_OK && str_eq(out, want);
}

static bool encodes(Arena *a, Encoding e, Str text, Str want) {
    Str out;
    isize bad;
    return encoding_encode(a, e, text, &out, &bad) == CX_OK && str_eq(out, want);
}

static void test_encoding_names(void) {
    Encoding e;
    CHECK(encoding_from_name(S("UTF-16LE"), &e) && e == ENCODING_UTF16LE);
    CHECK(encoding_from_name(S("cp1252"), &e) && e == ENCODING_WINDOWS_1252);
    CHECK(encoding_from_name(encoding_name(ENCODING_UTF16BE), &e) && e == ENCODING_UTF16BE);
    CHECK(!encoding_from_name(S("latin-9"), &e));
    CHECK(encoding_bom(ENCODING_WINDOWS_1252).len == 0 &&
          str_eq(encoding_bom(ENCODING_UTF16BE), S("\xFE\xFF")));
}

static void test_encoding_detect(void) {
    isize bom;
    // Byte order marks.
    CHECK(encoding_detect(S("\xEF\xBB\xBFx"), &bom) == ENCODING_UTF8 && bom == 3);
    CHECK(encoding_detect(S("\xFF\xFE" TEXT_LE), &bom) == ENCODING_UTF16LE && bom == 2);
    CHECK(encoding_detect(S("\xFE\xFF" TEXT_BE), &bom) == ENCODING_UTF16BE && bom == 2);
    // UTF-16 without one, by where its zero bytes are.
    CHECK(encoding_detect(S("a\0b\0\n\0"), &bom) == ENCODING_UTF16LE && bom == 0);
    CHECK(encoding_detect(S("\0a\0b\0\n"), &bom) == ENCODING_UTF16BE && bom == 0);
    // Zero bytes on both sides are not text; a mark not followed by UTF-16 is
    // not believed.
    CHECK(encoding_detect(S("a\0\0\0"), &bom) == ENCODING_UTF8 && bom == 0);
    CHECK(encoding_detect(S("\xFF\xFE" "abc"), &bom) == ENCODING_WINDOWS_1252 && bom == 0);
    // Valid UTF-8, and what is not.
    CHECK(encoding_detect(S(TEXT_UTF8), &bom) == ENCODING_UTF8 && bom == 0);
    CHECK(encoding_detect(S("caf\xE9"), &bom) == ENCODING_WINDOWS_1252);
    CHECK(encoding_detect((Str){0}, &bom) == ENCODING_UTF8);
}

static void test_encoding_convert(void) {
    Arena a;
    Str out;
    isize bad;
    CHECK(arena_init(&a, MB(1)) == CX_OK);

    CHECK(decodes(&a, ENCODING_UTF16LE, S(TEXT_LE), S(TEXT_UTF8)));
    CHECK(decodes(&a, ENCODING_UTF16BE, S(TEXT_BE), S(TEXT_UTF8)));
    CHECK(encodes(&a, ENCODING_UTF16LE, S(TEXT_UTF8), S(TEXT_LE)));
    CHECK(encodes(&a, ENCODING_UTF16BE, S(TEXT_UTF8), S(TEXT_BE)));
    // UTF-8 is passed on as it is, valid or not.
    CHECK(decodes(&a, ENCODING_UTF8, S("\xFF"), S("\xFF")));

    // Windows-1252: its own characters at 0x80..0x9F, the undefined bytes
    // as C1 controls, and every byte back to itself.
    CHECK(decodes(&a, ENCODING_WINDOWS_1252, S("\x80\x81\xE9"),
                  S("\xE2\x82\xAC\xC2\x81\xC3\xA9")));
    {
        u8 all[256];
        Str text, back;
        int i;
        for (i = 0; i < 256; i++) all[i] = (u8)i;
        CHECK(encoding_decode(&a, ENCODING_WINDOWS_1252, (Str){all, 256}, &text, &bad) == CX_OK);
        CHECK(encoding_encode(&a, ENCODING_WINDOWS_1252, text, &back, &bad) == CX_OK);
        CHECK(str_eq(back, (Str){all, 256}));
    }

    // What cannot be converted, and where.
    CHECK(encoding_encode(&a, ENCODING_WINDOWS_1252, S("ab\xE2\x82\xAC\xE6\x97\xA5"), &out,
                          &bad) == CX_ERR_ENCODING &&
          bad == 5 && out.len == 0);
    CHECK(encoding_encode(&a, ENCODING_UTF16LE, S("a\xFF"), &out, &bad) == CX_ERR_ENCODING &&
          bad == 1);
    CHECK(encoding_decode(&a, ENCODING_UTF16LE, S("a\0b"), &out, &bad) == CX_ERR_ENCODING &&
          bad == 2);
    CHECK(encoding_decode(&a, ENCODING_UTF16LE, S("\x3D\xD8" "a\0"), &out, &bad) ==
              CX_ERR_ENCODING &&
          bad == 0);
    arena_destroy(&a);
}

// A piece of a file ends before a character the next piece finishes: the
// start of one in UTF-8, half a unit or a high surrogate in UTF-16.
static void test_encoding_whole_prefix(void) {
    CHECK(encoding_whole_prefix(ENCODING_UTF8, S("a\xC3\xA9")) == 3);
    CHECK(encoding_whole_prefix(ENCODING_UTF8, S("a\xC3")) == 1);
    CHECK(encoding_whole_prefix(ENCODING_UTF8, S("a\xF0\x9F\x98")) == 1);
    CHECK(encoding_whole_prefix(ENCODING_UTF8, S("a\xF0\x9F\x98\x80")) == 5);
    CHECK(encoding_whole_prefix(ENCODING_UTF8, S("a\x80\x80\x80")) == 4); // not a character at all
    CHECK(encoding_whole_prefix(ENCODING_WINDOWS_1252, S("caf\xC3")) == 4);
    CHECK(encoding_whole_prefix(ENCODING_UTF16LE, S("a\0b")) == 2);
    CHECK(encoding_whole_prefix(ENCODING_UTF16LE, S("a\0\x3D\xD8")) == 2);
    CHECK(encoding_whole_prefix(ENCODING_UTF16BE, S("\0a\xD8\x3D\xDE")) == 2);
    CHECK(encoding_whole_prefix(ENCODING_UTF16BE, S("\xD8\x3D\xDE\x00")) == 4);
}

void test_encoding(void) {
    test_encoding_names();
    test_encoding_detect();
    test_encoding_convert();
    test_encoding_whole_prefix();
}
