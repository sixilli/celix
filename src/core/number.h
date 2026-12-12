// Number: numbers as program text writes them, found in a line and counted
// up or down. Decimal, with a minus sign or none; hexadecimal, binary and
// octal after the prefixes 0x, 0b and 0o (either case), with no sign. Also
// the one place whole strings are read as integers and integers are written
// out as digits.
#ifndef CELIX_CORE_NUMBER_H
#define CELIX_CORE_NUMBER_H

#include "base/base.h"
#include "mem/arena.h"

// The most bytes number_format_u64 and number_format_i64 write: the digits
// of a u64 in base 2, or a minus sign and the digits of an i64 in base 10.
#define NUMBER_FORMAT_MAX 64

// `s` as a whole unsigned number in `base` (2 to 16, either case of letters):
// digits and nothing else, no sign, prefix or space. CX_ERR_INVALID_ARG if
// `s` is empty or has another byte; CX_ERR_OVERFLOW if the value does not fit
// in 64 bits. On failure `*out` is 0.
MUST_CHECK Status number_parse_u64(Str s, u32 base, u64 *out);

// `s` as a whole decimal number, with a minus sign or none. As
// number_parse_u64, and CX_ERR_OVERFLOW outside the range of an i64.
MUST_CHECK Status number_parse_i64(Str s, i64 *out);

// The non-negative decimal number `s` is made of, and nothing else (no sign,
// no space). CX_ERR_INVALID_ARG if `s` is empty or has another byte;
// CX_ERR_OVERFLOW if the number exceeds INT32_MAX. On failure `*out` is 0.
MUST_CHECK Status number_parse_count(Str s, isize *out);

// Writes `value` in `base` (2 to 16), with lower case letters, or capitals if
// `upper`, into `buf` and returns the length written: at least 1, no
// terminator, no prefix.
isize number_format_u64(u64 value, u32 base, bool upper, u8 buf[NUMBER_FORMAT_MAX]);

// Writes `value` in decimal, with a minus sign if it is negative, as
// number_format_u64 does, and returns the length written.
isize number_format_i64(i64 value, u8 buf[NUMBER_FORMAT_MAX]);

// The number written at byte `at` of `line`, as [*out_from, *out_to): the
// run of ASCII letters and digits around `at`, if that run is a number in
// one of the forms above, and for a decimal number the minus sign before
// it, if that sign does not follow a letter or a digit (in `a-1` the number
// is 1). A position on a minus sign is on what follows it. False if there
// is no number there.
bool number_find(Str line, isize at, isize *out_from, isize *out_to);

// `number`, written as number_find finds them, with `amount` added, written
// the same way in `a`: the same base and prefix, hexadecimal letters in the
// case they had, and at least as many digits as it had, wherever it had
// leading zeros and always outside decimal. CX_ERR_INVALID_ARG if `number`
// is not such a number; CX_ERR_OVERFLOW if it or the result does not fit in
// 64 bits, signed for decimal, or the result would be below zero outside
// decimal. On failure `*out` is empty.
MUST_CHECK Status number_add(Arena *a, Str number, i64 amount, Str *out);

#endif
