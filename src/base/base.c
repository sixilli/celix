#include "base/base.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/atomic.h"

// Process-wide by nature: there is one terminal to put back, and one
// session whose work a failed assertion should not take with it; an
// assertion has no argument through which to be handed them. Written by the
// main thread while setting up; `panicking` is taken by the first thread to
// fail, so that the hooks run once and never inside themselves.
static struct {
    PanicHook hooks[PANIC_HOOKS_MAX];
    void *users[PANIC_HOOKS_MAX];
    i32 count;
    AtomicI32 panicking;
} g_panic;

void panic_add_hook(PanicHook hook, void *user) {
    ASSERT(g_panic.count < PANIC_HOOKS_MAX);
    g_panic.hooks[g_panic.count] = hook;
    g_panic.users[g_panic.count] = user;
    g_panic.count++;
}

void panic_remove_hook(PanicHook hook, void *user) {
    i32 i, k;
    for (i = 0; i < g_panic.count; i++) {
        if (g_panic.hooks[i] != hook || g_panic.users[i] != user) continue;
        for (k = i + 1; k < g_panic.count; k++) {
            g_panic.hooks[k - 1] = g_panic.hooks[k];
            g_panic.users[k - 1] = g_panic.users[k];
        }
        g_panic.count--;
        return;
    }
}

_Noreturn void assert_fail_(const char *expr, const char *file, int line) {
    i32 i;
    if (atomic_i32_exchange(&g_panic.panicking, 1) == 0) {
        for (i = 0; i < g_panic.count; i++) g_panic.hooks[i](g_panic.users[i], expr, file, line);
    }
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
    case CX_ERR_ENCODING: return "not in the encoding";
    case CX_ERR_RETRY: return "asked again later";
    case CX_ERR_PLUGIN: return "plugin error";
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
