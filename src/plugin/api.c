#include "plugin/api_internal.h"

#include <lauxlib.h>
#include <lua.h>
#include <stdarg.h>

#include "core/array.h"
#include "core/decoration.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/text.h"
#include "editor/command.h"
#include "editor/segments.h"
#include "editor/theme.h"

// The name of the buffers' metatable in Lua's registry.
#define API_BUFFER "celix.buffer"

_Noreturn void api_error(lua_State *lua, const char *fmt, ...) {
    va_list ap;
    luaL_where(lua, 1);
    va_start(ap, fmt);
    lua_pushvfstring(lua, fmt, ap);
    va_end(ap);
    lua_concat(lua, 2);
    lua_error(lua);
    assert_fail_("lua_error returned", __FILE__, __LINE__);
}

void api_must(lua_State *lua, Status st) {
    if (st != CX_OK) api_error(lua, "celix: %s", status_name(st));
}

const char *api_begin_call(const Plugins *p, const char *what) {
    const char *prev;
    if (!p->interp.call) return NULL;
    prev = p->interp.call->api_call;
    p->interp.call->api_call = what;
    return prev;
}

void api_end_call(const Plugins *p, const char *prev) {
    if (p->interp.call && !p->interp.call->stopped) {
        p->interp.call->api_call = prev;
    }
}

Str api_str(lua_State *lua, int at) {
    size_t len = 0;
    const char *text = lua_tolstring(lua, at, &len);
    return (Str){(const u8 *)text, (isize)len};
}

Plugin *api_caller(lua_State *lua, const Plugins *p, const char *what) {
    Plugin *plugin = p->interp.call ? p->interp.call->owner : NULL;
    if (!plugin) {
        api_error(lua, "%s: only a plugin's code may call it: call it from an entry's setup "
                       "function",
                  what);
    }
    return plugin;
}

void api_push_buffer(lua_State *lua, i32 id) {
    i32 *handle = lua_newuserdatauv(lua, sizeof(i32), 0);
    *handle = id;
    luaL_setmetatable(lua, API_BUFFER);
}

bool api_test_buffer(lua_State *lua, int at, i32 *out_id) {
    const i32 *handle = luaL_testudata(lua, at, API_BUFFER);
    if (!handle) return false;
    *out_id = *handle;
    return true;
}

// The id the handle at stack index 1 holds.
static i32 handle_id(lua_State *lua) {
    const i32 *handle = luaL_checkudata(lua, 1, API_BUFFER);
    return *handle;
}

Buffer *api_check_buffer(lua_State *lua, const Plugins *p, int at) {
    const i32 *handle = luaL_checkudata(lua, at, API_BUFFER);
    Buffer *b = editor_buffer_by_id(p->ed, *handle);
    if (!b) api_error(lua, "buffer %d is closed", (int)*handle);
    return b;
}

// The buffer of the handle at stack index 1, which a method was called on;
// an error if it is closed.
static Buffer *check_buffer(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    return api_check_buffer(lua, p, 1);
}

// The place in `text` of the position at stack index `at`, as the header
// says; an error, naming `what`, for anything else.
static isize check_position(lua_State *lua, Rope text, int at, const char *what) {
    lua_Integer line = 0, column = 0;
    isize start, end, place;
    int line_ok = 0, column_ok = 0;

    at = lua_absindex(lua, at);
    if (lua_type(lua, at) == LUA_TTABLE) {
        lua_rawgeti(lua, at, 1);
        lua_rawgeti(lua, at, 2);
        line = lua_tointegerx(lua, -2, &line_ok);
        column = lua_tointegerx(lua, -1, &column_ok);
        lua_pop(lua, 2);
    }
    if (!line_ok || !column_ok) {
        api_error(lua, "%s is a position: { line, column }", what);
    }
    if (line < 1 || line > rope_line_count(text)) {
        api_error(lua, "%s: line %d is not in the text (1 to %d)", what, (int)line,
                  (int)rope_line_count(text));
    }
    start = rope_line_to_byte(text, (isize)line - 1);
    end = text_line_end(text, start);
    if (column < 1 || column > end - start + 1) {
        api_error(lua, "%s: column %d is not in line %d (1 to %d)", what, (int)column, (int)line,
                  (int)(end - start + 1));
    }
    place = start + (isize)column - 1;
    if (place < end && (rope_byte_at(text, place) & 0xC0U) == 0x80U) {
        api_error(lua, "%s: column %d of line %d is inside a character", what, (int)column,
                  (int)line);
    }
    return place;
}

