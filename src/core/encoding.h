// Encodings of text files other than UTF-8: telling which one a file is in,
// and converting between it and the UTF-8 the editor holds text in. Pure:
// bytes in, bytes out, with no help from the operating system.
#ifndef CELIX_CORE_ENCODING_H
#define CELIX_CORE_ENCODING_H

#include "base/base.h"
#include "mem/arena.h"

typedef enum Encoding {
    ENCODING_UTF8,
    ENCODING_UTF16LE,
    ENCODING_UTF16BE,
    // Windows' code page for Western European text. The five bytes it leaves
    // undefined stand for the C1 controls of the same number, as in the
    // WHATWG encoding standard, so that any bytes read in it are written
    // back the same.
    ENCODING_WINDOWS_1252,
    ENCODING_COUNT
} Encoding;

// The name of an encoding as it is typed and shown: "utf-8", "utf-16le",
// "utf-16be", "windows-1252".
Str encoding_name(Encoding e);
// The encoding of a name encoding_name gives, in any letter case, or
// "cp1252" for Windows-1252. False for one it does not know.
bool encoding_from_name(Str name, Encoding *out);
// The byte order mark of an encoding, which a file may begin with; empty for
// Windows-1252, which has none.
Str encoding_bom(Encoding e);

// How many bytes from the start of a file encoding_sniff looks at.
#define ENCODING_SNIFF_BYTES 4096

// What the start of a file says of its encoding: a byte order mark, whose
// length goes in `*out_bom_len`; or else UTF-16 without one, when at least
// a quarter of its first ENCODING_SNIFF_BYTES bytes' pairs have a zero byte
// on the same side and none has one on the other (ASCII text, two bytes a
// character). ENCODING_UTF8 when neither is found.
Encoding encoding_sniff(Str head, isize *out_bom_len);

// The encoding of the whole file `bytes`: what encoding_sniff says, if the
// file is wholly in it (UTF-8 with a byte order mark is taken as it is, valid
// or not); else UTF-8 if it is valid UTF-8; else Windows-1252.
// `*out_bom_len` is the length of the byte order mark it begins with, 0 for
// none.
Encoding encoding_detect(Str bytes, isize *out_bom_len);

// How much of `bytes`, a piece of a file in `e` that goes on after it, ends
// on a whole character: all of it but for the bytes at its end that begin
// one the next piece finishes (at most three). Pieces cut so, each with the
// bytes left over from the one before put in front of it, decode and check
// (utf8_is_valid) as the whole file does.
isize encoding_whole_prefix(Encoding e, Str bytes);

// `bytes`, which are in `e` and do not begin with a byte order mark, as
// UTF-8 built in `a`. UTF-8 is passed on as it is, valid or not: `*out` is
// `bytes` itself. CX_ERR_ENCODING if `bytes` are not UTF-16 (an odd length,
// a surrogate without its pair), with the offset of the first unit that is
// not in `*out_bad`; that is 0 otherwise.
MUST_CHECK Status encoding_decode(Arena *a, Encoding e, Str bytes, Str *out, isize *out_bad);

// The UTF-8 `text` in `e`, built in `a`, without a byte order mark. UTF-8
// is passed on as it is: `*out` is `text` itself. CX_ERR_ENCODING if `text`
// holds a character `e` has no bytes for, or is not valid UTF-8, with the
// offset in `text` of the first such character in `*out_bad`; that is 0
// otherwise.
MUST_CHECK Status encoding_encode(Arena *a, Encoding e, Str text, Str *out, isize *out_bad);

#endif
