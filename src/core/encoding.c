#include "core/encoding.h"

#include "core/str.h"
#include "core/utf8.h"

static const Str NAMES[ENCODING_COUNT] = {S_INIT("utf-8"), S_INIT("utf-16le"), S_INIT("utf-16be"),
                                          S_INIT("windows-1252")};
static const Str BOMS[ENCODING_COUNT] = {S_INIT(UTF8_BOM), S_INIT("\xFF\xFE"), S_INIT("\xFE\xFF"),
                                         S_INIT("")};

// The code points of Windows-1252's bytes 0x80 to 0x9F. Every other byte is
// the code point of its own number.
static const u16 CP1252_HIGH[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

Str encoding_name(Encoding e) {
    ASSERT(e >= 0 && e < ENCODING_COUNT);
    return NAMES[e];
}

bool encoding_from_name(Str name, Encoding *out) {
    i32 e;
    *out = ENCODING_UTF8;
    for (e = 0; e < ENCODING_COUNT; e++) {
        if (str_eq_ascii_case(name, NAMES[e])) {
            *out = (Encoding)e;
            return true;
        }
    }
    if (str_eq_ascii_case(name, S("cp1252"))) {
        *out = ENCODING_WINDOWS_1252;
        return true;
    }
    return false;
}

Str encoding_bom(Encoding e) {
    ASSERT(e >= 0 && e < ENCODING_COUNT);
    return BOMS[e];
}

Encoding encoding_sniff(Str head, isize *out_bom_len) {
    isize pairs = (head.len < ENCODING_SNIFF_BYTES ? head.len : ENCODING_SNIFF_BYTES) / 2;
    isize zero_first = 0, zero_second = 0, i;
    i32 e;
    *out_bom_len = 0;
    for (e = 0; e < ENCODING_COUNT; e++) {
        if (BOMS[e].len > 0 && str_starts_with(head, BOMS[e])) {
            *out_bom_len = BOMS[e].len;
            return (Encoding)e;
        }
    }
    for (i = 0; i < pairs; i++) {
        zero_first += head.ptr[2 * i] == 0;
        zero_second += head.ptr[2 * i + 1] == 0;
    }
    if (zero_first == 0 && zero_second > 0 && zero_second * 4 >= pairs) return ENCODING_UTF16LE;
    if (zero_second == 0 && zero_first > 0 && zero_first * 4 >= pairs) return ENCODING_UTF16BE;
    return ENCODING_UTF8;
}

// The UTF-16 code unit at `p`.
static u32 utf16_unit(Encoding e, const u8 *p) {
    return e == ENCODING_UTF16LE ? (u32)p[0] | (u32)p[1] << 8 : (u32)p[0] << 8 | (u32)p[1];
}

// Decodes `bytes`, in `e` (not UTF-8), to UTF-8 written to `buf` if it is
// not NULL; `*out_len` is how long that is. False if `bytes` are not in `e`,
// with the offset of the first unit that is not in `*out_bad`.
static bool decode_into(Encoding e, Str bytes, u8 *buf, isize *out_len, isize *out_bad) {
    isize i = 0, n = 0;
    *out_len = 0;
    *out_bad = 0;
    ASSERT(e != ENCODING_UTF8);
    while (i < bytes.len) {
        u8 utf8[UTF8_MAX_BYTES];
        isize at = i, len;
        u32 cp;
        if (e == ENCODING_WINDOWS_1252) {
            u8 b = bytes.ptr[i++];
            cp = b >= 0x80 && b < 0xA0 ? CP1252_HIGH[b - 0x80] : b;
        } else {
            if (bytes.len - i < 2) {
                *out_bad = at;
                return false;
            }
            cp = utf16_unit(e, bytes.ptr + i);
            i += 2;
            if (cp >= 0xD800 && cp <= 0xDBFF && bytes.len - i >= 2) {
                u32 low = utf16_unit(e, bytes.ptr + i);
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    i += 2;
                }
            }
        }
        if (utf8_encode(cp, utf8, &len) != CX_OK) {
            *out_bad = at;
            return false;
        }
        if (buf) memcpy(buf + n, utf8, (usize)len);
        n += len;
    }
    *out_len = n;
    return true;
}

