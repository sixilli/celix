// Core and system plugin APIs: cx.json, cx.regex, cx.fs, cx.registers,
// and cx.clipboard. See docs/PLUGINS.md for the Lua-facing contract.
#include "plugin/api_internal.h"

#include <float.h>
#include <lauxlib.h>
#include <lua.h>
#include <yyjson.h>

#include "core/regex.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/utf8.h"
#include "lsp/settings.h"
#include "platform/clipboard.h"
#include "platform/file.h"
#include "platform/os.h"

#define API_REGEX "celix.regex"
#define JSON_DEPTH_MAX 128

// Unique sentinel address per Plugins instance for cx.json.null.
static void *json_null_tag(Plugins *p) {
    return &p->temp_arena;
}

// ---------------------------------------------------------------------------
// cx.json
// ---------------------------------------------------------------------------

static void push_json_val(lua_State *lua, Plugins *p, yyjson_val *val, int depth) {
    if (depth > JSON_DEPTH_MAX) {
        luaL_error(lua, "cx.json.decode: nesting deeper than %d", JSON_DEPTH_MAX);
        return;
    }
    luaL_checkstack(lua, 6, "cx.json.decode: nesting too deep");
    switch (yyjson_get_type(val)) {
    case YYJSON_TYPE_NULL:
        lua_pushlightuserdata(lua, json_null_tag(p));
        return;
    case YYJSON_TYPE_BOOL:
        lua_pushboolean(lua, yyjson_get_bool(val));
        return;
    case YYJSON_TYPE_NUM:
        if (yyjson_is_sint(val)) {
            lua_pushinteger(lua, (lua_Integer)yyjson_get_sint(val));
        } else if (yyjson_is_uint(val)) {
            uint64_t u = yyjson_get_uint(val);
            if (u <= (uint64_t)LUA_MAXINTEGER) {
                lua_pushinteger(lua, (lua_Integer)u);
            } else {
                lua_pushnumber(lua, (lua_Number)u);
            }
        } else {
            lua_pushnumber(lua, (lua_Number)yyjson_get_real(val));
        }
        return;
    case YYJSON_TYPE_STR:
        lua_pushlstring(lua, yyjson_get_str(val), yyjson_get_len(val));
        return;
    case YYJSON_TYPE_ARR: {
        size_t idx = 0, max = 0;
        yyjson_val *item;
        lua_createtable(lua, (int)yyjson_arr_size(val), 0);
        yyjson_arr_foreach(val, idx, max, item) {
            push_json_val(lua, p, item, depth + 1);
            lua_rawseti(lua, -2, (lua_Integer)idx + 1);
        }
        return;
    }
    case YYJSON_TYPE_OBJ: {
        size_t idx = 0, max = 0;
        yyjson_val *key, *item;
        lua_createtable(lua, 0, (int)yyjson_obj_size(val));
        yyjson_obj_foreach(val, idx, max, key, item) {
            lua_pushlstring(lua, yyjson_get_str(key), yyjson_get_len(key));
            push_json_val(lua, p, item, depth + 1);
            lua_rawset(lua, -3);
        }
        return;
    }
    default:
        lua_pushnil(lua);
        return;
    }
}

void api_json_push_str(lua_State *lua, Plugins *p, Str text) {
    Arena *temp = api_temp_arena(lua, p);
    yyjson_alc alc;
    yyjson_read_err read_err = {0};
    yyjson_doc *doc;
    char *copy = arena_push(temp, (usize)text.len + 1, 1);
    if (!copy) {
        arena_reset(temp);
        luaL_error(lua, "cx.json.decode: out of memory");
        return;
    }
    if (text.len > 0) memcpy(copy, text.ptr, (usize)text.len);
    copy[text.len] = '\0';
    alc = lsp_json_alc(temp);
    doc = yyjson_read_opts(copy, (size_t)text.len, 0, &alc, &read_err);
    if (!doc) {
        arena_reset(temp);
        luaL_error(lua, "cx.json.decode: %s (byte %llu)",
                   read_err.msg ? read_err.msg : "invalid JSON",
                   (unsigned long long)read_err.pos);
        return;
    }
    push_json_val(lua, p, yyjson_doc_get_root(doc), 0);
    arena_reset(temp);
}

