// Immediate-mode plugin windows (cx.ui.window): docked panels and floating
// windows whose draw callback places editor-rendered widgets (text,
// separator, progress, columns, input, list, table, tree) and queries
// named actions from a per-window keymap.
#include "plugin/api_internal.h"

#include <lauxlib.h>
#include <lua.h>

#include "core/array.h"
#include "core/grapheme.h"
#include "core/grid.h"
#include "core/key.h"
#include "core/line_edit.h"
#include "core/num.h"
#include "core/str.h"
#include "core/utf8.h"
#include "editor/keymap.h"
#include "editor/panel.h"
#include "editor/theme.h"

#define API_WINDOW "celix.window"
#define WIN_ACTIONS_MAX 64
#define WIN_COLS_MAX 16
#define WIN_INPUT_MAX 256
#define WIN_TREE_DEPTH_MAX 64

typedef enum WinKind {
    WIN_PANEL,
    WIN_FLOAT
} WinKind;

typedef enum WinFloatPos {
    WIN_POS_CENTER,
    WIN_POS_CURSOR,
    WIN_POS_TOP_RIGHT
} WinFloatPos;

// Built-in widget navigation/focus actions live in the window's keymap under
// negative ids; plugin-declared named actions use 0 .. action_count - 1.
enum {
    NAV_DOWN = -10,
    NAV_UP = -11,
    NAV_PAGE_DOWN = -12,
    NAV_PAGE_UP = -13,
    NAV_TOP = -14,
    NAV_BOTTOM = -15,
    NAV_TOGGLE = -16,
    NAV_LEFT = -17,
    NAV_RIGHT = -18,
    NAV_UNFOCUS = -19
};

typedef struct WinAction {
    char name[48];
} WinAction;

// Per-pass rendering state active only while `draw_fn(ui)` is executing.
typedef struct UiCtx {
    Plugins *plugins;
    PluginWindow *win;
    Grid *grid;        // NULL during an event pass; non-NULL during a render pass
    LayerFrame *frame; // NULL during an event pass
    LayoutRect inner;  // inner content rectangle on screen
    i32 cursor_y;      // next row relative to inner.y
    i32 col_x;         // current horizontal clip origin (screen x)
    i32 col_w;         // current horizontal clip width
    bool in_columns;
    i32 col_starts[WIN_COLS_MAX];
    i32 col_widths[WIN_COLS_MAX];
    i32 col_count;
    i32 col_index;
    bool in_row;
    i32 row_x;
    i32 row_y;
    i32 row_end_x;
    Style row_bg;
    i32 table_cols;
    i32 table_col_index;
    i32 table_starts[WIN_COLS_MAX];
    i32 table_widths[WIN_COLS_MAX];
} UiCtx;

struct PluginWindow {
    Plugins *plugins;
    Plugin *plugin;
    i32 id;
    char name[64];
    char title[64];
    WinKind kind;
    PanelSide side;
    i32 size;
    i32 float_w;
    i32 float_h;
    WinFloatPos float_pos;
    bool open;
    bool focused;
    bool alive;
    i32 draw_ref;
    i32 expanded_ref; // Lua table mapping tree node id -> true

    Arena km_arena;
    Keymap keymap;
    i32 key_state;
    WinAction actions[WIN_ACTIONS_MAX];
    isize action_count;

    // Retained widget state across frames.
    isize selected; // 1-based selected item for list/table/tree
    isize top;      // 1-based first visible item
    u8 input_buf[WIN_INPUT_MAX];
    LineEdit input;
    bool has_input;
    bool input_focused;
    bool input_changed;

    // Active during one event pass (KEYMAP_NO_COMMAND during render pass).
    i32 pending_cmd;
    // Pointer to the active UiCtx while `draw_fn` runs; NULL outside.
    UiCtx *ctx;
};

// ---------------------------------------------------------------------------
// Helpers & layout
// ---------------------------------------------------------------------------

static PluginWindow *find_window(const Plugins *p, i32 id) {
    isize i;
    for (i = 0; i < p->windows.len; i++) {
        PluginWindow *w = p->windows.items[i];
        if (w->alive && w->id == id) return w;
    }
    return NULL;
}

static PluginWindow *check_window(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const i32 *id = luaL_checkudata(lua, 1, API_WINDOW);
    PluginWindow *w = find_window(p, *id);
    if (!w) api_error(lua, "window is no longer valid");
    return w;
}

static Style resolve_style(const Editor *ed, Str name, Style fallback) {
    Style s;
    if (name.len == 0) return fallback;
    return theme_style(&ed->theme, name, &s) ? s : fallback;
}

static Status ext_draw(Editor *ed, Grid *g, LayerFrame *f, void *user);
static bool ext_key(Editor *ed, Key key, void *user);

static void sync_editor_hooks(Plugins *p) {
    Editor *ed = p->ed;
    PanelMargins m = {0, 0, 0};
    bool any_open = false;
    isize i;

    for (i = 0; i < p->windows.len; i++) {
        const PluginWindow *w = p->windows.items[i];
        if (!w->alive || !w->open) continue;
        any_open = true;
        if (w->kind == WIN_PANEL) {
            if (w->side == PANEL_SIDE_LEFT && w->size > m.left) m.left = w->size;
            if (w->side == PANEL_SIDE_RIGHT && w->size > m.right) m.right = w->size;
            if (w->side == PANEL_SIDE_BOTTOM && w->size > m.bottom) m.bottom = w->size;
        }
    }
    ed->ext_margins = m;
    if (any_open) {
        ed->ext_ui_draw = ext_draw;
        ed->ext_ui_key = ext_key;
        ed->ext_ui_user = p;
    } else if (ed->ext_ui_user == p) {
        ed->ext_ui_draw = NULL;
        ed->ext_ui_key = NULL;
        ed->ext_ui_user = NULL;
    }
}

static void unfocus_other_windows(Plugins *p, const PluginWindow *keep) {
    isize i;
    for (i = 0; i < p->windows.len; i++) {
        PluginWindow *w = p->windows.items[i];
        if (w != keep) w->focused = false;
    }
}

static void hide_same_side_panels(Plugins *p, const PluginWindow *keep) {
    isize i;
    if (keep->kind != WIN_PANEL) return;
    for (i = 0; i < p->windows.len; i++) {
        PluginWindow *w = p->windows.items[i];
        if (w != keep && w->alive && w->open && w->kind == WIN_PANEL && w->side == keep->side) {
            w->open = false;
            w->focused = false;
        }
    }
}

static LayoutRect window_rect(const Editor *ed, const PluginWindow *w, const LayerFrame *f) {
    LayoutRect r = {0, 0, 0, 0};
    i32 top = editor_view_top(ed);
    i32 avail_h = editor_view_height(ed) + (ed->height > 2 ? 1 : 0);

    if (w->kind == WIN_PANEL) return panel_side_rect(ed, w->side);
    r.width = (i32)num_clamp(w->float_w, 6, num_max(6, ed->width - 2));
    r.height = (i32)num_clamp(w->float_h, 4, num_max(4, avail_h));
    if (r.width > ed->width) r.width = ed->width;
    if (r.height > avail_h) r.height = avail_h;
    if (w->float_pos == WIN_POS_TOP_RIGHT) {
        r.x = (i32)num_max(0, ed->width - r.width - 1);
        r.y = top;
    } else if (w->float_pos == WIN_POS_CURSOR && f && f->primary.visible) {
        r.x = (i32)num_clamp(f->primary.x, 0, num_max(0, ed->width - r.width));
        if (f->primary.y + 1 + r.height <= top + avail_h) {
            r.y = f->primary.y + 1;
        } else {
            r.y = (i32)num_max(top, f->primary.y - r.height);
        }
    } else {
        r.x = (i32)num_max(0, (ed->width - r.width) / 2);
        r.y = top + (i32)num_max(0, (avail_h - r.height) / 2);
    }
    return r;
}

