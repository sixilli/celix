// The log: lines that say what happened, for whoever looks into a problem
// afterwards. Pure: a line is stamped, formatted and kept here, in a buffer
// the owner gives; the owner writes what is kept (`buf[0..len)`) to a file
// when it can, and then calls log_clear. Main thread only.
#ifndef CELIX_CORE_LOG_H
#define CELIX_CORE_LOG_H

#include "base/base.h"

// From the most severe; a log at a level keeps the lines of that level and
// those above it.
typedef enum LogLevel { LOG_OFF, LOG_ERROR, LOG_WARN, LOG_INFO, LOG_DEBUG } LogLevel;

// The most bytes of one line, its stamp and level included; a longer
// message is cut short.
#define LOG_LINE_MAX 1024

typedef struct Log {
    // Lines less severe than this are not kept; LOG_OFF keeps none. The
    // owner may change it at any time.
    LogLevel level;
    i64 (*clock_ms)(void); // stamps the lines: milliseconds since 1970, UTC
    u8 *buf;               // the lines kept and not yet written out
    isize len;
    isize cap;
    isize dropped; // lines not kept for want of room since the last log_clear
} Log;

void log_init(Log *log, u8 *buf, isize cap, LogLevel level, i64 (*clock_ms)(void));

// Keeps the line "2026-12-11T14:05:59.123Z WARN  <message>" if `level`
// (not LOG_OFF) is as severe as the log asks. Line breaks and other control
// characters in the message become spaces: one line is one entry. A line
// there is no room for is counted in `dropped`. `log` may be NULL, which
// keeps nothing.
void log_write(Log *log, LogLevel level, const char *fmt, ...) PRINTF_LIKE(3, 4);

// Forgets the lines kept, which the owner has written out. If any were
// dropped meanwhile, keeps an error line that says how many.
void log_clear(Log *log);

// The line log_write would keep for `message` at the moment `ms`
// (milliseconds since 1970, UTC), line break included, written into `out`;
// returns its length. Calls no library function and touches nothing but its
// arguments, so that a crash handler, or another thread with no Log of its
// own, can write a line in the same form.
isize log_format_line(u8 out[LOG_LINE_MAX], i64 ms, LogLevel level, Str message);

#endif
