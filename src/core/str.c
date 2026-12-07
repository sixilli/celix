#include "core/str.h"

Status str_copy(Arena *a, Str s, Str *out) {
    u8 *p;
    *out = (Str){0};
    if (s.len < 0) return CX_ERR_INVALID_ARG;
    if (s.len == 0) return CX_OK;
    p = arena_push(a, (usize)s.len, 1);
    if (!p) return CX_ERR_OOM;
    memcpy(p, s.ptr, (usize)s.len);
    *out = (Str){p, s.len};
    return CX_OK;
}

Status str_to_cstr(Arena *a, Str s, char **out) {
    char *p;
    *out = NULL;
    if (s.len < 0) return CX_ERR_INVALID_ARG;
    p = arena_push(a, (usize)s.len + 1, 1);
    if (!p) return CX_ERR_OOM;
    if (s.len > 0) memcpy(p, s.ptr, (usize)s.len);
    p[s.len] = 0;
    *out = p;
    return CX_OK;
}

Status str_concat(Arena *a, Str x, Str y, Str *out) {
    u8 *p;
    *out = (Str){0};
    if (x.len < 0 || y.len < 0) return CX_ERR_INVALID_ARG;
    if (x.len + y.len == 0) return CX_OK;
    p = arena_push(a, (usize)x.len + (usize)y.len, 1);
    if (!p) return CX_ERR_OOM;
    if (x.len > 0) memcpy(p, x.ptr, (usize)x.len);
    if (y.len > 0) memcpy(p + x.len, y.ptr, (usize)y.len);
    *out = (Str){p, x.len + y.len};
    return CX_OK;
}

Str str_from_cstr(const char *s) {
    return (Str){(const u8 *)s, s ? (isize)strlen(s) : 0};
}

bool str_starts_with(Str s, Str prefix) {
    return s.len >= prefix.len && str_eq((Str){s.ptr, prefix.len}, prefix);
}

static u8 ascii_lower(u8 c) {
    return c >= 'A' && c <= 'Z' ? (u8)(c + ('a' - 'A')) : c;
}

bool str_eq_ascii_case(Str x, Str y) {
    isize i;
    if (x.len != y.len) return false;
    for (i = 0; i < x.len; i++) {
        if (ascii_lower(x.ptr[i]) != ascii_lower(y.ptr[i])) return false;
    }
    return true;
}

Status str_join(Arena *a, const Str *parts, isize count, Str sep, Str *out) {
    usize total = 0;
    u8 *p, *at;
    isize i;
    *out = (Str){0};
    if (count < 0 || sep.len < 0) return CX_ERR_INVALID_ARG;
    for (i = 0; i < count; i++) {
        if (parts[i].len < 0) return CX_ERR_INVALID_ARG;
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
