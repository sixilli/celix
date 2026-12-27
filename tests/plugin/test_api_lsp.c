// Tests for plugin diagnostics and raw LSP requests (api_lsp.c).
#include "plugin/api_internal.h"

#include "core/str.h"
#include "core/strbuf.h"
#include "editor/language_servers.h"
#include "platform/file.h"

#include "plugin_fixture.h"

#define ROOT "api_lsp_test"
#define RUNTIME ROOT "/runtime"
#define PROBE ROOT "/probe.stand"
#define PATIENCE_MS 20000

typedef struct LspWaiting {
    Loop *loop;
} LspWaiting;

static void on_lsp_wake(void *user) {
    LspWaiting *w = user;
    if (w->loop) loop_stop(w->loop);
}

static Str lasting(Fixture *f, const char *text) {
    Str copy = {0};
    CHECK(str_copy(&f->perm, str_from_cstr(text), &copy) == CX_OK);
    return copy;
}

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

typedef bool (*LspCondition)(Fixture *f);

static bool await_lsp(Fixture *f, Plugins *p, LspWaiting *w, LspCondition done) {
    TestTimeout limit;
    Grid g;
    ViewCursor cursor = {0, 0, false};
    if (!test_timeout_start(&limit, w->loop, PATIENCE_MS)) return false;
    if (!draw(f, &g, &cursor)) return false;
    while (!done(f) && !limit.expired) {
        loop_turn(w->loop);
        plugins_tick(p);
        if (!draw(f, &g, &cursor)) break;
    }
    test_timeout_cancel(&limit);
    return done(f);
}

static bool server_opened(Fixture *f) {
    const BufferServer *bs = &f->ed.buffer->server;
    if (bs->count == 0) return false;
    return bs->links[0].server->client.state == LSP_READY &&
           bs->links[0].opened == bs->links[0].server->generation;
}

static bool has_message_part(const Fixture *f, const char *part) {
    isize i, kept = num_min(f->ed.messages_said, EDITOR_MESSAGES_KEPT);
    for (i = 0; i < kept; i++) {
        if (strstr(f->ed.messages[i].text, part)) return true;
    }
    return false;
}

static bool has_cb_ok(Fixture *f) {
    return has_message_part(f, "cb=plain words");
}

static bool has_co_ok(Fixture *f) {
    return has_message_part(f, "co=plain words");
}

static bool has_null_ok(Fixture *f) {
    return has_message_part(f, "null_ok");
}

static bool has_err_ok(Fixture *f) {
    return has_message_part(f, "err=index not built");
}

static bool open_lsp_probe(Fixture *f, LspWaiting *w, const char *manner) {
    StrBuf toml;
    Status st;
    if (!fixture_start(f)) return false;
    editor_resize(&f->ed, 90, 10);
    st = dir_create(&f->check, S(ROOT));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    st = dir_create(&f->check, S(RUNTIME));
    CHECK(st == CX_OK || st == CX_ERR_EXISTS);
    strbuf_init(&toml, &f->check);
    CHECK(strbuf_appendf(&toml, "[stand]\nfile-types = [\"stand\"]\nlanguage-server = ['%s', '%s']\n",
                         TEST_LSP_SERVER_PATH, manner) == CX_OK);
    CHECK(test_write_file(&f->check, S(RUNTIME "/languages.toml"), strbuf_str(&toml)));
    CHECK(test_write_file(&f->check, S(PROBE), S("int a;\nint b;\nint c;\n")));
    if (!fixture_attach_loop(f, on_lsp_wake, w)) return false;
    w->loop = f->loop;
    CHECK(editor_add_runtime_dir(&f->ed, S(RUNTIME)) == CX_OK);
    command(f, "o " PROBE);
    f->ed.use_language_servers = true;
    return true;
}

