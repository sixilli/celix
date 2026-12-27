#include "plugin/api_internal.h"

#include <lauxlib.h>
#include <lua.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "core/str.h"
#include "editor/topline.h"

#define SCHEMA_DEPTH_MAX 32
#define SCHEMA_KEY_MAX 160

// ---------------------------------------------------------------------------
// cx.topline
// ---------------------------------------------------------------------------

// cx.topline.set(items): sets the calling plugin's top-line spans from a plain
// string or a sequence of strings and span tables
// `{ text = "...", style = "...", align = "left"|"right", right = bool, buffer = buf_or_id }`.
static int api_topline_set(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.topline.set");
    ToplineItem items[TOPLINE_SPANS_MAX];
    Arena *temp = NULL;
    ArenaMark mark = {0};
    isize count = 0, i;
    int arg_type = lua_type(lua, 1);
    Status st;

    memset(items, 0, sizeof items);
    if (arg_type == LUA_TSTRING) {
        items[0].text = api_str(lua, 1);
        count = 1;
    } else if (arg_type == LUA_TTABLE) {
        lua_Unsigned raw_len = lua_rawlen(lua, 1);
        if (raw_len > TOPLINE_SPANS_MAX) {
            return luaL_error(lua, "cx.topline.set: at most %d spans", TOPLINE_SPANS_MAX);
        }
        count = (isize)raw_len;
        if (count > 0) {
            temp = api_temp_arena(lua, p);
            mark = arena_mark(temp);
            for (i = 0; i < count; i++) {
                int elem_type = lua_rawgeti(lua, 1, (lua_Integer)i + 1);
                if (elem_type == LUA_TSTRING) {
                    st = str_copy(temp, api_str(lua, -1), &items[i].text);
                    lua_pop(lua, 1);
                    if (st != CX_OK) {
                        arena_rewind(mark);
                        api_must(lua, st);
                    }
                    continue;
                }
                if (elem_type != LUA_TTABLE) {
                    arena_rewind(mark);
                    return luaL_error(lua, "cx.topline.set: item %d must be a string or table",
                                      (int)i + 1);
                }
                {
                    int tbl = lua_gettop(lua);
                    int ttype = lua_getfield(lua, tbl, "text");
                    if (ttype == LUA_TSTRING) {
                        st = str_copy(temp, api_str(lua, -1), &items[i].text);
                        lua_pop(lua, 1);
                        if (st != CX_OK) {
                            arena_rewind(mark);
                            api_must(lua, st);
                        }
                    } else if (ttype != LUA_TNIL) {
                        arena_rewind(mark);
                        return luaL_error(lua, "cx.topline.set: span %d text must be a string",
                                          (int)i + 1);
                    } else {
                        lua_pop(lua, 1);
                    }

                    ttype = lua_getfield(lua, tbl, "style");
                    if (ttype == LUA_TSTRING) {
                        st = str_copy(temp, api_str(lua, -1), &items[i].style);
                        lua_pop(lua, 1);
                        if (st != CX_OK) {
                            arena_rewind(mark);
                            api_must(lua, st);
                        }
                    } else if (ttype != LUA_TNIL) {
                        arena_rewind(mark);
                        return luaL_error(lua, "cx.topline.set: span %d style must be a string",
                                          (int)i + 1);
                    } else {
                        lua_pop(lua, 1);
                    }

                    ttype = lua_getfield(lua, tbl, "right");
                    if (ttype == LUA_TBOOLEAN) {
                        items[i].right = lua_toboolean(lua, -1) != 0;
                    } else if (ttype != LUA_TNIL) {
                        arena_rewind(mark);
                        return luaL_error(lua, "cx.topline.set: span %d right must be a boolean",
                                          (int)i + 1);
                    }
                    lua_pop(lua, 1);

                    ttype = lua_getfield(lua, tbl, "align");
                    if (ttype == LUA_TSTRING) {
                        Str align = api_str(lua, -1);
                        if (str_eq(align, S("right"))) {
                            items[i].right = true;
                        } else if (str_eq(align, S("left"))) {
                            items[i].right = false;
                        } else {
                            arena_rewind(mark);
                            return luaL_error(lua,
                                              "cx.topline.set: span %d align must be \"left\" or "
                                              "\"right\"",
                                              (int)i + 1);
                        }
                    } else if (ttype != LUA_TNIL) {
                        arena_rewind(mark);
                        return luaL_error(lua,
                                          "cx.topline.set: span %d align must be \"left\" or "
                                          "\"right\"",
                                          (int)i + 1);
                    }
                    lua_pop(lua, 1);

                    ttype = lua_getfield(lua, tbl, "buffer");
                    if (ttype != LUA_TNIL) {
                        i32 bid = 0;
                        if (api_test_buffer(lua, -1, &bid)) {
                            items[i].buffer_id = bid;
                        } else if (ttype == LUA_TNUMBER && lua_isinteger(lua, -1)) {
                            lua_Integer v = lua_tointeger(lua, -1);
                            if (v < 0 || v > INT32_MAX) {
                                arena_rewind(mark);
                                return luaL_error(lua,
                                                  "cx.topline.set: span %d buffer id out of range",
                                                  (int)i + 1);
                            }
                            items[i].buffer_id = (i32)v;
                        } else {
                            arena_rewind(mark);
                            return luaL_error(lua,
                                              "cx.topline.set: span %d buffer must be a buffer "
                                              "handle or integer id",
                                              (int)i + 1);
                        }
                    }
                    lua_pop(lua, 2); // buffer field + span table
                }
            }
        }
    } else {
        return luaL_argerror(lua, 1, "expected string or table of spans");
    }

    st = topline_set(p->ed, str_from_cstr(plugin->name), count > 0 ? items : NULL, count);
    if (temp) arena_rewind(mark);
    if (st == CX_ERR_ENCODING) return luaL_error(lua, "cx.topline.set: text is not valid UTF-8");
    if (st == CX_ERR_INVALID_ARG) {
        return luaL_error(lua, "cx.topline.set: invalid topline owner or style over %d bytes",
                          TOPLINE_STYLE_MAX);
    }
    if (st == CX_ERR_OVERFLOW) {
        return luaL_error(lua, "cx.topline.set: at most %d topline owners", TOPLINE_OWNERS_MAX);
    }
    api_must(lua, st);
    plugin->set_topline = count > 0;
    return 0;
}

