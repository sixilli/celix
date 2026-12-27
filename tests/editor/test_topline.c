// Topline and plugin options schema: retained top-line spans (C and Lua APIs)
// and validated plugin options with defaults and problem reporting.
#include "editor/topline.h"

#include <stdio.h>
#include <string.h>

#include "core/input.h"
#include "editor/config.h"
#include "plugin/plugin_fixture.h"

#define ROOT "topline_test"

static Str lasting(Fixture *f, const char *text) {
    Str copy = {0};
    CHECK(str_copy(&f->perm, str_from_cstr(text), &copy) == CX_OK);
    return copy;
}

static bool start_plugin(Fixture *f, Plugins *p, const char *dir, const char *file,
                         const char *code, bool expect_clean) {
    char dirs[3][128], path[256];
    const char *tree[3] = {dirs[0], dirs[1], dirs[2]};
    PluginsPaths paths;
    Err err = {0};
    bool ok;

    snprintf(dirs[0], sizeof dirs[0], ROOT "/");
    snprintf(dirs[1], sizeof dirs[1], ROOT "/%s/", dir);
    snprintf(dirs[2], sizeof dirs[2], ROOT "/%s/plugins/", dir);
    snprintf(path, sizeof path, ROOT "/%s/plugins/%s", dir, file);
    ok = test_make_tree(&f->check, tree, 3) &&
         test_write_file(&f->check, str_from_cstr(path), str_from_cstr(code));
    snprintf(path, sizeof path, ROOT "/%s/plugins", dir);
    paths.plugins = lasting(f, path);
    snprintf(path, sizeof path, ROOT "/%s/installed", dir);
    paths.installed = lasting(f, path);
    snprintf(path, sizeof path, ROOT "/%s/plugins.log", dir);
    paths.log = lasting(f, path);
    ok = ok && plugins_start(p, &f->ed, &f->perm, &paths, &err) == CX_OK;
    if (expect_clean) {
        if (p->problems > 0) fprintf(stderr, "  unexpected problem: %s\n", p->first_problem);
        ok = ok && p->problems == 0;
    }
    CHECK(ok);
    return ok;
}

static bool log_has(Fixture *f, const char *dir, const char *part) {
    char path[256];
    Str log;
    snprintf(path, sizeof path, ROOT "/%s/plugins.log", dir);
    arena_reset(&f->check);
    return test_read_file(&f->check, str_from_cstr(path), &log) &&
           str_find(log, str_from_cstr(part)) >= 0;
}

static InputEvent click_at(i32 col, i32 row) {
    InputEvent e = {0};
    e.kind = INPUT_MOUSE;
    e.button = MOUSE_LEFT;
    e.action = MOUSE_PRESS;
    e.column = col;
    e.row = row;
    return e;
}