static LayoutRect draw_window_chrome(const Editor *ed, const PluginWindow *w, Grid *g,
                                     LayoutRect outer) {
    LayoutRect inner = outer;
    Style bg = w->kind == WIN_FLOAT ? ed->theme.popup : ed->theme.text;
    Style border = w->focused ? ed->theme.status_mode : ed->theme.popup_border;
    Str title = str_from_cstr(w->title);
    Status ignored;
    i32 y;

    if (outer.width <= 0 || outer.height <= 0) return (LayoutRect){0, 0, 0, 0};
    grid_fill(g, outer.x, outer.y, outer.width, outer.height, bg);
    if (w->kind == WIN_FLOAT) {
        if (outer.width >= 3 && outer.height >= 3) {
            ignored = grid_put_frame(g, outer.x, outer.y, outer.width, outer.height, title, border);
            (void)ignored;
            inner = (LayoutRect){outer.x + 1, outer.y + 1, outer.width - 2, outer.height - 2};
        }
        return inner;
    }
    if (w->side == PANEL_SIDE_LEFT) {
        for (y = outer.y; y < outer.y + outer.height; y++) {
            ignored = grid_put_cluster(g, outer.x + outer.width - 1, y,
                                       grid_line(g, GRID_LINE_VERTICAL), 1, border);
            (void)ignored;
        }
        inner.width = (i32)num_max(0, outer.width - 1);
        if (title.len > 0 && inner.height > 1 && inner.width > 0) {
            Style hdr = w->focused ? ed->theme.status_mode : ed->theme.status;
            grid_fill(g, inner.x, inner.y, inner.width, 1, hdr);
            ignored = grid_put_text_within(g, inner.x + 1, inner.y,
                                           (i32)num_max(0, inner.width - 1), title, hdr, NULL);
            (void)ignored;
            inner.y++;
            inner.height--;
        }
    } else if (w->side == PANEL_SIDE_RIGHT) {
        for (y = outer.y; y < outer.y + outer.height; y++) {
            ignored = grid_put_cluster(g, outer.x, y, grid_line(g, GRID_LINE_VERTICAL), 1, border);
            (void)ignored;
        }
        inner.x++;
        inner.width = (i32)num_max(0, outer.width - 1);
        if (title.len > 0 && inner.height > 1 && inner.width > 0) {
            Style hdr = w->focused ? ed->theme.status_mode : ed->theme.status;
            grid_fill(g, inner.x, inner.y, inner.width, 1, hdr);
            ignored = grid_put_text_within(g, inner.x + 1, inner.y,
                                           (i32)num_max(0, inner.width - 1), title, hdr, NULL);
            (void)ignored;
            inner.y++;
            inner.height--;
        }
    } else {
        ignored = grid_put_rule(g, outer.x, outer.y, outer.width, GRID_RULE_TOP, title, (Str){0},
                                border);
        (void)ignored;
        inner.y++;
        inner.height = (i32)num_max(0, outer.height - 1);
    }
    return inner;
}

static LayoutRect inner_rect_no_draw(const PluginWindow *w, LayoutRect outer) {
    LayoutRect inner = outer;
    if (outer.width <= 0 || outer.height <= 0) return (LayoutRect){0, 0, 0, 0};
    if (w->kind == WIN_FLOAT) {
        if (outer.width >= 3 && outer.height >= 3) {
            inner = (LayoutRect){outer.x + 1, outer.y + 1, outer.width - 2, outer.height - 2};
        }
        return inner;
    }
    if (w->side == PANEL_SIDE_LEFT || w->side == PANEL_SIDE_RIGHT) {
        if (w->side == PANEL_SIDE_RIGHT) inner.x++;
        inner.width = (i32)num_max(0, outer.width - 1);
        if (w->title[0] && inner.height > 1) {
            inner.y++;
            inner.height--;
        }
    } else {
        inner.y++;
        inner.height = (i32)num_max(0, outer.height - 1);
    }
    return inner;
}

// ---------------------------------------------------------------------------
// Immediate-mode `ui` widget methods
// ---------------------------------------------------------------------------

static UiCtx *check_ctx(lua_State *lua) {
    PluginWindow *w = lua_touserdata(lua, lua_upvalueindex(1));
    if (!w || !w->ctx) api_error(lua, "ui methods can only be called inside win:draw");
    return w->ctx;
}

static int ui_width(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    lua_pushinteger(lua, c->in_columns ? c->col_w : c->inner.width);
    return 1;
}

static int ui_height(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    lua_pushinteger(lua, c->inner.height);
    return 1;
}

static int ui_focused(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    lua_pushboolean(lua, c->win->focused);
    return 1;
}

static int ui_action(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    const char *name = luaL_checkstring(lua, 1);
    i32 cmd = c->win->pending_cmd;
    bool hit = cmd >= 0 && (isize)cmd < c->win->action_count &&
               strcmp(c->win->actions[cmd].name, name) == 0;
    lua_pushboolean(lua, hit);
    return 1;
}

static int ui_text(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    Str text, style_name = {0};
    luaL_checkstring(lua, 1);
    text = api_str(lua, 1);
    if (!lua_isnoneornil(lua, 2)) {
        luaL_checkstring(lua, 2);
        style_name = api_str(lua, 2);
    }
    if (c->grid && c->cursor_y < c->inner.height) {
        i32 x = c->in_columns ? c->col_x : c->inner.x;
        i32 w = c->in_columns ? c->col_w : c->inner.width;
        Style base = c->win->kind == WIN_FLOAT ? c->plugins->ed->theme.popup
                                               : c->plugins->ed->theme.text;
        Style s = style_over(base, resolve_style(c->plugins->ed, style_name, base));
        Status ignored = grid_put_text_within(c->grid, x, c->inner.y + c->cursor_y, w, text, s,
                                              NULL);
        (void)ignored;
    }
    if (!c->in_columns) c->cursor_y++;
    return 0;
}

static int ui_separator(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    Str label = {0};
    if (!lua_isnoneornil(lua, 1)) {
        luaL_checkstring(lua, 1);
        label = api_str(lua, 1);
    }
    if (c->grid && c->cursor_y < c->inner.height && c->inner.width > 0) {
        Status ignored =
            grid_put_rule(c->grid, c->inner.x, c->inner.y + c->cursor_y, c->inner.width,
                          GRID_RULE_MIDDLE, label, (Str){0}, c->plugins->ed->theme.popup_border);
        (void)ignored;
    }
    c->cursor_y++;
    return 0;
}

