#include "core/key.h"

#include "core/str.h"
#include "core/utf8.h"

typedef struct KeyName {
    Str name;
    u32 code;
} KeyName;

// The first name listed for a code is the one key_format writes.
static const KeyName KEY_NAMES[] = {
    {S_INIT("space"), ' '},
    {S_INIT("minus"), '-'},
    {S_INIT("enter"), KEY_ENTER},
    {S_INIT("tab"), KEY_TAB},
    {S_INIT("backspace"), KEY_BACKSPACE},
    {S_INIT("esc"), KEY_ESC},
    {S_INIT("up"), KEY_UP},
    {S_INIT("down"), KEY_DOWN},
    {S_INIT("left"), KEY_LEFT},
    {S_INIT("right"), KEY_RIGHT},
    {S_INIT("home"), KEY_HOME},
    {S_INIT("end"), KEY_END},
    {S_INIT("pageup"), KEY_PAGE_UP},
    {S_INIT("pagedown"), KEY_PAGE_DOWN},
    {S_INIT("insert"), KEY_INSERT},
    {S_INIT("del"), KEY_DELETE},
    {S_INIT("begin"), KEY_BEGIN},
};

typedef struct KeyMod {
    u8 letter;
    u32 bit;
} KeyMod;

// In the order they are written.
static const KeyMod KEY_MODS[] = {
    {'C', KEY_MOD_CTRL},
    {'A', KEY_MOD_ALT},
    {'S', KEY_MOD_SHIFT},
    {'W', KEY_MOD_SUPER},
};

Key key_normalize(Key k) {
    if ((k.mods & KEY_MOD_SHIFT) && k.code >= 'a' && k.code <= 'z') {
        k.code -= 'a' - 'A';
        k.mods &= ~(u32)KEY_MOD_SHIFT;
    }
    return k;
}

// "f1" to "f24".
static bool parse_function_key(Str s, u32 *out_code) {
    u32 n = 0;
    isize i;
    if (s.len < 2 || s.len > 3 || s.ptr[0] != 'f') return false;
    for (i = 1; i < s.len; i++) {
        if (s.ptr[i] < '0' || s.ptr[i] > '9') return false;
        n = n * 10 + (u32)(s.ptr[i] - '0');
    }
    if (s.ptr[1] == '0' || n < 1 || n > KEY_F_COUNT) return false;
    *out_code = KEY_F1 + (n - 1);
    return true;
}

Status key_parse(Str text, Key *out) {
    Key k = {0, 0};
    usize i;
    Utf8Decoded d;

    *out = k;
    // Modifier prefixes: a letter and a dash, with a key still to follow.
    // "C-" on its own, or the dash in "C--", is therefore never a prefix.
    while (text.len >= 3 && text.ptr[1] == '-') {
        u32 bit = 0;
        for (i = 0; i < ARRAY_COUNT(KEY_MODS); i++) {
            if (text.ptr[0] == KEY_MODS[i].letter) bit = KEY_MODS[i].bit;
        }
        if (bit == 0 || (k.mods & bit)) return CX_ERR_INVALID_ARG; // unknown or repeated
        k.mods |= bit;
        text.ptr += 2;
        text.len -= 2;
    }
    if (text.len == 0) return CX_ERR_INVALID_ARG;

    for (i = 0; i < ARRAY_COUNT(KEY_NAMES); i++) {
        if (str_eq(text, KEY_NAMES[i].name)) {
            k.code = KEY_NAMES[i].code;
            *out = key_normalize(k);
            return CX_OK;
        }
    }
    if (parse_function_key(text, &k.code)) {
        *out = k;
        return CX_OK;
    }

    // Otherwise it must be exactly one character, and one that can be seen.
    d = utf8_decode(text, 0);
    if (!d.valid || d.len != text.len) return CX_ERR_INVALID_ARG;
    if (d.codepoint <= ' ' || d.codepoint == 0x7F) return CX_ERR_INVALID_ARG;
    k.code = d.codepoint;
    *out = key_normalize(k);
    return CX_OK;
}

Status key_format(Key k, StrBuf *out) {
    u8 encoded[UTF8_MAX_BYTES];
    isize encoded_len;
    usize i;

    k = key_normalize(k);
    for (i = 0; i < ARRAY_COUNT(KEY_MODS); i++) {
        if (k.mods & KEY_MODS[i].bit) {
            TRY(strbuf_append_byte(out, KEY_MODS[i].letter));
            TRY(strbuf_append_byte(out, '-'));
        }
    }
    for (i = 0; i < ARRAY_COUNT(KEY_NAMES); i++) {
        // '-' is written as itself when alone and as "minus" after a
        // modifier, where "C--" would be hard to read.
        if (KEY_NAMES[i].code == '-' && k.mods == 0) continue;
        if (k.code == KEY_NAMES[i].code) return strbuf_append(out, KEY_NAMES[i].name);
    }
    if (k.code >= KEY_F1 && k.code < KEY_SPECIAL_END) {
        return strbuf_appendf(out, "f%u", (unsigned)(k.code - KEY_F1 + 1));
    }
    TRY(utf8_encode(k.code, encoded, &encoded_len));
    return strbuf_append(out, (Str){encoded, encoded_len});
}

Status key_parse_sequence(Str text, isize at, Key *out, isize cap, isize *out_count,
                          Str *out_bad) {
    *out_count = 0;
    *out_bad = (Str){0};
    for (;;) {
        Str word = str_next_word(text, &at);
        if (word.len == 0) return CX_OK;
        if (*out_count == cap) {
            *out_bad = word;
            return CX_ERR_OVERFLOW;
        }
        if (key_parse(word, &out[*out_count]) != CX_OK) {
            *out_bad = word;
            *out_count = 0;
            return CX_ERR_INVALID_ARG;
        }
        (*out_count)++;
    }
}

Status key_format_sequence(const Key *keys, isize count, StrBuf *out) {
    isize i;
    for (i = 0; i < count; i++) {
        if (i > 0) TRY(strbuf_append_byte(out, ' '));
        TRY(key_format(keys[i], out));
    }
    return CX_OK;
}
