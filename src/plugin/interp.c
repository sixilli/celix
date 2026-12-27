#include "plugin/interp.h"

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include "port/clock.h"
#include "prof/prof.h"

// How many instructions Lua runs between two looks at the clock: often
// enough that an allowance is overrun by well under a millisecond, seldom
// enough that the look costs nothing that can be measured.
#define INTERP_HOOK_INSTRUCTIONS 2000

static void *on_alloc(void *heap, void *block, size_t old_size, size_t new_size) {
    return heap_resize(heap, block, old_size, new_size);
}

// Lua calls this for an error raised outside every protected call, and ends
// the process when it returns. Nothing here runs Lua outside interp_call, so
// it is a broken invariant, and ends as a failed assertion does: through the
// panic hooks, which put the terminal back and keep the user's work.
static int on_panic(lua_State *lua) {
    (void)lua;
    assert_fail_("an error was raised in Lua outside interp_call", __FILE__, __LINE__);
}

// The count hook: enforces the allowances of the innermost call.
static void on_count(lua_State *lua, lua_Debug *debug) {
    Interp *in;
    InterpCall *call;
    u64 ms;

    (void)debug;
    memcpy(&in, lua_getextraspace(lua), sizeof(Interp *));
    call = in->call;
    if (!call) return;
    ms = (clock_now_ns() - call->start_ns) / 1000000U;
    call->elapsed_ms = ms;
    if (ms >= 50 && ms - call->last_poll_ms >= 25 && in->poll_interrupt) {
        call->last_poll_ms = ms;
        if (in->poll_interrupt(in->poll_interrupt_user)) {
            atomic_i32_store(&in->interrupted, 1);
        }
    }
    if (atomic_i32_load(&in->interrupted) != 0) {
        call->stopped = true;
        call->interrupted = true;
        lua_sethook(lua, on_count, LUA_MASKCOUNT, 1);
        luaL_error(lua, "interrupted after %d ms", (int)ms);
    }
    if (in->hard_ms > 0 && ms >= in->hard_ms) {
        // From here on every instruction is looked at, until the call is
        // over: code that catches the error is stopped at its next step,
        // wherever a count of instructions would have come round.
        call->stopped = true;
        lua_sethook(lua, on_count, LUA_MASKCOUNT, 1);
        luaL_error(lua, "stopped after %d ms: plugin-hard-limit is %d ms", (int)ms,
                   (int)in->hard_ms);
    }
    if (in->soft_ms > 0 && ms >= in->soft_ms && !call->slow) {
        call->slow = true;
        if (!call->quiet) {
            luaL_traceback(lua, lua, NULL, 0);
            if (call->api_call) {
                log_write(in->log, LOG_WARN,
                          "%s: %s (in %s) has run for %d ms (plugin-soft-limit is %d ms): %s",
                          call->who, call->what, call->api_call, (int)ms, (int)in->soft_ms,
                          lua_tostring(lua, -1));
            } else {
                log_write(in->log, LOG_WARN,
                          "%s: %s has run for %d ms (plugin-soft-limit is %d ms): %s", call->who,
                          call->what, (int)ms, (int)in->soft_ms, lua_tostring(lua, -1));
            }
            lua_pop(lua, 1);
        }
    }
}

// The message handler of every protected call: the error's text, whatever
// was raised, with the stack it was raised on.
static int on_error(lua_State *lua) {
    const char *message = lua_tostring(lua, 1);
    if (!message) message = luaL_tolstring(lua, 1, NULL);
    luaL_traceback(lua, lua, message, 1);
    return 1;
}

static int open_libraries(lua_State *lua) {
    luaL_openlibs(lua);
    return 0;
}

Status interp_init(Interp *in, usize memory_limit, Log *log, Err *err) {
    InterpCall call = {.who = "celix", .what = "start"};
    Status st;

    PROF_ZONE("interp_init");
    memset(in, 0, sizeof *in);
    st = arena_init(&in->arena, memory_limit * 2);
    if (st != CX_OK) {
        PROF_ZONE_END();
        return ERR(err, st, "cannot reserve %llu MiB for plugins",
                   (unsigned long long)(memory_limit >> 19));
    }
    heap_init(&in->heap, &in->arena, memory_limit);
    in->log = log;
    in->lua = lua_newstate(on_alloc, &in->heap);
    if (!in->lua) {
        arena_destroy(&in->arena);
        PROF_ZONE_END();
        return ERR(err, CX_ERR_OOM, "plugin-memory-limit is too small for an interpreter");
    }
    lua_atpanic(in->lua, on_panic);
    memcpy(lua_getextraspace(in->lua), &in, sizeof(Interp *));
    lua_sethook(in->lua, on_count, LUA_MASKCOUNT, INTERP_HOOK_INSTRUCTIONS);
    st = interp_call(in, &call, open_libraries, NULL, err);
    if (st != CX_OK) interp_destroy(in);
    PROF_ZONE_END();
    return st;
}

void interp_destroy(Interp *in) {
    if (in->lua) lua_close(in->lua);
    arena_destroy(&in->arena);
    memset(in, 0, sizeof *in);
}

