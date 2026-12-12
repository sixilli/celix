#include "core/key.h"

#include "core/number.h"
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

// Begins the word that stands for a run of KEY_MOD_PASTE keys.
static const Str PASTE_PREFIX = S_INIT("paste:");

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

bool key_legacy_alias(Key k, Key *other) {
    u32 code = 0;
    *other = (Key){0, 0};
    if (!key_is_char(k)) return false;
    if (k.mods & KEY_MOD_CTRL) {
        code = k.code == 'i' ? KEY_TAB : k.code == 'm' ? KEY_ENTER : k.code == '[' ? KEY_ESC : 0;
        if (code != 0) {
            *other = key_new(code, k.mods & ~(u32)KEY_MOD_CTRL);
            return true;
        }
    }
    return (k.mods & KEY_MOD_SHIFT) != 0;
}

// "f1" to "f24".
static bool parse_function_key(Str s, u32 *out_code) {
    isize n;
    if (s.len < 2 || s.len > 3 || s.ptr[0] != 'f') return false;
    if (number_parse_count((Str){s.ptr + 1, s.len - 1}, &n) != CX_OK) return false;
    if (s.ptr[1] == '0' || n < 1 || n > KEY_F_COUNT) return false;
    *out_code = KEY_F1 + (u32)(n - 1);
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
        if (word.len > PASTE_PREFIX.len && str_starts_with(word, PASTE_PREFIX)) {
            isize p = PASTE_PREFIX.len;
            bool first = true;
            while (p < word.len) {
                Utf8Decoded d = utf8_decode(word, p);
                u32 code = d.codepoint;
                bool ok = d.valid;
                p += d.len;
                if (ok && code == '%') {
                    int high = p + 1 < word.len ? str_hex_digit(word.ptr[p]) : -1;
                    int low = high >= 0 ? str_hex_digit(word.ptr[p + 1]) : -1;
                    code = low >= 0 ? (u32)(high * 16 + low) : 0x80;
                    ok = code < 0x80; // an escape stands for one ASCII character
                    p += 2;
                }
                if (!ok) {
                    *out_bad = word;
                    *out_count = 0;
                    return CX_ERR_INVALID_ARG;
                }
                if (*out_count == cap) {
                    *out_bad = word;
                    return CX_ERR_OVERFLOW;
                }
                out[(*out_count)++] = key_new(code, first ? KEY_MOD_PASTE | KEY_MOD_PASTE_START
                                                           : KEY_MOD_PASTE);
                first = false;
            }
            continue;
        }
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
    isize i = 0;
    bool first;
    while (i < count) {
        if (i > 0) TRY(strbuf_append_byte(out, ' '));
        if (!(keys[i].mods & KEY_MOD_PASTE)) {
            TRY(key_format(keys[i++], out));
            continue;
        }
        TRY(strbuf_append(out, PASTE_PREFIX));
        first = true;
        for (; i < count && (keys[i].mods & KEY_MOD_PASTE) &&
               (first || !(keys[i].mods & KEY_MOD_PASTE_START));
             i++) {
            first = false;
            u32 code = keys[i].code;
            if (code <= ' ' || code == 0x7F || code == '%') {
                TRY(strbuf_appendf(out, "%%%02X", (unsigned)code));
            } else {
                u8 encoded[UTF8_MAX_BYTES];
                isize encoded_len;
                TRY(utf8_encode(code, encoded, &encoded_len));
                TRY(strbuf_append(out, (Str){encoded, encoded_len}));
            }
        }
    }
    return CX_OK;
}
