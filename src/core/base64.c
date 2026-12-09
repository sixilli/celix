#include "core/base64.h"

static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

Status base64_encode(Str in, StrBuf *out) {
    isize i;
    for (i = 0; i < in.len; i += 3) {
        isize left = in.len - i;
        u32 group = (u32)in.ptr[i] << 16;
        u8 chars[4];
        if (left > 1) group |= (u32)in.ptr[i + 1] << 8;
        if (left > 2) group |= (u32)in.ptr[i + 2];
        chars[0] = (u8)ALPHABET[(group >> 18) & 63];
        chars[1] = (u8)ALPHABET[(group >> 12) & 63];
        chars[2] = left > 1 ? (u8)ALPHABET[(group >> 6) & 63] : (u8)'=';
        chars[3] = left > 2 ? (u8)ALPHABET[group & 63] : (u8)'=';
        TRY(strbuf_append(out, (Str){chars, 4}));
    }
    return CX_OK;
}
