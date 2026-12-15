#include "core/date.h"

#include <string.h>

#include "core/str.h"
#include "mem/arena.h"

#include "test.h"

static bool date_is(Date d, i64 year, i32 month, i32 day) {
    return d.year == year && d.month == month && d.day == day;
}

// True if date_add of `amount` at byte `at` of `text` writes `want`.
static bool date_is_text(Arena *a, const char *text, isize at, i64 amount, const char *want) {
    Str out;
    return date_add(a, (Str){(const u8 *)text, (isize)strlen(text)}, at, amount, &out) == CX_OK &&
           str_eq(out, (Str){(const u8 *)want, (isize)strlen(want)});
}

static Status date_add_status(Arena *a, const char *text, isize at, i64 amount) {
    Str out;
    return date_add(a, (Str){(const u8 *)text, (isize)strlen(text)}, at, amount, &out);
}

void test_date(void) {
    CHECK(date_is(date_from_unix(0, 0), 1970, 1, 1));
    CHECK(date_is(date_from_unix(-1, 0), 1969, 12, 31));
    CHECK(date_is(date_from_unix(951782400, 0), 2000, 2, 29));
    CHECK(date_is(date_from_unix(4107542400, 0), 2100, 3, 1));
    // 2023-11-14T22:13:20Z is the next day two hours east, and stays the
    // same day five hours west.
    CHECK(date_is(date_from_unix(1700000000, (i64)2 * 3600), 2023, 11, 15));
    CHECK(date_is(date_from_unix(1700000000, (i64)-5 * 3600), 2023, 11, 14));
    CHECK(date_is(date_from_unix(-62135596800, 0), 1, 1, 1));

    {
        Arena a;
        isize from, to;
        Str line = S("on 2026-12-11T14:05:59, 12:75 and 2026-13-01");
        CHECK(arena_init(&a, KB(4)) == CX_OK);

        // Found from any byte of it, and not as part of a longer run of digits.
        CHECK(date_find(line, 3, &from, &to) && from == 3 && to == 13);
        CHECK(date_find(line, 12, &from, &to) && from == 3 && to == 13);
        CHECK(date_find(line, 14, &from, &to) && from == 14 && to == 22);
        CHECK(date_find(line, 21, &from, &to) && from == 14 && to == 22);
        CHECK(!date_find(line, 13, &from, &to) && from == 13 && to == 13);
        CHECK(!date_find(line, 26, &from, &to) && !date_find(line, 38, &from, &to));
        CHECK(!date_find(S("12345-12-11"), 6, &from, &to));
        CHECK(date_find(S("14:05"), 0, &from, &to) && to == 5);

        // The field under the cursor changes, with carries to the left.
        CHECK(date_is_text(&a, "2026-12-31", 9, 1, "2027-01-01"));
        CHECK(date_is_text(&a, "2026-03-01", 9, -1, "2026-02-28"));
        CHECK(date_is_text(&a, "2024-03-01", 9, -1, "2024-02-29"));
        CHECK(date_is_text(&a, "2026-12-11", 6, 1, "2027-01-11"));
        CHECK(date_is_text(&a, "2026-01-31", 5, 1, "2026-02-28"));
        CHECK(date_is_text(&a, "2024-02-29", 3, 1, "2025-02-28"));
        CHECK(date_is_text(&a, "2026/12/11", 0, -1, "2025/12/11"));
        CHECK(date_is_text(&a, "2026-12-11", 7, 40, "2030-04-11"));
        CHECK(date_is_text(&a, "2026-12-11", 4, 1, "2027-12-11"));
        CHECK(date_is_text(&a, "14:05:59", 7, 1, "14:06:00"));
        CHECK(date_is_text(&a, "14:05:59", 3, 60, "15:05:59"));
        CHECK(date_is_text(&a, "23:59", 1, 1, "00:59"));
        CHECK(date_is_text(&a, "00:10", 4, -11, "23:59"));

        CHECK(date_add_status(&a, "9999-12-31", 9, 1) == CX_ERR_OVERFLOW);
        CHECK(date_add_status(&a, "0000-01-01", 9, -1) == CX_ERR_OVERFLOW);
        CHECK(date_add_status(&a, "2026-12-11", 0, INT64_MAX) == CX_ERR_OVERFLOW);
        CHECK(date_add_status(&a, "2026-02-30", 0, 1) == CX_ERR_INVALID_ARG);
        arena_destroy(&a);
    }
}
