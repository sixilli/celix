// Plugin LSP and diagnostics API: cx.diagnostics and buffer methods
// (uri, diagnostics, set_diagnostics, clear_diagnostics, lsp_request).
#include "plugin/api_internal.h"

#include <lauxlib.h>
#include <lua.h>
#include <stdio.h>

#include "core/array.h"
#include "core/num.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "editor/diagnostics.h"
#include "editor/language_servers.h"
#include "lsp/client.h"

// Language servers own diagnostic slots 0 .. LANGUAGE_SERVERS_MAX - 1.
// Plugin diagnostic namespaces start well above that so they never collide.
#define DIAG_OWNER_BASE 1000

struct PluginLspReq {
    Plugins *plugins;
    Plugin *plugin;
    PluginTask *task;
    i32 callback_ref;
    bool active;
};

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------

typedef struct SetDiagCtx {
    Plugins *p;
    ArenaMark mark;
    const char *prev_call;
} SetDiagCtx;

static i32 check_diag_namespace(lua_State *lua, const Plugins *p, int at, const char *what) {
    const Plugin *plugin = api_caller(lua, p, what);
    lua_Integer ns = luaL_checkinteger(lua, at);
    isize i;
    for (i = 0; i < p->diag_namespaces.len; i++) {
        const PluginDiagNamespace *n = &p->diag_namespaces.items[i];
        if (n->owner != ns) continue;
        if (n->plugin != plugin) {
            api_error(lua, "%s: namespace %d is plugin %s's", what, (int)ns, n->plugin->name);
        }
        return n->owner;
    }
    api_error(lua, "%s: %d is not a diagnostic namespace (cx.diagnostics.namespace)", what,
              (int)ns);
}

static isize clamped_line_col_offset(Rope text, lua_Integer line, lua_Integer col) {
    isize line_count = rope_line_count(text);
    isize clamped_line = num_clamp((isize)line, 1, line_count);
    isize start = rope_line_to_byte(text, clamped_line - 1);
    isize end = text_line_end(text, start);
    isize clamped_col = num_clamp((isize)col, 1, end - start + 1);
    return start + clamped_col - 1;
}

static isize diag_pos_offset(lua_State *lua, const SetDiagCtx *ctx, Rope text, int at,
                             const char *what) {
    lua_Integer line = 0, col = 0;
    int line_ok = 0, col_ok = 0;
    at = lua_absindex(lua, at);
    if (lua_type(lua, at) == LUA_TTABLE) {
        lua_rawgeti(lua, at, 1);
        lua_rawgeti(lua, at, 2);
        line = lua_tointegerx(lua, -2, &line_ok);
        col = lua_tointegerx(lua, -1, &col_ok);
        lua_pop(lua, 2);
    }
    if (!line_ok || !col_ok) {
        arena_rewind(ctx->mark);
        api_end_call(ctx->p, ctx->prev_call);
        api_error(lua, "%s: expected { line, col }", what);
    }
    return clamped_line_col_offset(text, line, col);
}

static DiagnosticSeverity parse_severity(lua_State *lua, const SetDiagCtx *ctx, int at) {
    Str s;
    if (lua_isnil(lua, at)) return DIAGNOSTIC_ERROR;
    if (lua_type(lua, at) != LUA_TSTRING) {
        arena_rewind(ctx->mark);
        api_end_call(ctx->p, ctx->prev_call);
        api_error(lua, "set_diagnostics: severity must be a string");
    }
    s = api_str(lua, at);
    if (str_eq(s, S("error"))) return DIAGNOSTIC_ERROR;
    if (str_eq(s, S("warning"))) return DIAGNOSTIC_WARNING;
    if (str_eq(s, S("info"))) return DIAGNOSTIC_INFO;
    if (str_eq(s, S("hint"))) return DIAGNOSTIC_HINT;
    arena_rewind(ctx->mark);
    api_end_call(ctx->p, ctx->prev_call);
    api_error(lua, "set_diagnostics: unknown severity '%s'", lua_tostring(lua, at));
}

