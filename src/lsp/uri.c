#include "lsp/uri.h"

#include "core/path.h"
#include "core/strbuf.h"

// The characters that may stand as they are in the path of a name.
// Everything else is written as a percent sign and two hexadecimal digits.
static bool is_plain(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
           c == '.' || c == '_' || c == '~' || c == '/';
}

static int hex_value(u8 c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

Status lsp_uri_from_path(Arena *a, Str path, Str *out) {
    static const char HEX[] = "0123456789ABCDEF";
    StrBuf buf;
    isize i;

    *out = (Str){0};
    if (!path_is_absolute(path)) return CX_ERR_INVALID_ARG;
    strbuf_init(&buf, a);
    TRY(strbuf_append(&buf, S("file://")));
    // A path that starts with a drive has no slash of its own to start with.
    if (!path_is_sep(path.ptr[0])) TRY(strbuf_append_byte(&buf, '/'));
    for (i = 0; i < path.len; i++) {
        u8 c = path.ptr[i];
        if (path_is_sep(c)) c = '/';
        // The colon of a drive is left as it is: "C:", as servers write it.
        if (is_plain(c) || (c == ':' && i == 1 && !path_is_sep(path.ptr[0]))) {
            TRY(strbuf_append_byte(&buf, c));
        } else {
            u8 escaped[3];
            escaped[0] = '%';
            escaped[1] = (u8)HEX[c >> 4];
            escaped[2] = (u8)HEX[c & 15];
            TRY(strbuf_append(&buf, (Str){escaped, 3}));
        }
    }
    *out = strbuf_str(&buf);
    return CX_OK;
}

Status lsp_uri_to_path(Arena *a, Str uri, Str *out) {
    Str scheme = S("file://"), rest;
    u8 *path;
    isize i, n = 0;

    *out = (Str){0};
    if (uri.len < scheme.len || memcmp(uri.ptr, scheme.ptr, (usize)scheme.len) != 0) {
        return CX_ERR_UNSUPPORTED;
    }
    rest = (Str){uri.ptr + scheme.len, uri.len - scheme.len};
    // "file://host/path" is a file on another machine; "file:///path" and
    // "file://localhost/path" are on this one.
    if (rest.len >= 9 && memcmp(rest.ptr, "localhost", 9) == 0)
        rest = (Str){rest.ptr + 9, rest.len - 9};
    if (rest.len == 0 || rest.ptr[0] != '/') return CX_ERR_UNSUPPORTED;

    path = arena_push(a, (usize)rest.len + 1, 1);
    if (!path) return CX_ERR_OOM;
    for (i = 0; i < rest.len; i++) {
        u8 c = rest.ptr[i];
        if (c == '%') {
            int high = i + 2 < rest.len ? hex_value(rest.ptr[i + 1]) : -1;
            int low = i + 2 < rest.len ? hex_value(rest.ptr[i + 2]) : -1;
            if (high < 0 || low < 0 || (high == 0 && low == 0)) return CX_ERR_INVALID_ARG;
            c = (u8)(high * 16 + low);
            i += 2;
        }
        path[n++] = c;
    }
    // Where there are drives, "/C:/src" is "C:/src", and the separators
    // are the system's own.
    if (CX_BACKSLASH_IS_SEP) {
        if (n >= 3 && path[2] == ':' && path_is_absolute((Str){path + 1, n - 1})) {
            path++;
            n--;
        }
        for (i = 0; i < n; i++) {
            if (path[i] == '/') path[i] = CX_DIR_SEP;
        }
    }
    *out = (Str){path, n};
    return CX_OK;
}
