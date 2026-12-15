#include "core/number.h"

#include "core/str.h"
#include "core/strbuf.h"

static bool is_alnum(u8 c) {
    u8 lower = (u8)(c | 0x20);
    return (c >= '0' && c <= '9') || (lower >= 'a' && lower <= 'z');
}

// The base `word` is written in, from its prefix, and the prefix's length
// in `*out_prefix`: 0 for decimal, which has none.
static u64 number_base(Str word, isize *out_prefix) {
    *out_prefix = 0;
    if (word.len > 2 && word.ptr[0] == '0') {
        u8 kind = (u8)(word.ptr[1] | 0x20);
        *out_prefix = 2;
        if (kind == 'x') return 16;
        if (kind == 'b') return 2;
        if (kind == 'o') return 8;
        *out_prefix = 0;
    }
    return 10;
}

// True if `digits` is one digit or more, each a digit in `base`.
static bool all_digits(Str digits, u64 base) {
    isize i;
    if (digits.len == 0) return false;
    for (i = 0; i < digits.len; i++) {
        int d = str_hex_digit(digits.ptr[i]);
        if (d < 0 || (u64)d >= base) return false;
    }
    return true;
}

Status number_parse_u64(Str s, u32 base, u64 *out) {
    isize i;
    u64 value = 0;
    *out = 0;
    ASSERT(base >= 2 && base <= 16);
    if (!all_digits(s, base)) return CX_ERR_INVALID_ARG;
    for (i = 0; i < s.len; i++) {
        u64 d = (u64)str_hex_digit(s.ptr[i]);
        if (value > (UINT64_MAX - d) / base) return CX_ERR_OVERFLOW;
        value = value * base + d;
    }
    *out = value;
    return CX_OK;
}

Status number_parse_i64(Str s, i64 *out) {
    bool negative = s.len > 0 && s.ptr[0] == '-';
    isize sign = negative ? 1 : 0;
    u64 magnitude;
    *out = 0;
    TRY(number_parse_u64((Str){s.ptr + sign, s.len - sign}, 10, &magnitude));
    if (magnitude > (u64)INT64_MAX + (negative ? 1U : 0U)) return CX_ERR_OVERFLOW;
    *out = negative && magnitude > 0 ? -(i64)(magnitude - 1) - 1 : (i64)magnitude;
    return CX_OK;
}

Status number_parse_count(Str s, isize *out) {
    u64 value;
    *out = 0;
    TRY(number_parse_u64(s, 10, &value));
    if (value > INT32_MAX) return CX_ERR_OVERFLOW;
    *out = (isize)value;
    return CX_OK;
}

isize number_format_u64(u64 value, u32 base, bool upper, u8 buf[NUMBER_FORMAT_MAX]) {
    u8 reversed[NUMBER_FORMAT_MAX];
    isize n = 0, i;
    ASSERT(base >= 2 && base <= 16);
    do {
        u8 d = (u8)(value % base);
        reversed[n++] = d < 10 ? (u8)('0' + d) : (u8)((upper ? 'A' : 'a') + d - 10);
        value /= base;
    } while (value > 0);
    for (i = 0; i < n; i++) buf[i] = reversed[n - 1 - i];
    return n;
}

isize number_format_i64(i64 value, u8 buf[NUMBER_FORMAT_MAX]) {
    bool negative = value < 0;
    isize sign = negative ? 1 : 0;
    u64 magnitude = negative ? (u64)(-(value + 1)) + 1 : (u64)value;
    if (negative) buf[0] = '-';
    return sign + number_format_u64(magnitude, 10, false, buf + sign);
}

bool number_find(Str line, isize at, isize *out_from, isize *out_to) {
    isize from = at, to = at, prefix;
    Str word;
    u64 base;
    *out_from = *out_to = at;
    if (at < 0 || at >= line.len) return false;
    if (line.ptr[at] == '-') from = to = at + 1;
    while (from > 0 && is_alnum(line.ptr[from - 1])) from--;
    while (to < line.len && is_alnum(line.ptr[to])) to++;
    word = (Str){line.ptr + from, to - from};
    base = number_base(word, &prefix);
    if (!all_digits((Str){word.ptr + prefix, word.len - prefix}, base)) return false;
    if (base == 10 && from > 0 && line.ptr[from - 1] == '-' &&
        (from == 1 || !is_alnum(line.ptr[from - 2]))) {
        from--;
    }
    *out_from = from;
    *out_to = to;
    return true;
}

Status number_add(Arena *a, Str number, i64 amount, Str *out) {
    bool negative = number.len > 0 && number.ptr[0] == '-';
    Str word = negative ? (Str){number.ptr + 1, number.len - 1} : number;
    isize prefix, width = 0, n = 0, i;
    u64 base = number_base(word, &prefix);
    Str digits = {word.ptr + prefix, word.len - prefix};
    u64 magnitude;
    bool upper = false;
    u8 reversed[NUMBER_FORMAT_MAX];
    StrBuf text;

    *out = (Str){0};
    if (negative && base != 10) return CX_ERR_INVALID_ARG;
    TRY(number_parse_u64(digits, (u32)base, &magnitude));
    for (i = 0; i < digits.len; i++) {
        if (digits.ptr[i] >= 'A' && digits.ptr[i] <= 'F') upper = true;
    }
    if (base != 10 || (digits.len > 1 && digits.ptr[0] == '0')) width = digits.len;

    if (base == 10) {
        i64 value, sum;
        if (magnitude > (u64)INT64_MAX + (negative ? 1U : 0U)) return CX_ERR_OVERFLOW;
        value = negative && magnitude > 0 ? -(i64)(magnitude - 1) - 1 : (i64)magnitude;
        if ((amount > 0 && value > INT64_MAX - amount) ||
            (amount < 0 && value < INT64_MIN - amount)) {
            return CX_ERR_OVERFLOW;
        }
        sum = value + amount;
        negative = sum < 0;
        magnitude = negative ? (u64)(-(sum + 1)) + 1 : (u64)sum;
    } else if (amount >= 0) {
        if (magnitude > UINT64_MAX - (u64)amount) return CX_ERR_OVERFLOW;
        magnitude += (u64)amount;
    } else {
        u64 down = (u64)(-(amount + 1)) + 1;
        if (magnitude < down) return CX_ERR_OVERFLOW;
        magnitude -= down;
    }

    n = number_format_u64(magnitude, (u32)base, upper, reversed);
    strbuf_init(&text, a);
    if (negative) TRY(strbuf_append_byte(&text, '-'));
    TRY(strbuf_append(&text, (Str){word.ptr, prefix}));
    for (i = n; i < width; i++) TRY(strbuf_append_byte(&text, '0'));
    TRY(strbuf_append(&text, (Str){reversed, n}));
    *out = strbuf_str(&text);
    return CX_OK;
}
