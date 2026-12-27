#include "plugin/api_internal.h"

#include "core/path.h"
#include "core/strbuf.h"
#include "platform/file.h"
#include "platform/os.h"
#include "platform/process.h"

#include "plugin_fixture.h"

#define ROOT "api_test"
// How many Lua examples docs/PLUGINS.md has: each is run by a test here.
#define EXAMPLES 9

// The Lua example `index` (from 0) of docs/PLUGINS.md, in `a`; empty if
// there is none.
static Str example(Arena *a, int index) {
    Str rest;
    isize at, end;
    int n;
    if (!test_read_file(a, S(DOCS_DIR "/PLUGINS.md"), &rest)) return (Str){0};
    for (n = 0; (at = str_find(rest, S("```lua"))) >= 0; n++) {
        rest = (Str){rest.ptr + at, rest.len - at};
        at = str_find(rest, S("\n"));
        rest = (Str){rest.ptr + at + 1, rest.len - at - 1};
        end = str_find(rest, S("\n```"));
        if (end < 0) break;
        if (n == index) return (Str){rest.ptr, end + 1};
        rest = (Str){rest.ptr + end, rest.len - end};
    }
    return (Str){0};
}

// `text` copied into the fixture's lasting arena.
static Str lasting(Fixture *f, const char *text) {
    Str copy = {0};
    CHECK(str_copy(&f->perm, str_from_cstr(text), &copy) == CX_OK);
    return copy;
}

// Writes `code` as plugins/`file` under ROOT/`dir`, beside what the test
// put there, and starts the plugins of that directory. False, with the
// failure recorded, if they do not start, or have a problem.
static bool start_code(Fixture *f, Plugins *p, const char *dir, const char *file, Str code) {
    char dirs[3][128], path[256];
    const char *tree[3] = {dirs[0], dirs[1], dirs[2]};
    PluginsPaths paths;
    Err err = {0};
    bool ok;

    snprintf(dirs[0], sizeof dirs[0], ROOT "/");
    snprintf(dirs[1], sizeof dirs[1], ROOT "/%s/", dir);
    snprintf(dirs[2], sizeof dirs[2], ROOT "/%s/plugins/", dir);
    snprintf(path, sizeof path, ROOT "/%s/plugins/%s", dir, file);
    ok = code.len > 0 && test_make_tree(&f->check, tree, 3) &&
         test_write_file(&f->check, str_from_cstr(path), code);
    snprintf(path, sizeof path, ROOT "/%s/plugins", dir);
    paths.plugins = lasting(f, path);
    snprintf(path, sizeof path, ROOT "/%s/installed", dir);
    paths.installed = lasting(f, path);
    snprintf(path, sizeof path, ROOT "/%s/plugins.log", dir);
    paths.log = lasting(f, path);
    ok = ok && plugins_start(p, &f->ed, &f->perm, &paths, &err) == CX_OK && p->problems == 0;
    if (p->problems > 0) fprintf(stderr, "  a problem: %s\n", p->first_problem);
    CHECK(ok);
    return ok;
}

// start_code with the docs' example `index`.
static bool start_example(Fixture *f, Plugins *p, const char *dir, const char *file, int index) {
    return start_code(f, p, dir, file, example(&f->perm, index));
}

// True if the plugin log of ROOT/`dir` has `part`.
static bool logged(Fixture *f, const char *dir, const char *part) {
    char path[256];
    Str log;
    snprintf(path, sizeof path, ROOT "/%s/plugins.log", dir);
    arena_reset(&f->check);
    return test_read_file(&f->check, str_from_cstr(path), &log) &&
           str_find(log, str_from_cstr(part)) >= 0;
}

