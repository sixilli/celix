// Asynchronous plugin APIs and UI picker: cx.timer, cx.async, cx.sleep,
// cx.process, cx.ui.pick, and the :plugin-tasks command.
#include "plugin/api_internal.h"

#include <lauxlib.h>
#include <lua.h>

#include "core/array.h"
#include "core/num.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "editor/command.h"
#include "editor/menu.h"
#include "editor/popup.h"
#include "platform/loop.h"
#include "platform/process.h"
#include "port/clock.h"

#define API_TIMER "celix.timer"
#define PROC_OUTPUT_CAP MB(16)
#define PROC_DEFAULT_TIMEOUT_MS 30000

struct PluginTimer {
    Plugins *plugins;
    Plugin *plugin;
    i32 id;
    i32 fn_ref;
    LoopTimer *handle;
    bool repeat;
    bool active;
};

struct PluginTask {
    Plugins *plugins;
    Plugin *plugin;
    i32 id;
    lua_State *co;
    i32 thread_ref;
    LoopTimer *wait_timer;
    PluginProcess *wait_proc;
    bool active;
    bool displaced;
    char awaiting[96];
    u64 awaited_ns;
};

struct PluginProcess {
    Plugins *plugins;
    Plugin *plugin;
    Process *handle;
    LoopTimer *timeout_timer;
    PluginTask *task;
    i32 callback_ref;
    Arena output_arena;
    StrBuf out_buf;
    StrBuf err_buf;
    bool timed_out;
    bool active;
};

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static PluginTimer *find_timer(const Plugins *p, i32 id) {
    isize i;
    for (i = 0; i < p->timers.len; i++) {
        PluginTimer *t = p->timers.items[i];
        if (t->active && t->id == id) return t;
    }
    return NULL;
}

static PluginTask *find_task_for_lua(const Plugins *p, const lua_State *co) {
    isize i;
    for (i = 0; i < p->tasks.len; i++) {
        PluginTask *t = p->tasks.items[i];
        if (t->active && t->co == co) return t;
    }
    return NULL;
}

static void drop_timer(lua_State *lua, PluginTimer *t) {
    if (!t->active) return;
    t->active = false;
    if (t->handle) {
        loop_timer_cancel(t->handle);
        t->handle = NULL;
    }
    if (t->fn_ref != LUA_NOREF) {
        luaL_unref(lua, LUA_REGISTRYINDEX, t->fn_ref);
        t->fn_ref = LUA_NOREF;
    }
}

static void finish_task(lua_State *lua, PluginTask *task) {
    if (!task->active) return;
    task->active = false;
    task->displaced = false;
    if (task->wait_timer) {
        loop_timer_cancel(task->wait_timer);
        task->wait_timer = NULL;
    }
    if (task->wait_proc) {
        task->wait_proc->task = NULL;
        task->wait_proc = NULL;
    }
    if (task->plugins->picker_task == task) task->plugins->picker_task = NULL;
    if (task->plugins->prompt_task == task) task->plugins->prompt_task = NULL;
    if (task->plugins->menu_task == task) task->plugins->menu_task = NULL;
    task->awaiting[0] = '\0';
    task->co = NULL;
    if (task->thread_ref != LUA_NOREF) {
        luaL_unref(lua, LUA_REGISTRYINDEX, task->thread_ref);
        task->thread_ref = LUA_NOREF;
    }
}

static void drop_process(lua_State *lua, PluginProcess *proc) {
    if (!proc->active) return;
    proc->active = false;
    if (proc->timeout_timer) {
        loop_timer_cancel(proc->timeout_timer);
        proc->timeout_timer = NULL;
    }
    if (proc->handle) {
        process_abandon(proc->handle);
        proc->handle = NULL;
    }
    if (proc->task && proc->task->wait_proc == proc) proc->task->wait_proc = NULL;
    proc->task = NULL;
    if (proc->callback_ref != LUA_NOREF) {
        luaL_unref(lua, LUA_REGISTRYINDEX, proc->callback_ref);
        proc->callback_ref = LUA_NOREF;
    }
    if (proc->output_arena.base) arena_destroy(&proc->output_arena);
}

static void resume_task(PluginTask *task, const char *what, int nargs) {
    Plugins *p = task->plugins;
    lua_State *lua = p->interp.lua;
    int nresults = 0;
    bool yielded = false;
    task->awaiting[0] = '\0';
    task->awaited_ns = 0;
    plugins_enter_resume(p, task->plugin, task->co, what, nargs, &nresults, &yielded);
    if (!yielded) finish_task(lua, task);
    plugins_flush_log(p);
    editor_wake(p->ed);
}

PluginTask *api_task_begin_wait(const Plugins *p, lua_State *lua, const char *awaiting) {
    PluginTask *task = find_task_for_lua(p, lua);
    if (!task || !lua_isyieldable(lua)) return NULL;
    snprintf(task->awaiting, sizeof task->awaiting, "%.95s", awaiting ? awaiting : "wait");
    task->awaited_ns = clock_now_ns();
    return task;
}

void api_task_cancel_wait(PluginTask *task) {
    if (!task) return;
    task->awaiting[0] = '\0';
    task->awaited_ns = 0;
}

lua_State *api_task_co(const PluginTask *task) {
    if (!task || !task->active || !task->co || task->plugin->state != PLUGIN_LOADED) return NULL;
    return task->co;
}

void api_task_finish(lua_State *lua, PluginTask *task) {
    if (task) finish_task(lua, task);
}

void api_task_resume(PluginTask *task, const char *what, int nargs) {
    if (task && task->active) resume_task(task, what, nargs);
}

// ---------------------------------------------------------------------------
// cx.timer
// ---------------------------------------------------------------------------

static void on_timer_fire(void *user) {
    PluginTimer *t = user;
    Plugins *p = t->plugins;
    Plugin *plugin = t->plugin;
    i32 ref = t->fn_ref;
    if (!t->active) return;
    if (!t->repeat) {
        if (t->handle) {
            loop_timer_cancel(t->handle);
            t->handle = NULL;
        }
        t->active = false;
        t->fn_ref = LUA_NOREF;
    }
    if (plugin->state == PLUGIN_LOADED) {
        // plugins_call_ref already reports and logs any plugin failure.
        Status ignored = plugins_call_ref(p, plugin, ref, "timer", NULL, NULL);
        (void)ignored;
    }
    if (!t->repeat && ref != LUA_NOREF && p->interp.lua) {
        luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
    }
    plugins_flush_log(p);
    editor_wake(p->ed);
}