static void push_diagnostics(lua_State *lua, const Buffer *b) {
    const Diagnostics *d = &b->doc.diagnostics;
    Rope text = b->doc.text;
    isize i;

    lua_createtable(lua, (int)d->count, 0);
    for (i = 0; i < d->count; i++) {
        const Diagnostic *item = &d->items[i];
        Str msg = item->said.len > 0 ? item->said : item->message;
        lua_createtable(lua, 0, 6);
        api_push_position(lua, text, item->from);
        lua_setfield(lua, -2, "from");
        api_push_position(lua, text, item->to);
        lua_setfield(lua, -2, "to");
        lua_pushstring(lua, diagnostics_severity_name(item->severity));
        lua_setfield(lua, -2, "severity");
        lua_pushlstring(lua, msg.len > 0 ? (const char *)msg.ptr : "", (size_t)msg.len);
        lua_setfield(lua, -2, "message");
        lua_pushlstring(lua, item->source.len > 0 ? (const char *)item->source.ptr : "",
                        (size_t)item->source.len);
        lua_setfield(lua, -2, "source");
        lua_pushlstring(lua, item->code.len > 0 ? (const char *)item->code.ptr : "",
                        (size_t)item->code.len);
        lua_setfield(lua, -2, "code");
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
}

// cx.diagnostics.namespace(name)
static int api_diagnostics_namespace(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const Plugin *plugin = api_caller(lua, p, "cx.diagnostics.namespace");
    PluginDiagNamespace made;
    char *copy;
    Str name;
    isize i;

    luaL_checkstring(lua, 1);
    name = api_str(lua, 1);
    for (i = 0; i < p->diag_namespaces.len; i++) {
        const PluginDiagNamespace *n = &p->diag_namespaces.items[i];
        if (n->plugin == plugin && str_eq(str_from_cstr(n->name), name)) {
            lua_pushinteger(lua, n->owner);
            return 1;
        }
    }
    api_must(lua, str_to_cstr(p->perm, name, &copy));
    made = (PluginDiagNamespace){plugin, copy, DIAG_OWNER_BASE + (i32)p->diag_namespaces.len};
    api_must(lua, ARRAY_PUSH(p->perm, &p->diag_namespaces, &made));
    lua_pushinteger(lua, made.owner);
    return 1;
}

// cx.diagnostics.get([buf])
static int api_diagnostics_get(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const Buffer *b = lua_isnoneornil(lua, 1) ? p->ed->buffer : api_check_buffer(lua, p, 1);
    push_diagnostics(lua, b);
    return 1;
}

// buf:diagnostics()
static int buffer_diagnostics(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const Buffer *b = api_check_buffer(lua, p, 1);
    push_diagnostics(lua, b);
    return 1;
}

// buf:set_diagnostics(ns, items)
static int buffer_set_diagnostics(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const Plugin *plugin = api_caller(lua, p, "set_diagnostics");
    Buffer *b = api_check_buffer(lua, p, 1);
    i32 owner = check_diag_namespace(lua, p, 2, "set_diagnostics");
    isize count, i;
    Arena *temp;
    ArenaMark mark;
    const char *prev;
    SetDiagCtx ctx;
    Diagnostic *arr;
    Rope text = b->doc.text;
    Status st;

    luaL_checktype(lua, 3, LUA_TTABLE);
    count = (isize)lua_rawlen(lua, 3);
    if (count == 0) {
        Status ignored = diagnostics_set(&b->doc.diagnostics, owner, NULL, 0, text.len);
        (void)ignored; // empty list cannot fail
        editor_raise(p->ed,
                     (EditorEvent){.kind = EDITOR_EVENT_DIAGNOSTICS_CHANGED, .buffer = b->id});
        editor_wake(p->ed);
        return 0;
    }

    temp = api_temp_arena(lua, p);
    mark = arena_mark(temp);
    arr = ARENA_ARRAY(temp, Diagnostic, count);
    if (!arr) {
        arena_rewind(mark);
        return luaL_error(lua, "set_diagnostics: out of memory");
    }
    memset(arr, 0, (usize)count * sizeof *arr);

    prev = api_begin_call(p, "buf:set_diagnostics");
    ctx = (SetDiagCtx){p, mark, prev};
    for (i = 0; i < count; i++) {
        Str msg = {0}, source = {0}, code = {0};
        int ftype, stype, ctype;

        if (lua_rawgeti(lua, 3, (lua_Integer)i + 1) != LUA_TTABLE) {
            lua_pop(lua, 1);
            arena_rewind(mark);
            api_end_call(p, prev);
            return luaL_error(lua, "set_diagnostics: item %d must be a table", (int)i + 1);
        }

        ftype = lua_getfield(lua, -1, "from");
        if (ftype != LUA_TNIL) {
            arr[i].from = diag_pos_offset(lua, &ctx, text, -1, "set_diagnostics: from");
            lua_pop(lua, 1);
            if (lua_getfield(lua, -1, "to") != LUA_TNIL) {
                arr[i].to = diag_pos_offset(lua, &ctx, text, -1, "set_diagnostics: to");
            } else {
                arr[i].to = arr[i].from;
            }
            lua_pop(lua, 1);
        } else {
            lua_Integer line = 0, col = 1, end_col = 0;
            int ok = 0;
            bool has_end_col = false;
            lua_pop(lua, 1);
            lua_getfield(lua, -1, "line");
            line = lua_tointegerx(lua, -1, &ok);
            lua_pop(lua, 1);
            if (!ok) {
                lua_pop(lua, 1);
                arena_rewind(mark);
                api_end_call(p, prev);
                return luaL_error(lua, "set_diagnostics: item %d needs 'from' or 'line'",
                                  (int)i + 1);
            }
            if (lua_getfield(lua, -1, "col") != LUA_TNIL) {
                col = lua_tointegerx(lua, -1, &ok);
                if (!ok) {
                    lua_pop(lua, 2);
                    arena_rewind(mark);
                    api_end_call(p, prev);
                    return luaL_error(lua, "set_diagnostics: item %d 'col' must be an integer",
                                      (int)i + 1);
                }
            }
            lua_pop(lua, 1);
            if (lua_getfield(lua, -1, "end_col") != LUA_TNIL) {
                end_col = lua_tointegerx(lua, -1, &ok);
                if (!ok) {
                    lua_pop(lua, 2);
                    arena_rewind(mark);
                    api_end_call(p, prev);
                    return luaL_error(lua, "set_diagnostics: item %d 'end_col' must be an integer",
                                      (int)i + 1);
                }
                has_end_col = true;
            }
            lua_pop(lua, 1);
            arr[i].from = clamped_line_col_offset(text, line, col);
            arr[i].to = has_end_col ? clamped_line_col_offset(text, line, end_col) : arr[i].from;
        }
        if (arr[i].to < arr[i].from) arr[i].to = arr[i].from;

        lua_getfield(lua, -1, "severity");
        arr[i].severity = parse_severity(lua, &ctx, -1);
        lua_pop(lua, 1);

        if (lua_getfield(lua, -1, "message") != LUA_TSTRING) {
            lua_pop(lua, 2);
            arena_rewind(mark);
            api_end_call(p, prev);
            return luaL_error(lua, "set_diagnostics: item %d needs a string 'message'", (int)i + 1);
        }
        st = str_copy(temp, api_str(lua, -1), &msg);
        lua_pop(lua, 1);
        if (st != CX_OK) {
            lua_pop(lua, 1);
            arena_rewind(mark);
            api_end_call(p, prev);
            api_must(lua, st);
        }

        stype = lua_getfield(lua, -1, "source");
        if (stype == LUA_TSTRING) {
            st = str_copy(temp, api_str(lua, -1), &source);
            lua_pop(lua, 1);
            if (st != CX_OK) {
                lua_pop(lua, 1);
                arena_rewind(mark);
                api_end_call(p, prev);
                api_must(lua, st);
            }
        } else if (stype == LUA_TNIL) {
            lua_pop(lua, 1);
            source = str_from_cstr(plugin->name);
        } else {
            lua_pop(lua, 2);
            arena_rewind(mark);
            api_end_call(p, prev);
            return luaL_error(lua, "set_diagnostics: item %d 'source' must be a string",
                              (int)i + 1);
        }

        ctype = lua_getfield(lua, -1, "code");
        if (ctype == LUA_TSTRING) {
            st = str_copy(temp, api_str(lua, -1), &code);
            lua_pop(lua, 1);
            if (st != CX_OK) {
                lua_pop(lua, 1);
                arena_rewind(mark);
                api_end_call(p, prev);
                api_must(lua, st);
            }
        } else if (ctype == LUA_TNIL) {
            lua_pop(lua, 1);
        } else {
            lua_pop(lua, 2);
            arena_rewind(mark);
            api_end_call(p, prev);
            return luaL_error(lua, "set_diagnostics: item %d 'code' must be a string", (int)i + 1);
        }

        arr[i].said = msg;
        arr[i].source = source;
        arr[i].code = code;
        if (code.len > 0) {
            StrBuf full;
            strbuf_init(&full, temp);
            st = strbuf_append(&full, msg);
            if (st == CX_OK) {
                st = strbuf_appendf(&full, " [%.*s]", (int)code.len, (const char *)code.ptr);
            }
            if (st != CX_OK) {
                lua_pop(lua, 1);
                arena_rewind(mark);
                api_end_call(p, prev);
                api_must(lua, st);
            }
            arr[i].message = strbuf_str(&full);
        } else {
            arr[i].message = msg;
        }
        lua_pop(lua, 1); // item table
    }
    api_end_call(p, prev);

    st = diagnostics_set(&b->doc.diagnostics, owner, arr, count, text.len);
    arena_rewind(mark);
    api_must(lua, st);
    editor_raise(p->ed, (EditorEvent){.kind = EDITOR_EVENT_DIAGNOSTICS_CHANGED, .buffer = b->id});
    editor_wake(p->ed);
    return 0;
}

// buf:clear_diagnostics(ns)
static int buffer_clear_diagnostics(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = api_check_buffer(lua, p, 1);
    i32 owner = check_diag_namespace(lua, p, 2, "clear_diagnostics");
    Status ignored = diagnostics_set(&b->doc.diagnostics, owner, NULL, 0, b->doc.text.len);
    (void)ignored; // empty list cannot fail
    editor_raise(p->ed, (EditorEvent){.kind = EDITOR_EVENT_DIAGNOSTICS_CHANGED, .buffer = b->id});
    editor_wake(p->ed);
    return 0;
}

// ---------------------------------------------------------------------------
// Buffer URI & raw LSP requests
// ---------------------------------------------------------------------------

// buf:uri(): file:// URI string, or nil if unnamed
static int buffer_uri(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const Buffer *b = api_check_buffer(lua, p, 1);
    Arena *temp;
    ArenaMark mark;
    Str uri = {0};
    Status st;

    if (b->doc.path.len == 0) {
        lua_pushnil(lua);
        return 1;
    }
    temp = api_temp_arena(lua, p);
    mark = arena_mark(temp);
    st = language_servers_buffer_uri(temp, p->ed, b, &uri);
    if (st == CX_ERR_NOT_FOUND) {
        arena_rewind(mark);
        lua_pushnil(lua);
        return 1;
    }
    if (st != CX_OK) {
        arena_rewind(mark);
        api_must(lua, st);
    }
    lua_pushlstring(lua, uri.len > 0 ? (const char *)uri.ptr : "", (size_t)uri.len);
    arena_rewind(mark);
    return 1;
}

typedef struct LspReplyArgs {
    Plugins *p;
    Status st;
    Str result_json;
    Str error;
} LspReplyArgs;

static int push_lsp_reply(lua_State *lua, void *arg) {
    const LspReplyArgs *r = arg;
    if (r->st == CX_OK) {
        api_json_push_str(lua, r->p, r->result_json);
        lua_pushnil(lua);
    } else {
        lua_pushnil(lua);
        if (r->error.len > 0) {
            lua_pushlstring(lua, (const char *)r->error.ptr, (size_t)r->error.len);
        } else {
            lua_pushstring(lua, status_name(r->st));
        }
    }
    return 2;
}

typedef struct DecodeJsonArgs {
    Plugins *p;
    Str json;
} DecodeJsonArgs;

static int body_decode_json(lua_State *lua) {
    const DecodeJsonArgs *d = lua_touserdata(lua, 1);
    api_json_push_str(lua, d->p, d->json);
    return 1;
}

static void on_lsp_raw_reply(void *user, Status st, Str result_json, Str error) {
    PluginLspReq *req = user;
    Plugins *p;
    Plugin *plugin;
    PluginTask *task;
    i32 cb_ref;

    if (!req->active) return;
    p = req->plugins;
    plugin = req->plugin;
    task = req->task;
    cb_ref = req->callback_ref;
    req->active = false;
    req->task = NULL;
    req->callback_ref = LUA_NOREF;

    if (plugin->state == PLUGIN_LOADED && p->interp.lua) {
        if (task) {
            lua_State *main_lua = p->interp.lua;
            lua_State *co = api_task_co(task);
            if (co && lua_checkstack(co, 4) && lua_checkstack(main_lua, 4)) {
                if (st == CX_OK) {
                    DecodeJsonArgs da = {p, result_json};
                    lua_pushcfunction(main_lua, body_decode_json);
                    lua_pushlightuserdata(main_lua, &da);
                    if (lua_pcall(main_lua, 1, 1, 0) == LUA_OK) {
                        lua_xmove(main_lua, co, 1);
                        lua_pushnil(co);
                    } else {
                        lua_pushnil(co);
                        lua_xmove(main_lua, co, 1);
                    }
                } else {
                    lua_pushnil(co);
                    if (error.len > 0) {
                        lua_pushlstring(co, (const char *)error.ptr, (size_t)error.len);
                    } else {
                        lua_pushstring(co, status_name(st));
                    }
                }
                api_task_resume(task, "lsp_request", 2);
            } else {
                api_task_finish(main_lua, task);
            }
            return;
        }
        if (cb_ref != LUA_NOREF) {
            LspReplyArgs args = {p, st, result_json, error};
            Status ignored =
                plugins_call_ref(p, plugin, cb_ref, "lsp_request", push_lsp_reply, &args);
            (void)ignored; // errors are reported by plugins_call_ref
            if (p->interp.lua) luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, cb_ref);
            plugins_flush_log(p);
            editor_wake(p->ed);
            return;
        }
    }
    if (cb_ref != LUA_NOREF && p->interp.lua) {
        luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, cb_ref);
    }
    if (task && p->interp.lua) api_task_finish(p->interp.lua, task);
}

