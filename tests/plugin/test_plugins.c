#include "plugin/plugins.h"

#include "platform/file.h"

#include "plugin_fixture.h"

#define ROOT "plugin_test"
#define PATHS(name)                                                            \
    {S_INIT(ROOT "/" name "/plugins"), S_INIT(ROOT "/" name "/installed"),     \
     S_INIT(ROOT "/" name "/plugins.log")}

// A plugin of the user's own, with no trigger: it is loaded when the files
// have been read, and its command is a command like any other.
static void test_command_runs(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/run/",
        ROOT "/run/plugins/",
        ROOT "/run/plugins/hello.lua="
             "local cx = require('celix')\n"
             "return {\n"
             "    opts = { who = 'world' },\n"
             "    setup = function(opts)\n"
             "        cx.command('hello_say', { doc = 'Say hello' }, function(ctx)\n"
             "            cx.notify('hello ' .. opts.who .. ' x' .. ctx.count .. ' api ' ..\n"
             "                      cx.version.api .. ' ' .. type(cx.version.celix))\n"
             "        end)\n"
             "    end,\n"
             "}\n",
    };
    static const PluginsPaths DIRS = PATHS("run");
    static Fixture f;
    static Plugins plugins;
    Err err = {0};
    isize id;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &DIRS, &err) == CX_OK);
    CHECK(plugins.interp.lua != NULL && plugins.files == 1 && plugins.problems == 0);
    CHECK(plugins.list.len == 1 && state_is(&plugins, "hello", PLUGIN_LOADED));

    id = command_lookup(&f.ed, S("hello_say"));
    CHECK(id >= 0 && strcmp(command_info(&f.ed, id).doc, "Say hello") == 0);
    CHECK(run(&f, "hello_say", 3) == CX_OK && last_said(&f, "hello world x3 api 0 string"));

    // Gone with the plugins, and the editor none the worse.
    plugins_destroy(&plugins);
    CHECK(command_lookup(&f.ed, S("hello_say")) < 0);
    press(&f, "d");
    CHECK(text_is(&f, "ext\n"));
    fixture_end(&f);
}

// Entries with triggers: reading them registers their commands and binds
// their keys, and runs none of their code until the first use. A file may
// hold a list; a plugin with an address is loaded from where it is
// installed, and one that is not installed is named and passed over.
static void test_lazy_loading(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/lazy/",
        ROOT "/lazy/plugins/",
        ROOT "/lazy/plugins/all.lua="
             "return {\n"
             "    { name = 'lazy', cmd = { { 'lazy_run', doc = 'Run lazily' } },\n"
             "      keys = { { 'normal', 'space z z', 'lazy_run', doc = 'Lazy run' } },\n"
             "      setup = function()\n"
             "          local cx = require('celix')\n"
             "          loads = (loads or 0) + 1\n"
             "          cx.notify('lazy is loading')\n"
             "          cx.command('lazy_run', function()\n"
             "              cx.notify('lazy ran, loads ' .. loads)\n"
             "          end)\n"
             "      end },\n"
             "    { 'https://example.org/someone/tree.celix', rev = '9ab2', cmd = 'tree_toggle',\n"
             "      opts = { side = 'left' } },\n"
             "    { 'https://example.org/someone/absent.git', rev = '1', cmd = 'absent_run' },\n"
             "}\n",
        ROOT "/lazy/installed/",
        ROOT "/lazy/installed/tree.celix/",
        ROOT "/lazy/installed/tree.celix/lua/",
        ROOT "/lazy/installed/tree.celix/lua/tree/",
        ROOT "/lazy/installed/tree.celix/lua/tree/init.lua="
             "local cx = require('celix')\n"
             "local shared = require('tree.shared')\n"
             "return { setup = function(opts)\n"
             "    cx.command('tree_toggle', { doc = 'Toggle tree' }, function()\n"
             "        cx.notify('tree on the ' .. opts.side .. shared.mark)\n"
             "    end)\n"
             "end }\n",
        ROOT "/lazy/installed/tree.celix/lua/tree/shared.lua=return { mark = '!' }\n",
    };
    static const PluginsPaths DIRS = PATHS("lazy");
    static Fixture f;
    static Plugins plugins;
    Err err = {0};
    StrBuf report;
    isize id;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &DIRS, &err) == CX_OK);
    CHECK(plugins.list.len == 3 && plugins.problems == 0);
    CHECK(state_is(&plugins, "lazy", PLUGIN_WAITING));
    CHECK(state_is(&plugins, "tree.celix", PLUGIN_WAITING));
    CHECK(state_is(&plugins, "absent", PLUGIN_MISSING));
    CHECK(last_said(&f, "Plugin absent is not installed"));
    CHECK(command_lookup(&f.ed, S("absent_run")) < 0);

    // The key loads the plugin and runs what it registered; again, and it
    // only runs.
    id = command_lookup(&f.ed, S("lazy_run"));
    CHECK(id >= 0 && strcmp(command_info(&f.ed, id).doc, "Run lazily") == 0);
    press(&f, "space z z");
    CHECK(state_is(&plugins, "lazy", PLUGIN_LOADED) && said(&f, "lazy is loading"));
    CHECK(last_said(&f, "lazy ran, loads 1"));
    CHECK(command_lookup(&f.ed, S("lazy_run")) == id);

    // A reload of the configuration takes the keymaps back to the
    // defaults; the entries' keys are bound again.
    CHECK(load_config(&f, ""));
    CHECK(plugins_tick(&plugins));
    f.ed.message[0] = 0;
    press(&f, "space z z");
    CHECK(message_text(&f, "lazy ran, loads 1"));

    // From where it is installed, with a module of its own beside it.
    CHECK(run(&f, "tree_toggle", 0) == CX_OK && last_said(&f, "tree on the left!"));
    id = command_lookup(&f.ed, S("tree_toggle"));
    CHECK(id >= 0 && strcmp(command_info(&f.ed, id).doc, "Toggle tree") == 0);
    CHECK(plugins.commands.len == 2);

    strbuf_init(&report, &f.check);
    CHECK(plugins_report(&plugins, &report) == CX_OK);
    CHECK(str_find(strbuf_str(&report), S("found     3 in 1 files")) >= 0);
    CHECK(str_find(strbuf_str(&report), S("NOT INSTALLED")) >= 0);
    CHECK(str_find(strbuf_str(&report), S("tree.celix")) >= 0);

    plugins_destroy(&plugins);
    fixture_end(&f);
}