static int ui_progress(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    double frac = (double)luaL_checknumber(lua, 1);
    Str label = {0};
    if (!lua_isnoneornil(lua, 2)) {
        luaL_checkstring(lua, 2);
        label = api_str(lua, 2);
    }
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    if (c->grid && c->cursor_y < c->inner.height && c->inner.width >= 4) {
        i32 y = c->inner.y + c->cursor_y;
        i32 x = c->inner.x;
        i32 bar_w = (i32)num_min(c->inner.width - 2, 20);
        i32 filled = (i32)(frac * (double)bar_w + 0.5);
        Style base = c->plugins->ed->theme.text;
        Style fill_s = c->plugins->ed->theme.status_mode;
        char pct[16];
        i32 i;
        Status ignored;
        ignored = grid_put_text_within(c->grid, x, y, 1, S("["), base, NULL);
        (void)ignored;
        for (i = 0; i < bar_w; i++) {
            ignored = grid_put_text_within(c->grid, x + 1 + i, y, 1,
                                           i < filled ? S("#") : S("-"),
                                           i < filled ? fill_s : base, NULL);
            (void)ignored;
        }
        ignored = grid_put_text_within(c->grid, x + 1 + bar_w, y, 1, S("]"), base, NULL);
        (void)ignored;
        snprintf(pct, sizeof pct, " %d%%", (int)(frac * 100.0 + 0.5));
        ignored = grid_put_text_within(c->grid, x + 2 + bar_w, y,
                                       (i32)num_max(0, c->inner.width - bar_w - 2),
                                       str_from_cstr(pct), base, NULL);
        (void)ignored;
        if (label.len > 0 && c->inner.width > bar_w + 8) {
            ignored = grid_put_text_within(c->grid, x + bar_w + 8, y,
                                           c->inner.width - bar_w - 8, label, base, NULL);
            (void)ignored;
        }
    }
    c->cursor_y++;
    return 0;
}

static int col_next(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    if (c->in_columns && c->col_index + 1 < c->col_count) {
        c->col_index++;
        c->col_x = c->col_starts[c->col_index];
        c->col_w = c->col_widths[c->col_index];
    }
    return 0;
}

static void compute_column_layout(i32 total_x, i32 total_w, const i32 *specs, i32 count,
                                  i32 *starts, i32 *widths) {
    i32 fixed = 0, flex = 0, i, x = total_x, rem;
    for (i = 0; i < count; i++) {
        if (specs[i] > 0) {
            fixed += specs[i];
        } else {
            flex++;
        }
    }
    rem = (i32)num_max(0, total_w - fixed - (count > 1 ? count - 1 : 0));
    for (i = 0; i < count; i++) {
        i32 w = specs[i] > 0 ? specs[i] : (flex > 0 ? rem / flex : 0);
        if (x + w > total_x + total_w) w = (i32)num_max(0, total_x + total_w - x);
        starts[i] = x;
        widths[i] = w;
        x += w + 1;
    }
}

// ui.columns(count_or_widths, fn)
static int ui_columns(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    i32 specs[WIN_COLS_MAX] = {0};
    i32 prev_starts[WIN_COLS_MAX] = {0};
    i32 prev_widths[WIN_COLS_MAX] = {0};
    bool prev_in_cols = c->in_columns;
    i32 prev_count = c->col_count;
    i32 prev_index = c->col_index;
    i32 prev_x = c->col_x;
    i32 prev_w = c->col_w;
    i32 base_x, base_w;
    i32 count = 0, i;
    const char *prev_api;
    int rc;

    if (lua_type(lua, 1) == LUA_TNUMBER) {
        lua_Integer n = luaL_checkinteger(lua, 1);
        luaL_argcheck(lua, n >= 1 && n <= WIN_COLS_MAX, 1, "column count must be 1..16");
        count = (i32)n;
    } else if (lua_type(lua, 1) == LUA_TTABLE) {
        lua_Integer n = (lua_Integer)lua_rawlen(lua, 1);
        luaL_argcheck(lua, n >= 1 && n <= WIN_COLS_MAX, 1, "column count must be 1..16");
        count = (i32)n;
        for (i = 0; i < count; i++) {
            lua_rawgeti(lua, 1, (lua_Integer)i + 1);
            specs[i] = (i32)luaL_optinteger(lua, -1, 0);
            lua_pop(lua, 1);
        }
    } else {
        return luaL_error(lua, "ui.columns: expected column count or list of widths");
    }
    luaL_checktype(lua, 2, LUA_TFUNCTION);

    lua_pushvalue(lua, 2);
    lua_createtable(lua, 0, 1);
    lua_pushlightuserdata(lua, c->win);
    lua_pushcclosure(lua, col_next, 1);
    lua_setfield(lua, -2, "next");

    if (prev_in_cols) {
        memcpy(prev_starts, c->col_starts, sizeof prev_starts);
        memcpy(prev_widths, c->col_widths, sizeof prev_widths);
        base_x = prev_x;
        base_w = prev_w;
    } else {
        base_x = c->inner.x;
        base_w = c->inner.width;
    }
    compute_column_layout(base_x, base_w, specs, count, c->col_starts, c->col_widths);
    c->in_columns = true;
    c->col_count = count;
    c->col_index = 0;
    c->col_x = c->col_starts[0];
    c->col_w = c->col_widths[0];

    prev_api = api_begin_call(c->plugins, "ui.columns");
    rc = lua_pcall(lua, 1, 0, 0);
    api_end_call(c->plugins, prev_api);

    c->in_columns = prev_in_cols;
    c->col_count = prev_count;
    c->col_index = prev_index;
    c->col_x = prev_x;
    c->col_w = prev_w;
    if (prev_in_cols) {
        memcpy(c->col_starts, prev_starts, sizeof c->col_starts);
        memcpy(c->col_widths, prev_widths, sizeof c->col_widths);
    }
    if (rc != LUA_OK) return lua_error(lua);

    if (!prev_in_cols) c->cursor_y++;
    return 0;
}

// ui.input([opts]): draws single-line input and returns text, changed.
static int ui_input(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    PluginWindow *w = c->win;
    char label_buf[128];
    Str label = {0};
    bool changed;

    if (!lua_isnoneornil(lua, 1)) {
        luaL_checktype(lua, 1, LUA_TTABLE);
        if (lua_getfield(lua, 1, "label") == LUA_TSTRING) {
            Str raw = api_str(lua, -1);
            isize take = num_min(raw.len, (isize)sizeof label_buf);
            if (take > 0) memcpy(label_buf, raw.ptr, (usize)take);
            label = (Str){(const u8 *)label_buf, take};
        }
        lua_pop(lua, 1);
        if (lua_getfield(lua, 1, "focus") == LUA_TBOOLEAN) {
            w->input_focused = lua_toboolean(lua, -1) != 0;
        }
        lua_pop(lua, 1);
    }
    if (!w->has_input) {
        w->has_input = true;
        w->input_focused = true;
    }
    if (c->grid && c->cursor_y < c->inner.height && c->inner.width > 0) {
        i32 y = c->inner.y + c->cursor_y;
        i32 x = c->inner.x;
        i32 used = 0, avail;
        Style base = c->plugins->ed->theme.message;
        Str text = line_edit_text(&w->input);
        Status ignored;

        if (label.len > 0) {
            ignored = grid_put_text_within(c->grid, x, y, c->inner.width, label, base, &used);
            (void)ignored;
        }
        avail = c->inner.width - used;
        if (avail > 0) {
            isize col = line_edit_fit(&w->input, avail, c->plugins->ed->ambiguous_wide);
            Str shown = {text.ptr + w->input.scroll, text.len - w->input.scroll};
            ignored = grid_put_text_within(c->grid, x + used, y, avail, shown, base, NULL);
            (void)ignored;
            if (c->frame && w->focused && w->input_focused) {
                c->frame->cursor = (ViewCursor){x + used + (i32)col, y, true};
            }
        }
    }
    c->cursor_y++;
    changed = w->input_changed;
    if (!c->grid) w->input_changed = false;
    {
        Str text = line_edit_text(&w->input);
        lua_pushlstring(lua, (const char *)text.ptr, (size_t)text.len);
        lua_pushboolean(lua, changed);
    }
    return 2;
}

