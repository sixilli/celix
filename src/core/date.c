#include "core/date.h"

#include <string.h>

#include "core/strbuf.h"

#define SECONDS_PER_DAY 86400
// Days from 0000-03-01 to 1970-01-01, and in 400 years.
#define DAYS_TO_EPOCH 719468
#define DAYS_PER_ERA 146097

// The days are counted from 0000-03-01 in eras of 400 years, which repeat,
// with years starting in March so that a leap day is a year's last (after
// Howard Hinnant's "chrono-Compatible Low-Level Date Algorithms").
Date date_from_unix(i64 seconds, i64 offset) {
    i64 at = seconds + offset, days = at / SECONDS_PER_DAY, era, of_era, year_of_era, day_of_year;
    i64 month_from_march;
    Date out;

    if (at % SECONDS_PER_DAY < 0) days--;
    days += DAYS_TO_EPOCH;
    era = (days >= 0 ? days : days - (DAYS_PER_ERA - 1)) / DAYS_PER_ERA;
    of_era = days - era * DAYS_PER_ERA;
    year_of_era = (of_era - of_era / 1460 + of_era / 36524 - of_era / (DAYS_PER_ERA - 1)) / 365;
    day_of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    month_from_march = (5 * day_of_year + 2) / 153;
    out.day = (i32)(day_of_year - (153 * month_from_march + 2) / 5 + 1);
    out.month = (i32)(month_from_march < 10 ? month_from_march + 3 : month_from_march - 9);
    out.year = year_of_era + era * 400 + (out.month <= 2);
    return out;
}

// What date_find and date_add recognise: a digit stands for a digit, the
// other characters for themselves. The first two are dates, the others times.
static const char *const SHAPES[] = {"dddd-dd-dd", "dddd/dd/dd", "dd:dd:dd", "dd:dd"};
#define SHAPE_COUNT 4
#define FIRST_TIME_SHAPE 2
#define AMOUNT_MAX 1000000000

static bool is_digit(u8 c) {
    return c >= '0' && c <= '9';
}

static i32 days_in_month(i64 year, i32 month) {
    static const i32 DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return DAYS[month - 1] + (month == 2 && leap);
}

// The shape `text` is written in, with its fields in `v` (a missing seconds
// field is 0); -1 if it is none, or a field is out of range.
static int date_parse(Str text, i64 v[3]) {
    int shape;
    isize i;
    for (shape = 0; shape < SHAPE_COUNT; shape++) {
        const char *form = SHAPES[shape];
        int field = 0;
        bool fits = (isize)strlen(form) == text.len;
        v[0] = v[1] = v[2] = 0;
        for (i = 0; fits && i < text.len; i++) {
            if (form[i] != 'd') {
                fits = text.ptr[i] == (u8)form[i];
                field++;
            } else {
                fits = is_digit(text.ptr[i]);
                v[field] = v[field] * 10 + (text.ptr[i] - '0');
            }
        }
        if (!fits) continue;
        if (shape < FIRST_TIME_SHAPE) {
            if (v[1] >= 1 && v[1] <= 12 && v[2] >= 1 && v[2] <= days_in_month(v[0], (i32)v[1])) {
                return shape;
            }
        } else if (v[0] < 24 && v[1] < 60 && v[2] < 60) {
            return shape;
        }
    }
    return -1;
}

bool date_find(Str line, isize at, isize *out_from, isize *out_to) {
    int shape;
    isize from;
    i64 v[3];
    *out_from = *out_to = at;
    for (shape = 0; shape < SHAPE_COUNT; shape++) {
        isize len = (isize)strlen(SHAPES[shape]);
        for (from = at - len + 1; from <= at; from++) {
            if (from < 0 || from + len > line.len) continue;
            if ((from > 0 && is_digit(line.ptr[from - 1])) ||
                (from + len < line.len && is_digit(line.ptr[from + len]))) {
                continue;
            }
            if (date_parse((Str){line.ptr + from, len}, v) == shape) {
                *out_from = from;
                *out_to = from + len;
                return true;
            }
        }
    }
    return false;
}

// Days since 1970-01-01 of `year`-`month`-`day`; the inverse of what
// date_from_unix does with the days it counts.
static i64 days_from_civil(i64 year, i32 month, i32 day) {
    i64 y = year - (month <= 2), era = (y >= 0 ? y : y - 399) / 400, of_era = y - era * 400;
    i64 day_of_year = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    i64 day_of_era = of_era * 365 + of_era / 4 - of_era / 100 + day_of_year;
    return era * DAYS_PER_ERA + day_of_era - DAYS_TO_EPOCH;
}

Status date_add(Arena *a, Str text, isize at, i64 amount, Str *out) {
    i64 v[3], year, months;
    int shape = date_parse(text, v), field = 0;
    isize i;
    StrBuf buf;

    *out = (Str){0};
    if (shape < 0) return CX_ERR_INVALID_ARG;
    if (amount > AMOUNT_MAX || amount < -AMOUNT_MAX) return CX_ERR_OVERFLOW;
    for (i = 0; i < at; i++) field += !is_digit(text.ptr[i]);
    strbuf_init(&buf, a);
    if (shape >= FIRST_TIME_SHAPE) {
        static const i64 UNIT[] = {3600, 60, 1};
        i64 seconds = (v[0] * 3600 + v[1] * 60 + v[2] + amount * UNIT[field]) % SECONDS_PER_DAY;
        if (seconds < 0) seconds += SECONDS_PER_DAY;
        TRY(strbuf_appendf(&buf, "%02d:%02d", (int)(seconds / 3600), (int)(seconds / 60 % 60)));
        if (shape == FIRST_TIME_SHAPE) TRY(strbuf_appendf(&buf, ":%02d", (int)(seconds % 60)));
    } else {
        Date d;
        if (field == 2) {
            d = date_from_unix((days_from_civil(v[0], (i32)v[1], (i32)v[2]) + amount) *
                                   SECONDS_PER_DAY,
                               0);
        } else {
            months = v[0] * 12 + (v[1] - 1) + (field == 0 ? amount * 12 : amount);
            year = (months >= 0 ? months : months - 11) / 12;
            d.year = year;
            d.month = (i32)(months - year * 12) + 1;
            d.day = (i32)v[2];
            if (d.day > days_in_month(d.year, d.month)) d.day = days_in_month(d.year, d.month);
        }
        if (d.year < 0 || d.year > 9999) return CX_ERR_OVERFLOW;
        TRY(strbuf_appendf(&buf, "%04d%c%02d%c%02d", (int)d.year, text.ptr[4], d.month,
                           text.ptr[4], d.day));
    }
    *out = strbuf_str(&buf);
    return CX_OK;
}