isize api_check_position(lua_State *lua, Rope text, int at, const char *what) {
    return check_position(lua, text, at, what);
}

void api_push_position(lua_State *lua, Rope text, isize at) {
    isize line = rope_byte_to_line(text, at);
    lua_createtable(lua, 2, 0);
    lua_pushinteger(lua, (lua_Integer)line + 1);
    lua_rawseti(lua, -2, 1);
    lua_pushinteger(lua, (lua_Integer)(at - rope_line_to_byte(text, line)) + 1);
    lua_rawseti(lua, -2, 2);
}

Arena *api_temp_arena(lua_State *lua, Plugins *p) {
    if (!p->temp_arena.base) api_must(lua, arena_init(&p->temp_arena, MB(32)));
    return &p->temp_arena;
}

// Pushes the bytes [from, to) of `text` as one string, built in Lua's memory
// straight from the rope's chunks.
static void push_text(lua_State *lua, Rope text, isize from, isize to) {
    luaL_Buffer buf;
    luaL_buffinit(lua, &buf);
    while (from < to) {
        isize chunk_start, skip, take;
        Str chunk = rope_chunk_at(text, from, &chunk_start);
        skip = from - chunk_start;
        take = chunk.len - skip < to - from ? chunk.len - skip : to - from;
        luaL_addlstring(&buf, (const char *)chunk.ptr + skip, (size_t)take);
        from += take;
    }
    luaL_pushresult(&buf);
}

void api_push_text(lua_State *lua, Rope text, isize from, isize to) {
    push_text(lua, text, from, to);
}

// The optional string field `key` of the table at `at`, copied into `temp`
// while on the Lua stack so a transient string from `__index` cannot be
// collected while `*out` is held; empty if absent. Rewinds `tmark` and raises
// an error naming `what` if it is something else.
static void opt_string_field(lua_State *lua, Arena *temp, ArenaMark tmark, int at, const char *key,
                             const char *what, Str *out) {
    int type = lua_getfield(lua, at, key);
    Status st = CX_OK;
    *out = (Str){0};
    if (type == LUA_TSTRING) st = str_copy(temp, api_str(lua, -1), out);
    lua_pop(lua, 1);
    if (type != LUA_TSTRING && type != LUA_TNIL) {
        arena_rewind(tmark);
        api_error(lua, "%s: %s is a string", what, key);
    }
    if (st != CX_OK) {
        arena_rewind(tmark);
        api_must(lua, st);
    }
}

// ---------------------------------------------------------------------------
// Buffers
// ---------------------------------------------------------------------------

// buf:id()
static int buffer_id(lua_State *lua) {
    lua_pushinteger(lua, handle_id(lua));
    return 1;
}

// buf:valid()
static int buffer_valid(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    lua_pushboolean(lua, editor_buffer_by_id(p->ed, handle_id(lua)) != NULL);
    return 1;
}

static int buffer_equal(lua_State *lua) {
    const i32 *a = luaL_testudata(lua, 1, API_BUFFER), *b = luaL_testudata(lua, 2, API_BUFFER);
    lua_pushboolean(lua, a && b && *a == *b);
    return 1;
}

static int buffer_name(lua_State *lua) {
    lua_pushfstring(lua, "buffer %d", (int)handle_id(lua));
    return 1;
}