// cx.topline.clear(): removes the calling plugin's top-line spans.
static int api_topline_clear(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.topline.clear");
    topline_remove(p->ed, str_from_cstr(plugin->name));
    plugin->set_topline = false;
    return 0;
}

void api_topline_drop(Plugins *p, const Plugin *plugin) {
    isize i;
    for (i = 0; i < p->list.len; i++) {
        Plugin *pl = p->list.items[i];
        if (plugin && pl != plugin) continue;
        if (!pl->set_topline) continue;
        topline_remove(p->ed, str_from_cstr(pl->name));
        pl->set_topline = false;
    }
}

// ---------------------------------------------------------------------------
// cx.options & schema validation
// ---------------------------------------------------------------------------

static void report_opt_problem(Plugins *p, const Plugin *plugin, const char *fmt, ...)
    PRINTF_LIKE(3, 4);
static void report_opt_problem(Plugins *p, const Plugin *plugin, const char *fmt, ...) {
    char detail[256];
    const char *file = plugin && plugin->file.ptr ? (const char *)plugin->file.ptr : "";
    int file_len = plugin ? (int)plugin->file.len : 0;
    const char *name = plugin && plugin->name ? plugin->name : "unknown";
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(detail, sizeof detail, fmt, ap);
    va_end(ap);
    plugins_record_problem(p, "plugins/%.*s: plugin %s: %s", file_len, file, name, detail);
    if (plugin && plugin->state == PLUGIN_LOADED) {
        editor_message(p->ed, true, "plugins/%.*s: plugin %s: %s", file_len, file, name, detail);
    }
}

// Joins `prefix` (if non-empty) and `key` with '.' into `out`.
static void format_opt_key(char out[SCHEMA_KEY_MAX], const char *prefix, Str key) {
    usize pos = 0, cap = SCHEMA_KEY_MAX - 1;
    if (prefix && prefix[0]) {
        usize plen = strlen(prefix);
        if (plen > cap) plen = cap;
        memcpy(out, prefix, plen);
        pos = plen;
        if (pos < cap) out[pos++] = '.';
    }
    if (key.len > 0 && pos < cap) {
        usize klen = (usize)key.len;
        if (klen > cap - pos) klen = cap - pos;
        memcpy(out + pos, key.ptr, klen);
        pos += klen;
    }
    out[pos] = '\0';
}