// cx.json.decode(str)
static int api_json_decode(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    luaL_checkstring(lua, 1);
    api_json_push_str(lua, p, api_str(lua, 1));
    return 1;
}

static yyjson_mut_val *encode_lua_val(lua_State *lua, Plugins *p, yyjson_mut_doc *doc, int idx,
                                      int depth) {
    int type;
    if (depth > JSON_DEPTH_MAX) {
        luaL_error(lua, "cx.json.encode: nesting deeper than %d (cyclic table?)", JSON_DEPTH_MAX);
        return NULL;
    }
    luaL_checkstack(lua, 6, "cx.json.encode: nesting too deep");
    idx = lua_absindex(lua, idx);
    type = lua_type(lua, idx);
    switch (type) {
    case LUA_TNIL:
        return yyjson_mut_null(doc);
    case LUA_TLIGHTUSERDATA:
        if (lua_touserdata(lua, idx) == json_null_tag(p)) return yyjson_mut_null(doc);
        luaL_error(lua, "cx.json.encode: unsupported userdata");
        return NULL;
    case LUA_TBOOLEAN:
        return yyjson_mut_bool(doc, lua_toboolean(lua, idx) != 0);
    case LUA_TNUMBER:
        if (lua_isinteger(lua, idx)) {
            return yyjson_mut_sint(doc, (int64_t)lua_tointeger(lua, idx));
        } else {
            double n = (double)lua_tonumber(lua, idx);
            if (!(n >= -DBL_MAX && n <= DBL_MAX)) {
                luaL_error(lua, "cx.json.encode: NaN and infinity are not valid JSON");
                return NULL;
            }
            return yyjson_mut_real(doc, n);
        }
    case LUA_TSTRING: {
        Str s = api_str(lua, idx);
        return yyjson_mut_strncpy(doc, (const char *)s.ptr, (size_t)s.len);
    }
    case LUA_TTABLE: {
        lua_Integer count = 0, max_int = 0, i;
        bool has_int = false, has_str = false;
        yyjson_mut_val *out;

        lua_pushnil(lua);
        while (lua_next(lua, idx) != 0) {
            int kt = lua_type(lua, -2);
            if (kt == LUA_TNUMBER && lua_isinteger(lua, -2)) {
                lua_Integer k = lua_tointeger(lua, -2);
                if (k < 1) {
                    lua_pop(lua, 2);
                    luaL_error(lua, "cx.json.encode: array index must be >= 1");
                    return NULL;
                }
                has_int = true;
                count++;
                if (k > max_int) max_int = k;
            } else if (kt == LUA_TSTRING) {
                has_str = true;
            } else {
                lua_pop(lua, 2);
                luaL_error(lua, "cx.json.encode: table keys must be strings or integers");
                return NULL;
            }
            lua_pop(lua, 1);
        }
        if (has_int && has_str) {
            luaL_error(lua, "cx.json.encode: table mixes integer and string keys");
            return NULL;
        }
        if (has_int) {
            if (max_int != count) {
                luaL_error(lua, "cx.json.encode: sparse array cannot be encoded as JSON");
                return NULL;
            }
            out = yyjson_mut_arr(doc);
            if (!out) luaL_error(lua, "cx.json.encode: out of memory");
            for (i = 1; i <= count; i++) {
                yyjson_mut_val *v;
                lua_rawgeti(lua, idx, i);
                v = encode_lua_val(lua, p, doc, -1, depth + 1);
                lua_pop(lua, 1);
                if (!yyjson_mut_arr_append(out, v)) {
                    luaL_error(lua, "cx.json.encode: out of memory");
                }
            }
            return out;
        }
        // Empty table or string-keyed table encodes as a JSON object.
        out = yyjson_mut_obj(doc);
        if (!out) luaL_error(lua, "cx.json.encode: out of memory");
        lua_pushnil(lua);
        while (lua_next(lua, idx) != 0) {
            Str k = api_str(lua, -2);
            yyjson_mut_val *jk = yyjson_mut_strncpy(doc, (const char *)k.ptr, (size_t)k.len);
            yyjson_mut_val *jv = encode_lua_val(lua, p, doc, -1, depth + 1);
            lua_pop(lua, 1);
            if (!jk || !yyjson_mut_obj_add(out, jk, jv)) {
                luaL_error(lua, "cx.json.encode: out of memory");
            }
        }
        return out;
    }
    default:
        luaL_error(lua, "cx.json.encode: cannot encode %s", luaL_typename(lua, idx));
        return NULL;
    }
}