// What is wrong with a file, an entry or a plugin's code stops that one
// thing: it is counted or switched off and named, in the log with its
// stack, and the rest carries on.
static void test_failures(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/fail/",
        ROOT "/fail/plugins/",
        ROOT "/fail/plugins/a_syntax.lua=return {\n",
        ROOT "/fail/plugins/b_top.lua="
             "require('celix').command('stray', function() end)\nreturn {}\n",
        ROOT "/fail/plugins/c_lazy.lua="
             "return { name = 'broken', cmd = 'broken_run',\n"
             "         setup = function() error('boom') end }\n",
        ROOT "/fail/plugins/d_eager.lua="
             "return { name = 'eager_bad', setup = function() local t = nil; return t.x end }\n",
        ROOT "/fail/plugins/e_list.lua="
             "return { { name = 'no_setup' }, 42,\n"
             "    { name = 'fine',\n"
             "      setup = function() require('celix').notify('fine loaded') end } }\n",
    };
    static const PluginsPaths DIRS = PATHS("fail");
    static Fixture f;
    static Plugins plugins;
    Err err = {0};
    Str log;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &DIRS, &err) == CX_OK);
    CHECK(plugins.files == 5 && plugins.problems == 4);
    CHECK(strstr(plugins.first_problem, "a_syntax.lua") != NULL);
    CHECK(command_lookup(&f.ed, S("stray")) < 0);

    CHECK(state_is(&plugins, "eager_bad", PLUGIN_FAILED));
    CHECK(said(&f, "Plugin eager_bad is switched off") && said(&f, "d_eager.lua:1:"));
    CHECK(state_is(&plugins, "fine", PLUGIN_LOADED) && said(&f, "fine loaded"));

    // The lazy one fails at its first use, once; after that its command
    // says why it does nothing.
    CHECK(state_is(&plugins, "broken", PLUGIN_WAITING));
    CHECK(run(&f, "broken_run", 0) == CX_ERR_PLUGIN);
    CHECK(state_is(&plugins, "broken", PLUGIN_FAILED));
    CHECK(last_said(&f, "Plugin broken is switched off") && last_said(&f, "boom"));
    CHECK(run(&f, "broken_run", 0) == CX_ERR_UNSUPPORTED);
    CHECK(last_said(&f, "Plugin broken is switched off"));

    press(&f, "d");
    CHECK(text_is(&f, "ext\n"));

    // The log has it all, and `:plugin-log` opens it.
    arena_reset(&f.check);
    CHECK(test_read_file(&f.check, DIRS.log, &log));
    CHECK(str_find(log, S("broken: load:")) >= 0 && str_find(log, S("boom")) >= 0);
    CHECK(str_find(log, S("stack traceback")) >= 0);
    CHECK(str_find(log, S("cx.command: only a plugin's code may call it")) >= 0);
    command(&f, "plugin-log");
    CHECK(str_ends_with(f.ed.doc->path, S("plugins.log")));

    plugins_destroy(&plugins);
    fixture_end(&f);
}