static int timer_cancel(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const i32 *id = luaL_checkudata(lua, 1, API_TIMER);
    PluginTimer *t = find_timer(p, *id);
    if (t) drop_timer(lua, t);
    return 0;
}

// cx.timer(ms, fn [, opts])
static int api_timer(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.timer");
    lua_Integer ms = luaL_checkinteger(lua, 1);
    lua_Integer repeat_ms = 0;
    PluginTimer *t = NULL;
    Err err = {0};
    i32 *handle;
    isize i;
    Status st;

    luaL_argcheck(lua, ms >= 0, 1, "delay must be >= 0");
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    if (!lua_isnoneornil(lua, 3)) {
        luaL_checktype(lua, 3, LUA_TTABLE);
        if (lua_getfield(lua, 3, "repeat_ms") != LUA_TNIL) {
            repeat_ms = luaL_checkinteger(lua, -1);
            luaL_argcheck(lua, repeat_ms >= 0, 3, "repeat_ms must be >= 0");
        }
        lua_pop(lua, 1);
    }
    if (!p->ed->loop) return luaL_error(lua, "cx.timer: no event loop is running");

    for (i = 0; i < p->timers.len; i++) {
        if (!p->timers.items[i]->active) {
            t = p->timers.items[i];
            break;
        }
    }
    if (!t) {
        t = ARENA_NEW(p->perm, PluginTimer);
        if (!t) return luaL_error(lua, "cx.timer: out of memory");
        api_must(lua, ARRAY_PUSH(p->perm, &p->timers, &t));
    }
    memset(t, 0, sizeof *t);
    t->plugins = p;
    t->plugin = plugin;
    t->id = ++p->next_timer_id;
    t->repeat = repeat_ms > 0;
    t->active = true;
    lua_pushvalue(lua, 2);
    t->fn_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    st = loop_timer_start(p->ed->loop, (u64)ms, (u64)repeat_ms, on_timer_fire, t, &t->handle, &err);
    if (st != CX_OK) {
        drop_timer(lua, t);
        return luaL_error(lua, "cx.timer: %s", err.msg[0] ? err.msg : status_name(st));
    }
    handle = lua_newuserdatauv(lua, sizeof(i32), 0);
    *handle = t->id;
    luaL_setmetatable(lua, API_TIMER);
    return 1;
}

// ---------------------------------------------------------------------------
// cx.async & cx.sleep
// ---------------------------------------------------------------------------

static void on_sleep_fire(void *user) {
    PluginTask *task = user;
    if (!task->active) return;
    if (task->wait_timer) {
        loop_timer_cancel(task->wait_timer);
        task->wait_timer = NULL;
    }
    if (task->plugin->state != PLUGIN_LOADED) {
        finish_task(task->plugins->interp.lua, task);
        return;
    }
    resume_task(task, "sleep", 0);
}

// cx.async(fn): creates a coroutine running `fn`, starts it immediately, and
// returns its task id.
static int api_async(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.async");
    PluginTask *task = NULL;
    lua_State *co;
    i32 id;
    isize i;

    luaL_checktype(lua, 1, LUA_TFUNCTION);
    for (i = 0; i < p->tasks.len; i++) {
        if (!p->tasks.items[i]->active) {
            task = p->tasks.items[i];
            break;
        }
    }
    if (!task) {
        task = ARENA_NEW(p->perm, PluginTask);
        if (!task) return luaL_error(lua, "cx.async: out of memory");
        api_must(lua, ARRAY_PUSH(p->perm, &p->tasks, &task));
    }
    memset(task, 0, sizeof *task);
    task->plugins = p;
    task->plugin = plugin;
    task->id = ++p->next_task_id;
    task->active = true;
    id = task->id;

    co = lua_newthread(lua);
    task->co = co;
    task->thread_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    lua_pushvalue(lua, 1);
    lua_xmove(lua, co, 1);

    resume_task(task, "async", 0);
    lua_pushinteger(lua, id);
    return 1;
}

// cx.sleep(ms): yields the running coroutine until `ms` milliseconds elapse.
static int api_sleep(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    PluginTask *task = find_task_for_lua(p, lua);
    lua_Integer ms = luaL_checkinteger(lua, 1);
    Err err = {0};
    Status st;

    luaL_argcheck(lua, ms >= 0, 1, "milliseconds must be >= 0");
    if (!task || !lua_isyieldable(lua)) {
        return luaL_error(lua, "cx.sleep: must be called inside cx.async");
    }
    if (!p->ed->loop) return luaL_error(lua, "cx.sleep: no event loop is running");

    snprintf(task->awaiting, sizeof task->awaiting, "sleep %lld ms", (long long)ms);
    task->awaited_ns = clock_now_ns();
    st = loop_timer_start(p->ed->loop, (u64)ms, 0, on_sleep_fire, task, &task->wait_timer, &err);
    if (st != CX_OK) {
        task->awaiting[0] = '\0';
        task->awaited_ns = 0;
        return luaL_error(lua, "cx.sleep: %s", err.msg[0] ? err.msg : status_name(st));
    }
    return lua_yield(lua, 0);
}

// ---------------------------------------------------------------------------
// cx.process
// ---------------------------------------------------------------------------

typedef struct ProcResult {
    i64 exit_code;
    bool killed;
    bool timed_out;
    Str out;
    Str err;
} ProcResult;