void api_json_encode_value(lua_State *lua, Plugins *p, int idx) {
    Arena *temp = api_temp_arena(lua, p);
    yyjson_alc alc = lsp_json_alc(temp);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(&alc);
    yyjson_mut_val *root;
    yyjson_write_err write_err = {0};
    char *json;
    size_t len = 0;

    if (!doc) {
        arena_reset(temp);
        luaL_error(lua, "cx.json.encode: out of memory");
        return;
    }
    root = encode_lua_val(lua, p, doc, idx, 0);
    yyjson_mut_doc_set_root(doc, root);
    json = yyjson_mut_write_opts(doc, 0, &alc, &len, &write_err);
    if (!json) {
        arena_reset(temp);
        luaL_error(lua, "cx.json.encode: %s", write_err.msg ? write_err.msg : "write failed");
        return;
    }
    lua_pushlstring(lua, json, len);
    arena_reset(temp);
}

// cx.json.encode(val)
static int api_json_encode(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    if (lua_gettop(lua) < 1) return luaL_error(lua, "cx.json.encode: expected a value");
    api_json_encode_value(lua, p, 1);
    return 1;
}

// ---------------------------------------------------------------------------
// cx.regex
// ---------------------------------------------------------------------------

static int regex_gc(lua_State *lua) {
    Regex *re = luaL_checkudata(lua, 1, API_REGEX);
    regex_destroy(re);
    memset(re, 0, sizeof *re);
    return 0;
}

// cx.regex.compile(pattern [, opts])
static int api_regex_compile(lua_State *lua) {
    Str pattern;
    u32 flags = 0;
    Regex *re;
    Err err = {0};
    Status st;

    luaL_checkstring(lua, 1);
    pattern = api_str(lua, 1);
    if (!lua_isnoneornil(lua, 2)) {
        luaL_checktype(lua, 2, LUA_TTABLE);
        if (lua_getfield(lua, 2, "caseless") == LUA_TBOOLEAN && lua_toboolean(lua, -1)) {
            flags |= REGEX_CASELESS;
        }
        lua_pop(lua, 1);
        if (lua_getfield(lua, 2, "smart_case") == LUA_TBOOLEAN && lua_toboolean(lua, -1)) {
            flags |= REGEX_SMART_CASE;
        }
        lua_pop(lua, 1);
        if (lua_getfield(lua, 2, "empty_matches") == LUA_TBOOLEAN && lua_toboolean(lua, -1)) {
            flags |= REGEX_EMPTY_MATCHES;
        }
        lua_pop(lua, 1);
    }
    re = lua_newuserdatauv(lua, sizeof(Regex), 0);
    memset(re, 0, sizeof *re);
    luaL_setmetatable(lua, API_REGEX);
    st = regex_compile(pattern, flags, re, &err);
    if (st != CX_OK) {
        return luaL_error(lua, "cx.regex.compile: %s", err.msg[0] ? err.msg : status_name(st));
    }
    return 1;
}

