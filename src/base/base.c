#include "base/base.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

// Process-wide by nature: there is one terminal to put back.
static void (*g_panic_hook)(void);

void panic_set_hook(void (*hook)(void)) {
    g_panic_hook = hook;
}

_Noreturn void assert_fail_(const char *expr, const char *file, int line) {
    if (g_panic_hook) g_panic_hook();
    fprintf(stderr, "%s:%d: assertion failed: %s\n", file, line, expr);
    abort();
}

const char *status_name(Status st) {
    switch (st) {
    case CX_OK: return "ok";
    case CX_ERR_OOM: return "out of memory";
    case CX_ERR_INVALID_ARG: return "invalid argument";
    case CX_ERR_NOT_FOUND: return "not found";
    case CX_ERR_IO: return "i/o error";
    case CX_ERR_OVERFLOW: return "overflow";
    case CX_ERR_UNSUPPORTED: return "unsupported";
    case CX_ERR_ACCESS: return "permission denied";
    case CX_ERR_EXISTS: return "already exists";
    case CX_ERR_CANCELLED: return "cancelled";
    case CX_ERR_BUSY: return "busy";
    case CX_ERR_CHANGED: return "changed elsewhere";
    case CX_ERR_READ_ONLY: return "read-only";
    case CX_ERR_IS_DIR: return "is a directory";
    case CX_ERR_BAD_NAME: return "invalid name";
    case CX_ERR_TIMEOUT: return "timed out";
    case CX_STATUS_COUNT: break;
    }
    return "unknown status";
}

Status err_set_(Err *err, Status code, const char *file, int line, const char *fmt, ...) {
    if (err) {
        va_list ap;
        err->code = code;
        err->file = file;
        err->line = (i32)line;
        va_start(ap, fmt);
        vsnprintf(err->msg, sizeof err->msg, fmt, ap);
        va_end(ap);
    }
    return code;
}