static int push_proc_result(lua_State *lua, void *arg) {
    const ProcResult *r = arg;
    lua_createtable(lua, 0, 5);
    lua_pushinteger(lua, (lua_Integer)r->exit_code);
    lua_setfield(lua, -2, "code");
    lua_pushboolean(lua, r->killed);
    lua_setfield(lua, -2, "killed");
    lua_pushboolean(lua, r->timed_out);
    lua_setfield(lua, -2, "timed_out");
    lua_pushlstring(lua, (const char *)r->out.ptr, (size_t)r->out.len);
    lua_setfield(lua, -2, "stdout");
    lua_pushlstring(lua, (const char *)r->err.ptr, (size_t)r->err.len);
    lua_setfield(lua, -2, "stderr");
    return 1;
}

static void append_capped(StrBuf *buf, Str bytes) {
    isize room = (isize)PROC_OUTPUT_CAP - buf->len;
    Status ignored;
    if (room <= 0) return;
    if (bytes.len > room) bytes.len = room;
    ignored = strbuf_append(buf, bytes);
    (void)ignored;
}

static void on_proc_stdout(void *user, Str bytes) {
    PluginProcess *proc = user;
    if (proc->active) append_capped(&proc->out_buf, bytes);
}

static void on_proc_stderr(void *user, Str bytes) {
    PluginProcess *proc = user;
    if (proc->active) append_capped(&proc->err_buf, bytes);
}

static void on_proc_timeout(void *user) {
    PluginProcess *proc = user;
    if (!proc->active) return;
    proc->timed_out = true;
    if (proc->timeout_timer) {
        loop_timer_cancel(proc->timeout_timer);
        proc->timeout_timer = NULL;
    }
    if (proc->handle) process_kill(proc->handle);
}

static void on_proc_exit(void *user, i64 exit_code, bool killed) {
    PluginProcess *proc = user;
    Plugins *p = proc->plugins;
    Plugin *plugin = proc->plugin;
    PluginTask *task = proc->task;
    i32 cb_ref = proc->callback_ref;
    Arena out_arena = proc->output_arena;
    ProcResult res = {
        .exit_code = exit_code,
        .killed = killed,
        .timed_out = proc->timed_out,
        .out = strbuf_str(&proc->out_buf),
        .err = strbuf_str(&proc->err_buf),
    };

    if (!proc->active) return;
    proc->active = false;
    proc->handle = NULL;
    proc->task = NULL;
    proc->callback_ref = LUA_NOREF;
    proc->output_arena = (Arena){0};
    if (proc->timeout_timer) {
        loop_timer_cancel(proc->timeout_timer);
        proc->timeout_timer = NULL;
    }
    if (task && task->wait_proc == proc) task->wait_proc = NULL;

    if (plugin->state == PLUGIN_LOADED && p->interp.lua) {
        if (task && task->active) {
            if (lua_checkstack(task->co, 6)) {
                push_proc_result(task->co, &res);
                arena_destroy(&out_arena);
                resume_task(task, "process", 1);
            } else {
                finish_task(p->interp.lua, task);
                arena_destroy(&out_arena);
            }
            return;
        }
        if (cb_ref != LUA_NOREF) {
            // plugins_call_ref already reports and logs any plugin failure.
            Status ignored = plugins_call_ref(p, plugin, cb_ref, "process", push_proc_result, &res);
            (void)ignored;
            luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, cb_ref);
            arena_destroy(&out_arena);
            plugins_flush_log(p);
            editor_wake(p->ed);
            return;
        }
    }
    if (cb_ref != LUA_NOREF && p->interp.lua) luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, cb_ref);
    if (task && task->active && p->interp.lua) finish_task(p->interp.lua, task);
    arena_destroy(&out_arena);
}

