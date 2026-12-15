#include "plugin/plugins.h"

#include <lauxlib.h>
#include <lua.h>
#include <stdarg.h>

#include "core/array.h"
#include "core/path.h"
#include "core/sort.h"
#include "core/str.h"
#include "editor/command.h"
#include "editor/config.h"
#include "platform/file.h"
#include "port/clock.h"
#include "port/std_dir.h"
#include "prof/prof.h"

#ifndef CELIX_VERSION
#define CELIX_VERSION "0.0.0-dev"
#endif

// The most text an entry file or a module's file may hold.
#define PLUGINS_FILE_MAX MB(16)
// What the log keeps between two writes to its file.
#define PLUGINS_LOG_BYTES KB(16)

// An entry file as it is handed to the interpreter.
typedef struct ReadFile {
    Plugins *p;
    Str name; // without the directory
    Str code;
    const char *chunk; // "@plugins/<name>", as Lua names it in messages
} ReadFile;

typedef struct RunCommand {
    const PluginCommand *command;
    isize count;
} RunCommand;

// Counts something wrong with a file or an entry, and logs it.
static void problem(Plugins *p, const char *fmt, ...) PRINTF_LIKE(2, 3);
static void problem(Plugins *p, const char *fmt, ...) {
    char text[sizeof p->first_problem];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (p->problems++ == 0) memcpy(p->first_problem, text, sizeof text);
    log_write(&p->log, LOG_ERROR, "%s", text);
}

// Appends what the log has kept to its file, which is put aside first if it
// would grow past PLUGINS_LOG_MAX. A log that cannot be written is switched
// off, with a message. Leaves the scratch arena as it found it.
static void flush_log(Plugins *p) {
    Arena *scratch = p->ed->scratch;
    ArenaMark mark = arena_mark(scratch);
    Err err = {0};
    File file = {0};
    Str dir = path_dir(p->paths.log), old;
    Status st = CX_OK;

    if (p->log.len == 0) return;
    if (p->paths.log.len > 0) {
        if (dir.len > 0) st = dir_create_all(scratch, dir);
        if (st == CX_OK && p->log_size + p->log.len > (i64)PLUGINS_LOG_MAX) {
            st = str_concat(scratch, p->paths.log, S(".old"), &old);
            if (st == CX_OK) st = file_replace(scratch, p->paths.log, old, &err);
            p->log_size = 0;
        }
        if (st == CX_OK) st = file_open(scratch, p->paths.log, FILE_APPEND, &file, &err);
        if (st == CX_OK) st = file_write(&file, (Str){p->log.buf, p->log.len});
        file_close(&file);
        p->log_size += p->log.len;
        if (st != CX_OK) {
            editor_message(p->ed, true, "The plugin log is off: %s",
                           err.msg[0] ? err.msg : status_name(st));
            p->paths.log = (Str){0};
            p->ed->plugin_log_path = (Str){0};
        }
    }
    arena_rewind(mark);
    log_clear(&p->log);
}

// The one way from here into Lua: interp_call with the editor's allowances,
// for `plugin` (NULL while an entry file is read). Tells the user once that a
// plugin is slow, and switches off a loaded plugin that the hard allowance or
// the memory cap has stopped PLUGINS_STRIKES times. `err` is as interp_call
// leaves it.
static Status enter(Plugins *p, Plugin *plugin, const char *who, const char *what,
                    InterpBody body, void *arg, Err *err) {
    InterpCall call = {.who = who, .what = what, .owner = plugin,
                       .quiet = plugin && plugin->told_slow};
    Status st;

    p->interp.soft_ms = (u32)p->ed->plugin_soft_ms;
    p->interp.hard_ms = (u32)p->ed->plugin_hard_ms;
    st = interp_call(&p->interp, &call, body, arg, err);
    if (call.slow && plugin && !plugin->told_slow) {
        plugin->told_slow = true;
        editor_message_at(p->ed, MESSAGE_WARNING, "Plugin %s is slow: %s took over %d ms", who,
                          what, (int)p->interp.soft_ms);
    }
    // What the stopped code held is garbage now; without this the next call
    // would start at the cap.
    if (st == CX_ERR_OOM) lua_gc(p->interp.lua, LUA_GCCOLLECT);
    if ((st == CX_ERR_TIMEOUT || st == CX_ERR_OOM) && plugin && plugin->state == PLUGIN_LOADED &&
        ++plugin->strikes >= PLUGINS_STRIKES) {
        plugin->state = PLUGIN_OFF;
        snprintf(plugin->reason, sizeof plugin->reason, "stopped %d times, the last: %.150s",
                 PLUGINS_STRIKES, err->msg);
        log_write(&p->log, LOG_ERROR, "%s: switched off: %s", who, plugin->reason);
        editor_message(p->ed, true, "Plugin %s is switched off: %s", who, plugin->reason);
    }
    return st;
}

// Raises a Lua error for a failure on the C side of a function that Lua
// called. Nothing may be held (an arena mark, an open file) where this is
// called.
static void must(lua_State *lua, Status st) {
    if (st != CX_OK) luaL_error(lua, "celix: %s", status_name(st));
}