// Segment writer for a list/tree row: cell.text(str [, style])
static int row_cell_text(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    Str text, style_name = {0};
    luaL_checkstring(lua, 1);
    text = api_str(lua, 1);
    if (!lua_isnoneornil(lua, 2)) {
        luaL_checkstring(lua, 2);
        style_name = api_str(lua, 2);
    }
    if (c->grid && c->in_row && c->row_x < c->row_end_x) {
        Style s = style_over(c->row_bg, resolve_style(c->plugins->ed, style_name, c->row_bg));
        i32 used = 0;
        Status ignored = grid_put_text_within(c->grid, c->row_x, c->row_y, c->row_end_x - c->row_x,
                                              text, s, &used);
        (void)ignored;
        c->row_x += used;
    }
    return 0;
}

// Cell writer for ui.table rows: row.cell(str [, style])
static int table_row_cell(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    Str text, style_name = {0};
    luaL_checkstring(lua, 1);
    text = api_str(lua, 1);
    if (!lua_isnoneornil(lua, 2)) {
        luaL_checkstring(lua, 2);
        style_name = api_str(lua, 2);
    }
    if (c->grid && c->in_row && c->table_col_index < c->table_cols) {
        i32 col = c->table_col_index;
        Style s = style_over(c->row_bg, resolve_style(c->plugins->ed, style_name, c->row_bg));
        Status ignored = grid_put_text_within(c->grid, c->table_starts[col], c->row_y,
                                              c->table_widths[col], text, s, NULL);
        (void)ignored;
    }
    c->table_col_index++;
    return 0;
}

static void apply_list_nav(PluginWindow *w, isize count, isize visible_rows) {
    if (count <= 0) {
        w->selected = 0;
        w->top = 1;
        return;
    }
    if (w->selected < 1) w->selected = 1;
    if (w->selected > count) w->selected = count;
    if (w->top < 1) w->top = 1;
    switch (w->pending_cmd) {
    case NAV_DOWN: w->selected = num_min(count, w->selected + 1); break;
    case NAV_UP: w->selected = num_max(1, w->selected - 1); break;
    case NAV_PAGE_DOWN:
        w->selected = num_min(count, w->selected + num_max(1, visible_rows - 1));
        break;
    case NAV_PAGE_UP:
        w->selected = num_max(1, w->selected - num_max(1, visible_rows - 1));
        break;
    case NAV_TOP: w->selected = 1; break;
    case NAV_BOTTOM: w->selected = count; break;
    default: break;
    }
    if (visible_rows > 0) {
        if (w->selected < w->top) w->top = w->selected;
        if (w->selected >= w->top + visible_rows) w->top = w->selected - visible_rows + 1;
        if (w->top > count - visible_rows + 1) w->top = num_max(1, count - visible_rows + 1);
    }
}

// ui.list(count, row_fn [, opts]): virtualized scrollable list.
static int ui_list(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    PluginWindow *w = c->win;
    lua_Integer count = luaL_checkinteger(lua, 1);
    i32 avail = (i32)num_max(0, c->inner.height - c->cursor_y);
    i32 rows = avail;
    isize first, last, i;

    luaL_argcheck(lua, count >= 0, 1, "count must be >= 0");
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    if (!lua_isnoneornil(lua, 3)) {
        luaL_checktype(lua, 3, LUA_TTABLE);
        if (lua_getfield(lua, 3, "height") == LUA_TNUMBER) {
            i32 h = (i32)lua_tointeger(lua, -1);
            if (h >= 0 && h < rows) rows = h;
        }
        lua_pop(lua, 1);
    }
    apply_list_nav(w, (isize)count, rows);

    if (c->grid && count > 0 && rows > 0) {
        Style normal_bg = w->kind == WIN_FLOAT ? c->plugins->ed->theme.popup
                                               : c->plugins->ed->theme.text;
        Style sel_bg = c->plugins->ed->theme.menu_selected;
        bool prev_in_row = c->in_row;
        i32 prev_row_x = c->row_x;
        i32 prev_row_y = c->row_y;
        i32 prev_row_end_x = c->row_end_x;
        Style prev_row_bg = c->row_bg;
        const char *prev_api;

        lua_createtable(lua, 0, 1);
        lua_pushlightuserdata(lua, w);
        lua_pushcclosure(lua, row_cell_text, 1);
        lua_setfield(lua, -2, "text");

        first = w->top;
        last = num_min((isize)count, first + rows - 1);
        prev_api = api_begin_call(c->plugins, "ui.list");
        for (i = first; i <= last; i++) {
            i32 y = c->inner.y + c->cursor_y + (i32)(i - first);
            bool sel = i == w->selected;
            int rc;
            if (sel) grid_fill(c->grid, c->inner.x, y, c->inner.width, 1, sel_bg);
            lua_pushvalue(lua, 2);
            lua_pushinteger(lua, (lua_Integer)i);
            lua_pushvalue(lua, -3); // cell table
            c->in_row = true;
            c->row_x = c->inner.x;
            c->row_y = y;
            c->row_end_x = c->inner.x + c->inner.width;
            c->row_bg = sel ? sel_bg : normal_bg;
            rc = lua_pcall(lua, 2, 0, 0);
            c->in_row = prev_in_row;
            c->row_x = prev_row_x;
            c->row_y = prev_row_y;
            c->row_end_x = prev_row_end_x;
            c->row_bg = prev_row_bg;
            if (rc != LUA_OK) {
                api_end_call(c->plugins, prev_api);
                return lua_error(lua);
            }
        }
        api_end_call(c->plugins, prev_api);
        lua_pop(lua, 1);
    }
    c->cursor_y += rows;
    if (count == 0) {
        lua_pushnil(lua);
    } else {
        lua_pushinteger(lua, (lua_Integer)w->selected);
    }
    return 1;
}

