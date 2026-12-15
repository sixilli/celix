#include "core/line_history.h"

#include "core/str.h"

#include "test.h"

void test_line_history(void) {
    u8 buf[8];
    u8 big[LINE_HISTORY_MAX + 8];
    LineHistory h;
    isize i;

    line_history_init(&h, buf, (isize)sizeof buf);
    // Empty lines and a repeat of the newest are not kept; an older repeat is.
    line_history_add(&h, S(""));
    line_history_add(&h, S("w"));
    line_history_add(&h, S("w"));
    line_history_add(&h, S("q"));
    line_history_add(&h, S("w"));
    CHECK(h.count == 3 && str_eq(line_history_get(&h, 0), S("w")) &&
          str_eq(line_history_get(&h, 2), S("w")));

    // Out of room: the oldest go, as many as it takes.
    line_history_add(&h, S("abcdef"));
    CHECK(h.count == 3 && str_eq(line_history_get(&h, 0), S("q")) &&
          str_eq(line_history_get(&h, 2), S("abcdef")));
    line_history_add(&h, S("01234567"));
    CHECK(h.count == 1 && str_eq(line_history_get(&h, 0), S("01234567")));

    // Out of entries, with bytes to spare.
    line_history_init(&h, big, (isize)sizeof big);
    for (i = 0; i < LINE_HISTORY_MAX + 1; i++) line_history_add(&h, (i % 2) ? S("a") : S("b"));
    CHECK(h.count == LINE_HISTORY_MAX && str_eq(line_history_get(&h, 0), S("a")) &&
          str_eq(line_history_get(&h, LINE_HISTORY_MAX - 1), S("b")));
}