// The time allowances: a slow call is said once; one that never ends is
// stopped, even where it catches the error, and a plugin stopped
// PLUGINS_STRIKES times is switched off.
static void test_time_allowance(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/time/",
        ROOT "/time/plugins/",
        ROOT "/time/plugins/time.lua="
             "local cx = require('celix')\n"
             "return {\n"
             "    { name = 'slow', setup = function()\n"
             "        local start = os.clock()\n"
             "        while os.clock() - start < 0.03 do end\n"
             "    end },\n"
             "    { name = 'spinner', setup = function()\n"
             "        cx.command('spin', function() while true do end end)\n"
             "        cx.command('spin_caught', function()\n"
             "            while true do pcall(function() while true do end end) end\n"
             "        end)\n"
             "    end },\n"
             "}\n",
    };
    static const PluginsPaths DIRS = PATHS("time");
    static Fixture f;
    static Plugins plugins;
    Err err = {0};
    Str log;
    const Plugin *spinner;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    f.ed.plugin_soft_ms = 5;
    f.ed.plugin_hard_ms = 0;
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &DIRS, &err) == CX_OK);
    CHECK(state_is(&plugins, "slow", PLUGIN_LOADED) && said(&f, "Plugin slow is slow"));
    arena_reset(&f.check);
    CHECK(test_read_file(&f.check, DIRS.log, &log));
    CHECK(str_find(log, S("slow: load has run for")) >= 0);

    f.ed.plugin_soft_ms = 0;
    f.ed.plugin_hard_ms = 30;
    spinner = plugin_called(&plugins, "spinner");
    CHECK(spinner != NULL);
    if (spinner) {
        CHECK(run(&f, "spin", 0) == CX_ERR_TIMEOUT);
        CHECK(last_said(&f, "spinner: ") && last_said(&f, "stopped after"));
        CHECK(spinner->state == PLUGIN_LOADED && spinner->strikes == 1);
        CHECK(run(&f, "spin_caught", 0) == CX_ERR_TIMEOUT && spinner->strikes == 2);
        CHECK(run(&f, "spin", 0) == CX_ERR_TIMEOUT);
        CHECK(spinner->state == PLUGIN_OFF);
        CHECK(said(&f, "Plugin spinner is switched off: stopped 3"));
        CHECK(run(&f, "spin", 0) == CX_ERR_UNSUPPORTED);
        CHECK(last_said(&f, "Plugin spinner is switched off"));
    }
    press(&f, "d");
    CHECK(text_is(&f, "ext\n"));

    plugins_destroy(&plugins);
    fixture_end(&f);
}

// The memory cap stops the plugin that runs into it, by name; what it held
// is collected, and the others go on.
static void test_memory_cap(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/memory/",
        ROOT "/memory/plugins/",
        ROOT "/memory/plugins/hog.lua="
             "local cx = require('celix')\n"
             "return {\n"
             "    { name = 'hog', setup = function()\n"
             "        cx.command('hog_run', function()\n"
             "            local held = {}\n"
             "            while true do held[#held + 1] = string.rep('x', 4096) .. #held end\n"
             "        end)\n"
             "    end },\n"
             "    { name = 'modest', setup = function()\n"
             "        cx.command('modest_run', function() cx.notify('modest ran') end)\n"
             "    end },\n"
             "}\n",
    };
    static const PluginsPaths DIRS = PATHS("memory");
    static Fixture f;
    static Plugins plugins;
    Err err = {0};

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    f.ed.plugin_memory_mb = 8;
    f.ed.plugin_hard_ms = 0;
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &DIRS, &err) == CX_OK);
    CHECK(run(&f, "hog_run", 0) == CX_ERR_OOM);
    CHECK(last_said(&f, "hog: out of memory: plugin-memory-limit is 8 MiB"));
    CHECK(plugins.interp.heap.peak > MB(7) && plugins.interp.heap.peak <= MB(8));
    CHECK(plugins.interp.heap.used < MB(1));
    CHECK(plugins.interp.arena.reserved == MB(16));
    CHECK(run(&f, "modest_run", 0) == CX_OK && last_said(&f, "modest ran"));

    plugins_destroy(&plugins);
    fixture_end(&f);
}

