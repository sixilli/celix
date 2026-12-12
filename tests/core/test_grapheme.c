#include "core/grapheme.h"
#include "core/str.h"

#include "test.h"

// Byte strings for the test cases, named for what they show.
#define E_ACUTE_COMBINING "e\xCC\x81"                            // e + U+0301
#define FLAG_FR "\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7"               // two regional indicators
#define FLAG_DE "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA"
#define MAN "\xF0\x9F\x91\xA8"
#define WOMAN "\xF0\x9F\x91\xA9"
#define GIRL "\xF0\x9F\x91\xA7"
#define ZWJ "\xE2\x80\x8D"
#define FAMILY MAN ZWJ WOMAN ZWJ GIRL                            // one cluster, 18 bytes
#define THUMBS_UP_DARK "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBF"        // emoji + skin tone
#define HEART_EMOJI "\xE2\x9D\xA4\xEF\xB8\x8F"                   // U+2764 + VS16
#define HANGUL_JAMO "\xE1\x84\x92\xE1\x85\xA1\xE1\x86\xAB"       // L + V + T
#define HANGUL_SYLLABLE "\xED\x95\x9C"                           // precomposed
#define CJK "\xE6\x97\xA5"                                       // 日
#define DEVANAGARI_KSHA "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7"   // ka + virama + ssa

// Checks that `s` splits into clusters of exactly the given byte lengths
// (a zero-terminated list), walking forwards and then backwards.
static bool splits_as(Str s, const isize *lens) {
    isize at = 0, i, count = 0;
    while (lens[count] != 0) count++;
    for (i = 0; i < count; i++) {
        if (at >= s.len) return false;
        if (grapheme_next(s, at) != at + lens[i]) return false;
        at += lens[i];
    }
    if (at != s.len) return false;
    for (i = count - 1; i >= 0; i--) {
        bool certain;
        if (grapheme_prev_checked(s, at, &certain) != at - lens[i]) return false;
        at -= lens[i];
    }
    return at == 0;
}

#define SPLITS(s, ...) splits_as(S(s), (const isize[]){__VA_ARGS__, 0})

