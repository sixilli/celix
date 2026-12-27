// Installing plugins with git on demand (:plugin-install / PluginInstall).
// Uses a local git repository created inside the test's working directory;
// never touches the network. Skips git-dependent checks when git is absent.
#include "plugin/plugin_install.h"

#include "core/path.h"
#include "core/str.h"
#include "platform/file.h"
#include "platform/os.h"
#include "platform/process.h"

#include "plugin_fixture.h"

#define ROOT "plugin_install_test"
#define ORIGIN ROOT "/origin"
#define PLUGINS_DIR ROOT "/plugins"
#define INSTALLED_DIR ROOT "/installed"
#define LOG_FILE ROOT "/plugins.log"

typedef struct Capture {
    char buf[128];
    isize len;
    i64 exit_code;
    bool killed;
} Capture;

static void capture_stdout(void *user, Str bytes) {
    Capture *c = user;
    isize room = (isize)sizeof c->buf - 1 - c->len;
    isize take = bytes.len < room ? bytes.len : room;
    if (take > 0) {
        memcpy(c->buf + c->len, bytes.ptr, (usize)take);
        c->len += take;
        c->buf[c->len] = 0;
    }
}

static void capture_exit(void *user, i64 exit_code, bool killed) {
    Capture *c = user;
    c->exit_code = exit_code;
    c->killed = killed;
}

static bool git_rev_parse_head(Loop *loop, Arena *a, const char *dir, Str git, Str *out) {
    ProcessOptions opt = {0};
    Process *proc = NULL;
    Err err = {0};
    Capture cap = {0};
    Str args[3] = {git, S_INIT("rev-parse"), S_INIT("HEAD")};

    *out = (Str){0};
    opt.args = args;
    opt.arg_count = 3;
    opt.cwd = str_from_cstr(dir);
    opt.on_stdout = capture_stdout;
    opt.on_exit = capture_exit;
    opt.user = &cap;
    if (process_spawn(loop, a, &opt, &proc, &err) != CX_OK) return false;
    if (loop_run(loop) != CX_OK || cap.killed || cap.exit_code != 0) return false;
    while (cap.len > 0 && (u8)cap.buf[cap.len - 1] <= ' ') cap.len--;
    return cap.len == 40 && str_copy(a, (Str){(const u8 *)cap.buf, cap.len}, out) == CX_OK;
}

