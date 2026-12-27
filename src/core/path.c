#include "core/path.h"

#include "core/str.h"

Status path_join(Arena *a, Str dir, Str name, Str *out) {
    Str parts[2] = {dir, name};
    const u8 sep = CX_DIR_SEP;
    bool need_sep = dir.len > 0 && !path_is_sep(dir.ptr[dir.len - 1]);
    return str_join(a, parts, 2, need_sep ? (Str){&sep, 1} : (Str){0}, out);
}

Status path_expand_home(Arena *a, Str path, Str home, Str *out) {
    bool tilde = path.len > 0 && path.ptr[0] == '~';
    *out = path;
    if (!tilde || home.len == 0 || (path.len > 1 && !path_is_sep(path.ptr[1]))) return CX_OK;
    if (path.len == 1) {
        *out = home;
        return CX_OK;
    }
    return path_join(a, home, (Str){path.ptr + 2, path.len - 2}, out);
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

Str path_interpreter(Str line) {
    Str rest, word;
    isize at = 0;
    if (line.len < 2 || line.ptr[0] != '#' || line.ptr[1] != '!') return (Str){0};
    rest = (Str){line.ptr + 2, line.len - 2};
    word = path_base(str_next_word(rest, &at));
    if (!str_eq(word, S("env"))) return word;
    do {
        word = str_next_word(rest, &at);
    } while (word.len > 0 && (word.ptr[0] == '-' || memchr(word.ptr, '=', (usize)word.len)));
    return path_base(word);
}

static bool is_path_byte(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c >= 0x80 || path_is_sep(c) || (c != 0 && strchr("_-.~+@%#", c) != NULL);
}

Str path_around(Str line, isize at) {
    isize from = at, to = at;
    ASSERT(at >= 0 && at < line.len);
    if (!is_path_byte(line.ptr[at])) return (Str){0};
    while (from > 0 && is_path_byte(line.ptr[from - 1])) from--;
    while (to < line.len && is_path_byte(line.ptr[to])) to++;
    return (Str){line.ptr + from, to - from};
}

isize path_shorten_text(u8 *text, isize len, Str root, Str home) {
    isize i = 0, w = 0;
    u8 prev = 0;
    while (i < len) {
        Str at = {text + i, len - i};
        isize skip = 0;
        int k;
        for (k = 0; k < 2 && (i == 0 || (!is_path_byte(prev) && prev != ':')); k++) {
            Str base = k == 0 ? root : home, rest;
            isize blen = base.len, j;
            while (blen > 0 && path_is_sep(base.ptr[blen - 1])) blen--;
            if (blen == 0 || at.len <= blen || !path_is_sep(at.ptr[blen]) ||
                !path_relative(at, base, &rest)) {
                continue;
            }
            j = blen;
            while (j < at.len && path_is_sep(at.ptr[j])) j++;
            if (j == at.len || !is_path_byte(at.ptr[j])) continue;
            skip = k == 0 ? j : blen;
            break;
        }
        if (skip > 0) {
            prev = text[i + skip - 1];
            if (k == 1) text[w++] = '~';
            i += skip;
        } else {
            prev = text[i];
            text[w++] = text[i++];
        }
    }
    return w;
}

Str path_tail(Str path, isize count) {
    isize start = path.len;
    ASSERT(count > 0);
    while (start > 0 && !(path_is_sep(path.ptr[start - 1]) && --count == 0)) start--;
    return (Str){path.ptr + start, path.len - start};
}

bool path_relative(Str path, Str base, Str *out) {
    isize blen = base.len, i, rest;
    *out = path;
    while (blen > 0 && path_is_sep(base.ptr[blen - 1])) blen--;
    if (base.len == 0 || path.len < blen) return false;
    for (i = 0; i < blen; i++) {
        u8 a = path.ptr[i], b = base.ptr[i];
        if (CX_BACKSLASH_IS_SEP) {
            a = str_ascii_lower(a);
            b = str_ascii_lower(b);
        }
        if (a != b && !(path_is_sep(a) && path_is_sep(b))) return false;
    }
    if (blen < path.len && !path_is_sep(path.ptr[blen])) return false;
    rest = blen;
    while (rest < path.len && path_is_sep(path.ptr[rest])) rest++;
    *out = rest < path.len ? (Str){path.ptr + rest, path.len - rest} : S(".");
    return true;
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
