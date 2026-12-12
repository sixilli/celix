// Dates: the calendar day a moment falls on, for saying when something
// happened (a commit). Pure arithmetic; the caller supplies the moment and
// the offset of its time zone.
#ifndef CELIX_CORE_DATE_H
#define CELIX_CORE_DATE_H

#include "base/base.h"
#include "mem/arena.h"

// A day of the proleptic Gregorian calendar. `month` is 1 to 12, `day` 1 to
// 31.
typedef struct Date {
    i64 year;
    i32 month;
    i32 day;
} Date;

// The day that the moment `seconds` after 1970-01-01T00:00:00Z falls on, at
// a place `offset` seconds east of UTC. Either may be negative.
Date date_from_unix(i64 seconds, i64 offset);

// A date as 2026-12-11 or 2026/12/11, or a time of day as 14:05 or 14:05:59,
// found in a line. A date has a month of 1 to 12 and a day the month has; a
// time an hour below 24 and minutes and seconds below 60. Neither is joined
// to a digit on either side.
//
// The span of the date or time written at byte `at` of `line`, as
// [*out_from, *out_to). False if there is none there; the span is then
// empty at `at`.
bool date_find(Str line, isize at, isize *out_from, isize *out_to);

// `text`, a span as date_find finds them, with `amount` added to the field
// that byte `at` of it (0 <= at < text.len) is in, or the one before when
// that byte is a separator. Carries go into the fields to the left: a day
// past the end of the month goes into the month, a month past December into
// the year; a day of a month that is not as long in the new month or year
// becomes its last. A time wraps at midnight. Written in `a` in the same
// form. CX_ERR_INVALID_ARG if `text` is not a date or time;
// CX_ERR_OVERFLOW if the year leaves 0 to 9999 or `amount` is beyond a
// billion. On failure `*out` is empty.
MUST_CHECK Status date_add(Arena *a, Str text, isize at, i64 amount, Str *out);

#endif