// ui.table(headers, count, row_fn [, opts]): header + virtualized table rows.
static int ui_table(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    PluginWindow *w = c->win;
    i32 specs[WIN_COLS_MAX] = {0};
    Str titles[WIN_COLS_MAX] = {{0}};
    i32 ncols, i;
    lua_Integer count;
    i32 avail, rows;
    Arena *temp;
    ArenaMark mark;

    luaL_checktype(lua, 1, LUA_TTABLE);
    ncols = (i32)lua_rawlen(lua, 1);
    luaL_argcheck(lua, ncols >= 1 && ncols <= WIN_COLS_MAX, 1, "1..16 columns");
    count = luaL_checkinteger(lua, 2);
    luaL_argcheck(lua, count >= 0, 2, "count must be >= 0");
    luaL_checktype(lua, 3, LUA_TFUNCTION);

    temp = api_temp_arena(lua, c->plugins);
    mark = arena_mark(temp);
    for (i = 0; i < ncols; i++) {
        int t = lua_rawgeti(lua, 1, (lua_Integer)i + 1);
        Status st = CX_OK;
        if (t == LUA_TSTRING) {
            st = str_copy(temp, api_str(lua, -1), &titles[i]);
        } else if (t == LUA_TTABLE) {
            if (lua_getfield(lua, -1, "title") == LUA_TSTRING) {
                st = str_copy(temp, api_str(lua, -1), &titles[i]);
            }
            lua_pop(lua, 1);
            if (st == CX_OK) {
                if (lua_getfield(lua, -1, "width") == LUA_TNUMBER) {
                    specs[i] = (i32)lua_tointeger(lua, -1);
                }
                lua_pop(lua, 1);
            }
        }
        lua_pop(lua, 1);
        if (st != CX_OK) {
            arena_rewind(mark);
            api_must(lua, st);
        }
    }
    compute_column_layout(c->inner.x, c->inner.width, specs, ncols, c->table_starts,
                          c->table_widths);
    c->table_cols = ncols;

    if (c->grid && c->cursor_y < c->inner.height) {
        Style hdr = c->plugins->ed->theme.status;
        grid_fill(c->grid, c->inner.x, c->inner.y + c->cursor_y, c->inner.width, 1, hdr);
        for (i = 0; i < ncols; i++) {
            Status ignored = grid_put_text_within(c->grid, c->table_starts[i],
                                                  c->inner.y + c->cursor_y, c->table_widths[i],
                                                  titles[i], hdr, NULL);
            (void)ignored;
        }
    }
    arena_rewind(mark);
    c->cursor_y++;

    avail = (i32)num_max(0, c->inner.height - c->cursor_y);
    rows = avail;
    apply_list_nav(w, (isize)count, rows);

    if (c->grid && count > 0 && rows > 0) {
        Style normal_bg = w->kind == WIN_FLOAT ? c->plugins->ed->theme.popup
                                               : c->plugins->ed->theme.text;
        Style sel_bg = c->plugins->ed->theme.menu_selected;
        isize first = w->top, last = num_min((isize)count, first + rows - 1), row_i;
        bool prev_in_row = c->in_row;
        i32 prev_row_x = c->row_x;
        i32 prev_row_y = c->row_y;
        i32 prev_row_end_x = c->row_end_x;
        Style prev_row_bg = c->row_bg;
        i32 prev_table_col_index = c->table_col_index;
        const char *prev_api;

        lua_createtable(lua, 0, 1);
        lua_pushlightuserdata(lua, w);
        lua_pushcclosure(lua, table_row_cell, 1);
        lua_setfield(lua, -2, "cell");

        prev_api = api_begin_call(c->plugins, "ui.table");
        for (row_i = first; row_i <= last; row_i++) {
            i32 y = c->inner.y + c->cursor_y + (i32)(row_i - first);
            bool sel = row_i == w->selected;
            int rc;
            if (sel) grid_fill(c->grid, c->inner.x, y, c->inner.width, 1, sel_bg);
            lua_pushvalue(lua, 3);
            lua_pushinteger(lua, (lua_Integer)row_i);
            lua_pushvalue(lua, -3);
            c->in_row = true;
            c->row_y = y;
            c->row_bg = sel ? sel_bg : normal_bg;
            c->table_col_index = 0;
            rc = lua_pcall(lua, 2, 0, 0);
            c->in_row = prev_in_row;
            c->row_x = prev_row_x;
            c->row_y = prev_row_y;
            c->row_end_x = prev_row_end_x;
            c->row_bg = prev_row_bg;
            c->table_col_index = prev_table_col_index;
            if (rc != LUA_OK) {
                api_end_call(c->plugins, prev_api);
                return lua_error(lua);
            }
        }
        api_end_call(c->plugins, prev_api);
        lua_pop(lua, 1);
    }
    c->cursor_y += rows;
    if (count == 0) {
        lua_pushnil(lua);
    } else {
        lua_pushinteger(lua, (lua_Integer)w->selected);
    }
    return 1;
}

// Recursively appends visible tree nodes from `list_idx` into flat tables at
// `flat_nodes` and `flat_depths` using expanded state table `exp_idx`.
static void flatten_tree(lua_State *lua, int list_idx, int exp_idx, int flat_nodes, int flat_depths,
                         int depth, lua_Integer *out_n) {
    lua_Integer len, i;
    if (depth > WIN_TREE_DEPTH_MAX) return;
    luaL_checkstack(lua, 8, "ui.tree: nesting too deep");
    len = (lua_Integer)lua_rawlen(lua, list_idx);
    for (i = 1; i <= len; i++) {
        bool expanded = false;
        if (lua_rawgeti(lua, list_idx, i) != LUA_TTABLE) {
            lua_pop(lua, 1);
            continue;
        }
        (*out_n)++;
        lua_pushvalue(lua, -1);
        lua_rawseti(lua, flat_nodes, *out_n);
        lua_pushinteger(lua, depth);
        lua_rawseti(lua, flat_depths, *out_n);

        if (lua_getfield(lua, -1, "id") == LUA_TSTRING) {
            lua_rawget(lua, exp_idx);
            expanded = lua_toboolean(lua, -1) != 0;
            lua_pop(lua, 1);
        } else {
            lua_pop(lua, 1);
        }
        if (expanded) {
            if (lua_getfield(lua, -1, "children") == LUA_TTABLE) {
                flatten_tree(lua, lua_gettop(lua), exp_idx, flat_nodes, flat_depths, depth + 1,
                             out_n);
            }
            lua_pop(lua, 1);
        }
        lua_pop(lua, 1);
    }
}

