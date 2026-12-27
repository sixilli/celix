// Plugin API tests for syntax tree inspection and ad-hoc tree-sitter queries:
// buf:syntax_node, celix.syntax_node navigation, and buf:syntax_query.
#include "plugin/api_internal.h"

#include "plugin_fixture.h"

#define ROOT "api_syntax_test"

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

// Node lookup, parent/child/sibling traversal, unnamed tokens, and range spans.
static void test_syntax_node_navigation(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/nav/",
        ROOT "/nav/sample.c=int add(int a, int b) { /* sum */ return a + b; }\n",
    };
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'syntax_nav',\n"
        "    setup = function()\n"
        "        cx.command('probe_nav', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            local n = buf:syntax_node({ 1, 5 })\n"
        "            assert(n ~= nil)\n"
        "            assert(n.type == 'identifier')\n"
        "            assert(n:text() == 'add')\n"
        "            assert(n.named == true and n.has_error == false and n.missing == false)\n"
        "            assert(n.from[1] == 1 and n.from[2] == 5)\n"
        "            assert(n.to[1] == 1 and n.to[2] == 8)\n"
        "\n"
        "            local p = n:parent()\n"
        "            assert(p and p.type == 'function_declarator')\n"
        "            assert(p:text() == 'add(int a, int b)')\n"
        "            local fn = p:parent()\n"
        "            assert(fn and fn.type == 'function_definition')\n"
        "            local root = fn:parent()\n"
        "            assert(root and root.type == 'translation_unit')\n"
        "            assert(root:parent() == nil)\n"
        "\n"
        "            local kids = p:children()\n"
        "            assert(#kids == 2)\n"
        "            assert(kids[1] == n)\n"
        "            assert(kids[2].type == 'parameter_list')\n"
        "            assert(kids[1]:next_sibling() == kids[2])\n"
        "            assert(kids[2]:prev_sibling() == kids[1])\n"
        "            assert(kids[1]:prev_sibling() == nil)\n"
        "            assert(kids[2]:next_sibling() == nil)\n"
        "\n"
        "            local lparen = buf:syntax_node({ 1, 8 }, { named = false })\n"
        "            assert(lparen and lparen.type == '(' and lparen:text() == '(')\n"
        "            assert(lparen.named == false)\n"
        "            assert(lparen:parent().type == 'parameter_list')\n"
        "\n"
        "            local plus = buf:syntax_node({ 1, 44 }, { named = false })\n"
        "            assert(plus and plus.type == '+' and plus:text() == '+')\n"
        "            assert(plus.named == false)\n"
        "            local bin = plus:parent()\n"
        "            assert(bin and bin.type == 'binary_expression')\n"
        "            assert(#bin:children() == 2 and #bin:children(false) == 3)\n"
        "\n"
        "            local span = buf:syntax_node({ 1, 42 }, { to = { 1, 47 } })\n"
        "            assert(span and span.type == 'binary_expression' and span:text() == 'a + b')\n"
        "            cx.notify('nav ok')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    if (start_code(&f, &plugins, "nav", "nav.lua", str_from_cstr(CODE))) {
        command(&f, "o " ROOT "/nav/sample.c");
        command(&f, "probe_nav");
        CHECK(last_said(&f, "nav ok"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// Ad-hoc tree-sitter queries, line-range filtering, predicates, and errors.
static void test_syntax_query_and_errors(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/qry/",
        ROOT "/qry/multi.c="
             "int add(int a, int b) { /* sum */ return a + b; }\n"
             "int sub(int x, int y) { /* diff */ return x - y; }\n",
    };
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'syntax_qry',\n"
        "    setup = function()\n"
        "        cx.command('probe_qry', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            local scm = '(function_declarator declarator: (identifier) @fn) (comment) @cmt'\n"
        "            local all = buf:syntax_query(scm)\n"
        "            assert(#all == 4)\n"
        "            assert(all[1].capture == 'fn' and all[1].type == 'identifier')\n"
        "            assert(all[1].text == 'add' and all[1].pattern == 1)\n"
        "            assert(all[1].from[1] == 1 and all[1].from[2] == 5)\n"
        "            assert(all[1].to[1] == 1 and all[1].to[2] == 8)\n"
        "            assert(all[2].capture == 'cmt' and all[2].type == 'comment')\n"
        "            assert(all[2].text == '/* sum */' and all[2].pattern == 2)\n"
        "            assert(all[3].capture == 'fn' and all[3].text == 'sub' and all[3].pattern == 1)\n"
        "            assert(all[3].from[1] == 2 and all[3].from[2] == 5)\n"
        "            assert(all[4].capture == 'cmt' and all[4].text == '/* diff */' and all[4].pattern == 2)\n"
        "\n"
        "            local line2 = buf:syntax_query(scm, 2, 2)\n"
        "            assert(#line2 == 2)\n"
        "            assert(line2[1].text == 'sub' and line2[1].from[1] == 2)\n"
        "            assert(line2[2].text == '/* diff */' and line2[2].from[1] == 2)\n"
        "\n"
        "            local line1_cmt = buf:syntax_query('(comment) @cmt', 1, 1)\n"
        "            assert(#line1_cmt == 1 and line1_cmt[1].text == '/* sum */')\n"
        "\n"
        "            local eq_res = buf:syntax_query('((identifier) @id (#eq? @id \"add\"))')\n"
        "            assert(#eq_res == 1 and eq_res[1].text == 'add')\n"
        "\n"
        "            local re_res = buf:syntax_query('((identifier) @id (#match? @id \"^[xy]$\"))')\n"
        "            assert(#re_res == 4 and re_res[1].text == 'x' and re_res[2].text == 'y')\n"
        "\n"
        "            local ok1, err1 = pcall(buf.syntax_query, buf, '(not_a_real_node_xyz) @x')\n"
        "            assert(not ok1 and type(err1) == 'string' and err1:find('unknown node type', 1, true))\n"
        "\n"
        "            local ok2, err2 = pcall(buf.syntax_query, buf, '((identifier)')\n"
        "            assert(not ok2 and type(err2) == 'string' and err2:find('syntax error', 1, true))\n"
        "            cx.notify('qry ok')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    if (start_code(&f, &plugins, "qry", "qry.lua", str_from_cstr(CODE))) {
        command(&f, "o " ROOT "/qry/multi.c");
        command(&f, "probe_qry");
        CHECK(last_said(&f, "qry ok"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// Plain-text buffer with no language/grammar returns nil and empty results.
static void test_syntax_plain_text(void) {
    static const char *const CODE =
        "local cx = require('celix')\n"
        "return {\n"
        "    name = 'syntax_plain',\n"
        "    setup = function()\n"
        "        cx.command('probe_plain', function()\n"
        "            local buf = cx.buffer.current()\n"
        "            assert(buf:syntax_node({ 1, 1 }) == nil)\n"
        "            local res = buf:syntax_query('(identifier) @id')\n"
        "            assert(type(res) == 'table' and #res == 0)\n"
        "            cx.notify('plain ok')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static Fixture f;
    static Plugins plugins;

    if (!start_with(&f, "just plain text\n")) return;
    if (start_code(&f, &plugins, "plain", "plain.lua", str_from_cstr(CODE))) {
        command(&f, "probe_plain");
        CHECK(last_said(&f, "plain ok"));
    }
    plugins_destroy(&plugins);
    fixture_end(&f);
}

void test_api_syntax(void) {
    Arena scratch;
    CHECK(arena_init(&scratch, MB(1)) == CX_OK);
    CHECK(test_remove_all(&scratch, S(ROOT)));
    test_syntax_node_navigation();
    test_syntax_query_and_errors();
    test_syntax_plain_text();
    CHECK(test_remove_all(&scratch, S(ROOT)));
    arena_destroy(&scratch);
}