// Formats the Lua key at `key_idx` combined with `prefix` into `out` without
// mutating the key in place.
static void format_lua_key(lua_State *lua, int key_idx, const char *prefix,
                           char out[SCHEMA_KEY_MAX]) {
    if (lua_type(lua, key_idx) == LUA_TSTRING) {
        format_opt_key(out, prefix, api_str(lua, key_idx));
        return;
    }
    lua_pushvalue(lua, key_idx);
    {
        size_t len = 0;
        const char *s = luaL_tolstring(lua, -1, &len);
        format_opt_key(out, prefix, (Str){(const u8 *)s, (isize)len});
        lua_pop(lua, 2);
    }
}

typedef struct SchemaCtx {
    Plugins *p;
    const Plugin *plugin;
    const char *prev_call;
} SchemaCtx;

// Pushes a deep copy of the value at `idx` (copying nested tables up to
// SCHEMA_DEPTH_MAX levels; non-tables are pushed as-is).
static void push_deep_copy(lua_State *lua, const SchemaCtx *ctx, int idx, int depth) {
    if (!lua_istable(lua, idx)) {
        lua_pushvalue(lua, idx);
        return;
    }
    if (depth >= SCHEMA_DEPTH_MAX) {
        api_end_call(ctx->p, ctx->prev_call);
        api_error(lua, "cx.options: default table nesting exceeds %d", SCHEMA_DEPTH_MAX);
    }
    luaL_checkstack(lua, 6, "cx.options: stack overflow");
    idx = lua_absindex(lua, idx);
    lua_newtable(lua);
    lua_pushnil(lua);
    while (lua_next(lua, idx) != 0) {
        lua_pushvalue(lua, -2);
        push_deep_copy(lua, ctx, -2, depth + 1);
        lua_rawset(lua, -5);
        lua_pop(lua, 1);
    }
}

// Returns true if the Lua value at `val_idx` satisfies `expected_type`.
static bool value_matches_type(lua_State *lua, int val_idx, Str expected_type, bool *out_known) {
    int actual = lua_type(lua, val_idx);
    *out_known = true;
    if (str_eq(expected_type, S("any"))) return true;
    if (str_eq(expected_type, S("string"))) return actual == LUA_TSTRING;
    if (str_eq(expected_type, S("number"))) return actual == LUA_TNUMBER;
    if (str_eq(expected_type, S("integer"))) {
        return actual == LUA_TNUMBER && lua_isinteger(lua, val_idx);
    }
    if (str_eq(expected_type, S("boolean"))) return actual == LUA_TBOOLEAN;
    if (str_eq(expected_type, S("table"))) return actual == LUA_TTABLE;
    if (str_eq(expected_type, S("function"))) return actual == LUA_TFUNCTION;
    *out_known = false;
    return false;
}

static int validate_table(lua_State *lua, const SchemaCtx *ctx, int schema_idx, int opts_idx,
                          const char *prefix, int depth);

// Pushes the fallback default for schema entry `spec_idx` (with nested
// `fields_idx`, 0 if none) onto `lua`. Returns true if a non-nil value was
// pushed, false if nothing was pushed.
static bool push_default_value(lua_State *lua, const SchemaCtx *ctx, int spec_idx, int fields_idx,
                               const char *full_key, int depth) {
    int def_type = lua_getfield(lua, spec_idx, "default");
    if (fields_idx != 0) {
        int def_opts = def_type == LUA_TTABLE ? lua_gettop(lua) : 0;
        validate_table(lua, ctx, fields_idx, def_opts, full_key, depth + 1);
        lua_remove(lua, -2); // remove spec.default below validated table
        return true;
    }
    if (def_type == LUA_TNIL) {
        lua_pop(lua, 1);
        return false;
    }
    push_deep_copy(lua, ctx, -1, 0);
    lua_remove(lua, -2); // remove spec.default below copy
    return true;
}

