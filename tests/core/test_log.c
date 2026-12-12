#include "core/log.h"

#include "test.h"

// 2026-12-11T14:05:59.123Z
static i64 fixed_clock(void) {
    return 1796997959123LL;
}

static bool log_is(const Log *log, Str want) {
    return str_eq((Str){log->buf, log->len}, want);
}

void test_log(void) {
    u8 buf[100];
    char long_message[LOG_LINE_MAX + 10];
    Log log;

    log_init(&log, buf, sizeof buf, LOG_WARN, fixed_clock);
    log_write(&log, LOG_WARN, "a %s\nin two", "line");
    log_write(&log, LOG_INFO, "not kept at this level");
    log_write(&log, LOG_ERROR, "%d", 42);
    CHECK(log_is(&log, S("2026-12-11T14:05:59.123Z WARN  a line in two\n"
                         "2026-12-11T14:05:59.123Z ERROR 42\n")));
    log_write(NULL, LOG_ERROR, "nowhere");

    // What does not fit is counted, and said once the rest is written out.
    log_write(&log, LOG_ERROR, "%s", "this line is one too many for the room that is left");
    log_write(&log, LOG_ERROR, "and this one");
    CHECK(log.dropped == 2);
    log_clear(&log);
    CHECK(log_is(&log, S("2026-12-11T14:05:59.123Z ERROR 2 lines were not kept: more came at "
                         "once than the log holds\n")));
    log_clear(&log);
    CHECK(log.len == 0);

    // A long message is cut short, never inside a character: here an "é"
    // whose second byte would be the first not to fit.
    {
        u8 big[2 * LOG_LINE_MAX];
        memset(long_message, 'x', sizeof long_message - 3);
        memcpy(long_message + LOG_LINE_MAX - 34, "\xC3\xA9", 2);
        long_message[sizeof long_message - 3] = 0;
        log_init(&log, big, sizeof big, LOG_DEBUG, fixed_clock);
        log_write(&log, LOG_DEBUG, "%s", long_message);
        CHECK(log.len == LOG_LINE_MAX - 2 && log.buf[log.len - 1] == '\n');
        CHECK(log.buf[log.len - 2] == 'x');
    }
}
