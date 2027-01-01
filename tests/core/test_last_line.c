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

    // Diagnostic prefers the first error/fatal line over trailing status output.
    l = (LastLine){0};
    last_line_feed(&l, S("parser.c\nscanner.c\n"
                         "src/scanner.c(1660): error C2143: syntax error\n"
                         "src/scanner.c(1661): error C2059: bad token\n"
                         "Generating Code...\n"));
    CHECK(strcmp(last_line_text(&l), "Generating Code...") == 0);
    CHECK(strcmp(last_line_diagnostic(&l), "src/scanner.c(1660): error C2143: syntax error") == 0);

    l = (LastLine){0};
    last_line_feed(&l, S("src/a.c:1: error: bad\n1 error generated.\n"));
    CHECK(strcmp(last_line_diagnostic(&l), "src/a.c:1: error: bad") == 0);

    l = (LastLine){0};
    last_line_feed(&l, S("fatal: path too long\ntrailing note\n"));
    CHECK(strcmp(last_line_diagnostic(&l), "fatal: path too long") == 0);

    // Without an error marker, falls back to the last line.
    l = (LastLine){0};
    last_line_feed(&l, S("pcre2_error.c\nall done\n"));
    CHECK(strcmp(last_line_diagnostic(&l), "all done") == 0);
}