// cx.process(argv [, opts])
static int api_process(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.process");
    PluginTask *task = NULL;
    PluginProcess *proc = NULL;
    Arena out_arena = {0};
    Str *argv;
    Str cwd = {0};
    int cwd_idx = 0, stdin_idx = 0;
    lua_Integer argc, timeout_ms = PROC_DEFAULT_TIMEOUT_MS, i;
    bool has_stdin = false, has_callback = false;
    i32 cb_ref = LUA_NOREF;
    ProcessOptions opts;
    Err err = {0};
    Status st;

    luaL_checktype(lua, 1, LUA_TTABLE);
    argc = (lua_Integer)lua_rawlen(lua, 1);
    luaL_argcheck(lua, argc >= 1, 1, "expected a non-empty command list");
    if (!p->ed->loop) return luaL_error(lua, "cx.process: no event loop is running");

    if (!lua_isnoneornil(lua, 2)) {
        luaL_checktype(lua, 2, LUA_TTABLE);
        if (lua_getfield(lua, 2, "cwd") != LUA_TNIL) {
            luaL_argcheck(lua, lua_type(lua, -1) == LUA_TSTRING, 2, "cwd must be a string");
            cwd_idx = lua_gettop(lua);
        } else {
            lua_pop(lua, 1);
        }
        if (lua_getfield(lua, 2, "stdin") != LUA_TNIL) {
            luaL_argcheck(lua, lua_type(lua, -1) == LUA_TSTRING, 2, "stdin must be a string");
            stdin_idx = lua_gettop(lua);
            has_stdin = true;
        } else {
            lua_pop(lua, 1);
        }
        if (lua_getfield(lua, 2, "timeout_ms") != LUA_TNIL) {
            timeout_ms = luaL_checkinteger(lua, -1);
            luaL_argcheck(lua, timeout_ms >= 0, 2, "timeout_ms must be >= 0");
        }
        lua_pop(lua, 1);
        if (lua_getfield(lua, 2, "on_exit") != LUA_TNIL) {
            luaL_argcheck(lua, lua_type(lua, -1) == LUA_TFUNCTION, 2,
                          "on_exit must be a function");
            has_callback = true;
            cb_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
        } else {
            lua_pop(lua, 1);
        }
    }
    if (!has_callback) {
        task = find_task_for_lua(p, lua);
        if (!task || !lua_isyieldable(lua)) {
            return luaL_error(lua, "cx.process: pass opts.on_exit or call inside cx.async");
        }
    }

    st = arena_init(&out_arena, MB(32));
    if (st != CX_OK) {
        if (cb_ref != LUA_NOREF) luaL_unref(lua, LUA_REGISTRYINDEX, cb_ref);
        return luaL_error(lua, "cx.process: %s", status_name(st));
    }
    argv = ARENA_ARRAY(&out_arena, Str, argc);
    if (!argv) {
        arena_destroy(&out_arena);
        if (cb_ref != LUA_NOREF) luaL_unref(lua, LUA_REGISTRYINDEX, cb_ref);
        return luaL_error(lua, "cx.process: out of memory");
    }
    for (i = 1; i <= argc; i++) {
        if (lua_rawgeti(lua, 1, i) != LUA_TSTRING) {
            lua_pop(lua, 1);
            arena_destroy(&out_arena);
            if (cb_ref != LUA_NOREF) luaL_unref(lua, LUA_REGISTRYINDEX, cb_ref);
            return luaL_error(lua, "cx.process: argument %d must be a string", (int)i);
        }
        st = str_copy(&out_arena, api_str(lua, -1), &argv[i - 1]);
        lua_pop(lua, 1);
        if (st != CX_OK) {
            arena_destroy(&out_arena);
            if (cb_ref != LUA_NOREF) luaL_unref(lua, LUA_REGISTRYINDEX, cb_ref);
            return luaL_error(lua, "cx.process: %s", status_name(st));
        }
    }
    if (cwd_idx != 0) {
        Str cwd_view = api_str(lua, cwd_idx);
        if (cwd_view.len > 0) {
            st = str_copy(&out_arena, cwd_view, &cwd);
            if (st != CX_OK) {
                arena_destroy(&out_arena);
                if (cb_ref != LUA_NOREF) luaL_unref(lua, LUA_REGISTRYINDEX, cb_ref);
                return luaL_error(lua, "cx.process: %s", status_name(st));
            }
        }
    }

    for (i = 0; i < p->processes.len; i++) {
        if (!p->processes.items[i]->active) {
            proc = p->processes.items[i];
            break;
        }
    }
    if (!proc) {
        proc = ARENA_NEW(p->perm, PluginProcess);
        if (!proc || ARRAY_PUSH(p->perm, &p->processes, &proc) != CX_OK) {
            arena_destroy(&out_arena);
            if (cb_ref != LUA_NOREF) luaL_unref(lua, LUA_REGISTRYINDEX, cb_ref);
            return luaL_error(lua, "cx.process: out of memory");
        }
    }
    memset(proc, 0, sizeof *proc);
    proc->plugins = p;
    proc->plugin = plugin;
    proc->task = has_callback ? NULL : task;
    proc->callback_ref = cb_ref;
    proc->output_arena = out_arena;
    strbuf_init(&proc->out_buf, &proc->output_arena);
    strbuf_init(&proc->err_buf, &proc->output_arena);
    proc->active = true;

    opts = (ProcessOptions){
        .args = argv,
        .arg_count = argc,
        .cwd = cwd,
        .with_input = has_stdin,
        .on_stdout = on_proc_stdout,
        .on_stderr = on_proc_stderr,
        .on_exit = on_proc_exit,
        .user = proc,
    };
    st = process_spawn(p->ed->loop, &proc->output_arena, &opts, &proc->handle, &err);
    if (st != CX_OK) {
        drop_process(lua, proc);
        lua_pushnil(lua);
        lua_pushstring(lua, err.msg[0] ? err.msg : status_name(st));
        return 2;
    }
    if (has_stdin) {
        Status wst = process_write(proc->handle, api_str(lua, stdin_idx));
        if (wst != CX_OK) {
            drop_process(lua, proc);
            lua_pushnil(lua);
            lua_pushstring(lua, status_name(wst));
            return 2;
        }
        process_close_input(proc->handle);
    }
    if (timeout_ms > 0) {
        Status tst = loop_timer_start(p->ed->loop, (u64)timeout_ms, 0, on_proc_timeout, proc,
                                      &proc->timeout_timer, NULL);
        if (tst != CX_OK) proc->timeout_timer = NULL;
    }
    if (has_callback) {
        lua_pushboolean(lua, 1);
        return 1;
    }
    task->wait_proc = proc;
    {
        static const char PREFIX[] = "process ";
        isize plen = (isize)sizeof PREFIX - 1;
        isize take = num_min(argv[0].len, (isize)sizeof task->awaiting - plen - 1);
        memcpy(task->awaiting, PREFIX, (usize)plen);
        memcpy(task->awaiting + plen, argv[0].ptr, (usize)take);
        task->awaiting[plen + take] = '\0';
    }
    task->awaited_ns = clock_now_ns();
    return lua_yield(lua, 0);
}

// ---------------------------------------------------------------------------
// cx.ui.pick
// ---------------------------------------------------------------------------

static void clear_plugin_picker(Plugins *p) {
    if (p->picker_task && p->picker_task->active) p->picker_task->displaced = true;
    if (p->picker_ref != LUA_NOREF && p->interp.lua) {
        luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, p->picker_ref);
    }
    p->picker_ref = LUA_NOREF;
    p->picker_plugin = NULL;
    p->picker_task = NULL;
    p->picker_generation = 0;
}

typedef struct PickChoice {
    i32 ref;
    i64 index; // 1-based
} PickChoice;

static int push_picked_item(lua_State *lua, void *arg) {
    const PickChoice *c = arg;
    lua_rawgeti(lua, LUA_REGISTRYINDEX, c->ref);
    lua_getfield(lua, -1, "items");
    lua_rawgeti(lua, -1, (lua_Integer)c->index);
    lua_remove(lua, -2); // items
    lua_remove(lua, -2); // wrapper
    lua_pushinteger(lua, (lua_Integer)c->index);
    return 2;
}