Status interp_call(Interp *in, InterpCall *call, InterpBody body, void *arg, Err *err) {
    lua_State *lua = in->lua;
    int base = lua_gettop(lua), result;
    Status st = CX_OK;

    if (!lua_checkstack(lua, 3)) return ERR(err, CX_ERR_OOM, "no room on Lua's stack");
    PROF_ZONE("interp_call");
    call->slow = false;
    call->stopped = false;
    call->interrupted = false;
    call->api_call = NULL;
    call->elapsed_ms = 0;
    call->last_poll_ms = 0;
    call->parent = in->call;
    call->start_ns = clock_now_ns();
    in->call = call;
    lua_pushcfunction(lua, on_error);
    lua_pushcfunction(lua, body);
    lua_pushlightuserdata(lua, arg);
    result = lua_pcall(lua, 1, 0, base + 1);
    call->elapsed_ms = (clock_now_ns() - call->start_ns) / 1000000U;
    in->call = call->parent;
    if (call->interrupted) atomic_i32_store(&in->interrupted, 0);
    if (call->stopped) lua_sethook(lua, on_count, LUA_MASKCOUNT, INTERP_HOOK_INSTRUCTIONS);
    if (result != LUA_OK) {
        const char *message =
            lua_type(lua, -1) == LUA_TSTRING ? lua_tostring(lua, -1) : "an error with no message";
        const char *line_end = strchr(message, '\n');
        int first_line = line_end ? (int)(line_end - message) : (int)strlen(message);
        if (call->stopped && call->api_call) {
            log_write(in->log, LOG_ERROR, "%s: %s (in %s, %llu ms): %s", call->who, call->what,
                      call->api_call, (unsigned long long)call->elapsed_ms, message);
        } else if (call->stopped) {
            log_write(in->log, LOG_ERROR, "%s: %s (%llu ms): %s", call->who, call->what,
                      (unsigned long long)call->elapsed_ms, message);
        } else {
            log_write(in->log, LOG_ERROR, "%s: %s: %s", call->who, call->what, message);
        }
        if (result == LUA_ERRMEM) {
            st = ERR(err, CX_ERR_OOM, "out of memory: plugin-memory-limit is %llu MiB",
                     (unsigned long long)(in->heap.limit >> 20));
        } else if (call->interrupted) {
            st = ERR(err, CX_ERR_CANCELLED, "%.*s", first_line, message);
        } else {
            st = ERR(err, call->stopped ? CX_ERR_TIMEOUT : CX_ERR_PLUGIN, "%.*s", first_line,
                     message);
        }
    }
    lua_settop(lua, base);
    PROF_ZONE_END();
    return st;
}

Status interp_resume(Interp *in, lua_State *co, InterpCall *call, int nargs, int *out_nresults,
                     bool *out_yielded, Err *err) {
    int base = lua_gettop(in->lua);
    int nres = 0, result;
    Status st = CX_OK;

    *out_nresults = 0;
    *out_yielded = false;
    PROF_ZONE("interp_resume");
    // Lua 5.4 stores extra space and hooks per thread, not shared with main.
    memcpy(lua_getextraspace(co), &in, sizeof(Interp *));
    lua_sethook(co, on_count, LUA_MASKCOUNT, INTERP_HOOK_INSTRUCTIONS);
    call->slow = false;
    call->stopped = false;
    call->interrupted = false;
    call->api_call = NULL;
    call->elapsed_ms = 0;
    call->last_poll_ms = 0;
    call->parent = in->call;
    call->start_ns = clock_now_ns();
    in->call = call;
    result = lua_resume(co, in->lua, nargs, &nres);
    call->elapsed_ms = (clock_now_ns() - call->start_ns) / 1000000U;
    in->call = call->parent;
    if (call->interrupted) atomic_i32_store(&in->interrupted, 0);
    if (call->stopped) lua_sethook(co, on_count, LUA_MASKCOUNT, INTERP_HOOK_INSTRUCTIONS);
    if (result == LUA_YIELD) {
        *out_yielded = true;
        *out_nresults = nres;
    } else if (result == LUA_OK) {
        *out_nresults = nres;
    } else if (result == LUA_ERRMEM) {
        log_write(in->log, LOG_ERROR, "%s: %s: out of memory (plugin-memory-limit is %llu MiB)",
                  call->who, call->what, (unsigned long long)(in->heap.limit >> 20));
        st = ERR(err, CX_ERR_OOM, "out of memory: plugin-memory-limit is %llu MiB",
                 (unsigned long long)(in->heap.limit >> 20));
    } else {
        const char *raw =
            lua_type(co, -1) == LUA_TSTRING ? lua_tostring(co, -1) : "an error with no message";
        const char *message;
        const char *line_end;
        int first_line;
        luaL_traceback(in->lua, co, raw, 0);
        message = lua_tostring(in->lua, -1);
        line_end = strchr(message, '\n');
        first_line = line_end ? (int)(line_end - message) : (int)strlen(message);
        if (call->stopped && call->api_call) {
            log_write(in->log, LOG_ERROR, "%s: %s (in %s, %llu ms): %s", call->who, call->what,
                      call->api_call, (unsigned long long)call->elapsed_ms, message);
        } else if (call->stopped) {
            log_write(in->log, LOG_ERROR, "%s: %s (%llu ms): %s", call->who, call->what,
                      (unsigned long long)call->elapsed_ms, message);
        } else {
            log_write(in->log, LOG_ERROR, "%s: %s: %s", call->who, call->what, message);
        }
        st = ERR(err,
                 call->interrupted ? CX_ERR_CANCELLED
                                   : (call->stopped ? CX_ERR_TIMEOUT : CX_ERR_PLUGIN),
                 "%.*s", first_line, message);
        lua_settop(in->lua, base);
    }
    PROF_ZONE_END();
    return st;
}

void interp_interrupt(Interp *in) {
    if (in) atomic_i32_store(&in->interrupted, 1);
}