// buf:path(): nil for a buffer with no file
static int buffer_path(lua_State *lua) {
    const Buffer *b = check_buffer(lua);
    if (b->doc.path.len == 0) {
        lua_pushnil(lua);
    } else {
        lua_pushlstring(lua, (const char *)b->doc.path.ptr, (size_t)b->doc.path.len);
    }
    return 1;
}

// buf:language(): nil until one is known
static int buffer_language(lua_State *lua) {
    const Buffer *b = check_buffer(lua);
    if (b->doc.syntax.language) {
        lua_pushstring(lua, b->doc.syntax.language->name);
    } else {
        lua_pushnil(lua);
    }
    return 1;
}

// buf:line_count()
static int buffer_line_count(lua_State *lua) {
    const Buffer *b = check_buffer(lua);
    lua_pushinteger(lua, (lua_Integer)rope_line_count(b->doc.text));
    return 1;
}

// buf:text()
static int buffer_text(lua_State *lua) {
    const Buffer *b = check_buffer(lua);
    push_text(lua, b->doc.text, 0, b->doc.text.len);
    return 1;
}

// buf:lines(first [, last]): the lines from `first` to `last` (default
// `first`), without their line breaks; `last` past the end is the end.
static int buffer_lines(lua_State *lua) {
    const Buffer *b = check_buffer(lua);
    Rope text = b->doc.text;
    isize count = rope_line_count(text);
    lua_Integer first = luaL_checkinteger(lua, 2), last = luaL_optinteger(lua, 3, first), i;

    luaL_argcheck(lua, first >= 1 && first <= count, 2, "not a line of the text");
    if (last > count) last = count;
    lua_createtable(lua, last >= first ? (int)(last - first + 1) : 0, 0);
    for (i = first; i <= last; i++) {
        isize start = rope_line_to_byte(text, (isize)i - 1);
        push_text(lua, text, start, text_line_end(text, start));
        lua_rawseti(lua, -2, i - first + 1);
    }
    return 1;
}