static void test_diagnostics_api(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "local diag_events = 0\n"
        "return {\n"
        "    name = 'diag_test',\n"
        "    setup = function()\n"
        "        local ns1 = cx.diagnostics.namespace('linter')\n"
        "        local ns1_again = cx.diagnostics.namespace('linter')\n"
        "        local ns2 = cx.diagnostics.namespace('checker')\n"
        "        assert(ns1 == ns1_again and ns1 ~= ns2 and ns1 >= 1000)\n"
        "        cx.on('diagnostics_changed', function(ev)\n"
        "            if ev.buffer then diag_events = diag_events + 1 end\n"
        "        end)\n"
        "        cx.command('diag_check', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            buf:set_diagnostics(ns1, {\n"
        "                { from = { 1, 1 }, to = { 1, 4 }, severity = 'error',\n"
        "                  message = 'bad int', source = 'lint', code = 'E01' },\n"
        "                { line = 2, col = 5, end_col = 6, severity = 'warning',\n"
        "                  message = 'unused b' },\n"
        "            })\n"
        "            buf:set_diagnostics(ns2, {\n"
        "                { line = 3, severity = 'hint', message = 'style note' },\n"
        "            })\n"
        "            local list = buf:diagnostics()\n"
        "            local via_mod = cx.diagnostics.get(buf)\n"
        "            assert(#list == 3 and #via_mod == 3)\n"
        "            assert(list[1].severity == 'error' and list[1].message == 'bad int'\n"
        "                   and list[1].source == 'lint' and list[1].code == 'E01'\n"
        "                   and list[1].from[1] == 1 and list[1].from[2] == 1\n"
        "                   and list[1].to[1] == 1 and list[1].to[2] == 4)\n"
        "            assert(list[2].severity == 'warning' and list[2].message == 'unused b'\n"
        "                   and list[2].source == 'diag_test' and list[2].code == ''\n"
        "                   and list[2].from[1] == 2 and list[2].from[2] == 5\n"
        "                   and list[2].to[1] == 2 and list[2].to[2] == 6)\n"
        "            assert(list[3].severity == 'hint' and list[3].message == 'style note'\n"
        "                   and list[3].from[1] == 3 and list[3].to[1] == 3)\n"
        "            buf:clear_diagnostics(ns1)\n"
        "            local after = buf:diagnostics()\n"
        "            assert(#after == 1 and after[1].message == 'style note')\n"
        "            cx.notify('diag_ok')\n"
        "        end)\n"
        "        cx.command('diag_ev_count', function()\n"
        "            cx.notify('events=' .. diag_events)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "int a;\nint b;\nint c;\n")) return;
    if (start_code(&f, &plugins, "diag", "diag.lua", str_from_cstr(CODE))) {
        command(&f, "diag_check");
        CHECK(last_said(&f, "diag_ok"));
        CHECK(f.ed.doc->diagnostics.count == 1);
        CHECK(plugins_tick(&plugins));
        command(&f, "diag_ev_count");
        CHECK(last_said(&f, "events=3"));
    }
    // Destroying plugins calls api_lsp_drop and clears plugin diagnostics.
    plugins_destroy(&plugins);
    CHECK(f.ed.doc->diagnostics.count == 0);
    fixture_end(&f);
}