void test_plugin_install(void) {
    static const char *const DIRS_TREE[] = {
        ROOT "/",
        ORIGIN "/",
        ORIGIN "/lua/",
        PLUGINS_DIR "/",
    };
    static const char GREETER_V1[] =
        "local cx = require('celix')\n"
        "return {\n"
        "    setup = function()\n"
        "        cx.command('greet', { doc = 'Greet from v1' }, function()\n"
        "            cx.notify('hello from v1')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static const char GREETER_V2[] =
        "local cx = require('celix')\n"
        "return {\n"
        "    setup = function()\n"
        "        cx.command('greet', { doc = 'Greet from v2' }, function()\n"
        "            cx.notify('hello from v2')\n"
        "        end)\n"
        "    end,\n"
        "}\n";
    static const PluginsPaths PATHS = {
        S_INIT(PLUGINS_DIR),
        S_INIT(INSTALLED_DIR),
        S_INIT(LOG_FILE),
    };
    static Fixture f;
    static Plugins plugins;
    Arena scratch;
    Str git = {0}, cwd = {0}, origin_full = {0}, rev1 = {0}, rev2 = {0};
    Str entry_lua = {0}, installed_lua = {0};
    Err err = {0};

    CHECK(arena_init(&scratch, MB(4)) == CX_OK);
    CHECK(test_remove_all(&scratch, S(ROOT)));

    if (os_find_program(&scratch, S("git" CX_EXE_SUFFIX), &git) != CX_OK) {
        fprintf(stderr, "  (git is not installed: plugin install not tested)\n");
        arena_destroy(&scratch);
        return;
    }

    if (!start_with(&f, "text\n")) {
        arena_destroy(&scratch);
        return;
    }
    if (!fixture_attach_loop(&f, NULL, NULL)) {
        fixture_end(&f);
        arena_destroy(&scratch);
        return;
    }

    // Build a local git origin with two commits (v1 and v2) so we can verify
    // pinning to the older rev1 even when origin's HEAD is at rev2.
    CHECK(test_make_tree(&scratch, DIRS_TREE, ARRAY_COUNT(DIRS_TREE)));
    CHECK(test_write_file(&scratch, S(ORIGIN "/lua/greeter.lua"), str_from_cstr(GREETER_V1)));
    {
        Str init[] = {git, S_INIT("init"), S_INIT("--quiet")};
        Str cfg_email[] = {git, S_INIT("config"), S_INIT("user.email"),
                           S_INIT("test@example.com")};
        Str cfg_name[] = {git, S_INIT("config"), S_INIT("user.name"), S_INIT("Test")};
        Str cfg_gpg[] = {git, S_INIT("config"), S_INIT("commit.gpgsign"), S_INIT("false")};
        Str add[] = {git, S_INIT("add"), S_INIT(".")};
        Str commit_v1[] = {git, S_INIT("commit"), S_INIT("--quiet"), S_INIT("-m"), S_INIT("v1")};
        Str commit_v2[] = {git, S_INIT("commit"), S_INIT("--quiet"), S_INIT("-m"), S_INIT("v2")};

        CHECK(test_run_in(f.loop, &scratch, ORIGIN, init, 3));
        CHECK(test_run_in(f.loop, &scratch, ORIGIN, cfg_email, 4));
        CHECK(test_run_in(f.loop, &scratch, ORIGIN, cfg_name, 4));
        CHECK(test_run_in(f.loop, &scratch, ORIGIN, cfg_gpg, 4));
        CHECK(test_run_in(f.loop, &scratch, ORIGIN, add, 3));
        CHECK(test_run_in(f.loop, &scratch, ORIGIN, commit_v1, 5));
        CHECK(git_rev_parse_head(f.loop, &scratch, ORIGIN, git, &rev1));

        CHECK(test_write_file(&scratch, S(ORIGIN "/lua/greeter.lua"), str_from_cstr(GREETER_V2)));
        CHECK(test_run_in(f.loop, &scratch, ORIGIN, add, 3));
        CHECK(test_run_in(f.loop, &scratch, ORIGIN, commit_v2, 5));
        CHECK(git_rev_parse_head(f.loop, &scratch, ORIGIN, git, &rev2));
        CHECK(!str_eq(rev1, rev2));
    }

    // Write the plugin entry pointing at origin pinned to rev1. Use Lua long
    // brackets for the path so Windows backslashes need no escaping.
    CHECK(os_cwd(&scratch, &cwd) == CX_OK);
    CHECK(path_join(&scratch, cwd, S(ORIGIN), &origin_full) == CX_OK);
    {
        Str parts[] = {
            S_INIT("return {\n    [=["),
            origin_full,
            S_INIT("]=],\n    rev = '"),
            rev1,
            S_INIT("',\n    name = 'greeter',\n    cmd = 'greet',\n}\n"),
        };
        CHECK(str_join(&scratch, parts, ARRAY_COUNT(parts), S(""), &entry_lua) == CX_OK);
        CHECK(test_write_file(&scratch, S(PLUGINS_DIR "/greeter.lua"), entry_lua));
    }

    // Starting plugins must never fetch unasked: greeter stays PLUGIN_MISSING.
    CHECK(plugins_start(&plugins, &f.ed, &f.perm, &PATHS, &err) == CX_OK);
    CHECK(plugins.list.len == 1 && plugins.problems == 0);
    CHECK(state_is(&plugins, "greeter", PLUGIN_MISSING));
    CHECK(!dir_exists(&scratch, S(INSTALLED_DIR "/greeter")));
    CHECK(command_lookup(&f.ed, S("greet")) < 0);

    // Run :plugin-install over the event loop: fetches rev1 (not HEAD/v2),
    // checks it out, and activates the plugin.
    command(&f, "plugin-install");
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(file_exists(&scratch, S(INSTALLED_DIR "/greeter/lua/greeter.lua")));
    CHECK(test_read_file(&scratch, S(INSTALLED_DIR "/greeter/lua/greeter.lua"), &installed_lua));
    CHECK(str_find(installed_lua, S("hello from v1")) >= 0);
    CHECK(str_find(installed_lua, S("hello from v2")) < 0);
    CHECK(state_is(&plugins, "greeter", PLUGIN_WAITING));
    CHECK(command_lookup(&f.ed, S("greet")) >= 0);

    // Running :greet loads greeter from installed/greeter and outputs v1.
    command(&f, "greet");
    CHECK(state_is(&plugins, "greeter", PLUGIN_LOADED));
    CHECK(last_said(&f, "hello from v1"));

    // Running :plugin-install a second time is idempotent and reports "already at ...".
    command(&f, "plugin-install");
    CHECK(loop_run(f.loop) == CX_OK);
    CHECK(last_said(&f, "already at "));

    // Unknown plugin name reports an error cleanly.
    command(&f, "plugin-install no_such_plugin");
    CHECK(last_said(&f, "Unknown plugin"));

    plugins_destroy(&plugins);
    fixture_end(&f);
    CHECK(test_remove_all(&scratch, S(ROOT)));
    CHECK(!dir_exists(&scratch, S(ROOT)));
    arena_destroy(&scratch);
}