static Str lua_str(lua_State *lua, int at) {
    size_t len = 0;
    const char *text = lua_tolstring(lua, at, &len);
    return (Str){(const u8 *)text, (isize)len};
}

// True for a name that is safe in a path and in the text of a key binding:
// letters, digits, `_`, `-` and `.`, not starting with a dot.
static bool is_plain_name(Str name) {
    isize i;
    if (name.len == 0 || name.ptr[0] == '.') return false;
    for (i = 0; i < name.len; i++) {
        u8 c = name.ptr[i];
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                     c == '_' || c == '-' || c == '.';
        if (!plain) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Loading a plugin's code, and running its commands
// ---------------------------------------------------------------------------

// Body: loads the plugin given, as the header says.
static int body_load(lua_State *lua) {
    const Plugin *plugin = lua_touserdata(lua, 1);
    lua_rawgeti(lua, LUA_REGISTRYINDEX, plugin->entry);
    if (lua_getfield(lua, 2, "setup") != LUA_TFUNCTION) {
        lua_pop(lua, 1);
        lua_getglobal(lua, "require");
        lua_pushstring(lua, plugin->module);
        lua_call(lua, 1, 1);
        if (!lua_istable(lua, 3) || lua_getfield(lua, 3, "setup") != LUA_TFUNCTION) return 0;
    }
    if (lua_getfield(lua, 2, "opts") == LUA_TNIL) {
        lua_pop(lua, 1);
        lua_newtable(lua);
    }
    lua_call(lua, 1, 0);
    return 0;
}

// Runs the plugin's code, at its first trigger. One that fails is switched
// off and said so, by name.
static Status load(Plugins *p, Plugin *plugin) {
    Err err = {0};
    u64 start_ns = clock_now_ns();
    Status st;

    plugin->state = PLUGIN_LOADING;
    st = enter(p, plugin, plugin->name, "load", body_load, plugin, &err);
    plugin->load_ns = clock_now_ns() - start_ns;
    if (st != CX_OK) {
        plugin->state = PLUGIN_FAILED;
        snprintf(plugin->reason, sizeof plugin->reason, "%.190s", err.msg);
        log_write(&p->log, LOG_ERROR, "%s: switched off: it failed to load", plugin->name);
        editor_message(p->ed, true, "Plugin %s is switched off: %s", plugin->name, plugin->reason);
        return st;
    }
    plugin->state = PLUGIN_LOADED;
    log_write(&p->log, LOG_INFO, "%s: loaded in %.1f ms", plugin->name,
              (double)plugin->load_ns / 1e6);
    return CX_OK;
}

// Body: calls the command's Lua function with its context table.
static int body_run_command(lua_State *lua) {
    const RunCommand *run = lua_touserdata(lua, 1);
    lua_rawgeti(lua, LUA_REGISTRYINDEX, run->command->function);
    lua_createtable(lua, 0, 1);
    lua_pushinteger(lua, (lua_Integer)run->count);
    lua_setfield(lua, -2, "count");
    lua_call(lua, 1, 0);
    return 0;
}

// What every command of a plugin is registered as: loads the plugin if this
// is its first use, then runs the function its code gave for the command.
static Status run_command(const CommandContext *cc, void *user) {
    const PluginCommand *command = user;
    Plugins *p = command->plugins;
    Plugin *plugin = command->plugin;
    RunCommand run = {command, cc->count};
    Err err = {0};
    char what[96];
    Status st = CX_OK;

    if (plugin->state == PLUGIN_WAITING) st = load(p, plugin);
    if (plugin->state == PLUGIN_LOADING) {
        editor_message(p->ed, true, "Plugin %s is still loading", plugin->name);
        st = CX_ERR_BUSY;
    } else if (plugin->state != PLUGIN_LOADED) {
        editor_message(p->ed, true, "Plugin %s is switched off: %s", plugin->name, plugin->reason);
        if (st == CX_OK) st = CX_ERR_UNSUPPORTED;
    } else if (command->function == LUA_NOREF) {
        editor_message(p->ed, true, "Plugin %s has no command %s", plugin->name, command->name);
        st = CX_ERR_NOT_FOUND;
    } else {
        snprintf(what, sizeof what, "command %.80s", command->name);
        st = enter(p, plugin, plugin->name, what, body_run_command, &run, &err);
        if (st != CX_OK && plugin->state == PLUGIN_LOADED) {
            editor_message(p->ed, true, "%s: %s", plugin->name, err.msg);
        }
    }
    flush_log(p);
    return st;
}

// The command of `plugin` called `name`, registered with the editor now if
// it was not: by an entry that announces it, or by the plugin's code. A
// `doc` that is not empty becomes the command's. NULL, with why in
// `*out_refusal`, if the name cannot be the plugin's.
static PluginCommand *find_or_add_command(lua_State *lua, Plugins *p, Plugin *plugin, Str name,
                                          Str doc, const char **out_refusal) {
    PluginCommand *command = NULL;
    char *text;
    isize i;
    bool known;
    Status st;

    if (!is_plain_name(name)) {
        *out_refusal = "is not a name a command can have (letters, digits, _ - .)";
        return NULL;
    }
    for (i = 0; i < p->commands.len && !command; i++) {
        if (str_eq(str_from_cstr(p->commands.items[i]->name), name)) command = p->commands.items[i];
    }
    if (command && command->plugin != plugin) {
        *out_refusal = "is another plugin's command";
        return NULL;
    }
    if (command && doc.len == 0) return command;
    known = command != NULL;
    if (known) {
        must(lua, command_unregister(p->ed, name));
    } else {
        command = ARENA_NEW(p->perm, PluginCommand);
        if (!command) {
            *out_refusal = "cannot be added: out of memory";
            return NULL;
        }
        must(lua, str_to_cstr(p->perm, name, &text));
        *command = (PluginCommand){p, plugin, text, LUA_NOREF};
    }
    st = command_register(p->ed, p->perm, name, doc, run_command, command);
    if (st == CX_ERR_EXISTS) {
        *out_refusal = "is a command already, registered by something else";
        return NULL;
    }
    must(lua, st);
    if (!known) must(lua, ARRAY_PUSH(p->perm, &p->commands, &command));
    return command;
}

// ---------------------------------------------------------------------------
// What Lua code can call
// ---------------------------------------------------------------------------

// cx.command(name, [{ doc = "..." },] function)
static int api_command(lua_State *lua) {
    Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Plugin *plugin = p->interp.call ? p->interp.call->owner : NULL;
    int function = lua_gettop(lua) >= 3 ? 3 : 2;
    Str name, doc = {0};
    const char *refusal = "";
    PluginCommand *command;

    luaL_checkstring(lua, 1);
    name = lua_str(lua, 1);
    if (function == 3) {
        luaL_checktype(lua, 2, LUA_TTABLE);
        if (lua_getfield(lua, 2, "doc") == LUA_TSTRING) {
            doc = lua_str(lua, -1);
        } else if (!lua_isnil(lua, -1)) {
            return luaL_error(lua, "cx.command: doc is a string");
        }
    }
    luaL_checktype(lua, function, LUA_TFUNCTION);
    if (!plugin) {
        return luaL_error(lua, "cx.command: only a plugin's code may add a command: call it "
                               "from an entry's setup function");
    }
    command = find_or_add_command(lua, p, plugin, name, doc, &refusal);
    if (!command) return luaL_error(lua, "cx.command: '%s' %s", lua_tostring(lua, 1), refusal);
    lua_pushvalue(lua, function);
    luaL_unref(lua, LUA_REGISTRYINDEX, command->function);
    command->function = luaL_ref(lua, LUA_REGISTRYINDEX);
    return 0;
}

// cx.notify(text [, "info" | "warn" | "error"])
static int api_notify(lua_State *lua) {
    static const char *const LEVELS[] = {"info", "warn", "error", NULL};
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    const char *text = luaL_checkstring(lua, 1);
    int level = luaL_checkoption(lua, 2, "info", LEVELS);
    editor_message_at(p->ed, (MessageLevel)level, "%s", text);
    return 0;
}

// What `require` asks for a module's code, after Lua's own preloaded ones:
// the file `a/b.lua` or `a/b/init.lua` for "a.b", in the user's `lua`
// directory and in that of each plugin loaded or being loaded. The file is
// read here and not by Lua, whose `fopen` does not take UTF-8 paths on
// Windows.
static int search_module(lua_State *lua) {
    const Plugins *p = lua_touserdata(lua, lua_upvalueindex(1));
    Arena *scratch = p->ed->scratch;
    ArenaMark mark;
    Str name, code = {0};
    StrBuf path;
    Status st = CX_OK;
    int compiled = LUA_OK;
    bool found = false;
    isize i, k;

    luaL_checkstring(lua, 1);
    name = lua_str(lua, 1);
    mark = arena_mark(scratch);
    for (i = -1; i < p->list.len && !found && st == CX_OK; i++) {
        const Plugin *plugin = i >= 0 ? p->list.items[i] : NULL;
        Str root = p->user_modules;
        int form;
        if (plugin && (plugin->dir.len == 0 ||
                       (plugin->state != PLUGIN_LOADING && plugin->state != PLUGIN_LOADED))) {
            continue;
        }
        if (plugin) st = path_join(scratch, plugin->dir, S("lua"), &root);
        for (form = 0; form < 2 && !found && st == CX_OK; form++) {
            strbuf_init(&path, scratch);
            st = strbuf_appendf(&path, "@%.*s/", (int)root.len, (const char *)root.ptr);
            for (k = 0; k < name.len && st == CX_OK; k++) {
                st = strbuf_append_byte(&path, name.ptr[k] == '.' ? '/' : name.ptr[k]);
            }
            if (st == CX_OK) st = strbuf_append(&path, form == 0 ? S(".lua") : S("/init.lua"));
            if (st == CX_OK) st = strbuf_append_byte(&path, 0);
            if (st != CX_OK || !file_exists(scratch, (Str){path.ptr + 1, path.len - 2})) continue;
            st = file_read_all(scratch, (Str){path.ptr + 1, path.len - 2}, PLUGINS_FILE_MAX, &code,
                               NULL);
            if (st != CX_OK) continue;
            compiled = luaL_loadbufferx(lua, (const char *)code.ptr, (size_t)code.len,
                                        (const char *)path.ptr, "t");
            found = true;
        }
    }
    arena_rewind(mark);
    if (st != CX_OK) {
        return luaL_error(lua, "the file of module '%s' cannot be read: %s", lua_tostring(lua, 1),
                          status_name(st));
    }
    if (!found) {
        lua_pushfstring(lua, "\n\tno file for '%s' in the plugins' lua directories",
                        lua_tostring(lua, 1));
        return 1;
    }
    if (compiled != LUA_OK) return lua_error(lua);
    return 1;
}

// Body: makes `require("celix")` answer, and puts search_module second among
// the searchers of `require`.
static int body_install(lua_State *lua) {
    static const luaL_Reg FUNCTIONS[] = {
        {"command", api_command}, {"notify", api_notify}, {NULL, NULL}};
    Plugins *p = lua_touserdata(lua, 1);
    lua_Integer i;

    luaL_getsubtable(lua, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    luaL_newlibtable(lua, FUNCTIONS);
    lua_pushlightuserdata(lua, p);
    luaL_setfuncs(lua, FUNCTIONS, 1);
    lua_createtable(lua, 0, 2);
    lua_pushinteger(lua, PLUGINS_API_VERSION);
    lua_setfield(lua, -2, "api");
    lua_pushstring(lua, CELIX_VERSION);
    lua_setfield(lua, -2, "celix");
    lua_setfield(lua, -2, "version");
    lua_setfield(lua, -2, "celix");

    lua_getglobal(lua, "package");
    lua_getfield(lua, -1, "searchers");
    for (i = (lua_Integer)lua_rawlen(lua, -1); i >= 2; i--) {
        lua_rawgeti(lua, -1, i);
        lua_rawseti(lua, -2, i + 1);
    }
    lua_pushlightuserdata(lua, p);
    lua_pushcclosure(lua, search_module, 1);
    lua_rawseti(lua, -2, 2);
    return 0;
}

// ---------------------------------------------------------------------------
// Reading the entry files
// ---------------------------------------------------------------------------

// Pushes field `key` of the entry at `at`; if it is a string, `*out` is it,
// valid while it stays on the stack. False, with a problem recorded, if the
// field is there and is not a string.
static bool string_field(lua_State *lua, Plugins *p, const char *label, int at, const char *key,
                         Str *out) {
    int type = lua_getfield(lua, at, key);
    if (type == LUA_TSTRING) *out = lua_str(lua, -1);
    if (type == LUA_TSTRING || type == LUA_TNIL) return true;
    problem(p, "%s: %s is a string", label, key);
    return false;
}

// Pushes field `key` of the entry at `at` as a list: the table it is, a new
// one that holds it if it is a string, an empty one if it is absent. Returns
// how many items the list has; 0 with a problem recorded (and an empty table
// pushed) if the field is anything else.
static isize list_field(lua_State *lua, Plugins *p, const char *label, int at, const char *key) {
    int type = lua_getfield(lua, at, key);
    if (type == LUA_TTABLE) return (isize)lua_rawlen(lua, -1);
    if (type != LUA_TSTRING && type != LUA_TNIL) {
        problem(p, "%s: %s is a string or a list", label, key);
    }
    lua_createtable(lua, 1, 0);
    if (type == LUA_TSTRING) {
        lua_pushvalue(lua, -2);
        lua_rawseti(lua, -2, 1);
    }
    lua_remove(lua, -2);
    return type == LUA_TSTRING ? 1 : 0;
}

// Binds a key of an entry, as `:bind` would.
static Status bind_key(Plugins *p, const PluginKey *key, Err *err) {
    Str notice;
    TRY(config_bind(p->ed, key->binding, &notice, err));
    if (notice.len > 0) {
        log_write(&p->log, LOG_INFO, "%s: %.*s", key->plugin->name, (int)notice.len,
                  (const char *)notice.ptr);
    }
    if (key->description.len > 0) TRY(config_bind(p->ed, key->description, &notice, err));
    return CX_OK;
}

// Reads the entry at stack index `at`, the `number`th of its file's list (0
// for a file's only entry): records the plugin and registers its triggers.
// What is wrong with it is a problem recorded; an entry that cannot name a
// plugin is passed over whole.
static void read_entry(lua_State *lua, const ReadFile *file, int at, isize number) {
    Plugins *p = file->p;
    Arena *perm = p->perm;
    Plugin *plugin;
    Str source = {0}, rev = {0}, name = {0}, module = {0}, doc;
    const char *refusal = "";
    char label[96];
    char *text;
    bool has_setup, usable;
    isize i, count;
    int top = lua_gettop(lua);

    snprintf(label, sizeof label, "%.60s: entry %d", file->chunk + 1,
             (int)(number > 0 ? number : 1));
    if (lua_rawgeti(lua, at, 1) == LUA_TSTRING) source = lua_str(lua, -1);
    usable = source.len > 0 || lua_isnil(lua, -1);
    if (!usable) problem(p, "%s: its first item is the plugin's address, a string", label);
    usable = usable && string_field(lua, p, label, at, "rev", &rev) &&
             string_field(lua, p, label, at, "name", &name) &&
             string_field(lua, p, label, at, "main", &module);
    has_setup = lua_getfield(lua, at, "setup") == LUA_TFUNCTION;
    if (usable && !has_setup && !lua_isnil(lua, -1)) {
        problem(p, "%s: setup is a function", label);
        usable = false;
    }
    if (usable && lua_getfield(lua, at, "opts") != LUA_TNIL && !lua_istable(lua, -1)) {
        problem(p, "%s: opts is a table", label);
        usable = false;
    }
    if (usable && source.len > 0 && rev.len == 0) {
        problem(p, "%s: an address needs rev, the commit to use", label);
        usable = false;
    }
    if (usable && source.len == 0 && !has_setup) {
        problem(p, "%s: it has neither an address nor a setup function", label);
        usable = false;
    }
    if (usable && name.len == 0 && source.len > 0) {
        name = path_base(source);
        if (str_ends_with(name, S(".git"))) name.len -= 4;
    }
    if (usable && name.len == 0 && number == 0) {
        name = (Str){file->name.ptr, file->name.len - 4};
    }
    if (usable && !is_plain_name(name)) {
        problem(p, "%s: it needs a name of letters, digits, _ - and .", label);
        usable = false;
    }
    for (i = 0; usable && i < p->list.len; i++) {
        if (!str_eq(str_from_cstr(p->list.items[i]->name), name)) continue;
        problem(p, "%s: there is a plugin called %s already", label, p->list.items[i]->name);
        usable = false;
    }
    if (!usable) {
        lua_settop(lua, top);
        return;
    }
    if (module.len == 0 && source.len > 0) {
        module = name;
        if (str_ends_with(module, S(".celix"))) module.len -= 6;
        if (str_ends_with(module, S(".lua"))) module.len -= 4;
    }

    plugin = ARENA_NEW(perm, Plugin);
    if (!plugin) {
        luaL_error(lua, "celix: %s", status_name(CX_ERR_OOM));
        return;
    }
    must(lua, str_to_cstr(perm, name, &text));
    plugin->name = text;
    must(lua, str_to_cstr(perm, module, &text));
    plugin->module = text;
    must(lua, str_copy(perm, file->name, &plugin->file));
    must(lua, str_copy(perm, source, &plugin->source));
    must(lua, str_copy(perm, rev, &plugin->rev));
    if (source.len > 0 && p->paths.installed.len > 0) {
        must(lua, path_join(perm, p->paths.installed, name, &plugin->dir));
    }
    lua_pushvalue(lua, at);
    plugin->entry = luaL_ref(lua, LUA_REGISTRYINDEX);
    must(lua, ARRAY_PUSH(perm, &p->list, &plugin));
    lua_settop(lua, top);
    if (source.len > 0 && (plugin->dir.len == 0 || !dir_exists(p->ed->scratch, plugin->dir))) {
        plugin->state = PLUGIN_MISSING;
        snprintf(plugin->reason, sizeof plugin->reason, "its code is not installed");
        log_write(&p->log, LOG_ERROR, "%s: not installed: there is no '%.*s'", plugin->name,
                  (int)plugin->dir.len, (const char *)plugin->dir.ptr);
        editor_message(p->ed, true, "Plugin %s is not installed: there is no '%.*s'", plugin->name,
                       (int)plugin->dir.len, (const char *)plugin->dir.ptr);
        return;
    }

    // cmd = "name" | { "name" | { "name", doc = "..." }, ... }
    count = list_field(lua, p, label, at, "cmd");
    for (i = 1; i <= count; i++) {
        Str command = {0};
        int type = lua_rawgeti(lua, -1, (lua_Integer)i);
        bool well_formed = type == LUA_TSTRING;
        doc = (Str){0};
        if (type == LUA_TTABLE) {
            well_formed = lua_rawgeti(lua, -1, 1) == LUA_TSTRING;
            if (well_formed && !string_field(lua, p, label, top + 2, "doc", &doc)) {
                lua_settop(lua, top + 1);
                continue;
            }
        }
        if (well_formed) command = lua_str(lua, type == LUA_TSTRING ? top + 2 : top + 3);
        if (!well_formed) {
            problem(p, "%s: an item of cmd is a command's name, or { name, doc = \"...\" }", label);
        } else if (!find_or_add_command(lua, p, plugin, command, doc, &refusal)) {
            problem(p, "%s: cmd '%.*s' %s", label, (int)command.len, (const char *)command.ptr,
                    refusal);
        } else {
            plugin->lazy = true;
        }
        lua_settop(lua, top + 1);
    }
    lua_settop(lua, top);

    // keys = { { mode, keys, command, doc = "..." }, ... }
    count = list_field(lua, p, label, at, "keys");
    for (i = 1; i <= count; i++) {
        PluginKey key = {.plugin = plugin};
        Err err = {0};
        StrBuf line;
        Str mode, keys, command;
        Status st;
        bool well_formed = lua_rawgeti(lua, -1, (lua_Integer)i) == LUA_TTABLE &&
                           lua_rawgeti(lua, -1, 1) == LUA_TSTRING &&
                           lua_rawgeti(lua, -2, 2) == LUA_TSTRING &&
                           lua_rawgeti(lua, -3, 3) == LUA_TSTRING;
        doc = (Str){0};
        if (!well_formed || !string_field(lua, p, label, top + 2, "doc", &doc)) {
            if (!well_formed) {
                problem(p, "%s: an item of keys is { mode, keys, command, doc = \"...\" }", label);
            }
            lua_settop(lua, top + 1);
            continue;
        }
        mode = lua_str(lua, top + 3);
        keys = lua_str(lua, top + 4);
        command = lua_str(lua, top + 5);
        if (command_lookup(p->ed, command) < 0) {
            if (!find_or_add_command(lua, p, plugin, command, doc, &refusal)) {
                problem(p, "%s: the command '%.*s' of a key %s", label, (int)command.len,
                        (const char *)command.ptr, refusal);
                lua_settop(lua, top + 1);
                continue;
            }
            plugin->lazy = true;
        }
        strbuf_init(&line, perm);
        must(lua, strbuf_appendf(&line, "%.*s %.*s -> %.*s", (int)mode.len, (const char *)mode.ptr,
                                 (int)keys.len, (const char *)keys.ptr, (int)command.len,
                                 (const char *)command.ptr));
        key.binding = strbuf_str(&line);
        if (doc.len > 0) {
            strbuf_init(&line, perm);
            must(lua, strbuf_appendf(&line, "%.*s %.*s +desc -> %.*s", (int)mode.len,
                                     (const char *)mode.ptr, (int)keys.len, (const char *)keys.ptr,
                                     (int)doc.len, (const char *)doc.ptr));
            key.description = strbuf_str(&line);
        }
        st = bind_key(p, &key, &err);
        if (st != CX_OK) {
            problem(p, "%s: key '%.*s': %s", label, (int)keys.len, (const char *)keys.ptr,
                    err.msg[0] ? err.msg : status_name(st));
        } else {
            must(lua, ARRAY_PUSH(perm, &p->keys, &key));
        }
        lua_settop(lua, top + 1);
    }
    lua_settop(lua, top);

    // ft = "lua" | { "lua", "c" }
    count = list_field(lua, p, label, at, "ft");
    plugin->file_types = ARENA_ARRAY(perm, Str, count + 1);
    if (!plugin->file_types) {
        luaL_error(lua, "celix: %s", status_name(CX_ERR_OOM));
        return;
    }
    for (i = 1; i <= count; i++) {
        if (lua_rawgeti(lua, -1, (lua_Integer)i) == LUA_TSTRING) {
            must(lua, str_copy(perm, lua_str(lua, -1),
                               &plugin->file_types[plugin->file_type_count]));
            plugin->file_type_count++;
            plugin->lazy = true;
        } else {
            problem(p, "%s: an item of ft is a language's name", label);
        }
        lua_pop(lua, 1);
    }
    lua_settop(lua, top);

    // event = "name" | { "name", ... }: checked, and not a trigger yet.
    count = list_field(lua, p, label, at, "event");
    for (i = 1; i <= count; i++) {
        if (lua_rawgeti(lua, -1, (lua_Integer)i) != LUA_TSTRING) {
            problem(p, "%s: an item of event is an event's name", label);
        }
        lua_pop(lua, 1);
    }
    lua_settop(lua, top);
}

// Body: runs an entry file and reads what it returns, one entry or a list.
static int body_read_file(lua_State *lua) {
    const ReadFile *file = lua_touserdata(lua, 1);
    isize i, count;
    bool is_list;

    if (luaL_loadbufferx(lua, (const char *)file->code.ptr, (size_t)file->code.len, file->chunk,
                         "t") != LUA_OK) {
        return lua_error(lua);
    }
    lua_call(lua, 0, 1);
    if (!lua_istable(lua, 2)) {
        return luaL_error(lua, "%s returns a %s, not an entry or a list of entries",
                          file->chunk + 1, luaL_typename(lua, 2));
    }
    is_list = lua_rawgeti(lua, 2, 1) == LUA_TTABLE;
    lua_pushnil(lua);
    if (!is_list && lua_next(lua, 2) == 0) return 0;
    lua_settop(lua, 2);
    if (!is_list) {
        read_entry(lua, file, 2, 0);
        return 0;
    }
    count = (isize)lua_rawlen(lua, 2);
    for (i = 1; i <= count; i++) {
        if (lua_rawgeti(lua, 2, (lua_Integer)i) == LUA_TTABLE) {
            read_entry(lua, file, 3, i);
        } else {
            problem(file->p, "%s: item %d of its list is not an entry", file->chunk + 1, (int)i);
        }
        lua_pop(lua, 1);
    }
    return 0;
}

static int compare_names(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return str_compare(*(const Str *)a, *(const Str *)b);
}

Status plugins_start(Plugins *p, Editor *ed, Arena *perm, const PluginsPaths *paths, Err *err) {
    Arena *scratch = ed->scratch;
    ArenaMark mark = arena_mark(scratch);
    DirList entries = {0};
    FileStat log_stat;
    Str *names = NULL;
    Str dir;
    u8 *log_buf;
    isize count = 0, i;
    Status st = CX_OK;

    memset(p, 0, sizeof *p);
    p->ed = ed;
    p->perm = perm;
    if (paths) {
        p->paths = *paths;
    } else if (ed->config.path.len > 0) {
        st = path_join(perm, path_dir(ed->config.path), S("plugins"), &p->paths.plugins);
    }
    if (st != CX_OK || p->paths.plugins.len == 0 || !dir_exists(scratch, p->paths.plugins)) {
        arena_rewind(mark);
        return st == CX_OK ? CX_OK : ERR(err, st, "cannot name the plugins directory");
    }

    PROF_ZONE("plugins_start");
    if (!paths && std_dir_get(scratch, STD_DIR_DATA, &dir) == CX_OK) {
        st = path_join(perm, dir, S("plugins"), &p->paths.installed);
    }
    if (st == CX_OK && !paths && std_dir_get(scratch, STD_DIR_STATE, &dir) == CX_OK) {
        st = path_join(perm, dir, S("plugins.log"), &p->paths.log);
    }
    if (st == CX_OK) st = path_join(perm, path_dir(p->paths.plugins), S("lua"), &p->user_modules);
    log_buf = arena_push(perm, PLUGINS_LOG_BYTES, 1);
    if (st == CX_OK && !log_buf) st = CX_ERR_OOM;
    if (st != CX_OK) {
        arena_rewind(mark);
        PROF_ZONE_END();
        return ERR(err, st, "cannot set up plugins: %s", status_name(st));
    }
    log_init(&p->log, log_buf, PLUGINS_LOG_BYTES, LOG_INFO, clock_unix_ms);
    if (p->paths.log.len > 0 && file_stat(scratch, p->paths.log, &log_stat) == CX_OK) {
        p->log_size = log_stat.size;
    }
    ed->plugin_log_path = p->paths.log;

    st = interp_init(&p->interp, (usize)ed->plugin_memory_mb << 20, &p->log, err);
    if (st == CX_OK) {
        st = enter(p, NULL, "celix", "api", body_install, p, err);
        if (st == CX_OK) st = dir_read(scratch, p->paths.plugins, &entries, err);
        if (st == CX_OK) names = ARENA_ARRAY(scratch, Str, entries.len + 1);
        if (st == CX_OK && !names) st = ERR(err, CX_ERR_OOM, "out of memory");
        if (st != CX_OK) interp_destroy(&p->interp);
    }
    if (st != CX_OK) {
        arena_rewind(mark);
        PROF_ZONE_END();
        return st;
    }
    for (i = 0; i < entries.len; i++) {
        const DirEntry *e = &entries.items[i];
        if (e->is_dir || e->name.len <= 4 || !str_ends_with(e->name, S(".lua"))) continue;
        names[count++] = e->name;
    }
    sort_array(names, count, sizeof names[0], compare_names, NULL);

    for (i = 0; i < count; i++) {
        ReadFile file = {p, names[i], {0}, NULL};
        Err failure = {0};
        Str path, chunk = {0};
        char *chunk_text = NULL;
        st = path_join(scratch, p->paths.plugins, names[i], &path);
        if (st == CX_OK) st = file_read_all(scratch, path, PLUGINS_FILE_MAX, &file.code, &failure);
        if (st == CX_OK) st = str_concat(scratch, S("@plugins/"), names[i], &chunk);
        if (st == CX_OK) st = str_to_cstr(scratch, chunk, &chunk_text);
        if (st != CX_OK) {
            problem(p, "plugins/%.*s cannot be read: %s", (int)names[i].len,
                    (const char *)names[i].ptr, failure.msg[0] ? failure.msg : status_name(st));
            continue;
        }
        file.chunk = chunk_text;
        p->files++;
        st = enter(p, NULL, chunk_text + 1, "entries", body_read_file, &file, &failure);
        if (st != CX_OK) problem(p, "%s", failure.msg);
    }
    // The plugins with no trigger, in the order read. Loading one adds
    // none: the list is as long afterwards.
    for (i = 0; i < p->list.len; i++) {
        Plugin *plugin = p->list.items[i];
        if (plugin->state == PLUGIN_WAITING && !plugin->lazy) {
            // A failure is the plugin's, and load has said it.
            Status loaded = load(p, plugin);
            (void)loaded;
        }
    }
    p->config_resets = ed->config_resets;
    if (p->problems > 0) {
        editor_message(ed, true, "%.150s%s", p->first_problem,
                       p->problems > 1 ? " (and more: :plugin-log)" : "");
    }
    log_write(&p->log, LOG_INFO, "read %d files: %d plugins, %d problems", (int)p->files,
              (int)p->list.len, (int)p->problems);
    arena_rewind(mark);
    plugins_tick(p);
    flush_log(p);
    PROF_ZONE_END();
    return CX_OK;
}

void plugins_destroy(Plugins *p) {
    isize i;
    for (i = 0; i < p->commands.len; i++) {
        // One that something else removed already is as gone as it should be.
        Status removed = command_unregister(p->ed, str_from_cstr(p->commands.items[i]->name));
        (void)removed;
    }
    if (p->interp.lua) {
        interp_destroy(&p->interp);
        p->ed->plugin_log_path = (Str){0};
    }
    memset(p, 0, sizeof *p);
}

bool plugins_tick(Plugins *p) {
    const Language *language;
    isize said, i, k;
    bool changed = false;

    if (!p->interp.lua) return false;
    said = p->ed->messages_said;
    if (p->config_resets != p->ed->config_resets) {
        p->config_resets = p->ed->config_resets;
        for (i = 0; i < p->keys.len; i++) {
            Err err = {0};
            Status st = bind_key(p, &p->keys.items[i], &err);
            if (st != CX_OK) {
                log_write(&p->log, LOG_WARN, "%s: key not bound again: %s",
                          p->keys.items[i].plugin->name, err.msg[0] ? err.msg : status_name(st));
            }
        }
        changed = p->keys.len > 0;
    }
    language = p->ed->doc->syntax.language;
    for (i = 0; language && language != p->language && i < p->list.len; i++) {
        Plugin *plugin = p->list.items[i];
        bool wanted = false;
        for (k = 0; k < plugin->file_type_count && !wanted; k++) {
            wanted = str_eq(plugin->file_types[k], str_from_cstr(language->name));
        }
        if (wanted && plugin->state == PLUGIN_WAITING) {
            // A failure is the plugin's, and load has said it.
            Status loaded = load(p, plugin);
            (void)loaded;
            changed = true;
        }
    }
    p->language = language;
    flush_log(p);
    return changed || p->ed->messages_said != said;
}

void plugins_load_all(Plugins *p) {
    isize i;
    for (i = 0; i < p->list.len; i++) {
        if (p->list.items[i]->state == PLUGIN_WAITING) {
            // A failure is the plugin's, and its state says it.
            Status loaded = load(p, p->list.items[i]);
            (void)loaded;
        }
    }
    if (p->interp.lua) flush_log(p);
}

Status plugins_report(const Plugins *p, StrBuf *out) {
    static const char *const STATES[] = {
        [PLUGIN_WAITING] = "waiting", [PLUGIN_LOADING] = "loading",
        [PLUGIN_LOADED] = "loaded",   [PLUGIN_MISSING] = "NOT INSTALLED",
        [PLUGIN_FAILED] = "FAILED",   [PLUGIN_OFF] = "SWITCHED OFF",
    };
    isize i;

    TRY(strbuf_append(out, S("plugins\n")));
    if (!p->interp.lua) {
        if (p->paths.plugins.len == 0) {
            return strbuf_append(out, S("  none: there is no configuration directory\n"));
        }
        return strbuf_appendf(out, "  none: there is no %.*s\n", (int)p->paths.plugins.len,
                              (const char *)p->paths.plugins.ptr);
    }
    TRY(strbuf_appendf(out, "  directory %.*s\n", (int)p->paths.plugins.len,
                       (const char *)p->paths.plugins.ptr));
    if (p->paths.installed.len > 0) {
        TRY(strbuf_appendf(out, "  installed %.*s\n", (int)p->paths.installed.len,
                           (const char *)p->paths.installed.ptr));
    }
    if (p->paths.log.len > 0) {
        TRY(strbuf_appendf(out, "  log       %.*s\n", (int)p->paths.log.len,
                           (const char *)p->paths.log.ptr));
    }
    TRY(strbuf_appendf(out, "  found     %d in %d files\n", (int)p->list.len, (int)p->files));
    for (i = 0; i < p->list.len; i++) {
        const Plugin *plugin = p->list.items[i];
        TRY(strbuf_appendf(out, "  %-20s %-13s ", plugin->name, STATES[plugin->state]));
        if (plugin->state == PLUGIN_LOADED) {
            TRY(strbuf_appendf(out, "in %.1f ms", (double)plugin->load_ns / 1e6));
        } else if (plugin->state != PLUGIN_WAITING) {
            TRY(strbuf_appendf(out, "%s", plugin->reason));
        }
        TRY(strbuf_appendf(out, " (%.*s)\n", (int)plugin->file.len,
                           (const char *)plugin->file.ptr));
    }
    if (p->problems > 0) {
        TRY(strbuf_appendf(out, "  problems  %d, the first: %s\n", (int)p->problems,
                           p->first_problem));
    }
    for (i = 0; i < command_id_count(p->ed); i++) {
        CommandInfo info = command_info(p->ed, i);
        if (info.replaced) TRY(strbuf_appendf(out, "  replaces  the command %s\n", info.name));
    }
    return strbuf_appendf(out, "  memory    %.1f KiB held, %.1f KiB at most, of %d MiB allowed\n",
                          (double)p->interp.heap.used / 1024.0,
                          (double)p->interp.heap.peak / 1024.0,
                          (int)(p->interp.heap.limit >> 20));
}