// re:find(text [, from]): returns 1-based inclusive start, end (like string.find) or nil.
static int regex_method_find(lua_State *lua) {
    Regex *re = luaL_checkudata(lua, 1, API_REGEX);
    Str text;
    lua_Integer from_1;
    bool found = false;
    isize m_from = 0, m_to = 0;
    Status st;

    luaL_checkstring(lua, 2);
    text = api_str(lua, 2);
    from_1 = luaL_optinteger(lua, 3, 1);
    if (from_1 < 1) from_1 = 1;
    if (from_1 > text.len + 1) {
        lua_pushnil(lua);
        return 1;
    }
    st = regex_find(re, text, (isize)from_1 - 1, &found, &m_from, &m_to);
    api_must(lua, st);
    if (!found) {
        lua_pushnil(lua);
        return 1;
    }
    lua_pushinteger(lua, (lua_Integer)m_from + 1);
    lua_pushinteger(lua, (lua_Integer)m_to);
    return 2;
}

// re:match(text)
static int regex_method_match(lua_State *lua) {
    Regex *re = luaL_checkudata(lua, 1, API_REGEX);
    Str text;
    bool found = false;
    isize m_from = 0, m_to = 0;

    luaL_checkstring(lua, 2);
    text = api_str(lua, 2);
    api_must(lua, regex_find(re, text, 0, &found, &m_from, &m_to));
    lua_pushboolean(lua, found);
    return 1;
}

// re:find_all(text): returns { { from = s, to = e, text = sub }, ... }
static int regex_method_find_all(lua_State *lua) {
    Regex *re = luaL_checkudata(lua, 1, API_REGEX);
    Str text;
    isize at = 0;
    lua_Integer n = 0;

    luaL_checkstring(lua, 2);
    text = api_str(lua, 2);
    lua_newtable(lua);
    while (at <= text.len) {
        bool found = false;
        isize m_from = 0, m_to = 0;
        api_must(lua, regex_find(re, text, at, &found, &m_from, &m_to));
        if (!found) break;
        lua_createtable(lua, 0, 3);
        lua_pushinteger(lua, (lua_Integer)m_from + 1);
        lua_setfield(lua, -2, "from");
        lua_pushinteger(lua, (lua_Integer)m_to);
        lua_setfield(lua, -2, "to");
        lua_pushlstring(lua, (const char *)text.ptr + m_from, (size_t)(m_to - m_from));
        lua_setfield(lua, -2, "text");
        lua_rawseti(lua, -2, ++n);
        if (m_to > m_from) {
            at = m_to;
        } else {
            // Advance past one UTF-8 character so empty matches always terminate.
            at = m_to < text.len ? m_to + utf8_decode(text, m_to).len : text.len + 1;
        }
    }
    return 1;
}

// cx.regex.escape(literal)
static int api_regex_escape(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp;
    StrBuf buf;
    Str literal, out;
    Status st;

    luaL_checkstring(lua, 1);
    literal = api_str(lua, 1);
    temp = api_temp_arena(lua, p);
    strbuf_init(&buf, temp);
    st = regex_escape(&buf, literal);
    if (st != CX_OK) {
        arena_reset(temp);
        api_must(lua, st);
    }
    out = strbuf_str(&buf);
    lua_pushlstring(lua, (const char *)out.ptr, (size_t)out.len);
    arena_reset(temp);
    return 1;
}

// ---------------------------------------------------------------------------
// cx.fs
// ---------------------------------------------------------------------------

static int push_fs_err(lua_State *lua, Status st, const Err *err) {
    lua_pushnil(lua);
    if (err && err->msg[0]) {
        lua_pushstring(lua, err->msg);
    } else {
        lua_pushstring(lua, status_name(st));
    }
    return 2;
}

