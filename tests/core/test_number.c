#include "core/number.h"

#include "test.h"

// True if number_find finds [from, to) at `at` in `line`.
static bool finds(const char *line, isize at, isize from, isize to) {
    isize f, t;
    return number_find((Str){(const u8 *)line, (isize)strlen(line)}, at, &f, &t) && f == from &&
           t == to;
}

static bool misses(const char *line, isize at) {
    isize f, t;
    return !number_find((Str){(const u8 *)line, (isize)strlen(line)}, at, &f, &t) && f == at &&
           t == at;
}

// True if adding `amount` to `number` gives `want`.
static bool adds(Arena *a, const char *number, i64 amount, const char *want) {
    Str out;
    return number_add(a, (Str){(const u8 *)number, (isize)strlen(number)}, amount, &out) == CX_OK &&
           str_eq(out, (Str){(const u8 *)want, (isize)strlen(want)});
}

static bool refuses(Arena *a, const char *number, i64 amount, Status want) {
    Str out;
    return number_add(a, (Str){(const u8 *)number, (isize)strlen(number)}, amount, &out) == want &&
           out.len == 0;
}

void test_number(void) {
    Arena a;
    CHECK(arena_init(&a, MB(1)) == CX_OK);

    // Finding: the run of letters and digits around the position, if it is a number.
    CHECK(finds("x = 9", 4, 4, 5));
    CHECK(finds("x = 123;", 5, 4, 7));
    CHECK(finds("f(0x1F)", 2, 2, 6) && finds("f(0x1F)", 5, 2, 6));
    CHECK(finds("0b101 0o17", 1, 0, 5) && finds("0b101 0o17", 9, 6, 10));
    CHECK(finds("a = -12", 6, 4, 7) && finds("a = -12", 4, 4, 7)); // the sign, and on it
    CHECK(finds("a-1", 2, 2, 3));                                  // a minus, not a sign
    CHECK(finds("foo_1", 4, 4, 5));
    CHECK(misses("x = 9", 0) && misses("x = 9", 1) && misses("x = 9", 5));
    CHECK(misses("v2", 1) && misses("0xg", 0) && misses("0b2", 2) && misses("-", 0));

    // Decimal: the sign follows the value, and leading zeros keep the width.
    CHECK(adds(&a, "9", 1, "10") && adds(&a, "10", -1, "9"));
    CHECK(adds(&a, "0", -1, "-1") && adds(&a, "-1", 1, "0") && adds(&a, "-5", 3, "-2"));
    CHECK(adds(&a, "007", 1, "008") && adds(&a, "099", 1, "100") && adds(&a, "0999", 1, "1000"));
    CHECK(adds(&a, "-0", 1, "1"));
    CHECK(adds(&a, "9223372036854775806", 1, "9223372036854775807"));
    CHECK(adds(&a, "-9223372036854775807", -1, "-9223372036854775808"));
    // Other bases: prefix and case kept, the width always.
    CHECK(adds(&a, "0xff", 1, "0x100") && adds(&a, "0x0F", 1, "0x10") &&
          adds(&a, "0XAB", 1, "0XAC"));
    CHECK(adds(&a, "0x00ff", 1, "0x0100") && adds(&a, "0x10", -1, "0x0f"));
    CHECK(adds(&a, "0b0111", 1, "0b1000") && adds(&a, "0o7", 1, "0o10") &&
          adds(&a, "0B1", -1, "0B0"));
    CHECK(adds(&a, "0xfffffffffffffffe", 1, "0xffffffffffffffff"));
    // Overflow leaves the number as it was; so does what is not a number.
    CHECK(refuses(&a, "9223372036854775807", 1, CX_ERR_OVERFLOW));
    CHECK(refuses(&a, "-9223372036854775808", -1, CX_ERR_OVERFLOW));
    CHECK(refuses(&a, "99999999999999999999", 1, CX_ERR_OVERFLOW));
    CHECK(refuses(&a, "0xffffffffffffffff", 1, CX_ERR_OVERFLOW));
    CHECK(refuses(&a, "0x0", -1, CX_ERR_OVERFLOW));
    CHECK(refuses(&a, "12a", 1, CX_ERR_INVALID_ARG) && refuses(&a, "-0x1", 1, CX_ERR_INVALID_ARG));
    CHECK(refuses(&a, "", 1, CX_ERR_INVALID_ARG));

    // Parsing a whole string.
    {
        u64 u = 1;
        i64 i = 1;
        isize n = 1;
        u8 buf[NUMBER_FORMAT_MAX];
        CHECK(number_parse_u64(S("ff"), 16, &u) == CX_OK && u == 255);
        CHECK(number_parse_u64(S("FfFfFfFfFfFfFfFf"), 16, &u) == CX_OK && u == UINT64_MAX);
        CHECK(number_parse_u64(S("101"), 2, &u) == CX_OK && u == 5);
        CHECK(number_parse_u64(S("18446744073709551616"), 10, &u) == CX_ERR_OVERFLOW && u == 0);
        CHECK(number_parse_u64(S("12"), 2, &u) == CX_ERR_INVALID_ARG && u == 0);
        CHECK(number_parse_u64(S(""), 10, &u) == CX_ERR_INVALID_ARG);
        CHECK(number_parse_i64(S("-9223372036854775808"), &i) == CX_OK && i == INT64_MIN);
        CHECK(number_parse_i64(S("9223372036854775807"), &i) == CX_OK && i == INT64_MAX);
        CHECK(number_parse_i64(S("-0"), &i) == CX_OK && i == 0);
        CHECK(number_parse_i64(S("9223372036854775808"), &i) == CX_ERR_OVERFLOW && i == 0);
        CHECK(number_parse_i64(S("-"), &i) == CX_ERR_INVALID_ARG && number_parse_i64(S("+1"), &i) != CX_OK);
        CHECK(number_parse_count(S("0042"), &n) == CX_OK && n == 42);
        CHECK(number_parse_count(S("2147483647"), &n) == CX_OK && n == 2147483647);
        CHECK(number_parse_count(S("2147483648"), &n) == CX_ERR_OVERFLOW && n == 0);
        CHECK(number_parse_count(S("-1"), &n) == CX_ERR_INVALID_ARG && number_parse_count(S("5m"), &n) != CX_OK);

        n = number_format_u64(0, 10, false, buf);
        CHECK(n == 1 && buf[0] == '0');
        n = number_format_u64(0xBEEF, 16, true, buf);
        CHECK(n == 4 && str_eq((Str){buf, n}, S("BEEF")));
        n = number_format_u64(UINT64_MAX, 2, false, buf);
        CHECK(n == 64 && buf[0] == '1' && buf[63] == '1');
        n = number_format_i64(INT64_MIN, buf);
        CHECK(str_eq((Str){buf, n}, S("-9223372036854775808")));
        n = number_format_i64(1234, buf);
        CHECK(str_eq((Str){buf, n}, S("1234")));
    }

    arena_destroy(&a);
}