static Status on_plugin_picker_place(Editor *ed, const PickerItem *item, PickerPlace *out) {
    Plugins *p = ed->picker.user;
    lua_State *lua;
    int top;
    *out = (PickerPlace){0, {0}, -1, 0};
    if (!p || p->picker_ref == LUA_NOREF || !p->interp.lua) return CX_OK;
    lua = p->interp.lua;
    top = lua_gettop(lua);
    lua_rawgeti(lua, LUA_REGISTRYINDEX, p->picker_ref);
    if (lua_getfield(lua, -1, "items") == LUA_TTABLE &&
        lua_rawgeti(lua, -1, (lua_Integer)item->data) == LUA_TTABLE) {
        if (lua_getfield(lua, -1, "buffer") == LUA_TUSERDATA) {
            i32 id = 0;
            if (api_test_buffer(lua, -1, &id) && editor_buffer_by_id(ed, id)) out->buffer_id = id;
        }
        lua_pop(lua, 1);
        if (out->buffer_id == 0 && lua_getfield(lua, -1, "path") == LUA_TSTRING) {
            Str path = api_str(lua, -1);
            Status st = str_copy(ed->scratch, path, &out->path);
            if (st != CX_OK) {
                lua_settop(lua, top);
                return st;
            }
        }
        lua_pop(lua, 1);
        if (lua_getfield(lua, -1, "line") == LUA_TNUMBER) {
            lua_Integer line = lua_tointeger(lua, -1);
            if (line >= 1) out->line = (isize)line - 1;
        }
        lua_pop(lua, 1);
    }
    lua_settop(lua, top);
    return CX_OK;
}

static Status on_plugin_picker_accept(Editor *ed, const PickerItem *item) {
    Plugins *p = ed->picker.user;
    Plugin *plugin;
    PluginTask *task;
    i32 ref;
    int cb_type;
    if (!p || p->picker_ref == LUA_NOREF || !p->interp.lua) return CX_OK;
    plugin = p->picker_plugin;
    task = p->picker_task;
    ref = p->picker_ref;
    p->picker_ref = LUA_NOREF;
    p->picker_plugin = NULL;
    p->picker_task = NULL;
    p->picker_generation = 0;

    if (plugin && plugin->state == PLUGIN_LOADED) {
        if (task && task->active) {
            if (lua_checkstack(task->co, 6)) {
                PickChoice c = {ref, item->data};
                push_picked_item(task->co, &c);
                luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
                resume_task(task, "picker", 2);
            } else {
                luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
                finish_task(p->interp.lua, task);
            }
            return CX_OK;
        }
        lua_rawgeti(p->interp.lua, LUA_REGISTRYINDEX, ref);
        cb_type = lua_getfield(p->interp.lua, -1, "on_choose");
        if (cb_type == LUA_TFUNCTION) {
            i32 fn_ref = luaL_ref(p->interp.lua, LUA_REGISTRYINDEX);
            PickChoice c = {ref, item->data};
            Status ignored;
            lua_pop(p->interp.lua, 1);
            // plugins_call_ref already reports and logs any plugin failure.
            ignored = plugins_call_ref(p, plugin, fn_ref, "picker", push_picked_item, &c);
            (void)ignored;
            luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, fn_ref);
            luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
            plugins_flush_log(p);
            return CX_OK;
        }
        lua_pop(p->interp.lua, 2);
    }
    luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
    if (task && task->active) finish_task(p->interp.lua, task);
    return CX_OK;
}

// cx.ui.pick(opts [, on_choose])
static int api_ui_pick(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.ui.pick");
    PluginTask *task = NULL;
    bool has_callback = !lua_isnoneornil(lua, 2);
    bool has_place = false;
    char title_buf[sizeof p->picker_title] = "Pick";
    lua_Integer count, i;
    Status st;

    luaL_checktype(lua, 1, LUA_TTABLE);
    if (has_callback) {
        luaL_checktype(lua, 2, LUA_TFUNCTION);
    } else {
        task = find_task_for_lua(p, lua);
        if (!task || !lua_isyieldable(lua)) {
            return luaL_error(lua, "cx.ui.pick: pass on_choose or call inside cx.async");
        }
    }
    if (lua_getfield(lua, 1, "title") != LUA_TNIL) {
        Str title;
        isize take;
        luaL_argcheck(lua, lua_type(lua, -1) == LUA_TSTRING, 1, "title must be a string");
        title = api_str(lua, -1);
        take = num_min(title.len, (isize)sizeof title_buf - 1);
        if (take > 0) memcpy(title_buf, title.ptr, (usize)take);
        title_buf[take] = '\0';
    }
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "items") != LUA_TTABLE) {
        lua_pop(lua, 1);
        return luaL_error(lua, "cx.ui.pick: opts.items must be a table");
    }
    count = (lua_Integer)lua_rawlen(lua, -1);

    clear_plugin_picker(p);
    memcpy(p->picker_title, title_buf, sizeof p->picker_title);
    st = picker_begin(&p->ed->picker, p->picker_title, on_plugin_picker_accept);
    if (st != CX_OK) {
        lua_pop(lua, 1);
        api_must(lua, st);
    }
    p->ed->picker.user = p;

    for (i = 1; i <= count; i++) {
        int itype = lua_rawgeti(lua, -1, i);
        if (itype == LUA_TSTRING) {
            st = picker_add(&p->ed->picker, api_str(lua, -1), i);
            lua_pop(lua, 1);
        } else if (itype == LUA_TTABLE) {
            if (lua_getfield(lua, -1, "text") != LUA_TSTRING) {
                lua_pop(lua, 3);
                return luaL_error(lua, "cx.ui.pick: item %d needs a string text field", (int)i);
            }
            st = picker_add(&p->ed->picker, api_str(lua, -1), i);
            lua_pop(lua, 1);
            if (st == CX_OK && !has_place) {
                int bt = lua_getfield(lua, -1, "buffer");
                int pt = lua_getfield(lua, -2, "path");
                has_place = bt == LUA_TUSERDATA || pt == LUA_TSTRING;
                lua_pop(lua, 2);
            }
            lua_pop(lua, 1);
        } else {
            lua_pop(lua, 2);
            return luaL_error(lua, "cx.ui.pick: item %d must be a string or table", (int)i);
        }
        if (st != CX_OK) {
            lua_pop(lua, 1);
            api_must(lua, st);
        }
    }
    if (has_place) {
        p->ed->picker.place = on_plugin_picker_place;
    } else {
        p->ed->picker.no_place = true;
    }

    lua_createtable(lua, 0, 2);
    lua_pushvalue(lua, -2); // items
    lua_setfield(lua, -2, "items");
    if (has_callback) {
        lua_pushvalue(lua, 2);
        lua_setfield(lua, -2, "on_choose");
    }
    p->picker_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    lua_pop(lua, 1); // items
    p->picker_plugin = plugin;
    p->picker_generation = p->ed->picker.generation;

    st = editor_open_picker(p->ed, "Nothing to pick");
    if (st != CX_OK) {
        clear_plugin_picker(p);
        api_must(lua, st);
    }
    if (p->ed->mode != MODE_PICKER || p->ed->picker.generation != p->picker_generation) {
        clear_plugin_picker(p);
        lua_pushnil(lua);
        return 1;
    }
    if (has_callback) return 0;
    p->picker_task = task;
    snprintf(task->awaiting, sizeof task->awaiting, "picker");
    task->awaited_ns = clock_now_ns();
    return lua_yield(lua, 0);
}

