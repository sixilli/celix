// Syntax tree inspection and ad-hoc tree-sitter queries for plugins:
// buf:syntax_node, buf:syntax_query, and the celix.syntax_node handle.
#include "plugin/api_internal.h"

#include <lauxlib.h>
#include <limits.h>
#include <lua.h>
#include <stdio.h>

#include "core/num.h"
#include "core/str.h"
#include "core/text.h"
#include "syntax/syntax.h"

#define API_BUFFER "celix.buffer"
#define API_SYNTAX_NODE "celix.syntax_node"

typedef struct LuaSyntaxNode {
    i32 buf_id;
    isize from;
    isize to;
    u32 depth;
    bool named;
    bool has_error;
    bool is_missing;
    char type[128];
} LuaSyntaxNode;

static void ensure_syntax(Plugins *p, Buffer *b) {
    ArenaMark mark = arena_mark(p->ed->scratch);
    Err err = {0};
    // Best-effort refresh: a missing or slow grammar leaves syntax.tree NULL,
    // which callers surface as nil or an empty capture list.
    Status ignored = editor_update_syntax(p->ed, &b->doc, &err);
    (void)ignored;
    arena_rewind(mark);
}

static Buffer *check_node_buffer(lua_State *lua, const Plugins *p, const LuaSyntaxNode *node) {
    Buffer *b = editor_buffer_by_id(p->ed, node->buf_id);
    if (!b) api_error(lua, "buffer %d is closed", (int)node->buf_id);
    return b;
}

static bool opt_bool(lua_State *lua, int at, bool fallback) {
    if (lua_isnoneornil(lua, at)) return fallback;
    luaL_checktype(lua, at, LUA_TBOOLEAN);
    return lua_toboolean(lua, at) != 0;
}

static void push_syntax_node(lua_State *lua, i32 buf_id, const SyntaxNodeInfo *info) {
    LuaSyntaxNode *u = lua_newuserdatauv(lua, sizeof(LuaSyntaxNode), 0);
    *u = (LuaSyntaxNode){0};
    u->buf_id = buf_id;
    u->from = info->from;
    u->to = info->to;
    u->depth = info->depth;
    u->named = info->named;
    u->has_error = info->has_error;
    u->is_missing = info->is_missing;
    snprintf(u->type, sizeof u->type, "%s", info->type ? info->type : "");
    luaL_setmetatable(lua, API_SYNTAX_NODE);
}

// ---------------------------------------------------------------------------
// Syntax node methods and metamethods
// ---------------------------------------------------------------------------

// node:text()
static int node_text(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const LuaSyntaxNode *u = luaL_checkudata(lua, 1, API_SYNTAX_NODE);
    const Buffer *b = check_node_buffer(lua, p, u);
    isize from = num_clamp(u->from, 0, b->doc.text.len);
    isize to = num_clamp(u->to, from, b->doc.text.len);
    api_push_text(lua, b->doc.text, from, to);
    return 1;
}

static int node_step(lua_State *lua, SyntaxStep step) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const LuaSyntaxNode *u = luaL_checkudata(lua, 1, API_SYNTAX_NODE);
    bool named = opt_bool(lua, 2, true);
    Buffer *b = check_node_buffer(lua, p, u);
    SyntaxNodeInfo info = {0};

    ensure_syntax(p, b);
    if (!syntax_node_step_info(&b->doc.syntax, step, u->from, u->to, u->depth, named, &info)) {
        lua_pushnil(lua);
        return 1;
    }
    push_syntax_node(lua, b->id, &info);
    return 1;
}

// node:parent([named])
static int node_parent(lua_State *lua) {
    return node_step(lua, SYNTAX_PARENT);
}

// node:next_sibling([named])
static int node_next_sibling(lua_State *lua) {
    return node_step(lua, SYNTAX_NEXT_SIBLING);
}

// node:prev_sibling([named])
static int node_prev_sibling(lua_State *lua) {
    return node_step(lua, SYNTAX_PREV_SIBLING);
}