// C API: validation, left + right rendering over bufferline = never, clipping,
// click-to-switch-buffer, wake deduplication, and owner limit.
static void test_topline_c_api(void) {
    static Fixture f;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Buffer *b1, *b2;
    InputEvent click;
    ToplineItem items[3];
    char long_style[TOPLINE_STYLE_MAX + 2];
    char long_owner[TOPLINE_NAME_MAX + 2];
    char owner_name[16];
    i32 i;

    if (!start_with(&f, "first\n")) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }
    editor_resize(&f.ed, 40, 8);
    CHECK(load_config(&f, "[editor]\nbufferline = \"never\"\n") && f.ed.config.total == 0);
    CHECK(!topline_active(&f.ed.topline) && editor_view_top(&f.ed) == 0);

    b1 = f.ed.buffer;
    CHECK(editor_new_buffer(&f.ed) == CX_OK);
    b2 = f.ed.buffer;
    CHECK(editor_show_buffer(&f.ed, b1) == CX_OK);

    // Owner, count, UTF-8, and style validation.
    memset(long_owner, 'a', sizeof long_owner);
    long_owner[sizeof long_owner - 1] = '\0';
    memset(long_style, 's', sizeof long_style);
    long_style[sizeof long_style - 1] = '\0';
    items[0] = (ToplineItem){.text = S("ok")};
    CHECK(topline_set(&f.ed, S(""), items, 1) == CX_ERR_INVALID_ARG);
    CHECK(topline_set(&f.ed, S(".dot"), items, 1) == CX_ERR_INVALID_ARG);
    CHECK(topline_set(&f.ed, S("bad space"), items, 1) == CX_ERR_INVALID_ARG);
    CHECK(topline_set(&f.ed, str_from_cstr(long_owner), items, 1) == CX_ERR_INVALID_ARG);
    CHECK(topline_set(&f.ed, S("tabs"), items, -1) == CX_ERR_INVALID_ARG);
    CHECK(topline_set(&f.ed, S("tabs"), items, TOPLINE_SPANS_MAX + 1) == CX_ERR_OVERFLOW);

    items[0] = (ToplineItem){.text = S("\xFF")};
    CHECK(topline_set(&f.ed, S("tabs"), items, 1) == CX_ERR_ENCODING);
    items[0] = (ToplineItem){.text = S("ok"), .style = str_from_cstr(long_style)};
    CHECK(topline_set(&f.ed, S("tabs"), items, 1) == CX_ERR_INVALID_ARG);
    CHECK(!topline_active(&f.ed.topline) && f.wakes == 0);

    // Left + right spans, style resolution, control-char replacement, and wakes.
    items[0] = (ToplineItem){.text = S(" [A\n] "), .buffer_id = b1->id};
    items[1] = (ToplineItem){.text = S(" [B] "), .style = S("error"), .buffer_id = b2->id};
    items[2] = (ToplineItem){.text = S("RIGHT"), .right = true};
    CHECK(topline_set(&f.ed, S("tabs"), items, 3) == CX_OK && f.wakes == 1);
    CHECK(topline_set(&f.ed, S("tabs"), items, 3) == CX_OK && f.wakes == 1);
    CHECK(topline_active(&f.ed.topline) && editor_view_top(&f.ed) == 1);

    CHECK(draw(&f, &g, &cursor));
    CHECK(row_has(&g, 0, " [A ]  [B] ") && row_has(&g, 0, "RIGHT"));
    CHECK(grid_cell_const(&g, 7, 0)->style.fg == f.ed.theme.diagnostic[DIAGNOSTIC_ERROR].fg &&
          grid_cell_const(&g, 7, 0)->style.bg == f.ed.theme.bufferline.bg);
    CHECK(grid_cell_const(&g, 35, 0)->text[0] == 'R' &&
          grid_cell_const(&g, 39, 0)->text[0] == 'T');

    // Row-0 click switches to buffer b2 when clicking inside "[B]", and ignores non-buffer span.
    CHECK(topline_buffer_at(&f.ed.topline, f.ed.ambiguous_wide, f.ed.width, 7) == b2->id);
    CHECK(topline_buffer_at(&f.ed.topline, f.ed.ambiguous_wide, f.ed.width, 36) == 0);
    click = click_at(7, 0);
    CHECK(editor_handle_mouse(&f.ed, &click) && f.ed.buffer == b2);
    click = click_at(1, 0);
    CHECK(editor_handle_mouse(&f.ed, &click) && f.ed.buffer == b1);

    // Narrow screen clipping: right span starts after left spans and clips cleanly at width.
    editor_resize(&f.ed, 12, 8);
    CHECK(draw(&f, &g, &cursor));
    CHECK(row_is(&g, 0, " [A ]  [B] R"));

    // Clearing via count == 0 and topline_remove.
    CHECK(topline_set(&f.ed, S("tabs"), NULL, 0) == CX_OK && f.wakes == 2);
    CHECK(!topline_active(&f.ed.topline) && editor_view_top(&f.ed) == 0);
    topline_remove(&f.ed, S("tabs"));
    CHECK(f.wakes == 2);

    // Owner table capacity limit.
    items[0] = (ToplineItem){.text = S("x")};
    for (i = 0; i < TOPLINE_OWNERS_MAX; i++) {
        snprintf(owner_name, sizeof owner_name, "own_%d", (int)i);
        CHECK(topline_set(&f.ed, str_from_cstr(owner_name), items, 1) == CX_OK);
    }
    CHECK(topline_set(&f.ed, S("overflow"), items, 1) == CX_ERR_OVERFLOW);
    for (i = 0; i < TOPLINE_OWNERS_MAX; i++) {
        snprintf(owner_name, sizeof owner_name, "own_%d", (int)i);
        topline_remove(&f.ed, str_from_cstr(owner_name));
    }
    CHECK(!topline_active(&f.ed.topline));
    fixture_end(&f);
}