// buf:lsp_request(method [, params] [, opts_or_cb] [, cb])
static int buffer_lsp_request(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "lsp_request");
    Buffer *b = api_check_buffer(lua, p, 1);
    Str method, params_json = {0}, server_name = {0};
    u64 timeout_ms = 0;
    int opts_idx = 0, cb_idx = 0;
    bool has_server = false;
    bool has_params = false;
    bool has_callback = false;
    i32 cb_ref = LUA_NOREF;
    PluginTask *task = NULL;
    PluginLspReq *req = NULL;
    isize i;
    Status st;

    luaL_checkstring(lua, 2);
    method = api_str(lua, 2);
    luaL_argcheck(lua, method.len > 0, 2, "method must not be empty");

    if (lua_type(lua, 3) == LUA_TFUNCTION && lua_isnone(lua, 4)) {
        cb_idx = 3;
    } else {
        has_params = !lua_isnoneornil(lua, 3);
        if (!lua_isnoneornil(lua, 4)) {
            int t4 = lua_type(lua, 4);
            if (t4 == LUA_TFUNCTION) {
                if (!lua_isnoneornil(lua, 5)) {
                    return luaL_argerror(lua, 5, "unexpected argument after callback");
                }
                cb_idx = 4;
            } else if (t4 == LUA_TTABLE) {
                opts_idx = 4;
                if (!lua_isnoneornil(lua, 5)) {
                    luaL_checktype(lua, 5, LUA_TFUNCTION);
                    cb_idx = 5;
                }
            } else {
                return luaL_argerror(lua, 4, "expected options table or callback function");
            }
        }
    }

    if (opts_idx != 0) {
        if (lua_getfield(lua, opts_idx, "server") != LUA_TNIL) {
            luaL_argcheck(lua, lua_type(lua, -1) == LUA_TSTRING, opts_idx,
                          "server must be a string");
            server_name = api_str(lua, -1);
            has_server = true;
        } else {
            lua_pop(lua, 1);
        }
        if (lua_getfield(lua, opts_idx, "timeout_ms") != LUA_TNIL) {
            int ok = 0;
            lua_Integer ms = lua_tointegerx(lua, -1, &ok);
            luaL_argcheck(lua, ok && ms >= 0, opts_idx, "timeout_ms must be a non-negative integer");
            timeout_ms = (u64)ms;
        }
        lua_pop(lua, 1);
    }

    if (has_params) {
        api_json_encode_value(lua, p, 3);
        params_json = api_str(lua, -1);
    }

    has_callback = cb_idx != 0;
    if (!has_callback) {
        char awaiting[96];
        isize take = method.len < 80 ? method.len : 80;
        memcpy(awaiting, "lsp ", 4);
        if (take > 0) memcpy(awaiting + 4, method.ptr, (usize)take);
        awaiting[4 + take] = '\0';
        task = api_task_begin_wait(p, lua, awaiting);
        if (!task) {
            return luaL_error(lua, "lsp_request: pass a callback or call inside cx.async");
        }
    }

    for (i = 0; i < p->lsp_requests.len; i++) {
        if (!p->lsp_requests.items[i]->active) {
            req = p->lsp_requests.items[i];
            break;
        }
    }
    if (!req) {
        req = ARENA_NEW(p->perm, PluginLspReq);
        if (!req || ARRAY_PUSH(p->perm, &p->lsp_requests, &req) != CX_OK) {
            if (task) api_task_cancel_wait(task);
            return luaL_error(lua, "lsp_request: out of memory");
        }
    }

    if (has_callback) {
        lua_pushvalue(lua, cb_idx);
        cb_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    }
    memset(req, 0, sizeof *req);
    req->plugins = p;
    req->plugin = plugin;
    req->task = task;
    req->callback_ref = cb_ref;
    req->active = true;

    st = language_servers_request(p->ed, b, server_name, method, params_json, timeout_ms,
                                  on_lsp_raw_reply, req);
    if (has_params) lua_pop(lua, 1);
    if (has_server) lua_pop(lua, 1);

    if (st != CX_OK) {
        req->active = false;
        req->task = NULL;
        req->callback_ref = LUA_NOREF;
        if (cb_ref != LUA_NOREF) luaL_unref(lua, LUA_REGISTRYINDEX, cb_ref);
        if (task) api_task_cancel_wait(task);
        if (has_callback) {
            lua_pushboolean(lua, 0);
        } else {
            lua_pushnil(lua);
        }
        if (st == CX_ERR_NOT_FOUND) {
            lua_pushliteral(lua, "no language server attached");
        } else {
            lua_pushstring(lua, status_name(st));
        }
        return 2;
    }

    if (has_callback) {
        lua_pushboolean(lua, 1);
        return 1;
    }
    return lua_yield(lua, 0);
}

