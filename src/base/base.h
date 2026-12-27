// Foundation types shared by every module: integer aliases, Status, Err, Str.
#ifndef CELIX_BASE_BASE_H
#define CELIX_BASE_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;
typedef ptrdiff_t isize;
typedef size_t usize;

#if defined(__GNUC__) || defined(__clang__)
#define MUST_CHECK __attribute__((warn_unused_result))
#define PRINTF_LIKE(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#define VPRINTF_LIKE(fmt_idx) __attribute__((format(printf, fmt_idx, 0)))
#elif defined(_MSC_VER)
#include <sal.h>
#define MUST_CHECK _Check_return_
#define PRINTF_LIKE(fmt_idx, arg_idx)
#define VPRINTF_LIKE(fmt_idx)
#else
#define MUST_CHECK
#define PRINTF_LIKE(fmt_idx, arg_idx)
#define VPRINTF_LIKE(fmt_idx)
#endif

#define KB(n) ((usize)(n) << 10)
#define MB(n) ((usize)(n) << 20)
#define GB(n) ((usize)(n) << 30)
#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))
// The strictest alignment any ordinary type needs on our targets.
#define CX_MAX_ALIGN 16

// Compile-time facts about the target. These are constants, not I/O, so pure
// code may use them.
#ifdef _WIN32
#define CX_DIR_SEP '\\'
#define CX_BACKSLASH_IS_SEP 1 // '/' separates directories everywhere; a backslash only here
#define CX_PATH_LIST_SEP ';'
#define CX_EXE_SUFFIX ".exe"
#define CX_DYLIB_SUFFIX ".dll" // a shared library loaded at run time
#define CX_CRLF_NATIVE 1       // text files end their lines in "\r\n" by custom
#define CX_SHELL "cmd", "/C"   // the user's shell and how it is told to run one line
#else
#define CX_DIR_SEP '/'
#define CX_BACKSLASH_IS_SEP 0
#define CX_PATH_LIST_SEP ':'
#define CX_EXE_SUFFIX ""
#define CX_DYLIB_SUFFIX ".so" // on macOS too, for what is loaded and not linked
#define CX_CRLF_NATIVE 0
#define CX_SHELL "sh", "-c"
#endif

// ---------------------------------------------------------------------------
// Assertions: programmer errors only. Runtime failures use Status.
// ---------------------------------------------------------------------------

// Reports the failed assertion and ends the process; never returns, which
// tells the compilers and analyzers that what an ASSERT checks holds after it.
_Noreturn void assert_fail_(const char *expr, const char *file, int line);

// Functions to call before a failed assertion reports itself and aborts, in
// the order they were added, on whichever thread failed: the terminal layer
// puts the screen back so the report can be seen, the application writes
// what it can of the user's work. Each is given the assertion's expression
// and where it is. An assertion that fails inside a hook, or while another
// thread is in them, skips them all. At most PANIC_HOOKS_MAX; adding one
// more is a programmer error.
#define PANIC_HOOKS_MAX 4
typedef void (*PanicHook)(void *user, const char *expr, const char *file, int line);
void panic_add_hook(PanicHook hook, void *user);
// Removes the hook added with the same `hook` and `user`, if there is one.
void panic_remove_hook(PanicHook hook, void *user);

#ifdef CELIX_DEBUG
#define ASSERT(c) ((c) ? (void)0 : assert_fail_(#c, __FILE__, __LINE__))
#else
#define ASSERT(c) ((void)sizeof(c))
#endif

// ---------------------------------------------------------------------------
// Status: the return type of every function that can fail at runtime.
// ---------------------------------------------------------------------------

typedef enum Status {
    CX_OK = 0,
    CX_ERR_OOM,
    CX_ERR_INVALID_ARG,
    CX_ERR_NOT_FOUND,
    CX_ERR_IO,
    CX_ERR_OVERFLOW,
    CX_ERR_UNSUPPORTED,
    CX_ERR_ACCESS,    // permission denied
    CX_ERR_EXISTS,    // already exists
    CX_ERR_CANCELLED, // stopped on request before finishing
    CX_ERR_BUSY,      // in use, or not possible right now
    CX_ERR_CHANGED,   // changed by someone else since it was last seen
    CX_ERR_READ_ONLY, // the file may not be written
    CX_ERR_IS_DIR,    // a directory where a file was wanted
    CX_ERR_BAD_NAME,  // a name the system cannot have: reserved characters, too long
    CX_ERR_TIMEOUT,   // no answer came in the time allowed
    CX_ERR_ENCODING,  // bytes not in the encoding, or a character it cannot hold
    CX_ERR_RETRY,     // the other side could not answer now and asks to be asked again
    CX_ERR_PLUGIN,    // a plugin's code raised an error
    CX_STATUS_COUNT
} Status;

const char *status_name(Status st);

// Propagate a failure to the caller.
#define TRY(expr)                                                              \
    do {                                                                       \
        Status try_st_ = (expr);                                               \
        if (try_st_ != CX_OK) return try_st_;                                  \
    } while (0)

// ---------------------------------------------------------------------------
// Err: human-readable context for a failure. Filled once, where the failure
// happens; layers in between only propagate the Status.
// ---------------------------------------------------------------------------

typedef struct Err {
    Status code;
    i32 line;
    const char *file;
    char msg[200];
} Err;

// Records the failure in `err` (which may be NULL) and returns `code`, so the
// failing site reads: return ERR(err, CX_ERR_IO, "cannot open %s", path);
// `code` is a failure, never CX_OK: err_failed_ says so where the compilers'
// analyzers can see it, which they cannot inside err_set_.
Status err_set_(Err *err, Status code, const char *file, int line, const char *fmt, ...)
    PRINTF_LIKE(5, 6);
static inline Status err_failed_(Status code) {
    ASSERT(code != CX_OK);
    return code;
}
#define ERR(err, code, ...) err_failed_(err_set_((err), (code), __FILE__, __LINE__, __VA_ARGS__))

// ---------------------------------------------------------------------------
// Str: non-owning UTF-8 slice. Not NUL-terminated.
// ---------------------------------------------------------------------------

typedef struct Str {
    const u8 *ptr;
    isize len;
} Str;

// A string literal as a Str. Only a literal: the "" joined to it makes
// anything else (a pointer, which sizeof would measure wrongly) fail to
// compile. Other strings: str_from_cstr in core/str.h.
#define S(lit) ((Str){(const u8 *)("" lit), (isize)sizeof("" lit) - 1})
// For static initializers, where a compound literal is not a constant.
#define S_INIT(lit) {(const u8 *)("" lit), (isize)sizeof("" lit) - 1}

static inline bool str_eq(Str a, Str b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, (usize)a.len) == 0);
}

#endif