// The first example: a command of the user's own, typed with an argument
// and without.
static void test_example_hello(void) {
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    CHECK(example(&f.check, EXAMPLES - 1).len > 0 && example(&f.check, EXAMPLES).len == 0);
    if (start_example(&f, &plugins, "hello", "hello.lua", 0)) {
        command(&f, "hello");
        CHECK(last_said(&f, "Hello, world!"));
        command(&f, "hello celix");
        CHECK(last_said(&f, "Hello, celix!"));
        command(&f, "hello a b");
        CHECK(last_said(&f, "hello takes 0 to 1 arguments"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// The entries' examples: an installed plugin loads at its command, typed;
// in a list, one waits for its language and one is disabled; and one
// written for another API is named in the report.
static void test_example_entries(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/entries/",
        ROOT "/entries/plugins/",
        ROOT "/entries/plugins/z_future.lua=return { name = 'future', api = 99, setup = "
             "function() end }\n",
        ROOT "/entries/installed/",
        ROOT "/entries/installed/tree.celix/",
        ROOT "/entries/installed/tree.celix/lua/",
        ROOT "/entries/installed/tree.celix/lua/tree.lua="
             "local cx = require('celix')\n"
             "return { setup = function(opts)\n"
             "    cx.command('tree_toggle', function()\n"
             "        cx.notify('tree on the ' .. opts.side)\n"
             "    end)\n"
             "end }\n",
    };
    static Fixture f;
    static Plugins plugins;
    StrBuf report;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(test_write_file(&f.check, S(ROOT "/entries/plugins/list.lua"), example(&f.perm, 2)));
    if (start_example(&f, &plugins, "entries", "tree.lua", 1)) {
        CHECK(state_is(&plugins, "tree.celix", PLUGIN_WAITING));
        command(&f, "tree_toggle");
        CHECK(state_is(&plugins, "tree.celix", PLUGIN_LOADED) && last_said(&f, "tree on the left"));
        f.ed.message[0] = 0;
        press(&f, "space t");
        CHECK(message_text(&f, "tree on the left"));
        CHECK(state_is(&plugins, "c_helpers", PLUGIN_WAITING));
        CHECK(state_is(&plugins, "old_experiment", PLUGIN_DISABLED));
        strbuf_init(&report, &f.check);
        CHECK(plugins_report(&plugins, &report) == CX_OK);
        CHECK(str_find(strbuf_str(&report), S("disabled")) >= 0);
        CHECK(str_find(strbuf_str(&report), S("future               WRITTEN FOR API 99")) >= 0);
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// The keys' example: its key loads it, and the group it names shows in the
// hints.
static void test_example_keys(void) {
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "hello world\n")) return;
    editor_resize(&f.ed, 80, 24);
    if (start_example(&f, &plugins, "keys", "wordcount.lua", 3)) {
        CHECK(state_is(&plugins, "wordcount", PLUGIN_WAITING));
        press(&f, "space x w");
        CHECK(state_is(&plugins, "wordcount", PLUGIN_LOADED) && last_said(&f, "2 words"));
        press(&f, "space");
        CHECK(screen_has(&f, "Extras", true));
        press(&f, "esc");
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// The events' example: it loads at the first save, which it sees, and
// counts the next.
static void test_example_saves(void) {
    static const char *const TREE[] = {
        ROOT "/", ROOT "/saves/", ROOT "/saves/a.txt=a\n",
    };
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    if (start_example(&f, &plugins, "saves", "saves.lua", 4)) {
        command(&f, "o " ROOT "/saves/a.txt");
        CHECK(!plugins_tick(&plugins) || state_is(&plugins, "saves", PLUGIN_WAITING));
        CHECK(state_is(&plugins, "saves", PLUGIN_WAITING));
        command(&f, "w");
        CHECK(plugins_tick(&plugins) && last_said(&f, "a.txt (1 this session)"));
        command(&f, "w");
        CHECK(plugins_tick(&plugins) && last_said(&f, "a.txt (2 this session)"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// The buffers' example: an edit of several places is one undo step, and the
// selection is set by positions.
static void test_example_buffers(void) {
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "a  \nb\t\nc\n")) return;
    if (start_example(&f, &plugins, "buffers", "lines.lua", 5)) {
        command(&f, "trim_trailing");
        CHECK(text_is(&f, "a\nb\nc\n"));
        press(&f, "u");
        CHECK(text_is(&f, "a  \nb\t\nc\n"));
        press(&f, "j");
        command(&f, "select_line");
        CHECK(sel_is(&f, "4-6"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// The marks' example: a buffer open when the plugins start is marked, and
// the marks move with the text.
static void test_example_marks(void) {
    static Fixture f;
    static Plugins plugins;
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "x TODO y\nplain\n")) return;
    if (start_example(&f, &plugins, "marks", "todo.lua", 6)) {
        CHECK(f.ed.doc->decorations.signs == 1);
        CHECK(draw(&f, &g, &cursor) && row_has(&g, 0, "!") && row_has(&g, 0, "x TODO y"));
        press(&f, "O");
        type(&f, "new");
        press(&f, "esc");
        CHECK(draw(&f, &g, &cursor) && row_has(&g, 1, "!") && row_has(&g, 1, "x TODO y"));
    }
    plugins_destroy(&plugins);
    CHECK(f.ed.doc->decorations.signs == 0);
    fixture_end(&f);
}

// The status line's example: a segment for the editor that follows the
// mode, and one for each buffer that says its language.
static void test_example_status(void) {
    static const char *const TREE[] = {
        ROOT "/", ROOT "/status/", ROOT "/status/probe.c=int x;\n",
    };
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 8);
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    if (start_example(&f, &plugins, "status", "status.lua", 7)) {
        press(&f, "i");
        CHECK(plugins_tick(&plugins) && screen_has(&f, "typing", true));
        press(&f, "esc");
        CHECK(plugins_tick(&plugins) && screen_has(&f, "typing", false));
        command(&f, "o " ROOT "/status/probe.c");
        CHECK(screen_has(&f, "[c]", false));
        CHECK(plugins_tick(&plugins) && screen_has(&f, "[c]", true));
    }
    plugins_destroy(&plugins);
    CHECK(screen_has(&f, "[c]", false));
    fixture_end(&f);
}

// The debugging example: print goes to the plugin log.
static void test_example_print(void) {
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    if (start_example(&f, &plugins, "print", "debugging.lua", 8)) {
        CHECK(logged(&f, "print", "debugging: setup ran 42"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// Reading the text and the selections, and what the positions and the
// edits refuse; a handle on a closed buffer says only its id.
static void test_buffer_handles(void) {
    static const char *const TREE[] = {
        ROOT "/", ROOT "/read/", ROOT "/read/b.txt=b\n",
    };
    static const char *const CODE =
        "local cx = require('celix')\n"
        "local function try(f, ...)\n"
        "    local ok, message = pcall(f, ...)\n"
        "    return ok and 'ok' or message\n"
        "end\n"
        "return { setup = function()\n"
        "    cx.command('probe_read', function()\n"
        "        local buf = cx.buffer.current()\n"
        "        local sel = buf:selections()\n"
        "        cx.notify(buf:line_count() .. '|' .. table.concat(buf:lines(1, 99), '/') ..\n"
        "                  '|' ..\n"
        "                  #buf:text() .. '|' .. tostring(buf:path()) .. '|' .. sel.primary ..\n"
        "                  ':' .. table.concat(sel[1].anchor, ',') .. '-' ..\n"
        "                  table.concat(sel[1].head, ','))\n"
        "    end)\n"
        "    cx.command('probe_refused', function()\n"
        "        local buf = cx.buffer.current()\n"
        "        cx.notify(try(buf.edit, buf, { { from = { 1, 3 } } }) .. '|' ..\n"
        "                  try(buf.edit, buf, { { from = { 1, 8 } } }) .. '|' ..\n"
        "                  try(buf.edit, buf, { { from = { 2, 1 }, to = { 2, 3 } },\n"
        "                                       { from = { 2, 2 }, to = { 2, 4 } } }) .. '|' ..\n"
        "                  try(buf.lines, buf, 0))\n"
        "    end)\n"
        "    cx.command('probe_edit', function()\n"
        "        local buf = cx.buffer.current()\n"
        "        buf:edit({ { from = { 2, 1 }, text = 'W' }, { from = { 1, 1 }, to = { 1, 2 }, "
        "text = 'H' } })\n"
        "    end)\n"
        "    cx.command('probe_keep', function() kept = cx.buffer.current() end)\n"
        "    cx.command('probe_stale', function()\n"
        "        cx.notify(try(kept.text, kept) .. '|' .. tostring(kept:valid()) .. '|' ..\n"
        "                  kept:id() .. '|' .. tostring(kept == cx.buffer.current()))\n"
        "    end)\n"
        "end }\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "h\xC3\xA9llo\nworld\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    if (start_code(&f, &plugins, "read", "probe.lua", str_from_cstr(CODE))) {
        command(&f, "probe_read");
        CHECK(last_said(&f, "3|h\xC3\xA9llo/world/|13|nil|1:1,1-1,2"));
        command(&f, "probe_refused");
        CHECK(last_said(&f, "edit: from: column 3 of line 1 is inside a character|"
                            "edit: from: column 8 is not in line 1 (1 to 7)|"
                            "edit: two edits overlap|"));
        CHECK(last_said(&f, "not a line of the text"));
        command(&f, "probe_edit");
        CHECK(text_is(&f, "H\xC3\xA9llo\nWworld\n"));

        command(&f, "o " ROOT "/read/b.txt");
        command(&f, "probe_keep");
        command(&f, "bc");
        command(&f, "probe_stale");
        CHECK(last_said(&f, "buffer 2 is closed|false|2|false"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// Every event, in the order it happened; a handler that fails is said and
// the others still run.
static void test_events(void) {
    static const char *const TREE[] = {
        ROOT "/", ROOT "/events/", ROOT "/events/e.txt=e\n",
    };
    static const char *const CODE =
        "local cx = require('celix')\n"
        "local seen = {}\n"
        "return { setup = function()\n"
        "    for _, name in ipairs({ 'buffer_opened', 'buffer_saved', 'buffer_closed',\n"
        "                            'file_type', 'mode_changed' }) do\n"
        "        cx.on(name, function(ev)\n"
        "            seen[#seen + 1] = ev.event .. ':' ..\n"
        "                (ev.mode and (ev.from .. '>' .. ev.mode) or ev.buffer:id())\n"
        "        end)\n"
        "    end\n"
        "    cx.command('seen', function() cx.notify(table.concat(seen, ' ')); seen = {} end)\n"
        "    cx.command('break_saves', function()\n"
        "        cx.on('buffer_saved', function() error('handler broke') end)\n"
        "        cx.on('buffer_saved', function() seen[#seen + 1] = 'after' end)\n"
        "    end)\n"
        "end }\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    if (start_code(&f, &plugins, "events", "watch.lua", str_from_cstr(CODE))) {
        command(&f, "seen");
        CHECK(last_said(&f, "buffer_opened:1"));
        press(&f, "i");
        CHECK(plugins_tick(&plugins));
        press(&f, "esc");
        CHECK(plugins_tick(&plugins));
        command(&f, "seen");
        CHECK(last_said(&f, "mode_changed:normal>insert mode_changed:insert>normal"));

        command(&f, "o " ROOT "/events/e.txt");
        command(&f, "w");
        command(&f, "bc");
        CHECK(plugins_tick(&plugins));
        command(&f, "seen");
        CHECK(last_said(&f, "buffer_opened:2 buffer_saved:2 buffer_closed:2"));

        command(&f, "o " ROOT "/events/e.txt");
        command(&f, "break_saves");
        command(&f, "w");
        CHECK(plugins_tick(&plugins) && said(&f, "watch: ") && said(&f, "handler broke"));
        command(&f, "seen");
        CHECK(last_said(&f, "buffer_opened:3 buffer_saved:3 after"));

        // A scratch buffer made to take the place of the last one closed is
        // opened, and closed when a file takes its place in turn.
        command(&f, "bc");
        command(&f, "bc!");
        command(&f, "o " ROOT "/events/e.txt");
        CHECK(plugins_tick(&plugins));
        command(&f, "seen");
        CHECK(last_said(&f, "buffer_closed:3 buffer_opened:4 buffer_closed:1 buffer_opened:5 "
                            "buffer_closed:4"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// A plugin switched off loses its marks and its segments, and its handlers
// no longer run.
static void test_switched_off(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return { name = 'doomed', setup = function()\n"
        "    local buf = cx.buffer.current()\n"
        "    buf:mark(cx.marks.namespace('signs'), { line = 1, sign = '+' })\n"
        "    cx.status.set('doomed', 'DOOMED')\n"
        "    cx.on('mode_changed', function() while true do end end)\n"
        "end }\n";
    static Fixture f;
    static Plugins plugins;
    i32 i;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 8);
    if (start_code(&f, &plugins, "off", "doomed.lua", str_from_cstr(CODE))) {
        CHECK(f.ed.doc->decorations.signs == 1 && screen_has(&f, "DOOMED", true));
        f.ed.plugin_hard_ms = 20;
        for (i = 0; i < PLUGINS_STRIKES; i++) {
            press(&f, i % 2 == 0 ? "i" : "esc");
            CHECK(plugins_tick(&plugins));
        }
        CHECK(state_is(&plugins, "doomed", PLUGIN_OFF));
        CHECK(f.ed.doc->decorations.signs == 0 && screen_has(&f, "DOOMED", false));
        press(&f, "esc");
        CHECK(!plugins_tick(&plugins));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_new_events_and_buffers(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "local seen = {}\n"
        "return {\n"
        "    name = 'evbuf',\n"
        "    setup = function()\n"
        "        for _, name in ipairs({\n"
        "            'buffer_changed', 'selection_changed', 'focus_gained',\n"
        "            'focus_lost', 'diagnostics_changed', 'lsp_attached', 'before_quit',\n"
        "        }) do\n"
        "            cx.on(name, function(ev)\n"
        "                seen[#seen + 1] = ev.event\n"
        "                if ev.event == 'buffer_changed' then\n"
        "                    cx.notify(('chg %d:%d-%d:%d'):format(\n"
        "                        ev.from[1], ev.from[2], ev.to[1], ev.to[2]))\n"
        "                elseif ev.event == 'lsp_attached' then\n"
        "                    cx.notify('lsp ' .. ev.server)\n"
        "                elseif ev.event == 'before_quit' then\n"
        "                    cx.notify('bye')\n"
        "                end\n"
        "            end)\n"
        "        end\n"
        "        cx.command('ev_report', function()\n"
        "            cx.notify('seen:' .. table.concat(seen, ','))\n"
        "        end)\n"
        "        cx.command('buf_ops', function()\n"
        "            local b1 = cx.buffer.new()\n"
        "            assert(not b1:modified())\n"
        "            b1:edit({ { from = { 1, 1 }, text = 'hi\\n' } })\n"
        "            assert(b1:modified())\n"
        "            b1:close(true)\n"
        "            local b2 = cx.buffer.open('" ROOT "/evbuf/saved.txt')\n"
        "            b2:edit({ { from = { 1, 1 }, text = 'saved!' } })\n"
        "            b2:save()\n"
        "            assert(not b2:modified())\n"
        "            cx.notify('buf_ops ok')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "hello\n")) return;
    if (start_code(&f, &plugins, "evbuf", "evbuf.lua", str_from_cstr(CODE))) {
        press(&f, "l");
        CHECK(plugins_tick(&plugins));
        press(&f, "i A B esc");
        CHECK(plugins_tick(&plugins));
        CHECK(said(&f, "chg 1:2-1:4"));

        editor_focus_gained(&f.ed);
        CHECK(editor_focus_lost(&f.ed) || f.ed.events.on);
        editor_raise(&f.ed, (EditorEvent){.kind = EDITOR_EVENT_DIAGNOSTICS_CHANGED,
                                          .buffer = f.ed.buffer->id});
        {
            EditorEvent lsp = {.kind = EDITOR_EVENT_LSP_ATTACHED, .buffer = f.ed.buffer->id};
            snprintf(lsp.detail, sizeof lsp.detail, "clangd");
            editor_raise(&f.ed, lsp);
        }
        CHECK(plugins_tick(&plugins));
        CHECK(said(&f, "lsp clangd"));

        command(&f, "ev_report");
        CHECK(said(&f, "selection_changed") && said(&f, "buffer_changed") &&
              said(&f, "focus_gained") && said(&f, "focus_lost") &&
              said(&f, "diagnostics_changed") && said(&f, "lsp_attached"));

        command(&f, "buf_ops");
        CHECK(last_said(&f, "buf_ops ok"));
        CHECK(test_file_is(&f.check, S(ROOT "/evbuf/saved.txt"), S("saved!")));

        plugins_before_quit(&plugins);
        CHECK(last_said(&f, "bye"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_sys_apis(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'sysapi',\n"
        "    setup = function()\n"
        "        cx.command('test_sys', function()\n"
        "            local obj = cx.json.decode('{\"a\":1,\"b\":[true,null,\"x\"]}')\n"
        "            assert(obj.a == 1 and obj.b[1] == true and obj.b[2] == cx.json.null)\n"
        "            local enc = cx.json.encode({ items = { 1, 2, 3 }, empty = {} })\n"
        "            local dec = cx.json.decode(enc)\n"
        "            assert(dec.items[3] == 3 and next(dec.empty) == nil)\n"
        "            assert(not pcall(cx.json.decode, '{bad'))\n"
        "            assert(not pcall(cx.json.encode, 0 / 0))\n"
        "            local cyc = {} cyc.self = cyc\n"
        "            assert(not pcall(cx.json.encode, cyc))\n"
        "\n"
        "            local re = cx.regex.compile('foo+(\\\\d+)')\n"
        "            local s, e = re:find('xx foo12 yy')\n"
        "            assert(s == 4 and e == 8 and ('xx foo12 yy'):sub(s, e) == 'foo12')\n"
        "            assert(re:match('foo9') and not re:match('bar'))\n"
        "            local all = cx.regex.compile('a+'):find_all('baaabaa')\n"
        "            assert(#all == 2 and all[1].text == 'aaa' and all[2].from == 6)\n"
        "            assert(cx.regex.escape('a.b') == 'a\\\\.b')\n"
        "            assert(not pcall(cx.regex.compile, '['))\n"
        "\n"
        "            local dir = '" ROOT "/sysapi/sub'\n"
        "            local path = dir .. '/data.txt'\n"
        "            assert(cx.fs.mkdir(dir))\n"
        "            assert(cx.fs.write(path, 'hello fs'))\n"
        "            assert(cx.fs.exists(path))\n"
        "            assert(cx.fs.read(path) == 'hello fs')\n"
        "            local st = cx.fs.stat(path)\n"
        "            assert(st and st.size == 8 and not st.is_dir)\n"
        "            local list = cx.fs.list(dir)\n"
        "            assert(#list == 1 and list[1].name == 'data.txt')\n"
        "            assert(cx.fs.cwd() and #cx.fs.cwd() > 0)\n"
        "            assert(cx.fs.remove(path))\n"
        "            local missing, merr = cx.fs.read(path)\n"
        "            assert(missing == nil and type(merr) == 'string')\n"
        "            assert(cx.fs.remove(dir))\n"
        "\n"
        "            cx.registers.set('z', { 'one', 'two' })\n"
        "            local rv = cx.registers.get('z')\n"
        "            assert(#rv == 2 and rv[1] == 'one' and rv[2] == 'two')\n"
        "\n"
        "            assert(not pcall(cx.clipboard.get, 'bogus'))\n"
        "            cx.notify('sys ok')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    if (start_code(&f, &plugins, "sysapi", "sysapi.lua", str_from_cstr(CODE))) {
        command(&f, "test_sys");
        CHECK(last_said(&f, "sys ok"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_async_and_process(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'async_test',\n"
        "    setup = function()\n"
        "        cx.command('run_async', function()\n"
        "            local cancelled = cx.timer(20, function() cx.notify('BAD_TIMER') end)\n"
        "            cancelled:cancel()\n"
        "            local ticks = 0\n"
        "            local rep\n"
        "            rep = cx.timer(10, function()\n"
        "                ticks = ticks + 1\n"
        "                if ticks >= 2 then rep:cancel() cx.notify('ticks=' .. ticks) end\n"
        "            end, { repeat_ms = 10 })\n"
        "            local cmiss, cmerr = cx.process({ 'nonexistent_celix_prog_xyz' }, {\n"
        "                on_exit = function() cx.notify('BAD_EXIT') end,\n"
        "            })\n"
        "            assert(cmiss == nil and type(cmerr) == 'string')\n"
        "            cx.async(function()\n"
        "                local miss, merr = cx.process({ 'nonexistent_celix_prog_xyz' })\n"
        "                assert(miss == nil and type(merr) == 'string')\n"
        "                cx.sleep(5)\n"
        "                local res = cx.process({ 'git', '--version' })\n"
        "                assert(res and res.code == 0 and res.stdout:find('git'))\n"
        "                cx.notify('async_done')\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('hold_sleep', function()\n"
        "            cx.async(function() cx.sleep(500) end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;
    Str flat = {0};

    if (!start_with(&f, "text\n")) return;
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }
    if (start_code(&f, &plugins, "async", "async.lua", str_from_cstr(CODE))) {
        command(&f, "run_async");
        CHECK(loop_run(f.loop) == CX_OK);
        CHECK(said(&f, "ticks=2") && said(&f, "async_done"));
        CHECK(!strstr(f.ed.message, "BAD_"));

        command(&f, "hold_sleep");
        command(&f, "plugin-tasks");
        CHECK(f.ed.popup.shown && rope_to_str(&f.check, f.ed.popup.text, &flat) == CX_OK &&
              str_find(flat, S("sleep 500 ms")) >= 0);
        // Destroy cancels the sleeping task cleanly so loop_run ends immediately.
        plugins_destroy(&plugins);
    } else {
        plugins_destroy(&plugins);
    }
    fixture_end(&f);
}

static void test_ui_pick(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'pick_test',\n"
        "    setup = function()\n"
        "        cx.command('pick_cb', function()\n"
        "            cx.ui.pick({\n"
        "                title = 'Choices',\n"
        "                items = {\n"
        "                    { text = 'alpha', tag = 'A' },\n"
        "                    { text = 'beta', tag = 'B' },\n"
        "                },\n"
        "            }, function(item, idx)\n"
        "                cx.notify(('cb %s %d'):format(item.tag, idx))\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('pick_co', function()\n"
        "            cx.async(function()\n"
        "                local item, idx = cx.ui.pick({\n"
        "                    title = 'Await',\n"
        "                    items = { 'first', 'second' },\n"
        "                })\n"
        "                cx.notify(item and ('co ' .. item .. ' ' .. idx) or 'co cancel')\n"
        "            end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    if (start_code(&f, &plugins, "pick", "pick.lua", str_from_cstr(CODE))) {
        command(&f, "pick_cb");
        CHECK(f.ed.mode == MODE_PICKER);
        type(&f, "beta");
        press(&f, "enter");
        CHECK(last_said(&f, "cb B 2"));

        command(&f, "pick_co");
        CHECK(f.ed.mode == MODE_PICKER);
        press(&f, "enter");
        CHECK(last_said(&f, "co first 1"));

        command(&f, "pick_co");
        CHECK(f.ed.mode == MODE_PICKER);
        press(&f, "esc");
        CHECK(plugins_tick(&plugins));
        CHECK(last_said(&f, "co cancel"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_example_todo_comments(void) {
    static Fixture f;
    static Plugins plugins;
    Str code;

    if (!start_with(&f, "line one\n// TODO: fix me\nline three\n")) return;
    editor_resize(&f.ed, 80, 10);
    CHECK(test_read_file(&f.perm, S(EXAMPLES_DIR "/todo-comments.lua"), &code));
    if (start_code(&f, &plugins, "todo_ex", "todo.lua", code)) {
        CHECK(f.ed.doc->decorations.signs == 1 && screen_has(&f, "!", true));
        command(&f, "todo_list");
        CHECK(f.ed.mode == MODE_PICKER);
        press(&f, "enter");
        CHECK(f.ed.doc->selection.items[0].anchor == 12 &&
              f.ed.doc->selection.items[0].head == 17);
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

typedef struct TestGitRun {
    bool ended;
    i64 code;
} TestGitRun;

static void test_git_exit(void *user, i64 code, bool killed) {
    TestGitRun *r = user;
    r->ended = true;
    r->code = killed ? -1 : code;
}

static bool test_git_in(Fixture *f, Str repo, const char *const *words) {
    Str args[16];
    ProcessOptions o = {0};
    TestGitRun run = {false, 0};
    Err err = {0};
    isize i;
    args[0] = S("git");
    for (i = 0; words[i]; i++) args[i + 1] = str_from_cstr(words[i]);
    o.args = args;
    o.arg_count = i + 1;
    o.cwd = repo;
    o.on_exit = test_git_exit;
    o.user = &run;
    if (process_spawn(f->loop, &f->check, &o, NULL, &err) != CX_OK) return false;
    return loop_run(f->loop) == CX_OK && run.ended && run.code == 0;
}

static void test_example_gitsigns(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/gs_repo/",
        ROOT "/gs_repo/a.txt=one\ntwo\n",
    };
    static Fixture f;
    static Plugins plugins;
    Str cwd = {0}, repo = {0}, file = {0}, code = {0};
    Err err = {0};

    if (!start_with(&f, "x\n")) return;
    editor_resize(&f.ed, 80, 10);
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        return;
    }
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(os_cwd(&f.check, &cwd) == CX_OK);
    CHECK(path_join(&f.check, cwd, S(ROOT "/gs_repo"), &repo) == CX_OK);
    CHECK(path_join(&f.check, repo, S("a.txt"), &file) == CX_OK);
    if (!test_git_in(&f, repo, (const char *const[]){"init", NULL})) {
        fprintf(stderr, "  skipping gitsigns proof (git not available)\n");
        fixture_end(&f);
        return;
    }
    CHECK(test_git_in(&f, repo, (const char *const[]){"config", "user.email", "t@t", NULL}));
    CHECK(test_git_in(&f, repo, (const char *const[]){"config", "user.name", "t", NULL}));
    CHECK(test_git_in(&f, repo, (const char *const[]){"add", "a.txt", NULL}));
    CHECK(test_git_in(&f, repo, (const char *const[]){"commit", "-m", "init", NULL}));
    CHECK(test_write_file(&f.check, file, S("one\ntwo\nthree\n")));
    CHECK(editor_open(&f.ed, file, &err) == CX_OK);
    CHECK(test_read_file(&f.perm, S(EXAMPLES_DIR "/gitsigns.lua"), &code));
    if (start_code(&f, &plugins, "gs_ex", "gitsigns.lua", code)) {
        CHECK(loop_run(f.loop) == CX_OK);
        CHECK(f.ed.doc->decorations.signs >= 1);
        CHECK(screen_has(&f, "+", true));
        command(&f, "gitsigns_blame");
        CHECK(loop_run(f.loop) == CX_OK);
        CHECK(screen_has(&f, "t: init", true));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_builtin_ui_parts(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'builtin_ui',\n"
        "    setup = function()\n"
        "        cx.command('ui_notify_cmd', function()\n"
        "            cx.ui.notify('corner hello', 'warn')\n"
        "        end)\n"
        "        cx.command('ui_popup_cmd', function()\n"
        "            cx.ui.popup('popup body', { centred = true })\n"
        "        end)\n"
        "        cx.command('ui_prompt_cb', function()\n"
        "            cx.ui.prompt({ prompt = 'Ask:', default = 'pre' }, function(line)\n"
        "                cx.notify('prompt=' .. line)\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('ui_prompt_co', function()\n"
        "            cx.async(function()\n"
        "                local line = cx.ui.prompt('Co:')\n"
        "                cx.notify(line and ('co_p=' .. line) or 'co_p=nil')\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('ui_menu_cb', function()\n"
        "            cx.ui.menu({ items = { 'one', { text = 'two', val = 2 } } }, function(it, i)\n"
        "                cx.notify(('menu=%s:%d'):format(type(it) == 'table' and it.text or it, i))\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('ui_menu_co', function()\n"
        "            cx.async(function()\n"
        "                local it, idx = cx.ui.menu({ items = { 'alpha', 'beta' } })\n"
        "                cx.notify(it and ('co_m=' .. it .. ':' .. idx) or 'co_m=nil')\n"
        "            end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "hello world\n")) return;
    editor_resize(&f.ed, 60, 12);
    if (start_code(&f, &plugins, "bui", "bui.lua", str_from_cstr(CODE))) {
        command(&f, "ui_notify_cmd");
        CHECK(screen_has(&f, "corner hello", true));

        command(&f, "ui_popup_cmd");
        CHECK(f.ed.popup.shown && screen_has(&f, "popup body", true));
        press(&f, "esc");
        CHECK(!f.ed.popup.shown);

        command(&f, "ui_prompt_cb");
        CHECK(f.ed.mode == MODE_PROMPT);
        type(&f, "_ok");
        press(&f, "enter");
        CHECK(last_said(&f, "prompt=pre_ok"));

        command(&f, "ui_prompt_co");
        CHECK(f.ed.mode == MODE_PROMPT);
        press(&f, "esc");
        CHECK(plugins_tick(&plugins) && last_said(&f, "co_p=nil"));

        command(&f, "ui_menu_cb");
        CHECK(f.ed.menu.shown);
        press(&f, "down enter");
        CHECK(last_said(&f, "menu=two:2"));

        command(&f, "ui_menu_co");
        CHECK(f.ed.menu.shown);
        press(&f, "enter");
        CHECK(last_said(&f, "co_m=alpha:1"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_ui_window_widgets(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'win_test',\n"
        "    setup = function()\n"
        "        local last_render_calls = 0\n"
        "        local win = cx.ui.window({\n"
        "            id = 'big_list', kind = 'panel', side = 'bottom', size = 8,\n"
        "            title = 'BigList',\n"
        "            actions = { accept = 'enter', close = 'q' },\n"
        "        })\n"
        "        cx.command('open_big_list', function()\n"
        "            win:draw(function(ui)\n"
        "                ui.text('Header', 'keyword')\n"
        "                ui.separator('sep')\n"
        "                ui.progress(0.5, 'half')\n"
        "                ui.columns({ 10, 0 }, function(col)\n"
        "                    ui.text('L')\n"
        "                    col.next()\n"
        "                    ui.text('R')\n"
        "                end)\n"
        "                local row_calls = 0\n"
        "                local sel = ui.list(100000, function(i, cell)\n"
        "                    row_calls = row_calls + 1\n"
        "                    cell.text('item-' .. i)\n"
        "                end)\n"
        "                if row_calls > 0 then last_render_calls = row_calls end\n"
        "                if ui.action('accept') and sel then\n"
        "                    cx.notify(('picked=%d calls=%d'):format(sel, last_render_calls))\n"
        "                elseif ui.action('close') then\n"
        "                    win:close()\n"
        "                end\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('report_calls', function()\n"
        "            cx.notify('calls=' .. last_render_calls)\n"
        "        end)\n"
        "\n"
        "        local flt = cx.ui.window({\n"
        "            id = 'input_flt', kind = 'float', width = 30, height = 6,\n"
        "            title = 'Filter', actions = { accept = 'enter', close = 'esc' },\n"
        "        })\n"
        "        cx.command('open_flt', function()\n"
        "            flt:draw(function(ui)\n"
        "                local q = ui.input({ label = 'Q: ' })\n"
        "                if ui.action('accept') then\n"
        "                    cx.notify('q=' .. q)\n"
        "                    flt:close()\n"
        "                elseif ui.action('close') then\n"
        "                    flt:close()\n"
        "                end\n"
        "            end)\n"
        "        end)\n"
        "\n"
        "        local broken = cx.ui.window({ id = 'bad', kind = 'float', width = 20, height = 5 })\n"
        "        cx.command('open_bad', function()\n"
        "            broken:draw(function() error('boom in draw') end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "editor line\n")) return;
    editor_resize(&f.ed, 60, 16);
    if (start_code(&f, &plugins, "win", "win.lua", str_from_cstr(CODE))) {
        command(&f, "open_big_list");
        CHECK(screen_has(&f, "BigList", true) && screen_has(&f, "item-1", true));
        CHECK(screen_has(&f, "50%", true));
        // Virtualization check: 100,000 items rendered only ~3 visible rows!
        press(&f, "j j");
        CHECK(screen_has(&f, "item-3", true));
        press(&f, "enter");
        CHECK(last_said(&f, "picked=3 calls=3"));
        press(&f, "q");
        CHECK(screen_has(&f, "BigList", false));
        command(&f, "report_calls");
        CHECK(last_said(&f, "calls=3"));

        // Float with ui.input
        command(&f, "open_flt");
        CHECK(screen_has(&f, "Filter", true));
        type(&f, "abc");
        press(&f, "enter");
        CHECK(last_said(&f, "q=abc"));

        // Error in draw closes the broken window and leaves the editor intact.
        command(&f, "open_bad");
        CHECK(screen_has(&f, "editor line", true));
        CHECK(said(&f, "boom in draw"));
        press(&f, "d");
        CHECK(text_is(&f, "ditor line\n"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_example_file_tree(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/ft_dir/",
        ROOT "/ft_dir/sub/",
        ROOT "/ft_dir/sub/inner.txt=inside\n",
        ROOT "/ft_dir/top.txt=topfile\n",
    };
    static Fixture f;
    static Plugins plugins;
    Str cwd = {0}, root = {0}, code = {0};
    StrBuf wrapped;

    if (!start_with(&f, "start\n")) return;
    editor_resize(&f.ed, 80, 16);
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(os_cwd(&f.check, &cwd) == CX_OK);
    CHECK(path_join(&f.check, cwd, S(ROOT "/ft_dir"), &root) == CX_OK);
    CHECK(test_read_file(&f.perm, S(EXAMPLES_DIR "/file-tree.lua"), &code));
    // Wrap the example entry with opts.root pointing at our temporary directory.
    strbuf_init(&wrapped, &f.perm);
    CHECK(strbuf_appendf(&wrapped, "local e = (function()\n%.*s\nend)()\ne.opts = { root = [[%.*s]] }\nreturn e\n",
                         (int)code.len, (const char *)code.ptr, (int)root.len,
                         (const char *)root.ptr) == CX_OK);
    if (start_code(&f, &plugins, "ft_ex", "file_tree.lua", strbuf_str(&wrapped))) {
        command(&f, "file_tree_toggle");
        CHECK(screen_has(&f, "Files", true) && screen_has(&f, "sub/", true) &&
              screen_has(&f, "top.txt", true));
        // Move to top.txt (2nd row after sub/) and open it.
        press(&f, "j enter");
        CHECK(text_is(&f, "topfile\n"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_example_trouble(void) {
    static Fixture f;
    static Plugins plugins;
    Str code = {0};

    if (!start_with(&f, "ok\n// FIXME: broken\nend\n")) return;
    editor_resize(&f.ed, 80, 16);
    CHECK(test_read_file(&f.perm, S(EXAMPLES_DIR "/trouble.lua"), &code));
    if (start_code(&f, &plugins, "tr_ex", "trouble.lua", code)) {
        command(&f, "trouble_toggle");
        CHECK(screen_has(&f, "Trouble", true) && screen_has(&f, "FIXME: broken", true));
        press(&f, "enter");
        CHECK(f.ed.doc->selection.items[0].anchor == 6 &&
              f.ed.doc->selection.items[0].head == 12);
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_displaced_ui_coroutines(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'displace',\n"
        "    setup = function()\n"
        "        cx.command('pick_first', function()\n"
        "            cx.async(function()\n"
        "                local it = cx.ui.pick({ title = 'First', items = { 'a' } })\n"
        "                cx.notify('pick1=' .. tostring(it))\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('pick_second', function()\n"
        "            cx.ui.pick({ title = 'Second', items = { 'b' } }, function(it)\n"
        "                cx.notify('pick2=' .. it)\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('prompt_first', function()\n"
        "            cx.async(function()\n"
        "                local line = cx.ui.prompt('P1:')\n"
        "                cx.notify('prompt1=' .. tostring(line))\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('prompt_second', function()\n"
        "            cx.ui.prompt('P2:', function(line)\n"
        "                cx.notify('prompt2=' .. line)\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('menu_first', function()\n"
        "            cx.async(function()\n"
        "                local it = cx.ui.menu({ items = { 'm1' } })\n"
        "                cx.notify('menu1=' .. tostring(it))\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('menu_second', function()\n"
        "            cx.ui.menu({ items = { 'm2' } }, function(it)\n"
        "                cx.notify('menu2=' .. it)\n"
        "            end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    if (start_code(&f, &plugins, "displace", "displace.lua", str_from_cstr(CODE))) {
        command(&f, "pick_first");
        CHECK(f.ed.mode == MODE_PICKER);
        CHECK(run(&f, "pick_second", 0) == CX_OK);
        CHECK(f.ed.mode == MODE_PICKER);
        CHECK(plugins_tick(&plugins));
        CHECK(said(&f, "pick1=nil"));
        press(&f, "enter");
        CHECK(last_said(&f, "pick2=b"));

        command(&f, "prompt_first");
        CHECK(f.ed.mode == MODE_PROMPT);
        CHECK(run(&f, "prompt_second", 0) == CX_OK);
        CHECK(f.ed.mode == MODE_PROMPT);
        CHECK(plugins_tick(&plugins));
        CHECK(said(&f, "prompt1=nil"));
        type(&f, "ok");
        press(&f, "enter");
        CHECK(last_said(&f, "prompt2=ok"));

        command(&f, "menu_first");
        CHECK(f.ed.menu.shown);
        CHECK(run(&f, "menu_second", 0) == CX_OK);
        CHECK(f.ed.menu.shown);
        CHECK(plugins_tick(&plugins));
        CHECK(said(&f, "menu1=nil"));
        press(&f, "enter");
        CHECK(last_said(&f, "menu2=m2"));

        command(&f, "plugin-tasks");
        CHECK(last_said(&f, "No active plugin tasks"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_ui_window_pcall_and_nested_columns(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'pcall_win',\n"
        "    setup = function()\n"
        "        local win = cx.ui.window({\n"
        "            id = 'pcall_panel', kind = 'panel', side = 'bottom', size = 12,\n"
        "            title = 'PcallWin',\n"
        "        })\n"
        "        cx.command('open_pcall_win', function()\n"
        "            win:draw(function(ui)\n"
        "                local full_w = ui.width()\n"
        "                local ok1 = pcall(ui.columns, 2, function()\n"
        "                    ui.text('C1')\n"
        "                    error('col boom')\n"
        "                end)\n"
        "                assert(not ok1 and ui.width() == full_w)\n"
        "                ui.text('AFTER_COL')\n"
        "                ui.columns({ 20, 0 }, function(outer)\n"
        "                    local w1 = ui.width()\n"
        "                    ui.columns({ 8, 0 }, function(inner)\n"
        "                        ui.text('IN_L')\n"
        "                        inner.next()\n"
        "                        ui.text('IN_R')\n"
        "                    end)\n"
        "                    assert(ui.width() == w1)\n"
        "                    outer.next()\n"
        "                    ui.text('OUT_R')\n"
        "                end)\n"
        "                assert(ui.width() == full_w)\n"
        "                local ok2 = pcall(ui.list, 3, function(i)\n"
        "                    if i == 1 then error('list boom') end\n"
        "                end, { height = 2 })\n"
        "                assert(not ok2)\n"
        "                ui.text('AFTER_LIST')\n"
        "                local ok3 = pcall(ui.table, { 'H1', 'H2' }, 2, function(i)\n"
        "                    if i == 1 then error('table boom') end\n"
        "                end)\n"
        "                assert(not ok3)\n"
        "                ui.text('AFTER_TABLE')\n"
        "                local ok4 = pcall(ui.tree, { { id = 'n1', name = 'Root' } }, function()\n"
        "                    error('tree boom')\n"
        "                end)\n"
        "                assert(not ok4)\n"
        "                ui.text('AFTER_TREE')\n"
        "            end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 24);
    if (start_code(&f, &plugins, "pcall_win", "pcall_win.lua", str_from_cstr(CODE))) {
        command(&f, "open_pcall_win");
        CHECK(screen_has(&f, "PcallWin", true));
        CHECK(screen_has(&f, "AFTER_COL", true));
        CHECK(screen_has(&f, "IN_L", true) && screen_has(&f, "IN_R", true) &&
              screen_has(&f, "OUT_R", true));
        CHECK(screen_has(&f, "AFTER_LIST", true));
        CHECK(screen_has(&f, "AFTER_TABLE", true));
        CHECK(screen_has(&f, "AFTER_TREE", true));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_panel_focus_keys(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'panel_keys',\n"
        "    setup = function()\n"
        "        local win = cx.ui.window({\n"
        "            id = 'side_nav', kind = 'panel', side = 'left', size = 20,\n"
        "            title = 'SideNav',\n"
        "        })\n"
        "        cx.command('open_nav', function()\n"
        "            win:draw(function(ui)\n"
        "                ui.text('nav body')\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('panel_ping', function()\n"
        "            cx.notify('ping_ok focused=' .. tostring(win:focused()))\n"
        "        end)\n"
        "        cx.command('nav_focus', function() win:focus() end)\n"
        "        cx.command('nav_state', function()\n"
        "            cx.notify('focused=' .. tostring(win:focused()))\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "abc\n")) return;
    editor_resize(&f.ed, 80, 16);
    if (start_code(&f, &plugins, "panel_keys", "panel_keys.lua", str_from_cstr(CODE))) {
        command(&f, "open_nav");
        CHECK(screen_has(&f, "SideNav", true));
        command(&f, "panel_ping");
        CHECK(last_said(&f, "ping_ok focused=true"));

        press(&f, "C-w l");
        command(&f, "nav_state");
        CHECK(last_said(&f, "focused=false"));
        press(&f, "d");
        CHECK(text_is(&f, "bc\n"));

        command(&f, "nav_focus");
        command(&f, "nav_state");
        CHECK(last_said(&f, "focused=true"));
        press(&f, "C-w h");
        command(&f, "nav_state");
        CHECK(last_said(&f, "focused=false"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_fs_remove_dir_symlink(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/fs_sym/",
        ROOT "/fs_sym/target/",
        ROOT "/fs_sym/target/keep.txt=alive\n",
    };
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'fs_sym',\n"
        "    setup = function()\n"
        "        cx.command('rm_sym', function()\n"
        "            local ok, err = cx.fs.remove('" ROOT "/fs_sym/link')\n"
        "            assert(ok, tostring(err))\n"
        "            cx.notify('rm_sym ok')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;
    Status made;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    made = file_symlink(&f.check, S("target"), S(ROOT "/fs_sym/link"));
    if (made == CX_ERR_ACCESS) {
        fprintf(stderr, "  (this user may not make symbolic links: dir symlink remove skipped)\n");
        fixture_end(&f);
        return;
    }
    CHECK(made == CX_OK);
    if (made == CX_OK) {
        if (start_code(&f, &plugins, "fs_sym", "fs_sym.lua", str_from_cstr(CODE))) {
            command(&f, "rm_sym");
            CHECK(last_said(&f, "rm_sym ok"));
            CHECK(!file_is_link(&f.check, S(ROOT "/fs_sym/link")));
            CHECK(!dir_exists(&f.check, S(ROOT "/fs_sym/link")));
            CHECK(dir_exists(&f.check, S(ROOT "/fs_sym/target")));
            CHECK(test_file_is(&f.check, S(ROOT "/fs_sym/target/keep.txt"), S("alive\n")));
        }
        plugins_destroy(&plugins);
    }
    fixture_end(&f);
}

static void test_gc_synthesized_strings(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'gc_str',\n"
        "    setup = function()\n"
        "        cx.command('test_gc_str', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            local function synth(prefix, line)\n"
        "                return setmetatable({}, {\n"
        "                    __index = function(_, k)\n"
        "                        collectgarbage('collect')\n"
        "                        if k == 'from' then return { line, 1 } end\n"
        "                        if k == 'to' then return { line, 2 } end\n"
        "                        if k == 'text' then\n"
        "                            return prefix .. string.rep('z', 128) .. tostring(line)\n"
        "                        end\n"
        "                    end,\n"
        "                })\n"
        "            end\n"
        "            buf:edit({ synth('A', 1), synth('B', 2) })\n"
        "            local lines = buf:lines(1, 2)\n"
        "            assert(lines[1] == 'A' .. string.rep('z', 128) .. '1')\n"
        "            assert(lines[2] == 'B' .. string.rep('z', 128) .. '2')\n"
        "\n"
        "            local reg_src = setmetatable({}, {\n"
        "                __index = function(_, k)\n"
        "                    collectgarbage('collect')\n"
        "                    return 'REG_' .. string.rep('q', 128) .. tostring(k)\n"
        "                end,\n"
        "            })\n"
        "            cx.registers.set('z', { reg_src[1], reg_src[2] })\n"
        "            collectgarbage('collect')\n"
        "            local rv = cx.registers.get('z')\n"
        "            assert(#rv == 2 and rv[1] == 'REG_' .. string.rep('q', 128) .. '1' and\n"
        "                   rv[2] == 'REG_' .. string.rep('q', 128) .. '2')\n"
        "            cx.notify('gc_str ok')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "x\ny\n")) return;
    if (start_code(&f, &plugins, "gc_str", "gc_str.lua", str_from_cstr(CODE))) {
        command(&f, "test_gc_str");
        CHECK(last_said(&f, "gc_str ok"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_slow_loop_no_stale_api_call(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'slow_pure',\n"
        "    setup = function()\n"
        "        cx.command('slow_after_api', function()\n"
        "            cx.marks.namespace('probe')\n"
        "            cx.status.set('probe', 'ok')\n"
        "            local n = 0\n"
        "            while true do n = n + 1 end\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;
    isize i, kept;

    if (!start_with(&f, "text\n")) return;
    if (start_code(&f, &plugins, "slow_pure", "slow_pure.lua", str_from_cstr(CODE))) {
        f.ed.plugin_soft_ms = 5;
        f.ed.plugin_hard_ms = 25;
        command(&f, "slow_after_api");
        CHECK(said(&f, "Plugin slow_pure is slow:"));
        CHECK(logged(&f, "slow_pure", "has run for"));
        CHECK(!logged(&f, "slow_pure", "(in cx."));
        kept = num_min(f.ed.messages_said, EDITOR_MESSAGES_KEPT);
        for (i = 0; i < kept; i++) {
            CHECK(strstr(f.ed.messages[i].text, "(in cx.") == NULL);
        }
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

void test_api(void) {
    Arena scratch;
    CHECK(arena_init(&scratch, MB(1)) == CX_OK);
    CHECK(test_remove_all(&scratch, S(ROOT))); // whatever an earlier run left
    test_example_hello();
    test_example_entries();
    test_example_keys();
    test_example_saves();
    test_example_buffers();
    test_example_marks();
    test_example_status();
    test_example_print();
    test_buffer_handles();
    test_events();
    test_switched_off();
    test_new_events_and_buffers();
    test_sys_apis();
    test_async_and_process();
    test_ui_pick();
    test_example_todo_comments();
    test_example_gitsigns();
    test_builtin_ui_parts();
    test_ui_window_widgets();
    test_example_file_tree();
    test_example_trouble();
    test_displaced_ui_coroutines();
    test_ui_window_pcall_and_nested_columns();
    test_panel_focus_keys();
    test_fs_remove_dir_symlink();
    test_gc_synthesized_strings();
    test_slow_loop_no_stale_api_call();
    CHECK(test_remove_all(&scratch, S(ROOT)));
    arena_destroy(&scratch);
}