// ---------------------------------------------------------------------------
// Module registration & cleanup
// ---------------------------------------------------------------------------

void api_lsp_open(lua_State *lua, Plugins *p) {
    static const luaL_Reg DIAGNOSTICS[] = {
        {"namespace", api_diagnostics_namespace},
        {"get", api_diagnostics_get},
        {NULL, NULL},
    };
    static const luaL_Reg BUFFER_METHODS[] = {
        {"uri", buffer_uri},
        {"diagnostics", buffer_diagnostics},
        {"set_diagnostics", buffer_set_diagnostics},
        {"clear_diagnostics", buffer_clear_diagnostics},
        {"lsp_request", buffer_lsp_request},
        {NULL, NULL},
    };

    lua_newtable(lua);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, DIAGNOSTICS, 1);
    lua_setfield(lua, -2, "diagnostics");

    if (luaL_getmetatable(lua, "celix.buffer") == LUA_TTABLE) {
        if (lua_getfield(lua, -1, "__index") == LUA_TTABLE) {
            lua_pushlightuserdata(lua, p);
            luaL_setfuncs(lua, BUFFER_METHODS, 1);
        }
        lua_pop(lua, 1);
    }
    lua_pop(lua, 1);
}

void api_lsp_drop(Plugins *p, const Plugin *plugin) {
    isize i, k;
    for (i = 0; i < p->lsp_requests.len; i++) {
        PluginLspReq *req = p->lsp_requests.items[i];
        if (!req->active || (plugin && req->plugin != plugin)) continue;
        req->active = false;
        req->task = NULL;
        if (req->callback_ref != LUA_NOREF && p->interp.lua) {
            luaL_unref(p->interp.lua, LUA_REGISTRYINDEX, req->callback_ref);
        }
        req->callback_ref = LUA_NOREF;
        for (k = 0; k < LANGUAGE_SERVERS_MAX; k++) {
            LspClient *c = &p->ed->language_servers.items[k].client;
            if (c->state == LSP_READY) lsp_cancel(c, req);
        }
    }
    for (i = 0; i < p->diag_namespaces.len; i++) {
        const PluginDiagNamespace *n = &p->diag_namespaces.items[i];
        if (plugin && n->plugin != plugin) continue;
        for (k = 0; k < p->ed->buffer_count; k++) {
            Buffer *b = p->ed->buffers[k];
            isize before = b->doc.diagnostics.count;
            Status ignored =
                diagnostics_set(&b->doc.diagnostics, n->owner, NULL, 0, b->doc.text.len);
            (void)ignored; // empty list cannot fail
            if (b->doc.diagnostics.count != before) {
                editor_raise(p->ed, (EditorEvent){.kind = EDITOR_EVENT_DIAGNOSTICS_CHANGED,
                                                  .buffer = b->id});
            }
        }
    }
}