void test_grapheme(void) {
    // ASCII and line endings.
    CHECK(SPLITS("abc", 1, 1, 1));
    CHECK(SPLITS("a", 1));
    CHECK(SPLITS("a\r\nb", 1, 2, 1));  // CR LF is one cluster
    CHECK(SPLITS("a\n\rb", 1, 1, 1, 1)); // LF CR is two
    CHECK(SPLITS("\r\n", 2));
    CHECK(SPLITS("\n\n", 1, 1));

    // Combining marks attach to their base.
    CHECK(SPLITS(E_ACUTE_COMBINING, 3));
    CHECK(SPLITS("x" E_ACUTE_COMBINING "y", 1, 3, 1));
    CHECK(SPLITS(E_ACUTE_COMBINING E_ACUTE_COMBINING, 3, 3));

    // Wide characters.
    CHECK(SPLITS(CJK CJK, 3, 3));
    CHECK(SPLITS("a" CJK "b", 1, 3, 1));

    // Hangul: conjoining jamo form one syllable.
    CHECK(SPLITS(HANGUL_JAMO, 9));
    CHECK(SPLITS(HANGUL_SYLLABLE HANGUL_SYLLABLE, 3, 3));

    // Flags pair up from the left, which is the case that needs context to
    // step backwards correctly.
    CHECK(SPLITS(FLAG_FR, 8));
    CHECK(SPLITS(FLAG_FR FLAG_DE, 8, 8));
    CHECK(SPLITS(FLAG_FR FLAG_DE FLAG_FR, 8, 8, 8));
    CHECK(SPLITS("a" FLAG_FR FLAG_DE "b", 1, 8, 8, 1));
    CHECK(SPLITS(FLAG_FR "\xF0\x9F\x87\xA9", 8, 4)); // odd one out stands alone

    // Emoji sequences.
    CHECK(SPLITS(FAMILY, 18));
    CHECK(SPLITS(FAMILY FAMILY, 18, 18));
    CHECK(SPLITS("a" FAMILY "b", 1, 18, 1));
    CHECK(SPLITS(MAN WOMAN, 4, 4)); // no joiner, no join
    CHECK(SPLITS(THUMBS_UP_DARK, 8));
    CHECK(SPLITS(HEART_EMOJI, 6));

    // Indic conjunct: consonant + virama + consonant.
    CHECK(SPLITS(DEVANAGARI_KSHA, 9));

    // Ill-formed bytes: one cluster per ill-formed sequence, and the text on
    // either side is unaffected.
    CHECK(SPLITS("a\xFF" "b", 1, 1, 1));
    CHECK(SPLITS("a\xE2\x82" "b", 1, 2, 1));
    CHECK(SPLITS("\x80\x80", 1, 1));
    CHECK(SPLITS(CJK "\xC3", 3, 1));

    // Width.
    CHECK(grapheme_width(S("a"), false) == 1);
    CHECK(grapheme_width(S(" "), false) == 1);
    CHECK(grapheme_width(S("\t"), false) == 0);
    CHECK(grapheme_width(S("\n"), false) == 0);
    CHECK(grapheme_width(S("\r\n"), false) == 0);
    CHECK(grapheme_width(S(E_ACUTE_COMBINING), false) == 1);
    CHECK(grapheme_width(S(CJK), false) == 2);
    CHECK(grapheme_width(S(HANGUL_SYLLABLE), false) == 2);
    CHECK(grapheme_width(S(HANGUL_JAMO), false) == 2);
    CHECK(grapheme_width(S(MAN), false) == 2);
    CHECK(grapheme_width(S(FAMILY), false) == 2);
    CHECK(grapheme_width(S(THUMBS_UP_DARK), false) == 2);
    CHECK(grapheme_width(S(FLAG_FR), false) == 2);
    CHECK(grapheme_width(S("\xE2\x9D\xA4"), false) == 1); // heart, text presentation
    CHECK(grapheme_width(S(HEART_EMOJI), false) == 2);    // heart, emoji presentation
    CHECK(grapheme_width(S(ZWJ), false) == 0);
    CHECK(grapheme_width(S("\xFF"), false) == 1); // shown as U+FFFD
    CHECK(grapheme_width(S(""), false) == 0);
    // Ambiguous width ("°"): narrow unless the terminal draws them wide.
    // What is not ambiguous, and what has no width, does not change.
    CHECK(grapheme_width(S("\xC2\xB0"), false) == 1 &&
          grapheme_str_width(S("a\xC2\xB0" "b"), false) == 3);
    CHECK(grapheme_width(S("\xC2\xB0"), true) == 2 &&
          grapheme_str_width(S("a\xC2\xB0" "b"), true) == 4);
    CHECK(grapheme_width(S("a"), true) == 1 && grapheme_width(S(CJK), true) == 2);
    CHECK(grapheme_width(S("\t"), true) == 0 && grapheme_width(S("\xCC\x81"), true) == 0);

    CHECK(grapheme_str_width(S(""), false) == 0);
    CHECK(grapheme_str_width(S("hello"), false) == 5);
    CHECK(grapheme_str_width(S("a" CJK "b"), false) == 4);
    CHECK(grapheme_str_width(S("x" E_ACUTE_COMBINING FAMILY FLAG_FR), false) == 6);
    CHECK(grapheme_str_width(S("a\tb"), false) == 2);

    CHECK(str_eq(grapheme_fit_head(S("hello"), 3, false), S("hel")));
    CHECK(str_eq(grapheme_fit_head(S("hello"), 9, false), S("hello")));
    CHECK(str_eq(grapheme_fit_head(S("a" CJK "b"), 2, false), S("a")));
    CHECK(grapheme_fit_head(S("hello"), 0, false).len == 0);
    CHECK(str_eq(grapheme_fit_tail(S("hello"), 3, false), S("llo")));
    CHECK(str_eq(grapheme_fit_tail(S("hello"), 9, false), S("hello")));
    CHECK(str_eq(grapheme_fit_tail(S("a" CJK "b"), 2, false), S("b")));
    CHECK(grapheme_fit_tail(S("hello"), 0, false).len == 0);
}