// Encodes the UTF-8 `text` in `e` (not UTF-8), written to `buf` if it is not
// NULL; `*out_len` is how long that is. False if `e` cannot hold some of it,
// with the offset of the first character it cannot in `*out_bad`.
static bool encode_into(Encoding e, Str text, u8 *buf, isize *out_len, isize *out_bad) {
    isize i = 0, n = 0;
    *out_len = 0;
    *out_bad = 0;
    ASSERT(e != ENCODING_UTF8);
    while (i < text.len) {
        Utf8Decoded d = utf8_decode(text, i);
        u32 cp = d.codepoint;
        if (!d.valid) {
            *out_bad = i;
            return false;
        }
        if (e == ENCODING_WINDOWS_1252) {
            bool held = cp < 0x80 || (cp >= 0xA0 && cp <= 0xFF);
            u32 byte = cp;
            i32 k;
            for (k = 0; !held && k < 32; k++) {
                held = CP1252_HIGH[k] == cp;
                byte = 0x80 + (u32)k;
            }
            if (!held) {
                *out_bad = i;
                return false;
            }
            if (buf) buf[n] = (u8)byte;
            n++;
        } else {
            u32 units[2] = {cp, 0};
            isize count = 1, k;
            if (cp >= 0x10000) {
                units[0] = 0xD800 + ((cp - 0x10000) >> 10);
                units[1] = 0xDC00 + ((cp - 0x10000) & 0x3FF);
                count = 2;
            }
            for (k = 0; buf && k < count; k++) {
                u8 high = (u8)(units[k] >> 8), low = (u8)(units[k] & 0xFF);
                buf[n + 2 * k] = e == ENCODING_UTF16LE ? low : high;
                buf[n + 2 * k + 1] = e == ENCODING_UTF16LE ? high : low;
            }
            n += 2 * count;
        }
        i += d.len;
    }
    *out_len = n;
    return true;
}

Encoding encoding_detect(Str bytes, isize *out_bom_len) {
    Encoding e = encoding_sniff(bytes, out_bom_len);
    isize len, bad;
    if (e == ENCODING_UTF8 && *out_bom_len > 0) return e;
    if (e != ENCODING_UTF8 &&
        decode_into(e, (Str){bytes.ptr + *out_bom_len, bytes.len - *out_bom_len}, NULL, &len, &bad)) {
        return e;
    }
    *out_bom_len = 0;
    return utf8_is_valid(bytes) ? ENCODING_UTF8 : ENCODING_WINDOWS_1252;
}

isize encoding_whole_prefix(Encoding e, Str bytes) {
    isize n = bytes.len, k;
    if (e == ENCODING_WINDOWS_1252) return n;
    if (e == ENCODING_UTF8) {
        // A cut before a byte that is not a continuation is between
        // characters of valid text, and leaves invalid text invalid.
        for (k = 1; k <= 3 && k <= n; k++) {
            u8 lead = bytes.ptr[n - k];
            isize need;
            if (utf8_is_continuation(lead)) continue;
            need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
            return need > k ? n - k : n;
        }
        return n;
    }
    n -= n % 2;
    if (n >= 2) {
        u32 unit = utf16_unit(e, bytes.ptr + n - 2);
        if (unit >= 0xD800 && unit <= 0xDBFF) n -= 2;
    }
    return n;
}

Status encoding_decode(Arena *a, Encoding e, Str bytes, Str *out, isize *out_bad) {
    isize len;
    u8 *buf;
    *out = (Str){0};
    *out_bad = 0;
    if (e == ENCODING_UTF8) {
        *out = bytes;
        return CX_OK;
    }
    if (!decode_into(e, bytes, NULL, &len, out_bad)) return CX_ERR_ENCODING;
    if (len == 0) return CX_OK;
    buf = arena_push(a, (usize)len, 1);
    if (!buf) return CX_ERR_OOM;
    if (!decode_into(e, bytes, buf, &len, out_bad)) return CX_ERR_ENCODING;
    *out = (Str){buf, len};
    return CX_OK;
}

Status encoding_encode(Arena *a, Encoding e, Str text, Str *out, isize *out_bad) {
    isize len;
    u8 *buf;
    *out = (Str){0};
    *out_bad = 0;
    if (e == ENCODING_UTF8) {
        *out = text;
        return CX_OK;
    }
    if (!encode_into(e, text, NULL, &len, out_bad)) return CX_ERR_ENCODING;
    if (len == 0) return CX_OK;
    buf = arena_push(a, (usize)len, 1);
    if (!buf) return CX_ERR_OOM;
    if (!encode_into(e, text, buf, &len, out_bad)) return CX_ERR_ENCODING;
    *out = (Str){buf, len};
    return CX_OK;
}