static int validate_table(lua_State *lua, const SchemaCtx *ctx, int schema_idx, int opts_idx,
                          const char *prefix, int depth) {
    Plugins *p = ctx->p;
    const Plugin *plugin = ctx->plugin;
    int out_idx;
    bool has_opts;

    if (depth >= SCHEMA_DEPTH_MAX) {
        api_end_call(p, ctx->prev_call);
        return luaL_error(lua, "cx.options: schema nesting exceeds %d", SCHEMA_DEPTH_MAX);
    }
    luaL_checkstack(lua, 12, "cx.options: stack overflow");
    schema_idx = lua_absindex(lua, schema_idx);
    has_opts = opts_idx != 0 && lua_istable(lua, opts_idx);
    if (has_opts) opts_idx = lua_absindex(lua, opts_idx);

    if (has_opts) {
        lua_pushnil(lua);
        while (lua_next(lua, opts_idx) != 0) {
            lua_pushvalue(lua, -2);
            if (lua_rawget(lua, schema_idx) == LUA_TNIL) {
                char full_key[SCHEMA_KEY_MAX];
                format_lua_key(lua, -3, prefix, full_key);
                report_opt_problem(p, plugin, "unknown option '%s'", full_key);
            }
            lua_pop(lua, 2); // lookup result + value
        }
    }

    lua_newtable(lua);
    out_idx = lua_gettop(lua);

    lua_pushnil(lua);
    while (lua_next(lua, schema_idx) != 0) {
        int key_idx = lua_gettop(lua) - 1;
        int spec_idx = lua_gettop(lua);
        int fields_idx = 0, val_idx = 0;
        char full_key[SCHEMA_KEY_MAX];
        bool present = false, valid = true;

        format_lua_key(lua, key_idx, prefix, full_key);
        if (!lua_istable(lua, spec_idx)) {
            api_end_call(p, ctx->prev_call);
            return luaL_error(lua, "cx.options: schema for '%s' must be a table", full_key);
        }

        {
            int ftype = lua_getfield(lua, spec_idx, "fields");
            if (ftype == LUA_TTABLE) {
                fields_idx = lua_gettop(lua);
            } else if (ftype == LUA_TNIL) {
                lua_pop(lua, 1);
            } else {
                api_end_call(p, ctx->prev_call);
                return luaL_error(lua, "cx.options: schema '%s'.fields must be a table", full_key);
            }
        }

        if (has_opts) {
            lua_pushvalue(lua, key_idx);
            if (lua_rawget(lua, opts_idx) != LUA_TNIL) {
                val_idx = lua_gettop(lua);
                present = true;
            } else {
                lua_pop(lua, 1);
            }
        }

        if (present) {
            int ttype = lua_getfield(lua, spec_idx, "type");
            Str expected = {0};
            if (ttype == LUA_TSTRING) {
                expected = api_str(lua, -1);
            } else if (ttype == LUA_TNIL) {
                if (fields_idx != 0) expected = S("table");
            } else {
                api_end_call(p, ctx->prev_call);
                return luaL_error(lua, "cx.options: schema '%s'.type must be a string", full_key);
            }
            if (expected.len > 0) {
                bool known = true;
                if (!value_matches_type(lua, val_idx, expected, &known)) {
                    if (!known) {
                        api_end_call(p, ctx->prev_call);
                        return luaL_error(lua, "cx.options: schema '%s' has unknown type '%s'",
                                          full_key, lua_tostring(lua, -1));
                    }
                    report_opt_problem(p, plugin, "option '%s' expects %.*s, got %s", full_key,
                                       (int)expected.len, (const char *)expected.ptr,
                                       luaL_typename(lua, val_idx));
                    valid = false;
                }
            }
            lua_pop(lua, 1); // spec.type

            if (valid) {
                int etype = lua_getfield(lua, spec_idx, "enum");
                if (etype == LUA_TTABLE) {
                    lua_Unsigned elen = lua_rawlen(lua, -1), j;
                    bool matched = false;
                    for (j = 1; j <= elen && !matched; j++) {
                        lua_rawgeti(lua, -1, (lua_Integer)j);
                        if (lua_rawequal(lua, val_idx, -1)) matched = true;
                        lua_pop(lua, 1);
                    }
                    if (!matched) {
                        report_opt_problem(p, plugin, "option '%s' is not one of the allowed values",
                                           full_key);
                        valid = false;
                    }
                } else if (etype != LUA_TNIL) {
                    api_end_call(p, ctx->prev_call);
                    return luaL_error(lua, "cx.options: schema '%s'.enum must be a table",
                                      full_key);
                }
                lua_pop(lua, 1); // spec.enum
            }

            if (valid && lua_type(lua, val_idx) == LUA_TNUMBER) {
                lua_Number num = lua_tonumber(lua, val_idx);
                int mtype = lua_getfield(lua, spec_idx, "min");
                if (mtype == LUA_TNUMBER) {
                    lua_Number min_n = lua_tonumber(lua, -1);
                    if (!(num >= min_n)) {
                        report_opt_problem(p, plugin, "option '%s' must be at least %g", full_key,
                                           (double)min_n);
                        valid = false;
                    }
                } else if (mtype != LUA_TNIL) {
                    api_end_call(p, ctx->prev_call);
                    return luaL_error(lua, "cx.options: schema '%s'.min must be a number",
                                      full_key);
                }
                lua_pop(lua, 1); // spec.min

                if (valid) {
                    int xtype = lua_getfield(lua, spec_idx, "max");
                    if (xtype == LUA_TNUMBER) {
                        lua_Number max_n = lua_tonumber(lua, -1);
                        if (!(num <= max_n)) {
                            report_opt_problem(p, plugin, "option '%s' must be at most %g",
                                               full_key, (double)max_n);
                            valid = false;
                        }
                    } else if (xtype != LUA_TNIL) {
                        api_end_call(p, ctx->prev_call);
                        return luaL_error(lua, "cx.options: schema '%s'.max must be a number",
                                          full_key);
                    }
                    lua_pop(lua, 1); // spec.max
                }
            }
        }

        if (present && valid) {
            if (fields_idx != 0 && lua_istable(lua, val_idx)) {
                validate_table(lua, ctx, fields_idx, val_idx, full_key, depth + 1);
            } else {
                lua_pushvalue(lua, val_idx);
            }
            lua_pushvalue(lua, key_idx);
            lua_pushvalue(lua, -2);
            lua_rawset(lua, out_idx);
        } else if (push_default_value(lua, ctx, spec_idx, fields_idx, full_key, depth)) {
            lua_pushvalue(lua, key_idx);
            lua_pushvalue(lua, -2);
            lua_rawset(lua, out_idx);
        }

        lua_settop(lua, key_idx); // leave key on top for next lua_next
    }
    return 1;
}