// Lua API: cx.topline.set (string and table with align & buffer), cx.topline.clear,
// and automatic cleanup when the plugin is dropped/destroyed.
static void test_topline_lua_api(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'myline',\n"
        "    setup = function()\n"
        "        cx.command('top_str', function()\n"
        "            cx.topline.set('Plain Top')\n"
        "        end)\n"
        "        cx.command('top_tabs', function()\n"
        "            local bufs = cx.buffer.list()\n"
        "            cx.topline.set({\n"
        "                { text = ' [One] ', buffer = bufs[1] },\n"
        "                { text = ' [Two] ', buffer = bufs[2], style = 'error' },\n"
        "                { text = 'STATUS', align = 'right' },\n"
        "            })\n"
        "        end)\n"
        "        cx.command('top_clear', function()\n"
        "            cx.topline.clear()\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    Buffer *b1, *b2;
    InputEvent click;

    if (!start_with(&f, "one\n")) return;
    editor_resize(&f.ed, 40, 8);
    CHECK(load_config(&f, "[editor]\nbufferline = \"never\"\n"));
    b1 = f.ed.buffer;
    CHECK(editor_new_buffer(&f.ed) == CX_OK);
    b2 = f.ed.buffer;

    if (start_plugin(&f, &plugins, "lua_top", "myline.lua", CODE, true)) {
        command(&f, "top_str");
        CHECK(topline_active(&f.ed.topline));
        CHECK(draw(&f, &g, &cursor) && row_is(&g, 0, "Plain Top"));

        command(&f, "top_tabs");
        CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, " [One]  [Two] ") &&
              row_has(&g, 0, "STATUS"));
        CHECK(f.ed.buffer == b2);
        click = click_at(2, 0);
        CHECK(editor_handle_mouse(&f.ed, &click) && f.ed.buffer == b1);

        command(&f, "top_clear");
        CHECK(!topline_active(&f.ed.topline));

        // Re-set and confirm plugins_destroy drops the topline automatically.
        command(&f, "top_str");
        CHECK(topline_active(&f.ed.topline));
    }
    plugins_destroy(&plugins);
    CHECK(!topline_active(&f.ed.topline));
    fixture_end(&f);
}

