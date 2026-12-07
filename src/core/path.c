#include "core/path.h"

Status path_join(Arena *a, Str dir, Str name, Str *out) {
    bool need_sep;
    isize len;
    u8 *p;
    *out = (Str){0};
    if (dir.len < 0 || name.len < 0) return CX_ERR_INVALID_ARG;
    need_sep = dir.len > 0 && !path_is_sep(dir.ptr[dir.len - 1]);
    len = dir.len + (need_sep ? 1 : 0) + name.len;
    if (len == 0) return CX_OK;
    p = arena_push(a, (usize)len, 1);
    if (!p) return CX_ERR_OOM;
    if (dir.len > 0) memcpy(p, dir.ptr, (usize)dir.len);
    if (need_sep) p[dir.len] = CX_DIR_SEP;
    if (name.len > 0) memcpy(p + len - name.len, name.ptr, (usize)name.len);
    *out = (Str){p, len};
    return CX_OK;
}

Status path_normalize(Arena *a, Str path, Str *out) {
    // At most the input's length, plus one for a relative path that comes
    // to "." from nothing.
    u8 *p = arena_push(a, (usize)path.len + 1, 1);
    isize root = 0, len = 0, at = 0;
    bool full;

    *out = (Str){0};
    if (!p) return CX_ERR_OOM;
    // What starts the path and is not a step: a drive, and the separator
    // that makes it full; where there are drives, a network path starts
    // with two ("\\server\share\...").
    if (CX_BACKSLASH_IS_SEP && path.len >= 2 && path.ptr[1] == ':') {
        p[len++] = path.ptr[0];
        p[len++] = ':';
        at = 2;
    }
    if (at < path.len && path_is_sep(path.ptr[at])) {
        p[len++] = CX_DIR_SEP;
        at++;
        if (CX_BACKSLASH_IS_SEP && at == 1 && at < path.len && path_is_sep(path.ptr[at])) {
            p[len++] = CX_DIR_SEP;
            at++;
        }
    }
    root = len;
    full = path_is_absolute((Str){p, len}) && !(len == 2 && p[1] == ':');
    while (at < path.len) {
        isize end = at, n;
        while (end < path.len && !path_is_sep(path.ptr[end])) end++;
        n = end - at;
        if (n == 0 || (n == 1 && path.ptr[at] == '.')) {
            // Nothing, or "here": no step.
        } else if (n == 2 && path.ptr[at] == '.' && path.ptr[at + 1] == '.') {
            // Back one step, if there is one written that is not itself "..".
            isize last = len;
            bool is_up;
            while (last > root && !path_is_sep(p[last - 1])) last--;
            is_up = len - last == 2 && p[last] == '.' && p[last + 1] == '.';
            if (len > root && !is_up) {
                len = last > root ? last - 1 : root;
            } else if (!full) {
                // A relative path keeps the steps up that it starts with.
                if (len > root) p[len++] = CX_DIR_SEP;
                p[len++] = '.';
                p[len++] = '.';
            }
        } else {
            if (len > root) p[len++] = CX_DIR_SEP;
            memcpy(p + len, path.ptr + at, (usize)n);
            len += n;
        }
        at = end + 1;
    }
    if (len == 0) p[len++] = '.';
    *out = (Str){p, len};
    return CX_OK;
}

bool path_is_absolute(Str path) {
    if (path.len > 0 && path_is_sep(path.ptr[0])) return true;
    if (CX_BACKSLASH_IS_SEP && path.len >= 2 && path.ptr[1] == ':') {
        u8 c = path.ptr[0];
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }
    return false;
}

// Where the last component starts.
static isize base_start(Str path) {
    isize i = path.len;
    while (i > 0 && !path_is_sep(path.ptr[i - 1])) i--;
    return i;
}

Str path_dir(Str path) {
    isize end = base_start(path);
    // Drop the separator, unless that would leave nothing of a root.
    if (end > 1) end--;
    return (Str){path.ptr, end};
}

Str path_base(Str path) {
    isize start = base_start(path);
    return (Str){path.ptr + start, path.len - start};
}

Str path_extension(Str path) {
    Str base = path_base(path);
    isize i = base.len;
    while (i > 0 && base.ptr[i - 1] != '.') i--;
    if (i <= 1) return (Str){0}; // no dot, or only a leading one
    return (Str){base.ptr + i, base.len - i};
}

bool path_list_next(Str list, isize *cursor, Str *out) {
    isize i = *cursor;
    while (i < list.len) {
        isize start = i;
        while (i < list.len && list.ptr[i] != CX_PATH_LIST_SEP) i++;
        if (i > start) {
            *out = (Str){list.ptr + start, i - start};
            *cursor = i < list.len ? i + 1 : i;
            return true;
        }
        i++; // empty entry
    }
    *cursor = i;
    *out = (Str){0};
    return false;
}
