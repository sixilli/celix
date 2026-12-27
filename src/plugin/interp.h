// Interp: the Lua interpreter and the one way into it.
//
// Lua's memory is a Heap over an arena reserved here (mem/heap.h), capped:
// past the cap Lua collects what it can and, if that is not enough, raises
// its out-of-memory error in whatever was running.
//
// Every run of Lua code goes through interp_call: under `lua_pcall` with a
// handler that adds the stack to the message, and under an InterpCall that
// says who is running and since when. A hook that Lua calls every few
// thousand instructions looks at the innermost InterpCall: past the soft
// allowance it notes it and logs where the code is, once a call; past the
// hard one it raises an error, there and at every later look, so that code
// which catches the error is stopped too. The hook cannot fire while Lua is
// inside a C function (a long `string.rep`, a child process waited for),
// and Lua switches hooks off while it runs a finalizer (`__gc`), here and
// when the interpreter is closed: those are the watchdog's to notice
// (platform/watchdog.h).
//
// Main thread only.
#ifndef CELIX_PLUGIN_INTERP_H
#define CELIX_PLUGIN_INTERP_H

#include "base/atomic.h"
#include "base/base.h"
#include "core/log.h"
#include "mem/arena.h"
#include "mem/heap.h"

struct lua_State;

// What a call into Lua is and may spend. The caller fills the first four
// and keeps the struct until interp_call returns, which fills the rest.
typedef struct InterpCall {
    const char *who;      // the plugin, or the file that is being read
    const char *what;     // the entry point: "setup", "command todo_list"
    void *owner;          // the caller's own; not looked at here
    bool quiet;           // the soft allowance is not logged: `who` was told before
    bool slow;            // it went past the soft allowance
    bool stopped;         // it went past the hard one, or was interrupted
    bool interrupted;     // stopped by interp_interrupt (Ctrl-C) rather than hard_ms
    const char *api_call; // celix API function currently in progress, if any
    u64 start_ns;
    u64 elapsed_ms;
    u64 last_poll_ms;
    struct InterpCall *parent; // the call this one was made inside; NULL for none
} InterpCall;

typedef struct Interp {
    struct lua_State *lua; // NULL until interp_init, and after interp_destroy
    Arena arena;           // everything Lua holds
    Heap heap;             // over `arena`; its `limit` is the cap
    // The allowances in milliseconds, 0 for none; the owner may change them
    // at any time.
    u32 soft_ms;
    u32 hard_ms;
    AtomicI32 interrupted; // set by interp_interrupt (e.g. Ctrl-C) to unwind the running call
    bool (*poll_interrupt)(void *user);
    void *poll_interrupt_user;
    InterpCall *call;      // the innermost call running; NULL outside Lua
    Log *log;              // where failures and slow calls are written, in full; may be NULL
} Interp;

// The body of a call: a C function run inside the protected call, with
// `arg` of interp_call as a light userdata at index 1. It may raise Lua
// errors, and so must hold no arena mark and no OS resource when it calls
// anything of Lua's that can raise.
typedef int (*InterpBody)(struct lua_State *lua);

// Creates the interpreter with the whole standard library, Lua's memory
// capped at `memory_limit` bytes (twice that is reserved, see mem/heap.h).
// Lua keeps the address of `in`: it must stay where it is until destroyed.
// CX_ERR_OOM, with the reason in `err`, if the memory cannot be reserved or
// does not hold a bare interpreter. Pair
// with interp_destroy, which closes what Lua code left open (files of its
// `io` library) and releases the memory.
MUST_CHECK Status interp_init(Interp *in, usize memory_limit, Log *log, Err *err);
void interp_destroy(Interp *in);

// Runs `body` in the interpreter under `call`. On failure `err` holds the
// first line of the error, the log has "<who>: <what>:" and the whole
// message with the stack, and Lua's stack is as it was. CX_ERR_PLUGIN for an
// error raised by the code, CX_ERR_TIMEOUT if the hard allowance stopped it,
// CX_ERR_OOM if the memory cap did.
MUST_CHECK Status interp_call(Interp *in, InterpCall *call, InterpBody body, void *arg, Err *err);

// Resumes coroutine `co` with `nargs` arguments on top of `co`'s stack, under
// `call`. Installs the extra space pointer and count hook on `co` first (Lua
// 5.4 keeps both per-thread). `*out_yielded` is true on LUA_YIELD, false on
// LUA_OK or error. Error reporting matches interp_call.
MUST_CHECK Status interp_resume(Interp *in, struct lua_State *co, InterpCall *call, int nargs,
                                int *out_nresults, bool *out_yielded, Err *err);

// Requests the running Lua call to unwind at its next instruction-hook check
// (safe to call from another thread or signal handler).
void interp_interrupt(Interp *in);

#endif