static void test_diagnostics_reentrant(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/reentrant/",
        ROOT "/reentrant/sample.txt=alpha beta\ngamma delta\nepsilon zeta\neta theta\n",
    };
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'diag_reentrant',\n"
        "    setup = function()\n"
        "        local ns = cx.diagnostics.namespace('reentrant')\n"
        "        cx.command('diag_reentrant_check', function()\n"
        "            local buf = cx.buffer.open('" ROOT "/reentrant/sample.txt')\n"
        "            local index_calls = 0\n"
        "            local specs = {\n"
        "                { from = { 1, 1 }, to = { 1, 6 }, severity = 'error',\n"
        "                  message = 'first issue', source = 'src_one', code = 'E01' },\n"
        "                { from = { 2, 1 }, to = { 2, 6 }, severity = 'warning',\n"
        "                  message = 'second issue', source = 'src_two', code = 'E02' },\n"
        "                { line = 3, col = 1, end_col = 8, severity = 'info',\n"
        "                  message = 'third issue', source = 'src_three', code = 'E03' },\n"
        "                { line = 4, col = 5, end_col = 10, severity = 'hint',\n"
        "                  message = 'fourth issue', source = 'src_four', code = 'E04' },\n"
        "            }\n"
        "            local items = {}\n"
        "            for i, spec in ipairs(specs) do\n"
        "                items[i] = setmetatable({}, {\n"
        "                    __index = function(_, key)\n"
        "                        index_calls = index_calls + 1\n"
        "                        local pad = string.rep('z', 96)\n"
        "                        local dec = cx.json.decode(\n"
        "                            '{\"n\":' .. i .. ',\"pad\":\"' .. pad .. '\"}'\n"
        "                        )\n"
        "                        assert(dec.n == i)\n"
        "                        assert(cx.fs.exists('" ROOT "/reentrant/sample.txt') == true)\n"
        "                        local u = buf:uri()\n"
        "                        assert(type(u) == 'string' and u:sub(1, 7) == 'file://')\n"
        "                        collectgarbage('collect')\n"
        "                        local v = spec[key]\n"
        "                        if key == 'message' then\n"
        "                            return v .. ' ' .. string.rep(tostring(i), 48)\n"
        "                        end\n"
        "                        if type(v) == 'string' then\n"
        "                            return string.sub(v .. '!', 1, #v)\n"
        "                        end\n"
        "                        return v\n"
        "                    end,\n"
        "                })\n"
        "            end\n"
        "            buf:set_diagnostics(ns, items)\n"
        "            assert(index_calls >= 16)\n"
        "            local list = buf:diagnostics()\n"
        "            assert(#list == 4)\n"
        "            local expected = {\n"
        "                { { 1, 1 }, { 1, 6 }, 'error', 'first issue', 'src_one', 'E01' },\n"
        "                { { 2, 1 }, { 2, 6 }, 'warning', 'second issue', 'src_two', 'E02' },\n"
        "                { { 3, 1 }, { 3, 8 }, 'info', 'third issue', 'src_three', 'E03' },\n"
        "                { { 4, 5 }, { 4, 10 }, 'hint', 'fourth issue', 'src_four', 'E04' },\n"
        "            }\n"
        "            for i, e in ipairs(expected) do\n"
        "                local d = list[i]\n"
        "                assert(d.from[1] == e[1][1] and d.from[2] == e[1][2])\n"
        "                assert(d.to[1] == e[2][1] and d.to[2] == e[2][2])\n"
        "                assert(d.severity == e[3])\n"
        "                assert(d.message == e[4] .. ' ' .. string.rep(tostring(i), 48))\n"
        "                assert(d.source == e[5])\n"
        "                assert(d.code == e[6])\n"
        "            end\n"
        "            cx.notify('reentrant_ok')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "scratch\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    if (start_code(&f, &plugins, "reentrant_plug", "reentrant.lua", str_from_cstr(CODE))) {
        command(&f, "diag_reentrant_check");
        CHECK(last_said(&f, "reentrant_ok"));
        CHECK(f.ed.doc->diagnostics.count == 4);
    }
    plugins_destroy(&plugins);
    CHECK(f.ed.doc->diagnostics.count == 0);
    fixture_end(&f);
}