// cx.fs.read(path)
static int api_fs_read(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp;
    Str path, out = {0};
    Err err = {0};
    Status st;

    luaL_checkstring(lua, 1);
    path = api_str(lua, 1);
    temp = api_temp_arena(lua, p);
    st = file_read_all(temp, path, MB(16), &out, &err);
    if (st != CX_OK) {
        arena_reset(temp);
        return push_fs_err(lua, st, &err);
    }
    lua_pushlstring(lua, (const char *)out.ptr, (size_t)out.len);
    arena_reset(temp);
    return 1;
}

// cx.fs.write(path, text)
static int api_fs_write(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp;
    Str path, text;
    Err err = {0};
    Status st;

    luaL_checkstring(lua, 1);
    luaL_checkstring(lua, 2);
    path = api_str(lua, 1);
    text = api_str(lua, 2);
    temp = api_temp_arena(lua, p);
    st = file_write_replacing(temp, path, text, &err);
    arena_reset(temp);
    if (st != CX_OK) return push_fs_err(lua, st, &err);
    lua_pushboolean(lua, 1);
    return 1;
}

// cx.fs.stat(path)
static int api_fs_stat(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp;
    Str path;
    FileStat fs = {0};
    Status st;

    luaL_checkstring(lua, 1);
    path = api_str(lua, 1);
    temp = api_temp_arena(lua, p);
    st = file_stat(temp, path, &fs);
    arena_reset(temp);
    if (st != CX_OK) return push_fs_err(lua, st, NULL);
    lua_createtable(lua, 0, 4);
    lua_pushinteger(lua, (lua_Integer)fs.size);
    lua_setfield(lua, -2, "size");
    lua_pushinteger(lua, (lua_Integer)fs.mtime_ns);
    lua_setfield(lua, -2, "mtime_ns");
    lua_pushboolean(lua, fs.writable);
    lua_setfield(lua, -2, "writable");
    lua_pushboolean(lua, fs.is_dir);
    lua_setfield(lua, -2, "is_dir");
    return 1;
}

// cx.fs.exists(path)
static int api_fs_exists(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp;
    Str path;
    bool ok;

    luaL_checkstring(lua, 1);
    path = api_str(lua, 1);
    temp = api_temp_arena(lua, p);
    ok = file_exists(temp, path) || dir_exists(temp, path);
    arena_reset(temp);
    lua_pushboolean(lua, ok);
    return 1;
}

static int compare_dir_entries(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return str_compare(((const DirEntry *)a)->name, ((const DirEntry *)b)->name);
}