// ui.tree(nodes, row_fn [, opts]): virtualized expandable tree widget.
// Returns selected_node, toggled_node (or nil).
static int ui_tree(lua_State *lua) {
    UiCtx *c = check_ctx(lua);
    PluginWindow *w = c->win;
    i32 avail = (i32)num_max(0, c->inner.height - c->cursor_y);
    i32 rows = avail;
    lua_Integer count = 0;
    int exp_idx, flat_nodes, flat_depths;
    bool toggled = false;
    isize first, last, i;

    luaL_checktype(lua, 1, LUA_TTABLE);
    luaL_checktype(lua, 2, LUA_TFUNCTION);

    if (w->expanded_ref == LUA_NOREF) {
        lua_newtable(lua);
        w->expanded_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    }
    lua_rawgeti(lua, LUA_REGISTRYINDEX, w->expanded_ref);
    exp_idx = lua_gettop(lua);
    lua_newtable(lua);
    flat_nodes = lua_gettop(lua);
    lua_newtable(lua);
    flat_depths = lua_gettop(lua);

    flatten_tree(lua, 1, exp_idx, flat_nodes, flat_depths, 0, &count);
    apply_list_nav(w, (isize)count, rows);

    // Handle expand/collapse on the selected node during event pass.
    if (count > 0 && w->selected >= 1 && w->selected <= count &&
        (w->pending_cmd == NAV_TOGGLE || w->pending_cmd == NAV_RIGHT ||
         w->pending_cmd == NAV_LEFT)) {
        lua_rawgeti(lua, flat_nodes, (lua_Integer)w->selected);
        if (lua_getfield(lua, -1, "id") == LUA_TSTRING) {
            bool cur;
            lua_pushvalue(lua, -1);
            lua_rawget(lua, exp_idx);
            cur = lua_toboolean(lua, -1) != 0;
            lua_pop(lua, 1);
            if (w->pending_cmd == NAV_TOGGLE || (w->pending_cmd == NAV_RIGHT && !cur) ||
                (w->pending_cmd == NAV_LEFT && cur)) {
                lua_pushboolean(lua, !cur);
                lua_rawset(lua, exp_idx);
                toggled = true;
            } else {
                lua_pop(lua, 1);
            }
        } else {
            lua_pop(lua, 1);
        }
        lua_pop(lua, 1);
    }

    if (c->grid && count > 0 && rows > 0) {
        Style normal_bg = w->kind == WIN_FLOAT ? c->plugins->ed->theme.popup
                                               : c->plugins->ed->theme.text;
        Style sel_bg = c->plugins->ed->theme.menu_selected;
        bool prev_in_row = c->in_row;
        i32 prev_row_x = c->row_x;
        i32 prev_row_y = c->row_y;
        i32 prev_row_end_x = c->row_end_x;
        Style prev_row_bg = c->row_bg;

        lua_createtable(lua, 0, 1);
        lua_pushlightuserdata(lua, w);
        lua_pushcclosure(lua, row_cell_text, 1);
        lua_setfield(lua, -2, "text");

        first = w->top;
        last = num_min((isize)count, first + rows - 1);
        for (i = first; i <= last; i++) {
            i32 y = c->inner.y + c->cursor_y + (i32)(i - first);
            bool sel = i == w->selected;
            bool expandable = false, expanded = false;
            i32 depth;
            i32 row_x;
            Style row_bg = sel ? sel_bg : normal_bg;
            Str marker;
            Status ignored;
            const char *prev_api;
            int rc;

            lua_rawgeti(lua, flat_depths, (lua_Integer)i);
            depth = (i32)lua_tointeger(lua, -1);
            lua_pop(lua, 1);

            lua_rawgeti(lua, flat_nodes, (lua_Integer)i);
            if (lua_getfield(lua, -1, "is_dir") == LUA_TBOOLEAN && lua_toboolean(lua, -1)) {
                expandable = true;
            }
            lua_pop(lua, 1);
            if (!expandable) {
                expandable = lua_getfield(lua, -1, "children") == LUA_TTABLE;
                lua_pop(lua, 1);
            }

            if (expandable && lua_getfield(lua, -1, "id") == LUA_TSTRING) {
                lua_rawget(lua, exp_idx);
                expanded = lua_toboolean(lua, -1) != 0;
                lua_pop(lua, 1);
            } else if (expandable) {
                lua_pop(lua, 1);
            }

            row_x = c->inner.x + depth * 2;
            if (sel) grid_fill(c->grid, c->inner.x, y, c->inner.width, 1, sel_bg);
            marker = expandable ? (expanded ? S("v ") : S("> ")) : S("  ");
            if (row_x < c->inner.x + c->inner.width) {
                i32 used = 0;
                ignored = grid_put_text_within(c->grid, row_x, y,
                                               c->inner.x + c->inner.width - row_x, marker, row_bg,
                                               &used);
                (void)ignored;
                row_x += used;
            }
            lua_pushvalue(lua, 2);      // row_fn
            lua_pushvalue(lua, -2);     // node
            lua_pushvalue(lua, -4);     // cell table
            lua_pushboolean(lua, expanded);
            c->in_row = true;
            c->row_x = row_x;
            c->row_y = y;
            c->row_end_x = c->inner.x + c->inner.width;
            c->row_bg = row_bg;
            prev_api = api_begin_call(c->plugins, "ui.tree");
            rc = lua_pcall(lua, 3, 0, 0);
            api_end_call(c->plugins, prev_api);
            c->in_row = prev_in_row;
            c->row_x = prev_row_x;
            c->row_y = prev_row_y;
            c->row_end_x = prev_row_end_x;
            c->row_bg = prev_row_bg;
            if (rc != LUA_OK) return lua_error(lua);
            lua_pop(lua, 1); // node
        }
        lua_pop(lua, 1); // cell table
    }
    c->cursor_y += rows;
    if (count == 0 || w->selected < 1 || w->selected > count) {
        lua_pushnil(lua);
        lua_pushnil(lua);
        return 2;
    }
    lua_rawgeti(lua, flat_nodes, (lua_Integer)w->selected);
    if (toggled) {
        lua_pushvalue(lua, -1);
    } else {
        lua_pushnil(lua);
    }
    return 2;
}

// ---------------------------------------------------------------------------
// Running a pass & compositor callbacks
// ---------------------------------------------------------------------------

static int push_ui_table(lua_State *lua, void *arg) {
    static const luaL_Reg UI_METHODS[] = {
        {"width", ui_width},         {"height", ui_height},       {"focused", ui_focused},
        {"action", ui_action},       {"text", ui_text},           {"separator", ui_separator},
        {"progress", ui_progress},   {"columns", ui_columns},     {"input", ui_input},
        {"list", ui_list},           {"table", ui_table},         {"tree", ui_tree},
        {NULL, NULL},
    };
    PluginWindow *w = arg;
    luaL_newlibtable(lua, UI_METHODS);
    lua_pushlightuserdata(lua, w);
    luaL_setfuncs(lua, UI_METHODS, 1);
    return 1;
}

static void run_window_pass(Plugins *p, PluginWindow *w, Grid *g, LayerFrame *f) {
    LayoutRect outer, inner;
    UiCtx ctx;
    char what[80];
    Status st;

    if (!w->alive || !w->open || w->draw_ref == LUA_NOREF || !p->interp.lua) return;
    if (w->plugin->state != PLUGIN_LOADED) return;

    outer = window_rect(p->ed, w, f);
    if (outer.width <= 0 || outer.height <= 0) return;
    inner = g ? draw_window_chrome(p->ed, w, g, outer) : inner_rect_no_draw(w, outer);

    ctx = (UiCtx){
        .plugins = p,
        .win = w,
        .grid = g,
        .frame = f,
        .inner = inner,
    };
    w->ctx = &ctx;
    w->has_input = false;
    snprintf(what, sizeof what, "window %s", w->name);
    st = plugins_call_ref(p, w->plugin, w->draw_ref, what, push_ui_table, w);
    w->ctx = NULL;
    w->pending_cmd = KEYMAP_NO_COMMAND;
    if (st != CX_OK && w->open) {
        w->open = false;
        w->focused = false;
        sync_editor_hooks(p);
    }
    plugins_flush_log(p);
}

static Status ext_draw(Editor *ed, Grid *g, LayerFrame *f, void *user) {
    Plugins *p = user;
    isize i;
    (void)ed;
    if (!p->interp.lua) return CX_OK;
    // Panels first, floats on top.
    for (i = 0; i < p->windows.len; i++) {
        PluginWindow *w = p->windows.items[i];
        if (w->alive && w->open && w->kind == WIN_PANEL) run_window_pass(p, w, g, f);
    }
    for (i = 0; i < p->windows.len; i++) {
        PluginWindow *w = p->windows.items[i];
        if (w->alive && w->open && w->kind == WIN_FLOAT) run_window_pass(p, w, g, f);
    }
    return CX_OK;
}