// With no plugins directory there is no interpreter and no memory for one.
static void test_no_directory(void) {
    static const PluginsPaths DIRS = PATHS("none");
    static Fixture f;
    static Plugins plugins;
    Err err = {0};
    StrBuf report;

    if (!start_with(&f, "text\n")) return;
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &DIRS, &err) == CX_OK);
    CHECK(plugins.interp.lua == NULL && plugins.interp.arena.base == NULL);
    CHECK(!plugins_tick(&plugins));
    command(&f, "plugin-log");
    CHECK(message_text(&f, "No plugins are in use"));
    strbuf_init(&report, &f.check);
    CHECK(plugins_report(&plugins, &report) == CX_OK);
    CHECK(str_find(strbuf_str(&report), S("none: there is no " ROOT "/none/plugins")) >= 0);
    plugins_destroy(&plugins);

    // Nor when no configuration file's place is known, which is where the
    // directory is looked for when none is given.
    CHECK(f.ed.config.path.len == 0);
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, NULL, &err) == CX_OK);
    CHECK(plugins.interp.lua == NULL);
    plugins_destroy(&plugins);
    fixture_end(&f);
}

// `ft` loads a plugin when the document being edited is in that language.
static void test_file_type(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/ft/",
        ROOT "/ft/probe.c=int x;\n",
        ROOT "/ft/plugins/",
        ROOT "/ft/plugins/c.lua="
             "return { name = 'for_c', ft = { 'rust', 'c' },\n"
             "         setup = function() require('celix').notify('for_c loaded') end }\n",
    };
    static const PluginsPaths DIRS = PATHS("ft");
    static Fixture f;
    static Plugins plugins;
    Err err = {0};
    Grid g;
    ViewCursor cursor;

    if (!start_with(&f, "text\n")) return;
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(editor_add_runtime_dir(&f.ed, S(TEST_RUNTIME_DIR)) == CX_OK);
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &DIRS, &err) == CX_OK);
    CHECK(draw(&f, &g, &cursor) && !plugins_tick(&plugins));
    CHECK(state_is(&plugins, "for_c", PLUGIN_WAITING));

    command(&f, "o " ROOT "/ft/probe.c");
    CHECK(draw(&f, &g, &cursor) && plugins_tick(&plugins));
    CHECK(state_is(&plugins, "for_c", PLUGIN_LOADED) && last_said(&f, "for_c loaded"));

    plugins_destroy(&plugins);
    fixture_end(&f);
}

// A plugin's command is typed after ":" with its arguments, completed by
// tab and described in the box while it is typed; the wrong number of
// arguments is refused. One named as a typed command takes its place, and
// the report says so.
static void test_typed_commands(void) {
    static const char *const TREE[] = {
        ROOT "/",
        ROOT "/typed/",
        ROOT "/typed/plugins/",
        ROOT "/typed/plugins/typed.lua="
             "local cx = require('celix')\n"
             "return { setup = function()\n"
             "    cx.command('greet_people', { doc = 'Greet people', nargs = '+' }, function(ctx)\n"
             "        cx.notify(#ctx.args .. ' [' .. ctx.line .. '] ' ..\n"
             "                  table.concat(ctx.args, ','))\n"
             "    end)\n"
             "    cx.command('write', function(ctx) cx.notify('plugin write ' .. ctx.line) end)\n"
             "end }\n",
    };
    static const PluginsPaths DIRS = PATHS("typed");
    static Fixture f;
    static Plugins plugins;
    Err err = {0};
    StrBuf report;

    if (!start_with(&f, "text\n")) return;
    editor_resize(&f.ed, 80, 24);
    CHECK(test_make_tree(&f.check, TREE, ARRAY_COUNT(TREE)));
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &DIRS, &err) == CX_OK && plugins.problems == 0);

    command(&f, "greet_people  ann   bob ");
    CHECK(last_said(&f, "2 [ann   bob] ann,bob"));
    command(&f, "greet_people");
    CHECK(last_said(&f, "greet_people takes 1 or more arguments"));
    command(&f, "write now");
    CHECK(last_said(&f, "plugin write now"));

    press(&f, ":");
    type(&f, "greet_p");
    press(&f, "tab");
    CHECK(str_eq(line_edit_text(&f.ed.prompt), S("greet_people")));
    CHECK(screen_has(&f, "Greet people", true));
    press(&f, "esc");

    strbuf_init(&report, &f.check);
    CHECK(plugins_report(&plugins, &report) == CX_OK);
    CHECK(str_find(strbuf_str(&report), S("replaces  the typed command :write")) >= 0);

    plugins_destroy(&plugins);
    command(&f, "greet_people x");
    CHECK(last_said(&f, "no such command"));
    fixture_end(&f);
}

void test_plugins(void) {
    Arena scratch;
    CHECK(arena_init(&scratch, MB(1)) == CX_OK);
    CHECK(test_remove_all(&scratch, S(ROOT))); // whatever an earlier run left
    test_command_runs();
    test_lazy_loading();
    test_failures();
    test_time_allowance();
    test_memory_cap();
    test_no_directory();
    test_file_type();
    test_typed_commands();
    CHECK(test_remove_all(&scratch, S(ROOT)));
    arena_destroy(&scratch);
}
