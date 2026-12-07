#include "core/last_line.h"

#include "test.h"

void test_last_line(void) {
    LastLine l = {0};
    u8 long_text[LAST_LINE_CAP * 2];

    CHECK(strcmp(last_line_text(&l), "") == 0);

    last_line_feed(&l, S("first\nsec"));
    last_line_feed(&l, S("ond\r\n"));
    CHECK(strcmp(last_line_text(&l), "second") == 0);
    last_line_feed(&l, S("third\t\x01line"));
    CHECK(strcmp(last_line_text(&l), "thirdline") == 0);

    memset(long_text, 'x', sizeof long_text);
    l = (LastLine){0};
    last_line_feed(&l, (Str){long_text, (isize)sizeof long_text});
    CHECK(strlen(last_line_text(&l)) == LAST_LINE_CAP - 1);
}
