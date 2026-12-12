#include "core/log.h"

#include <stdarg.h>
#include <stdio.h>

#include "core/date.h"
#include "core/utf8.h"

#define MS_PER_DAY 86400000

void log_init(Log *log, u8 *buf, isize cap, LogLevel level, i64 (*clock_ms)(void)) {
    *log = (Log){.level = level, .clock_ms = clock_ms, .buf = buf, .cap = cap};
}

// The length of the stamp and level that begin every line:
// "2026-12-11T14:05:59.123Z WARN  ".
#define LOG_HEAD_LEN 31

isize log_format_line(u8 out[LOG_LINE_MAX], i64 ms, LogLevel level, Str message) {
    static const char NAMES[][6] = {
        [LOG_ERROR] = "ERROR", [LOG_WARN] = "WARN ", [LOG_INFO] = "INFO ", [LOG_DEBUG] = "DEBUG"};
    i64 days = ms / MS_PER_DAY - (ms % MS_PER_DAY < 0);
    i64 in_day = ms - days * MS_PER_DAY;
    Date date = date_from_unix(days * (MS_PER_DAY / 1000), 0);
    const i64 fields[] = {date.year,          date.month,          date.day,
                          in_day / 3600000,   in_day / 60000 % 60, in_day / 1000 % 60,
                          in_day % 1000};
    static const u8 WIDTHS[] = {4, 2, 2, 2, 2, 2, 3};
    static const char AFTER[] = "--T::.Z";
    isize len = 0, room, i;
    usize f;

    ASSERT(level != LOG_OFF);
    // Each field in its width, zeros in front; a year past 9999 keeps its
    // last four digits, which only a clock gone wrong would give.
    for (f = 0; f < ARRAY_COUNT(fields); f++) {
        i64 value = fields[f] < 0 ? 0 : fields[f];
        for (i = WIDTHS[f] - 1; i >= 0; i--) {
            out[len + i] = (u8)('0' + value % 10);
            value /= 10;
        }
        len += WIDTHS[f];
        out[len++] = (u8)AFTER[f];
    }
    out[len++] = ' ';
    memcpy(out + len, NAMES[level], 5);
    len += 5;
    out[len++] = ' ';
    ASSERT(len == LOG_HEAD_LEN);
    // The line, its break included, is at most LOG_LINE_MAX - 1 bytes. A
    // message cut short may end inside a character: it ends before that
    // character instead.
    room = LOG_LINE_MAX - len - 2;
    if (message.len > room) message.len = utf8_prev(message, room + 1);
    for (i = 0; i < message.len; i++) {
        u8 c = message.ptr[i];
        out[len++] = c < ' ' || c == 0x7F ? (u8)' ' : c;
    }
    out[len++] = '\n';
    return len;
}

void log_write(Log *log, LogLevel level, const char *fmt, ...) {
    char message[LOG_LINE_MAX];
    u8 line[LOG_LINE_MAX];
    isize len;
    va_list ap;
    int n;

    ASSERT(level != LOG_OFF);
    if (!log || level > log->level) return;
    va_start(ap, fmt);
    n = vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    len = n < 0 ? 0 : n >= (int)sizeof message ? (isize)sizeof message - 1 : n;
    len = log_format_line(line, log->clock_ms(), level, (Str){(const u8 *)message, len});
    if (len > log->cap - log->len) {
        log->dropped++;
        return;
    }
    memcpy(log->buf + log->len, line, (usize)len);
    log->len += len;
}

void log_clear(Log *log) {
    isize dropped = log->dropped;
    log->len = 0;
    log->dropped = 0;
    if (dropped > 0) {
        log_write(log, LOG_ERROR, "%lld lines were not kept: more came at once than the log holds",
                  (long long)dropped);
    }
}
