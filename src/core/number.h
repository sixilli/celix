// Number: numbers as program text writes them, found in a line and counted
// up or down. Decimal, with a minus sign or none; hexadecimal, binary and
// octal after the prefixes 0x, 0b and 0o (either case), with no sign.
#ifndef CELIX_CORE_NUMBER_H
#define CELIX_CORE_NUMBER_H

#include "base/base.h"
#include "mem/arena.h"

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