static bool handle_input_key(PluginWindow *w, Key key) {
    u8 bytes[UTF8_MAX_BYTES];
    isize len = 0;
    if (key.mods == 0 && key.code == KEY_BACKSPACE) {
        line_edit_delete(&w->input, LINE_EDIT_CLUSTER_BACK);
        return true;
    }
    if (key.mods == KEY_MOD_CTRL && key.code == 'h') {
        line_edit_delete(&w->input, LINE_EDIT_CLUSTER_BACK);
        return true;
    }
    if (key.mods == 0 && key.code == KEY_DELETE) {
        line_edit_delete(&w->input, LINE_EDIT_CLUSTER_FORWARD);
        return true;
    }
    if (key.mods == KEY_MOD_CTRL && key.code == 'w') {
        line_edit_delete(&w->input, LINE_EDIT_WORD_BACK);
        return true;
    }
    if (key.mods == KEY_MOD_CTRL && key.code == 'u') {
        line_edit_clear(&w->input);
        return true;
    }
    if ((key.mods == 0 && key.code == KEY_LEFT) || (key.mods == KEY_MOD_CTRL && key.code == 'b')) {
        line_edit_move(&w->input, LINE_EDIT_CLUSTER_BACK);
        return true;
    }
    if ((key.mods == 0 && key.code == KEY_RIGHT) || (key.mods == KEY_MOD_CTRL && key.code == 'f')) {
        line_edit_move(&w->input, LINE_EDIT_CLUSTER_FORWARD);
        return true;
    }
    if ((key.mods == 0 && key.code == KEY_HOME) || (key.mods == KEY_MOD_CTRL && key.code == 'a')) {
        line_edit_move(&w->input, LINE_EDIT_START);
        return true;
    }
    if ((key.mods == 0 && key.code == KEY_END) || (key.mods == KEY_MOD_CTRL && key.code == 'e')) {
        line_edit_move(&w->input, LINE_EDIT_END);
        return true;
    }
    if (key.mods == 0 && key_is_char(key) && key.code >= 0x20 &&
        utf8_encode(key.code, bytes, &len) == CX_OK) {
        Status ignored = line_edit_insert(&w->input, (Str){bytes, len});
        (void)ignored;
        return true;
    }
    return false;
}