// cx.fs.list(dir)
static int api_fs_list(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp;
    Str dir;
    DirList list = {0};
    Err err = {0};
    Status st;
    isize i;

    luaL_checkstring(lua, 1);
    dir = api_str(lua, 1);
    temp = api_temp_arena(lua, p);
    st = dir_read(temp, dir, &list, &err);
    if (st != CX_OK) {
        arena_reset(temp);
        return push_fs_err(lua, st, &err);
    }
    if (list.len > 1) {
        sort_array(list.items, list.len, sizeof list.items[0], compare_dir_entries, NULL);
    }
    lua_createtable(lua, (int)list.len, 0);
    for (i = 0; i < list.len; i++) {
        const DirEntry *e = &list.items[i];
        lua_createtable(lua, 0, 3);
        lua_pushlstring(lua, (const char *)e->name.ptr, (size_t)e->name.len);
        lua_setfield(lua, -2, "name");
        lua_pushboolean(lua, e->is_dir);
        lua_setfield(lua, -2, "is_dir");
        lua_pushboolean(lua, e->is_link);
        lua_setfield(lua, -2, "is_link");
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    arena_reset(temp);
    return 1;
}

// cx.fs.mkdir(path)
static int api_fs_mkdir(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp;
    Str path;
    Status st;

    luaL_checkstring(lua, 1);
    path = api_str(lua, 1);
    temp = api_temp_arena(lua, p);
    st = dir_create_all(temp, path);
    arena_reset(temp);
    if (st != CX_OK) return push_fs_err(lua, st, NULL);
    lua_pushboolean(lua, 1);
    return 1;
}

// cx.fs.remove(path)
static int api_fs_remove(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp;
    Str path;
    Status st;

    luaL_checkstring(lua, 1);
    path = api_str(lua, 1);
    temp = api_temp_arena(lua, p);
    st = dir_exists(temp, path) ? dir_remove(temp, path) : file_remove(temp, path);
    arena_reset(temp);
    if (st != CX_OK) return push_fs_err(lua, st, NULL);
    lua_pushboolean(lua, 1);
    return 1;
}

// cx.fs.cwd()
static int api_fs_cwd(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *temp = api_temp_arena(lua, p);
    Str cwd = {0};
    Status st = os_cwd(temp, &cwd);
    if (st != CX_OK) {
        arena_reset(temp);
        return push_fs_err(lua, st, NULL);
    }
    lua_pushlstring(lua, (const char *)cwd.ptr, (size_t)cwd.len);
    arena_reset(temp);
    return 1;
}

// ---------------------------------------------------------------------------
// cx.registers
// ---------------------------------------------------------------------------

static u32 check_register_name(lua_State *lua, int idx, const char *what) {
    Str name;
    Utf8Decoded d;

    luaL_checkstring(lua, idx);
    name = api_str(lua, idx);
    if (name.len == 0) {
        luaL_error(lua, "%s: register name must be a single character", what);
        return 0;
    }
    d = utf8_decode(name, 0);
    if (!d.valid || d.len != name.len) {
        luaL_error(lua, "%s: register name must be a single character", what);
        return 0;
    }
    return d.codepoint;
}

// cx.registers.get(name)
static int api_registers_get(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    u32 cp = check_register_name(lua, 1, "cx.registers.get");
    const Str *values = NULL;
    isize count = 0, i;

    if (!registers_get(&p->ed->registers, cp, &values, &count)) {
        lua_newtable(lua);
        return 1;
    }
    lua_createtable(lua, (int)count, 0);
    for (i = 0; i < count; i++) {
        lua_pushlstring(lua, (const char *)values[i].ptr, (size_t)values[i].len);
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    return 1;
}

// cx.registers.set(name, values)
static int api_registers_set(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    u32 cp = check_register_name(lua, 1, "cx.registers.set");
    Status st;

    if (lua_type(lua, 2) == LUA_TSTRING) {
        Str v = api_str(lua, 2);
        st = registers_set(&p->ed->registers, cp, &v, 1);
        api_must(lua, st);
        return 0;
    }
    if (lua_type(lua, 2) == LUA_TTABLE) {
        isize count = (isize)lua_rawlen(lua, 2), i;
        Arena *temp = api_temp_arena(lua, p);
        Str *values = ARENA_ARRAY(temp, Str, count > 0 ? count : 1);
        if (!values) {
            arena_reset(temp);
            return luaL_error(lua, "cx.registers.set: out of memory");
        }
        for (i = 0; i < count; i++) {
            if (lua_rawgeti(lua, 2, (lua_Integer)i + 1) != LUA_TSTRING) {
                arena_reset(temp);
                return luaL_error(lua, "cx.registers.set: item %d is a string", (int)i + 1);
            }
            values[i] = api_str(lua, -1);
            lua_pop(lua, 1);
        }
        st = registers_set(&p->ed->registers, cp, values, count);
        arena_reset(temp);
        api_must(lua, st);
        return 0;
    }
    return luaL_error(lua, "cx.registers.set: expected a string or list of strings");
}

// ---------------------------------------------------------------------------
// cx.clipboard
// ---------------------------------------------------------------------------

static ClipboardKind check_clipboard_kind(lua_State *lua, int idx, const char *what) {
    if (lua_isnoneornil(lua, idx)) return CLIPBOARD_SYSTEM;
    luaL_checkstring(lua, idx);
    Str k = api_str(lua, idx);
    if (str_eq(k, S("system"))) return CLIPBOARD_SYSTEM;
    if (str_eq(k, S("primary"))) return CLIPBOARD_PRIMARY;
    luaL_error(lua, "%s: kind must be \"system\" or \"primary\"", what);
    return CLIPBOARD_SYSTEM;
}

// cx.clipboard.get([kind])
static int api_clipboard_get(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    ClipboardKind kind = check_clipboard_kind(lua, 1, "cx.clipboard.get");
    Arena *temp = api_temp_arena(lua, p);
    Str out = {0};
    Err err = {0};
    Status st = clipboard_get(temp, kind, &out, &err);
    if (st != CX_OK) {
        arena_reset(temp);
        return push_fs_err(lua, st, &err);
    }
    lua_pushlstring(lua, (const char *)out.ptr, (size_t)out.len);
    arena_reset(temp);
    return 1;
}

// cx.clipboard.set(text [, kind])
static int api_clipboard_set(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Str text;
    ClipboardKind kind;
    Arena *temp;
    Err err = {0};
    Status st;

    luaL_checkstring(lua, 1);
    text = api_str(lua, 1);
    kind = check_clipboard_kind(lua, 2, "cx.clipboard.set");
    temp = api_temp_arena(lua, p);
    st = clipboard_set(temp, kind, text, &err);
    arena_reset(temp);
    if (st != CX_OK) return push_fs_err(lua, st, &err);
    lua_pushboolean(lua, 1);
    return 1;
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

void api_sys_open(lua_State *lua, Plugins *p) {
    static const luaL_Reg REGEX_METHODS[] = {
        {"find", regex_method_find},
        {"match", regex_method_match},
        {"find_all", regex_method_find_all},
        {NULL, NULL},
    };
    static const luaL_Reg JSON[] = {
        {"decode", api_json_decode}, {"encode", api_json_encode}, {NULL, NULL}};
    static const luaL_Reg REGEX[] = {
        {"compile", api_regex_compile}, {"escape", api_regex_escape}, {NULL, NULL}};
    static const luaL_Reg FS[] = {
        {"read", api_fs_read},     {"write", api_fs_write}, {"stat", api_fs_stat},
        {"exists", api_fs_exists}, {"list", api_fs_list},   {"mkdir", api_fs_mkdir},
        {"remove", api_fs_remove}, {"cwd", api_fs_cwd},     {NULL, NULL}};
    static const luaL_Reg REGISTERS[] = {
        {"get", api_registers_get}, {"set", api_registers_set}, {NULL, NULL}};
    static const luaL_Reg CLIPBOARD[] = {
        {"get", api_clipboard_get}, {"set", api_clipboard_set}, {NULL, NULL}};
    static const struct {
        const char *name;
        const luaL_Reg *functions;
    } TABLES[] = {
        {"json", JSON},         {"regex", REGEX},         {"fs", FS},
        {"registers", REGISTERS}, {"clipboard", CLIPBOARD},
    };
    usize i;

    luaL_newmetatable(lua, API_REGEX);
    luaL_newlibtable(lua, REGEX_METHODS);
    luaL_setfuncs(lua, REGEX_METHODS, 0);
    lua_setfield(lua, -2, "__index");
    lua_pushcfunction(lua, regex_gc);
    lua_setfield(lua, -2, "__gc");
    lua_pop(lua, 1);

    for (i = 0; i < ARRAY_COUNT(TABLES); i++) {
        lua_newtable(lua);
        lua_pushlightuserdata(lua, p);
        luaL_setfuncs(lua, TABLES[i].functions, 1);
        if (i == 0) {
            lua_pushlightuserdata(lua, json_null_tag(p));
            lua_setfield(lua, -2, "null");
        }
        lua_setfield(lua, -2, TABLES[i].name);
    }
}