// buf:selections(): { { anchor = pos, head = pos }, ..., primary = n }
static int buffer_selections(lua_State *lua) {
    const Buffer *b = check_buffer(lua);
    const Selection *s = &b->doc.selection;
    isize i;

    lua_createtable(lua, (int)s->len, 1);
    for (i = 0; i < s->len; i++) {
        lua_createtable(lua, 0, 2);
        api_push_position(lua, b->doc.text, s->items[i].anchor);
        lua_setfield(lua, -2, "anchor");
        api_push_position(lua, b->doc.text, s->items[i].head);
        lua_setfield(lua, -2, "head");
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    lua_pushinteger(lua, (lua_Integer)s->primary + 1);
    lua_setfield(lua, -2, "primary");
    return 1;
}

// buf:set_selections({ { anchor = pos [, head = pos] }, ..., primary = n })
static int buffer_set_selections(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = check_buffer(lua);
    Rope text = b->doc.text;
    Arena *scratch = p->ed->scratch;
    ArenaMark mark;
    Selection next;
    Range *ranges;
    lua_Integer primary = 1;
    isize count, i;
    int ok = 1;
    Status st;

    luaL_checktype(lua, 2, LUA_TTABLE);
    count = (isize)lua_rawlen(lua, 2);
    luaL_argcheck(lua, count > 0, 2, "a list of one selection or more");
    if (lua_getfield(lua, 2, "primary") != LUA_TNIL) primary = lua_tointegerx(lua, -1, &ok);
    luaL_argcheck(lua, ok && primary >= 1 && primary <= count, 2, "primary is the place of one");
    ranges = lua_newuserdatauv(lua, sizeof(Range) * (usize)count, 0);
    for (i = 0; i < count; i++) {
        isize anchor;
        if (lua_rawgeti(lua, 2, (lua_Integer)i + 1) != LUA_TTABLE) {
            return luaL_error(lua, "set_selections: item %d is { anchor = pos, head = pos }",
                              (int)i + 1);
        }
        lua_getfield(lua, -1, "anchor");
        anchor = check_position(lua, text, -1, "set_selections: anchor");
        ranges[i] = range_point(anchor);
        if (lua_getfield(lua, -2, "head") != LUA_TNIL) {
            ranges[i].head = check_position(lua, text, -1, "set_selections: head");
        }
        lua_pop(lua, 3);
    }
    mark = arena_mark(scratch);
    st = selection_from_ranges(scratch, ranges, count, (isize)primary - 1, &next);
    if (st == CX_OK) st = document_set_selection(&b->doc, &next);
    arena_rewind(mark);
    api_must(lua, st);
    return 0;
}

static int by_from(const void *a, const void *b, void *ctx) {
    isize x = ((const TextEdit *)a)->from, y = ((const TextEdit *)b)->from;
    (void)ctx;
    return x < y ? -1 : x > y;
}

// buf:edit({ { from = pos [, to = pos] [, text = "..."] }, ... }): every
// replacement at once, in any order, as one undo step. `to` defaults to
// `from` (an insertion), `text` to "" (a deletion).
static int buffer_edit(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = check_buffer(lua);
    Document *d = &b->doc;
    Arena *scratch = p->ed->scratch;
    Arena *temp;
    ArenaMark mark, tmark;
    Transaction t = {0};
    TextEdit *edits;
    isize count, i;
    Status st;

    luaL_checktype(lua, 2, LUA_TTABLE);
    count = (isize)lua_rawlen(lua, 2);
    if (count == 0) return 0;
    edits = lua_newuserdatauv(lua, sizeof(TextEdit) * (usize)count, 0);
    temp = api_temp_arena(lua, p);
    tmark = arena_mark(temp);
    for (i = 0; i < count; i++) {
        if (lua_rawgeti(lua, 2, (lua_Integer)i + 1) != LUA_TTABLE) {
            arena_rewind(tmark);
            return luaL_error(lua, "edit: item %d is { from = pos, to = pos, text = \"...\" }",
                              (int)i + 1);
        }
        lua_getfield(lua, -1, "from");
        edits[i].from = check_position(lua, d->text, -1, "edit: from");
        edits[i].to = edits[i].from;
        if (lua_getfield(lua, -2, "to") != LUA_TNIL) {
            edits[i].to = check_position(lua, d->text, -1, "edit: to");
        }
        if (edits[i].to < edits[i].from) {
            arena_rewind(tmark);
            return luaL_error(lua, "edit: item %d ends before it begins", (int)i + 1);
        }
        opt_string_field(lua, temp, tmark, -3, "text", "edit", &edits[i].text);
        lua_pop(lua, 3);
    }
    sort_array(edits, count, sizeof(TextEdit), by_from, NULL);

    mark = arena_mark(scratch);
    st = document_commit(d, p->ed->now_ms);
    if (st == CX_OK) st = changeset_from_edits(scratch, d->text.len, edits, count, &t.changes);
    if (st == CX_OK) st = document_apply(d, &t);
    if (st == CX_OK) st = document_commit(d, p->ed->now_ms);
    arena_rewind(mark);
    arena_rewind(tmark);
    if (st == CX_ERR_INVALID_ARG) return luaL_error(lua, "edit: two edits overlap");
    if (st == CX_ERR_READ_ONLY) return luaL_error(lua, "edit: the buffer is read-only");
    if (st == CX_ERR_BUSY) return luaL_error(lua, "edit: the buffer is still being read");
    api_must(lua, st);
    return 0;
}

// The namespace at stack index `at`, which must be one of the running
// plugin's.
static i32 check_namespace(lua_State *lua, const Plugins *p, int at, const char *what) {
    const Plugin *plugin = api_caller(lua, p, what);
    lua_Integer ns = luaL_checkinteger(lua, at);
    isize i;
    for (i = 0; i < p->namespaces.len; i++) {
        const PluginNamespace *n = &p->namespaces.items[i];
        if (n->ns != ns) continue;
        if (n->plugin != plugin) {
            api_error(lua, "%s: namespace %d is plugin %s's", what, (int)ns, n->plugin->name);
        }
        return n->ns;
    }
    api_error(lua, "%s: %d is not a namespace (cx.marks.namespace)", what, (int)ns);
}

// buf:mark(ns, spec), the spec one of:
//   { line = n, sign = "x" }        a sign in the gutter of the line
//   { line = n, eol_text = "..." }  text after the end of the line
//   { at = pos, overlay = "..." }   text over the characters from `at` on
//   { from = pos, to = pos }        the text between drawn in `style`
// each with `style` (a theme's name for source text, "comment"),
// `priority` (an integer, default 0) and `drop_deleted` (a boolean: the mark
// goes when all of its text is deleted).
static int buffer_mark(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = check_buffer(lua);
    Rope text = b->doc.text;
    Arena *temp;
    ArenaMark tmark;
    Decoration mark = {0};
    Str style, sign, eol, overlay;
    lua_Integer priority = 0;
    int ok = 1;
    Status st;

    mark.ns = check_namespace(lua, p, 2, "mark");
    luaL_checktype(lua, 3, LUA_TTABLE);
    temp = api_temp_arena(lua, p);
    tmark = arena_mark(temp);
    opt_string_field(lua, temp, tmark, 3, "style", "mark", &style);
    opt_string_field(lua, temp, tmark, 3, "sign", "mark", &sign);
    opt_string_field(lua, temp, tmark, 3, "eol_text", "mark", &eol);
    opt_string_field(lua, temp, tmark, 3, "overlay", "mark", &overlay);
    if (lua_getfield(lua, 3, "priority") != LUA_TNIL) priority = lua_tointegerx(lua, -1, &ok);
    if (!ok || priority < INT16_MIN || priority > INT16_MAX) {
        arena_rewind(tmark);
        return luaL_error(lua, "mark: priority is an integer from %d to %d", INT16_MIN, INT16_MAX);
    }
    mark.priority = (i16)priority;
    mark.drop_deleted =
        lua_getfield(lua, 3, "drop_deleted") == LUA_TBOOLEAN && lua_toboolean(lua, -1);
    mark.style = style.len > 0 ? theme_scope_for(&p->ed->theme, style) : 0;
    if (sign.len > 0 || eol.len > 0) {
        lua_Integer line = 0;
        if (lua_getfield(lua, 3, "line") != LUA_TNIL) line = lua_tointegerx(lua, -1, &ok);
        if (!ok || line < 1 || line > rope_line_count(text)) {
            arena_rewind(tmark);
            return luaL_error(lua, "mark: line is a line of the text (1 to %d)",
                              (int)rope_line_count(text));
        }
        mark.kind = sign.len > 0 ? DECORATION_SIGN : DECORATION_EOL;
        mark.text = sign.len > 0 ? sign : eol;
        mark.from = mark.to = rope_line_to_byte(text, (isize)line - 1);
    } else if (overlay.len > 0) {
        lua_getfield(lua, 3, "at");
        mark.kind = DECORATION_OVERLAY;
        mark.text = overlay;
        mark.from = mark.to = check_position(lua, text, -1, "mark: at");
    } else {
        if (style.len == 0) {
            arena_rewind(tmark);
            return luaL_error(lua, "mark: give sign, eol_text or overlay, or a style for a range");
        }
        lua_getfield(lua, 3, "from");
        lua_getfield(lua, 3, "to");
        mark.kind = DECORATION_STYLE;
        mark.from = check_position(lua, text, -2, "mark: from");
        mark.to = check_position(lua, text, -1, "mark: to");
        if (mark.to < mark.from) {
            arena_rewind(tmark);
            return luaL_error(lua, "mark: it ends before it begins");
        }
    }
    st = decoration_add(&b->doc.decorations, &mark, text.len);
    arena_rewind(tmark);
    if (st == CX_ERR_INVALID_ARG) return luaL_error(lua, "mark: its text has nothing to draw");
    api_must(lua, st);
    return 0;
}

// buf:clear(ns): every mark of the namespace in this buffer
static int buffer_clear(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = check_buffer(lua);
    decoration_clear(&b->doc.decorations, check_namespace(lua, p, 2, "clear"));
    return 0;
}

// Sets the status segment named at stack index `at`, of the running plugin,
// to the text after it in the style after that (optional): for `b`, or for
// the whole editor if `b` is NULL. Registers the segment the first time.
static int set_segment(lua_State *lua, Plugins *p, const Buffer *b, int at, const char *what) {
    const Plugin *plugin = api_caller(lua, p, what);
    PluginSegment *found = NULL, made;
    Str name, text, style = {0};
    char *copy;
    isize i;
    Status st;

    luaL_checkstring(lua, at);
    luaL_checkstring(lua, at + 1);
    name = api_str(lua, at);
    text = api_str(lua, at + 1);
    if (!lua_isnoneornil(lua, at + 2)) {
        luaL_checkstring(lua, at + 2);
        style = api_str(lua, at + 2);
    }
    for (i = 0; i < p->segments.len && !found; i++) {
        if (str_eq(str_from_cstr(p->segments.items[i].name), name)) found = &p->segments.items[i];
    }
    if (found && found->plugin != plugin) {
        return luaL_error(lua, "%s: segment %s is plugin %s's", what, found->name,
                          found->plugin->name);
    }
    if (found && found->per_buffer != (b != NULL)) {
        return luaL_error(lua, "%s: segment %s is set %s", what, found->name,
                          found->per_buffer ? "for each buffer (buf:status)"
                                            : "for the whole editor (cx.status.set)");
    }
    if (!found) {
        st = segments_register(p->ed, name, b != NULL);
        if (st == CX_ERR_INVALID_ARG) {
            return luaL_error(lua, "%s: '%s' is not a segment's name: up to %d of a-z 0-9 . - _, "
                                   "the first a letter", what, lua_tostring(lua, at),
                              SEGMENTS_NAME_MAX);
        }
        if (st == CX_ERR_EXISTS) {
            return luaL_error(lua, "%s: segment %s is someone else's", what, lua_tostring(lua, at));
        }
        if (st == CX_ERR_OVERFLOW) {
            return luaL_error(lua, "%s: there are %d segments already", what, SEGMENTS_MAX);
        }
        api_must(lua, st);
        api_must(lua, str_to_cstr(p->perm, name, &copy));
        made = (PluginSegment){plugin, copy, b != NULL};
        api_must(lua, ARRAY_PUSH(p->perm, &p->segments, &made));
    }
    st = segments_set(p->ed, name, b, text, style);
    if (st == CX_ERR_ENCODING) return luaL_error(lua, "%s: the text is not UTF-8", what);
    if (st == CX_ERR_INVALID_ARG) {
        return luaL_error(lua, "%s: a style's name is at most %d bytes", what, SEGMENTS_STYLE_MAX);
    }
    api_must(lua, st);
    return 0;
}

// buf:modified(): whether the buffer has unsaved changes
static int buffer_modified(lua_State *lua) {
    const Buffer *b = check_buffer(lua);
    lua_pushboolean(lua, document_is_modified(&b->doc));
    return 1;
}

// buf:save([force]): writes the buffer to its file and raises buffer_saved
static int buffer_save(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = check_buffer(lua);
    bool force = lua_toboolean(lua, 2);
    Arena *scratch = p->ed->scratch;
    ArenaMark mark;
    Err err = {0};
    Status st, ignored;

    if (b->doc.path.len == 0) return luaL_error(lua, "save: buffer has no file");
    mark = arena_mark(scratch);
    st = document_save_check(&b->doc, scratch, force, &err);
    if (st == CX_OK) {
        st = editor_tidy_for_save(p->ed, b);
        if (st == CX_OK) {
            st = document_save(&b->doc, scratch, p->ed->now_ms, force, &err);
        } else {
            st = ERR(&err, st, "cannot tidy '%.*s' for saving: %s", (int)b->doc.path.len,
                     (const char *)b->doc.path.ptr, status_name(st));
        }
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        return luaL_error(lua, "save: %s", err.msg[0] ? err.msg : status_name(st));
    }
    language_servers_saved(p->ed, b);
    editor_raise(p->ed, (EditorEvent){.kind = EDITOR_EVENT_BUFFER_SAVED, .buffer = b->id});
    // Branch refresh is best-effort; a missing git repository is not a save error.
    ignored = vcs_refresh_branch(p->ed);
    (void)ignored;
    return 0;
}

// buf:close([force]): closes the buffer; refuses if modified unless force
static int buffer_close(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Buffer *b = check_buffer(lua);
    bool force = lua_toboolean(lua, 2);
    Status st;

    if (!force && document_is_modified(&b->doc)) {
        return luaL_error(lua, "close: buffer has unsaved changes");
    }
    st = editor_close_buffer(p->ed, b);
    if (st == CX_OK) st = command_relist_buffer_picker(p->ed);
    api_must(lua, st);
    return 0;
}

// buf:status(name, text [, style]): a status segment for each buffer
static int buffer_status(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    return set_segment(lua, p, check_buffer(lua), 2, "buf:status");
}

// ---------------------------------------------------------------------------
// cx.buffer, cx.marks, cx.status
// ---------------------------------------------------------------------------

// cx.buffer.open(path): opens a file (or switches to it) and returns its handle
static int api_buffer_open(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    ArenaMark mark;
    Str path;
    Err err = {0};
    Status st;
    i32 id;

    api_caller(lua, p, "cx.buffer.open");
    luaL_checkstring(lua, 1);
    path = api_str(lua, 1);
    mark = arena_mark(p->ed->scratch);
    st = editor_open(p->ed, path, &err);
    arena_rewind(mark);
    if (st != CX_OK) {
        return luaL_error(lua, "cx.buffer.open: %s", err.msg[0] ? err.msg : status_name(st));
    }
    id = p->ed->buffer->id;
    api_push_buffer(lua, id);
    return 1;
}

// cx.buffer.new(): makes a new empty scratch buffer and returns its handle
static int api_buffer_new(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    api_caller(lua, p, "cx.buffer.new");
    api_must(lua, editor_new_buffer(p->ed));
    api_push_buffer(lua, p->ed->buffer->id);
    return 1;
}

// cx.buffer.current(): the buffer being edited
static int api_buffer_current(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    api_push_buffer(lua, p->ed->buffer->id);
    return 1;
}

// cx.buffer.list(): every open buffer, in the order opened
static int api_buffer_list(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    isize i;
    lua_createtable(lua, (int)p->ed->buffer_count, 0);
    for (i = 0; i < p->ed->buffer_count; i++) {
        api_push_buffer(lua, p->ed->buffers[i]->id);
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    return 1;
}

// cx.marks.namespace(name): the running plugin's namespace of that name,
// made the first time
static int api_marks_namespace(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const Plugin *plugin = api_caller(lua, p, "cx.marks.namespace");
    PluginNamespace made;
    char *copy;
    Str name;
    isize i;

    luaL_checkstring(lua, 1);
    name = api_str(lua, 1);
    for (i = 0; i < p->namespaces.len; i++) {
        const PluginNamespace *n = &p->namespaces.items[i];
        if (n->plugin == plugin && str_eq(str_from_cstr(n->name), name)) {
            lua_pushinteger(lua, n->ns);
            return 1;
        }
    }
    api_must(lua, str_to_cstr(p->perm, name, &copy));
    made = (PluginNamespace){plugin, copy, editor_decoration_namespace(p->ed)};
    api_must(lua, ARRAY_PUSH(p->perm, &p->namespaces, &made));
    lua_pushinteger(lua, made.ns);
    return 1;
}

// cx.status.set(name, text [, style]): a status segment for the whole editor
static int api_status_set(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    return set_segment(lua, p, NULL, 1, "cx.status.set");
}

// cx.status.remove(name): takes the running plugin's segment away
static int api_status_remove(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const Plugin *plugin = api_caller(lua, p, "cx.status.remove");
    Str name;
    isize i;

    luaL_checkstring(lua, 1);
    name = api_str(lua, 1);
    for (i = 0; i < p->segments.len; i++) {
        const PluginSegment *s = &p->segments.items[i];
        if (s->plugin != plugin || !str_eq(str_from_cstr(s->name), name)) continue;
        p->segments.items[i] = p->segments.items[--p->segments.len];
        api_must(lua, segments_remove(p->ed, name));
        return 0;
    }
    return luaL_error(lua, "cx.status.remove: this plugin has no segment %s", lua_tostring(lua, 1));
}

void api_open(lua_State *lua, Plugins *p) {
    static const luaL_Reg METHODS[] = {
        {"id", buffer_id},
        {"valid", buffer_valid},
        {"path", buffer_path},
        {"language", buffer_language},
        {"line_count", buffer_line_count},
        {"text", buffer_text},
        {"lines", buffer_lines},
        {"selections", buffer_selections},
        {"set_selections", buffer_set_selections},
        {"edit", buffer_edit},
        {"mark", buffer_mark},
        {"clear", buffer_clear},
        {"status", buffer_status},
        {"modified", buffer_modified},
        {"save", buffer_save},
        {"close", buffer_close},
        {NULL, NULL},
    };
    static const luaL_Reg BUFFER[] = {
        {"current", api_buffer_current},
        {"list", api_buffer_list},
        {"open", api_buffer_open},
        {"new", api_buffer_new},
        {NULL, NULL}};
    static const luaL_Reg MARKS[] = {{"namespace", api_marks_namespace}, {NULL, NULL}};
    static const luaL_Reg STATUS[] = {
        {"set", api_status_set}, {"remove", api_status_remove}, {NULL, NULL}};
    static const struct {
        const char *name;
        const luaL_Reg *functions;
    } TABLES[] = {{"buffer", BUFFER}, {"marks", MARKS}, {"status", STATUS}};
    usize i;

    luaL_newmetatable(lua, API_BUFFER);
    luaL_newlibtable(lua, METHODS);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, METHODS, 1);
    lua_setfield(lua, -2, "__index");
    lua_pushcfunction(lua, buffer_equal);
    lua_setfield(lua, -2, "__eq");
    lua_pushcfunction(lua, buffer_name);
    lua_setfield(lua, -2, "__tostring");
    lua_pop(lua, 1);

    for (i = 0; i < ARRAY_COUNT(TABLES); i++) {
        lua_newtable(lua);
        lua_pushlightuserdata(lua, p);
        luaL_setfuncs(lua, TABLES[i].functions, 1);
        lua_setfield(lua, -2, TABLES[i].name);
    }
    api_sys_open(lua, p);
    api_async_open(lua, p);
    api_schema_open(lua, p);
    api_lsp_open(lua, p);
    api_syntax_open(lua, p);
}

void api_drop(Plugins *p, const Plugin *plugin) {
    isize i, k;
    api_async_drop(p, plugin);
    api_topline_drop(p, plugin);
    api_lsp_drop(p, plugin);
    for (i = 0; i < p->namespaces.len; i++) {
        const PluginNamespace *n = &p->namespaces.items[i];
        if (plugin && n->plugin != plugin) continue;
        for (k = 0; k < p->ed->buffer_count; k++) {
            decoration_clear(&p->ed->buffers[k]->doc.decorations, n->ns);
        }
    }
    for (i = p->segments.len - 1; i >= 0; i--) {
        const PluginSegment *s = &p->segments.items[i];
        // A segment recorded here was registered by its plugin and is
        // removed only here or by cx.status.remove, which forgets it: the
        // removal finds it.
        Status removed;
        if (plugin && s->plugin != plugin) continue;
        removed = segments_remove(p->ed, str_from_cstr(s->name));
        (void)removed;
        p->segments.items[i] = p->segments.items[--p->segments.len];
    }
}