static void test_uri_and_no_server(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/uri_dir/",
        ROOT "/uri_dir/sample.txt=hello\n",
    };
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'uri_test',\n"
        "    setup = function()\n"
        "        cx.command('uri_check', function()\n"
        "            local scratch = cx.buffer.current()\n"
        "            assert(scratch:uri() == nil)\n"
        "            local ok, cb_err = scratch:lsp_request('textDocument/hover', {}, function() end)\n"
        "            assert(ok == false and cb_err == 'no language server attached')\n"
        "            local fbuf = cx.buffer.open('" ROOT "/uri_dir/sample.txt')\n"
        "            local u = fbuf:uri()\n"
        "            assert(type(u) == 'string' and u:sub(1, 7) == 'file://' and u:find('sample.txt'))\n"
        "            cx.async(function()\n"
        "                local res, co_err = fbuf:lsp_request('textDocument/hover', {})\n"
        "                assert(res == nil and co_err == 'no language server attached')\n"
        "                cx.notify('uri_ok')\n"
        "            end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "scratch\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    if (start_code(&f, &plugins, "uri", "uri.lua", str_from_cstr(CODE))) {
        command(&f, "uri_check");
        CHECK(last_said(&f, "uri_ok"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_lsp_request_good(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'lsp_good',\n"
        "    setup = function()\n"
        "        cx.command('req_cb', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            local ok = buf:lsp_request('textDocument/hover', {\n"
        "                textDocument = { uri = buf:uri() },\n"
        "                position = { line = 1, character = 0 },\n"
        "            }, function(res, err)\n"
        "                assert(err == nil and res and res.contents)\n"
        "                cx.notify('cb=' .. res.contents.value)\n"
        "            end)\n"
        "            assert(ok == true)\n"
        "        end)\n"
        "        cx.command('req_co', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            cx.async(function()\n"
        "                local res, err = buf:lsp_request('textDocument/hover', {\n"
        "                    textDocument = { uri = buf:uri() },\n"
        "                    position = { line = 1, character = 0 },\n"
        "                }, { timeout_ms = 10000 })\n"
        "                assert(err == nil and res and res.contents)\n"
        "                cx.notify('co=' .. res.contents.value)\n"
        "            end)\n"
        "        end)\n"
        "        cx.command('req_null', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            cx.async(function()\n"
        "                local res, err = buf:lsp_request('textDocument/hover', {\n"
        "                    textDocument = { uri = buf:uri() },\n"
        "                    position = { line = 0, character = 0 },\n"
        "                })\n"
        "                assert(err == nil and res == cx.json.null)\n"
        "                cx.notify('null_ok')\n"
        "            end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;
    LspWaiting w = {0};

    if (!open_lsp_probe(&f, &w, "good")) return;
    if (start_code(&f, &plugins, "good", "good.lua", str_from_cstr(CODE))) {
        CHECK(await_lsp(&f, &plugins, &w, server_opened));
        command(&f, "req_cb");
        CHECK(await_lsp(&f, &plugins, &w, has_cb_ok));
        command(&f, "req_co");
        CHECK(await_lsp(&f, &plugins, &w, has_co_ok));
        command(&f, "req_null");
        CHECK(await_lsp(&f, &plugins, &w, has_null_ok));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

static void test_lsp_request_error(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'lsp_err',\n"
        "    setup = function()\n"
        "        cx.command('req_err', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            cx.async(function()\n"
        "                local res, err = buf:lsp_request('textDocument/definition', {\n"
        "                    textDocument = { uri = buf:uri() },\n"
        "                    position = { line = 1, character = 0 },\n"
        "                })\n"
        "                assert(res == nil and type(err) == 'string')\n"
        "                cx.notify('err=' .. err)\n"
        "            end)\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;
    LspWaiting w = {0};

    if (!open_lsp_probe(&f, &w, "error")) return;
    if (start_code(&f, &plugins, "err", "err.lua", str_from_cstr(CODE))) {
        CHECK(await_lsp(&f, &plugins, &w, server_opened));
        command(&f, "req_err");
        CHECK(await_lsp(&f, &plugins, &w, has_err_ok));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

void test_api_lsp(void) {
    Arena scratch;
    CHECK(arena_init(&scratch, MB(1)) == CX_OK);
    CHECK(test_remove_all(&scratch, S(ROOT)));
    test_diagnostics_api();
    test_diagnostics_reentrant();
    test_uri_and_no_server();
    test_lsp_request_good();
    test_lsp_request_error();
    CHECK(test_remove_all(&scratch, S(ROOT)));
    arena_destroy(&scratch);
}