static bool ext_key(Editor *ed, Key key, void *user) {
    Plugins *p = user;
    PluginWindow *focused = NULL;
    i32 cmd = KEYMAP_NO_COMMAND;
    KeymapStep step;
    bool was_idle;
    isize i;

    if (ed->mode != MODE_NORMAL || ed->key_state != 0 || !p->interp.lua) return false;
    for (i = 0; i < p->windows.len; i++) {
        PluginWindow *w = p->windows.items[i];
        if (w->alive && w->open && w->focused) {
            focused = w;
            break;
        }
    }
    if (!focused) return false;

    if (focused->has_input && focused->input_focused) {
        if (key.mods != 0 || !key_is_char(key) || key.code < 0x20) {
            i32 state = 0;
            if (keymap_step(&focused->keymap, &state, key, &cmd) == KEYMAP_MATCHED && cmd >= 0) {
                focused->pending_cmd = cmd;
                run_window_pass(p, focused, NULL, NULL);
                return true;
            }
        }
        if (handle_input_key(focused, key)) {
            focused->input_changed = true;
            run_window_pass(p, focused, NULL, NULL);
            return true;
        }
        return true;
    }

    was_idle = focused->key_state == 0;
    step = keymap_step(&focused->keymap, &focused->key_state, key, &cmd);
    if (step == KEYMAP_PENDING) return true;
    if (step == KEYMAP_MATCHED) {
        if (cmd == NAV_UNFOCUS) {
            focused->focused = false;
            focused->key_state = 0;
            return true;
        }
        focused->pending_cmd = cmd;
        run_window_pass(p, focused, NULL, NULL);
        return true;
    }
    if (was_idle && focused->kind == WIN_PANEL && key.mods == 0 && key.code == ':') {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Keymap setup & window Lua methods
// ---------------------------------------------------------------------------

static void bind_default_nav(PluginWindow *w) {
    static const struct {
        const char *keys;
        i32 cmd;
    } NAV[] = {
        {"j", NAV_DOWN},           {"down", NAV_DOWN},       {"k", NAV_UP},
        {"up", NAV_UP},            {"pagedown", NAV_PAGE_DOWN}, {"C-d", NAV_PAGE_DOWN},
        {"pageup", NAV_PAGE_UP},   {"C-u", NAV_PAGE_UP},     {"g g", NAV_TOP},
        {"home", NAV_TOP},         {"G", NAV_BOTTOM},        {"end", NAV_BOTTOM},
        {"tab", NAV_TOGGLE},       {"space", NAV_TOGGLE},    {"h", NAV_LEFT},
        {"left", NAV_LEFT},        {"l", NAV_RIGHT},         {"right", NAV_RIGHT},
        {"C-w w", NAV_UNFOCUS},    {"C-w C-w", NAV_UNFOCUS}, {"C-w h", NAV_UNFOCUS},
        {"C-w left", NAV_UNFOCUS}, {"C-w j", NAV_UNFOCUS},   {"C-w down", NAV_UNFOCUS},
        {"C-w k", NAV_UNFOCUS},    {"C-w up", NAV_UNFOCUS},  {"C-w l", NAV_UNFOCUS},
        {"C-w right", NAV_UNFOCUS},
    };
    usize i;
    for (i = 0; i < ARRAY_COUNT(NAV); i++) {
        Status ignored = keymap_bind_text(&w->keymap, &w->km_arena, str_from_cstr(NAV[i].keys),
                                          NAV[i].cmd);
        (void)ignored;
    }
}

static void bind_action_table(lua_State *lua, PluginWindow *w, int table_idx) {
    table_idx = lua_absindex(lua, table_idx);
    lua_pushnil(lua);
    while (lua_next(lua, table_idx) != 0) {
        if (lua_type(lua, -2) == LUA_TSTRING && lua_type(lua, -1) == LUA_TSTRING) {
            Str aname = api_str(lua, -2);
            Str keys = api_str(lua, -1);
            isize idx = -1, i;
            for (i = 0; i < w->action_count; i++) {
                if (str_eq(str_from_cstr(w->actions[i].name), aname)) {
                    idx = i;
                    break;
                }
            }
            if (idx < 0 && w->action_count < WIN_ACTIONS_MAX) {
                isize take = num_min(aname.len, (isize)sizeof w->actions[0].name - 1);
                idx = w->action_count++;
                memcpy(w->actions[idx].name, aname.ptr, (usize)take);
                w->actions[idx].name[take] = '\0';
            }
            if (idx >= 0) {
                Status st = keymap_bind_text(&w->keymap, &w->km_arena, keys, (i32)idx);
                if (st != CX_OK) {
                    lua_pop(lua, 2);
                    api_error(lua, "cx.ui.window: invalid key sequence for action '%s'",
                              w->actions[idx].name);
                }
            }
        }
        lua_pop(lua, 1);
    }
}

static int win_draw(lua_State *lua) {
    PluginWindow *w = check_window(lua);
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    if (w->draw_ref != LUA_NOREF) luaL_unref(lua, LUA_REGISTRYINDEX, w->draw_ref);
    lua_pushvalue(lua, 2);
    w->draw_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    hide_same_side_panels(w->plugins, w);
    w->open = true;
    unfocus_other_windows(w->plugins, w);
    w->focused = true;
    sync_editor_hooks(w->plugins);
    editor_wake(w->plugins->ed);
    return 0;
}

static int win_open(lua_State *lua) {
    PluginWindow *w = check_window(lua);
    bool focus = lua_isnoneornil(lua, 2) || lua_toboolean(lua, 2) != 0;
    hide_same_side_panels(w->plugins, w);
    w->open = true;
    if (focus) {
        unfocus_other_windows(w->plugins, w);
        w->focused = true;
    }
    sync_editor_hooks(w->plugins);
    editor_wake(w->plugins->ed);
    return 0;
}

static int win_close(lua_State *lua) {
    PluginWindow *w = check_window(lua);
    w->open = false;
    w->focused = false;
    w->key_state = 0;
    sync_editor_hooks(w->plugins);
    editor_wake(w->plugins->ed);
    return 0;
}

static int win_focus(lua_State *lua) {
    PluginWindow *w = check_window(lua);
    if (w->open) {
        unfocus_other_windows(w->plugins, w);
        w->focused = true;
        editor_wake(w->plugins->ed);
    }
    return 0;
}

static int win_unfocus(lua_State *lua) {
    PluginWindow *w = check_window(lua);
    w->focused = false;
    w->key_state = 0;
    editor_wake(w->plugins->ed);
    return 0;
}

static int win_visible(lua_State *lua) {
    PluginWindow *w = check_window(lua);
    lua_pushboolean(lua, w->open);
    return 1;
}

static int win_focused(lua_State *lua) {
    PluginWindow *w = check_window(lua);
    lua_pushboolean(lua, w->open && w->focused);
    return 1;
}

// cx.ui.window(spec)
static int api_ui_window(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = api_caller(lua, p, "cx.ui.window");
    PluginWindow *w = NULL;
    char id_buf[64] = "window";
    char title_buf[64] = "";
    WinKind kind = WIN_FLOAT;
    PanelSide side = PANEL_SIDE_LEFT;
    WinFloatPos float_pos = WIN_POS_CENTER;
    i32 size = 28, float_w = 50, float_h = 16;
    i32 *handle;
    isize i;

    luaL_checktype(lua, 1, LUA_TTABLE);
    if (lua_getfield(lua, 1, "id") == LUA_TSTRING) {
        Str raw = api_str(lua, -1);
        isize take = num_min(raw.len, (isize)sizeof id_buf - 1);
        if (take > 0) memcpy(id_buf, raw.ptr, (usize)take);
        id_buf[take] = '\0';
    }
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "title") == LUA_TSTRING) {
        Str raw = api_str(lua, -1);
        isize take = num_min(raw.len, (isize)sizeof title_buf - 1);
        if (take > 0) memcpy(title_buf, raw.ptr, (usize)take);
        title_buf[take] = '\0';
    }
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "kind") == LUA_TSTRING) {
        if (str_eq(api_str(lua, -1), S("panel"))) kind = WIN_PANEL;
    }
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "side") == LUA_TSTRING) {
        Str raw = api_str(lua, -1);
        if (str_eq(raw, S("right"))) {
            side = PANEL_SIDE_RIGHT;
        } else if (str_eq(raw, S("bottom"))) {
            side = PANEL_SIDE_BOTTOM;
        } else {
            side = PANEL_SIDE_LEFT;
        }
    }
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "position") == LUA_TSTRING) {
        Str raw = api_str(lua, -1);
        if (str_eq(raw, S("cursor"))) {
            float_pos = WIN_POS_CURSOR;
        } else if (str_eq(raw, S("top_right"))) {
            float_pos = WIN_POS_TOP_RIGHT;
        } else {
            float_pos = WIN_POS_CENTER;
        }
    }
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "size") == LUA_TNUMBER) size = (i32)lua_tointeger(lua, -1);
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "width") == LUA_TNUMBER) float_w = (i32)lua_tointeger(lua, -1);
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "height") == LUA_TNUMBER) float_h = (i32)lua_tointeger(lua, -1);
    lua_pop(lua, 1);

    for (i = 0; i < p->windows.len; i++) {
        PluginWindow *cand = p->windows.items[i];
        if (cand->alive && cand->plugin == plugin && strcmp(cand->name, id_buf) == 0) {
            w = cand;
            break;
        }
    }
    if (!w) {
        w = ARENA_NEW(p->perm, PluginWindow);
        if (!w) return luaL_error(lua, "cx.ui.window: out of memory");
        api_must(lua, arena_init(&w->km_arena, KB(64)));
        api_must(lua, ARRAY_PUSH(p->perm, &p->windows, &w));
        w->id = ++p->next_window_id;
        w->draw_ref = LUA_NOREF;
        w->expanded_ref = LUA_NOREF;
        w->selected = 1;
        w->top = 1;
        line_edit_init(&w->input, w->input_buf, WIN_INPUT_MAX);
    } else {
        arena_reset(&w->km_arena);
    }
    w->plugins = p;
    w->plugin = plugin;
    w->alive = true;
    w->key_state = 0;
    w->action_count = 0;
    w->pending_cmd = KEYMAP_NO_COMMAND;
    memcpy(w->name, id_buf, sizeof w->name);
    memcpy(w->title, title_buf, sizeof w->title);
    w->kind = kind;
    w->side = side;
    w->size = (i32)num_max(4, size);
    w->float_w = (i32)num_max(8, float_w);
    w->float_h = (i32)num_max(4, float_h);
    w->float_pos = float_pos;

    api_must(lua, keymap_init(&w->keymap, &w->km_arena));
    bind_default_nav(w);
    if (lua_getfield(lua, 1, "actions") == LUA_TTABLE) bind_action_table(lua, w, -1);
    lua_pop(lua, 1);
    if (lua_getfield(lua, 1, "keys") == LUA_TTABLE) bind_action_table(lua, w, -1);
    lua_pop(lua, 1);

    handle = lua_newuserdatauv(lua, sizeof(i32), 0);
    *handle = w->id;
    luaL_setmetatable(lua, API_WINDOW);
    return 1;
}

void api_window_open(lua_State *lua, Plugins *p) {
    static const luaL_Reg METHODS[] = {
        {"draw", win_draw},       {"open", win_open},       {"close", win_close},
        {"focus", win_focus},     {"unfocus", win_unfocus}, {"visible", win_visible},
        {"focused", win_focused}, {NULL, NULL},
    };
    luaL_newmetatable(lua, API_WINDOW);
    luaL_newlibtable(lua, METHODS);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, METHODS, 1);
    lua_setfield(lua, -2, "__index");
    lua_pop(lua, 1);

    lua_pushlightuserdata(lua, p);
    lua_pushcclosure(lua, api_ui_window, 1);
    lua_setfield(lua, -2, "window");
}

void api_window_drop(Plugins *p, const Plugin *plugin) {
    lua_State *lua = p->interp.lua;
    isize i;
    for (i = 0; i < p->windows.len; i++) {
        PluginWindow *w = p->windows.items[i];
        if (plugin && w->plugin != plugin) continue;
        w->open = false;
        w->focused = false;
        w->alive = false;
        if (lua && w->draw_ref != LUA_NOREF) {
            luaL_unref(lua, LUA_REGISTRYINDEX, w->draw_ref);
            w->draw_ref = LUA_NOREF;
        }
        if (lua && w->expanded_ref != LUA_NOREF) {
            luaL_unref(lua, LUA_REGISTRYINDEX, w->expanded_ref);
            w->expanded_ref = LUA_NOREF;
        }
        if (!plugin && w->km_arena.base) arena_destroy(&w->km_arena);
    }
    sync_editor_hooks(p);
}
