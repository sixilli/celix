#include "plugin/interp.h"

#include <lauxlib.h>
#include <lua.h>

#include "core/str.h"

#include "test.h"

static i64 no_clock(void) {
    return 0;
}

// Runs the Lua source given as the call's argument.
static int run_source(lua_State *lua) {
    if (luaL_loadstring(lua, lua_touserdata(lua, 1)) != LUA_OK) return lua_error(lua);
    lua_call(lua, 0, 0);
    return 0;
}

typedef struct PollState {
    int calls;
    bool trigger;
} PollState;

static bool on_test_poll(void *user) {
    PollState *ps = user;
    ps->calls++;
    return ps->trigger;
}

void test_interp(void) {
    static u8 lines[KB(8)];
    static char ok_source[] = "answer = 6 * 7";
    static char bad_source[] = "local function deep() error('it broke') end\ndeep()";
    Interp in;
    InterpCall call = {.who = "tester", .what = "a check"};
    Log log;
    Err err = {0};

    log_init(&log, lines, (isize)sizeof lines, LOG_INFO, no_clock);

    // Too little memory for an interpreter is a failure with nothing left.
    CHECK(interp_init(&in, KB(16), &log, &err) == CX_ERR_OOM);
    CHECK(in.lua == NULL && in.arena.base == NULL);

    CHECK(interp_init(&in, MB(16), &log, &err) == CX_OK);
    CHECK(in.lua != NULL && in.heap.used > 0 && in.heap.used <= MB(16));
    if (!in.lua) return;

    CHECK(interp_call(&in, &call, run_source, ok_source, &err) == CX_OK);
    CHECK(lua_getglobal(in.lua, "answer") == LUA_TNUMBER && lua_tointeger(in.lua, -1) == 42);
    lua_pop(in.lua, 1);

    // An error comes back as a status: its first line for the user, all of
    // it with the stack in the log, and nothing left on Lua's stack.
    log_clear(&log);
    CHECK(interp_call(&in, &call, run_source, bad_source, &err) == CX_ERR_PLUGIN);
    CHECK(strstr(err.msg, "it broke") != NULL && strchr(err.msg, '\n') == NULL);
    CHECK(str_find((Str){log.buf, log.len}, S("tester: a check:")) >= 0);
    CHECK(str_find((Str){log.buf, log.len}, S("stack traceback")) >= 0);
    CHECK(str_find((Str){log.buf, log.len}, S("'deep'")) >= 0);
    CHECK(lua_gettop(in.lua) == 0 && in.call == NULL);

    // poll_interrupt is not called on fast (< 50 ms) calls, is called once a
    // loop passes 50 ms, unwinds through pcall, and returns CX_ERR_CANCELLED.
    {
        static char fast_source[] = "local s = 0; for i = 1, 5000 do s = s + i end";
        static char loop_source[] = "while true do pcall(function() while true do end end) end";
        PollState ps = {0, true};

        in.poll_interrupt = on_test_poll;
        in.poll_interrupt_user = &ps;
        CHECK(interp_call(&in, &call, run_source, fast_source, &err) == CX_OK);
        CHECK(ps.calls == 0 && !call.interrupted);

        in.hard_ms = 5000;
        CHECK(interp_call(&in, &call, run_source, loop_source, &err) == CX_ERR_CANCELLED);
        CHECK(ps.calls >= 1 && call.interrupted && call.stopped);
        CHECK(call.elapsed_ms >= 50 && call.elapsed_ms < 5000);
        CHECK(lua_gettop(in.lua) == 0 && in.call == NULL);

        in.poll_interrupt = NULL;
        in.poll_interrupt_user = NULL;
        in.hard_ms = 0;
        CHECK(interp_call(&in, &call, run_source, ok_source, &err) == CX_OK);
        CHECK(!call.interrupted && !call.stopped);
    }

    interp_destroy(&in);
    CHECK(in.lua == NULL && in.arena.base == NULL);
}
