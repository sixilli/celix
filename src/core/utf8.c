#include "core/utf8.h"

static Utf8Decoded utf8_invalid(i32 len) {
    Utf8Decoded d = {UTF8_REPLACEMENT, len, false};
    return d;
}

Utf8Decoded utf8_decode(Str s, isize at) {
    const u8 *p = s.ptr + at;
    isize avail = s.len - at;
    u8 b0 = p[0];
    // Allowed range of the second byte. It is narrower than 80..BF for the
    // lead bytes where the full range would admit overlong forms, surrogates
    // or values above U+10FFFF.
    u8 lo = 0x80, hi = 0xBF;
    i32 need, i;
    u32 cp;
    Utf8Decoded d;

    ASSERT(at >= 0 && at < s.len);

    if (b0 < 0x80) {
        d.codepoint = b0;
        d.len = 1;
        d.valid = true;
        return d;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        need = 2;
        cp = b0 & 0x1FU;
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
        need = 3;
        cp = b0 & 0x0FU;
        if (b0 == 0xE0) lo = 0xA0;
        if (b0 == 0xED) hi = 0x9F;
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
        need = 4;
        cp = b0 & 0x07U;
        if (b0 == 0xF0) lo = 0x90;
        if (b0 == 0xF4) hi = 0x8F;
    } else {
        return utf8_invalid(1); // continuation byte, C0, C1, or F5..FF
    }

    for (i = 1; i < need; i++) {
        u8 b;
        if (i >= avail) return utf8_invalid(i); // truncated
        b = p[i];
        if (b < lo || b > hi) return utf8_invalid(i);
        cp = (cp << 6) | (b & 0x3FU);
        lo = 0x80;
        hi = 0xBF;
    }

    d.codepoint = cp;
    d.len = need;
    d.valid = true;
    return d;
}

Status utf8_encode(u32 codepoint, u8 out[UTF8_MAX_BYTES], isize *out_len) {
    *out_len = 0;
    if (codepoint < 0x80) {
        out[0] = (u8)codepoint;
        *out_len = 1;
    } else if (codepoint < 0x800) {
        out[0] = (u8)(0xC0 | (codepoint >> 6));
        out[1] = (u8)(0x80 | (codepoint & 0x3F));
        *out_len = 2;
    } else if (codepoint < 0x10000) {
        if (codepoint >= 0xD800 && codepoint <= 0xDFFF) return CX_ERR_INVALID_ARG;
        out[0] = (u8)(0xE0 | (codepoint >> 12));
        out[1] = (u8)(0x80 | ((codepoint >> 6) & 0x3F));
        out[2] = (u8)(0x80 | (codepoint & 0x3F));
        *out_len = 3;
    } else if (codepoint <= UTF8_MAX_CODEPOINT) {
        out[0] = (u8)(0xF0 | (codepoint >> 18));
        out[1] = (u8)(0x80 | ((codepoint >> 12) & 0x3F));
        out[2] = (u8)(0x80 | ((codepoint >> 6) & 0x3F));
        out[3] = (u8)(0x80 | (codepoint & 0x3F));
        *out_len = 4;
    } else {
        return CX_ERR_INVALID_ARG;
    }
    return CX_OK;
}

isize utf8_prev(Str s, isize at) {
    isize start = at - 1, steps;
    ASSERT(at > 0 && at <= s.len);
    for (steps = 0; steps < UTF8_MAX_BYTES - 1 && start > 0; steps++) {
        if (!utf8_is_continuation(s.ptr[start])) break;
        start--;
    }
    // If what starts there does not reach `at`, the bytes are ill-formed
    // and the byte before `at` stands alone.
    return start + utf8_decode(s, start).len == at ? start : at - 1;
}

bool utf8_is_valid(Str s) {
    isize i = 0;
    while (i < s.len) {
        Utf8Decoded d;
        if (s.ptr[i] < 0x80) { // ASCII fast path
            i++;
            continue;
        }
        d = utf8_decode(s, i);
        if (!d.valid) return false;
        i += d.len;
    }
    return true;
}

isize utf8_count(Str s) {
    isize i = 0, count = 0;
    while (i < s.len) {
        i += s.ptr[i] < 0x80 ? 1 : utf8_decode(s, i).len;
        count++;
    }
    return count;
}

bool utf8_append(u8 *buf, isize cap, isize *len, u32 codepoint) {
    u8 encoded[UTF8_MAX_BYTES] = {0};
    isize n = 0;
    if (utf8_encode(codepoint, encoded, &n) != CX_OK || *len + n > cap) return false;
    memcpy(buf + *len, encoded, (usize)n);
    *len += n;
    return true;
}