int api_validate_opts(lua_State *lua, Plugins *p, const Plugin *plugin, int schema_idx,
                      int opts_idx) {
    int opts_abs = 0, res;
    const char *prev;
    SchemaCtx ctx;
    schema_idx = lua_absindex(lua, schema_idx);
    if (opts_idx != 0) {
        opts_abs = lua_absindex(lua, opts_idx);
        if (!lua_istable(lua, opts_abs)) opts_abs = 0;
    }
    prev = api_begin_call(p, "cx.options");
    ctx = (SchemaCtx){p, plugin, prev};
    res = validate_table(lua, &ctx, schema_idx, opts_abs, "", 0);
    api_end_call(p, prev);
    return res;
}

// cx.options(schema [, opts]): validates `opts` (defaulting to the calling
// plugin entry's `opts` table) against `schema` and returns a validated table.
static int api_options(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const Plugin *plugin = api_caller(lua, p, "cx.options");
    int opts_idx = 0;

    luaL_checktype(lua, 1, LUA_TTABLE);
    if (!lua_isnoneornil(lua, 2)) {
        luaL_checktype(lua, 2, LUA_TTABLE);
        opts_idx = 2;
    } else if (plugin->entry > 0) {
        lua_rawgeti(lua, LUA_REGISTRYINDEX, plugin->entry);
        if (lua_istable(lua, -1)) {
            lua_getfield(lua, -1, "opts");
            if (lua_istable(lua, -1)) opts_idx = lua_gettop(lua);
        }
    }
    return api_validate_opts(lua, p, plugin, 1, opts_idx);
}

void api_schema_open(lua_State *lua, Plugins *p) {
    static const luaL_Reg TOPLINE[] = {
        {"set", api_topline_set},
        {"clear", api_topline_clear},
        {NULL, NULL},
    };
    lua_newtable(lua);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, TOPLINE, 1);
    lua_setfield(lua, -2, "topline");

    lua_pushlightuserdata(lua, p);
    lua_pushcclosure(lua, api_options, 1);
    lua_setfield(lua, -2, "options");
}