// ---------------------------------------------------------------------------
// cx.ui.notify, cx.ui.popup, cx.ui.prompt, cx.ui.menu
// ---------------------------------------------------------------------------

// cx.ui.notify(text [, "info" | "warn" | "error"])
static int api_ui_notify(lua_State *lua) {
    static const char *const LEVELS[] = {"info", "warn", "error", NULL};
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const char *text = luaL_checkstring(lua, 1);
    int level = luaL_checkoption(lua, 2, "info", LEVELS);
    editor_notify(p->ed, (MessageLevel)level, "%s", text);
    return 0;
}

// cx.ui.popup(text [, { centred = bool }])
static int api_ui_popup(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Str text;
    bool centred = false;

    luaL_checkstring(lua, 1);
    text = api_str(lua, 1);
    if (!lua_isnoneornil(lua, 2)) {
        luaL_checktype(lua, 2, LUA_TTABLE);
        if (lua_getfield(lua, 2, "centred") == LUA_TBOOLEAN) {
            centred = lua_toboolean(lua, -1) != 0;
        }
        lua_pop(lua, 1);
    }
    if (text.len == 0) {
        popup_hide(p->ed);
        return 0;
    }
    api_must(lua, centred ? popup_show_centred(p->ed, text) : popup_show(p->ed, text));
    return 0;
}

static void clear_plugin_prompt(Plugins *p) {
    if (p->prompt_task && p->prompt_task->active) p->prompt_task->displaced = true;
    if (p->prompt_ref != LUA_NOREF && p->interp.lua) {
        luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, p->prompt_ref);
    }
    p->prompt_ref = LUA_NOREF;
    p->prompt_plugin = NULL;
    p->prompt_task = NULL;
    p->prompt_generation = 0;
}

static int push_str_arg(lua_State *lua, void *arg) {
    const Str *s = arg;
    lua_pushlstring(lua, (const char *)s->ptr, (size_t)s->len);
    return 1;
}

static Status on_plugin_prompt_accept(Editor *ed, Str line, void *user) {
    Plugins *p = user;
    Plugin *plugin;
    PluginTask *task;
    i32 ref;
    if (!p || !p->interp.lua) return CX_OK;
    (void)ed;
    plugin = p->prompt_plugin;
    task = p->prompt_task;
    ref = p->prompt_ref;
    p->prompt_ref = LUA_NOREF;
    p->prompt_plugin = NULL;
    p->prompt_task = NULL;
    p->prompt_generation = 0;

    if (plugin && plugin->state == PLUGIN_LOADED) {
        if (task && task->active) {
            if (lua_checkstack(task->co, 2)) {
                lua_pushlstring(task->co, (const char *)line.ptr, (size_t)line.len);
                if (ref != LUA_NOREF) luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
                resume_task(task, "prompt", 1);
            } else {
                if (ref != LUA_NOREF) luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
                finish_task(p->interp.lua, task);
            }
            return CX_OK;
        }
        if (ref != LUA_NOREF) {
            // plugins_call_ref already reports and logs any plugin failure.
            Status ignored = plugins_call_ref(p, plugin, ref, "prompt", push_str_arg, &line);
            (void)ignored;
            luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
            plugins_flush_log(p);
            return CX_OK;
        }
    }
    if (ref != LUA_NOREF) luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
    if (task && task->active) finish_task(p->interp.lua, task);
    return CX_OK;
}

// cx.ui.prompt(opts [, on_submit])
static int api_ui_prompt(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.ui.prompt");
    PluginTask *task = NULL;
    bool has_callback = !lua_isnoneornil(lua, 2);
    Str label = S("input:"), initial = {0};
    Arena *temp;
    ArenaMark mark;
    Status st;

    if (has_callback) {
        luaL_checktype(lua, 2, LUA_TFUNCTION);
    } else {
        task = find_task_for_lua(p, lua);
        if (!task || !lua_isyieldable(lua)) {
            return luaL_error(lua, "cx.ui.prompt: pass on_submit or call inside cx.async");
        }
    }
    temp = api_temp_arena(lua, p);
    mark = arena_mark(temp);
    if (lua_type(lua, 1) == LUA_TSTRING) {
        label = api_str(lua, 1);
    } else if (!lua_isnoneornil(lua, 1)) {
        if (lua_type(lua, 1) != LUA_TTABLE) {
            arena_rewind(mark);
            return luaL_argerror(lua, 1, "expected string or table");
        }
        if (lua_getfield(lua, 1, "prompt") != LUA_TNIL) {
            if (lua_type(lua, -1) != LUA_TSTRING) {
                lua_pop(lua, 1);
                arena_rewind(mark);
                return luaL_argerror(lua, 1, "prompt must be a string");
            }
            st = str_copy(temp, api_str(lua, -1), &label);
            lua_pop(lua, 1);
            if (st != CX_OK) {
                arena_rewind(mark);
                api_must(lua, st);
            }
        } else {
            lua_pop(lua, 1);
        }
        if (lua_getfield(lua, 1, "default") != LUA_TNIL) {
            if (lua_type(lua, -1) != LUA_TSTRING) {
                lua_pop(lua, 1);
                arena_rewind(mark);
                return luaL_argerror(lua, 1, "default must be a string");
            }
            st = str_copy(temp, api_str(lua, -1), &initial);
            lua_pop(lua, 1);
            if (st != CX_OK) {
                arena_rewind(mark);
                api_must(lua, st);
            }
        } else {
            lua_pop(lua, 1);
        }
    }
    clear_plugin_prompt(p);
    st = command_open_plugin_prompt(p->ed, label, initial, on_plugin_prompt_accept, p);
    arena_rewind(mark);
    api_must(lua, st);
    p->prompt_plugin = plugin;
    p->prompt_generation = p->ed->prompt_generation;
    if (has_callback) {
        lua_pushvalue(lua, 2);
        p->prompt_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
        return 0;
    }
    p->prompt_task = task;
    snprintf(task->awaiting, sizeof task->awaiting, "prompt");
    task->awaited_ns = clock_now_ns();
    return lua_yield(lua, 0);
}