// Options schema: defaults, deep copy of default tables, valid overrides,
// nested fields, enum, min/max, and problem reporting naming both file and option.
static void test_options_schema(void) {
    static const char *const GOOD_CODE =
        "local cx = require('celix')\n"
        "local schema = {\n"
        "    title = { type = 'string', default = 'default' },\n"
        "    count = { type = 'integer', default = 5, min = 1, max = 10 },\n"
        "    side = { type = 'string', default = 'left', enum = { 'left', 'right' } },\n"
        "    tags = { type = 'table', default = { 'a', 'b' } },\n"
        "    ui = {\n"
        "        type = 'table',\n"
        "        fields = {\n"
        "            width = { type = 'integer', default = 30, min = 10, max = 80 },\n"
        "            border = { type = 'boolean', default = true },\n"
        "        },\n"
        "    },\n"
        "}\n"
        "return {\n"
        "    name = 'good_opts',\n"
        "    opts = { count = 8, side = 'right', ui = { width = 40 } },\n"
        "    setup = function()\n"
        "        local cfg = cx.options(schema)\n"
        "        assert(cfg.title == 'default' and cfg.count == 8 and cfg.side == 'right')\n"
        "        assert(cfg.ui.width == 40 and cfg.ui.border == true)\n"
        "        assert(cfg.tags[1] == 'a' and cfg.tags[2] == 'b')\n"
        "        -- Mutating returned default table must not mutate schema defaults.\n"
        "        cfg.tags[1] = 'mutated'\n"
        "        local cfg2 = cx.options(schema, {})\n"
        "        assert(cfg2.tags[1] == 'a' and cfg2.count == 5 and cfg2.ui.width == 30)\n"
        "        cx.notify('schema_good_ok')\n"
        "    end,\n"
        "}\n";
    static const char *const BAD_CODE =
        "local cx = require('celix')\n"
        "local schema = {\n"
        "    count = { type = 'integer', default = 5, min = 1, max = 10 },\n"
        "    side = { type = 'string', default = 'left', enum = { 'left', 'right' } },\n"
        "    ratio = { type = 'number', default = 0.5, min = 0.0, max = 1.0 },\n"
        "    ui = {\n"
        "        type = 'table',\n"
        "        fields = {\n"
        "            width = { type = 'integer', default = 30, min = 10 },\n"
        "        },\n"
        "    },\n"
        "}\n"
        "return {\n"
        "    name = 'bad_opts',\n"
        "    opts = {\n"
        "        unknown_flag = true,\n"
        "        count = 2.5,\n"
        "        side = 'center',\n"
        "        ratio = 2.0,\n"
        "        ui = { width = 4, extra_nested = 1 },\n"
        "    },\n"
        "    setup = function()\n"
        "        local cfg = cx.options(schema)\n"
        "        assert(cfg.count == 5)\n"
        "        assert(cfg.side == 'left')\n"
        "        assert(cfg.ratio == 0.5)\n"
        "        assert(cfg.ui.width == 30)\n"
        "        assert(cfg.unknown_flag == nil and cfg.ui.extra_nested == nil)\n"
        "        cx.notify('schema_bad_fallback_ok')\n"
        "        cx.command('bad_runtime_opts', function()\n"
        "            local r = cx.options(schema, { side = 'nope' })\n"
        "            assert(r.side == 'left')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    if (start_plugin(&f, &plugins, "opts_good", "good.lua", GOOD_CODE, true)) {
        CHECK(last_said(&f, "schema_good_ok"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);

    if (!start_with(&f, "text\n")) return;
    if (start_plugin(&f, &plugins, "opts_bad", "opts_bad.lua", BAD_CODE, false)) {
        CHECK(said(&f, "schema_bad_fallback_ok"));
        CHECK(plugins.problems == 6);
        CHECK(log_has(&f, "opts_bad", "plugins/opts_bad.lua") &&
              log_has(&f, "opts_bad", "unknown option 'unknown_flag'"));
        CHECK(log_has(&f, "opts_bad", "option 'count' expects integer"));
        CHECK(log_has(&f, "opts_bad", "option 'side' is not one of the allowed values"));
        CHECK(log_has(&f, "opts_bad", "option 'ratio' must be at most 1"));
        CHECK(log_has(&f, "opts_bad", "unknown option 'ui.extra_nested'"));
        CHECK(log_has(&f, "opts_bad", "option 'ui.width' must be at least 10"));

        command(&f, "bad_runtime_opts");
        CHECK(plugins.problems == 7);
        CHECK(message_text(&f, "plugins/opts_bad.lua") && message_text(&f, "option 'side'"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

void test_topline(void) {
    Arena cleanup = {0};
    test_topline_c_api();
    test_topline_lua_api();
    test_options_schema();
    if (arena_init(&cleanup, MB(1)) == CX_OK) {
        CHECK(test_remove_all(&cleanup, S(ROOT)));
        arena_destroy(&cleanup);
    }
}
