#include "core/str.h"

Status str_copy(Arena *a, Str s, Str *out) {
    return str_join(a, &s, 1, (Str){0}, out);
}

Status str_to_cstr(Arena *a, Str s, char **out) {
    char *p;
    *out = NULL;
    p = arena_push(a, (usize)s.len + 1, 1);
    if (!p) return CX_ERR_OOM;
    if (s.len > 0) memcpy(p, s.ptr, (usize)s.len);
    p[s.len] = 0;
    *out = p;
    return CX_OK;
}

Status str_concat(Arena *a, Str x, Str y, Str *out) {
    Str parts[2] = {x, y};
    return str_join(a, parts, 2, (Str){0}, out);
}

Str str_from_cstr(const char *s) {
    return (Str){(const u8 *)s, s ? (isize)strlen(s) : 0};
}

bool str_starts_with(Str s, Str prefix) {
    return s.len >= prefix.len && str_eq((Str){s.ptr, prefix.len}, prefix);
}

bool str_ends_with(Str s, Str suffix) {
    // Not by pointer arithmetic on an empty `s`, whose pointer may be NULL.
    return suffix.len <= 0 ||
           (s.len >= suffix.len &&
            memcmp(s.ptr + s.len - suffix.len, suffix.ptr, (usize)suffix.len) == 0);
}

isize str_find(Str s, Str needle) {
    isize at;
    if (needle.len <= 0) return needle.len == 0 && s.len >= 0 ? 0 : -1;
    if (needle.len > s.len) return -1;
    for (at = 0; at <= s.len - needle.len; at++) {
        if (str_eq((Str){s.ptr + at, needle.len}, needle)) return at;
    }
    return -1;
}

isize str_find_ascii_case(Str s, Str needle) {
    isize at;
    if (needle.len <= 0) return needle.len == 0 && s.len >= 0 ? 0 : -1;
    if (needle.len > s.len) return -1;
    for (at = 0; at <= s.len - needle.len; at++) {
        if (str_eq_ascii_case((Str){s.ptr + at, needle.len}, needle)) return at;
    }
    return -1;
}

static bool is_blank_or_break(u8 c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

Str str_trim(Str s) {
    while (s.len > 0 && is_blank_or_break(s.ptr[s.len - 1])) s.len--;
    while (s.len > 0 && is_blank_or_break(s.ptr[0])) s = (Str){s.ptr + 1, s.len - 1};
    return s;
}

u8 str_ascii_lower(u8 c) {
    return c >= 'A' && c <= 'Z' ? (u8)(c + ('a' - 'A')) : c;
}

int str_hex_digit(u8 c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

StrSplit str_split(Str s, Str sep) {
    ASSERT(sep.len > 0);
    return (StrSplit){s, sep, false};
}

bool str_split_next(StrSplit *it, Str *out) {
    isize at;
    *out = (Str){0};
    if (it->done) return false;
    at = str_find(it->rest, it->sep);
    if (at < 0) {
        *out = it->rest;
        it->done = true;
        return true;
    }
    *out = (Str){it->rest.ptr, at};
    it->rest = (Str){it->rest.ptr + at + it->sep.len, it->rest.len - at - it->sep.len};
    return true;
}

static bool is_word_space(u8 c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

Str str_next_word(Str s, isize *at) {
    isize start;
    while (*at < s.len && is_word_space(s.ptr[*at])) (*at)++;
    start = *at;
    while (*at < s.len && !is_word_space(s.ptr[*at])) (*at)++;
    return (Str){s.ptr + start, *at - start};
}

bool str_has_word(Str list, Str word) {
    isize at = 0;
    if (word.len == 0) return false;
    while (at < list.len) {
        if (str_eq(str_next_word(list, &at), word)) return true;
    }
    return false;
}

bool str_has_word_ascii_case(Str list, Str word) {
    isize at = 0;
    if (word.len == 0) return false;
    while (at < list.len) {
        if (str_eq_ascii_case(str_next_word(list, &at), word)) return true;
    }
    return false;
}

bool str_eq_ascii_case(Str x, Str y) {
    isize i;
    if (x.len != y.len) return false;
    for (i = 0; i < x.len; i++) {
        if (str_ascii_lower(x.ptr[i]) != str_ascii_lower(y.ptr[i])) return false;
    }
    return true;
}

Status str_join(Arena *a, const Str *parts, isize count, Str sep, Str *out) {
    usize total = 0;
    u8 *p, *at;
    isize i;
    *out = (Str){0};
    for (i = 0; i < count; i++) {
        total += (usize)parts[i].len + (i > 0 ? (usize)sep.len : 0);
    }
    if (total == 0) return CX_OK;
    p = arena_push(a, total, 1);
    if (!p) return CX_ERR_OOM;
    at = p;
    for (i = 0; i < count; i++) {
        if (i > 0 && sep.len > 0) {
            memcpy(at, sep.ptr, (usize)sep.len);
            at += sep.len;
        }
        if (parts[i].len > 0) {
            memcpy(at, parts[i].ptr, (usize)parts[i].len);
            at += parts[i].len;
        }
    }
    *out = (Str){p, (isize)total};
    return CX_OK;
}

int str_compare(Str x, Str y) {
    isize common = x.len < y.len ? x.len : y.len;
    int order = common > 0 ? memcmp(x.ptr, y.ptr, (usize)common) : 0;
    if (order != 0) return order;
    return x.len < y.len ? -1 : x.len > y.len ? 1 : 0;
}

Status str_repeat(Arena *a, Str s, isize times, Str *out) {
    u8 *p;
    isize i;
    *out = (Str){0};
    if (s.len == 0 || times <= 0) return CX_OK;
    if (times > PTRDIFF_MAX / s.len) return CX_ERR_OVERFLOW;
    p = arena_push(a, (usize)(s.len * times), 1);
    if (!p) return CX_ERR_OOM;
    for (i = 0; i < times; i++) memcpy(p + i * s.len, s.ptr, (usize)s.len);
    *out = (Str){p, s.len * times};
    return CX_OK;
}