// node:children([named])
static int node_children(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const LuaSyntaxNode *u = luaL_checkudata(lua, 1, API_SYNTAX_NODE);
    bool named = opt_bool(lua, 2, true);
    Buffer *b = check_node_buffer(lua, p, u);
    Arena *temp;
    ArenaMark mark;
    SyntaxNodeInfo *items = NULL;
    isize count = 0, i;
    Status st;

    ensure_syntax(p, b);
    temp = api_temp_arena(lua, p);
    mark = arena_mark(temp);
    st = syntax_node_children_info(&b->doc.syntax, temp, u->from, u->to, u->depth, named, &items,
                                   &count);
    if (st != CX_OK) {
        arena_rewind(mark);
        api_must(lua, st);
    }
    lua_createtable(lua, (int)num_min(count, INT_MAX), 0);
    for (i = 0; i < count; i++) {
        push_syntax_node(lua, b->id, &items[i]);
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    arena_rewind(mark);
    return 1;
}

static int node_index(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const LuaSyntaxNode *u = luaL_checkudata(lua, 1, API_SYNTAX_NODE);
    Str key;

    if (lua_type(lua, 2) != LUA_TSTRING) {
        lua_pushnil(lua);
        return 1;
    }
    key = api_str(lua, 2);
    if (str_eq(key, S("type"))) {
        lua_pushstring(lua, u->type);
        return 1;
    }
    if (str_eq(key, S("named"))) {
        lua_pushboolean(lua, u->named);
        return 1;
    }
    if (str_eq(key, S("has_error"))) {
        lua_pushboolean(lua, u->has_error);
        return 1;
    }
    if (str_eq(key, S("missing"))) {
        lua_pushboolean(lua, u->is_missing);
        return 1;
    }
    if (str_eq(key, S("from"))) {
        const Buffer *b = check_node_buffer(lua, p, u);
        api_push_position(lua, b->doc.text, num_clamp(u->from, 0, b->doc.text.len));
        return 1;
    }
    if (str_eq(key, S("to"))) {
        const Buffer *b = check_node_buffer(lua, p, u);
        api_push_position(lua, b->doc.text, num_clamp(u->to, 0, b->doc.text.len));
        return 1;
    }
    lua_pushvalue(lua, 2);
    lua_rawget(lua, lua_upvalueindex(2));
    return 1;
}

static int node_equal(lua_State *lua) {
    const LuaSyntaxNode *a = luaL_testudata(lua, 1, API_SYNTAX_NODE);
    const LuaSyntaxNode *b = luaL_testudata(lua, 2, API_SYNTAX_NODE);
    lua_pushboolean(lua, a && b && a->buf_id == b->buf_id && a->from == b->from && a->to == b->to &&
                             a->depth == b->depth && a->named == b->named);
    return 1;
}

static int node_tostring(lua_State *lua) {
    const LuaSyntaxNode *u = luaL_checkudata(lua, 1, API_SYNTAX_NODE);
    lua_pushfstring(lua, "syntax_node(%s, %d..%d)", u->type, (int)u->from, (int)u->to);
    return 1;
}

// ---------------------------------------------------------------------------
// Buffer methods
// ---------------------------------------------------------------------------

// buf:syntax_node(pos [, opts])
// opts = { to = { line, col }, named = bool }
static int buffer_syntax_node(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = api_check_buffer(lua, p, 1);
    Rope text = b->doc.text;
    isize from = api_check_position(lua, text, 2, "syntax_node: pos");
    isize to = from;
    bool named = true;
    SyntaxNodeInfo info = {0};

    if (!lua_isnoneornil(lua, 3)) {
        luaL_checktype(lua, 3, LUA_TTABLE);
        if (lua_getfield(lua, 3, "to") != LUA_TNIL) {
            to = api_check_position(lua, text, -1, "syntax_node: to");
            if (to < from) {
                lua_pop(lua, 1);
                return luaL_error(lua, "syntax_node: to is before pos");
            }
        }
        lua_pop(lua, 1);
        if (lua_getfield(lua, 3, "named") != LUA_TNIL) {
            if (lua_type(lua, -1) != LUA_TBOOLEAN) {
                lua_pop(lua, 1);
                return luaL_error(lua, "syntax_node: named must be a boolean");
            }
            named = lua_toboolean(lua, -1) != 0;
        }
        lua_pop(lua, 1);
    }
    ensure_syntax(p, b);
    if (!syntax_node_at(&b->doc.syntax, from, to, named, &info)) {
        lua_pushnil(lua);
        return 1;
    }
    push_syntax_node(lua, b->id, &info);
    return 1;
}

// buf:syntax_query(query_scm [, first_line [, last_line]])
static int buffer_syntax_query(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = api_check_buffer(lua, p, 1);
    Rope text = b->doc.text;
    isize lines = rope_line_count(text);
    Str query_scm;
    lua_Integer first, last;
    isize from_byte = 0, to_byte = 0, count = 0, i;
    SyntaxCapture *captures = NULL;
    Arena *temp;
    ArenaMark mark;
    Err err = {0};
    Status st;

    luaL_checkstring(lua, 2);
    query_scm = api_str(lua, 2);
    first = luaL_optinteger(lua, 3, 1);
    last = luaL_optinteger(lua, 4, (lua_Integer)lines);
    luaL_argcheck(lua, first >= 1 && first <= lines, 3, "not a line of the text");
    luaL_argcheck(lua, last >= 1, 4, "not a line of the text");
    if (last > lines) last = lines;
    if (first <= last) {
        from_byte = rope_line_to_byte(text, (isize)first - 1);
        to_byte = last < lines ? rope_line_to_byte(text, (isize)last) : text.len;
    }

    ensure_syntax(p, b);
    temp = api_temp_arena(lua, p);
    mark = arena_mark(temp);
    st = syntax_query_range(&b->doc.syntax, temp, p->ed->scratch, text, query_scm, from_byte,
                            to_byte, &captures, &count, &err);
    if (st != CX_OK) {
        arena_rewind(mark);
        return luaL_error(lua, "syntax_query: %s", err.msg[0] ? err.msg : status_name(st));
    }

    lua_createtable(lua, (int)num_min(count, INT_MAX), 0);
    for (i = 0; i < count; i++) {
        const SyntaxCapture *c = &captures[i];
        isize c_from = num_clamp(c->from, 0, text.len);
        isize c_to = num_clamp(c->to, c_from, text.len);
        lua_createtable(lua, 0, 6);
        lua_pushlstring(lua, (const char *)c->capture.ptr, (size_t)c->capture.len);
        lua_setfield(lua, -2, "capture");
        lua_pushstring(lua, c->type ? c->type : "");
        lua_setfield(lua, -2, "type");
        api_push_position(lua, text, c_from);
        lua_setfield(lua, -2, "from");
        api_push_position(lua, text, c_to);
        lua_setfield(lua, -2, "to");
        api_push_text(lua, text, c_from, c_to);
        lua_setfield(lua, -2, "text");
        lua_pushinteger(lua, (lua_Integer)c->pattern + 1);
        lua_setfield(lua, -2, "pattern");
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    arena_rewind(mark);
    return 1;
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

void api_syntax_open(lua_State *lua, Plugins *p) {
    static const luaL_Reg NODE_METHODS[] = {
        {"text", node_text},
        {"parent", node_parent},
        {"children", node_children},
        {"next_sibling", node_next_sibling},
        {"prev_sibling", node_prev_sibling},
        {NULL, NULL},
    };
    static const luaL_Reg BUFFER_METHODS[] = {
        {"syntax_node", buffer_syntax_node},
        {"syntax_query", buffer_syntax_query},
        {NULL, NULL},
    };

    luaL_newmetatable(lua, API_SYNTAX_NODE);
    lua_pushlightuserdata(lua, p);
    luaL_newlibtable(lua, NODE_METHODS);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, NODE_METHODS, 1);
    lua_pushcclosure(lua, node_index, 2);
    lua_setfield(lua, -2, "__index");
    lua_pushcfunction(lua, node_equal);
    lua_setfield(lua, -2, "__eq");
    lua_pushcfunction(lua, node_tostring);
    lua_setfield(lua, -2, "__tostring");
    lua_pop(lua, 1);

    if (luaL_getmetatable(lua, API_BUFFER) == LUA_TTABLE) {
        if (lua_getfield(lua, -1, "__index") == LUA_TTABLE) {
            lua_pushlightuserdata(lua, p);
            luaL_setfuncs(lua, BUFFER_METHODS, 1);
        }
        lua_pop(lua, 1);
    }
    lua_pop(lua, 1);
}
