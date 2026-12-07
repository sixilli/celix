// UTF-8 decoding, encoding and validation. Code points only; grapheme
// clusters and display width are a separate module.
//
// Invalid input never fails: each ill-formed sequence decodes to U+FFFD and
// consumes its maximal valid prefix (at least one byte), which is the
// substitution practice the Unicode standard recommends. Text therefore
// always decodes, and the same bytes always decode the same way.
#ifndef CELIX_CORE_UTF8_H
#define CELIX_CORE_UTF8_H

#include "base/base.h"

#define UTF8_REPLACEMENT 0xFFFDU
#define UTF8_MAX_CODEPOINT 0x10FFFFU
#define UTF8_MAX_BYTES 4

typedef struct Utf8Decoded {
    u32 codepoint; // UTF8_REPLACEMENT when !valid
    i32 len;       // bytes consumed, 1..4
    bool valid;
} Utf8Decoded;

// True for bytes of the form 10xxxxxx, which never start a code point.
static inline bool utf8_is_continuation(u8 byte) {
    return (byte & 0xC0) == 0x80;
}

// Decodes the code point starting at byte `at`. Requires 0 <= at < s.len.
Utf8Decoded utf8_decode(Str s, isize at);

// Writes `codepoint` to `out`. CX_ERR_INVALID_ARG for surrogates and values
// above U+10FFFF, in which case nothing is written and *out_len is 0.
MUST_CHECK Status utf8_encode(u32 codepoint, u8 out[UTF8_MAX_BYTES], isize *out_len);

// Start of the code point (or ill-formed byte) that ends at `at`.
// Requires 0 < at <= s.len.
isize utf8_prev(Str s, isize at);

// Appends `codepoint` to the `*len` bytes already in `buf`, which holds
// `cap`. False, and nothing changes, if it does not fit or is not a code
// point. For small fixed buffers that are typed into.
bool utf8_append(u8 *buf, isize cap, isize *len, u32 codepoint);

bool utf8_is_valid(Str s);

// Number of code points, counting each ill-formed sequence as one.
isize utf8_count(Str s);

#endif
