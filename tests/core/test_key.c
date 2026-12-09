#include "core/key.h"

#include "test.h"

// Parses `text` and checks the key; then formats the key and checks that the
// result is `canonical` and parses back to the same key.
static bool notation(Arena *a, Str text, u32 code, u32 mods, Str canonical) {
    ArenaMark mark = arena_mark(a);
    StrBuf buf;
    Key k, again;
    bool ok = key_parse(text, &k) == CX_OK && k.code == code && k.mods == mods;
    strbuf_init(&buf, a);
    if (ok) ok = key_format(k, &buf) == CX_OK && str_eq(strbuf_str(&buf), canonical);
    if (ok) ok = key_parse(canonical, &again) == CX_OK && key_eq(k, again);
    arena_rewind(mark);
    return ok;
}

static bool rejected(Str text) {
    Key k = {1, 1};
    return key_parse(text, &k) == CX_ERR_INVALID_ARG && k.code == 0 && k.mods == 0;
}

void test_key(void) {
    Arena a;
    CHECK(arena_init(&a, MB(1)) == CX_OK);

    // Characters are written as themselves.
    CHECK(notation(&a, S("a"), 'a', 0, S("a")));
    CHECK(notation(&a, S("A"), 'A', 0, S("A")));
    CHECK(notation(&a, S(";"), ';', 0, S(";")));
    CHECK(notation(&a, S("\xC3\xA9"), 0xE9, 0, S("\xC3\xA9")));
    CHECK(notation(&a, S("\xE6\x97\xA5"), 0x65E5, 0, S("\xE6\x97\xA5")));

    // Named keys.
    CHECK(notation(&a, S("space"), ' ', 0, S("space")));
    CHECK(notation(&a, S("enter"), KEY_ENTER, 0, S("enter")));
    CHECK(notation(&a, S("tab"), KEY_TAB, 0, S("tab")));
    CHECK(notation(&a, S("backspace"), KEY_BACKSPACE, 0, S("backspace")));
    CHECK(notation(&a, S("esc"), KEY_ESC, 0, S("esc")));
    CHECK(notation(&a, S("up"), KEY_UP, 0, S("up")));
    CHECK(notation(&a, S("pagedown"), KEY_PAGE_DOWN, 0, S("pagedown")));
    CHECK(notation(&a, S("del"), KEY_DELETE, 0, S("del")));
    CHECK(notation(&a, S("f1"), KEY_F1, 0, S("f1")));
    CHECK(notation(&a, S("f12"), KEY_F1 + 11, 0, S("f12")));
    CHECK(notation(&a, S("f24"), KEY_F1 + 23, 0, S("f24")));

    // Modifiers, in any order on input and one order on output.
    CHECK(notation(&a, S("C-x"), 'x', KEY_MOD_CTRL, S("C-x")));
    CHECK(notation(&a, S("A-x"), 'x', KEY_MOD_ALT, S("A-x")));
    CHECK(notation(&a, S("W-x"), 'x', KEY_MOD_SUPER, S("W-x")));
    CHECK(notation(&a, S("S-tab"), KEY_TAB, KEY_MOD_SHIFT, S("S-tab")));
    CHECK(notation(&a, S("A-C-del"), KEY_DELETE, KEY_MOD_CTRL | KEY_MOD_ALT, S("C-A-del")));
    CHECK(notation(&a, S("W-S-A-C-f5"), KEY_F1 + 4,
                   KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_SHIFT | KEY_MOD_SUPER, S("C-A-S-W-f5")));
    CHECK(notation(&a, S("C-space"), ' ', KEY_MOD_CTRL, S("C-space")));

    // Shift plus a letter is the capital letter.
    CHECK(notation(&a, S("S-a"), 'A', 0, S("A")));
    CHECK(notation(&a, S("C-S-a"), 'A', KEY_MOD_CTRL, S("C-A")));
    CHECK(notation(&a, S("C-A"), 'A', KEY_MOD_CTRL, S("C-A")));

    // The dash: itself when alone, "minus" after a modifier; both are read.
    CHECK(notation(&a, S("-"), '-', 0, S("-")));
    CHECK(notation(&a, S("minus"), '-', 0, S("-")));
    CHECK(notation(&a, S("C--"), '-', KEY_MOD_CTRL, S("C-minus")));
    CHECK(notation(&a, S("C-minus"), '-', KEY_MOD_CTRL, S("C-minus")));
    CHECK(notation(&a, S("A-C--"), '-', KEY_MOD_CTRL | KEY_MOD_ALT, S("C-A-minus")));

    // A lone capital that is also a modifier letter is just that letter.
    CHECK(notation(&a, S("C"), 'C', 0, S("C")));
    CHECK(notation(&a, S("A-S"), 'S', KEY_MOD_ALT, S("A-S")));

    // Not keys.
    CHECK(rejected(S("")));
    CHECK(rejected(S("C-")));
    CHECK(rejected(S("ab")));
    CHECK(rejected(S("C-ab")));
    CHECK(rejected(S("X-a")));       // no such modifier
    CHECK(rejected(S("c-a")));       // modifiers are capitals
    CHECK(rejected(S("C-C-a")));     // repeated modifier
    CHECK(rejected(S(" ")));         // written "space"
    CHECK(rejected(S("\t")));
    CHECK(rejected(S("Enter")));     // names are lower case
    CHECK(rejected(S("f0")));
    CHECK(rejected(S("f25")));
    CHECK(rejected(S("f01")));
    CHECK(rejected(S("\xC3")));      // not a whole character
    CHECK(rejected(S("\xFF")));

    {
        Key seq[3] = {key_new('g', 0), key_new('q', KEY_MOD_CTRL), key_new(KEY_UP, 0)};
        StrBuf buf;
        strbuf_init(&buf, &a);
        CHECK(key_format_sequence(seq, 3, &buf) == CX_OK);
        CHECK(str_eq(strbuf_str(&buf), S("g C-q up")));
        strbuf_init(&buf, &a);
        CHECK(key_format_sequence(seq, 0, &buf) == CX_OK && buf.len == 0);
    }

    // Whole sequences.
    {
        Key seq[3];
        isize count;
        Str bad;
        CHECK(key_parse_sequence(S("@g C-q  up"), 1, seq, 3, &count, &bad) == CX_OK && count == 3);
        CHECK(seq[1].code == 'q' && seq[1].mods == KEY_MOD_CTRL && seq[2].code == KEY_UP);
        CHECK(key_parse_sequence(S(""), 0, seq, 3, &count, &bad) == CX_OK && count == 0);
        CHECK(key_parse_sequence(S("g nosuch"), 0, seq, 3, &count, &bad) == CX_ERR_INVALID_ARG);
        CHECK(count == 0 && str_eq(bad, S("nosuch")));
        CHECK(key_parse_sequence(S("a b c d"), 0, seq, 3, &count, &bad) == CX_ERR_OVERFLOW);
        CHECK(str_eq(bad, S("d")));
    }

    // Normalising on its own.
    CHECK(key_eq(key_normalize(key_new('q', KEY_MOD_SHIFT)), key_new('Q', 0)));
    CHECK(key_eq(key_normalize(key_new(KEY_UP, KEY_MOD_SHIFT)), key_new(KEY_UP, KEY_MOD_SHIFT)));
    CHECK(key_eq(key_normalize(key_new('1', KEY_MOD_SHIFT)), key_new('1', KEY_MOD_SHIFT)));
    CHECK(key_is_char(key_new('a', 0)) && !key_is_char(key_new(KEY_F1, 0)));

    arena_destroy(&a);
}
