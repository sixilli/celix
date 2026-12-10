#include "lsp/frame.h"

#include "core/str.h"

Status lsp_frame_init(LspFrame *f) {
    *f = (LspFrame){0};
    return arena_init(&f->arena, GB(1));
}

void lsp_frame_destroy(LspFrame *f) {
    if (f->arena.base) arena_destroy(&f->arena);
    *f = (LspFrame){0};
}

Status lsp_frame_feed(LspFrame *f, Str bytes) {
    u8 *to;
    if (f->broken || bytes.len <= 0) return CX_OK;
    // Everything taken out, or more than a megabyte of it: what is left
    // moves to the beginning of the memory, so that a stream that never
    // runs dry does not keep all it ever sent.
    if (f->start > 0 && ((usize)f->start == f->arena.used || f->start >= (isize)MB(1))) {
        usize left = f->arena.used - (usize)f->start;
        const u8 *from = f->arena.base + f->start;
        arena_reset(&f->arena);
        to = arena_push(&f->arena, left, 1);
        if (!to) return CX_ERR_OOM;
        memmove(to, from, left);
        f->start = 0;
    }
    to = arena_push(&f->arena, (usize)bytes.len, 1);
    if (!to) return CX_ERR_OOM;
    memcpy(to, bytes.ptr, (usize)bytes.len);
    return CX_OK;
}

// True if `line` is the header called `name`, whatever its letter case;
// `*out_value` is then what follows the colon, without blanks around it.
static bool header_is(Str line, Str name, Str *out_value) {
    isize n = name.len;
    if (line.len <= n || line.ptr[n] != ':') return false;
    if (!str_eq_ascii_case((Str){line.ptr, n}, name)) return false;
    *out_value = (Str){line.ptr + n + 1, line.len - n - 1};
    while (out_value->len > 0 && (out_value->ptr[0] == ' ' || out_value->ptr[0] == '\t')) {
        out_value->ptr++;
        out_value->len--;
    }
    while (out_value->len > 0 && (out_value->ptr[out_value->len - 1] == ' ' ||
                                  out_value->ptr[out_value->len - 1] == '\t')) {
        out_value->len--;
    }
    return true;
}

Status lsp_frame_next(LspFrame *f, bool *out_found, Str *out_body) {
    const u8 *data = f->arena.base + f->start;
    isize have = (isize)f->arena.used - f->start, header_end = -1, at, line_start = 0;
    isize length = -1;

    *out_found = false;
    *out_body = (Str){0};
    if (f->broken) return CX_ERR_INVALID_ARG;
    // The empty line that ends the header.
    for (at = 0; at + 3 < have && at < (isize)LSP_FRAME_HEADER_MAX; at++) {
        if (data[at] == '\r' && data[at + 1] == '\n' && data[at + 2] == '\r' &&
            data[at + 3] == '\n') {
            header_end = at;
            break;
        }
    }
    if (header_end < 0) {
        if (have >= (isize)LSP_FRAME_HEADER_MAX) {
            f->broken = true;
            return CX_ERR_INVALID_ARG;
        }
        return CX_OK; // the rest of the header is still to come
    }
    // Its lines: the length is the one that matters; others are passed over.
    for (at = 0; at <= header_end; at++) {
        Str value;
        isize digit;
        if (at < header_end && !(data[at] == '\r' && data[at + 1] == '\n')) continue;
        if (header_is((Str){data + line_start, at - line_start}, S("content-length"), &value)) {
            length = value.len > 0 ? 0 : -1;
            for (digit = 0; digit < value.len && length >= 0; digit++) {
                u8 c = value.ptr[digit];
                length = c >= '0' && c <= '9' ? length * 10 + (c - '0') : -1;
                if (length > (isize)LSP_FRAME_BODY_MAX) length = -1;
            }
            if (length < 0) break;
        }
        line_start = at + 2;
    }
    if (length < 0) {
        f->broken = true;
        return CX_ERR_INVALID_ARG;
    }
    if (have < header_end + 4 + length) return CX_OK; // the rest of the body is still to come
    *out_body = (Str){data + header_end + 4, length};
    *out_found = true;
    f->start += header_end + 4 + length;
    return CX_OK;
}

Status lsp_frame_write(StrBuf *out, Str body) {
    TRY(strbuf_appendf(out, "Content-Length: %d\r\n\r\n", (int)body.len));
    return strbuf_append(out, body);
}