static void clear_plugin_menu(Plugins *p) {
    if (p->menu_task && p->menu_task->active) p->menu_task->displaced = true;
    if (p->menu_ref != LUA_NOREF && p->interp.lua) {
        luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, p->menu_ref);
    }
    p->menu_ref = LUA_NOREF;
    p->menu_plugin = NULL;
    p->menu_task = NULL;
}

static Status on_plugin_menu_accept(Editor *ed, const MenuItem *item) {
    Plugins *p = ed->menu.user;
    Plugin *plugin;
    PluginTask *task;
    i32 ref;
    int cb_type;
    if (!p || p->menu_ref == LUA_NOREF || !p->interp.lua) return CX_OK;
    plugin = p->menu_plugin;
    task = p->menu_task;
    ref = p->menu_ref;
    p->menu_ref = LUA_NOREF;
    p->menu_plugin = NULL;
    p->menu_task = NULL;

    if (plugin && plugin->state == PLUGIN_LOADED) {
        if (task && task->active) {
            if (lua_checkstack(task->co, 6)) {
                PickChoice c = {ref, item->data};
                push_picked_item(task->co, &c);
                luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
                resume_task(task, "menu", 2);
            } else {
                luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
                finish_task(p->interp.lua, task);
            }
            return CX_OK;
        }
        lua_rawgeti(p->interp.lua, LUA_REGISTRYINDEX, ref);
        cb_type = lua_getfield(p->interp.lua, -1, "on_choose");
        if (cb_type == LUA_TFUNCTION) {
            i32 fn_ref = luaL_ref(p->interp.lua, LUA_REGISTRYINDEX);
            PickChoice c = {ref, item->data};
            Status ignored;
            lua_pop(p->interp.lua, 1);
            // plugins_call_ref already reports and logs any plugin failure.
            ignored = plugins_call_ref(p, plugin, fn_ref, "menu", push_picked_item, &c);
            (void)ignored;
            luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, fn_ref);
            luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
            plugins_flush_log(p);
            return CX_OK;
        }
        lua_pop(p->interp.lua, 2);
    }
    luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, ref);
    if (task && task->active) finish_task(p->interp.lua, task);
    return CX_OK;
}

// cx.ui.menu(opts [, on_choose])
static int api_ui_menu(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.ui.menu");
    PluginTask *task = NULL;
    bool has_callback = !lua_isnoneornil(lua, 2);
    lua_Integer count, i;
    Status st;

    luaL_checktype(lua, 1, LUA_TTABLE);
    if (has_callback) {
        luaL_checktype(lua, 2, LUA_TFUNCTION);
    } else {
        task = find_task_for_lua(p, lua);
        if (!task || !lua_isyieldable(lua)) {
            return luaL_error(lua, "cx.ui.menu: pass on_choose or call inside cx.async");
        }
    }
    if (lua_getfield(lua, 1, "items") != LUA_TTABLE) {
        lua_pop(lua, 1);
        return luaL_error(lua, "cx.ui.menu: opts.items must be a table");
    }
    count = (lua_Integer)lua_rawlen(lua, -1);
    if (count == 0) {
        lua_pop(lua, 1);
        lua_pushnil(lua);
        return 1;
    }

    clear_plugin_menu(p);
    st = menu_begin(&p->ed->menu, on_plugin_menu_accept, NULL);
    if (st != CX_OK) {
        lua_pop(lua, 1);
        api_must(lua, st);
    }
    p->ed->menu.user = p;
    for (i = 1; i <= count; i++) {
        int itype = lua_rawgeti(lua, -1, i);
        if (itype == LUA_TSTRING) {
            st = menu_add(&p->ed->menu, api_str(lua, -1), (Str){0}, i);
            lua_pop(lua, 1);
        } else if (itype == LUA_TTABLE) {
            if (lua_getfield(lua, -1, "text") != LUA_TSTRING) {
                lua_pop(lua, 3);
                return luaL_error(lua, "cx.ui.menu: item %d needs a string text field", (int)i);
            }
            st = menu_add(&p->ed->menu, api_str(lua, -1), (Str){0}, i);
            lua_pop(lua, 2);
        } else {
            lua_pop(lua, 2);
            return luaL_error(lua, "cx.ui.menu: item %d must be a string or table", (int)i);
        }
        if (st != CX_OK) {
            lua_pop(lua, 1);
            api_must(lua, st);
        }
    }
    lua_createtable(lua, 0, 2);
    lua_pushvalue(lua, -2); // items
    lua_setfield(lua, -2, "items");
    if (has_callback) {
        lua_pushvalue(lua, 2);
        lua_setfield(lua, -2, "on_choose");
    }
    p->menu_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    lua_pop(lua, 1); // items
    p->menu_plugin = plugin;

    st = menu_show_list(p->ed);
    if (st != CX_OK) {
        clear_plugin_menu(p);
        api_must(lua, st);
    }
    if (has_callback) return 0;
    p->menu_task = task;
    snprintf(task->awaiting, sizeof task->awaiting, "menu");
    task->awaited_ns = clock_now_ns();
    return lua_yield(lua, 0);
}

// ---------------------------------------------------------------------------
// :plugin-tasks
// ---------------------------------------------------------------------------

Status plugins_cmd_tasks(const CommandContext *cc, void *user) {
    Plugins *p = user;
    StrBuf buf;
    isize i, shown = 0;
    u64 now = clock_now_ns();

    strbuf_init(&buf, cc->ed->scratch);
    for (i = 0; i < p->tasks.len; i++) {
        PluginTask *task = p->tasks.items[i];
        u64 elapsed_ms;
        lua_Debug ar;
        if (!task->active) continue;
        if (shown++ > 0) TRY(strbuf_append_byte(&buf, '\n'));
        elapsed_ms = task->awaited_ns > 0 ? (now - task->awaited_ns) / 1000000U : 0;
        TRY(strbuf_appendf(&buf, "#%d %s: %s (%llu ms)", (int)task->id, task->plugin->name,
                           task->awaiting[0] ? task->awaiting : "running",
                           (unsigned long long)elapsed_ms));
        if (task->co && lua_getstack(task->co, 0, &ar) && lua_getinfo(task->co, "Sl", &ar)) {
            TRY(strbuf_appendf(&buf, "\n  at %s:%d", ar.short_src, ar.currentline));
        }
    }
    if (shown == 0) {
        editor_message(cc->ed, false, "No active plugin tasks");
        return CX_OK;
    }
    return popup_show_centred(cc->ed, strbuf_str(&buf));
}

// ---------------------------------------------------------------------------
// Registration, tick, teardown
// ---------------------------------------------------------------------------

void api_async_open(lua_State *lua, Plugins *p) {
    static const luaL_Reg TIMER_METHODS[] = {{"cancel", timer_cancel}, {NULL, NULL}};
    static const luaL_Reg ASYNC_FUNCS[] = {
        {"timer", api_timer},
        {"async", api_async},
        {"sleep", api_sleep},
        {"process", api_process},
        {NULL, NULL},
    };
    static const luaL_Reg UI_FUNCS[] = {
        {"pick", api_ui_pick},
        {"notify", api_ui_notify},
        {"popup", api_ui_popup},
        {"prompt", api_ui_prompt},
        {"menu", api_ui_menu},
        {NULL, NULL},
    };

    luaL_newmetatable(lua, API_TIMER);
    luaL_newlibtable(lua, TIMER_METHODS);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, TIMER_METHODS, 1);
    lua_setfield(lua, -2, "__index");
    lua_pop(lua, 1);

    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, ASYNC_FUNCS, 1);

    lua_newtable(lua);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, UI_FUNCS, 1);
    api_window_open(lua, p);
    lua_setfield(lua, -2, "ui");
}

void api_async_drop(Plugins *p, const Plugin *plugin) {
    lua_State *lua = p->interp.lua;
    isize i;
    if (!lua) return;
    for (i = 0; i < p->timers.len; i++) {
        PluginTimer *t = p->timers.items[i];
        if (!plugin || t->plugin == plugin) drop_timer(lua, t);
    }
    for (i = 0; i < p->processes.len; i++) {
        PluginProcess *proc = p->processes.items[i];
        if (!plugin || proc->plugin == plugin) drop_process(lua, proc);
    }
    for (i = 0; i < p->tasks.len; i++) {
        PluginTask *task = p->tasks.items[i];
        if (!plugin || task->plugin == plugin) finish_task(lua, task);
    }
    if (!plugin || p->picker_plugin == plugin) {
        if (p->ed->mode == MODE_PICKER && p->ed->picker.generation == p->picker_generation) {
            editor_close_picker(p->ed);
        }
        clear_plugin_picker(p);
    }
    if (!plugin || p->prompt_plugin == plugin) {
        if (p->ed->mode == MODE_PROMPT && p->ed->prompt_generation == p->prompt_generation) {
            p->ed->plugin_prompt_accept = NULL;
            p->ed->plugin_prompt_user = NULL;
        }
        clear_plugin_prompt(p);
    }
    if (!plugin || p->menu_plugin == plugin) {
        if (p->ed->menu.shown && p->ed->menu.user == p) menu_hide(p->ed);
        clear_plugin_menu(p);
    }
    api_window_drop(p, plugin);
}

bool api_async_tick(Plugins *p) {
    bool ran = false;
    isize i;
    for (i = 0; i < p->tasks.len; i++) {
        PluginTask *task = p->tasks.items[i];
        if (!task->active || !task->displaced) continue;
        task->displaced = false;
        if (p->interp.lua && lua_checkstack(task->co, 2)) {
            lua_pushnil(task->co);
            resume_task(task, "cancelled", 1);
        } else if (p->interp.lua) {
            finish_task(p->interp.lua, task);
        }
        ran = true;
    }
    if (p->picker_ref != LUA_NOREF &&
        (p->ed->mode != MODE_PICKER || p->ed->picker.generation != p->picker_generation)) {
        PluginTask *task = p->picker_task;
        p->picker_task = NULL;
        clear_plugin_picker(p);
        if (task && task->active && p->interp.lua) {
            if (lua_checkstack(task->co, 2)) {
                lua_pushnil(task->co);
                resume_task(task, "picker", 1);
            } else {
                finish_task(p->interp.lua, task);
            }
            ran = true;
        }
    }
    if ((p->prompt_ref != LUA_NOREF || p->prompt_task) &&
        (p->ed->mode != MODE_PROMPT || p->ed->prompt_generation != p->prompt_generation)) {
        PluginTask *task = p->prompt_task;
        p->prompt_task = NULL;
        clear_plugin_prompt(p);
        if (task && task->active && p->interp.lua) {
            if (lua_checkstack(task->co, 2)) {
                lua_pushnil(task->co);
                resume_task(task, "prompt", 1);
            } else {
                finish_task(p->interp.lua, task);
            }
            ran = true;
        }
    }
    if (p->menu_ref != LUA_NOREF && (!p->ed->menu.shown || p->ed->menu.user != p)) {
        PluginTask *task = p->menu_task;
        p->menu_task = NULL;
        clear_plugin_menu(p);
        if (task && task->active && p->interp.lua) {
            if (lua_checkstack(task->co, 2)) {
                lua_pushnil(task->co);
                resume_task(task, "menu", 1);
            } else {
                finish_task(p->interp.lua, task);
            }
            ran = true;
        }
    }
    return ran;
}
